// SPDX-License-Identifier: GPL-2.0-or-later
//! C ABI bridge over `metal2vulkan` and `metal2vulkan-runtime` for xnulinux CPU Metal.
//!
//! The runtime is metal2vulkan's consumer-placed one: [`core`] does what it leaves to its consumer (the memory
//! buffers sit in, resource indices, when a released one may be handed out again); each other module is the C ABI of
//! one family of Metal objects.

mod core;
mod device;
mod buffers;
mod textures;
mod library;
mod pipelines;
mod commands;
mod compute;
mod render;
mod blit;
mod events;

pub use crate::core::{
    XBuffer, XCommandBuffer, XComputePipeline, XDevice, XQueue, XRenderPipeline, XSampler, XTexture,
};
pub use crate::library::XFunction;

use std::cell::RefCell;
use std::ffi::{c_char, CStr};
use std::sync::OnceLock;

thread_local! {
    static LAST_ERR: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) };
}

/// Whether every failed call is printed on stderr (`XNU_CPU_METAL_TRACE`).
pub(crate) fn trace_errors() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("XNU_CPU_METAL_TRACE").is_some())
}

/// A line on stderr. A failed write is left at that: `eprintln!` panics on one, and the host process may have no
/// stderr to write to (a sandboxed service), where a panic's unwind ends an arm64e process.
pub(crate) fn stderr_line(line: &str) {
    use std::io::Write;
    let _ = writeln!(std::io::stderr().lock(), "{line}");
}

pub(crate) fn set_error(msg: impl Into<String>) {
    let s = msg.into();
    if trace_errors() {
        stderr_line(&format!("xm2v: {s}"));
    }
    LAST_ERR.with(|cell| {
        let mut buf = cell.borrow_mut();
        buf.clear();
        buf.extend(s.bytes().filter(|&b| b != 0));
        buf.push(0);
    });
}

pub(crate) fn guard<T>(fallback: T, f: impl FnOnce() -> Result<T, String>) -> T {
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)) {
        Ok(Ok(v)) => v,
        Ok(Err(e)) => {
            set_error(e);
            fallback
        }
        Err(p) => {
            let msg = p
                .downcast_ref::<String>()
                .map(String::as_str)
                .or_else(|| p.downcast_ref::<&str>().copied())
                .unwrap_or("unknown panic");
            set_error(format!("panic: {msg}"));
            fallback
        }
    }
}

pub(crate) fn boxed<T>(v: T) -> *mut T {
    Box::into_raw(Box::new(v))
}

pub(crate) fn get<'a, T>(p: *const T) -> Result<&'a T, String> {
    unsafe { p.as_ref() }.ok_or_else(|| "null handle".to_string())
}

pub(crate) fn get_mut<'a, T>(p: *mut T) -> Result<&'a mut T, String> {
    unsafe { p.as_mut() }.ok_or_else(|| "null handle".to_string())
}

pub(crate) fn take_box<T>(p: *mut T) -> Result<Box<T>, String> {
    if p.is_null() {
        Err("null handle".to_string())
    } else {
        Ok(unsafe { Box::from_raw(p) })
    }
}

pub(crate) fn release<T>(p: *mut T) {
    if !p.is_null() {
        drop(unsafe { Box::from_raw(p) });
    }
}

pub(crate) fn copy_str(s: &str, out: *mut c_char, size: usize) -> usize {
    if !out.is_null() && size > 0 {
        let n = s.len().min(size - 1);
        unsafe {
            std::ptr::copy_nonoverlapping(s.as_ptr(), out.cast::<u8>(), n);
            *out.add(n) = 0;
        }
    }
    s.len()
}

pub(crate) fn cstr_opt(p: *const c_char) -> Option<String> {
    if p.is_null() {
        return None;
    }
    let s = unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned();
    if s.is_empty() {
        None
    } else {
        Some(s)
    }
}

pub(crate) fn raw_enum<T: TryFrom<u32>>(v: u64, what: &str) -> Result<T, String>
where
    T::Error: std::fmt::Debug,
{
    u32::try_from(v)
        .ok()
        .and_then(|x| T::try_from(x).ok())
        .ok_or_else(|| format!("invalid {what}: {v}"))
}


/* ---- C descriptor structs ---- */

#[repr(C)]
pub struct Xm2vTextureDesc {
    pub texture_type: u64,
    pub pixel_format: u64,
    pub width: u64,
    pub height: u64,
    pub depth: u64,
    pub mipmap_level_count: u64,
    pub sample_count: u64,
    pub array_length: u64,
    pub resource_options: u64,
    pub usage: u64,
    /// `MTLTextureSwizzleChannels`: a byte each, red lowest
    pub swizzle: u32,
}

#[repr(C)]
pub struct Xm2vColorAttachmentDesc {
    pub pixel_format: u64,
    pub blending_enabled: bool,
    pub rgb_blend_op: u64,
    pub alpha_blend_op: u64,
    pub src_rgb_blend: u64,
    pub dst_rgb_blend: u64,
    pub src_alpha_blend: u64,
    pub dst_alpha_blend: u64,
    pub write_mask: u64,
}

