// SPDX-License-Identifier: GPL-2.0-or-later
//! Compute and render pipeline states: made from the translator's descriptors, their constexpr
//! samplers numbered from the device's sampler indices, and their main pipelines made before the
//! call answers, as Metal compiles a state when it is made.
//!
//! A kernel past the runtime's stage bound is refused with a request the consumer's helper fills
//! (`Device::fill_stage`, `serve_stage`). The bridge runs inside the hosted program's process with
//! no helper executable beside it, and forking a process that holds a Vulkan driver (Venus's ring
//! and virtio-gpu context, the program's own threads) leaves the child unusable, so the helper is
//! a thread of this process ([`fill_stage`]): one at a time, nothing capped. That gives back what
//! the bound exists for: the compile's memory grows this process (with Venus, the host's render
//! server, where the compile runs), as every compile did before the bound.

use crate::core::{lock, rt, DevCore, Index, XComputePipeline, XDevice, XRenderPipeline};
use crate::library::{linked_functions, XFunction};
use crate::{boxed, get, guard, raw_enum, release, stderr_line, Xm2vRenderPipelineDesc};
use metal2vulkan::metal::{
    BlendFactor, BlendOperation, ColorWriteMask, PrimitiveTopologyClass, VertexFormat, VertexStepFunction,
};
use metal2vulkan::pipeline::{VertexAttributeDescriptor, VertexBufferLayoutDescriptor};
use metal2vulkan_runtime::{
    serve_stage, ColorAttachmentDescriptor, ComputePipelineDescriptor, DeviceOptions, Error, NumberedSampler,
    PixelFormat, Refusal, RenderPipelineDescriptor, StageBreach, StageFill, StageRequest, StageSource,
    VertexDescriptor,
};
use std::io::{self, Read, Write};
use std::sync::mpsc;
use std::sync::{Arc, Mutex};

/* ---- Sampler numbering ---- */

/// The sampler indices a state numbers its samplers at, one of the device's pool each, kept with
/// the state so they are given back after it.
struct Numbering<'a> {
    core: &'a Arc<DevCore>,
    taken: Vec<Index>,
    /// Why the pool gave no index: the call's error in place of the runtime's.
    short: Option<String>,
}

