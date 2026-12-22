// SPDX-License-Identifier: GPL-2.0-or-later
//! Events, shared events and their handles, and fences. The C side holds the runtime's own objects, boxed.

use crate::core::{rt, XDevice};
use crate::{boxed, get, guard, release};
use metal2vulkan_runtime::{Device, Event, Fence, SharedEvent};
use std::ffi::c_void;
use std::time::Duration;

/// `Xm2vSharedEventNotifyFn`.
pub type Xm2vSharedEventNotifyFn = extern "C" fn(ctx: *mut c_void, value: u64);

/// `Xm2vSharedEventHandle`: the event itself. The runtime has no handle another process can open
/// (`newSharedEventHandle` is missing, docs/METAL-COVERAGE.md); this handle is opened only by
/// `xm2v_shared_event_new_with_handle` in the same process.
pub struct XSharedEventHandle(SharedEvent);

/// Whether two handles are of one device, compared by its `VkDevice`.
pub(crate) fn same_device(a: &Device, b: &Device) -> bool {
    a.raw().device.handle() == b.raw().device.handle()
}

#[no_mangle]
pub extern "C" fn xm2v_event_new(dev: *mut XDevice) -> *mut Event {
    guard(std::ptr::null_mut(), || Ok(boxed(get(dev)?.0.dev.new_event().map_err(rt("new_event"))?)))
}

#[no_mangle]
pub extern "C" fn xm2v_event_release(ev: *mut Event) {
    release(ev);
}

#[no_mangle]
pub extern "C" fn xm2v_shared_event_new(dev: *mut XDevice) -> *mut SharedEvent {
    guard(std::ptr::null_mut(), || Ok(boxed(get(dev)?.0.dev.new_shared_event().map_err(rt("new_shared_event"))?)))
}

/// `newSharedEventWithHandle:`: the event the handle was made of, which must be this device's.
#[no_mangle]
pub extern "C" fn xm2v_shared_event_new_with_handle(
    dev: *mut XDevice,
    handle: *const XSharedEventHandle,
) -> *mut SharedEvent {
    guard(std::ptr::null_mut(), || {
        let core = &get(dev)?.0;
        let event = &get(handle)?.0;
        if !same_device(event.as_event().device(), &core.dev) {
            return Err("new_shared_event_with_handle: the handle is of another device's event".into());
        }
        Ok(boxed(event.clone()))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_shared_event_release(ev: *mut SharedEvent) {
    release(ev);
}

#[no_mangle]
pub extern "C" fn xm2v_shared_event_signaled_value(ev: *const SharedEvent) -> u64 {
    guard(0, || Ok(get(ev)?.signaled_value()))
}

/// `setSignaledValue:`: raises the value; a value not above it changes nothing.
#[no_mangle]
pub extern "C" fn xm2v_shared_event_set_signaled_value(ev: *const SharedEvent, value: u64) {
    guard((), || {
        get(ev)?.set_signaled_value(value);
        Ok(())
    })
}

/// `waitUntilSignaledValue:timeoutMS:`; `u64::MAX` waits with no deadline. False, with the error set, where the runtime
/// refuses the wait (on one of its handler threads).
#[no_mangle]
pub extern "C" fn xm2v_shared_event_wait_until(ev: *const SharedEvent, value: u64, timeout_ms: u64) -> bool {
    guard(false, || {
        let timeout = if timeout_ms == u64::MAX { Duration::MAX } else { Duration::from_millis(timeout_ms) };
        get(ev)?.wait_until_signaled_value(value, timeout).map_err(rt("wait_until_signaled_value"))
    })
}

/// `notifyListener:atValue:block:`: `cb(ctx, value)` on the runtime's completion thread once the event reaches `value`.
/// A listener whose value is never reached is dropped with the event without being called.
#[no_mangle]
pub extern "C" fn xm2v_shared_event_notify(
    ev: *const SharedEvent,
    value: u64,
    cb: Option<Xm2vSharedEventNotifyFn>,
    ctx: *mut c_void,
) -> bool {
    guard(false, || {
        let ev = get(ev)?;
        let cb = cb.ok_or_else(|| "null notify callback".to_string())?;
        // the plugin's context, handed back untouched on another thread
        let ctx = ctx as usize;
        ev.notify_listener(value, move |reached| cb(ctx as *mut c_void, reached)).map_err(rt("notify_listener"))?;
        Ok(true)
    })
}

/// `newSharedEventHandle`: a handle for this process alone ([`XSharedEventHandle`]).
#[no_mangle]
pub extern "C" fn xm2v_shared_event_new_handle(ev: *const SharedEvent) -> *mut XSharedEventHandle {
    guard(std::ptr::null_mut(), || Ok(boxed(XSharedEventHandle(get(ev)?.clone()))))
}

#[no_mangle]
pub extern "C" fn xm2v_shared_event_handle_release(h: *mut XSharedEventHandle) {
    release(h);
}

#[no_mangle]
pub extern "C" fn xm2v_fence_new(dev: *mut XDevice) -> *mut Fence {
    guard(std::ptr::null_mut(), || Ok(boxed(get(dev)?.0.dev.new_fence())))
}

#[no_mangle]
pub extern "C" fn xm2v_fence_release(f: *mut Fence) {
    release(f);
}
