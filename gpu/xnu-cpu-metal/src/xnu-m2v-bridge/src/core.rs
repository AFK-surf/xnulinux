// SPDX-License-Identifier: GPL-2.0-or-later
//! What the runtime leaves to its consumer, done once for every module of the bridge: the device and its instance,
//! the memory buffers are placed in, the resource indices of textures and samplers, and the commits that decide when
//! a released index or range may be handed out again.
//!
//! metal2vulkan's runtime places nothing itself: a buffer is a range of a block the consumer took
//! (`Device::take_block`), and a texture or sampler state takes the index (`gpuResourceID`) the consumer names from
//! the ranges it was granted (`Device::grant_indices`). Metal hands a released ID or range out again at once; the
//! runtime leaves keeping it back from work still in flight to the consumer ("a consumer keeps a released ID back from
//! the program until every command buffer committed before the release has retired"). [`Retire`] is that wait, for
//! every index and range this bridge hands out.

use metal2vulkan_runtime::{
    Block, BlockId, Buffer, CommandBuffer, CommandQueue, ComputePipelineState, Device, Error, IndexClass, IndexGrant,
    Instance, MemoryClass, PhysicalDevice, RenderPipelineState, SamplerState, Texture,
};
use std::collections::BTreeSet;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

pub(crate) fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(PoisonError::into_inner)
}

/* ---- Commits in flight ---- */

/// The commits not yet retired, by their sequence number, and the last number given.
#[derive(Default)]
struct Flight {
    last: u64,
    open: BTreeSet<u64>,
}

/// When a released index or range may be handed out again: once every command buffer committed before its release
/// has retired. Every commit takes a number ([`Retire::committing`]) and gives it back from its completed handler
/// ([`Retire::retired`]); a release is stamped with the last number given ([`Retire::stamp`]) and is free once no
/// number at or below it is still open.
#[derive(Default)]
pub(crate) struct Retire {
    flight: Mutex<Flight>,
}

impl Retire {
    /// A commit is about to happen: its number, which its completed handler gives back.
    pub(crate) fn committing(&self) -> u64 {
        let mut f = lock(&self.flight);
        f.last += 1;
        let n = f.last;
        f.open.insert(n);
        n
    }
    /// The commit numbered `n` has retired (completed, failed or was never submitted).
    pub(crate) fn retired(&self, n: u64) {
        lock(&self.flight).open.remove(&n);
    }
    /// The stamp of a release now.
    pub(crate) fn stamp(&self) -> u64 {
        lock(&self.flight).last
    }
    /// Whether everything committed up to a release stamped `stamp` has retired.
    pub(crate) fn clear(&self, stamp: u64) -> bool {
        lock(&self.flight).open.first().is_none_or(|&oldest| oldest > stamp)
    }
}

/* ---- Resource indices ---- */

/// The indices of one class granted to this device: free, and released but still held back.
struct Indices {
    class: IndexClass,
    free: Vec<u32>,
    held: Vec<(u64, u32)>,
}

impl Indices {
    fn new(class: IndexClass, grant: IndexGrant) -> Indices {
        // handed out from the lowest up
        Indices { class, free: (grant.first..grant.first + grant.count).rev().collect(), held: Vec::new() }
    }
    fn take(&mut self, retire: &Retire) -> Result<u32, String> {
        if self.free.is_empty() {
            let (back, kept): (Vec<_>, Vec<_>) = self.held.drain(..).partition(|&(stamp, _)| retire.clear(stamp));
            self.held = kept;
            self.free.extend(back.into_iter().map(|(_, i)| i));
        }
        self.free.pop().ok_or_else(|| {
            format!("no {:?} index left: {} released, still used by work in flight", self.class, self.held.len())
        })
    }
}

/// A texture's or sampler state's index, given back to its device's pool when dropped. Holders keep it beside the
/// runtime object made at it, dropped after that object.
pub(crate) struct Index {
    pub(crate) value: u32,
    texture: bool,
    dev: Arc<DevCore>,
}

impl Drop for Index {
    fn drop(&mut self) {
        let stamp = self.dev.retire.stamp();
        let pool = if self.texture { &self.dev.texture_indices } else { &self.dev.sampler_indices };
        lock(pool).held.push((stamp, self.value));
    }
}

/* ---- Buffer memory ---- */

/// Buffers up to this long share blocks (`SLAB_LEN` each); a longer one takes a block of its own.
const SHARED_MAX: u64 = 64 << 10;
const SLAB_LEN: u64 = 4 << 20;
/// Placements in a shared block are at multiples of this (Metal's buffers are 256-byte aligned on Apple GPUs; the
/// runtime's `buffer_alignment` is at most this on the devices we run on, checked at the device's open).
pub(crate) const PLACE_ALIGN: u64 = 256;

/// One slab: a block buffers up to [`SHARED_MAX`] long share, its free runs by offset.
struct Slab {
    block: Block,
    free: Vec<(u64, u64)>, // (offset, len), sorted by offset, merged
    held: Vec<(u64, u64, u64)>, // (stamp, offset, len)
}

