// SPDX-License-Identifier: GPL-2.0-or-later
//! Command queues and command buffers: making them, committing, waiting, status and error, and the event signals and
//! waits a command buffer encodes.

use crate::core::{lock, rt, DevCore, XCommandBuffer, XDevice, XQueue};
use crate::events::same_device;
use crate::{boxed, copy_str, get, guard, release};
use metal2vulkan_runtime::{BlitCommandEncoder, CommandBuffer, CommandBufferError, CommandBufferStatus, Event, SharedEvent};
use std::ffi::c_char;
use std::sync::{Arc, Mutex};

/// `newCommandQueue` is `newCommandQueueWithMaxCommandBufferCount:` with this.
const QUEUE_MAX_COMMAND_BUFFERS: u32 = 64;

/// Commits `cb` under a number of `dev.retire`, which its completed handler gives back once it has completed or ended
/// (every committed command buffer retires through its handlers: completed, failed, lost, abandoned, quiesced or at
/// teardown). A commit the runtime refuses leaves the command buffer uncommitted and its handlers never run, so the
/// number is given back here. Every command buffer the bridge commits goes through this, so that no index or range
/// released while it is in flight is handed out again before it retires.
pub(crate) fn commit(dev: &Arc<DevCore>, cb: &CommandBuffer) -> Result<u64, String> {
    let n = dev.retire.committing();
    // The handler holds the count alone, not the device: a last handle dropped on the completion thread would tear
    // the device down there.
    let retire = Arc::clone(&dev.retire);
    let committed = cb.add_completed_handler(move |_| retire.retired(n)).and_then(|()| cb.commit());
    if let Err(e) = committed {
        dev.retire.retired(n);
        return Err(rt("commit")(e));
    }
    Ok(n)
}

/// What `encode` encodes, done when this returns: a call of the host's that Metal answers at once and the runtime has
/// only as a blit. A queue makes no Vulkan object, so each call has its own.
pub(crate) fn blit_now(
    dev: &Arc<DevCore>,
    encode: impl FnOnce(&mut BlitCommandEncoder) -> Result<(), String>,
) -> Result<(), String> {
    let queue = dev.dev.new_command_queue(1).map_err(rt("new_command_queue"))?;
    let cb = queue.command_buffer().map_err(rt("command_buffer"))?;
    let mut enc = cb.blit_command_encoder().map_err(rt("blit_command_encoder"))?;
    let encoded = encode(&mut enc);
    enc.end_encoding();
    encoded?;
    commit(dev, &cb)?;
    cb.wait_until_completed().map_err(rt("wait_until_completed"))?;
    match cb.status() {
        CommandBufferStatus::Completed => Ok(()),
        status => Err(format!("the blit ended {status:?}")),
    }
}

