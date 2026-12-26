// SPDX-License-Identifier: GPL-2.0-or-later
//! Tessellation (patch draws and what they read), and vertex buffers whose stride the encoder gives.

use super::{get, get_mut, guard, raw_enum};
use metal2vulkan::pipeline::TessellationDescriptor;
use metal2vulkan_runtime::{Buffer, Function, RenderCommandEncoder};
use std::ffi::c_void;

/// The tessellation properties of `MTLRenderPipelineDescriptor`
#[repr(C)]
pub struct Xm2vTessellation {
    pub max_factor: u64,
    pub partition_mode: u64,
    pub factor_format: u64,
    pub factor_step_function: u64,
    pub output_winding_order: u64,
    pub control_point_index_type: u64,
    pub factor_scale_enabled: bool,
}

pub(super) fn descriptor(t: &Xm2vTessellation) -> Result<TessellationDescriptor, String> {
    let mut d = TessellationDescriptor::default();
    d.max_tessellation_factor = t.max_factor as u32;
    d.partition_mode = raw_enum(t.partition_mode, "TessellationPartitionMode")?;
    d.factor_format = raw_enum(t.factor_format, "TessellationFactorFormat")?;
    d.factor_step_function = raw_enum(t.factor_step_function, "TessellationFactorStepFunction")?;
    d.output_winding_order = raw_enum(t.output_winding_order, "Winding")?;
    d.control_point_index_type = raw_enum(t.control_point_index_type, "TessellationControlPointIndexType")?;
    d.factor_scale_enabled = t.factor_scale_enabled;
    Ok(d)
}

pub(super) fn optional<'a>(buffer: *const Buffer) -> Result<Option<&'a Buffer>, String> {
    Ok(if buffer.is_null() { None } else { Some(get(buffer)?) })
}

fn word(value: u64, what: &str) -> Result<u32, String> {
    u32::try_from(value).map_err(|_| format!("{what} {value} is too large"))
}

/// `patchType`: 0 for a function that is not a post-tessellation vertex function
#[no_mangle]
pub extern "C" fn xm2v_function_patch_type(function: *const Function) -> u64 {
    guard(0, || Ok(get(function)?.patch_type().map_err(|e| format!("patch_type: {e:?}"))? as u64))
}

/// `patchControlPointCount`: -1 for a function without one
#[no_mangle]
pub extern "C" fn xm2v_function_patch_control_point_count(function: *const Function) -> i64 {
    guard(-1, || {
        let count = get(function)?.patch_control_point_count().map_err(|e| format!("patch_control_point_count: {e:?}"))?;
        Ok(count.map_or(-1, i64::from))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_tessellation_factor_buffer(
    enc: *mut RenderCommandEncoder,
    buffer: *const Buffer,
    offset: u64,
    instance_stride: u64,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .set_tessellation_factor_buffer(optional(buffer)?, offset, instance_stride)
            .map_err(|e| format!("set_tessellation_factor_buffer: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_tessellation_factor_scale(enc: *mut RenderCommandEncoder, scale: f32) -> bool {
    guard(false, || {
        get_mut(enc)?.set_tessellation_factor_scale(scale);
        Ok(true)
    })
}

/// `drawPatches:`, or `drawIndexedPatches:` where there is a control point index buffer
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_draw_patches(
    enc: *mut RenderCommandEncoder,
    control_points: u64,
    start: u64,
    count: u64,
    patch_indices: *const Buffer,
    patch_indices_offset: u64,
    control_point_indices: *const Buffer,
    control_point_indices_offset: u64,
    instances: u64,
    base_instance: u64,
) -> bool {
    guard(false, || {
        let enc = get_mut(enc)?;
        let control_points = word(control_points, "numberOfPatchControlPoints")?;
        let (start, count) = (word(start, "patchStart")?, word(count, "patchCount")?);
        let (instances, base) = (word(instances, "instanceCount")?, word(base_instance, "baseInstance")?);
        let patches = optional(patch_indices)?;
        match optional(control_point_indices)? {
            None => enc.draw_patches(control_points, start, count, patches, patch_indices_offset, instances, base),
            Some(indices) => enc.draw_indexed_patches(
                control_points,
                start,
                count,
                patches,
                patch_indices_offset,
                indices,
                control_point_indices_offset,
                instances,
                base,
            ),
        }
        .map_err(|e| format!("draw_patches: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_draw_patches_indirect(
    enc: *mut RenderCommandEncoder,
    control_points: u64,
    patch_indices: *const Buffer,
    patch_indices_offset: u64,
    control_point_indices: *const Buffer,
    control_point_indices_offset: u64,
    indirect: *const Buffer,
    indirect_offset: u64,
) -> bool {
    guard(false, || {
        let enc = get_mut(enc)?;
        let control_points = word(control_points, "numberOfPatchControlPoints")?;
        let (patches, indirect) = (optional(patch_indices)?, get(indirect)?);
        match optional(control_point_indices)? {
            None => enc.draw_patches_indirect(control_points, patches, patch_indices_offset, indirect, indirect_offset),
            Some(indices) => enc.draw_indexed_patches_indirect(
                control_points,
                patches,
                patch_indices_offset,
                indices,
                control_point_indices_offset,
                indirect,
                indirect_offset,
            ),
        }
        .map_err(|e| format!("draw_patches_indirect: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_vertex_buffer_stride(
    enc: *mut RenderCommandEncoder,
    buffer: *const Buffer,
    offset: u64,
    stride: u64,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .set_vertex_buffer_with_stride(optional(buffer)?, offset, stride, index)
            .map_err(|e| format!("set_vertex_buffer_with_stride: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_vertex_bytes_stride(
    enc: *mut RenderCommandEncoder,
    bytes: *const c_void,
    len: usize,
    stride: u64,
    index: u32,
) -> bool {
    guard(false, || {
        let slice = if bytes.is_null() || len == 0 {
            &[]
        } else {
            // SAFETY: the caller's bytes, `len` of them, for the time of the call
            unsafe { std::slice::from_raw_parts(bytes.cast::<u8>(), len) }
        };
        get_mut(enc)?
            .set_vertex_bytes_with_stride(slice, stride, index)
            .map_err(|e| format!("set_vertex_bytes_with_stride: {e:?}"))?;
        Ok(true)
    })
}
