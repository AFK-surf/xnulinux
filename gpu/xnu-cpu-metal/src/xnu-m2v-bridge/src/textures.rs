// SPDX-License-Identifier: GPL-2.0-or-later
//! Textures (the device's, over a buffer, over an IOSurface's pages, views), their bytes, and the two states made
//! beside them: samplers and depth/stencil states.
//!
//! Every texture shaders reach takes a texture index the bridge hands out (`DevCore::texture_index`), and every
//! sampler state a sampler index; the runtime takes an index exactly where shaders reach the texture, so the bridge
//! asks the same question first ([`reached`]).

use crate::core::{rt, DevCore, Index, TextureInner, XBuffer, XDevice, XSampler, XTexture, PLACE_ALIGN};
use crate::{boxed, get, guard, raw_enum, release, Xm2vDepthStencilDesc, Xm2vSamplerDesc, Xm2vStencilDesc, Xm2vTextureDesc};
use metal2vulkan::metal::format::{self as formats, YCbCrReads};
use metal2vulkan::metal::{
    CompareFunction, PixelFormat, SamplerAddressMode, SamplerMinMagFilter, SamplerMipFilter, StencilOperation,
    TextureSwizzle, TextureSwizzleChannels, TextureType, TextureUsage,
};
use metal2vulkan_runtime::{
    BlitOption, BufferLayout, DepthStencilDescriptor, DepthStencilState, HostBytes, MemoryClass,
    Region, SamplerDescriptor, StencilDescriptor, StorageMode, Texture, TextureDescriptor, TextureLevelQuery,
    TexturePlace, YCbCrMatrix, YCbCrRange,
};
use std::ffi::{c_char, c_void, CStr};
use std::sync::Arc;

/* ---- Descriptors ---- */

fn u32_of(v: u64, what: &str) -> Result<u32, String> {
    u32::try_from(v).map_err(|_| format!("{what} {v} past 32 bits"))
}

/// `MTLStorageMode` from `MTLResourceOptions` (bits 4 to 7). The cache mode and hazard tracking bits are not the
/// runtime's: a texture has no field for them.
fn storage_mode(options: u64) -> Result<StorageMode, String> {
    match (options >> 4) & 0xf {
        0 => Ok(StorageMode::Shared),
        1 => Ok(StorageMode::Managed),
        2 => Ok(StorageMode::Private),
        3 => Ok(StorageMode::Memoryless),
        m => Err(format!("resource options {options:#x}: storage mode {m}")),
    }
}

/// `MTLTextureSwizzleChannels` as the header packs it: a byte each, red lowest.
fn swizzle_channels(v: u32) -> Result<TextureSwizzleChannels, String> {
    let one = |shift: u32| raw_enum::<TextureSwizzle>(u64::from((v >> shift) & 0xff), "TextureSwizzle");
    Ok(TextureSwizzleChannels { red: one(0)?, green: one(8)?, blue: one(16)?, alpha: one(24)? })
}

/// The runtime's descriptor of the C one. Extents, levels, samples and slices of 0 are taken as 1, as the bridge
/// always has: the plugin fills them from an `MTLTextureDescriptor`, whose defaults are 1.
fn build_texture_descriptor(d: &Xm2vTextureDesc) -> Result<TextureDescriptor, String> {
    let mut td = TextureDescriptor::new(
        raw_enum(d.texture_type, "TextureType")?,
        raw_enum(d.pixel_format, "PixelFormat")?,
        u32_of(d.width.max(1), "width")?,
        u32_of(d.height.max(1), "height")?,
    );
    td.depth = u32_of(d.depth.max(1), "depth")?;
    td.mipmap_level_count = u32_of(d.mipmap_level_count.max(1), "mipmap level count")?;
    td.sample_count = u32_of(d.sample_count.max(1), "sample count")?;
    td.array_length = u32_of(d.array_length.max(1), "array length")?;
    td.usage = raw_enum::<TextureUsage>(d.usage, "TextureUsage")?;
    td.storage_mode = storage_mode(d.resource_options)?;
    // `getBytes` reads the samples of a texture of any usage (`get_samples`), which the runtime's kernel reads as a
    // shader does.
    if td.sample_count > 1 && !td.usage.is_empty() && !matches!(td.storage_mode, StorageMode::Memoryless) {
        td.usage = td.usage | TextureUsage::SHADER_READ;
    }
    td.swizzle = swizzle_channels(d.swizzle)?;
    Ok(td)
}