#[no_mangle]
pub extern "C" fn xm2v_queue_new(dev: *mut XDevice) -> *mut XQueue {
    guard(std::ptr::null_mut(), || {
        let core = &get(dev)?.0;
        let queue = core.dev.new_command_queue(QUEUE_MAX_COMMAND_BUFFERS).map_err(rt("new_command_queue"))?;
        Ok(boxed(XQueue { queue, dev: Arc::clone(core) }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_queue_release(q: *mut XQueue) {
    release(q);
}

/// `commandBuffer`: waits, as Metal does, while the queue's 64 command buffers are made and not yet completed.
#[no_mangle]
pub extern "C" fn xm2v_command_buffer_new(q: *mut XQueue) -> *mut XCommandBuffer {
    guard(std::ptr::null_mut(), || {
        let q = get(q)?;
        let cb = q.queue.command_buffer().map_err(rt("command_buffer"))?;
        Ok(boxed(XCommandBuffer { cb, dev: Arc::clone(&q.dev), commit: Mutex::new(None) }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_command_buffer_release(cb: *mut XCommandBuffer) {
    release(cb);
}

#[no_mangle]
pub extern "C" fn xm2v_command_buffer_commit(cb: *mut XCommandBuffer) -> bool {
    guard(false, || {
        let x = get(cb)?;
        // held across the commit: two threads committing one command buffer take one number
        let mut taken = lock(&x.commit);
        if let Some(n) = *taken {
            return Err(format!("commit: already committed (commit {n})"));
        }
        *taken = Some(commit(&x.dev, &x.cb)?);
        Ok(true)
    })
}

/// `waitUntilCompleted`, true where the command buffer completed without an error. The runtime's wait has no timeout:
/// `timeout_ms` other than 0 is refused.
#[no_mangle]
pub extern "C" fn xm2v_command_buffer_wait_until_completed(cb: *mut XCommandBuffer, timeout_ms: u64) -> bool {
    guard(false, || {
        let x = get(cb)?;
        if timeout_ms != 0 {
            return Err(format!(
                "wait_until_completed: the runtime has no bounded wait for a command buffer (asked {timeout_ms} ms)"
            ));
        }
        // The runtime's wait for one never committed never returns: a failed commit is answered here.
        if lock(&x.commit).is_none() {
            return Err("wait_until_completed: the command buffer was never committed".into());
        }
        x.cb.wait_until_completed().map_err(rt("wait_until_completed"))?;
        Ok(x.cb.status() == CommandBufferStatus::Completed)
    })
}

/// `status`, as `MTLCommandBufferStatus`.
#[no_mangle]
pub extern "C" fn xm2v_command_buffer_status(cb: *const XCommandBuffer) -> u32 {
    guard(5, || {
        Ok(match get(cb)?.cb.status() {
            CommandBufferStatus::NotEnqueued => 0,
            CommandBufferStatus::Enqueued => 1,
            CommandBufferStatus::Committed => 2,
            CommandBufferStatus::Scheduled => 3,
            CommandBufferStatus::Completed => 4,
            CommandBufferStatus::Error => 5,
        })
    })
}

/// The command buffer's error as text, its length (0 for none). A lost device's starts with `DeviceLost`, which the
/// plugin looks for to keep the resources of work the driver may still be running, and names the Vulkan call that
/// lost it.
#[no_mangle]
pub extern "C" fn xm2v_command_buffer_error(cb: *const XCommandBuffer, out: *mut c_char, size: usize) -> usize {
    guard(0, || {
        let x = get(cb)?;
        let Some(error) = x.cb.error() else { return Ok(0) };
        let text = match error {
            CommandBufferError::DeviceLost { in_flight } => {
                let part = if in_flight { "in flight" } else { "not submitted" };
                match x.dev.dev.loss() {
                    Some(loss) => format!("DeviceLost ({part}): {} answered {:?}", loss.call, loss.result),
                    None => format!("DeviceLost ({part})"),
                }
            }
            CommandBufferError::NotRun => "NotRun: ended before its held part ran (abandoned, quiesced or torn down)".into(),
            CommandBufferError::InvalidResource => "InvalidResource: a command used a memoryless texture".into(),
            CommandBufferError::OutOfMemory => "OutOfMemory: its submission ran out of memory and never ran".into(),
            other => format!("{other:?}"),
        };
        Ok(copy_str(&text, out, size))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_command_buffer_encode_signal_event(cb: *mut XCommandBuffer, ev: *mut Event, value: u64) -> bool {
    guard(false, || {
        get(cb)?.cb.encode_signal_event(get(ev)?, value).map_err(rt("encode_signal_event"))?;
        Ok(true)
    })
}

/// `encodeSignalEventScheduled:value:` (private): the event's value rises to `value` once the command buffer is
/// scheduled, as a host set raises it. Metal takes only a shared event here; an `MTLEvent` is raised the same way.
#[no_mangle]
pub extern "C" fn xm2v_command_buffer_encode_signal_event_scheduled(
    cb: *mut XCommandBuffer,
    ev: *mut Event,
    value: u64,
) -> bool {
    guard(false, || signal_scheduled(get(cb)?, get(ev)?, value))
}

#[no_mangle]
pub extern "C" fn xm2v_command_buffer_encode_wait_event(cb: *mut XCommandBuffer, ev: *mut Event, value: u64) -> bool {
    guard(false, || {
        get(cb)?.cb.encode_wait_for_event(get(ev)?, value).map_err(rt("encode_wait_for_event"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_command_buffer_encode_signal_shared_event(
    cb: *mut XCommandBuffer,
    ev: *mut SharedEvent,
    value: u64,
) -> bool {
    guard(false, || {
        get(cb)?.cb.encode_signal_event(get(ev)?.as_event(), value).map_err(rt("encode_signal_shared_event"))?;
        Ok(true)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_command_buffer_encode_signal_shared_event_scheduled(
    cb: *mut XCommandBuffer,
    ev: *mut SharedEvent,
    value: u64,
) -> bool {
    guard(false, || signal_scheduled(get(cb)?, get(ev)?.as_event(), value))
}

#[no_mangle]
pub extern "C" fn xm2v_command_buffer_encode_wait_shared_event(
    cb: *mut XCommandBuffer,
    ev: *mut SharedEvent,
    value: u64,
) -> bool {
    guard(false, || {
        get(cb)?.cb.encode_wait_for_event(get(ev)?.as_event(), value).map_err(rt("encode_wait_shared_event"))?;
        Ok(true)
    })
}

/// Raises `event` to `value` from a scheduled handler of `x`. The runtime also runs the scheduled handlers of a command
/// buffer that ends without being scheduled (its status then `Error`); that one sets nothing, as Metal's.
fn signal_scheduled(x: &XCommandBuffer, event: &Event, value: u64) -> Result<bool, String> {
    if !same_device(event.device(), &x.dev.dev) {
        return Err("encode_signal_event_scheduled: the event is another device's".into());
    }
    let event = event.clone();
    x.cb
        .add_scheduled_handler(move |cb| {
            if cb.status() == CommandBufferStatus::Scheduled {
                event.restore_signaled_value(value);
            }
        })
        .map_err(rt("encode_signal_event_scheduled"))?;
    Ok(true)
}
