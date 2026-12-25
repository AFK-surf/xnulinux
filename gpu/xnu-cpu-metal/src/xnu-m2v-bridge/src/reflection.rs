// SPDX-License-Identifier: GPL-2.0-or-later
//! What a pipeline's functions bind, as JSON: an object per `MTLBinding` or `MTLType`, its keys the names of Metal's
//! properties, its enums Metal's numbers. A property that is nil is left out.

use metal2vulkan::reflection::{
    ArrayType, Binding, PointerType, StructType, TextureReferenceType,
};
use metal2vulkan_runtime::{ComputePipelineState, RenderPipelineState};
use serde_json::{json, Value};
use std::ffi::{c_char, CString};

use crate::{get, guard};

/// `v` with each of `more` that there is.
fn with<const N: usize>(mut v: Value, more: [(&str, Option<Value>); N]) -> Value {
    for (key, value) in more {
        if let Some(value) = value {
            v[key] = value;
        }
    }
    v
}

fn structure(s: &StructType) -> Value {
    let member = |m: &metal2vulkan::reflection::StructMember| {
        with(
            json!({"name": m.name(), "offset": m.offset(), "dataType": m.data_type().as_raw(),
                   "argumentIndex": m.argument_index()}),
            [
                ("structType", m.struct_type().map(structure)),
                ("arrayType", m.array_type().map(array)),
                ("textureReferenceType", m.texture_reference_type().map(texture)),
                ("pointerType", m.pointer_type().map(pointer)),
            ],
        )
    };
    json!({"members": s.members().iter().map(member).collect::<Vec<_>>()})
}

fn array(a: &ArrayType) -> Value {
    with(
        json!({"elementType": a.element_type().as_raw(), "arrayLength": a.array_length(), "stride": a.stride(),
               "argumentIndexStride": a.argument_index_stride()}),
        [
            ("elementStructType", a.element_struct_type().map(structure)),
            ("elementArrayType", a.element_array_type().map(array)),
            ("elementTextureReferenceType", a.element_texture_reference_type().map(texture)),
            ("elementPointerType", a.element_pointer_type().map(pointer)),
        ],
    )
}

fn pointer(p: &PointerType) -> Value {
    with(
        json!({"elementType": p.element_type().as_raw(), "access": p.access().as_raw(), "alignment": p.alignment(),
               "dataSize": p.data_size(), "elementIsArgumentBuffer": p.element_is_argument_buffer()}),
        [
            ("elementStructType", p.element_struct_type().map(structure)),
            ("elementArrayType", p.element_array_type().map(array)),
        ],
    )
}

fn texture(t: &TextureReferenceType) -> Value {
    json!({"textureDataType": t.texture_data_type().as_raw(), "textureType": t.texture_type().as_raw(),
           "access": t.access().as_raw(), "depthTexture": t.is_depth_texture()})
}

fn bindings(all: &[Binding]) -> Value {
    let one = |b: &Binding| {
        let mut v = json!({"name": b.name(), "type": b.binding_type().as_raw(), "access": b.access().as_raw(),
                           "index": b.index(), "used": b.is_used(), "argument": b.is_argument()});
        if let Some(t) = b.texture() {
            v["textureType"] = json!(t.texture_type().as_raw());
            v["textureDataType"] = json!(t.texture_data_type().as_raw());
            v["depthTexture"] = json!(t.is_depth_texture());
            v["arrayLength"] = json!(t.array_length());
        }
        if let Some(t) = b.threadgroup() {
            v["threadgroupMemoryAlignment"] = json!(t.threadgroup_memory_alignment());
            v["threadgroupMemoryDataSize"] = json!(t.threadgroup_memory_data_size());
        }
        if let Some(p) = b.object_payload() {
            v["objectPayloadAlignment"] = json!(p.object_payload_alignment());
            v["objectPayloadDataSize"] = json!(p.object_payload_data_size());
        }
        let Some(b) = b.buffer() else { return v };
        v["bufferAlignment"] = json!(b.buffer_alignment());
        v["bufferDataSize"] = json!(b.buffer_data_size());
        v["bufferDataType"] = json!(b.buffer_data_type().as_raw());
        with(
            v,
            [
                ("bufferStructType", b.buffer_struct_type().map(structure)),
                ("bufferPointerType", b.buffer_pointer_type().map(pointer)),
            ],
        )
    };
    all.iter().map(one).collect()
}

fn text(v: &Value) -> Result<*mut c_char, String> {
    Ok(CString::new(v.to_string()).map_err(|e| format!("reflection: {e}"))?.into_raw())
}

/// `{"bindings": [...]}`, or null with an error where metal2vulkan does not know what Metal answers.
#[no_mangle]
pub extern "C" fn xm2v_compute_pipeline_reflection(pso: *const ComputePipelineState) -> *mut c_char {
    guard(std::ptr::null_mut(), || {
        let r = get(pso)?.compiled_reflection().map_err(|e| format!("compute reflection: {e:?}"))?;
        text(&json!({"bindings": bindings(r.bindings())}))
    })
}

/// `{"vertexBindings": [...], "fragmentBindings": [...], ...}`, or null as above.
#[no_mangle]
pub extern "C" fn xm2v_render_pipeline_reflection(pso: *const RenderPipelineState) -> *mut c_char {
    guard(std::ptr::null_mut(), || {
        let r = get(pso)?.compiled_reflection().map_err(|e| format!("render reflection: {e:?}"))?;
        text(&json!({
            "vertexBindings": bindings(r.vertex_bindings()), "fragmentBindings": bindings(r.fragment_bindings()),
            "tileBindings": bindings(r.tile_bindings()), "objectBindings": bindings(r.object_bindings()),
            "meshBindings": bindings(r.mesh_bindings()),
        }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_string_release(s: *mut c_char) {
    if !s.is_null() {
        drop(unsafe { CString::from_raw(s) });
    }
}
