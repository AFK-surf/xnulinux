// SPDX-License-Identifier: GPL-2.0-or-later
//! `Xm2vComputeEncoder`: the runtime's compute command encoder, with its device.
//!
//! The command buffer keeps every object an encoder binds or uses until it retires. What gives a bridge object's
//! index or memory back is the plugin's release, which comes after completion: the plugin retains every resource it
//! encodes on its command buffer until then.

use crate::core::{rt, DevCore, XBuffer, XCommandBuffer, XComputePipeline, XSampler, XTexture};
use crate::pipelines::filling;
use std::sync::Arc;
use crate::{boxed, get, get_mut, guard, take_box};
use metal2vulkan_runtime::{ComputeCommandEncoder, DispatchType, Fence, Resource, ResourceUsage};
use std::ffi::c_void;

/// `MTLResourceUsage`: `Read` 1, `Write` 2, `Sample` 4, as the runtime's `ResourceUsage`. None for no usage, which
/// that type cannot hold: the use declares no access, and the plugin keeps the resource itself (`retainResource:`).
pub(crate) fn resource_usage(raw: u64) -> Result<Option<ResourceUsage>, String> {
    if raw & !0x7 != 0 {
        return Err(format!("resource usage {raw:#x}: bits past MTLResourceUsage's"));
    }
    let bits = [(1, ResourceUsage::READ), (2, ResourceUsage::WRITE), (4, ResourceUsage::SAMPLE)];
    Ok(bits.into_iter().filter(|&(bit, _)| raw & bit != 0).map(|(_, u)| u).reduce(|a, b| a | b))
}

/// An `MTLSize` as the runtime takes it: each axis in 32 bits.
pub(crate) fn size3(what: &str, x: u64, y: u64, z: u64) -> Result<[u32; 3], String> {
    let axis = |v: u64| u32::try_from(v).map_err(|_| format!("{what} ({x}, {y}, {z}): an axis past 32 bits"));
    Ok([axis(x)?, axis(y)?, axis(z)?])
}

/// `Xm2vComputeEncoder`: the runtime's encoder and its device, whose dispatches may need a kernel past the stage
/// bound compiled first (`pipelines::filling`).
pub struct XComputeEncoder {
    enc: ComputeCommandEncoder,
    core: Arc<DevCore>,
}