impl Slab {
    fn take(&mut self, len: u64) -> Option<u64> {
        let i = self.free.iter().position(|&(_, l)| l >= len)?;
        let (off, l) = self.free[i];
        if l == len {
            self.free.remove(i);
        } else {
            self.free[i] = (off + len, l - len);
        }
        Some(off)
    }
    fn give(&mut self, off: u64, len: u64) {
        let i = self.free.partition_point(|&(o, _)| o < off);
        self.free.insert(i, (off, len));
        // merge with the neighbours
        if i + 1 < self.free.len() && self.free[i].0 + self.free[i].1 == self.free[i + 1].0 {
            self.free[i].1 += self.free[i + 1].1;
            self.free.remove(i + 1);
        }
        if i > 0 && self.free[i - 1].0 + self.free[i - 1].1 == self.free[i].0 {
            self.free[i - 1].1 += self.free[i].1;
            self.free.remove(i);
        }
    }
    fn reclaim(&mut self, retire: &Retire) {
        let held = std::mem::take(&mut self.held);
        for (stamp, off, len) in held {
            if retire.clear(stamp) {
                self.give(off, len);
            } else {
                self.held.push((stamp, off, len));
            }
        }
    }
}

#[derive(Default)]
struct Slabs {
    slabs: Vec<Slab>,
}

/// A range of device memory a buffer is placed in: its own block, or a run of a shared one, given back (after the
/// commits before its release retire) when dropped.
pub(crate) struct Placement {
    pub(crate) block: Block,
    pub(crate) offset: u64,
    len: u64,
    slab: Option<MemoryClass>,
    dev: Arc<DevCore>,
}

impl Placement {
    pub(crate) fn block_id(&self) -> BlockId {
        self.block.id
    }
}

impl Drop for Placement {
    fn drop(&mut self) {
        let Some(class) = self.slab else { return }; // its own block: the runtime frees it after its work
        let stamp = self.dev.retire.stamp();
        let mut slabs = lock(self.dev.slabs(class));
        if let Some(s) = slabs.slabs.iter_mut().find(|s| s.block.id == self.block.id) {
            s.held.push((stamp, self.offset, self.len));
        }
    }
}

/* ---- The device ---- */

/// The device and what this bridge keeps for it. Every object the bridge hands out holds an `Arc` of it.
pub(crate) struct DevCore {
    pub(crate) dev: Device,
    pub(crate) physical: PhysicalDevice,
    pub(crate) instance: Instance,
    pub(crate) name: String,
    pub(crate) retire: Arc<Retire>,
    texture_indices: Mutex<Indices>,
    sampler_indices: Mutex<Indices>,
    private_slabs: Mutex<Slabs>,
    shared_slabs: Mutex<Slabs>,
}

impl DevCore {
    /// Opens `physical` and takes every index of both classes for this bridge.
    pub(crate) fn new(instance: Instance, physical: PhysicalDevice, dev: Device, name: String) -> Result<Arc<DevCore>, String> {
        let grant = |class: IndexClass| {
            let r = class.range();
            dev.grant_indices(class, r.start, r.end - r.start).map_err(|e| format!("grant_indices({class:?}): {e}"))
        };
        let textures = grant(IndexClass::Texture)?;
        let samplers = grant(IndexClass::Sampler)?;
        if dev.buffer_alignment() > PLACE_ALIGN {
            return Err(format!("buffer alignment {} past the bridge's {PLACE_ALIGN}", dev.buffer_alignment()));
        }
        Ok(Arc::new(DevCore {
            dev,
            physical,
            instance,
            name,
            retire: Arc::default(),
            texture_indices: Mutex::new(Indices::new(IndexClass::Texture, textures)),
            sampler_indices: Mutex::new(Indices::new(IndexClass::Sampler, samplers)),
            private_slabs: Mutex::default(),
            shared_slabs: Mutex::default(),
        }))
    }

    fn slabs(&self, class: MemoryClass) -> &Mutex<Slabs> {
        match class {
            MemoryClass::Private => &self.private_slabs,
            MemoryClass::Shared => &self.shared_slabs,
        }
    }

    /// A texture index, free of every commit made before its last release.
    pub(crate) fn texture_index(self: &Arc<Self>) -> Result<Index, String> {
        let value = lock(&self.texture_indices).take(&self.retire)?;
        Ok(Index { value, texture: true, dev: Arc::clone(self) })
    }

    /// A sampler index, as [`DevCore::texture_index`].
    pub(crate) fn sampler_index(self: &Arc<Self>) -> Result<Index, String> {
        let value = lock(&self.sampler_indices).take(&self.retire)?;
        Ok(Index { value, texture: false, dev: Arc::clone(self) })
    }

