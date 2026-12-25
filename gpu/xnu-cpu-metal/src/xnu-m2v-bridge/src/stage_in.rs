// SPDX-License-Identifier: GPL-2.0-or-later
//! The `[[stage_in]]` of a kernel: where its pipeline fetches the attributes, and the region and strides the encoder gives.

use super::indirect::Xm2vSize;
use super::patches::optional;
use super::{get, get_mut, guard, raw_enum, Xm2vVertexAttribute, Xm2vVertexLayout};
use metal2vulkan::pipeline::{StageInputAttributeDescriptor, StageInputDescriptor, StageInputLayoutDescriptor};
use metal2vulkan_runtime::{Buffer, ComputeCommandEncoder, Origin, Region};
use std::ffi::c_void;

/// `MTLStageInputOutputDescriptor`: the formats and step functions are its enums' (`MTLAttributeFormat`,
/// `MTLStepFunction`)
#[repr(C)]
pub struct Xm2vStageInput {
    pub attributes: *const Xm2vVertexAttribute,
    pub attribute_count: u32,
    pub layouts: *const Xm2vVertexLayout,
    pub layout_count: u32,
    pub index_type: u64,
    pub index_buffer_index: u32,
}

/// The caller's `count` values at `at`, for the time of the call
fn values<'a, T>(at: *const T, count: usize) -> &'a [T] {
    if at.is_null() || count == 0 {
        &[]
    } else {
        // SAFETY: the C interface's: `count` values at `at`
        unsafe { std::slice::from_raw_parts(at, count) }
    }
}

pub(super) fn descriptor(s: &Xm2vStageInput) -> Result<StageInputDescriptor, String> {
    let mut d = StageInputDescriptor::new();
    for a in values(s.attributes, s.attribute_count as usize) {
        let format = raw_enum(a.format, "AttributeFormat")?;
        d.attributes.insert(a.index, StageInputAttributeDescriptor::new(format, a.offset, a.buffer_index));
    }
    for l in values(s.layouts, s.layout_count as usize) {
        let mut layout = StageInputLayoutDescriptor::new((!l.dynamic_stride).then_some(l.stride as u32));
        layout.step_function = raw_enum(l.step_function, "StepFunction")?;
        layout.step_rate = l.step_rate;
        d.layouts.insert(l.index, layout);
    }
    d.index_type = raw_enum(s.index_type, "IndexType")?;
    d.index_buffer_index = s.index_buffer_index;
    Ok(d)
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_stage_in_region(
    enc: *mut ComputeCommandEncoder,
    x: u64,
    y: u64,
    z: u64,
    size: Xm2vSize,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .set_stage_in_region(Region { origin: Origin { x, y, z }, size: size.into() })
            .map_err(|e| format!("set_stage_in_region: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_stage_in_region_indirect(
    enc: *mut ComputeCommandEncoder,
    buffer: *const Buffer,
    offset: u64,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .set_stage_in_region_indirect(get(buffer)?, offset)
            .map_err(|e| format!("set_stage_in_region_indirect: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_buffer_stride(
    enc: *mut ComputeCommandEncoder,
    buffer: *const Buffer,
    offset: u64,
    stride: u64,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .set_buffer_with_stride(optional(buffer)?, offset, stride, index)
            .map_err(|e| format!("set_buffer_with_stride: {e:?}"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_encoder_set_bytes_stride(
    enc: *mut ComputeCommandEncoder,
    bytes: *const c_void,
    len: usize,
    stride: u64,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .set_bytes_with_stride(values(bytes.cast::<u8>(), len), stride, index)
            .map_err(|e| format!("set_bytes_with_stride: {e:?}"))?;
        Ok(true)
    })
}
