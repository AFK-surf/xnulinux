// SPDX-License-Identifier: GPL-2.0-or-later
//! Buffers: made with a length or bytes in memory the bridge places ([`DevCore::place`]), or over the caller's pages
//! (no-copy buffers, imported by their address), and what `MTLBuffer` answers of them.

use crate::core::{lock, rt, BufferInner, DevCore, XBuffer, XDevice, PLACE_ALIGN};
use crate::{boxed, get, guard, release, stderr_line};
use metal2vulkan_runtime::{Block, BlockId, Buffer, MemoryClass, MAX_BUFFER_LENGTH};
use std::ffi::c_void;
use std::ptr::NonNull;
use std::sync::mpsc::Sender;
use std::sync::{Arc, Mutex};

/// `Xm2vDeallocatorFn`: Metal's deallocator as the plugin hands it over, called with the pointer and length the buffer
/// was made over.
pub type Xm2vDeallocatorFn = extern "C" fn(*mut c_void, u64, *mut c_void);

/// `MTLResourceOptions`' storage mode (bits 4 to 7).
#[derive(Clone, Copy, PartialEq, Eq)]
enum Storage {
    Shared,
    Managed,
    Private,
}

/// `MTLResourceStorageModeShared`.
const SHARED: u64 = 0;

fn storage(options: u64) -> Result<Storage, String> {
    match (options >> 4) & 0xf {
        0 => Ok(Storage::Shared),
        1 => Ok(Storage::Managed),
        2 => Ok(Storage::Private),
        3 => Err("Memoryless storage: Metal makes no buffer of it".into()),
        m => Err(format!("invalid storage mode {m} in resource options {options:#x}")),
    }
}

/// Metal's nil for a length of 0 or past the runtime's longest buffer, before any memory is taken for it.
fn check_length(length: u64) -> Result<(), String> {
    if length == 0 {
        return Err("a buffer of 0 bytes".into());
    }
    if length > MAX_BUFFER_LENGTH {
        return Err(format!("a buffer of {length} bytes, past the longest, {MAX_BUFFER_LENGTH}"));
    }
    Ok(())
}

fn page_size() -> Result<u64, String> {
    let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
    u64::try_from(page).ok().filter(|&p| p > 0).ok_or_else(|| format!("sysconf(_SC_PAGESIZE) answered {page}"))
}

/// A Managed buffer over the consumer's bytes at `bytes`, with a device copy where the device keeps one, its first
/// `copied` bytes copied from the consumer's and the rest zeroed by the runtime.
///
/// The copy is `length` bytes of Private memory in a block of its own: the runtime's buffer holds that block's memory
/// while it lives, so the bridge's handle of it goes once the buffer is made. Not a slab's run, which would have to be
/// given back after the buffer, and `BufferInner` keeps one placement only.
fn managed(core: &DevCore, bytes: (BlockId, u64), length: u64, copied: u64) -> Result<Buffer, String> {
    if core.dev.has_unified_memory() {
        return core.dev.new_managed_buffer(bytes, None, length, copied).map_err(rt("new_managed_buffer"));
    }
    let copy = core.dev.take_block(MemoryClass::Private, length).map_err(|e| format!("take_block(Private, {length}): {e}"))?;
    core.dev.new_managed_buffer(bytes, Some((copy.id, 0)), length, copied).map_err(rt("new_managed_buffer"))
}

