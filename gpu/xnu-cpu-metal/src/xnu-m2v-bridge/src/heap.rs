// SPDX-License-Identifier: GPL-2.0-or-later
//! `MTLHeap`: automatic and placement heaps, placed buffers and textures, aliasing, and encoder heap residency.

use super::{
    boxed, build_texture_descriptor, get, get_mut, guard, raw_enum, raw_opts, release,
    Xm2vTextureDesc,
};
use metal2vulkan::metal::RenderStages;
use metal2vulkan_runtime::{
    Buffer, ComputeCommandEncoder, Device, Heap, HeapDescriptor, HeapType, PurgeableState,
    RenderCommandEncoder, Texture,
};

#[repr(C)]
pub struct Xm2vSizeAndAlign {
    pub size: u64,
    pub align: u64,
}

#[no_mangle]
pub extern "C" fn xm2v_device_new_heap(
    dev: *const Device,
    heap_type: u64,
    size: u64,
    resource_options: u64,
) -> *mut Heap {
    guard(std::ptr::null_mut(), || {
        let dev = get(dev)?;
        let ht = HeapType::from_raw(heap_type)
            .map_err(|e| format!("heap type {heap_type}: {e:?}"))?;
        let opts = raw_opts(resource_options)?;
        let desc = HeapDescriptor::new(ht, size, opts);
        let heap = dev
            .new_heap(&desc)
            .map_err(|e| format!("new_heap({ht:?}, {size}): {e:?}"))?;
        Ok(boxed(heap))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_heap_release(h: *mut Heap) {
    release(h);
}

#[no_mangle]
pub extern "C" fn xm2v_heap_size(h: *const Heap) -> u64 {
    guard(0, || Ok(get(h)?.size()))
}

#[no_mangle]
pub extern "C" fn xm2v_heap_used_size(h: *const Heap) -> u64 {
    guard(0, || Ok(get(h)?.used_size()))
}

#[no_mangle]
pub extern "C" fn xm2v_heap_current_allocated_size(h: *const Heap) -> u64 {
    guard(0, || Ok(get(h)?.current_allocated_size()))
}

#[no_mangle]
pub extern "C" fn xm2v_heap_max_available_size(h: *const Heap, alignment: u64) -> u64 {
    guard(0, || {
        get(h)?
            .max_available_size(alignment)
            .map_err(|e| format!("heap max_available_size({alignment}): {e:?}"))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_heap_set_purgeable_state(h: *const Heap, state: u64) -> u64 {
    guard(0, || {
        let s = PurgeableState::from_raw(state)
            .map_err(|e| format!("purgeable state {state}: {e:?}"))?;
        let prev = get(h)?
            .set_purgeable_state(s)
            .map_err(|e| format!("heap set_purgeable_state: {e:?}"))?;
        Ok(prev.raw())
    })
}

#[no_mangle]
pub extern "C" fn xm2v_heap_new_buffer(
    h: *const Heap,
    length: u64,
    options: u64,
) -> *mut Buffer {
    guard(std::ptr::null_mut(), || {
        let opts = raw_opts(options)?;
        let buf = get(h)?
            .new_buffer(length, opts)
            .map_err(|e| format!("heap new_buffer({length}): {e:?}"))?;
        Ok(boxed(buf))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_heap_new_buffer_at_offset(
    h: *const Heap,
    length: u64,
    options: u64,
    offset: u64,
) -> *mut Buffer {
    guard(std::ptr::null_mut(), || {
        let opts = raw_opts(options)?;
        let buf = get(h)?
            .new_buffer_at_offset(length, opts, offset)
            .map_err(|e| format!("heap new_buffer_at_offset({length}, {offset}): {e:?}"))?;
        Ok(boxed(buf))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_heap_new_texture(
    h: *const Heap,
    desc: *const Xm2vTextureDesc,
) -> *mut Texture {
    guard(std::ptr::null_mut(), || {
        let td = build_texture_descriptor(get(desc)?)?;
        let tex = get(h)?
            .new_texture(&td)
            .map_err(|e| format!("heap new_texture: {e:?}"))?;
        Ok(boxed(tex))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_heap_new_texture_at_offset(
    h: *const Heap,
    desc: *const Xm2vTextureDesc,
    offset: u64,
) -> *mut Texture {
    guard(std::ptr::null_mut(), || {
        let td = build_texture_descriptor(get(desc)?)?;
        let tex = get(h)?
            .new_texture_at_offset(&td, offset)
            .map_err(|e| format!("heap new_texture_at_offset({offset}): {e:?}"))?;
        Ok(boxed(tex))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_device_heap_buffer_size_and_align(
    dev: *const Device,
    length: u64,
    options: u64,
) -> Xm2vSizeAndAlign {
    guard(Xm2vSizeAndAlign { size: 0, align: 0 }, || {
        let opts = raw_opts(options)?;
        let sa = get(dev)?.heap_buffer_size_and_align(length, opts);
        Ok(Xm2vSizeAndAlign { size: sa.size, align: sa.align })
    })
}

#[no_mangle]
pub extern "C" fn xm2v_device_heap_texture_size_and_align(
    dev: *const Device,
    desc: *const Xm2vTextureDesc,
) -> Xm2vSizeAndAlign {
    guard(Xm2vSizeAndAlign { size: 0, align: 0 }, || {
        let td = build_texture_descriptor(get(desc)?)?;
        let sa = get(dev)?
            .heap_texture_size_and_align(&td)
            .map_err(|e| format!("heap_texture_size_and_align: {e:?}"))?;
        Ok(Xm2vSizeAndAlign { size: sa.size, align: sa.align })
    })
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_heap_offset(b: *const Buffer) -> u64 {
    guard(0, || Ok(get(b)?.heap_offset()))
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_make_aliasable(b: *const Buffer) -> bool {
    guard(false, || {
        get(b)?
            .make_aliasable()
            .map_err(|e| format!("buffer make_aliasable: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_buffer_is_aliasable(b: *const Buffer) -> bool {
    guard(false, || Ok(get(b)?.is_aliasable()))
}

#[no_mangle]
pub extern "C" fn xm2v_texture_heap_offset(t: *const Texture) -> u64 {
    guard(0, || Ok(get(t)?.heap_offset()))
}

#[no_mangle]
pub extern "C" fn xm2v_texture_make_aliasable(t: *const Texture) -> bool {
    guard(false, || {
        get(t)?
            .make_aliasable()
            .map_err(|e| format!("texture make_aliasable: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_texture_is_aliasable(t: *const Texture) -> bool {
    guard(false, || Ok(get(t)?.is_aliasable()))
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_use_heap(
    enc: *mut ComputeCommandEncoder,
    heap: *const Heap,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .use_heap(get(heap)?)
            .map_err(|e| format!("compute use_heap: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_use_heap(
    enc: *mut RenderCommandEncoder,
    heap: *const Heap,
    stages: u64,
) -> bool {
    guard(false, || {
        let st: RenderStages = raw_enum(stages, "RenderStages")?;
        get_mut(enc)?
            .use_heap(get(heap)?, st)
            .map_err(|e| format!("render use_heap: {e:?}"))?;
        Ok(true)
    })
}
