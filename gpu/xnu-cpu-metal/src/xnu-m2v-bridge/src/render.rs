// SPDX-License-Identifier: GPL-2.0-or-later
//! The render command encoder: the pass it renders into, the state and resources its draws read, and its draws.
//!
//! WindowServer encodes some 50 passes a frame and its main thread spends most of its time here, so the set and draw
//! calls allocate nothing and clone nothing on success: a failure's text is made only on the failure.

use crate::core::{rt, XBuffer, XCommandBuffer, XRenderPipeline, XSampler, XTexture};
use crate::{
    boxed, get, get_mut, guard, raw_enum, take_box, Xm2vRenderPassAttachment, Xm2vRenderPassDesc, Xm2vScissorRect,
    Xm2vViewport,
};
use metal2vulkan_runtime::{
    ClearColor, CullMode, DepthClipMode, DepthStencilState, Fence, IndexBuffer, IndexType, LoadAction,
    MultisampleDepthResolveFilter, MultisampleStencilResolveFilter, PrimitiveType, RenderCommandEncoder,
    RenderPassDescriptor, Resource, ScissorRect, StoreAction, TriangleFillMode, Viewport,
    VisibilityResultMode, Winding, MAX_COLOR_ATTACHMENTS,
};
use std::ffi::c_void;

/// `Xm2vRenderEncoder`.
pub struct XRenderEncoder(RenderCommandEncoder);

/* ---- Metal's raw values ---- */

/// `MTLLoadAction`.
fn raw_load(v: u64) -> Result<LoadAction, String> {
    match v {
        0 => Ok(LoadAction::DontCare),
        1 => Ok(LoadAction::Load),
        2 => Ok(LoadAction::Clear),
        _ => Err(format!("invalid MTLLoadAction: {v}")),
    }
}

/// `MTLStoreAction`.
fn raw_store(v: u64) -> Result<StoreAction, String> {
    match v {
        0 => Ok(StoreAction::DontCare),
        1 => Ok(StoreAction::Store),
        2 => Ok(StoreAction::MultisampleResolve),
        3 => Ok(StoreAction::StoreAndMultisampleResolve),
        4 => Ok(StoreAction::Unknown),
        5 => Ok(StoreAction::CustomSampleDepthStore),
        _ => Err(format!("invalid MTLStoreAction: {v}")),
    }
}

/// `MTLStoreActionOptions`, which the runtime has no field for. Its one option, `CustomSamplePositions` (1), stores
/// the samples as the pass's custom positions place them; a pass of this bridge has none (the descriptor carries no
/// sample positions, so the pass rasterizes at the device's standard ones), and every store keeps those, so the
/// option asks nothing more. Any other bit is not Metal's.
fn check_store_options(v: u64) -> Result<(), String> {
    if v & !1 != 0 {
        return Err(format!("invalid MTLStoreActionOptions: {v:#x}"));
    }
    Ok(())
}

/// `MTLMultisampleDepthResolveFilter`.
fn raw_depth_filter(v: u64) -> Result<MultisampleDepthResolveFilter, String> {
    match v {
        0 => Ok(MultisampleDepthResolveFilter::Sample0),
        1 => Ok(MultisampleDepthResolveFilter::Min),
        2 => Ok(MultisampleDepthResolveFilter::Max),
        _ => Err(format!("invalid MTLMultisampleDepthResolveFilter: {v}")),
    }
}

/// `MTLMultisampleStencilResolveFilter`.
fn raw_stencil_filter(v: u64) -> Result<MultisampleStencilResolveFilter, String> {
    match v {
        0 => Ok(MultisampleStencilResolveFilter::Sample0),
        1 => Ok(MultisampleStencilResolveFilter::DepthResolvedSample),
        _ => Err(format!("invalid MTLMultisampleStencilResolveFilter: {v}")),
    }
}

