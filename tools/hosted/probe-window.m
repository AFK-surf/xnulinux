// SPDX-License-Identifier: GPL-2.0-only
// A rendering probe for the hosted macOS: one borderless window above everything (screen-saver level), for SECONDS seconds.
// MODE picks who renders its content, to tell the client's rendering from WindowServer's compositing apart:
//   draw   AppKit drawRect: four colour quadrants and a label (the client renders its layer tree)
//   image  a layer whose contents is a CGImage of the same quadrants (WindowServer gets the pixels as shared memory)
//   color  a layer with only a red background colour (WindowServer fills it itself; no client pixels at all)
//   framebuffer  an AppKit bitmap copied into the hosted x86 boot framebuffer
//   clang -fobjc-arc -framework AppKit -framework QuartzCore -framework CoreGraphics -framework IOKit probe-window.m -o probe-window
//   ./probe-window [SECONDS] [MODE]
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>

@interface ProbeView : NSView
@end
@implementation ProbeView
- (void)drawRect:(NSRect)dirty {
    NSRect b = self.bounds;
    CGFloat w = b.size.width / 2, h = b.size.height / 2;
    NSColor *colors[4] = {NSColor.systemRedColor, NSColor.systemGreenColor, NSColor.systemBlueColor, NSColor.systemYellowColor};
    for (int i = 0; i < 4; i++) {
        [colors[i] setFill];
        NSRectFill(NSMakeRect((i % 2) * w, (i / 2) * h, w, h));
    }
    NSDictionary *attrs = @{NSFontAttributeName: [NSFont boldSystemFontOfSize:36], NSForegroundColorAttributeName: NSColor.whiteColor};
    [@"xnulinux" drawAtPoint:NSMakePoint(w - 80, h - 20) withAttributes:attrs];
}
@end

static BOOL presentInHostedFramebuffer(NSWindow *window)
{
    // x86-console-boot.sh reserves a tightly packed 1280-by-800 BGRA aperture.
    const size_t width = 1280, height = 800, bytesPerPixel = 4;
    const uint32_t framebufferMemory = 0;
    CGDirectDisplayID display = CGMainDisplayID();
    if (CGDisplayPixelsWide(display) != width || CGDisplayPixelsHigh(display) != height) {
        fprintf(stderr, "probe-window: expected the hosted 1280x800 display\n");
        return NO;
    }

    NSView *view = window.contentView;
    NSBitmapImageRep *bitmap = [view bitmapImageRepForCachingDisplayInRect:view.bounds];
    if (!bitmap) {
        fprintf(stderr, "probe-window: AppKit could not allocate the view bitmap\n");
        return NO;
    }
    [view cacheDisplayInRect:view.bounds toBitmapImageRep:bitmap];
    CGImageRef image = bitmap.CGImage;
    const size_t imageWidth = image ? CGImageGetWidth(image) : 0;
    const size_t imageHeight = image ? CGImageGetHeight(image) : 0;
    if (!imageWidth || !imageHeight || imageWidth > width || imageHeight > height) {
        fprintf(stderr, "probe-window: the AppKit image does not fit the display\n");
        return NO;
    }

    CGColorSpaceRef color = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef pixels = color ? CGBitmapContextCreate(NULL, imageWidth, imageHeight, 8, 0, color,
        kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little) : NULL;
    if (color)
        CGColorSpaceRelease(color);
    if (!pixels) {
        fprintf(stderr, "probe-window: could not prepare BGRA pixels\n");
        return NO;
    }
    CGContextDrawImage(pixels, CGRectMake(0, 0, imageWidth, imageHeight), image);

    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("XnuBootDisplay"));
    if (!service) {
        CGContextRelease(pixels);
        fprintf(stderr, "probe-window: XnuBootDisplay is missing\n");
        return NO;
    }
    io_connect_t client = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &client);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS) {
        CGContextRelease(pixels);
        fprintf(stderr, "probe-window: XnuBootDisplay open failed (0x%x)\n", kr);
        return NO;
    }

    mach_vm_address_t address = 0;
    mach_vm_size_t length = 0;
    kr = IOConnectMapMemory64(client, framebufferMemory, mach_task_self(), &address, &length, kIOMapAnywhere);
    BOOL success = kr == KERN_SUCCESS && length >= width * height * bytesPerPixel;
    if (success) {
        size_t left = (width - imageWidth) / 2;
        size_t top = (height - imageHeight) / 2;
        size_t stride = CGBitmapContextGetBytesPerRow(pixels);
        const uint8_t *source = CGBitmapContextGetData(pixels);
        uint8_t *frame = (void *)(uintptr_t)address;
        for (size_t row = 0; row < imageHeight; ++row) {
            size_t offset = ((top + row) * width + left) * bytesPerPixel;
            memcpy(frame + offset, source + row * stride, imageWidth * bytesPerPixel);
        }
        fprintf(stderr, "probe-window: software scanout copied %zux%zu AppKit pixels at %zu,%zu\n",
                imageWidth, imageHeight, left, top);
    } else if (kr == KERN_SUCCESS) {
        fprintf(stderr, "probe-window: hosted framebuffer mapping is too small (%llu bytes)\n", length);
    } else {
        fprintf(stderr, "probe-window: framebuffer map failed (0x%x)\n", kr);
    }
    if (kr == KERN_SUCCESS)
        IOConnectUnmapMemory64(client, framebufferMemory, mach_task_self(), address);
    IOServiceClose(client);
    CGContextRelease(pixels);
    return success;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        double seconds = argc > 1 ? atof(argv[1]) : 30;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(340, 200, 600, 400) styleMask:NSWindowStyleMaskBorderless
                                                         backing:NSBackingStoreBuffered defer:NO];
        window.canBecomeVisibleWithoutLogin = YES;
        window.level = NSScreenSaverWindowLevel;
        const char *mode = argc > 2 ? argv[2] : "draw";
        BOOL softwareScanout = !strcmp(mode, "framebuffer");
        if (!strcmp(mode, "draw") || softwareScanout) {
            window.contentView = [[ProbeView alloc] initWithFrame:NSMakeRect(0, 0, 600, 400)];
        } else {
            NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 600, 400)];
            view.wantsLayer = YES;
            if (!strcmp(mode, "color")) {
                view.layer.backgroundColor = CGColorCreateSRGB(1, 0, 0, 1);
            } else {
                CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
                CGContextRef cg = CGBitmapContextCreate(NULL, 600, 400, 8, 0, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
                CGFloat rgb[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}};
                for (int i = 0; i < 4; i++) {
                    CGContextSetRGBFillColor(cg, rgb[i][0], rgb[i][1], rgb[i][2], 1);
                    CGContextFillRect(cg, CGRectMake((i % 2) * 300, (i / 2) * 200, 300, 200));
                }
                CGImageRef image = CGBitmapContextCreateImage(cg);
                view.layer.contents = (__bridge id)image;
                CGImageRelease(image); CGContextRelease(cg); CGColorSpaceRelease(space);
            }
            window.contentView = view;
        }
        [window orderFrontRegardless];
        if (softwareScanout && !presentInHostedFramebuffer(window))
            return 1;
        fprintf(stderr, "probe-window: %s window %ld on screen %s\n", mode, (long)window.windowNumber, window.screen ? "yes" : "no");
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            fprintf(stderr, "probe-window: WindowServer reports window visible %s\n",
                    (window.occlusionState & NSWindowOcclusionStateVisible) ? "yes" : "no");
        });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
        [NSApp run];
    }
    return 0;
}
