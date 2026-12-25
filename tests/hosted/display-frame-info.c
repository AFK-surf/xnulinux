// SPDX-License-Identifier: GPL-2.0-only
// CoreAnimation takes the display's refreshes from the presentation times of its frames. Without them WindowServer spins
// after a frame that takes long, and the picture stands still until there is input. In the hosted macOS, logged in, as root:
//
//   clang -o frame-info display-frame-info.c -framework CoreFoundation -framework IOKit \
//     -F/System/Library/PrivateFrameworks -framework IOMobileFramebuffer
//   ./frame-info
//
// Waits for the next frame, which the menu bar's clock draws after a minute at most. Exit status 1: no frame said when it was shown.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <stdio.h>

typedef struct __IOMobileFramebuffer *Framebuffer;
int IOMobileFramebufferOpen(io_service_t, task_port_t, uint32_t type, Framebuffer *);
CFRunLoopSourceRef IOMobileFramebufferGetRunLoopSource(Framebuffer, int type);
int IOMobileFramebufferFrameInfo(Framebuffer, void (*)(Framebuffer, uint32_t, CFDictionaryRef, void *), void *, int enable, ...);

static uint64_t start;
static int result = 1;

static void frame(Framebuffer fb, uint32_t swap, CFDictionaryRef info, void *context)
{
    uint64_t now = mach_absolute_time(), time = 0;
    CFNumberRef number = CFDictionaryGetValue(info, CFSTR("Presentation_time"));
    if (number)
        CFNumberGetValue(number, kCFNumberSInt64Type, &time);
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    result = !(time >= start && time <= now);
    printf("%s: frame %u shown %.3f ms before its notification\n", result ? "FAIL" : "ok", swap,
           (double)(int64_t)(now - time) * base.numer / base.denom / 1e6);
    CFRunLoopStop(CFRunLoopGetCurrent());
}

int main(void)
{
    Framebuffer fb;
    io_service_t display = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOMobileFramebuffer"));
    int error = IOMobileFramebufferOpen(display, mach_task_self(), 0, &fb);
    if (error) {
        printf("FAIL: no display (%#x)\n", error);
        return 1;
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IOMobileFramebufferGetRunLoopSource(fb, 3), kCFRunLoopDefaultMode);
    start = mach_absolute_time();
    error = IOMobileFramebufferFrameInfo(fb, frame, NULL, 1, "Presentation_time", NULL);
    if (error) {
        printf("FAIL: the display does not tell when it shows a frame (%#x)\n", error);
        return 1;
    }
    if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 70, false) == kCFRunLoopRunTimedOut)
        printf("FAIL: no frame in 70 s\n");
    return result;
}