/// `MTLVisibilityResultMode`.
fn raw_visibility(v: u64) -> Result<VisibilityResultMode, String> {
    match v {
        0 => Ok(VisibilityResultMode::Disabled),
        1 => Ok(VisibilityResultMode::Boolean),
        2 => Ok(VisibilityResultMode::Counting),
        _ => Err(format!("invalid MTLVisibilityResultMode: {v}")),
    }
}

/// `MTLRenderStages` (`Vertex` 1, `Fragment` 2, `Tile` 4, `Object` 8, `Mesh` 16), checked and then unused: the
/// runtime orders a pass's work by its barriers, not by stage, and its fence and residency calls take none.
fn check_stages(v: u64) -> Result<(), String> {
    if v & !0x1f != 0 {
        return Err(format!("invalid MTLRenderStages: {v:#x}"));
    }
    Ok(())
}

fn u32_of(v: u64, what: &str) -> Result<u32, String> {
    u32::try_from(v).map_err(|_| format!("{what} {v} past 32 bits"))
}

/// An optional handle: null is none.
fn opt<'a, T>(p: *const T) -> Option<&'a T> {
    unsafe { p.as_ref() }
}

/// The bytes a `set*Bytes` call gives: none where `len` is 0.
fn bytes<'a>(p: *const c_void, len: usize, what: &str) -> Result<&'a [u8], String> {
    if len == 0 {
        return Ok(&[]);
    }
    if p.is_null() {
        return Err(format!("{what}: null bytes of length {len}"));
    }
    Ok(unsafe { std::slice::from_raw_parts(p.cast::<u8>(), len) })
}

/* ---- The pass ---- */

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_new(
    cb: *mut XCommandBuffer,
    desc: *const Xm2vRenderPassDesc,
) -> *mut XRenderEncoder {
    guard(std::ptr::null_mut(), || {
        let cb = get(cb)?;
        let d = get(desc)?;
        let mut rpd = RenderPassDescriptor::default();
        // The fields every kind of attachment has; `$a.texture` is not null.
        macro_rules! attachment {
            ($att:expr, $a:expr, $what:literal) => {{
                let a: &Xm2vRenderPassAttachment = $a;
                $att.texture = Some(get(a.texture)?.tex().clone());
                $att.level = u32_of(a.level, concat!($what, " level"))?;
                $att.slice = u32_of(a.slice, concat!($what, " slice"))?;
                if let Some(r) = opt(a.resolve_texture) {
                    $att.resolve_texture = Some(r.tex().clone());
                    $att.resolve_level = u32_of(a.resolve_level, concat!($what, " resolve level"))?;
                    $att.resolve_slice = u32_of(a.resolve_slice, concat!($what, " resolve slice"))?;
                    $att.resolve_depth_plane = u32_of(a.resolve_depth_plane, concat!($what, " resolve depth plane"))?;
                }
                $att.load_action = raw_load(a.load_action)?;
                $att.store_action = raw_store(a.store_action)?;
                check_store_options(a.store_action_options)?;
            }};
        }
        let count = (d.color_attachment_count as usize).min(MAX_COLOR_ATTACHMENTS);
        for (ca, att) in d.color_attachments[..count].iter().zip(rpd.color_attachments.iter_mut()) {
            if ca.at.texture.is_null() {
                continue;
            }
            attachment!(att, &ca.at, "color attachment");
            att.depth_plane = u32_of(ca.at.depth_plane, "color attachment depth plane")?;
            att.clear_color = ClearColor::new(ca.clear_r, ca.clear_g, ca.clear_b, ca.clear_a);
        }
        // A depth or stencil attachment's `depthPlane` is read of a 3D texture alone, which the runtime does not
        // attach as one (refused at the encoder's making), as Metal ignores it of every other type.
        if !d.depth.texture.is_null() {
            attachment!(rpd.depth_attachment, &d.depth, "depth attachment");
            rpd.depth_attachment.clear_depth = d.clear_depth;
            rpd.depth_attachment.depth_resolve_filter = raw_depth_filter(d.depth_resolve_filter)?;
        }
        if !d.stencil.texture.is_null() {
            attachment!(rpd.stencil_attachment, &d.stencil, "stencil attachment");
            rpd.stencil_attachment.clear_stencil = d.clear_stencil;
            rpd.stencil_attachment.stencil_resolve_filter = raw_stencil_filter(d.stencil_resolve_filter)?;
        }
        rpd.visibility_result_buffer = opt(d.visibility_result_buffer).map(|b: &XBuffer| b.buf().clone());
        rpd.render_target_array_length = u32_of(d.render_target_array_length, "render target array length")?;
        rpd.render_target_width = u32_of(d.render_target_width, "render target width")?;
        rpd.render_target_height = u32_of(d.render_target_height, "render target height")?;
        rpd.default_raster_sample_count = u32_of(d.default_raster_sample_count, "default raster sample count")?;
        let enc = cb.cb.render_command_encoder(&rpd).map_err(rt("render_command_encoder"))?;
        Ok(boxed(XRenderEncoder(enc)))
    })
}

