// SPDX-License-Identifier: GPL-2.0-or-later
//! `Xm2vBlitEncoder`: the runtime's blit command encoder, boxed.
//!
//! The runtime copies between textures one region at a time; Metal's whole-texture and level-range copies
//! (`copyFromTexture:toTexture:`, `copyFromTexture:...sliceCount:levelCount:`) are built here from those, one copy per
//! level and slice, the levels paired as plain Metal pairs them.

use crate::compute::size3;
use crate::core::{rt, XBuffer, XCommandBuffer, XTexture};
use crate::{boxed, get, get_mut, guard, take_box};
use metal2vulkan::metal::format::block_extent;
use metal2vulkan::metal::TextureType;
use metal2vulkan_runtime::{
    BlitCommandEncoder, BlitOption, BufferLayout, Fence, Resource, StorageMode, Texture, TextureDescriptor,
    TexturePlace,
};

/// A coordinate, level or slice as the runtime takes it, in 32 bits.
fn n32(what: &str, v: u64) -> Result<u32, String> {
    u32::try_from(v).map_err(|_| format!("{what} {v}: past 32 bits"))
}

/// A slice, level and origin of a texture.
fn place(what: &str, slice: u64, level: u64, x: u64, y: u64, z: u64) -> Result<TexturePlace, String> {
    Ok(TexturePlace { slice: n32(what, slice)?, level: n32(what, level)?, origin: size3(what, x, y, z)? })
}

/// An `MTLBlitOption` value: none, or one of its bits; Metal takes one at a time. `MTLBlitOptionRowLinearPVRTC`
/// changes only a copy of a PVRTC texture, which the runtime never makes, and Metal ignores it for every other
/// format, so it copies as no option.
fn blit_option(options: u64) -> Result<BlitOption, String> {
    match options {
        0 | 4 => Ok(BlitOption::None),
        1 => Ok(BlitOption::DepthFromDepthStencil),
        2 => Ok(BlitOption::StencilFromDepthStencil),
        other => Err(format!("blit options {other:#x}: not one MTLBlitOption")),
    }
}

/// A texture's slices: an array's elements, each cube's six faces, 1 for any other.
fn slices(d: &TextureDescriptor) -> u32 {
    match d.texture_type {
        TextureType::Cube | TextureType::CubeArray => d.array_length.saturating_mul(6),
        _ => d.array_length,
    }
}

/// The extent of level `level` of a texture, its first level's shifted, whether or not it has that level.
fn level_extent(d: &TextureDescriptor, level: u32) -> [u32; 3] {
    [d.width, d.height, d.depth].map(|e| e.checked_shr(level).unwrap_or(0).max(1))
}

/// Refuses a slice or level past `tex`.
fn check_slice_level(call: &str, tex: &Texture, slice: u64, level: u64) -> Result<(), String> {
    let d = tex.descriptor();
    if slice >= u64::from(slices(d)) || level >= u64::from(d.mipmap_level_count) {
        return Err(format!(
            "{call}: slice {slice}, level {level} past the texture's {} slices, {} levels",
            slices(d),
            d.mipmap_level_count
        ));
    }
    Ok(())
}