impl<'a> Numbering<'a> {
    fn new(core: &'a Arc<DevCore>) -> Numbering<'a> {
        Numbering { core, taken: Vec::new(), short: None }
    }

    fn ids(&mut self, numbered: &[NumberedSampler]) -> Result<Vec<u32>, Error> {
        let mut ids = Vec::with_capacity(numbered.len());
        for _ in numbered {
            match self.core.sampler_index() {
                Ok(index) => {
                    ids.push(index.value);
                    self.taken.push(index);
                }
                Err(e) => {
                    self.short = Some(format!("sampler indices of a pipeline state: {e}"));
                    // The runtime answers what this answers; `short` is the text the call reports.
                    return Err(Error::Refused(Refusal::SamplerIds { numbered: numbered.len(), given: ids.len() }));
                }
            }
        }
        Ok(ids)
    }

    /// The call's error: the pool's where it gave no index, else the runtime's, in its Debug form
    /// (as for a compute state), which the plugin reads a missing vertex attribute or color
    /// attachment from.
    fn error(&mut self, what: &str, e: Error) -> String {
        self.short.take().unwrap_or_else(|| format!("{what}: {e:?}"))
    }
}

/* ---- Kernels past the stage bound ---- */

/// One fill at a time: each is a compile the bound judged able to take the host's memory.
static FILLS: Mutex<()> = Mutex::new(());

/// The options the device was opened with (`device.rs`), which the helper's device must enable
/// alike: the defaults decide the enables, the cache directory and its bound none, and the helper
/// takes no directory.
fn stage_options() -> DeviceOptions {
    DeviceOptions::default()
}

/// Fills `request`'s stage entry: [`serve_stage`] on a thread of this process, its pipes channels
/// (an OS pipe whose reader is gone raises `SIGPIPE`, which the hosted process does not ignore).
/// A helper that ended before its reply is kept as [`StageBreach::Ended`], so its kernel is refused
/// from then on with no helper asked again, as the runtime asks of a consumer.
pub(crate) fn fill_stage(core: &Arc<DevCore>, request: &StageRequest) -> Result<(), String> {
    let _one = lock(&FILLS);
    let (to_helper, from_parent) = channel_pipe();
    let (to_parent, from_helper) = channel_pipe();
    let instance = core.instance.clone();
    let helper = std::thread::Builder::new()
        .name("xm2v-stage".into())
        .spawn(move || serve_stage(&instance, stage_options(), from_parent, to_parent))
        .map_err(|e| format!("kernel past the stage bound: helper thread: {e}"))?;
    let filled = core.dev.fill_stage(request, to_helper, from_helper);
    let served = helper.join();
    match filled {
        Ok(spans) => {
            stderr_line(&format!(
                "xm2v: compiled a kernel past the stage bound in-process (weight {}): device {} ms, compile {} ms",
                request.weight(),
                spans.device_nanos / 1_000_000,
                spans.compile_nanos / 1_000_000
            ));
            Ok(())
        }
        Err(StageFill::Ended) => {
            core.dev.record_stage_breach(request, StageBreach::Ended);
            let why = match served {
                Ok(Err(e)) => format!("{e}"),
                Ok(Ok(())) => "it gave no whole reply".into(),
                Err(_) => "it panicked".into(),
            };
            Err(format!("kernel past the stage bound ({request:?}): the helper ended before its reply ({why}); kept as a breach"))
        }
        Err(e) => Err(format!("kernel past the stage bound ({request:?}): {e}")),
    }
}

/// A one-way byte stream between two threads of this process.
fn channel_pipe() -> (ChanWrite, ChanRead) {
    let (tx, rx) = mpsc::channel();
    (ChanWrite(tx), ChanRead { rx, chunk: Vec::new(), at: 0 })
}

struct ChanWrite(mpsc::Sender<Vec<u8>>);

impl Write for ChanWrite {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.0.send(buf.to_vec()).map_err(|_| io::Error::from(io::ErrorKind::BrokenPipe))?;
        Ok(buf.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

/// Reads to the end once every writer is gone.
struct ChanRead {
    rx: mpsc::Receiver<Vec<u8>>,
    chunk: Vec<u8>,
    at: usize,
}

impl Read for ChanRead {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if out.is_empty() {
            return Ok(0);
        }
        while self.at == self.chunk.len() {
            match self.rx.recv() {
                Ok(chunk) => {
                    self.chunk = chunk;
                    self.at = 0;
                }
                Err(mpsc::RecvError) => return Ok(0),
            }
        }
        let n = out.len().min(self.chunk.len() - self.at);
        out[..n].copy_from_slice(&self.chunk[self.at..self.at + n]);
        self.at += n;
        Ok(n)
    }
}

/* ---- Compute pipelines ---- */

/// `make`'s answer once it is other than an unfilled stage, each stage it asks for filled once and
/// `make` run again: a compute state's creation, and a dispatch or `prepare_dispatch` of one, which
/// the runtime refuses alike until the stage is filled. Err: a fill that failed.
pub(crate) fn filling<T>(
    core: &Arc<DevCore>,
    mut make: impl FnMut() -> Result<T, Error>,
) -> Result<Result<T, Error>, String> {
    let mut filled: Vec<StageRequest> = Vec::new();
    loop {
        match make() {
            Err(Error::StageUnfilled(request)) => {
                if filled.contains(&request) {
                    return Err(format!("{request:?} unfilled again after its fill"));
                }
                fill_stage(core, &request)?;
                filled.push(request);
            }
            answer => return Ok(answer),
        }
    }
}

/// A compute state of `descriptor`, with its main pipeline made.
fn compute_pipeline(core: &Arc<DevCore>, descriptor: &ComputePipelineDescriptor) -> Result<XComputePipeline, String> {
    let mut short = None;
    let made = filling(core, || {
        let mut numbering = Numbering::new(core);
        let made = core.dev.new_compute_pipeline_state(descriptor, |s| numbering.ids(s));
        short = numbering.short.take();
        made.map(|state| (state, numbering.taken))
    })
    .map_err(|e| format!("compute pipeline: {e}"))?;
    let (state, taken) = made.map_err(|e| short.unwrap_or_else(|| format!("compute pipeline: {e:?}")))?;
    state.finish_pipeline().map_err(rt("compute pipeline: main pipeline"))?;
    Ok(XComputePipeline { state, _samplers: taken })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_pipeline_new(dev: *mut XDevice, f: *mut XFunction) -> *mut XComputePipeline {
    xm2v_compute_pipeline_new_with_linked(dev, f, std::ptr::null(), 0, std::ptr::null(), 0)
}

#[no_mangle]
pub extern "C" fn xm2v_compute_pipeline_new_with_linked(
    dev: *mut XDevice,
    f: *mut XFunction,
    linked_fns: *const *mut XFunction,
    linked_count: u32,
    private_fns: *const *mut XFunction,
    private_count: u32,
) -> *mut XComputePipeline {
    guard(std::ptr::null_mut(), || {
        let core = &get(dev)?.0;
        let linked = linked_functions(linked_fns, linked_count, private_fns, private_count)?;
        let kernel = get(f)?.stage(linked);
        let descriptor = ComputePipelineDescriptor::new(StageSource::Function(kernel));
        Ok(boxed(compute_pipeline(core, &descriptor)?))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_compute_pipeline_release(pso: *mut XComputePipeline) {
    release(pso);
}

#[no_mangle]
pub extern "C" fn xm2v_compute_pipeline_max_threads(pso: *const XComputePipeline) -> u64 {
    guard(0, || Ok(u64::from(get(pso)?.state.max_total_threads_per_threadgroup())))
}

#[no_mangle]
pub extern "C" fn xm2v_compute_pipeline_thread_width(pso: *const XComputePipeline) -> u64 {
    guard(0, || Ok(u64::from(get(pso)?.state.thread_execution_width())))
}

#[no_mangle]
pub extern "C" fn xm2v_compute_pipeline_static_tg_mem(pso: *const XComputePipeline) -> u64 {
    guard(0, || Ok(u64::from(get(pso)?.state.static_threadgroup_memory_length())))
}

/* ---- Render pipelines ---- */

fn render_descriptor(d: &Xm2vRenderPipelineDesc) -> Result<RenderPipelineDescriptor, String> {
    let vertex = get(d.vertex_function).map_err(|_| "render pipeline: no vertex function")?;
    let linked = linked_functions(
        d.vertex_linked_functions,
        d.vertex_linked_function_count,
        d.vertex_private_linked_functions,
        d.vertex_private_linked_function_count,
    )?;
    let mut rpd = RenderPipelineDescriptor::new(StageSource::Function(vertex.stage(linked)));
    // Without a fragment function its linked functions link into nothing, as in Metal.
    if let Some(fragment) = unsafe { d.fragment_function.as_ref() } {
        let linked = linked_functions(
            d.fragment_linked_functions,
            d.fragment_linked_function_count,
            d.fragment_private_linked_functions,
            d.fragment_private_linked_function_count,
        )?;
        rpd.fragment = Some(StageSource::Function(fragment.stage(linked)));
    }
    let count = d.color_attachment_count as usize;
    let attachments = d
        .color_attachments
        .get(..count)
        .ok_or_else(|| format!("render pipeline: {count} color attachments, at most {}", d.color_attachments.len()))?;
    for (i, ca) in attachments.iter().enumerate() {
        if ca.pixel_format == 0 {
            continue;
        }
        let mut cad = ColorAttachmentDescriptor::new(raw_enum::<PixelFormat>(ca.pixel_format, "MTLPixelFormat")?);
        cad.blending_enabled = ca.blending_enabled;
        if ca.blending_enabled {
            cad.rgb_blend_operation = raw_enum::<BlendOperation>(ca.rgb_blend_op, "MTLBlendOperation")?;
            cad.alpha_blend_operation = raw_enum::<BlendOperation>(ca.alpha_blend_op, "MTLBlendOperation")?;
            cad.source_rgb_blend_factor = raw_enum::<BlendFactor>(ca.src_rgb_blend, "MTLBlendFactor")?;
            cad.destination_rgb_blend_factor = raw_enum::<BlendFactor>(ca.dst_rgb_blend, "MTLBlendFactor")?;
            cad.source_alpha_blend_factor = raw_enum::<BlendFactor>(ca.src_alpha_blend, "MTLBlendFactor")?;
            cad.destination_alpha_blend_factor = raw_enum::<BlendFactor>(ca.dst_alpha_blend, "MTLBlendFactor")?;
        }
        cad.write_mask = raw_enum::<ColorWriteMask>(ca.write_mask, "MTLColorWriteMask")?;
        rpd.color_attachments[i] = Some(cad);
    }
    if d.depth_attachment_pixel_format != 0 {
        rpd.depth_format = Some(raw_enum(d.depth_attachment_pixel_format, "depth MTLPixelFormat")?);
    }
    if d.stencil_attachment_pixel_format != 0 {
        rpd.stencil_format = Some(raw_enum(d.stencil_attachment_pixel_format, "stencil MTLPixelFormat")?);
    }
    // 0 is the descriptor's default, 1.
    if d.sample_count > 1 {
        rpd.raster_sample_count =
            u32::try_from(d.sample_count).map_err(|_| format!("invalid sample count: {}", d.sample_count))?;
    }
    rpd.alpha_to_coverage = d.alpha_to_coverage;
    rpd.alpha_to_one = d.alpha_to_one;
    rpd.rasterization_enabled = d.rasterization_enabled;
    rpd.input_primitive_topology =
        raw_enum::<PrimitiveTopologyClass>(d.input_primitive_topology, "MTLPrimitiveTopologyClass")?;
    rpd.vertex_descriptor = vertex_descriptor(d)?;
    Ok(rpd)
}

/// The vertex descriptor, where the C side gives attributes or layouts.
fn vertex_descriptor(d: &Xm2vRenderPipelineDesc) -> Result<Option<VertexDescriptor>, String> {
    let attrs = c_slice(d.vertex_attributes, d.vertex_attribute_count, "vertex attributes")?;
    let layouts = c_slice(d.vertex_layouts, d.vertex_layout_count, "vertex layouts")?;
    if attrs.is_empty() && layouts.is_empty() {
        return Ok(None);
    }
    let mut vd = VertexDescriptor::new();
    for a in attrs {
        let format: VertexFormat = raw_enum(a.format, "MTLVertexFormat")?;
        vd.attributes.insert(a.index, VertexAttributeDescriptor::new(format, a.offset, a.buffer_index));
    }
    for l in layouts {
        let stride = if l.dynamic_stride {
            None
        } else {
            Some(u32::try_from(l.stride).map_err(|_| format!("vertex layout {}: invalid stride {}", l.index, l.stride))?)
        };
        let mut ld = VertexBufferLayoutDescriptor::new(stride);
        ld.step_function = raw_enum::<VertexStepFunction>(l.step_function, "MTLVertexStepFunction")?;
        ld.step_rate = l.step_rate;
        vd.layouts.insert(l.index, ld);
    }
    Ok(Some(vd))
}

fn c_slice<'a, T>(p: *const T, count: u32, what: &str) -> Result<&'a [T], String> {
    match (count, p.is_null()) {
        (0, _) => Ok(&[]),
        (_, true) => Err(format!("{what}: {count} listed and no array")),
        _ => Ok(unsafe { std::slice::from_raw_parts(p, count as usize) }),
    }
}

#[no_mangle]
pub extern "C" fn xm2v_render_pipeline_new(dev: *mut XDevice, desc: *const Xm2vRenderPipelineDesc) -> *mut XRenderPipeline {
    guard(std::ptr::null_mut(), || {
        let core = &get(dev)?.0;
        let descriptor = render_descriptor(get(desc)?)?;
        let mut numbering = Numbering::new(core);
        let made = core.dev.new_render_pipeline_state(&descriptor, |s| numbering.ids(s));
        let state = made.map_err(|e| numbering.error("render pipeline", e))?;
        state.finish_pipeline().map_err(rt("render pipeline: main pipeline"))?;
        Ok(boxed(XRenderPipeline { state, _samplers: numbering.taken }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_render_pipeline_release(pso: *mut XRenderPipeline) {
    release(pso);
}