/// `endEncoding`. The runtime's end cannot fail: what goes wrong in it fails the command buffer, whose status and
/// error its completion reports.
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_end(enc: *mut XRenderEncoder) -> bool {
    guard(false, || {
        take_box(enc)?.0.end_encoding();
        Ok(true)
    })
}

/// `setColorStoreAction:atIndex:`
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_color_store_action(
    enc: *mut XRenderEncoder,
    action: u64,
    index: u64,
) -> bool {
    guard(false, || {
        let index = usize::try_from(index).map_err(|_| format!("color attachment index {index}"))?;
        get_mut(enc)?.0.set_color_store_action(raw_store(action)?, index).map_err(rt("set_color_store_action"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_depth_store_action(enc: *mut XRenderEncoder, action: u64) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_depth_store_action(raw_store(action)?).map_err(rt("set_depth_store_action"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_stencil_store_action(enc: *mut XRenderEncoder, action: u64) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_stencil_store_action(raw_store(action)?).map_err(rt("set_stencil_store_action"))?;
        Ok(true)
    })
}

/// `setVisibilityResultMode:offset:`
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_visibility_result_mode(
    enc: *mut XRenderEncoder,
    mode: u64,
    offset: u64,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_visibility_result_mode(raw_visibility(mode)?, offset)
            .map_err(rt("set_visibility_result_mode"))?;
        Ok(true)
    })
}

/* ---- Fixed-function state ---- */

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_pipeline(enc: *mut XRenderEncoder, pso: *mut XRenderPipeline) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_render_pipeline_state(&get(pso)?.state).map_err(rt("set_render_pipeline_state"))?;
        Ok(true)
    })
}

/// `setDepthStencilState:`; null sets Metal's default state again.
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_depth_stencil(enc: *mut XRenderEncoder, ds: *mut DepthStencilState) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_depth_stencil_state(opt(ds)).map_err(rt("set_depth_stencil_state"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_stencil_reference_values(
    enc: *mut XRenderEncoder,
    front: u32,
    back: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_stencil_front_back_reference_value(front, back);
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_blend_color(
    enc: *mut XRenderEncoder,
    r: f32,
    g: f32,
    b: f32,
    a: f32,
) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_blend_color(r, g, b, a);
        Ok(true)
    })
}

/// The viewports and scissor rectangles Metal takes at once (`setViewports:count:`), the runtime's bound too.
const MAX_VIEWPORTS: usize = 16;

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_viewport(
    enc: *mut XRenderEncoder,
    x: f64,
    y: f64,
    w: f64,
    h: f64,
    znear: f64,
    zfar: f64,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_viewport(Viewport { origin_x: x, origin_y: y, width: w, height: h, znear, zfar })
            .map_err(rt("set_viewport"))?;
        Ok(true)
    })
}