/// `levels` levels of `slices` slices from `src` into `dst`, whole: each level pair copies the copy units both
/// levels hold, from their origins, the rest of the larger level kept, as plain Metal copies them. Of a compressed
/// format that is the lesser count of blocks, the block that passes the smaller level's edge included, which the
/// runtime takes as whole blocks ending inside the level's last block. Every range is checked before anything is
/// recorded.
#[allow(clippy::too_many_arguments)]
fn copy_levels(
    call: &str,
    enc: &mut BlitCommandEncoder,
    src: &Texture,
    src_slice: u64,
    src_level: u64,
    dst: &Texture,
    dst_slice: u64,
    dst_level: u64,
    slice_count: u64,
    level_count: u64,
) -> Result<(), String> {
    if slice_count == 0 || level_count == 0 {
        return Ok(());
    }
    let (sd, dd) = (src.descriptor(), dst.descriptor());
    let within = |start: u64, count: u64, limit: u32| start.checked_add(count).is_some_and(|end| end <= u64::from(limit));
    if !within(src_level, level_count, sd.mipmap_level_count) || !within(dst_level, level_count, dd.mipmap_level_count) {
        return Err(format!(
            "{call}: {level_count} levels from {src_level} and {dst_level} past the textures' {} and {}",
            sd.mipmap_level_count, dd.mipmap_level_count
        ));
    }
    if !within(src_slice, slice_count, slices(sd)) || !within(dst_slice, slice_count, slices(dd)) {
        return Err(format!(
            "{call}: {slice_count} slices from {src_slice} and {dst_slice} past the textures' {} and {}",
            slices(sd),
            slices(dd)
        ));
    }
    // Within the levels and slices checked above, every value fits in 32 bits.
    let (src_slice, src_level, dst_slice, dst_level) =
        (src_slice as u32, src_level as u32, dst_slice as u32, dst_level as u32);
    let [bw, bh] = block_extent(sd.pixel_format).unwrap_or([1, 1]);
    let block = [bw, bh, 1];
    for i in 0..level_count as u32 {
        let (from, to) = (level_extent(sd, src_level + i), level_extent(dd, dst_level + i));
        let size: [u32; 3] = std::array::from_fn(|axis| {
            from[axis].div_ceil(block[axis]).min(to[axis].div_ceil(block[axis])).saturating_mul(block[axis])
        });
        for s in 0..slice_count as u32 {
            let at = |slice: u32, level: u32| TexturePlace { slice: slice + s, level: level + i, origin: [0; 3] };
            enc.copy_from_texture(src, at(src_slice, src_level), size, dst, at(dst_slice, dst_level))
                .map_err(|e| format!("{call}: level {} slice {}: {e}", src_level + i, src_slice + s))?;
        }
    }
    Ok(())
}