/// Whether shaders reach a texture of `pf` made with `usage`, the runtime's own rule (`Refusal::TextureIndex`): read
/// or written, or a colour render target, which a fragment function reads through its attachment. Metal's unknown
/// usage (no bits) is every usage, and the private bit `BlockWritesOnly` a write. A texture shaders reach takes an
/// index; one they do not (a depth or stencil target never read) is refused one, and answers index 0 as its
/// `gpuResourceID`, which no shader reads.
fn reached(pf: PixelFormat, usage: TextureUsage) -> bool {
    let usage = match usage.is_empty() {
        true => TextureUsage::SHADER_READ | TextureUsage::SHADER_WRITE | TextureUsage::RENDER_TARGET,
        false if usage.contains(TextureUsage::BLOCK_WRITES_ONLY) => usage | TextureUsage::SHADER_WRITE,
        false => usage,
    };
    usage.intersects(TextureUsage::SHADER_READ | TextureUsage::SHADER_WRITE)
        || (usage.contains(TextureUsage::RENDER_TARGET) && !formats::is_depth_stencil(pf))
}

/// A texture index where shaders reach a texture of `pf` and `usage`, none where they do not.
fn index_for(dev: &Arc<DevCore>, pf: PixelFormat, usage: TextureUsage) -> Result<Option<Index>, String> {
    if reached(pf, usage) {
        dev.texture_index().map(Some)
    } else {
        Ok(None)
    }
}

fn texture_handle(
    tex: Texture,
    index: Option<Index>,
    buffer: Option<XBuffer>,
    parent: Option<XTexture>,
    dev: Arc<DevCore>,
    options: u64,
) -> *mut XTexture {
    boxed(XTexture(Arc::new(TextureInner { tex, index, buffer, parent, dev, options })))
}

/* ---- Textures ---- */

#[no_mangle]
pub extern "C" fn xm2v_texture_new(dev: *mut XDevice, desc: *const Xm2vTextureDesc) -> *mut XTexture {
    guard(std::ptr::null_mut(), || {
        let core = &get(dev)?.0;
        let d = get(desc)?;
        let td = build_texture_descriptor(d)?;
        let index = index_for(core, td.pixel_format, td.usage)?;
        let tex = core.dev.new_texture(&td, index.as_ref().map(|i| i.value)).map_err(rt("new_texture"))?;
        Ok(texture_handle(tex, index, None, None, Arc::clone(core), d.resource_options))
    })
}

/// A view of `tex`, at an index of its own where shaders reach it: the view's usage is the texture's.
fn new_view(
    tex: *mut XTexture,
    pixel_format: u64,
    texture_type: u64,
    [level_start, level_len, slice_start, slice_len]: [u64; 4],
    swizzle: Option<u32>,
) -> Result<*mut XTexture, String> {
    let parent = get(tex)?;
    let pf: PixelFormat = raw_enum(pixel_format, "PixelFormat")?;
    let tt: TextureType = raw_enum(texture_type, "TextureType")?;
    let levels = u32_of(level_start, "level")?..u32_of(level_start.saturating_add(level_len), "level end")?;
    let slices = u32_of(slice_start, "slice")?..u32_of(slice_start.saturating_add(slice_len), "slice end")?;
    let core = &parent.0.dev;
    let index = index_for(core, pf, parent.tex().descriptor().usage)?;
    let at = index.as_ref().map(|i| i.value);
    let view = match swizzle {
        None => parent.tex().new_texture_view(pf, tt, levels, slices, at).map_err(rt("new_texture_view"))?,
        Some(s) => parent
            .tex()
            .new_texture_view_with_swizzle(pf, tt, levels, slices, swizzle_channels(s)?, at)
            .map_err(rt("new_texture_view_with_swizzle"))?,
    };
    Ok(texture_handle(view, index, None, Some(parent.clone()), Arc::clone(core), parent.0.options))
}

