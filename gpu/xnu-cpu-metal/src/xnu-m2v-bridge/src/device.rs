// SPDX-License-Identifier: GPL-2.0-or-later
//! The device: opening it on the system's or a given driver, and what `MTLDevice` answers of it.

use crate::core::{rt, DevCore, XDevice};
use crate::{boxed, copy_str, cstr_opt, get, guard, release};
use metal2vulkan_runtime::{Device, DeviceOptions, Instance, MAX_BUFFER_LENGTH};
use std::ffi::{c_char, c_void, CStr};
use std::path::PathBuf;

#[no_mangle]
pub extern "C" fn xm2v_device_open(
    loader_path: *const c_char,
    icd_json_path: *const c_char,
    cache_dir: *const c_char,
) -> *mut XDevice {
    xm2v_device_open_direct(loader_path, std::ptr::null_mut(), icd_json_path, cache_dir)
}

/// Opens the first physical device at the runtime's floor: of the driver whose `vkGetInstanceProcAddr` is
/// `direct_driver_pfn` alone where one is given, else of the drivers the loader finds (the manifest at
/// `icd_json_path`, where given). `cache_dir` holds the pipeline cache's blob; none keeps it in memory alone.
#[no_mangle]
pub extern "C" fn xm2v_device_open_direct(
    loader_path: *const c_char,
    direct_driver_pfn: *mut c_void,
    icd_json_path: *const c_char,
    cache_dir: *const c_char,
) -> *mut XDevice {
    guard(std::ptr::null_mut(), || {
        let loader = cstr_opt(loader_path).map(PathBuf::from);
        let instance = if direct_driver_pfn.is_null() {
            if let Some(icd) = cstr_opt(icd_json_path) {
                // read by the loader when the instance is made, in this call alone
                unsafe {
                    std::env::set_var("VK_ICD_FILENAMES", &icd);
                    std::env::set_var("VK_DRIVER_FILES", &icd);
                }
            }
            unsafe { Instance::with_drivers(loader.as_deref(), &[], &[]) }
        } else {
            // SAFETY: the plugin loaded the driver and keeps it loaded for the process's life.
            let pfn: ash::vk::PFN_vkGetInstanceProcAddr = unsafe { std::mem::transmute(direct_driver_pfn) };
            unsafe { Instance::with_drivers(loader.as_deref(), &[], &[pfn]) }
        }
        .map_err(rt("instance"))?;
        let mut refused = Vec::new();
        for physical in instance.physical_devices().map_err(rt("physical devices"))? {
            let props = unsafe { instance.raw().1.get_physical_device_properties(physical.raw()) };
            let name = props.device_name_as_c_str().map(CStr::to_string_lossy).unwrap_or_default().into_owned();
            if let Err(below) = physical.check() {
                refused.push(format!("{name}: {below}"));
                continue;
            }
            let mut options = DeviceOptions::default();
            options.linear_bytes_kept = honeykrisp(&name);
            options.first_clears_zero = true;
            if let Some(dir) = cstr_opt(cache_dir) {
                options.pipeline_cache_dir = Some(PathBuf::from(dir));
                // XNU_CPU_METAL_CACHE_MAX_MB: the blob's bound, at least 16 MiB
                if let Some(mb) = std::env::var("XNU_CPU_METAL_CACHE_MAX_MB").ok().and_then(|v| v.parse::<u64>().ok()) {
                    options.pipeline_cache_cap = Some(mb.max(16) << 20);
                }
            }
            let dev = Device::new(&physical, options).map_err(|e| format!("{name}: device: {e}"))?;
            return Ok(boxed(XDevice(DevCore::new(instance.clone(), physical, dev, name)?)));
        }
        Err(if refused.is_empty() { "no Vulkan device".into() } else { refused.join("; ") })
    })
}

/// Whether `name` is an Apple GPU's as Mesa's Honeykrisp names it ("Apple M2 Pro (G14S B1)"), alone or within Venus's
/// name for it. Its barriers read no image layout, its attachment writes reach texels alone, and its linear images take
/// any pitch of a multiple of 16 bytes, where its own is of 128: an IOSurface's, of 64, is often another.
fn honeykrisp(name: &str) -> bool {
    name.contains("Apple M") && name.contains(" (G")
}

#[no_mangle]
pub extern "C" fn xm2v_device_release(dev: *mut XDevice) {
    release(dev);
}

#[no_mangle]
pub extern "C" fn xm2v_device_name(dev: *const XDevice, out: *mut c_char, size: usize) -> usize {
    guard(0, || Ok(copy_str(&get(dev)?.0.name, out, size)))
}

#[no_mangle]
pub extern "C" fn xm2v_device_max_buffer_length(dev: *const XDevice) -> u64 {
    guard(0, || {
        get(dev)?;
        Ok(MAX_BUFFER_LENGTH)
    })
}

/// Whether a no-copy buffer can use its pages in place: the device enabled `VK_EXT_external_memory_host`, the first
/// thing `Device::import_host_memory` checks. Where it is not, `xm2v_buffer_new_no_copy` answers nil.
#[no_mangle]
pub extern "C" fn xm2v_device_imports_host_pointers(dev: *const XDevice) -> bool {
    guard(false, || {
        let wanted = ash::ext::external_memory_host::NAME;
        Ok(get(dev)?.0.dev.extensions().iter().any(|e| e.as_c_str() == wanted))
    })
}

/// `maxThreadsPerThreadgroup`: the device's compute workgroup size, at most Metal's 1024 in each dimension.
#[no_mangle]
pub extern "C" fn xm2v_device_max_threads_per_threadgroup(dev: *const XDevice, out: *mut u64) -> bool {
    guard(false, || {
        let core = &get(dev)?.0;
        if out.is_null() {
            return Err("null out".into());
        }
        let props = unsafe { core.instance.raw().1.get_physical_device_properties(core.physical.raw()) };
        for (i, n) in props.limits.max_compute_work_group_size.iter().enumerate() {
            unsafe { *out.add(i) = u64::from(*n).min(1024) };
        }
        Ok(true)
    })
}

/// `supportsFamily:`. The runtime keeps no family table; these are the families whose features every device at its
/// floor has: `MTLGPUFamilyCommon1` to `Common3` (3001 to 3003) and `MTLGPUFamilyMac2` (2002).
#[no_mangle]
pub extern "C" fn xm2v_device_supports_family(dev: *const XDevice, family: i64) -> bool {
    guard(false, || {
        get(dev)?;
        Ok(matches!(family, 2002 | 3001..=3003))
    })
}

/// `supportsTextureSampleCount:`
#[no_mangle]
pub extern "C" fn xm2v_device_supports_texture_sample_count(dev: *const XDevice, count: u64) -> bool {
    guard(false, || {
        let core = &get(dev)?.0;
        Ok(u32::try_from(count).is_ok_and(|c| core.dev.supports_texture_sample_count(c)))
    })
}
