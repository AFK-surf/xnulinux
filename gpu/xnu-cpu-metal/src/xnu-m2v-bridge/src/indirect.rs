// SPDX-License-Identifier: GPL-2.0-or-later
//! Indirect command buffers: `MTLIndirectCommandBuffer`, its commands, and the encoders' calls that take one.

use super::{boxed, get, get_mut, guard, raw_enum, raw_opts, release};
use metal2vulkan::metal::{IndexType, IndirectCommandType, PrimitiveType, RenderStages, ResourceUsage};
use metal2vulkan_runtime::{
    ArgumentEncoder, BlitCommandEncoder, Buffer, ComputeCommandEncoder, ComputePipelineState, Device, Error,
    IndirectCommandBuffer, IndirectCommandBufferDescriptor, IndirectComputeCommand, IndirectRenderCommand, Origin,
    Region, RenderCommandEncoder, RenderPipelineState, ResourceRef, Size,
};
use std::ops::Range;

/// `MTLIndirectCommandBufferDescriptor`, of the commands the bridge's pipelines can run
#[repr(C)]
pub struct Xm2vIndirectDesc {
    pub command_types: u64,
    pub max_vertex_buffers: u32,
    pub max_fragment_buffers: u32,
    pub max_kernel_buffers: u32,
    pub max_kernel_threadgroup_memory: u32,
    pub inherit_pipeline_state: bool,
    pub inherit_buffers: bool,
    pub dynamic_stride: bool,
}

/// `MTLSize`
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Xm2vSize {
    pub width: u64,
    pub height: u64,
    pub depth: u64,
}

impl From<Xm2vSize> for Size {
    fn from(s: Xm2vSize) -> Size {
        Size::new(s.width, s.height, s.depth)
    }
}

fn range(location: u64, length: u64) -> Range<u64> {
    location..location.saturating_add(length)
}

/// `call` of `object`, or false with the error kept
fn did<T>(object: *const T, what: &str, call: impl FnOnce(&T) -> Result<(), Error>) -> bool {
    guard(false, || {
        call(get(object)?).map_err(|e| format!("{what}: {e:?}"))?;
        Ok(true)
    })
}

/// [`did`] for an encoder's call
fn encoded<T>(encoder: *mut T, what: &str, call: impl FnOnce(&mut T) -> Result<(), Error>) -> bool {
    guard(false, || {
        call(get_mut(encoder)?).map_err(|e| format!("{what}: {e:?}"))?;
        Ok(true)
    })
}

/* ---- The buffer ---- */