/// A new buffer of `length` bytes, holding `bytes` where given and zeros elsewhere, at a multiple of `align` of its
/// memory (in a block of its own, at its first byte, for an `align` past 256).
fn new_buffer(core: &Arc<DevCore>, length: u64, options: u64, bytes: *const c_void, align: u64) -> Result<XBuffer, String> {
    check_length(length)?;
    let bytes = (!bytes.is_null()).then(|| unsafe { std::slice::from_raw_parts(bytes.cast::<u8>(), length as usize) });
    let (buf, placement) = match storage(options)? {
        Storage::Shared => {
            let p = core.place(MemoryClass::Shared, length, align)?;
            let zero_from = bytes.is_none().then_some(0);
            let buf = core.dev.new_buffer(p.block_id(), p.offset, length, zero_from).map_err(rt("new_buffer(Shared)"))?;
            if let Some(src) = bytes {
                let dst = buf.contents().ok_or("a Shared buffer without contents")?;
                unsafe { std::ptr::copy_nonoverlapping(src.as_ptr(), dst.as_ptr(), src.len()) };
            }
            (buf, p)
        }
        Storage::Private => {
            let p = core.place(MemoryClass::Private, length, align)?;
            let zero_from = bytes.is_none().then_some(0);
            let buf = core.dev.new_buffer(p.block_id(), p.offset, length, zero_from).map_err(rt("new_buffer(Private)"))?;
            if let Some(src) = bytes {
                // The host maps no Private memory: through a Shared buffer, copied before the caller has this one.
                let staging = new_buffer(core, length, SHARED, src.as_ptr().cast(), PLACE_ALIGN)?;
                crate::commands::blit_now(core, |enc| {
                    enc.copy_from_buffer_to_buffer(&staging.0.buf, 0, &buf, 0, length).map_err(rt("copy_from_buffer_to_buffer"))
                })
                .map_err(|e| format!("new_buffer(Private) with bytes: {e}"))?;
            }
            (buf, p)
        }
        Storage::Managed => {
            let p = core.place(MemoryClass::Shared, length, align)?;
            // Written before the buffer exists: a device copy takes them at the next commit, which another thread may
            // make as soon as the buffer is made.
            let base = p.block.contents.ok_or_else(|| format!("Shared block {:?} has no host mapping", p.block.id))?;
            let dst = unsafe { base.as_ptr().add(p.offset as usize) };
            match bytes {
                Some(src) => unsafe { std::ptr::copy_nonoverlapping(src.as_ptr(), dst, src.len()) },
                None => unsafe { dst.write_bytes(0, length as usize) },
            }
            let copied = if bytes.is_some() { length } else { 0 };
            let buf = managed(core, (p.block_id(), p.offset), length, copied)?;
            (buf, p)
        }
    };
    Ok(XBuffer(Arc::new(BufferInner { buf, placement: Some(placement), import: None, dev: Arc::clone(core), options })))
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_new(dev: *mut XDevice, length: u64, resource_options: u64, bytes: *const c_void) -> *mut XBuffer {
    guard(std::ptr::null_mut(), || Ok(boxed(new_buffer(&get(dev)?.0, length, resource_options, bytes, 0)?)))
}

/// A buffer whose host mapping starts at a page and whose pages are its own: in a block of its own, at its first byte
/// (a block starts at a multiple of 64 KiB of its allocation). Where the device does not import a no-copy buffer's
/// pages, the plugin maps the caller's address range onto such a buffer's pages (`mach_vm_remap`).
#[no_mangle]
pub extern "C" fn xm2v_buffer_new_page_aligned(
    dev: *mut XDevice,
    length: u64,
    resource_options: u64,
    bytes: *const c_void,
) -> *mut XBuffer {
    guard(std::ptr::null_mut(), || Ok(boxed(new_buffer(&get(dev)?.0, length, resource_options, bytes, page_size()?)?)))
}

/* ---- No-copy buffers ---- */

/// A C deallocator due to run, its pointers as addresses so that it crosses to the deallocator thread.
struct Dealloc {
    f: Xm2vDeallocatorFn,
    ptr: usize,
    len: u64,
    ctx: usize,
}

/// The thread the C deallocators run on. The runtime runs an import's release on its block-maker thread, where it may
/// make no runtime call and drop no runtime handle; a deallocator is the program's code (Metal's deallocator block,
/// which may release Metal objects), so it is handed on to a thread of the bridge's own.
fn deallocator_thread() -> Result<Sender<Dealloc>, String> {
    static TX: Mutex<Option<Sender<Dealloc>>> = Mutex::new(None);
    let mut tx = lock(&TX);
    if let Some(tx) = tx.as_ref() {
        return Ok(tx.clone());
    }
    let (send, recv) = std::sync::mpsc::channel::<Dealloc>();
    std::thread::Builder::new()
        .name("xm2v-dealloc".into())
        .spawn(move || {
            for d in recv {
                (d.f)(d.ptr as *mut c_void, d.len, d.ctx as *mut c_void);
            }
        })
        .map_err(|e| format!("deallocator thread: {e}"))?;
    *tx = Some(send.clone());
    Ok(send)
}

/// The device's `minImportedHostPointerAlignment`, where it enabled `VK_EXT_external_memory_host`.
fn host_import_alignment(core: &DevCore) -> Option<u64> {
    let wanted = ash::ext::external_memory_host::NAME;
    if !core.dev.extensions().iter().any(|e| e.as_c_str() == wanted) {
        return None;
    }
    let mut host = ash::vk::PhysicalDeviceExternalMemoryHostPropertiesEXT::default();
    let mut props = ash::vk::PhysicalDeviceProperties2::default().push_next(&mut host);
    // SAFETY: the device enabled the extension, so its properties structure is defined.
    unsafe { core.instance.raw().1.get_physical_device_properties2(core.physical.raw(), &mut props) };
    Some(host.min_imported_host_pointer_alignment)
}

/// What a no-copy buffer of `length` bytes at `ptr` imports: `(start, len, offset)`, the pages its bytes touch and
/// the bytes' offset in them. Metal takes any pointer and length; the runtime imports at multiples of the device's
/// import alignment, so the range is rounded out to the larger of that and the host page, and refused where that
/// takes pages the bytes do not touch: the caller vouches for its pages, not their neighbours.
fn import_window(ptr: u64, length: u64, page: u64, alignment: u64) -> Result<(u64, u64, u64), String> {
    const PAST: &str = "a no-copy buffer past the end of the address space";
    let unit = page.max(alignment);
    let end = ptr.checked_add(length).ok_or(PAST)?;
    let start = ptr - ptr % unit;
    let window_end = end.checked_next_multiple_of(unit).ok_or(PAST)?;
    let page_end = end.checked_next_multiple_of(page).ok_or(PAST)?;
    if start < ptr - ptr % page || window_end > page_end {
        return Err(format!(
            "no-copy buffer {ptr:#x}+{length}: the device imports at multiples of {alignment} bytes, which takes \
             pages the buffer does not touch"
        ));
    }
    Ok((start, window_end - start, ptr - start))
}

fn new_no_copy(
    dev: *mut XDevice,
    ptr: *mut c_void,
    length: u64,
    options: u64,
    dealloc: Option<(Xm2vDeallocatorFn, *mut c_void)>,
) -> Result<XBuffer, String> {
    let core = &get(dev)?.0;
    if ptr.is_null() {
        return Err("no-copy buffer over a null pointer".into());
    }
    check_length(length)?;
    let mode = storage(options)?;
    if mode == Storage::Private {
        return Err("no-copy buffer of Private storage: Metal makes none".into());
    }
    // A device without the extension refuses at the import (`Limit::NoImport`); the alignment matters only where it
    // imports.
    let alignment = host_import_alignment(core).unwrap_or(1);
    let (start, window, offset) = import_window(ptr as u64, length, page_size()?, alignment)?;
    // The deallocator sits behind a lock so that a failure after the import takes it back: the import's release then
    // runs nothing, and the caller keeps its pages and its deallocator, as after a refused import.
    let due = match dealloc {
        Some((f, ctx)) => {
            let d = Dealloc { f, ptr: ptr as usize, len: length, ctx: ctx as usize };
            Some((deallocator_thread()?, Arc::new(Mutex::new(Some(d)))))
        }
        None => None,
    };
    let release = due.as_ref().map(|(tx, d)| {
        let (tx, d) = (tx.clone(), Arc::clone(d));
        Box::new(move || {
            if let Some(d) = lock(&d).take() {
                if let Err(e) = tx.send(d) {
                    stderr_line(&format!("xm2v: a no-copy buffer's deallocator did not run: {e}"));
                }
            }
        }) as Box<dyn FnOnce() + Send>
    });
    let base = NonNull::new(start as usize as *mut u8).ok_or("no-copy buffer in the first page of the address space")?;
    // SAFETY: Metal's contract for the caller's bytes, which holds for the whole pages they touch, the window: mapped
    // readable and writable, and not mapped anew, until the deallocator runs.
    let (block, _memory_type) = unsafe { core.dev.import_host_memory(base, window, release) }
        .map_err(|e| format!("import_host_memory({start:#x}, {window}): {e}"))?;
    let made = match mode {
        Storage::Managed => managed(core, (block.id, offset), length, length),
        _ => core.dev.new_buffer(block.id, offset, length, None).map_err(rt("new_buffer(no-copy)")),
    };
    let buf = match made {
        Ok(buf) => buf,
        Err(e) => {
            if let Some((_, d)) = &due {
                lock(d).take();
            }
            return Err(e);
        }
    };
    let import: Option<Block> = Some(block);
    Ok(XBuffer(Arc::new(BufferInner { buf, placement: None, import, dev: Arc::clone(core), options })))
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_new_no_copy(dev: *mut XDevice, ptr: *mut c_void, length: u64, resource_options: u64) -> *mut XBuffer {
    guard(std::ptr::null_mut(), || Ok(boxed(new_no_copy(dev, ptr, length, resource_options, None)?)))
}

/// `newBufferWithBytesNoCopy:length:options:deallocator:` over the caller's pages, imported by their address; null,
/// with the deallocator not run, where the device does not import them (no `VK_EXT_external_memory_host`, as on
/// Venus) or refuses them. `dealloc_fn` runs once the import is freed, on a thread of the bridge's own.
#[no_mangle]
pub extern "C" fn xm2v_buffer_new_no_copy_dealloc(
    dev: *mut XDevice,
    ptr: *mut c_void,
    length: u64,
    resource_options: u64,
    dealloc_fn: Option<Xm2vDeallocatorFn>,
    dealloc_ctx: *mut c_void,
) -> *mut XBuffer {
    guard(std::ptr::null_mut(), || {
        let dealloc = dealloc_fn.map(|f| (f, dealloc_ctx));
        Ok(boxed(new_no_copy(dev, ptr, length, resource_options, dealloc)?))
    })
}

/// Whether the GPU uses the no-copy buffer's own pages: true of every no-copy buffer, each an import of them.
#[no_mangle]
pub extern "C" fn xm2v_buffer_imported(buf: *const XBuffer) -> bool {
    guard(false, || Ok(get(buf)?.0.import.is_some()))
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_release(buf: *mut XBuffer) {
    release(buf);
}

/// `contents`: the host mapping of a Shared or Managed buffer (a no-copy buffer's, the caller's pointer); null for a
/// Private one, as Metal.
#[no_mangle]
pub extern "C" fn xm2v_buffer_contents(buf: *const XBuffer) -> *mut c_void {
    guard(std::ptr::null_mut(), || {
        Ok(get(buf)?.buf().contents().map_or(std::ptr::null_mut(), |p| p.as_ptr().cast::<c_void>()))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_length(buf: *const XBuffer) -> u64 {
    guard(0, || Ok(get(buf)?.buf().length()))
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_gpu_address(buf: *const XBuffer) -> u64 {
    guard(0, || Ok(get(buf)?.buf().gpu_address()))
}

/// `didModifyRange:`, which Metal defines for Managed buffers alone; of any other it does nothing.
#[no_mangle]
pub extern "C" fn xm2v_buffer_did_modify_range(buf: *const XBuffer, location: u64, length: u64) {
    guard((), || {
        let b = get(buf)?;
        if storage(b.0.options)? != Storage::Managed {
            return Ok(());
        }
        b.buf().did_modify_range(location, length).map_err(rt("did_modify_range"))
    })
}