#[no_mangle]
pub extern "C" fn xm2v_texture_new_view(
    tex: *mut XTexture,
    pixel_format: u64,
    texture_type: u64,
    level_start: u64,
    level_len: u64,
    slice_start: u64,
    slice_len: u64,
) -> *mut XTexture {
    guard(std::ptr::null_mut(), || {
        new_view(tex, pixel_format, texture_type, [level_start, level_len, slice_start, slice_len], None)
    })
}

/// `newTextureViewWithPixelFormat:textureType:levels:slices:swizzle:`
#[no_mangle]
pub extern "C" fn xm2v_texture_new_view_with_swizzle(
    tex: *mut XTexture,
    pixel_format: u64,
    texture_type: u64,
    level_start: u64,
    level_len: u64,
    slice_start: u64,
    slice_len: u64,
    swizzle: u32,
) -> *mut XTexture {
    guard(std::ptr::null_mut(), || {
        new_view(tex, pixel_format, texture_type, [level_start, level_len, slice_start, slice_len], Some(swizzle))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_texture_release(tex: *mut XTexture) {
    release(tex);
}

#[no_mangle]
pub extern "C" fn xm2v_texture_gpu_resource_id(tex: *const XTexture) -> u64 {
    guard(0, || Ok(get(tex)?.tex().gpu_resource_id().to_bits()))
}

/// The bytes `replaceRegion:` and `getBytes:` touch for a region of `[w, h, d]` texels of a texture of `pf`: those
/// calls give no length. A pitch of 0 means the bytes themselves.
fn region_bytes(core: &DevCore, pf: PixelFormat, [w, h, d]: [u64; 3], bytes_per_row: u64, bytes_per_image: u64) -> u64 {
    let format = u64::from(u32::from(pf));
    let info = core.dev.texture_level_info(&TextureLevelQuery::plane_2d(format, w.max(1), h.max(1)));
    let rows = info.blocks_down.max(1);
    let row = info.blocks_across * info.bytes_per_block;
    let pitch = if bytes_per_row == 0 { row } else { bytes_per_row };
    let image = pitch * (rows - 1) + row;
    let step = if bytes_per_image == 0 { pitch * rows } else { bytes_per_image };
    step * (d.max(1) - 1) + image
}

fn region(origin: [u64; 3], size: [u64; 3]) -> Result<Region, String> {
    let [x, y, z] = origin;
    let [w, h, d] = size;
    Ok(Region {
        origin: [u32_of(x, "region x")?, u32_of(y, "region y")?, u32_of(z, "region z")?],
        size: [u32_of(w, "region width")?, u32_of(h, "region height")?, u32_of(d, "region depth")?],
    })
}

#[no_mangle]
pub extern "C" fn xm2v_texture_replace_region(
    tex: *const XTexture,
    x: u64,
    y: u64,
    z: u64,
    w: u64,
    h: u64,
    d: u64,
    mip_level: u64,
    slice: u64,
    bytes: *const c_void,
    bytes_per_row: u64,
    bytes_per_image: u64,
) -> bool {
    guard(false, || {
        let t = get(tex)?;
        if bytes.is_null() {
            return Err("null bytes".to_string());
        }
        let pf = t.tex().descriptor().pixel_format;
        let total = region_bytes(&t.0.dev, pf, [w, h, d], bytes_per_row, bytes_per_image);
        let total = usize::try_from(total).map_err(|_| format!("replace_region: {total} bytes"))?;
        // SAFETY: the caller's bytes hold the region at its pitches (Metal's contract); the runtime reads them in
        // place, once, during the call.
        let src = unsafe { HostBytes::from_raw(bytes.cast::<u8>(), total) };
        let region = region([x, y, z], [w, h, d])?;
        let (level, slice) = (u32_of(mip_level, "level")?, u32_of(slice, "slice")?);
        t.tex().replace_region(region, level, slice, src, bytes_per_row, bytes_per_image).map_err(rt("replace_region"))?;
        Ok(true)
    })
}

/// `getBytes` of a multisampled texture: each pixel's samples one after another, a row every `bytes_per_row` (with 0,
/// each row over the one before), a combined depth/stencil format its depth alone, whatever the storage mode
/// (measured on an M4 Max, macOS 27.2). The runtime moves samples out of an image by a blit alone, and only of the
/// formats its own kernel copies: a stencil, a 16-bit or 32-bit float depth, `RGBA8Unorm` and `BGRA8Unorm` (it refuses
/// the others, saying which).
fn get_samples(
    t: &XTexture,
    out: *mut u8,
    bytes_per_row: u64,
    [x, y, w, h]: [u64; 4],
    level: u64,
    slice: u64,
) -> Result<(), String> {
    if w == 0 || h == 0 {
        return Ok(());
    }
    let core = &t.0.dev;
    let d = t.tex().descriptor();
    let (texel, option) = match d.pixel_format {
        PixelFormat::Depth32FloatStencil8 => (4, BlitOption::DepthFromDepthStencil),
        format => {
            let format = u64::from(u32::from(format));
            (core.dev.texture_level_info(&TextureLevelQuery::plane_2d(format, 1, 1)).bytes_per_block, BlitOption::None)
        }
    };
    let row = w * u64::from(d.sample_count) * texel;
    let len = row * h;
    // Declared before the buffer, so it is given back after the buffer goes.
    let placement = core.place(MemoryClass::Shared, len, PLACE_ALIGN)?;
    let buf = core.dev.new_buffer(placement.block_id(), placement.offset, len, None).map_err(rt("get_bytes: new_buffer"))?;
    let from = TexturePlace {
        slice: u32_of(slice, "slice")?,
        level: u32_of(level, "level")?,
        origin: [u32_of(x, "region x")?, u32_of(y, "region y")?, 0],
    };
    let size = [u32_of(w, "region width")?, u32_of(h, "region height")?, 1];
    let layout = BufferLayout { offset: 0, bytes_per_row: row, bytes_per_image: len };
    crate::commands::blit_now(core, |enc| {
        enc.copy_from_texture_to_buffer_with_options(t.tex(), from, size, &buf, layout, option)
            .map_err(rt("copy_from_texture_to_buffer"))
    })
    .map_err(|e| format!("get_bytes: {e}"))?;
    let src = buf.contents().ok_or("get_bytes: the samples' buffer has no contents")?.as_ptr().cast_const();
    for r in 0..h {
        // SAFETY: the buffer holds `h` rows of `row` bytes; the caller's bytes hold each row at `bytes_per_row`.
        unsafe { std::ptr::copy(src.add((r * row) as usize), out.add((r * bytes_per_row) as usize), row as usize) };
    }
    Ok(())
}

#[no_mangle]
pub extern "C" fn xm2v_texture_get_bytes(
    tex: *const XTexture,
    out_bytes: *mut c_void,
    bytes_per_row: u64,
    bytes_per_image: u64,
    x: u64,
    y: u64,
    z: u64,
    w: u64,
    h: u64,
    d: u64,
    mip_level: u64,
    slice: u64,
) -> bool {
    guard(false, || {
        let t = get(tex)?;
        if out_bytes.is_null() {
            return Err("null out_bytes".to_string());
        }
        let desc = t.tex().descriptor();
        if desc.sample_count > 1 {
            return get_samples(t, out_bytes.cast::<u8>(), bytes_per_row, [x, y, w, h], mip_level, slice).map(|()| true);
        }
        let total = region_bytes(&t.0.dev, desc.pixel_format, [w, h, d], bytes_per_row, bytes_per_image);
        let total = usize::try_from(total).map_err(|_| format!("get_bytes: {total} bytes"))?;
        // SAFETY: the caller's bytes hold the region at its pitches (Metal's contract).
        let dst = unsafe { std::slice::from_raw_parts_mut(out_bytes.cast::<u8>(), total) };
        let region = region([x, y, z], [w, h, d])?;
        let (level, slice) = (u32_of(mip_level, "level")?, u32_of(slice, "slice")?);
        t.tex().get_bytes(dst, bytes_per_row, bytes_per_image, region, level, slice).map_err(rt("get_bytes"))?;
        Ok(true)
    })
}

/* ---- Textures over a buffer ---- */

/// `newTextureWithDescriptor:offset:bytesPerRow:`. Metal makes it in place; the runtime does where the device's
/// linear image lies in the buffer's bytes, and elsewhere makes an image of its own that it copies the bytes into and
/// back, which it counts (`Metrics::over_copies`, `Buffer::texture_copy_cause`).
#[no_mangle]
pub extern "C" fn xm2v_buffer_new_texture(
    buf: *mut XBuffer,
    desc: *const Xm2vTextureDesc,
    offset: u64,
    bytes_per_row: u64,
) -> *mut XTexture {
    guard(std::ptr::null_mut(), || {
        let b = get(buf)?;
        let d = get(desc)?;
        let td = build_texture_descriptor(d)?;
        let index = index_for(&b.0.dev, td.pixel_format, td.usage)?;
        let tex = b
            .buf()
            .new_texture(&td, index.as_ref().map(|i| i.value), offset, bytes_per_row)
            .map_err(|e| format!("buffer.new_texture(off={offset}, bpr={bytes_per_row}): {e}"))?;
        Ok(texture_handle(tex, index, Some(b.clone()), None, Arc::clone(&b.0.dev), d.resource_options))
    })
}

/// `newLinearTextureWithDescriptor:offset:bytesPerRow:bytesPerImage:` (SPI): `newTextureWithDescriptor:offset:
/// bytesPerRow:`, and a 2D array too, whose slices Metal lays out itself, ignoring `bytesPerImage` (its validation
/// alone checks it). An array is always an image of its own that the runtime copies the slices into and back
/// (`patches/metal2vulkan/0011`).
#[no_mangle]
pub extern "C" fn xm2v_buffer_new_linear_texture(
    buf: *mut XBuffer,
    desc: *const Xm2vTextureDesc,
    offset: u64,
    bytes_per_row: u64,
    _bytes_per_image: u64,
) -> *mut XTexture {
    guard(std::ptr::null_mut(), || {
        let b = get(buf)?;
        let d = get(desc)?;
        let td = build_texture_descriptor(d)?;
        let index = index_for(&b.0.dev, td.pixel_format, td.usage)?;
        let tex = b
            .buf()
            .new_linear_texture(&td, index.as_ref().map(|i| i.value), offset, bytes_per_row)
            .map_err(|e| format!("buffer.new_linear_texture(off={offset}, bpr={bytes_per_row}): {e}"))?;
        Ok(texture_handle(tex, index, Some(b.clone()), None, Arc::clone(&b.0.dev), d.resource_options))
    })
}

/// Whether `pixel_format` is a two-plane YCbCr format the translator holds, which Metal makes a texture of only over an
/// IOSurface: the plugin makes such a texture with `xm2v_buffer_new_texture_with_iosurface_ycbcr`.
#[no_mangle]
pub extern "C" fn xm2v_pixel_format_is_ycbcr(pixel_format: u64) -> bool {
    guard(false, || {
        let pf: PixelFormat = raw_enum(pixel_format, "PixelFormat")?;
        Ok(formats::ycbcr(pf))
    })
}

/// The OSTypes of CoreVideo's full-range YCbCr surfaces; every other reads its codes as video range.
const FULL_RANGE: [&[u8; 4]; 9] = [b"420f", b"422f", b"444f", b"xf20", b"xf22", b"xf44", b"pf20", b"pf22", b"pf44"];

/// `newTextureWithDescriptor:iosurface:plane:` of plane 0 of a two-plane surface whose bytes `buf` holds: a texture held
/// as its planes (`Buffer::new_ycbcr_texture`), which the runtime builds for `YCBCR8_420_2P`, `YCBCR10_420_2P`,
/// `RGB8_420_2P`, `RGB8_444_2P`, `YCBCR8_444_2P` and `RGB10A8_2P_XR10`, each plane in place where the device's linear image lies there
/// and copied elsewhere. The surface's size is not read: the planes' sizes are the descriptor's.
#[no_mangle]
pub extern "C" fn xm2v_buffer_new_texture_with_iosurface_ycbcr(
    buf: *mut XBuffer,
    desc: *const Xm2vTextureDesc,
    luma_offset: u64,
    luma_bytes_per_row: u64,
    planar: bool,
    surface_pixel_format: u32,
    surface_plane: u64,
    _surface_width: u64,
    _surface_height: u64,
    chroma_offset: u64,
    chroma_bytes_per_row: u64,
    ycbcr_matrix: *const c_char,
) -> *mut XTexture {
    guard(std::ptr::null_mut(), || {
        let b = get(buf)?;
        let d = get(desc)?;
        let td = build_texture_descriptor(d)?;
        let pf = td.pixel_format;
        let ostype = surface_pixel_format.to_be_bytes().escape_ascii().to_string();
        if surface_plane != 0 || !planar {
            return Err(format!(
                "{pf:?} over plane {surface_plane} of a surface '{ostype}' {}: the runtime makes a two-plane texture \
                 over plane 0 of a surface with two planes alone",
                if planar { "with planes" } else { "without planes" }
            ));
        }
        // CoreVideo's lossless compressed surfaces ('&8v0', '&xv2' and their kin) hold compressed blocks.
        if surface_pixel_format.to_be_bytes()[0] == b'&' {
            return Err(format!("{pf:?} over a compressed surface '{ostype}'"));
        }
        let range = match FULL_RANGE.iter().any(|&c| u32::from_be_bytes(*c) == surface_pixel_format) {
            true => YCbCrRange::Full,
            false => YCbCrRange::Video,
        };
        let attachment = match ycbcr_matrix.is_null() {
            true => None,
            // SAFETY: the plugin passes a NUL-terminated string or null.
            false => Some(unsafe { CStr::from_ptr(ycbcr_matrix) }.to_string_lossy().into_owned()),
        };
        // `kIOSurfaceYCbCrMatrix` as Metal reads it: SMPTE 240M as BT.709, anything unnamed as BT.601.
        let matrix = match attachment.as_deref() {
            Some("ITU_R_709_2" | "SMPTE_240M_1995") => YCbCrMatrix::Bt709,
            Some("ITU_R_2020") => YCbCrMatrix::Bt2020,
            Some(p3 @ ("DCI_P3" | "P3_D65")) => {
                // Metal reads each code alone under a P3 matrix; the runtime converts by BT.601, 709 or 2020
                // alone, which a format read as its codes does not read.
                if formats::ycbcr_format(pf).is_some_and(|f| f.reads != YCbCrReads::Codes) {
                    return Err(format!("{pf:?} over a surface '{ostype}' of YCbCr matrix {p3}: the runtime has no P3 read"));
                }
                YCbCrMatrix::Bt601
            }
            _ => YCbCrMatrix::Bt601,
        };
        let index = index_for(&b.0.dev, pf, td.usage)?;
        let planes = [(luma_offset, luma_bytes_per_row), (chroma_offset, chroma_bytes_per_row)];
        let tex = b.buf().new_ycbcr_texture(&td, index.as_ref().map(|i| i.value), planes, (range, matrix)).map_err(|e| {
            format!(
                "buffer.new_ycbcr_texture(fmt={pf:?} ostype='{ostype}' luma=({luma_offset},{luma_bytes_per_row}) \
                 chroma=({chroma_offset},{chroma_bytes_per_row}) {range:?} {matrix:?}): {e}"
            )
        })?;
        Ok(texture_handle(tex, index, Some(b.clone()), None, Arc::clone(&b.0.dev), d.resource_options))
    })
}

/// `newTextureWithDescriptor:iosurface:plane:` over the buffer that stands for the surface, in place alone: the
/// plugin wants the surface's own pages or no texture (it then makes its own copy), so a texture the runtime would copy
/// is refused (`Refusal::TextureNotInPlace`, naming the cause). `planar` was read only of a YCbCr surface; a texture
/// over one plane reads that plane alone.
#[no_mangle]
pub extern "C" fn xm2v_buffer_new_texture_with_iosurface_plane(
    buf: *mut XBuffer,
    desc: *const Xm2vTextureDesc,
    offset: u64,
    bytes_per_row: u64,
    _planar: bool,
) -> *mut XTexture {
    guard(std::ptr::null_mut(), || {
        let b = get(buf)?;
        let d = get(desc)?;
        let td = build_texture_descriptor(d)?;
        let index = index_for(&b.0.dev, td.pixel_format, td.usage)?;
        let tex = b
            .buf()
            .new_texture_in_place(&td, index.as_ref().map(|i| i.value), offset, bytes_per_row)
            .map_err(|e| {
                format!("buffer.new_texture_in_place(fmt={:?} off={offset} bpr={bytes_per_row}): {e}", td.pixel_format)
            })?;
        Ok(texture_handle(tex, index, Some(b.clone()), None, Arc::clone(&b.0.dev), d.resource_options))
    })
}

/* ---- Samplers ---- */

#[no_mangle]
pub extern "C" fn xm2v_sampler_new(dev: *mut XDevice, desc: *const Xm2vSamplerDesc) -> *mut XSampler {
    guard(std::ptr::null_mut(), || {
        let core = &get(dev)?.0;
        let d = get(desc)?;
        let mut sd = SamplerDescriptor::new();
        sd.min_filter = raw_enum::<SamplerMinMagFilter>(d.min_filter, "MinFilter")?;
        sd.mag_filter = raw_enum::<SamplerMinMagFilter>(d.mag_filter, "MagFilter")?;
        sd.mip_filter = raw_enum::<SamplerMipFilter>(d.mip_filter, "MipFilter")?;
        sd.s_address_mode = raw_enum::<SamplerAddressMode>(d.s_address_mode, "SAddressMode")?;
        sd.t_address_mode = raw_enum::<SamplerAddressMode>(d.t_address_mode, "TAddressMode")?;
        sd.r_address_mode = raw_enum::<SamplerAddressMode>(d.r_address_mode, "RAddressMode")?;
        // 0 is the plugin's unset field; Metal's default is 1
        sd.max_anisotropy = u32_of(d.max_anisotropy.max(1), "max anisotropy")?;
        sd.compare_function = raw_enum::<CompareFunction>(d.compare_function, "CompareFunction")?;
        sd.lod_min_clamp = d.lod_min_clamp;
        sd.lod_max_clamp = d.lod_max_clamp;
        sd.normalized_coordinates = d.normalized_coordinates;
        let index = core.sampler_index()?;
        let sampler = core.dev.new_sampler_state(&sd, index.value).map_err(rt("new_sampler_state"))?;
        Ok(boxed(XSampler { sampler, _index: index }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_sampler_release(s: *mut XSampler) {
    release(s);
}

#[no_mangle]
pub extern "C" fn xm2v_sampler_gpu_resource_id(s: *const XSampler) -> u64 {
    guard(0, || Ok(get(s)?.sampler.gpu_resource_id().to_bits()))
}

/* ---- Depth/stencil states ---- */

/// `Xm2vDepthStencil` is the runtime's state itself: it holds no index or memory of the bridge's.
#[no_mangle]
pub extern "C" fn xm2v_depth_stencil_new(
    dev: *mut XDevice,
    desc: *const Xm2vDepthStencilDesc,
) -> *mut DepthStencilState {
    guard(std::ptr::null_mut(), || {
        let core = &get(dev)?.0;
        let d = get(desc)?;
        let stencil = |s: &Xm2vStencilDesc| -> Result<StencilDescriptor, String> {
            let mut sd = StencilDescriptor::default();
            if !s.enabled {
                return Ok(sd);
            }
            sd.stencil_compare_function =
                raw_enum::<CompareFunction>(s.stencil_compare_function, "StencilCompareFunction")?;
            sd.stencil_failure_operation = raw_enum::<StencilOperation>(s.stencil_failure_operation, "StencilFailureOp")?;
            sd.depth_failure_operation = raw_enum::<StencilOperation>(s.depth_failure_operation, "DepthFailureOp")?;
            sd.depth_stencil_pass_operation =
                raw_enum::<StencilOperation>(s.depth_stencil_pass_operation, "DepthStencilPassOp")?;
            sd.read_mask = s.read_mask;
            sd.write_mask = s.write_mask;
            Ok(sd)
        };
        let mut dsd = DepthStencilDescriptor::default();
        dsd.depth_compare_function = raw_enum::<CompareFunction>(d.depth_compare_function, "CompareFunction")?;
        dsd.depth_write_enabled = d.depth_write_enabled;
        dsd.front_face_stencil = stencil(&d.front_face_stencil)?;
        dsd.back_face_stencil = stencil(&d.back_face_stencil)?;
        Ok(boxed(core.dev.new_depth_stencil_state(&dsd)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_depth_stencil_release(ds: *mut DepthStencilState) {
    release(ds);
}