#[repr(C)]
pub struct Xm2vVertexAttribute {
    pub index: u32,
    pub format: u64,
    pub offset: u32,
    pub buffer_index: u32,
}

#[repr(C)]
pub struct Xm2vVertexLayout {
    pub index: u32,
    pub stride: u64,
    pub step_function: u64,
    pub step_rate: u32,
    pub dynamic_stride: bool,
}

#[repr(C)]
pub struct Xm2vRenderPipelineDesc {
    pub vertex_function: *mut XFunction,
    pub fragment_function: *mut XFunction,
    pub color_attachment_count: u32,
    pub color_attachments: [Xm2vColorAttachmentDesc; 8],
    pub depth_attachment_pixel_format: u64,
    pub stencil_attachment_pixel_format: u64,
    pub sample_count: u64,
    pub alpha_to_coverage: bool,
    pub alpha_to_one: bool,
    pub rasterization_enabled: bool,
    pub input_primitive_topology: u64,
    pub vertex_linked_functions: *const *mut XFunction,
    pub vertex_linked_function_count: u32,
    pub vertex_private_linked_functions: *const *mut XFunction,
    pub vertex_private_linked_function_count: u32,
    pub fragment_linked_functions: *const *mut XFunction,
    pub fragment_linked_function_count: u32,
    pub fragment_private_linked_functions: *const *mut XFunction,
    pub fragment_private_linked_function_count: u32,
    pub vertex_attributes: *const Xm2vVertexAttribute,
    pub vertex_attribute_count: u32,
    pub vertex_layouts: *const Xm2vVertexLayout,
    pub vertex_layout_count: u32,
}

/// One attachment of a render pass: its texture, what it resolves into, and its actions.
#[repr(C)]
pub struct Xm2vRenderPassAttachment {
    pub texture: *mut XTexture,
    pub level: u64,
    pub slice: u64,
    pub depth_plane: u64,
    pub resolve_texture: *mut XTexture,
    pub resolve_level: u64,
    pub resolve_slice: u64,
    pub resolve_depth_plane: u64,
    pub load_action: u64,
    pub store_action: u64,
    pub store_action_options: u64,
}

#[repr(C)]
pub struct Xm2vRenderPassColorAttachment {
    pub at: Xm2vRenderPassAttachment,
    pub clear_r: f64,
    pub clear_g: f64,
    pub clear_b: f64,
    pub clear_a: f64,
}

#[repr(C)]
pub struct Xm2vRenderPassDesc {
    pub color_attachment_count: u32,
    pub color_attachments: [Xm2vRenderPassColorAttachment; 8],
    pub depth: Xm2vRenderPassAttachment,
    pub clear_depth: f64,
    pub depth_resolve_filter: u64,
    pub stencil: Xm2vRenderPassAttachment,
    pub clear_stencil: u32,
    pub stencil_resolve_filter: u64,
    pub visibility_result_buffer: *mut XBuffer,
    pub render_target_array_length: u64,
    pub render_target_width: u64,
    pub render_target_height: u64,
    pub default_raster_sample_count: u64,
}

/// `MTLViewport`, as Metal lays it out.
#[repr(C)]
pub struct Xm2vViewport {
    pub x: f64,
    pub y: f64,
    pub w: f64,
    pub h: f64,
    pub znear: f64,
    pub zfar: f64,
}

/// `MTLScissorRect`, as Metal lays it out.
#[repr(C)]
pub struct Xm2vScissorRect {
    pub x: u64,
    pub y: u64,
    pub w: u64,
    pub h: u64,
}

#[repr(C)]
pub struct Xm2vSamplerDesc {
    pub min_filter: u64,
    pub mag_filter: u64,
    pub mip_filter: u64,
    pub s_address_mode: u64,
    pub t_address_mode: u64,
    pub r_address_mode: u64,
    pub max_anisotropy: u64,
    pub compare_function: u64,
    pub lod_min_clamp: f32,
    pub lod_max_clamp: f32,
    pub normalized_coordinates: bool,
}

#[repr(C)]
pub struct Xm2vStencilDesc {
    pub enabled: bool,
    pub stencil_compare_function: u64,
    pub stencil_failure_operation: u64,
    pub depth_failure_operation: u64,
    pub depth_stencil_pass_operation: u64,
    pub read_mask: u32,
    pub write_mask: u32,
}

#[repr(C)]
pub struct Xm2vDepthStencilDesc {
    pub depth_compare_function: u64,
    pub depth_write_enabled: bool,
    pub front_face_stencil: Xm2vStencilDesc,
    pub back_face_stencil: Xm2vStencilDesc,
}

/* ---- Error ---- */

#[no_mangle]
pub extern "C" fn xm2v_last_error() -> *const c_char {
    LAST_ERR.with(|cell| {
        let buf = cell.borrow();
        if buf.is_empty() {
            c"".as_ptr()
        } else {
            buf.as_ptr().cast::<c_char>()
        }
    })
}