#[no_mangle]
pub extern "C" fn xm2v_indirect_new(
    dev: *const Device,
    desc: *const Xm2vIndirectDesc,
    count: u64,
    options: u64,
) -> *mut IndirectCommandBuffer {
    guard(std::ptr::null_mut(), || {
        let d = get(desc)?;
        let mut icb = IndirectCommandBufferDescriptor::new();
        icb.command_types = raw_enum::<IndirectCommandType>(d.command_types, "command types")?;
        icb.max_vertex_buffer_bind_count = d.max_vertex_buffers;
        icb.max_fragment_buffer_bind_count = d.max_fragment_buffers;
        icb.max_kernel_buffer_bind_count = d.max_kernel_buffers;
        icb.max_kernel_threadgroup_memory_bind_count = d.max_kernel_threadgroup_memory;
        icb.inherit_pipeline_state = d.inherit_pipeline_state;
        icb.inherit_buffers = d.inherit_buffers;
        icb.support_dynamic_attribute_stride = d.dynamic_stride;
        let icb = get(dev)?
            .new_indirect_command_buffer(&icb, count, raw_opts(options)?)
            .map_err(|e| format!("new_indirect_command_buffer: {e:?}"))?;
        Ok(boxed(icb))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_release(icb: *mut IndirectCommandBuffer) {
    release(icb);
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_size(icb: *const IndirectCommandBuffer) -> u64 {
    guard(0, || Ok(get(icb)?.size()))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_allocated_size(icb: *const IndirectCommandBuffer) -> u64 {
    guard(0, || Ok(get(icb)?.allocated_size()))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_gpu_resource_id(icb: *const IndirectCommandBuffer) -> u64 {
    guard(0, || Ok(get(icb)?.gpu_resource_id().0))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_reset(icb: *const IndirectCommandBuffer, location: u64, length: u64) -> bool {
    did(icb, "reset_with_range", |i| i.reset_with_range(range(location, length)))
}

/* ---- A render command ---- */

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_command(
    icb: *const IndirectCommandBuffer,
    index: u64,
) -> *mut IndirectRenderCommand {
    guard(std::ptr::null_mut(), || {
        let command = get(icb)?.indirect_render_command_at(index).map_err(|e| format!("render command: {e:?}"))?;
        Ok(boxed(command))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_command_release(c: *mut IndirectRenderCommand) {
    release(c);
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_set_pipeline(
    c: *const IndirectRenderCommand,
    pso: *const RenderPipelineState,
) -> bool {
    guard(false, || {
        let pso = get(pso)?;
        Ok(did(c, "set_render_pipeline_state", |c| c.set_render_pipeline_state(pso)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_set_vertex_buffer(
    c: *const IndirectRenderCommand,
    buf: *const Buffer,
    offset: u64,
    index: u32,
) -> bool {
    did(c, "set_vertex_buffer", |c| c.set_vertex_buffer(unsafe { buf.as_ref() }, offset, index))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_set_vertex_buffer_stride(
    c: *const IndirectRenderCommand,
    buf: *const Buffer,
    offset: u64,
    stride: u64,
    index: u32,
) -> bool {
    did(c, "set_vertex_buffer_with_stride", |c| {
        c.set_vertex_buffer_with_stride(unsafe { buf.as_ref() }, offset, stride, index)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_set_fragment_buffer(
    c: *const IndirectRenderCommand,
    buf: *const Buffer,
    offset: u64,
    index: u32,
) -> bool {
    did(c, "set_fragment_buffer", |c| c.set_fragment_buffer(unsafe { buf.as_ref() }, offset, index))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_draw(
    c: *const IndirectRenderCommand,
    prim: u64,
    vertex_start: u64,
    vertex_count: u64,
    instance_count: u64,
    base_instance: u64,
) -> bool {
    guard(false, || {
        let p: PrimitiveType = raw_enum(prim, "PrimitiveType")?;
        Ok(did(c, "draw_primitives", |c| {
            c.draw_primitives(p, vertex_start, vertex_count, instance_count, base_instance)
        }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_draw_indexed(
    c: *const IndirectRenderCommand,
    prim: u64,
    index_count: u64,
    index_type: u64,
    index_buf: *const Buffer,
    index_offset: u64,
    instance_count: u64,
    base_vertex: i64,
    base_instance: u64,
) -> bool {
    guard(false, || {
        let p: PrimitiveType = raw_enum(prim, "PrimitiveType")?;
        let t: IndexType = raw_enum(index_type, "IndexType")?;
        let ib = get(index_buf)?;
        Ok(did(c, "draw_indexed_primitives", |c| {
            c.draw_indexed_primitives(p, index_count, t, ib, index_offset, instance_count, base_vertex, base_instance)
        }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_set_barrier(c: *const IndirectRenderCommand, on: bool) -> bool {
    did(c, "barrier", |c| if on { c.set_barrier() } else { c.clear_barrier() })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_render_reset(c: *const IndirectRenderCommand) -> bool {
    did(c, "reset", IndirectRenderCommand::reset)
}

/* ---- A compute command ---- */

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_command(
    icb: *const IndirectCommandBuffer,
    index: u64,
) -> *mut IndirectComputeCommand {
    guard(std::ptr::null_mut(), || {
        let command = get(icb)?.indirect_compute_command_at(index).map_err(|e| format!("compute command: {e:?}"))?;
        Ok(boxed(command))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_command_release(c: *mut IndirectComputeCommand) {
    release(c);
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_set_pipeline(
    c: *const IndirectComputeCommand,
    pso: *const ComputePipelineState,
) -> bool {
    guard(false, || {
        let pso = get(pso)?;
        Ok(did(c, "set_compute_pipeline_state", |c| c.set_compute_pipeline_state(pso)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_set_buffer(
    c: *const IndirectComputeCommand,
    buf: *const Buffer,
    offset: u64,
    index: u32,
) -> bool {
    did(c, "set_kernel_buffer", |c| c.set_kernel_buffer(unsafe { buf.as_ref() }, offset, index))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_set_buffer_stride(
    c: *const IndirectComputeCommand,
    buf: *const Buffer,
    offset: u64,
    stride: u64,
    index: u32,
) -> bool {
    did(c, "set_kernel_buffer_with_stride", |c| {
        c.set_kernel_buffer_with_stride(unsafe { buf.as_ref() }, offset, stride, index)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_set_threadgroup_memory(
    c: *const IndirectComputeCommand,
    length: u32,
    index: u32,
) -> bool {
    did(c, "set_threadgroup_memory_length", |c| c.set_threadgroup_memory_length(length, index))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_set_stage_in_region(
    c: *const IndirectComputeCommand,
    x: u64,
    y: u64,
    z: u64,
    size: Xm2vSize,
) -> bool {
    did(c, "set_stage_in_region", |c| c.set_stage_in_region(Region { origin: Origin { x, y, z }, size: size.into() }))
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_dispatch(
    c: *const IndirectComputeCommand,
    threads: bool,
    grid: Xm2vSize,
    group: Xm2vSize,
) -> bool {
    did(c, "concurrent_dispatch", |c| {
        if threads {
            c.concurrent_dispatch_threads(grid.into(), group.into())
        } else {
            c.concurrent_dispatch_threadgroups(grid.into(), group.into())
        }
    })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_set_barrier(c: *const IndirectComputeCommand, on: bool) -> bool {
    did(c, "barrier", |c| if on { c.set_barrier() } else { c.clear_barrier() })
}

#[no_mangle]
pub extern "C" fn xm2v_indirect_compute_reset(c: *const IndirectComputeCommand) -> bool {
    did(c, "reset", IndirectComputeCommand::reset)
}

/* ---- The encoders' calls ---- */

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_execute(
    enc: *mut RenderCommandEncoder,
    icb: *const IndirectCommandBuffer,
    location: u64,
    length: u64,
) -> bool {
    guard(false, || {
        let icb = get(icb)?;
        Ok(encoded(enc, "render execute", |e| e.execute_commands_in_buffer(icb, range(location, length))))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_execute_indirect(
    enc: *mut RenderCommandEncoder,
    icb: *const IndirectCommandBuffer,
    ranges: *const Buffer,
    offset: u64,
) -> bool {
    guard(false, || {
        let (icb, ranges) = (get(icb)?, get(ranges)?);
        Ok(encoded(enc, "render execute(indirect)", |e| e.execute_commands_in_buffer_indirect(icb, ranges, offset)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_use_indirect(
    enc: *mut RenderCommandEncoder,
    icb: *const IndirectCommandBuffer,
    usage: u64,
    stages: u64,
) -> bool {
    guard(false, || {
        let u: ResourceUsage = raw_enum(usage, "ResourceUsage")?;
        let s: RenderStages = raw_enum(stages, "RenderStages")?;
        let icb = ResourceRef::IndirectCommandBuffer(get(icb)?);
        Ok(encoded(enc, "render use_indirect", |e| e.use_resource(icb, u, s)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_execute(
    enc: *mut ComputeCommandEncoder,
    icb: *const IndirectCommandBuffer,
    location: u64,
    length: u64,
) -> bool {
    guard(false, || {
        let icb = get(icb)?;
        Ok(encoded(enc, "compute execute", |e| e.execute_commands_in_buffer(icb, range(location, length))))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_execute_indirect(
    enc: *mut ComputeCommandEncoder,
    icb: *const IndirectCommandBuffer,
    ranges: *const Buffer,
    offset: u64,
) -> bool {
    guard(false, || {
        let (icb, ranges) = (get(icb)?, get(ranges)?);
        Ok(encoded(enc, "compute execute(indirect)", |e| e.execute_commands_in_buffer_indirect(icb, ranges, offset)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_use_indirect(
    enc: *mut ComputeCommandEncoder,
    icb: *const IndirectCommandBuffer,
    usage: u64,
) -> bool {
    guard(false, || {
        let u: ResourceUsage = raw_enum(usage, "ResourceUsage")?;
        let icb = ResourceRef::IndirectCommandBuffer(get(icb)?);
        Ok(encoded(enc, "compute use_indirect", |e| e.use_resource(icb, u)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_reset_indirect(
    enc: *mut BlitCommandEncoder,
    icb: *const IndirectCommandBuffer,
    location: u64,
    length: u64,
) -> bool {
    guard(false, || {
        let icb = get(icb)?;
        Ok(encoded(enc, "reset_commands_in_buffer", |e| e.reset_commands_in_buffer(icb, range(location, length))))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_copy_indirect(
    enc: *mut BlitCommandEncoder,
    source: *const IndirectCommandBuffer,
    location: u64,
    length: u64,
    destination: *const IndirectCommandBuffer,
    index: u64,
) -> bool {
    guard(false, || {
        let (source, destination) = (get(source)?, get(destination)?);
        Ok(encoded(enc, "copy_indirect_command_buffer", |e| {
            e.copy_indirect_command_buffer(source, range(location, length), destination, index)
        }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_indirect(
    enc: *const ArgumentEncoder,
    icb: *const IndirectCommandBuffer,
    index: u32,
) -> bool {
    did(enc, "set_indirect_command_buffer", |e| e.set_indirect_command_buffer(unsafe { icb.as_ref() }, index))
}
