// SPDX-License-Identifier: GPL-2.0-or-later
//! What a pipeline's functions bind and what a function takes, as JSON: an object per `MTLBinding`, `MTLType`,
//! `MTLAttribute` or `MTLFunctionConstant`, its keys the names of Metal's properties, its enums Metal's numbers. A
//! property that is nil is left out.

use metal2vulkan::reflection::{
    ArrayType, Attribute, Binding, PointerType, StructType, TextureReferenceType,
};
use metal2vulkan_runtime::{ComputePipelineState, Function, RenderPipelineState};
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

fn attributes(all: Vec<Attribute>) -> Value {
    let one = |a: &Attribute| {
        json!({"name": a.name(), "attributeIndex": a.attribute_index(), "attributeType": a.attribute_type().as_raw(),
               "active": a.is_active(), "patchData": a.is_patch_data(),
               "patchControlPointData": a.is_patch_control_point_data()})
    };
    all.iter().map(one).collect()
}

/// `{"functionConstants": [...], "vertexAttributes": [...], "stageInputAttributes": [...]}`, or null as above.
#[no_mangle]
pub extern "C" fn xm2v_function_reflection(f: *const Function) -> *mut c_char {
    guard(std::ptr::null_mut(), || {
        let f = get(f)?;
        let failed = |e| format!("function reflection: {e:?}");
        let constants: Vec<Value> = f
            .function_constants_dictionary()
            .map_err(failed)?
            .values()
            .map(|c| json!({"name": c.name(), "type": c.data_type().as_raw(), "index": c.index(), "required": c.is_required()}))
            .collect();
        text(&with(
            json!({"functionConstants": constants}),
            [
                ("vertexAttributes", f.vertex_attributes().map_err(failed)?.map(attributes)),
                ("stageInputAttributes", f.stage_input_attributes().map_err(failed)?.map(attributes)),
            ],
        ))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_string_release(s: *mut c_char) {
    if !s.is_null() {
        drop(unsafe { CString::from_raw(s) });
    }
}