/// The first levels a whole copy pairs: both first levels where they are one extent, else the source's level `k`
/// and the destination's first, or the source's first and the destination's level `k`, at the least `k` where the
/// extents are equal on every axis, as plain Metal pairs them. None where the extents pair at no level (plain Metal
/// aborts) or in both directions (unmeasured).
fn aligned_levels(src: &TextureDescriptor, dst: &TextureDescriptor) -> Option<(u32, u32)> {
    if level_extent(src, 0) == level_extent(dst, 0) {
        return Some((0, 0));
    }
    // An extent is 1 on every axis by the 31st shift.
    let first = |of: &TextureDescriptor, to: [u32; 3]| (1..32).find(|&k| level_extent(of, k) == to);
    match (first(src, level_extent(dst, 0)), first(dst, level_extent(src, 0))) {
        (Some(k), None) => Some((k, 0)),
        (None, Some(k)) => Some((0, k)),
        _ => None,
    }
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_new(cb: *mut XCommandBuffer) -> *mut BlitCommandEncoder {
    guard(std::ptr::null_mut(), || {
        let enc = get(cb)?.cb.blit_command_encoder().map_err(rt("blit_command_encoder"))?;
        Ok(boxed(enc))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_copy_buffer_to_buffer(
    enc: *mut BlitCommandEncoder,
    src: *mut XBuffer,
    src_off: u64,
    dst: *mut XBuffer,
    dst_off: u64,
    size: u64,
) -> bool {
    guard(false, || {
        get_mut(enc)?
            .copy_from_buffer_to_buffer(get(src)?.buf(), src_off, get(dst)?.buf(), dst_off, size)
            .map_err(rt("copy_from_buffer_to_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_copy_buffer_to_texture(
    enc: *mut BlitCommandEncoder,
    src: *mut XBuffer,
    src_off: u64,
    src_bpr: u64,
    src_bpi: u64,
    w: u64,
    h: u64,
    d: u64,
    dst: *mut XTexture,
    dst_slice: u64,
    dst_level: u64,
    dx: u64,
    dy: u64,
    dz: u64,
    options: u64,
) -> bool {
    guard(false, || {
        let option = blit_option(options)?;
        let layout = BufferLayout { offset: src_off, bytes_per_row: src_bpr, bytes_per_image: src_bpi };
        let size = size3("copy size", w, h, d)?;
        let to = place("destination", dst_slice, dst_level, dx, dy, dz)?;
        get_mut(enc)?
            .copy_from_buffer_with_options(get(src)?.buf(), layout, size, get(dst)?.tex(), to, option)
            .map_err(rt("copy_from_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_copy_texture_to_buffer(
    enc: *mut BlitCommandEncoder,
    src: *mut XTexture,
    src_slice: u64,
    src_level: u64,
    sx: u64,
    sy: u64,
    sz: u64,
    w: u64,
    h: u64,
    d: u64,
    dst: *mut XBuffer,
    dst_off: u64,
    dst_bpr: u64,
    dst_bpi: u64,
    options: u64,
) -> bool {
    guard(false, || {
        let option = blit_option(options)?;
        let from = place("source", src_slice, src_level, sx, sy, sz)?;
        let size = size3("copy size", w, h, d)?;
        let layout = BufferLayout { offset: dst_off, bytes_per_row: dst_bpr, bytes_per_image: dst_bpi };
        get_mut(enc)?
            .copy_from_texture_to_buffer_with_options(get(src)?.tex(), from, size, get(dst)?.buf(), layout, option)
            .map_err(rt("copy_from_texture_to_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_copy_texture_to_texture(
    enc: *mut BlitCommandEncoder,
    src: *mut XTexture,
    src_slice: u64,
    src_level: u64,
    sx: u64,
    sy: u64,
    sz: u64,
    w: u64,
    h: u64,
    d: u64,
    dst: *mut XTexture,
    dst_slice: u64,
    dst_level: u64,
    dx: u64,
    dy: u64,
    dz: u64,
) -> bool {
    guard(false, || {
        let from = place("source", src_slice, src_level, sx, sy, sz)?;
        let size = size3("copy size", w, h, d)?;
        let to = place("destination", dst_slice, dst_level, dx, dy, dz)?;
        get_mut(enc)?
            .copy_from_texture(get(src)?.tex(), from, size, get(dst)?.tex(), to)
            .map_err(rt("copy_from_texture"))?;
        Ok(true)
    })
}

/// `copyFromTexture:toTexture:`: every level and slice two textures share, as plain Metal copies them: the levels
/// paired by extent from the first pair of one extent ([`aligned_levels`]), and the slices both have (a 2D texture
/// into a 2D array copies its one slice). The pairing shifts the textures' extents, which their level counts do not
/// bound, so two textures of one level each whose extents pair only at a shift copy nothing, as plain Metal does.
#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_copy_texture(
    enc: *mut BlitCommandEncoder,
    src: *mut XTexture,
    dst: *mut XTexture,
) -> bool {
    guard(false, || {
        const CALL: &str = "copy_texture";
        let (enc, src, dst) = (get_mut(enc)?, get(src)?.tex(), get(dst)?.tex());
        let (sd, dd) = (src.descriptor(), dst.descriptor());
        let (src_level, dst_level) = aligned_levels(sd, dd).ok_or_else(|| {
            format!(
                "{CALL}: extents {:?} and {:?} pair at no level",
                level_extent(sd, 0),
                level_extent(dd, 0)
            )
        })?;
        // A paired level past a texture's own reads or writes a level it does not hold in plain Metal.
        if src_level > sd.mipmap_level_count || dst_level > dd.mipmap_level_count {
            return Err(format!(
                "{CALL}: paired levels {src_level} and {dst_level} past the textures' {} and {}",
                sd.mipmap_level_count, dd.mipmap_level_count
            ));
        }
        let levels = (sd.mipmap_level_count - src_level).min(dd.mipmap_level_count - dst_level);
        let slice_count = slices(sd).min(slices(dd));
        let (sl, dl) = (u64::from(src_level), u64::from(dst_level));
        copy_levels(CALL, enc, src, 0, sl, dst, 0, dl, u64::from(slice_count), u64::from(levels))?;
        Ok(true)
    })
}

/// `copyFromTexture:sourceSlice:sourceLevel:toTexture:destinationSlice:destinationLevel:sliceCount:levelCount:`
#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_copy_texture_slices(
    enc: *mut BlitCommandEncoder,
    src: *mut XTexture,
    src_slice: u64,
    src_level: u64,
    dst: *mut XTexture,
    dst_slice: u64,
    dst_level: u64,
    slice_count: u64,
    level_count: u64,
) -> bool {
    guard(false, || {
        let (enc, src, dst) = (get_mut(enc)?, get(src)?.tex(), get(dst)?.tex());
        copy_levels(
            "copy_texture_slices",
            enc,
            src,
            src_slice,
            src_level,
            dst,
            dst_slice,
            dst_level,
            slice_count,
            level_count,
        )?;
        Ok(true)
    })
}

/// `optimizeContentsForGPUAccess:` (`for_gpu`) or `optimizeContentsForCPUAccess:`: a hint, and the runtime keeps one
/// layout for every access, so nothing is recorded.
#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_optimize_contents(
    enc: *mut BlitCommandEncoder,
    tex: *mut XTexture,
    _for_gpu: bool,
) -> bool {
    guard(false, || {
        get_mut(enc)?;
        get(tex)?;
        Ok(true)
    })
}

/// `optimizeContentsForGPUAccess:slice:level:` (`for_gpu`) or `optimizeContentsForCPUAccess:slice:level:`: a hint, as
/// [`xm2v_blit_encoder_optimize_contents`]; a slice or level past the texture is refused.
#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_optimize_contents_slice_level(
    enc: *mut BlitCommandEncoder,
    tex: *mut XTexture,
    slice: u64,
    level: u64,
    _for_gpu: bool,
) -> bool {
    guard(false, || {
        get_mut(enc)?;
        check_slice_level("optimize_contents_slice_level", get(tex)?.tex(), slice, level)?;
        Ok(true)
    })
}

/// `synchronizeTexture:slice:level:`: the runtime synchronizes a texture whole, which holds the slice and level asked.
/// A Managed texture's slice or level past it is refused; of another storage mode nothing is recorded, whatever the
/// level, as plain Metal does.
#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_synchronize_texture_slice_level(
    enc: *mut BlitCommandEncoder,
    tex: *mut XTexture,
    slice: u64,
    level: u64,
) -> bool {
    guard(false, || {
        let (enc, tex) = (get_mut(enc)?, get(tex)?.tex());
        if tex.descriptor().storage_mode == StorageMode::Managed {
            check_slice_level("synchronize_texture_slice_level", tex, slice, level)?;
        }
        enc.synchronize_resource(Resource::Texture(tex)).map_err(rt("synchronize_texture_slice_level"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_fill_buffer(
    enc: *mut BlitCommandEncoder,
    buf: *mut XBuffer,
    location: u64,
    length: u64,
    value: u8,
) -> bool {
    guard(false, || {
        let end = location
            .checked_add(length)
            .ok_or_else(|| format!("fill_buffer: range {location} + {length} past 64 bits"))?;
        get_mut(enc)?.fill_buffer(get(buf)?.buf(), location..end, value).map_err(rt("fill_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_generate_mipmaps(enc: *mut BlitCommandEncoder, tex: *mut XTexture) -> bool {
    guard(false, || {
        get_mut(enc)?.generate_mipmaps(get(tex)?.tex()).map_err(rt("generate_mipmaps"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_synchronize_buffer(enc: *mut BlitCommandEncoder, buf: *mut XBuffer) -> bool {
    guard(false, || {
        get_mut(enc)?.synchronize_resource(Resource::Buffer(get(buf)?.buf())).map_err(rt("synchronize_buffer"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_synchronize_texture(enc: *mut BlitCommandEncoder, tex: *mut XTexture) -> bool {
    guard(false, || {
        get_mut(enc)?.synchronize_resource(Resource::Texture(get(tex)?.tex())).map_err(rt("synchronize_texture"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_update_fence(enc: *mut BlitCommandEncoder, fence: *mut Fence) -> bool {
    guard(false, || {
        get_mut(enc)?.update_fence(get(fence)?).map_err(rt("blit update_fence"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_wait_fence(enc: *mut BlitCommandEncoder, fence: *mut Fence) -> bool {
    guard(false, || {
        get_mut(enc)?.wait_for_fence(get(fence)?).map_err(rt("blit wait_for_fence"))?;
        Ok(true)
    })
}

/// `endEncoding`, and the handle's release.
#[no_mangle]
pub extern "C" fn xm2v_blit_encoder_end(enc: *mut BlitCommandEncoder) -> bool {
    guard(false, || {
        take_box(enc)?.end_encoding();
        Ok(true)
    })
}