/// `setViewports:count:`, through an array on the stack.
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_viewports(
    enc: *mut XRenderEncoder,
    viewports: *const Xm2vViewport,
    count: u64,
) -> bool {
    guard(false, || {
        if viewports.is_null() || count == 0 || count > MAX_VIEWPORTS as u64 {
            return Err(format!("set_viewports: {count} viewports, Metal takes 1 to {MAX_VIEWPORTS}"));
        }
        let given = unsafe { std::slice::from_raw_parts(viewports, count as usize) };
        let none = Viewport { origin_x: 0.0, origin_y: 0.0, width: 0.0, height: 0.0, znear: 0.0, zfar: 0.0 };
        let mut all = [none; MAX_VIEWPORTS];
        for (to, v) in all.iter_mut().zip(given) {
            *to = Viewport { origin_x: v.x, origin_y: v.y, width: v.w, height: v.h, znear: v.znear, zfar: v.zfar };
        }
        get_mut(enc)?.0.set_viewports(&all[..given.len()]).map_err(rt("set_viewports"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_scissor(enc: *mut XRenderEncoder, x: u64, y: u64, w: u64, h: u64) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_scissor_rect(ScissorRect { x, y, width: w, height: h });
        Ok(true)
    })
}

/// `setScissorRects:count:`, through an array on the stack.
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_scissor_rects(
    enc: *mut XRenderEncoder,
    rects: *const Xm2vScissorRect,
    count: u64,
) -> bool {
    guard(false, || {
        if rects.is_null() || count == 0 || count > MAX_VIEWPORTS as u64 {
            return Err(format!("set_scissor_rects: {count} rectangles, Metal takes 1 to {MAX_VIEWPORTS}"));
        }
        let given = unsafe { std::slice::from_raw_parts(rects, count as usize) };
        let mut all = [ScissorRect { x: 0, y: 0, width: 0, height: 0 }; MAX_VIEWPORTS];
        for (to, r) in all.iter_mut().zip(given) {
            *to = ScissorRect { x: r.x, y: r.y, width: r.w, height: r.h };
        }
        get_mut(enc)?.0.set_scissor_rects(&all[..given.len()]).map_err(rt("set_scissor_rects"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_depth_bias(
    enc: *mut XRenderEncoder,
    depth_bias: f32,
    slope_scale: f32,
    clamp: f32,
) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_depth_bias(depth_bias, slope_scale, clamp);
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_triangle_fill_mode(enc: *mut XRenderEncoder, mode: u64) -> bool {
    guard(false, || {
        let mode: TriangleFillMode = raw_enum(mode, "MTLTriangleFillMode")?;
        get_mut(enc)?.0.set_triangle_fill_mode(mode).map_err(rt("set_triangle_fill_mode"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_depth_clip_mode(enc: *mut XRenderEncoder, mode: u64) -> bool {
    guard(false, || {
        let mode: DepthClipMode = raw_enum(mode, "MTLDepthClipMode")?;
        get_mut(enc)?.0.set_depth_clip_mode(mode).map_err(rt("set_depth_clip_mode"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_cull_mode(enc: *mut XRenderEncoder, mode: u64) -> bool {
    guard(false, || {
        let mode: CullMode = raw_enum(mode, "MTLCullMode")?;
        get_mut(enc)?.0.set_cull_mode(mode);
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_front_facing_winding(enc: *mut XRenderEncoder, winding: u64) -> bool {
    guard(false, || {
        let winding: Winding = raw_enum(winding, "MTLWinding")?;
        get_mut(enc)?.0.set_front_facing_winding(winding);
        Ok(true)
    })
}

/* ---- Resources ---- */

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_vertex_buffer(
    enc: *mut XRenderEncoder,
    buf: *mut XBuffer,
    offset: u64,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_vertex_buffer(opt(buf).map(XBuffer::buf), offset, index)
            .map_err(rt("set_vertex_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_fragment_buffer(
    enc: *mut XRenderEncoder,
    buf: *mut XBuffer,
    offset: u64,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_fragment_buffer(opt(buf).map(XBuffer::buf), offset, index)
            .map_err(rt("set_fragment_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_vertex_bytes(
    enc: *mut XRenderEncoder,
    data: *const c_void,
    len: usize,
    index: u32,
) -> bool {
    guard(false, || {
        let data = bytes(data, len, "set_vertex_bytes")?;
        get_mut(enc)?.0.set_vertex_bytes(data, index).map_err(rt("set_vertex_bytes"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_fragment_bytes(
    enc: *mut XRenderEncoder,
    data: *const c_void,
    len: usize,
    index: u32,
) -> bool {
    guard(false, || {
        let data = bytes(data, len, "set_fragment_bytes")?;
        get_mut(enc)?.0.set_fragment_bytes(data, index).map_err(rt("set_fragment_bytes"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_vertex_texture(
    enc: *mut XRenderEncoder,
    tex: *mut XTexture,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_vertex_texture(opt(tex).map(XTexture::tex), index).map_err(rt("set_vertex_texture"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_fragment_texture(
    enc: *mut XRenderEncoder,
    tex: *mut XTexture,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?.0.set_fragment_texture(opt(tex).map(XTexture::tex), index).map_err(rt("set_fragment_texture"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_vertex_sampler(
    enc: *mut XRenderEncoder,
    samp: *mut XSampler,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_vertex_sampler_state(opt(samp).map(|s| &s.sampler), index)
            .map_err(rt("set_vertex_sampler_state"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_fragment_sampler(
    enc: *mut XRenderEncoder,
    samp: *mut XSampler,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_fragment_sampler_state(opt(samp).map(|s| &s.sampler), index)
            .map_err(rt("set_fragment_sampler_state"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_vertex_sampler_lod(
    enc: *mut XRenderEncoder,
    samp: *mut XSampler,
    lod_min: f32,
    lod_max: f32,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_vertex_sampler_state_with_lod_clamps(opt(samp).map(|s| &s.sampler), lod_min, lod_max, index)
            .map_err(rt("set_vertex_sampler_state_with_lod_clamps"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_set_fragment_sampler_lod(
    enc: *mut XRenderEncoder,
    samp: *mut XSampler,
    lod_min: f32,
    lod_max: f32,
    index: u32,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .0
            .set_fragment_sampler_state_with_lod_clamps(opt(samp).map(|s| &s.sampler), lod_min, lod_max, index)
            .map_err(rt("set_fragment_sampler_state_with_lod_clamps"))?;
        Ok(true)
    })
}

/// `useResource:usage:stages:` of a buffer. A usage of no bits declares no access, in the runtime as in Metal; the
/// runtime's `ResourceUsage` cannot hold it, so nothing is called (what the runtime would have done besides, keep
/// the buffer until the command buffer retires, the plugin does: it retains every resource it is given).
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_use_buffer(
    enc: *mut XRenderEncoder,
    buf: *mut XBuffer,
    usage: u64,
    stages: u64,
) -> bool {
    guard(false, || {
        check_stages(stages)?;
        let buf = get(buf)?;
        let enc = get_mut(enc)?;
        if let Some(usage) = crate::compute::resource_usage(usage)? {
            enc.0.use_resource(Resource::Buffer(buf.buf()), usage).map_err(rt("render use_resource(buffer)"))?;
        }
        Ok(true)
    })
}

/// `useResource:usage:stages:` of a texture, as [`xm2v_render_encoder_use_buffer`].
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_use_texture(
    enc: *mut XRenderEncoder,
    tex: *mut XTexture,
    usage: u64,
    stages: u64,
) -> bool {
    guard(false, || {
        check_stages(stages)?;
        let tex = get(tex)?;
        let enc = get_mut(enc)?;
        if let Some(usage) = crate::compute::resource_usage(usage)? {
            enc.0.use_resource(Resource::Texture(tex.tex()), usage).map_err(rt("render use_resource(texture)"))?;
        }
        Ok(true)
    })
}

/// `updateFence:afterStages:`: the runtime orders by the pass's barriers and takes no stages.
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_update_fence(
    enc: *mut XRenderEncoder,
    fence: *mut Fence,
    after_stages: u64,
) -> bool {
    guard(false, || {
        check_stages(after_stages)?;
        get_mut(enc)?.0.update_fence(get(fence)?).map_err(rt("render update_fence"))?;
        Ok(true)
    })
}

/// `waitForFence:beforeStages:`, as [`xm2v_render_encoder_update_fence`].
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_wait_fence(
    enc: *mut XRenderEncoder,
    fence: *mut Fence,
    before_stages: u64,
) -> bool {
    guard(false, || {
        check_stages(before_stages)?;
        get_mut(enc)?.0.wait_for_fence(get(fence)?).map_err(rt("render wait_for_fence"))?;
        Ok(true)
    })
}

/* ---- Draws ---- */

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_draw_primitives(
    enc: *mut XRenderEncoder,
    prim: u64,
    vertex_start: u64,
    vertex_count: u64,
    instance_count: u64,
    base_instance: u64,
) -> bool {
    guard(false, || {
        let prim: PrimitiveType = raw_enum(prim, "MTLPrimitiveType")?;
        get_mut(enc)?
            .0
            .draw_primitives(
                prim,
                u32_of(vertex_start, "vertex start")?,
                u32_of(vertex_count, "vertex count")?,
                u32_of(instance_count, "instance count")?,
                u32_of(base_instance, "base instance")?,
            )
            .map_err(rt("draw_primitives"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_encoder_draw_indexed_primitives(
    enc: *mut XRenderEncoder,
    prim: u64,
    index_count: u64,
    index_type: u64,
    index_buf: *mut XBuffer,
    index_offset: u64,
    instance_count: u64,
    base_vertex: i64,
    base_instance: u64,
) -> bool {
    guard(false, || {
        let prim: PrimitiveType = raw_enum(prim, "MTLPrimitiveType")?;
        let indices = IndexBuffer {
            buffer: get(index_buf)?.buf(),
            offset: index_offset,
            index_type: raw_enum::<IndexType>(index_type, "MTLIndexType")?,
        };
        let base_vertex = i32::try_from(base_vertex).map_err(|_| format!("base vertex {base_vertex} past 32 bits"))?;
        get_mut(enc)?
            .0
            .draw_indexed_primitives(
                prim,
                u32_of(index_count, "index count")?,
                indices,
                u32_of(instance_count, "instance count")?,
                base_vertex,
                u32_of(base_instance, "base instance")?,
            )
            .map_err(rt("draw_indexed_primitives"))?;
        Ok(true)
    })
}

/// `drawPrimitives:indirectBuffer:indirectBufferOffset:`
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_draw_primitives_indirect(
    enc: *mut XRenderEncoder,
    prim: u64,
    indirect: *mut XBuffer,
    indirect_offset: u64,
) -> bool {
    guard(false, || {
        let prim: PrimitiveType = raw_enum(prim, "MTLPrimitiveType")?;
        get_mut(enc)?
            .0
            .draw_primitives_indirect(prim, get(indirect)?.buf(), indirect_offset)
            .map_err(rt("draw_primitives_indirect"))?;
        Ok(true)
    })
}

/// `drawIndexedPrimitives:indexType:indexBuffer:indexBufferOffset:indirectBuffer:indirectBufferOffset:`
#[no_mangle]
pub extern "C" fn xm2v_render_encoder_draw_indexed_primitives_indirect(
    enc: *mut XRenderEncoder,
    prim: u64,
    index_type: u64,
    index_buf: *mut XBuffer,
    index_offset: u64,
    indirect: *mut XBuffer,
    indirect_offset: u64,
) -> bool {
    guard(false, || {
        let prim: PrimitiveType = raw_enum(prim, "MTLPrimitiveType")?;
        let indices = IndexBuffer {
            buffer: get(index_buf)?.buf(),
            offset: index_offset,
            index_type: raw_enum::<IndexType>(index_type, "MTLIndexType")?,
        };
        get_mut(enc)?
            .0
            .draw_indexed_primitives_indirect(prim, indices, get(indirect)?.buf(), indirect_offset)
            .map_err(rt("draw_indexed_primitives_indirect"))?;
        Ok(true)
    })
}