/// `computeCommandEncoder`: serial, as Metal's is; the plugin's `computeCommandEncoderWithDispatchType:` comes here
/// too, a serial encoder being a correct concurrent one.
#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_new(cb: *mut XCommandBuffer) -> *mut XComputeEncoder {
    guard(std::ptr::null_mut(), || {
        let cb = get(cb)?;
        let enc = cb.cb.compute_command_encoder(DispatchType::Serial).map_err(rt("compute_command_encoder"))?;
        Ok(boxed(XComputeEncoder { enc, core: Arc::clone(&cb.dev) }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_pipeline(
    enc: *mut XComputeEncoder,
    pso: *mut XComputePipeline,
) -> bool {
    guard(false, || {
        get_mut(enc)?.enc.set_compute_pipeline_state(&get(pso)?.state).map_err(rt("set_compute_pipeline_state"))?;
        Ok(true)
    })
}

/// A null buffer unbinds the slot.
#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_buffer(
    enc: *mut XComputeEncoder,
    buf: *mut XBuffer,
    offset: u64,
    index: u32,
) -> bool {
    guard(false, || {
        let b = if buf.is_null() { None } else { Some(get(buf)?.buf()) };
        get_mut(enc)?.enc.set_buffer(b, offset, index).map_err(rt("set_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_bytes(
    enc: *mut XComputeEncoder,
    bytes: *const c_void,
    len: usize,
    index: u32,
) -> bool {
    guard(false, || {
        let slice = if bytes.is_null() || len == 0 {
            &[]
        } else {
            unsafe { std::slice::from_raw_parts(bytes.cast::<u8>(), len) }
        };
        get_mut(enc)?.enc.set_bytes(slice, index).map_err(rt("set_bytes"))?;
        Ok(true)
    })
}

/// A null texture unbinds the slot.
#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_texture(
    enc: *mut XComputeEncoder,
    tex: *mut XTexture,
    index: u32,
) -> bool {
    guard(false, || {
        let t = if tex.is_null() { None } else { Some(get(tex)?.tex()) };
        get_mut(enc)?.enc.set_texture(t, index).map_err(rt("set_texture"))?;
        Ok(true)
    })
}

/// A null sampler unbinds the slot.
#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_sampler(
    enc: *mut XComputeEncoder,
    samp: *mut XSampler,
    index: u32,
) -> bool {
    guard(false, || {
        let s = if samp.is_null() { None } else { Some(&get(samp)?.sampler) };
        get_mut(enc)?.enc.set_sampler_state(s, index).map_err(rt("set_sampler_state"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_threadgroup_memory_length(
    enc: *mut XComputeEncoder,
    length: u32,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?.enc.set_threadgroup_memory_length(length, index).map_err(rt("set_threadgroup_memory_length"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_use_buffer(
    enc: *mut XComputeEncoder,
    buf: *mut XBuffer,
    usage: u64,
) -> bool {
    guard(false, || {
        if let Some(usage) = resource_usage(usage)? {
            get_mut(enc)?.enc.use_resource(Resource::Buffer(get(buf)?.buf()), usage).map_err(rt("compute use_buffer"))?;
        }
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_use_texture(
    enc: *mut XComputeEncoder,
    tex: *mut XTexture,
    usage: u64,
) -> bool {
    guard(false, || {
        if let Some(usage) = resource_usage(usage)? {
            get_mut(enc)?.enc.use_resource(Resource::Texture(get(tex)?.tex()), usage).map_err(rt("compute use_texture"))?;
        }
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_dispatch_threadgroups(
    enc: *mut XComputeEncoder,
    gx: u64,
    gy: u64,
    gz: u64,
    tx: u64,
    ty: u64,
    tz: u64,
) -> bool {
    guard(false, || {
        let groups = size3("threadgroups per grid", gx, gy, gz)?;
        let threads = size3("threads per threadgroup", tx, ty, tz)?;
        let e = get_mut(enc)?;
        filling(&e.core, || e.enc.dispatch_threadgroups(groups, threads))?.map_err(rt("dispatch_threadgroups"))?;
        Ok(true)
    })
}

/// `dispatchThreadgroupsWithIndirectBuffer:indirectBufferOffset:threadsPerThreadgroup:`
#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_dispatch_threadgroups_indirect(
    enc: *mut XComputeEncoder,
    indirect: *mut XBuffer,
    indirect_offset: u64,
    tx: u64,
    ty: u64,
    tz: u64,
) -> bool {
    guard(false, || {
        let threads = size3("threads per threadgroup", tx, ty, tz)?;
        let e = get_mut(enc)?;
        let indirect = get(indirect)?.buf();
        filling(&e.core, || e.enc.dispatch_threadgroups_with_indirect_buffer(indirect, indirect_offset, threads))?
            .map_err(rt("dispatch_threadgroups_with_indirect_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_dispatch_threads(
    enc: *mut XComputeEncoder,
    gx: u64,
    gy: u64,
    gz: u64,
    tx: u64,
    ty: u64,
    tz: u64,
) -> bool {
    guard(false, || {
        let grid = size3("threads per grid", gx, gy, gz)?;
        let threads = size3("threads per threadgroup", tx, ty, tz)?;
        let e = get_mut(enc)?;
        filling(&e.core, || e.enc.dispatch_threads(grid, threads))?.map_err(rt("dispatch_threads"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_update_fence(enc: *mut XComputeEncoder, fence: *mut Fence) -> bool {
    guard(false, || {
        get_mut(enc)?.enc.update_fence(get(fence)?).map_err(rt("compute update_fence"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_wait_fence(enc: *mut XComputeEncoder, fence: *mut Fence) -> bool {
    guard(false, || {
        get_mut(enc)?.enc.wait_for_fence(get(fence)?).map_err(rt("compute wait_for_fence"))?;
        Ok(true)
    })
}

/// `endEncoding`, and the handle's release.
#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_end(enc: *mut XComputeEncoder) -> bool {
    guard(false, || {
        take_box(enc)?.enc.end_encoding();
        Ok(true)
    })
}