    /// `len` bytes of `class` memory for a buffer, at a multiple of `align` (at most 64 KiB, a block's own).
    pub(crate) fn place(self: &Arc<Self>, class: MemoryClass, len: u64, align: u64) -> Result<Placement, String> {
        let align = align.max(PLACE_ALIGN);
        if len == 0 || len > SHARED_MAX || align > PLACE_ALIGN {
            let block = self.dev.take_block(class, len.max(1)).map_err(|e| format!("take_block({class:?}, {len}): {e}"))?;
            return Ok(Placement { block, offset: 0, len, slab: None, dev: Arc::clone(self) });
        }
        let run = len.next_multiple_of(align);
        let mut slabs = lock(self.slabs(class));
        for s in slabs.slabs.iter_mut() {
            if let Some(offset) = s.take(run) {
                return Ok(Placement { block: s.block.clone(), offset, len: run, slab: Some(class), dev: Arc::clone(self) });
            }
        }
        for s in slabs.slabs.iter_mut() {
            s.reclaim(&self.retire);
            if let Some(offset) = s.take(run) {
                return Ok(Placement { block: s.block.clone(), offset, len: run, slab: Some(class), dev: Arc::clone(self) });
            }
        }
        let block = self.dev.take_block(class, SLAB_LEN).map_err(|e| format!("take_block({class:?}, {SLAB_LEN}): {e}"))?;
        let mut slab = Slab { block, free: vec![(0, SLAB_LEN)], held: Vec::new() };
        let offset = slab.take(run).expect("a new slab holds a shared buffer");
        let p = Placement { block: slab.block.clone(), offset, len: run, slab: Some(class), dev: Arc::clone(self) };
        slabs.slabs.push(slab);
        Ok(p)
    }
}

/* ---- What the C side holds ---- */

/// `Xm2vDevice`.
pub struct XDevice(pub(crate) Arc<DevCore>);

/// `Xm2vBuffer`: a runtime buffer with what keeps its memory placed (none for an imported one: its block is the
/// runtime's own, held by the buffer's `import`).
#[derive(Clone)]
pub struct XBuffer(pub(crate) Arc<BufferInner>);

/// Fields drop in order: the buffer before its memory.
pub(crate) struct BufferInner {
    pub(crate) buf: Buffer,
    /// The memory the buffer is placed in, given back after the buffer.
    #[allow(dead_code)] // held, not read: dropped after the object above it
    pub(crate) placement: Option<Placement>,
    /// An imported block (a no-copy buffer's pages), held while the buffer is.
    pub(crate) import: Option<Block>,
    pub(crate) dev: Arc<DevCore>,
    /// `MTLResourceOptions` as made.
    pub(crate) options: u64,
}

/// `Xm2vTexture`: a runtime texture and its index, given back after the texture.
#[derive(Clone)]
pub struct XTexture(pub(crate) Arc<TextureInner>);

/// Fields drop in order: the texture before its index, the buffer and the texture it is over.
pub(crate) struct TextureInner {
    pub(crate) tex: Texture,
    #[allow(dead_code)] // held, not read: dropped after the object above it
    pub(crate) index: Option<Index>,
    /// The buffer a texture over a buffer (a linear texture, an IOSurface plane's) is made over, kept as long.
    #[allow(dead_code)] // held, not read: dropped after the object above it
    pub(crate) buffer: Option<XBuffer>,
    /// The texture a view is of, kept as long.
    #[allow(dead_code)] // held, not read: dropped after the object above it
    pub(crate) parent: Option<XTexture>,
    pub(crate) dev: Arc<DevCore>,
    /// `MTLResourceOptions` as made.
    pub(crate) options: u64,
}

/// `Xm2vSamplerState`.
pub struct XSampler {
    pub(crate) sampler: SamplerState,
    pub(crate) _index: Index,
}

/// `Xm2vComputePipeline`: the state and the sampler indices its constexpr samplers were numbered at, given back
/// after it.
pub struct XComputePipeline {
    pub(crate) state: ComputePipelineState,
    pub(crate) _samplers: Vec<Index>,
}

/// `Xm2vRenderPipeline`, as [`XComputePipeline`].
pub struct XRenderPipeline {
    pub(crate) state: RenderPipelineState,
    pub(crate) _samplers: Vec<Index>,
}

/// `Xm2vQueue`.
pub struct XQueue {
    pub(crate) queue: CommandQueue,
    pub(crate) dev: Arc<DevCore>,
}

/// `Xm2vCommandBuffer`: the runtime's, and the number its commit took ([`Retire::committing`]), which its completed
/// handler gives back.
pub struct XCommandBuffer {
    pub(crate) cb: CommandBuffer,
    pub(crate) dev: Arc<DevCore>,
    pub(crate) commit: Mutex<Option<u64>>,
}

impl XBuffer {
    pub(crate) fn buf(&self) -> &Buffer {
        &self.0.buf
    }
}

impl XTexture {
    pub(crate) fn tex(&self) -> &Texture {
        &self.0.tex
    }
}

/// A runtime error as the bridge's error text: what failed and the runtime's own words.
pub(crate) fn rt(what: &'static str) -> impl FnOnce(Error) -> String {
    move |e| format!("{what}: {e}")
}
