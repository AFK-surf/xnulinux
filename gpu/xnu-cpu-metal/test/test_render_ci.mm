// SPDX-License-Identifier: GPL-2.0-or-later
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreImage/CoreImage.h>
#import <IOSurface/IOSurface.h>
#import <objc/runtime.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sandbox.h>
#include <signal.h>
#include <unistd.h>

@interface NSObject (XnuCpuMetalPlugin)
- (id)initWithAcceleratorPort:(unsigned)port;
// Not in Metal's headers; CoreAnimation calls the first
- (id)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor error:(NSError **)error;
- (void)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor
                            completionHandler:(void (^)(id<MTLComputePipelineState>, NSError *))handler;
@end

static int run_render_pass_test(id<MTLDevice> dev, NSString *triMetallibPath) {
    printf("\n=== [Test A] Render Pass (clear blue + orange triangle -> 64x64 RGBA8) ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:triMetallibPath] error:&err];
    if (!lib) {
        fprintf(stderr, "Render: newLibraryWithURL failed: %s\n", err.localizedDescription.UTF8String);
        return 1;
    }
    id<MTLFunction> vfn = [lib newFunctionWithName:@"tri_vertex"];
    id<MTLFunction> ffn = [lib newFunctionWithName:@"tri_fragment"];
    if (!vfn || !ffn) {
        fprintf(stderr, "Render: missing vertex/fragment function\n");
        return 1;
    }

    MTLRenderPipelineDescriptor *rpd = [[MTLRenderPipelineDescriptor alloc] init];
    rpd.vertexFunction = vfn;
    rpd.fragmentFunction = ffn;
    rpd.vertexDescriptor.layouts[0].stride = 16; // no attribute names it: Metal takes no notice of it
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    if (!pso) {
        fprintf(stderr, "Render: newRenderPipelineState failed: %s\n", err.localizedDescription.UTF8String);
        return 1;
    }

    const NSUInteger W = 64, H = 64;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:W height:H mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> target = [dev newTextureWithDescriptor:td];
    id<MTLBuffer> readback = [dev newBufferWithLength:W * H * 4 options:MTLResourceStorageModeShared];
    if (!target || !readback) {
        fprintf(stderr, "Render: texture or readback buffer alloc failed\n");
        return 1;
    }

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 1.0, 1.0);

    id<MTLCommandQueue> q = [dev newCommandQueue];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> renc = [cb renderCommandEncoderWithDescriptor:pass];
    [renc setRenderPipelineState:pso];
    [renc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [renc endEncoding];

    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:target sourceSlice:0 sourceLevel:0
             sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                 toBuffer:readback destinationOffset:0 destinationBytesPerRow:W * 4 destinationBytesPerImage:W * H * 4];
    [blit endEncoding];

    [cb commit];
    [cb waitUntilCompleted];

    const uint8_t *px = (const uint8_t *)readback.contents;
    const uint8_t *center = px + (32 * W + 32) * 4;
    const uint8_t *corner = px + (2 * W + 2) * 4;
    int triPixels = 0, bluePixels = 0, otherPixels = 0;
    for (NSUInteger i = 0; i < W * H; i++) {
        const uint8_t *p = px + i * 4;
        if (p[0] > 240 && p[1] >= 45 && p[1] <= 57 && p[2] < 10 && p[3] == 255) triPixels++;
        else if (p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255) bluePixels++;
        else otherPixels++;
    }
    printf("Render pass status=%lu: center=(%u,%u,%u,%u) corner=(%u,%u,%u,%u) triPx=%d bluePx=%d otherPx=%d\n",
           (unsigned long)cb.status,
           center[0], center[1], center[2], center[3],
           corner[0], corner[1], corner[2], corner[3],
           triPixels, bluePixels, otherPixels);

    bool ok = (cb.status == MTLCommandBufferStatusCompleted) &&
              (center[0] > 240 && center[2] < 10) &&
              (corner[0] == 0 && corner[2] == 255) &&
              (triPixels > 800 && bluePixels > 2000 && otherPixels == 0);
    printf("Render pass verdict: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

static bool render_ci_blur(id<MTLDevice> dev, const uint8_t *srcBytes, size_t W, size_t H, uint8_t *outBytes) {
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    NSData *srcData = [NSData dataWithBytes:srcBytes length:W * H * 4];
    CIImage *input = [CIImage imageWithBitmapData:srcData
                                      bytesPerRow:W * 4
                                             size:CGSizeMake(W, H)
                                           format:kCIFormatRGBA8
                                       colorSpace:cs];
    CIFilter *blur = [CIFilter filterWithName:@"CIGaussianBlur"];
    [blur setValue:input forKey:kCIInputImageKey];
    [blur setValue:@(4.0) forKey:kCIInputRadiusKey];
    CIImage *output = blur.outputImage;

    NSDictionary *opts = @{
        kCIContextWorkingFormat: @(kCIFormatRGBAh),
        kCIContextCacheIntermediates: @NO,
    };
    CIContext *ctx = [CIContext contextWithMTLDevice:dev options:opts];
    if (!ctx || !output) {
        CGColorSpaceRelease(cs);
        return false;
    }

    memset(outBytes, 0x55, W * H * 4);
    NSError *err = nil;
    CIRenderDestination *dest = [[CIRenderDestination alloc] initWithBitmapData:outBytes
                                                                          width:W
                                                                         height:H
                                                                    bytesPerRow:W * 4
                                                                         format:kCIFormatRGBA8];
    dest.colorSpace = cs;
    CIRenderTask *task = [ctx startTaskToRender:output
                                       fromRect:CGRectMake(0, 0, W, H)
                                  toDestination:dest
                                        atPoint:CGPointZero
                                          error:&err];
    bool ok = false;
    if (!task) {
        fprintf(stderr, "CoreImage(%s) startTaskToRender failed: %s\n",
                dev.name.UTF8String, err.localizedDescription.UTF8String ?: "(nil)");
    } else {
        CIRenderInfo *info = [task waitUntilCompletedAndReturnError:&err];
        if (!info) {
            fprintf(stderr, "CoreImage(%s) waitUntilCompleted failed: %s\n",
                    dev.name.UTF8String, err.localizedDescription.UTF8String ?: "(nil)");
        } else {
            ok = true;
        }
    }
    CGColorSpaceRelease(cs);
    return ok;
}

static int run_coreimage_blur_test(id<MTLDevice> cpuDev) {
    printf("\n=== [Test B] CoreImage CIContext(mtlDevice:) + CIGaussianBlur (CPU Metal vs Native GPU) ===\n");
    const size_t W = 64, H = 64;
    uint8_t srcBytes[W * H * 4];
    memset(srcBytes, 0, sizeof(srcBytes));
    // White 16x16 square in center [24..40), alpha=255 everywhere
    for (size_t y = 0; y < H; y++) {
        for (size_t x = 0; x < W; x++) {
            uint8_t *p = srcBytes + (y * W + x) * 4;
            bool inside = (x >= 24 && x < 40 && y >= 24 && y < 40);
            p[0] = inside ? 255 : 0;
            p[1] = inside ? 255 : 0;
            p[2] = inside ? 255 : 0;
            p[3] = 255;
        }
    }

    uint8_t cpuOut[W * H * 4];
    uint8_t gpuOut[W * H * 4];

    if (!render_ci_blur(cpuDev, srcBytes, W, H, cpuOut)) {
        printf("CoreImage CIGaussianBlur verdict: FAIL (CPU Metal render failed)\n");
        return 1;
    }

    id<MTLDevice> nativeDev = MTLCreateSystemDefaultDevice();
    if (!nativeDev || !render_ci_blur(nativeDev, srcBytes, W, H, gpuOut)) {
        printf("CoreImage CIGaussianBlur verdict: FAIL (Native GPU reference render failed)\n");
        return 1;
    }

    int maxErr = 0;
    double sumErr = 0.0;
    size_t nonZeroDiff = 0;
    for (size_t i = 0; i < W * H * 4; i++) {
        int d = abs((int)cpuOut[i] - (int)gpuOut[i]);
        if (d > maxErr) maxErr = d;
        if (d > 0) nonZeroDiff++;
        sumErr += (double)d;
    }
    double meanErr = sumErr / (double)(W * H * 4);

    const uint8_t *cc = cpuOut + (32 * W + 32) * 4;
    const uint8_t *ce = cpuOut + (22 * W + 32) * 4;
    const uint8_t *co = cpuOut + (2 * W + 2) * 4;
    const uint8_t *gc = gpuOut + (32 * W + 32) * 4;
    const uint8_t *ge = gpuOut + (22 * W + 32) * 4;
    const uint8_t *go = gpuOut + (2 * W + 2) * 4;

    printf("CPU Metal (%s): center=(%u,%u,%u,%u) edge_2px_out=(%u,%u,%u,%u) corner=(%u,%u,%u,%u)\n",
           cpuDev.name.UTF8String,
           cc[0], cc[1], cc[2], cc[3], ce[0], ce[1], ce[2], ce[3], co[0], co[1], co[2], co[3]);
    printf("Native GPU (%s): center=(%u,%u,%u,%u) edge_2px_out=(%u,%u,%u,%u) corner=(%u,%u,%u,%u)\n",
           nativeDev.name.UTF8String,
           gc[0], gc[1], gc[2], gc[3], ge[0], ge[1], ge[2], ge[3], go[0], go[1], go[2], go[3]);
    printf("Pixel diff (64x64x4=%zu channels): maxErr=%d, meanErr=%.4f, nonZeroDiff=%zu\n",
           W * H * 4, maxErr, meanErr, nonZeroDiff);

    bool ok = (cc[0] > 180) && (ce[0] > 20 && ce[0] < cc[0]) && (co[0] < 10) && (maxErr <= 20) && (meanErr < 4.0);
    printf("CoreImage CIGaussianBlur verdict: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

// What a browser's GPU process asks of the device (ANGLE, Dawn and Skia Graphite over Metal), each read back
static int run_browser_pass_test(id<MTLDevice> dev, NSString *triMetallibPath) {
    printf("\n=== [Test C] What a browser's GPU process asks ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:triMetallibPath] error:&err];
    id<MTLFunction> vfn = [lib newFunctionWithName:@"tri_vertex"];
    id<MTLFunction> orange = [lib newFunctionWithName:@"tri_fragment"];
    id<MTLFunction> green = [lib newFunctionWithName:@"tri_fragment_green"];
    id<MTLFunction> kernel = [lib newFunctionWithName:@"fill_index"];
    if (!vfn || !orange || !green || !kernel) { fprintf(stderr, "C: a function is missing from the library\n"); return 1; }
    const NSUInteger W = 64, H = 64;
    id<MTLCommandQueue> q = [dev newCommandQueue];
    int failed = 0;
    #define CHECK(cond, ...) do { if (!(cond)) { failed++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

    auto texture = [&](MTLPixelFormat f, NSUInteger samples, MTLTextureUsage usage) {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:W height:H mipmapped:NO];
        td.usage = usage;
        td.storageMode = MTLStorageModePrivate;
        if (samples > 1) { td.textureType = MTLTextureType2DMultisample; td.sampleCount = samples; }
        return [dev newTextureWithDescriptor:td];
    };
    auto pipeline = [&](id<MTLFunction> frag, NSUInteger samples) {
        MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor alloc] init];
        d.vertexFunction = vfn;
        d.fragmentFunction = frag;
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        d.rasterSampleCount = samples;
        NSError *e = nil;
        id<MTLRenderPipelineState> p = [dev newRenderPipelineStateWithDescriptor:d error:&e];
        if (!p) fprintf(stderr, "C: pipeline: %s\n", e.localizedDescription.UTF8String);
        return p;
    };
    // The texels of `t`, through a copy with options to a buffer
    auto read = [&](id<MTLTexture> t) {
        id<MTLBuffer> b = [dev newBufferWithLength:W * H * 4 options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                     toBuffer:b destinationOffset:0 destinationBytesPerRow:W * 4 destinationBytesPerImage:W * H * 4
                      options:MTLBlitOptionNone];
        [blit endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        return b;
    };
    auto at = [&](id<MTLBuffer> b, NSUInteger x, NSUInteger y) { return (const uint8_t *)b.contents + (y * W + x) * 4; };
    auto isOrange = [](const uint8_t *p) { return p[0] > 240 && p[1] >= 45 && p[1] <= 57 && p[2] < 10; };
    auto isGreen = [](const uint8_t *p) { return p[0] < 10 && p[1] > 240 && p[2] < 10; };
    auto isBlue = [](const uint8_t *p) { return p[0] == 0 && p[1] == 0 && p[2] == 255; };
    auto pass = [&](id<MTLTexture> color, id<MTLTexture> resolve, MTLStoreAction store, id<MTLTexture> depth) {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = color;
        d.colorAttachments[0].resolveTexture = resolve;
        d.colorAttachments[0].loadAction = MTLLoadActionClear;
        d.colorAttachments[0].storeAction = store;
        d.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 1.0, 1.0);
        if (depth) {
            d.depthAttachment.texture = depth;
            d.depthAttachment.loadAction = MTLLoadActionClear;
            d.depthAttachment.storeAction = MTLStoreActionDontCare;
            d.depthAttachment.clearDepth = 1.0;
        }
        return d;
    };
    const MTLTextureUsage kTarget = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;

    // 1. The sample counts: the device's own answer, and four samples resolved into a texture
    CHECK([dev supportsTextureSampleCount:1], "supportsTextureSampleCount:1 is NO");
    CHECK(![dev supportsTextureSampleCount:3], "supportsTextureSampleCount:3 is YES");
    if ([dev supportsTextureSampleCount:4]) {
        id<MTLTexture> ms = texture(MTLPixelFormatRGBA8Unorm, 4, MTLTextureUsageRenderTarget);
        id<MTLTexture> resolved = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
        id<MTLRenderPipelineState> p4 = pipeline(orange, 4);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass(ms, resolved, MTLStoreActionMultisampleResolve, nil)];
        [enc setRenderPipelineState:p4];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        id<MTLBuffer> b = read(resolved);
        int partly = 0;   // texels on the triangle's edge hold some of both colours
        for (NSUInteger i = 0; i < W * H; i++) {
            const uint8_t *px = (const uint8_t *)b.contents + i * 4;
            if (px[0] > 20 && px[0] < 235 && px[2] > 20 && px[2] < 235) partly++;
        }
        CHECK(isOrange(at(b, 32, 32)), "resolve: the centre is (%u,%u,%u), not the triangle", at(b, 32, 32)[0], at(b, 32, 32)[1], at(b, 32, 32)[2]);
        CHECK(isBlue(at(b, 2, 2)), "resolve: the corner is (%u,%u,%u), not the clear colour", at(b, 2, 2)[0], at(b, 2, 2)[1], at(b, 2, 2)[2]);
        CHECK(partly > 20, "resolve: %d texels between the two colours (the edges are not resolved from samples)", partly);
        printf("  four samples resolved: %d edge texels between the colours\n", partly);
    } else {
        printf("  the device takes no 4-sample textures: the resolve is not run\n");
    }

    // 2. A store action left unknown by the descriptor and set by the encoder
    {
        id<MTLTexture> t = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass(t, nil, MTLStoreActionUnknown, nil)];
        [enc setRenderPipelineState:pipeline(orange, 1)];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc setColorStoreAction:MTLStoreActionStore atIndex:0];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        CHECK(cb.status == MTLCommandBufferStatusCompleted, "store action set by the encoder: status %lu", (unsigned long)cb.status);
        CHECK(isOrange(at(read(t), 32, 32)), "store action set by the encoder: the triangle was not kept");
    }

    // 3. Depth bias: a second triangle at the same depth passes `greater` only with a bias
    for (int biased = 0; biased < 2; biased++) {
        id<MTLTexture> t = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
        id<MTLTexture> depth = texture(MTLPixelFormatDepth16Unorm, 1, MTLTextureUsageRenderTarget);
        MTLDepthStencilDescriptor *dsd = [[MTLDepthStencilDescriptor alloc] init];
        dsd.depthCompareFunction = MTLCompareFunctionAlways;
        dsd.depthWriteEnabled = YES;
        id<MTLDepthStencilState> always = [dev newDepthStencilStateWithDescriptor:dsd];
        dsd.depthCompareFunction = MTLCompareFunctionGreater;
        id<MTLDepthStencilState> greater = [dev newDepthStencilStateWithDescriptor:dsd];
        auto withDepth = [&](id<MTLFunction> frag) {
            MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor alloc] init];
            d.vertexFunction = vfn;
            d.fragmentFunction = frag;
            d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
            d.depthAttachmentPixelFormat = MTLPixelFormatDepth16Unorm;
            return [dev newRenderPipelineStateWithDescriptor:d error:nil];
        };
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass(t, nil, MTLStoreActionStore, depth)];
        [enc setDepthStencilState:always];
        [enc setRenderPipelineState:withDepth(orange)];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc setDepthStencilState:greater];
        if (biased) [enc setDepthBias:16.0f slopeScale:0.0f clamp:0.0f];
        [enc setRenderPipelineState:withDepth(green)];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        const uint8_t *c = at(read(t), 32, 32);
        if (biased) CHECK(isGreen(c), "depth bias: the triangle pushed further did not pass, centre (%u,%u,%u)", c[0], c[1], c[2]);
        else CHECK(isOrange(c), "no depth bias: the second triangle at the same depth passed, centre (%u,%u,%u)", c[0], c[1], c[2]);
    }

    // 4. Lines for triangles: the outline, not the inside
    {
        id<MTLTexture> t = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass(t, nil, MTLStoreActionStore, nil)];
        [enc setRenderPipelineState:pipeline(orange, 1)];
        [enc setTriangleFillMode:MTLTriangleFillModeLines];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        id<MTLBuffer> b = read(t);
        int drawn = 0;
        for (NSUInteger i = 0; i < W * H; i++) if (isOrange((const uint8_t *)b.contents + i * 4)) drawn++;
        CHECK(isBlue(at(b, 32, 32)), "fill mode lines: the inside of the triangle was filled");
        CHECK(drawn > 60 && drawn < 600, "fill mode lines: %d texels drawn, not an outline", drawn);
    }

    // 5. A draw whose counts are in a buffer
    {
        id<MTLTexture> t = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
        MTLDrawPrimitivesIndirectArguments args = {3, 1, 0, 0};
        id<MTLBuffer> indirect = [dev newBufferWithBytes:&args length:sizeof(args) options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass(t, nil, MTLStoreActionStore, nil)];
        [enc setRenderPipelineState:pipeline(orange, 1)];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle indirectBuffer:indirect indirectBufferOffset:0];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        CHECK(isOrange(at(read(t), 32, 32)), "indirect draw: no triangle");
    }

    // 6. The samples that passed, counted into the pass's visibility buffer
    {
        id<MTLTexture> t = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
        id<MTLBuffer> counts = [dev newBufferWithLength:16 options:MTLResourceStorageModeShared];
        memset(counts.contents, 0, 16);
        MTLRenderPassDescriptor *d = pass(t, nil, MTLStoreActionStore, nil);
        d.visibilityResultBuffer = counts;
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:d];
        [enc setRenderPipelineState:pipeline(orange, 1)];
        [enc setVisibilityResultMode:MTLVisibilityResultModeCounting offset:8];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:8];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        const uint64_t *n = (const uint64_t *)counts.contents;
        CHECK(n[0] == 0 && n[1] > 800 && n[1] < 2000, "visibility: %llu and %llu samples counted (the triangle is about 1350)",
              (unsigned long long)n[0], (unsigned long long)n[1]);
    }

    // 7. Copies: a buffer into a texture with options, and one whole texture into another
    {
        id<MTLBuffer> src = [dev newBufferWithLength:W * H * 4 options:MTLResourceStorageModeShared];
        uint8_t *bytes = (uint8_t *)src.contents;
        for (NSUInteger i = 0; i < W * H; i++) { bytes[i * 4] = (uint8_t)i; bytes[i * 4 + 1] = (uint8_t)(i >> 8); bytes[i * 4 + 2] = 0x5a; bytes[i * 4 + 3] = 0xff; }
        id<MTLTexture> a = texture(MTLPixelFormatRGBA8Unorm, 1, MTLTextureUsageShaderRead);
        id<MTLTexture> b = texture(MTLPixelFormatRGBA8Unorm, 1, MTLTextureUsageShaderRead);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromBuffer:src sourceOffset:0 sourceBytesPerRow:W * 4 sourceBytesPerImage:W * H * 4 sourceSize:MTLSizeMake(W, H, 1)
                   toTexture:a destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0) options:MTLBlitOptionNone];
        [blit copyFromTexture:a toTexture:b];
        [blit optimizeContentsForGPUAccess:b];
        [blit endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        CHECK(memcmp(read(b).contents, src.contents, W * H * 4) == 0, "copies: the texels that came back are not the bytes sent");
    }

    // 8. A kernel over a grid of one axis whose threadgroups do not divide it
    {
        id<MTLComputePipelineState> cp = [dev newComputePipelineStateWithFunction:kernel error:&err];
        if (!cp) { failed++; printf("  FAIL: compute pipeline: %s\n", err.localizedDescription.UTF8String); }
        else {
            const NSUInteger n = 100003;
            id<MTLBuffer> out = [dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared];
            memset(out.contents, 0, n * 4);
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:cp];
            [enc setBuffer:out offset:0 atIndex:0];
            [enc dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(cp.threadExecutionWidth, 1, 1)];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            const uint32_t *v = (const uint32_t *)out.contents;
            NSUInteger wrong = 0, first = 0;
            for (NSUInteger i = 0; i < n; i++) if (v[i] != i * 2 + 1 && !wrong++) first = i;
            CHECK(wrong == 0, "kernel over %lu threads (%lu a threadgroup): %lu wrong, the first at %lu", (unsigned long)n,
                  (unsigned long)cp.threadExecutionWidth, (unsigned long)wrong, (unsigned long)first);
        }
    }
    // 9. Texels through the CPU: padded rows, and blocks of a compressed format
    {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:8 height:8 mipmapped:NO];
        id<MTLTexture> t = [dev newTextureWithDescriptor:td];
        const NSUInteger pitch = 48, rows = 8, len = pitch * (rows - 1) + 8 * 4;   // 16 bytes of padding after each row but the last
        uint8_t *in = (uint8_t *)malloc(len), *out = (uint8_t *)malloc(len);
        for (NSUInteger i = 0; i < len; i++) in[i] = (uint8_t)(i * 7 + 1);
        memset(out, 0xee, len);
        [t replaceRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 slice:0 withBytes:in bytesPerRow:pitch bytesPerImage:0];
        [t getBytes:out bytesPerRow:pitch bytesPerImage:0 fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 slice:0];
        bool same = true;
        for (NSUInteger y = 0; y < rows; y++) same = same && !memcmp(in + y * pitch, out + y * pitch, 32);
        CHECK(same, "texels through the CPU: rows %lu bytes apart did not come back", (unsigned long)pitch);
        free(in); free(out);
        if ([dev supportsBCTextureCompression]) {
            MTLTextureDescriptor *bd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBC1_RGBA width:8 height:8 mipmapped:NO];
            id<MTLTexture> bc = [dev newTextureWithDescriptor:bd];
            uint8_t blocks[32], back[32];   // two rows of two blocks of eight bytes
            for (int i = 0; i < 32; i++) blocks[i] = (uint8_t)(i * 13 + 5);
            memset(back, 0, sizeof back);
            [bc replaceRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 slice:0 withBytes:blocks bytesPerRow:16 bytesPerImage:0];
            [bc getBytes:back bytesPerRow:16 bytesPerImage:0 fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 slice:0];
            CHECK(!memcmp(blocks, back, 32), "texels through the CPU: the blocks of a BC1 texture did not come back");
        } else {
            printf("  the device takes no BC textures: their blocks are not sent\n");
        }
    }

    // 11. Swizzled textures and views, and a texture and sampler taken from an array at a run-time index
    {
        id<MTLFunction> sample = [lib newFunctionWithName:@"tri_fragment_texture"];
        id<MTLFunction> pairs = [lib newFunctionWithName:@"tri_fragment_pairs"];
        CHECK(sample && pairs, "the texture functions are missing from the library");
        id<MTLSamplerState> nearest = [dev newSamplerStateWithDescriptor:[[MTLSamplerDescriptor alloc] init]];
        auto solid = [&](uint8_t r, uint8_t g, uint8_t b, uint8_t a, const MTLTextureSwizzleChannels *sw) {
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
            td.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
            if (sw) td.swizzle = *sw;
            id<MTLTexture> t = [dev newTextureWithDescriptor:td];
            uint8_t px[4 * 4 * 4];
            for (int i = 0; i < 16; i++) { px[i * 4] = r; px[i * 4 + 1] = g; px[i * 4 + 2] = b; px[i * 4 + 3] = a; }
            [t replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:px bytesPerRow:16];
            return t;
        };
        // The centre of a triangle drawn with `frag` over textures `t0` and `t1`
        auto drawn = [&](id<MTLFunction> frag, id<MTLTexture> t0, id<MTLTexture> t1) {
            id<MTLTexture> target = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass(target, nil, MTLStoreActionStore, nil)];
            id<MTLRenderPipelineState> p = pipeline(frag, 1);
            if (p) {
                [enc setRenderPipelineState:p];
                [enc setFragmentTexture:t0 atIndex:0];
                [enc setFragmentSamplerState:nearest atIndex:0];
                if (t1) { [enc setFragmentTexture:t1 atIndex:1]; [enc setFragmentSamplerState:nearest atIndex:1]; }
                [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            return at(read(target), 32, 32);
        };
        auto is = [](const uint8_t *p, int r, int g, int b, int a) {
            return abs(p[0] - r) <= 1 && abs(p[1] - g) <= 1 && abs(p[2] - b) <= 1 && abs(p[3] - a) <= 1;
        };
        #define SHOWN(p) p[0], p[1], p[2], p[3]

        MTLTextureSwizzleChannels bgr1 = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleBlue, MTLTextureSwizzleGreen, MTLTextureSwizzleRed, MTLTextureSwizzleOne);
        id<MTLTexture> swizzled = solid(10, 20, 30, 40, &bgr1);
        MTLTextureSwizzleChannels has = swizzled.swizzle;
        CHECK(has.red == MTLTextureSwizzleBlue && has.alpha == MTLTextureSwizzleOne, "swizzle: the texture does not say the one it was made with");
        const uint8_t *px = drawn(sample, swizzled, nil);
        CHECK(is(px, 30, 20, 10, 255), "swizzle of a descriptor: (10,20,30,40) through (blue,green,red,one) is (%u,%u,%u,%u)", SHOWN(px));

        id<MTLTexture> plain = solid(10, 20, 30, 40, nullptr);
        MTLTextureSwizzleChannels zr1a = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleZero, MTLTextureSwizzleRed, MTLTextureSwizzleOne, MTLTextureSwizzleAlpha);
        id<MTLTexture> view = [plain newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm textureType:MTLTextureType2D
                                                           levels:NSMakeRange(0, 1) slices:NSMakeRange(0, 1) swizzle:zr1a];
        CHECK(view != nil, "swizzle of a view: no view");
        if (view) {
            px = drawn(sample, view, nil);
            CHECK(is(px, 0, 10, 255, 40), "swizzle of a view: (10,20,30,40) through (zero,red,one,alpha) is (%u,%u,%u,%u)", SHOWN(px));
            // a view made without one reads through its texture's
            id<MTLTexture> again = [view newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm];
            px = drawn(sample, again, nil);
            CHECK(is(px, 0, 10, 255, 40), "a view of a swizzled view: (%u,%u,%u,%u)", SHOWN(px));
        }
        px = drawn(sample, plain, nil);
        CHECK(is(px, 10, 20, 30, 40), "the texture under a swizzled view: (%u,%u,%u,%u)", SHOWN(px));

        // A depth texture cleared to a half, read as a colour through (red, zero, zero, one): GLES 3's (d, 0, 0, 1)
        {
            id<MTLTexture> depth = texture(MTLPixelFormatDepth32Float, 1, kTarget);
            id<MTLTexture> unused = texture(MTLPixelFormatRGBA8Unorm, 1, kTarget);
            MTLRenderPassDescriptor *d = pass(unused, nil, MTLStoreActionDontCare, depth);
            d.depthAttachment.clearDepth = 0.5;
            d.depthAttachment.storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            [[cb renderCommandEncoderWithDescriptor:d] endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            MTLTextureSwizzleChannels r001 = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed, MTLTextureSwizzleZero, MTLTextureSwizzleZero, MTLTextureSwizzleOne);
            id<MTLTexture> dv = [depth newTextureViewWithPixelFormat:MTLPixelFormatDepth32Float textureType:MTLTextureType2D
                                                              levels:NSMakeRange(0, 1) slices:NSMakeRange(0, 1) swizzle:r001];
            CHECK(dv != nil, "swizzle of a depth texture: no view");
            if (dv) {
                px = drawn(sample, dv, nil);
                CHECK(is(px, 128, 0, 0, 255), "swizzle of a depth texture: depth 0.5 through (red,zero,zero,one) is (%u,%u,%u,%u)", SHOWN(px));
            }
        }

        // (64,0,0,255) and (0,128,0,255), each through its own sampler: their sum
        px = drawn(pairs, solid(64, 0, 0, 255, nullptr), solid(0, 128, 0, 255, nullptr));
        CHECK(is(px, 64, 128, 0, 255), "a texture and sampler from an array at a computed index: the sum is (%u,%u,%u,%u)", SHOWN(px));
        #undef SHOWN
        printf("  swizzles and texture pairs at a computed index: read\n");
    }
    // 12. A surface read while its writer holds the lock, and again once it has been locked after the write
    {
        const int w = 64, h = 64;
        IOSurfaceRef surf = IOSurfaceCreate((__bridge CFDictionaryRef)@{ (id)kIOSurfaceWidth: @(w), (id)kIOSurfaceHeight: @(h),
            (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA') });
        auto fillRows = [&](int y0, int y1, uint32_t c) {
            uint8_t *p = (uint8_t *)IOSurfaceGetBaseAddress(surf); size_t bpr = IOSurfaceGetBytesPerRow(surf);
            for (int y = y0; y < y1; y++) for (int x = 0; x < w; x++) memcpy(p + y * bpr + x * 4, &c, 4);
        };
        IOSurfaceLock(surf, 0, nullptr); fillRows(0, h, 0xff101010); IOSurfaceUnlock(surf, 0, nullptr);
        MTLTextureDescriptor *sd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
        id<MTLTexture> st = [dev newTextureWithDescriptor:sd iosurface:surf plane:0];
        auto texel = [&](int y) { uint32_t v = 0;
            [st getBytes:&v bytesPerRow:4 fromRegion:MTLRegionMake2D(w / 2, y, 1, 1) mipmapLevel:0]; return v; };
        IOSurfaceLock(surf, 0, nullptr);
        fillRows(0, h / 2, 0xff2030f0);
        uint32_t midTop = texel(8), midBottom = texel(h - 8);
        fillRows(h / 2, h, 0xff2030f0);
        IOSurfaceUnlock(surf, 0, nullptr);
        IOSurfaceLock(surf, 0, nullptr); IOSurfaceUnlock(surf, 0, nullptr);
        uint32_t top = texel(8), bottom = texel(h - 8);
        printf("  a surface read under its writer's lock: %08x %08x, then %08x %08x\n", midTop, midBottom, top, bottom);
        CHECK(midTop == 0xff2030f0 && midBottom == 0xff101010, "a half-written surface read %08x %08x", midTop, midBottom);
        CHECK(top == 0xff2030f0 && bottom == 0xff2030f0, "a surface read %08x %08x after the lock that followed its write", top, bottom);
        CFRelease(surf);
    }
    // 13. getBytes of a multisampled texture: each pixel's samples one after another, rows at the caller's pitch
    if ([dev supportsTextureSampleCount:4]) {
        auto multisampled = [&](MTLPixelFormat f, MTLStorageMode sm) {
            MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:8 height:4 mipmapped:NO];
            d.textureType = MTLTextureType2DMultisample; d.sampleCount = 4; d.storageMode = sm; d.usage = kTarget;
            return [dev newTextureWithDescriptor:d];
        };
        auto cleared = [&](id<MTLTexture> color, id<MTLTexture> depth, bool stencil) {
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            if (color) {
                rp.colorAttachments[0].texture = color; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                rp.colorAttachments[0].clearColor = MTLClearColorMake(0x11 / 255.0, 0x22 / 255.0, 0x33 / 255.0, 0x44 / 255.0);
            }
            if (depth) {
                rp.depthAttachment.texture = depth; rp.depthAttachment.loadAction = MTLLoadActionClear;
                rp.depthAttachment.storeAction = MTLStoreActionStore; rp.depthAttachment.clearDepth = 0.5;
            }
            if (stencil) {
                rp.stencilAttachment.texture = depth; rp.stencilAttachment.loadAction = MTLLoadActionClear;
                rp.stencilAttachment.storeAction = MTLStoreActionStore; rp.stencilAttachment.clearStencil = 0x5a;
            }
            id<MTLCommandBuffer> cb = [q commandBuffer];
            [[cb renderCommandEncoderWithDescriptor:rp] endEncoding]; [cb commit]; [cb waitUntilCompleted];
        };
        // the samples of n texels, then what the call left alone
        auto samples = [](const float *got, int n, float want) { for (int i = 0; i < n * 4; i++) if (got[i] != want) return false; return got[n * 4] == -7; };
        float got[40];
        auto untouched = [&] { for (float &f : got) f = -7; };

        id<MTLTexture> depth = multisampled(MTLPixelFormatDepth32Float, MTLStorageModeShared);
        cleared(nil, depth, false);
        untouched(); [depth getBytes:got bytesPerRow:8 * 16 fromRegion:MTLRegionMake2D(7, 3, 1, 1) mipmapLevel:0];
        CHECK(samples(got, 1, 0.5f), "a texel of a 4-sample depth texture cleared to 0.5 reads %g %g %g %g, then %g", got[0], got[1], got[2], got[3], got[4]);
        // two texels a row (32 bytes), a row every 36 bytes
        untouched(); [depth getBytes:got bytesPerRow:36 fromRegion:MTLRegionMake2D(6, 1, 2, 3) mipmapLevel:0];
        CHECK(samples(got, 2, 0.5f) && samples(got + 9, 2, 0.5f) && samples(got + 18, 2, 0.5f) && got[27] == -7,
              "rows of a 4-sample depth texture 36 bytes apart: the first starts %g and ends before %g, the second starts %g", got[0], got[8], got[9]);
        // a row every 0 bytes: each over the one before
        untouched(); [depth getBytes:got bytesPerRow:0 fromRegion:MTLRegionMake2D(6, 1, 2, 3) mipmapLevel:0];
        CHECK(samples(got, 2, 0.5f), "rows of a 4-sample depth texture 0 bytes apart leave %g after the first row", got[8]);

        id<MTLTexture> priv = multisampled(MTLPixelFormatDepth32Float, MTLStorageModePrivate);
        cleared(nil, priv, false);
        untouched(); [priv getBytes:got bytesPerRow:8 * 16 fromRegion:MTLRegionMake2D(7, 3, 1, 1) mipmapLevel:0];
        CHECK(samples(got, 1, 0.5f), "a texel of a private 4-sample depth texture reads %g %g %g %g, then %g", got[0], got[1], got[2], got[3], got[4]);

        // depth with stencil: the depth alone, four bytes a sample
        id<MTLTexture> ds = multisampled(MTLPixelFormatDepth32Float_Stencil8, MTLStorageModeShared);
        cleared(nil, ds, true);
        untouched(); [ds getBytes:got bytesPerRow:8 * 32 fromRegion:MTLRegionMake2D(7, 3, 1, 1) mipmapLevel:0];
        CHECK(samples(got, 1, 0.5f), "a texel of a 4-sample depth and stencil texture reads %g %g %g %g, then %g", got[0], got[1], got[2], got[3], got[4]);

        id<MTLTexture> color = multisampled(MTLPixelFormatRGBA8Unorm, MTLStorageModeShared);
        cleared(color, nil, false);
        uint32_t px[5] = { 0xeeeeeeee, 0xeeeeeeee, 0xeeeeeeee, 0xeeeeeeee, 0xeeeeeeee };
        [color getBytes:px bytesPerRow:8 * 16 fromRegion:MTLRegionMake2D(7, 3, 1, 1) mipmapLevel:0];
        CHECK(px[0] == 0x44332211 && px[1] == px[0] && px[2] == px[0] && px[3] == px[0] && px[4] == 0xeeeeeeee,
              "a texel of a 4-sample RGBA8Unorm texture reads %08x %08x %08x %08x, then %08x", px[0], px[1], px[2], px[3], px[4]);
    }
    #undef CHECK
    printf("Browser passes verdict: %s\n", failed ? "FAIL" : "PASS");
    return failed ? 1 : 0;
}

// [[barycentric_coord]]: the device says it has it (Blender and other programs ask first), and the weights are right
static int run_barycentric_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Barycentric coordinates ===\n");
    if (!dev.supportsShaderBarycentricCoordinates) { printf("Barycentric: the device says no\n"); return 1; }
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    MTLRenderPipelineDescriptor *rpd = [[MTLRenderPipelineDescriptor alloc] init];
    rpd.vertexFunction = [lib newFunctionWithName:@"full_vertex"];
    rpd.fragmentFunction = [lib newFunctionWithName:@"full_fragment_barycentric"];
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    if (!pso) { printf("Barycentric: no pipeline: %s\n", err.localizedDescription.UTF8String); return 1; }

    const NSUInteger N = 64;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                  width:N height:N mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> target = [dev newTextureWithDescriptor:td];
    id<MTLBuffer> readback = [dev newBufferWithLength:N * N * 16 options:MTLResourceStorageModeShared];
    if (!target || !readback) { printf("Barycentric: no texture or buffer\n"); return 1; }
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLRenderCommandEncoder> renc = [cb renderCommandEncoderWithDescriptor:pass];
    [renc setRenderPipelineState:pso];
    [renc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [renc endEncoding];
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:target sourceSlice:0 sourceLevel:0
             sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(N, N, 1)
                 toBuffer:readback destinationOffset:0 destinationBytesPerRow:N * 16 destinationBytesPerImage:N * N * 16];
    [blit endEncoding];
    [cb commit];
    [cb waitUntilCompleted];

    const float *px = (const float *)readback.contents;
    float worst = 0;
    for (NSUInteger y = 0; y < N; y++) {
        for (NSUInteger x = 0; x < N; x++) {
            float b1 = (x + 0.5f) / (2 * N), b2 = (N - y - 0.5f) / (2 * N), want[3] = {1 - b1 - b2, b1, b2};
            for (int i = 0; i < 3; i++) worst = fmaxf(worst, fabsf(px[(y * N + x) * 4 + i] - want[i]));
        }
    }
    bool ok = cb.status == MTLCommandBufferStatusCompleted && worst < 1e-4f;
    printf("Barycentric verdict: %s (status %lu, largest difference %g)\n", ok ? "PASS" : "FAIL", (unsigned long)cb.status, worst);
    return ok ? 0 : 1;
}

// A shader argument that is a reference to an array of structs (`const constant Item (&items)[]`), as Blender's are
static int run_array_reference_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== References to arrays of structs ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"array_reference"] error:&err];
    if (!pso) { printf("Array reference: no pipeline: %s\n", err.localizedDescription.UTF8String); return 1; }
    struct Item { int32_t position[4]; float color[4]; int32_t size[2], offset; uint32_t flags; } items[4] = {};
    for (uint32_t i = 0; i < 4; i++) { items[i].color[1] = 10.0f * i; items[i].flags = i + 1; }
    id<MTLBuffer> in = [dev newBufferWithBytes:items length:sizeof(items) options:MTLResourceStorageModeShared];
    id<MTLBuffer> out = [dev newBufferWithLength:4 * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc setComputePipelineState:pso];
    [enc setBuffer:in offset:0 atIndex:0];
    [enc setBuffer:in offset:0 atIndex:1];
    [enc setBuffer:out offset:0 atIndex:2];
    [enc dispatchThreads:MTLSizeMake(4, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const float *got = (const float *)out.contents;
    bool ok = cb.status == MTLCommandBufferStatusCompleted;
    for (uint32_t i = 0; i < 4; i++) ok = ok && got[i] == 11.0f * i + 1;
    printf("Array reference verdict: %s (%g %g %g %g)\n", ok ? "PASS" : "FAIL", got[0], got[1], got[2], got[3]);
    return ok ? 0 : 1;
}

// Textures bound to the function, their samplers in an argument buffer, as Blender's EEVEE has them.
// The buffer's layout comes from the function, or from a list of arguments as WebKit's WebGPU makes it.
static int run_argument_sampler_test(id<MTLDevice> dev, NSString *metallibPath, bool listed) {
    printf("\n=== Bound textures through an argument buffer's samplers (%s layout) ===\n", listed ? "listed" : "the function's");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    id<MTLFunction> fn = [lib newFunctionWithName:@"argument_samplers"];
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:fn error:&err];
    if (!pso) { printf("Argument samplers: no pipeline: %s\n", err.localizedDescription.UTF8String); return 1; }
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float width:2 height:1 mipmapped:NO];
    id<MTLTexture> textures[2];
    for (int i = 0; i < 2; i++) {
        const float texels[2] = {10.0f * i + 1, 10.0f * i + 3};
        textures[i] = [dev newTextureWithDescriptor:td];
        [textures[i] replaceRegion:MTLRegionMake2D(0, 0, 2, 1) mipmapLevel:0 withBytes:texels bytesPerRow:sizeof(texels)];
    }
    id<MTLArgumentEncoder> args = [fn newArgumentEncoderWithBufferIndex:0];
    if (listed) {
        NSMutableArray *list = [NSMutableArray array];
        for (NSUInteger i = 0; i < 3; i++) {
            MTLArgumentDescriptor *a = [MTLArgumentDescriptor argumentDescriptor];
            a.dataType = MTLDataTypeSampler;
            a.index = i;
            [list addObject:a];
        }
        id<MTLArgumentEncoder> encoder = [dev newArgumentEncoderWithArguments:list];
        if (!encoder || encoder.encodedLength != args.encodedLength) {
            printf("Argument samplers verdict: FAIL (%lu bytes, wanted %lu)\n", (unsigned long)encoder.encodedLength, (unsigned long)args.encodedLength);
            return 1;
        }
        args = encoder;
    }
    id<MTLBuffer> table = [dev newBufferWithLength:args.encodedLength options:MTLResourceStorageModeShared];
    [args setArgumentBuffer:table offset:0];
    NSMutableArray *samplers = [NSMutableArray array];
    for (int i = 0; i < 3; i++) {
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.supportArgumentBuffers = YES;
        sd.minFilter = sd.magFilter = i == 1 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.sAddressMode = i == 2 ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
        [samplers addObject:[dev newSamplerStateWithDescriptor:sd]];
        [args setSamplerState:samplers[i] atIndex:i];
    }
    id<MTLBuffer> out = [dev newBufferWithLength:4 * sizeof(float) options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc setComputePipelineState:pso];
    [enc setTexture:textures[0] atIndex:0];
    [enc setTexture:textures[1] atIndex:1];
    [enc setBuffer:table offset:0 atIndex:0];
    [enc setBuffer:out offset:0 atIndex:1];
    [enc dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const float *got = (const float *)out.contents;
    bool ok = cb.status == MTLCommandBufferStatusCompleted && got[0] == 1 && got[1] == 2 && got[2] == 1 && got[3] == 11;
    printf("Argument samplers verdict: %s (%g %g %g %g)\n", ok ? "PASS" : "FAIL", got[0], got[1], got[2], got[3]);
    return ok ? 0 : 1;
}

// Commands of an indirect command buffer: the CPU writes one, a kernel another, a blit resets the first.
// WebKit draws WebGPU's render bundles so.
static int run_indirect_commands_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Indirect command buffers ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    id<MTLCommandQueue> queue = [dev newCommandQueue];
    MTLRenderPipelineDescriptor *rpd = [MTLRenderPipelineDescriptor new];
    rpd.vertexFunction = [lib newFunctionWithName:@"given_vertex"];
    rpd.fragmentFunction = [lib newFunctionWithName:@"tri_fragment"];
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    rpd.supportIndirectCommandBuffers = YES;
    id<MTLRenderPipelineState> draw = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    id<MTLFunction> encode = [lib newFunctionWithName:@"encode_draw"];
    id<MTLComputePipelineState> encodePso = [dev newComputePipelineStateWithFunction:encode error:&err];
    MTLComputePipelineDescriptor *cpd = [MTLComputePipelineDescriptor new];
    cpd.computeFunction = [lib newFunctionWithName:@"indirect_fill"];
    cpd.supportIndirectCommandBuffers = YES;
    id<MTLComputePipelineState> fill = [dev newComputePipelineStateWithDescriptor:cpd options:MTLPipelineOptionNone reflection:nil error:&err];
    if (!draw || !encodePso || !fill) { printf("Indirect commands: no pipeline: %s\n", err.localizedDescription.UTF8String); return 1; }

    // Two triangles, one over the left half of the target and one over the right
    const float corners[6][4] = {{-3, -1, 0, 1}, {0, -1, 0, 1}, {0, 5, 0, 1}, {3, -1, 0, 1}, {0, -1, 0, 1}, {0, 5, 0, 1}};
    const uint16_t indices[3] = {0, 1, 2};
    id<MTLBuffer> vertices = [dev newBufferWithBytes:corners length:sizeof(corners) options:MTLResourceStorageModeShared];
    id<MTLBuffer> index = [dev newBufferWithBytes:indices length:sizeof(indices) options:MTLResourceStorageModeShared];
    MTLIndirectCommandBufferDescriptor *d = [MTLIndirectCommandBufferDescriptor new];
    d.commandTypes = MTLIndirectCommandTypeDraw | MTLIndirectCommandTypeDrawIndexed;
    d.inheritPipelineState = NO;
    d.inheritBuffers = NO;
    d.maxVertexBufferBindCount = 1;
    id<MTLIndirectCommandBuffer> icb = [dev newIndirectCommandBufferWithDescriptor:d maxCommandCount:2 options:MTLResourceStorageModeShared];
    if (icb.size != 2) { printf("Indirect commands verdict: FAIL (no buffer)\n"); return 1; }
    id<MTLIndirectRenderCommand> first = [icb indirectRenderCommandAtIndex:0];
    [first setRenderPipelineState:draw];
    [first setVertexBuffer:vertices offset:0 atIndex:0];
    [first drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:3 indexType:MTLIndexTypeUInt16 indexBuffer:index
               indexBufferOffset:0 instanceCount:1 baseVertex:0 baseInstance:0];
    [[icb indirectRenderCommandAtIndex:1] setRenderPipelineState:draw];
    id<MTLArgumentEncoder> args = [encode newArgumentEncoderWithBufferIndex:0];
    id<MTLBuffer> table = [dev newBufferWithLength:args.encodedLength options:MTLResourceStorageModeShared];
    [args setArgumentBuffer:table offset:0];
    [args setIndirectCommandBuffer:icb atIndex:0];

    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:8 height:8 mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    int seen[2] = {0, 0};
    for (int pass = 0; pass < 2; pass++) {
        id<MTLTexture> target = [dev newTextureWithDescriptor:td];
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        if (pass == 0) {
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:encodePso];
            [enc setBuffer:table offset:0 atIndex:0];
            [enc setBuffer:vertices offset:3 * sizeof(corners[0]) atIndex:1];
            [enc useResource:icb usage:MTLResourceUsageWrite];
            [enc dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
            [enc endEncoding];
        } else {
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            [blit resetCommandsInBuffer:icb withRange:NSMakeRange(0, 1)];
            [blit endEncoding];
        }
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = target;
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
        [enc useResource:vertices usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [enc useResource:index usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [enc executeCommandsInBuffer:icb withRange:NSMakeRange(0, 2)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        uint8_t px[8 * 8 * 4];
        [target getBytes:px bytesPerRow:32 fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0];
        seen[pass] = (px[4 * 32 + 4 * 1] ? 1 : 0) | (px[4 * 32 + 4 * 6] ? 2 : 0);
    }

    d = [MTLIndirectCommandBufferDescriptor new];
    d.commandTypes = MTLIndirectCommandTypeConcurrentDispatchThreads;
    d.inheritPipelineState = NO;
    d.inheritBuffers = NO;
    d.maxKernelBufferBindCount = 2;
    icb = [dev newIndirectCommandBufferWithDescriptor:d maxCommandCount:2 options:MTLResourceStorageModeShared];
    id<MTLBuffer> out = [dev newBufferWithLength:512 options:MTLResourceStorageModeShared];
    const uint32_t start[2] = {100, 200}; // the second at an offset
    id<MTLBuffer> values = [dev newBufferWithLength:512 options:MTLResourceStorageModeShared];
    for (int i = 0; i < 2; i++) {
        memcpy((uint8_t *)values.contents + 256 * i, &start[i], 4);
        id<MTLIndirectComputeCommand> c = [icb indirectComputeCommandAtIndex:i];
        [c setComputePipelineState:fill];
        [c setKernelBuffer:out offset:256 * i atIndex:0];
        [c setKernelBuffer:values offset:256 * i atIndex:1];
        [c concurrentDispatchThreads:MTLSizeMake(4, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
    }
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc useResource:out usage:MTLResourceUsageWrite];
    [enc useResource:values usage:MTLResourceUsageRead];
    [enc executeCommandsInBuffer:icb withRange:NSMakeRange(0, 2)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const uint32_t *got = (const uint32_t *)out.contents;
    bool ok = seen[0] == 3 && seen[1] == 2 && got[0] == 100 && got[3] == 103 && got[64] == 200 && got[67] == 203;
    printf("Indirect commands verdict: %s (halves drawn %d, then %d; %u %u %u %u)\n", ok ? "PASS" : "FAIL", seen[0], seen[1],
           got[0], got[3], got[64], got[67]);
    return ok ? 0 : 1;
}

// A pipeline says what its functions bind. Blender binds nothing else.
static int run_reflection_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Reflection ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    NSMutableString *got = [NSMutableString string];
    void (^tell)(NSString *, NSArray *) = ^(NSString *stage, NSArray<id<MTLBinding>> *bindings) {
        for (id<MTLBinding> b in bindings) {
            [got appendFormat:@"%@ %@ %lu@%lu access %lu%s%s", stage, b.name, (unsigned long)b.type, (unsigned long)b.index,
                              (unsigned long)b.access, b.isUsed ? "" : " unused", b.isArgument ? "" : " descriptor"];
            if ([b conformsToProtocol:@protocol(MTLBufferBinding)]) {
                id<MTLBufferBinding> m = (id<MTLBufferBinding>)b;
                [got appendFormat:@" size %lu align %lu", (unsigned long)m.bufferDataSize, (unsigned long)m.bufferAlignment];
                for (MTLStructMember *e in m.bufferStructType.members)
                    [got appendFormat:@" %@+%lu:%lu", e.name, (unsigned long)e.offset, (unsigned long)e.dataType];
            }
            if ([b conformsToProtocol:@protocol(MTLTextureBinding)])
                [got appendFormat:@" texture %lu", (unsigned long)((id<MTLTextureBinding>)b).textureType];
            [got appendString:@"\n"];
        }
    };
    MTLComputePipelineReflection *cr = nil;
    MTLRenderPipelineReflection *rr = nil, *none = nil;
    [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"array_reference"]
                                     options:MTLPipelineOptionBindingInfo | MTLPipelineOptionBufferTypeInfo reflection:&cr error:&err];
    tell(@"kernel", cr.bindings);
    MTLRenderPipelineDescriptor *rpd = [MTLRenderPipelineDescriptor new];
    rpd.vertexFunction = [lib newFunctionWithName:@"tri_vertex"];
    rpd.fragmentFunction = [lib newFunctionWithName:@"tri_fragment_texture"];
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    [dev newRenderPipelineStateWithDescriptor:rpd options:MTLPipelineOptionBindingInfo reflection:&rr error:&err];
    tell(@"vertex", rr.vertexBindings);
    tell(@"fragment", rr.fragmentBindings);
    [dev newRenderPipelineStateWithDescriptor:rpd options:MTLPipelineOptionNone reflection:&none error:&err];
    NSString *item = @"position+0:%d color+16:%d size+32:%d offset+40:%d flags+44:%d";
    item = [NSString stringWithFormat:item, (int)MTLDataTypeInt4, (int)MTLDataTypeFloat4, (int)MTLDataTypeInt2, (int)MTLDataTypeInt,
                                            (int)MTLDataTypeUInt];
    NSString *want = [NSString stringWithFormat:@"kernel items 0@0 access 0 size 48 align 16 %@\nkernel four 0@1 access 0 size 48 align 16 %@\n"
                                                 "kernel out 0@2 access 1 size 4 align 4\n"
                                                 "fragment t 2@0 access 0 texture 2\nfragment s 3@0 access 0\n", item, item];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    bool ok = [got isEqualToString:want] && !none && cr.arguments.count == 3 && cr.arguments[0].isActive &&
              [cr.arguments[2] isKindOfClass:[MTLArgument class]] && rr.fragmentArguments.count == 2;
#pragma clang diagnostic pop
    printf("%sReflection verdict: %s\n", got.UTF8String, ok ? "PASS" : "FAIL");
    if (!ok) printf("wanted:\n%s", want.UTF8String);
    return ok ? 0 : 1;
}

// A function says what it takes: programs look up a shader's constants to give them their values
static int run_function_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== What functions take ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    NSMutableString *got = [NSMutableString string];
    NSDictionary<NSString *, MTLFunctionConstant *> *constants = [lib newFunctionWithName:@"constant_fill"].functionConstantsDictionary;
    for (NSString *name in [constants.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
        MTLFunctionConstant *c = constants[name];
        [got appendFormat:@"%@ %@ type %lu index %lu required %d\n", name, c.name, (unsigned long)c.type, (unsigned long)c.index, c.required];
    }
    for (NSString *name in @[ @"attribute_vertex", @"patch_vertex", @"tri_vertex" ]) {
        id<MTLFunction> f = [lib newFunctionWithName:name];
        [got appendFormat:@"%@ %d %d", name, f.vertexAttributes != nil, f.stageInputAttributes != nil];
        for (MTLVertexAttribute *a in f.vertexAttributes)
            [got appendFormat:@" %@ %lu type %lu active %d patch %d point %d", a.name, (unsigned long)a.attributeIndex,
                              (unsigned long)a.attributeType, a.isActive, a.isPatchData, a.isPatchControlPointData];
        [got appendString:@"\n"];
    }
    // The constant by the index its description gives
    MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
    uint32_t first = 50;
    bool backwards = true;
    [values setConstantValue:&first type:constants[@"first_value"].type atIndex:constants[@"first_value"].index];
    [values setConstantValue:&backwards type:constants[@"backwards"].type atIndex:constants[@"backwards"].index];
    id<MTLFunction> fill = [lib newFunctionWithName:@"constant_fill" constantValues:values error:&err];
    id<MTLComputePipelineState> pso = fill ? [dev newComputePipelineStateWithFunction:fill error:&err] : nil;
    id<MTLBuffer> out = [dev newBufferWithLength:4 * 4 options:MTLResourceStorageModeShared];
    if (pso) {
        id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:pso];
        [enc setBuffer:out offset:0 atIndex:0];
        [enc dispatchThreads:MTLSizeMake(4, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    const uint32_t *v = (const uint32_t *)out.contents;
    [got appendFormat:@"left %lu, filled %u %u\n", (unsigned long)fill.functionConstantsDictionary.count, v[0], v[3]];
    NSString *want = [NSString stringWithFormat:@"backwards backwards type %d index 5 required 0\nfirst_value first_value type %d index 3 required 1\n"
                                                 "attribute_vertex 1 1 p 0 type %d active 1 patch 0 point 0\n"
                                                 "patch_vertex 1 1 p 0 type %d active 1 patch 0 point 1\ntri_vertex 0 0\nleft 0, filled 50 47\n",
                                                (int)MTLDataTypeBool, (int)MTLDataTypeUInt, (int)MTLDataTypeFloat2, (int)MTLDataTypeFloat2];
    bool ok = [got isEqualToString:want];
    printf("%sFunction verdict: %s\n", got.UTF8String, ok ? "PASS" : "FAIL");
    if (!ok) printf("wanted:\n%s", want.UTF8String);
    return ok ? 0 : 1;
}

// A kernel that has its data fetched for it, as SceneKit's animation does: a point for each thread and a tag for all, from
// element 2 on, with the stride in the pipeline or given by the encoder
static int run_stage_in_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Attributes of a kernel ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    struct { uint16_t skipped[2]; float x, y; uint32_t rest; } points[6];
    for (int i = 0; i < 6; i++) points[i] = {{0xffff, 0xffff}, 10.0f + i, 20.0f + i, 0xffffffff};
    const uint32_t tag = 7;
    bool ok = true;
    for (int dynamic = 0; dynamic < 2; dynamic++) {
        MTLComputePipelineDescriptor *cpd = [MTLComputePipelineDescriptor new];
        cpd.computeFunction = [lib newFunctionWithName:@"fetch"];
        MTLStageInputOutputDescriptor *in = [MTLStageInputOutputDescriptor stageInputOutputDescriptor];
        in.attributes[0].format = MTLAttributeFormatFloat2;
        in.attributes[0].offset = 4;
        in.attributes[0].bufferIndex = 2;
        in.attributes[1].format = MTLAttributeFormatUInt;
        in.attributes[1].bufferIndex = 3;
        in.layouts[2].stride = dynamic ? MTLBufferLayoutStrideDynamic : sizeof points[0];
        in.layouts[2].stepFunction = MTLStepFunctionThreadPositionInGridX;
        in.layouts[2].stepRate = 1;
        in.layouts[3].stepFunction = MTLStepFunctionConstant; // its stride stays 0
        in.layouts[3].stepRate = 0;
        cpd.stageInputDescriptor = in;
        id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithDescriptor:cpd options:MTLPipelineOptionNone reflection:nil error:&err];
        id<MTLBuffer> out = [dev newBufferWithLength:4 * 16 options:MTLResourceStorageModeShared];
        if (pso) {
            id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso];
            id<MTLBuffer> from = [dev newBufferWithBytes:points length:sizeof points options:MTLResourceStorageModeShared];
            if (dynamic) [enc setBuffer:from offset:0 attributeStride:sizeof points[0] atIndex:2];
            else [enc setBuffer:from offset:0 atIndex:2];
            [enc setBytes:&tag length:sizeof tag atIndex:3];
            [enc setBuffer:out offset:0 atIndex:5];
            [enc setStageInRegion:MTLRegionMake1D(2, 4)];
            [enc dispatchThreads:MTLSizeMake(4, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
        }
        const float *v = (const float *)out.contents;
        printf("%s stride:", dynamic ? "encoder's" : "pipeline's");
        for (int i = 0; i < 4; i++) {
            printf(" %g %g %g %g,", v[4 * i], v[4 * i + 1], v[4 * i + 2], v[4 * i + 3]);
            ok = ok && v[4 * i] == 12 + i && v[4 * i + 1] == 22 + i && v[4 * i + 2] == 7 && v[4 * i + 3] == i;
        }
        printf(" %s\n", pso ? "" : err.localizedDescription.UTF8String);
    }
    printf("Kernel attributes verdict: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

// A line that comes from behind the camera: an end of it is a million pixels away
static int run_long_line_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Lines from behind the camera ===\n");
    const NSUInteger W = 1024, H = 512;
    const float lines[3][8] = {{265.96f, 408.0f, -107.236f, -107.125f, -227.027f, -69.458f, 653.123f, 653.158f},
                               {76.399f, 280.623f, -705.667f, -705.496f, -216.415f, 28.509f, 561.95f, 561.994f},
                               {-181.152f, 356.477f, -328.753f, -328.62f, 2.927f, -353.738f, 430.376f, 430.433f}};
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    MTLRenderPipelineDescriptor *rpd = [MTLRenderPipelineDescriptor new];
    rpd.vertexFunction = [lib newFunctionWithName:@"given_vertex"];
    rpd.fragmentFunction = [lib newFunctionWithName:@"tri_fragment"];
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    if (!pso) { printf("Lines: no pipeline: %s\n", err.localizedDescription.UTF8String); return 1; }
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:W height:H mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> target = [dev newTextureWithDescriptor:td];
    id<MTLBuffer> out = [dev newBufferWithLength:W * H * 4 options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [dev newCommandQueue];
    bool ok = true;
    for (const float *v : lines) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = target;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> renc = [cb renderCommandEncoderWithDescriptor:pass];
        [renc setRenderPipelineState:pso];
        [renc setVertexBytes:v length:8 * sizeof(float) atIndex:0];
        [renc drawPrimitives:MTLPrimitiveTypeLine vertexStart:0 vertexCount:2];
        [renc endEncoding];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromTexture:target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                     toBuffer:out destinationOffset:0 destinationBytesPerRow:W * 4 destinationBytesPerImage:W * H * 4];
        [blit endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        // both ends' projections lie on the line through the visible part, also the one behind the camera
        double x0 = (v[0] / v[3] + 1) * W / 2, y0 = (1 - v[1] / v[3]) * H / 2, x1 = (v[4] / v[7] + 1) * W / 2, y1 = (1 - v[5] / v[7]) * H / 2;
        long painted = 0, off = 0;
        for (NSUInteger y = 0; y < H; y++)
            for (NSUInteger x = 0; x < W; x++) {
                if (!((const uint8_t *)out.contents)[(y * W + x) * 4]) continue;
                painted++;
                off += fabs((x + 0.5 - x0) * (y1 - y0) - (y + 0.5 - y0) * (x1 - x0)) > 1.5 * hypot(x1 - x0, y1 - y0);
            }
        printf("  %ld pixels, %ld of them off the line\n", painted, off);
        ok = ok && cb.status == MTLCommandBufferStatusCompleted && painted > 100 && !off;
    }
    printf("Lines verdict: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

// One pipeline of the test library, for an 8-bit color target
static id<MTLRenderPipelineState> color_pipeline(id<MTLDevice> dev, id<MTLLibrary> lib, NSString *vertex, NSString *fragment,
                                                 MTLVertexDescriptor *vertices) {
    NSError *err = nil;
    MTLRenderPipelineDescriptor *rpd = [MTLRenderPipelineDescriptor new];
    rpd.vertexFunction = [lib newFunctionWithName:vertex];
    rpd.fragmentFunction = [lib newFunctionWithName:fragment];
    rpd.vertexDescriptor = vertices;
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    if (!pso) printf("no pipeline of %s: %s\n", vertex.UTF8String, err.localizedDescription.UTF8String);
    return pso;
}

static MTLRenderPassDescriptor *cleared(id<MTLTexture> target) {
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = target;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    return rp;
}

static id<MTLTexture> small_target(id<MTLDevice> dev) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    return [dev newTextureWithDescriptor:td];
}

static uint32_t pixel(id<MTLTexture> target, NSUInteger x, NSUInteger y) {
    uint32_t value = 0;
    [target getBytes:&value bytesPerRow:64 fromRegion:MTLRegionMake2D(x, y, 1, 1) mipmapLevel:0];
    return value;
}

static int run_parallel_encoder_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Parallel render encoder ===\n");
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:nil];
    id<MTLRenderPipelineState> green = color_pipeline(dev, lib, @"full_vertex", @"tri_fragment_green", nil);
    id<MTLRenderPipelineState> white = color_pipeline(dev, lib, @"given_vertex", @"tri_fragment", nil);
    if (!green || !white) { printf("Parallel encoder verdict: FAIL\n"); return 1; }
    id<MTLTexture> target = small_target(dev);
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLParallelRenderCommandEncoder> parallel = [cb parallelRenderCommandEncoderWithDescriptor:cleared(target)];
    id<MTLRenderCommandEncoder> first = [parallel renderCommandEncoder], second = [parallel renderCommandEncoder];
    // The second one, encoded before the first and on another thread: white over the upper half
    dispatch_sync(dispatch_queue_create("second", NULL), ^{
        float corners[3][4] = {{-5, 0, 0, 1}, {5, 0, 0, 1}, {0, 10, 0, 1}};
        [second setRenderPipelineState:white];
        [second setVertexBytes:corners length:sizeof(corners) atIndex:0];
        memset(corners, 0, sizeof(corners));
        [second drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [second endEncoding];
    });
    // The first one: green over the left half, by a scissor that ends with it
    [first setRenderPipelineState:green];
    [first setScissorRect:(MTLScissorRect){0, 0, 8, 16}];
    [first drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [first endEncoding];
    [parallel endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    uint32_t got[4] = {pixel(target, 3, 3), pixel(target, 12, 3), pixel(target, 3, 12), pixel(target, 12, 12)};
    BOOL ok = got[0] == 0xffffffff && got[1] == 0xffffffff && got[2] == 0xff00ff00 && (got[3] & 0xffffff) == 0;
    printf("Parallel encoder verdict: %s (%08x %08x %08x %08x)\n", ok ? "PASS" : "FAIL", got[0], got[1], got[2], got[3]);
    return !ok;
}

// Each of these gives a compute pipeline
static int run_pipeline_calls_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Calls that make a compute pipeline ===\n");
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:nil];
    id<MTLFunction> function = [lib newFunctionWithName:@"fill_index"];
    MTLComputePipelineDescriptor *cpd = [MTLComputePipelineDescriptor new];
    cpd.computeFunction = function;
    __block int made = 0;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    void (^count)(id<MTLComputePipelineState>, NSError *) = ^(id<MTLComputePipelineState> pso, NSError *error) {
        if (pso && !error) made++;
        dispatch_semaphore_signal(done);
    };
    count([dev newComputePipelineStateWithFunction:function error:nil], nil);
    count([dev newComputePipelineStateWithDescriptor:cpd options:MTLPipelineOptionNone reflection:nil error:nil], nil);
    count([(NSObject *)dev newComputePipelineStateWithDescriptor:cpd error:nil], nil);
    [dev newComputePipelineStateWithFunction:function completionHandler:count];
    [(NSObject *)dev newComputePipelineStateWithDescriptor:cpd completionHandler:count];
    int answered = 0;
    while (answered < 5 && !dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC))) answered++;
    printf("Pipeline calls verdict: %s (%d of 5)\n", made == 5 ? "PASS" : "FAIL", made);
    return made != 5;
}

static int run_patches_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Tessellation, and a stride set by the encoder ===\n");
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:nil];
    MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
    vd.attributes[0].format = MTLVertexFormatFloat2;
    vd.layouts[0].stride = 8;
    vd.layouts[0].stepFunction = MTLVertexStepFunctionPerPatchControlPoint;
    id<MTLRenderPipelineState> patch = color_pipeline(dev, lib, @"patch_vertex", @"tri_fragment", vd);
    vd = [MTLVertexDescriptor vertexDescriptor];
    vd.attributes[0].format = MTLVertexFormatFloat2;
    vd.layouts[0].stride = MTLBufferLayoutStrideDynamic;
    id<MTLRenderPipelineState> strided = color_pipeline(dev, lib, @"attribute_vertex", @"tri_fragment", vd);
    if (!patch || !strided) { printf("Patches verdict: FAIL\n"); return 1; }
    const __fp16 factors[6] = {4, 4, 4, 4, 4, 4};
    id<MTLBuffer> factorBuffer = [dev newBufferWithBytes:factors length:sizeof(factors) options:MTLResourceStorageModeShared];
    const float corners[4][2] = {{-1, 0}, {1, 0}, {1, 1}, {-1, 1}};
    // The left half, with a stride of 16, between vertices that would cover the right one
    const float spaced[6][2] = {{-3, -1}, {3, -1}, {0, -1}, {0, 5}, {0, 5}, {0, -1}};
    id<MTLTexture> bent = small_target(dev), left = small_target(dev);
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:cleared(bent)];
    [enc setRenderPipelineState:patch];
    [enc setVertexBytes:corners length:sizeof(corners) atIndex:0];
    [enc setTessellationFactorBuffer:factorBuffer offset:0 instanceStride:0];
    [enc drawPatches:4 patchStart:0 patchCount:1 patchIndexBuffer:nil patchIndexBufferOffset:0 instanceCount:1 baseInstance:0];
    [enc endEncoding];
    enc = [cb renderCommandEncoderWithDescriptor:cleared(left)];
    [enc setRenderPipelineState:strided];
    [enc setVertexBytes:spaced length:sizeof(spaced) attributeStride:16 atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    // Above the edge, in its bend, beside the bend, below it
    BOOL drawn[4] = {pixel(bent, 8, 4) == ~0u, pixel(bent, 8, 10) == ~0u, pixel(bent, 0, 10) == ~0u, pixel(bent, 8, 14) == ~0u};
    BOOL halves[2] = {pixel(left, 4, 8) == ~0u, pixel(left, 12, 8) == ~0u};
    BOOL ok = drawn[0] && drawn[1] && !drawn[2] && !drawn[3] && halves[0] && !halves[1];
    printf("Patches verdict: %s (patch %d %d %d %d, stride %d %d)\n", ok ? "PASS" : "FAIL", drawn[0], drawn[1], drawn[2],
           drawn[3], halves[0], halves[1]);
    return !ok;
}

@interface NSObject (XcmDagTest)
- (id<MTLLibrary>)newLibraryWithDAG:(NSString *)dag functions:(NSArray<id<MTLFunction>> *)functions error:(NSError **)error;
@end

// Two specializations of one [[stitchable]] function (different constants and names) joined by a stitching graph or
// DAG text, then linked into a kernel, as MPSGraph does
static int run_stitched_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Stitched libraries with specialized functions ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    auto specialize = [&](float bias, NSString *name) -> id<MTLFunction> {
        MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
        [cv setConstantValue:&bias type:MTLDataTypeFloat atIndex:7];
        MTLFunctionDescriptor *fd = [MTLFunctionDescriptor functionDescriptor];
        fd.name = @"biased_add";
        fd.specializedName = name;
        fd.constantValues = cv;
        return [lib newFunctionWithDescriptor:fd error:&err];
    };
    id<MTLFunction> f10 = specialize(10.0f, @"biased_10");
    id<MTLFunction> f20 = specialize(20.0f, @"biased_20");
    MTLCompileOptions *uopts = [MTLCompileOptions new];
    uopts.allowReferencingUndefinedSymbols = YES;
    NSString *ksrc =
        @"#include <metal_stdlib>\nusing namespace metal;\n"
        @"[[stitchable]] float stitched_add(float x) asm(\"stitched_add\");\n"
        @"kernel void call_stitched(const device float *in [[buffer(0)]], device float *out [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
        @"    out[i] = stitched_add(in[i]);\n"
        @"}\n";
    id<MTLLibrary> klib = [dev newLibraryWithSource:ksrc options:uopts error:&err];
    id<MTLFunction> caller = [klib newFunctionWithName:@"call_stitched"];
    if (!f10 || !f20 || !caller) { printf("Stitched verdict: FAIL (functions: %s)\n", err.localizedDescription.UTF8String ?: "?"); return 1; }

    MTLFunctionStitchingInputNode *in0 = [[MTLFunctionStitchingInputNode alloc] initWithArgumentIndex:0];
    MTLFunctionStitchingFunctionNode *n1 = [[MTLFunctionStitchingFunctionNode alloc] initWithName:@"biased_10" arguments:@[in0] controlDependencies:@[]];
    MTLFunctionStitchingFunctionNode *n2 = [[MTLFunctionStitchingFunctionNode alloc] initWithName:@"biased_20" arguments:@[n1] controlDependencies:@[]];
    MTLFunctionStitchingGraph *graph = [[MTLFunctionStitchingGraph alloc] initWithFunctionName:@"stitched_add" nodes:@[n1] outputNode:n2 attributes:@[]];
    MTLStitchedLibraryDescriptor *sd = [MTLStitchedLibraryDescriptor new];
    sd.functionGraphs = @[graph];
    sd.functions = @[f10, f20];
    id<MTLLibrary> byDesc = [dev newLibraryWithStitchedDescriptor:sd error:&err];
    NSString *dag =
        @"DAGS {\n"
        @"stitched_add {\n"
        @"ALWAYS_INLINE;\n"
        @"NODE(n1) : FUNCTION(biased_10), INPUT(0);\n"
        @"OUTPUT(n2) : FUNCTION(biased_20), NODE(n1);\n"
        @"}\n}\n";
    id<MTLLibrary> byDag = [(NSObject *)dev newLibraryWithDAG:dag functions:@[f10, f20] error:&err];
    if (!byDesc || !byDag) {
        printf("Stitched verdict: FAIL (desc=%p dag=%p err=%s)\n", (__bridge void *)byDesc, (__bridge void *)byDag,
               err.localizedDescription.UTF8String ?: "?");
        return 1;
    }
    const float input[4] = {1, 2, 3, 4};
    id<MTLBuffer> inBuf = [dev newBufferWithBytes:input length:sizeof(input) options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> queue = [dev newCommandQueue];
    bool ok = true;
    for (int mode = 0; mode < 2; mode++) {
        id<MTLLibrary> slib = mode ? byDag : byDesc;
        id<MTLFunction> stitched = [slib newFunctionWithName:@"stitched_add"];
        MTLComputePipelineDescriptor *cpd = [MTLComputePipelineDescriptor new];
        cpd.computeFunction = caller;
        MTLLinkedFunctions *linked = [MTLLinkedFunctions linkedFunctions];
        linked.privateFunctions = stitched ? @[stitched] : @[];
        cpd.linkedFunctions = linked;
        id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithDescriptor:cpd options:MTLPipelineOptionNone reflection:nil error:&err];
        id<MTLBuffer> outBuf = [dev newBufferWithLength:sizeof(input) options:MTLResourceStorageModeShared];
        if (!pso) {
            printf("Stitched %s: no pipeline: %s\n", mode ? "DAG" : "descriptor", err.localizedDescription.UTF8String ?: "?");
            ok = false;
            continue;
        }
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:pso];
        [enc setBuffer:inBuf offset:0 atIndex:0];
        [enc setBuffer:outBuf offset:0 atIndex:1];
        [enc dispatchThreads:MTLSizeMake(4, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        const float *got = (const float *)outBuf.contents;
        bool pass = cb.status == MTLCommandBufferStatusCompleted;
        for (int i = 0; i < 4; i++) pass = pass && got[i] == input[i] + 30.0f;
        printf("Stitched %s: %g %g %g %g\n", mode ? "DAG" : "descriptor", got[0], got[1], got[2], got[3]);
        ok = ok && pass;
    }
    printf("Stitched verdict: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

// Automatic and placement heaps: sub-allocation, aliasing at an explicit offset, placed textures, and useHeap:
static int run_heap_test(id<MTLDevice> dev, NSString *metallibPath) {
    printf("\n=== Heaps (automatic, placement, aliasing) ===\n");
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:metallibPath] error:&err];
    id<MTLComputePipelineState> fillPso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"fill_index"] error:&err];
    if (!fillPso) { printf("Heap verdict: FAIL (no pipeline)\n"); return 1; }

    MTLHeapDescriptor *hd = [MTLHeapDescriptor new];
    hd.type = MTLHeapTypeAutomatic;
    hd.storageMode = MTLStorageModeShared;
    hd.size = 64 * 1024;
    id<MTLHeap> autoHeap = [dev newHeapWithDescriptor:hd];
    id<MTLBuffer> ab = [autoHeap newBufferWithLength:256 options:MTLResourceStorageModeShared];
    NSUInteger usedBefore = autoHeap.usedSize;
    BOOL aliasBefore = ab.isAliasable;
    [ab makeAliasable];
    BOOL aliasAfter = ab.isAliasable;

    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:8 height:8 mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    MTLSizeAndAlign tsa = [dev heapTextureSizeAndAlignWithDescriptor:td];
    MTLSizeAndAlign bsa = [dev heapBufferSizeAndAlignWithLength:1024 options:MTLResourceStorageModeShared];

    hd.type = MTLHeapTypePlacement;
    hd.size = MAX((NSUInteger)(64 * 1024), tsa.size + tsa.align + 4096);
    id<MTLHeap> placeHeap = [dev newHeapWithDescriptor:hd];
    id<MTLBuffer> bA = [placeHeap newBufferWithLength:256 options:MTLResourceStorageModeShared offset:256];
    id<MTLBuffer> bB = [placeHeap newBufferWithLength:256 options:MTLResourceStorageModeShared offset:256];
    NSUInteger texOff = ((1024 + tsa.align - 1) / tsa.align) * tsa.align;
    id<MTLTexture> ht = [placeHeap newTextureWithDescriptor:td offset:texOff];
    if (!autoHeap || !ab || !placeHeap || !bA || !bB || !ht) {
        printf("Heap verdict: FAIL (alloc auto=%p ab=%p place=%p bA=%p bB=%p ht=%p)\n",
               (__bridge void *)autoHeap, (__bridge void *)ab, (__bridge void *)placeHeap,
               (__bridge void *)bA, (__bridge void *)bB, (__bridge void *)ht);
        return 1;
    }
    memset(bA.contents, 0, 256);
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc useHeap:placeHeap];
    [enc setComputePipelineState:fillPso];
    [enc setBuffer:bA offset:0 atIndex:0];
    [enc dispatchThreads:MTLSizeMake(8, 1, 1) threadsPerThreadgroup:MTLSizeMake(8, 1, 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const uint32_t *got = (const uint32_t *)bB.contents;
    BOOL aliased = cb.status == MTLCommandBufferStatusCompleted && got[0] == 1 && got[1] == 3 && got[7] == 15;
    BOOL ok = (ab.heap == autoHeap) && (usedBefore >= 256) && !aliasBefore && aliasAfter &&
              (bsa.size >= 1024 && bsa.align >= 256) && (tsa.size > 0 && tsa.align > 0) &&
              (bA.heap == placeHeap && bA.heapOffset == 256 && bB.heapOffset == 256) &&
              (ht.heap == placeHeap && ht.heapOffset == texOff) && aliased;
    printf("Heap verdict: %s (used=%lu alias=%d->%d bOff=%lu tOff=%lu got=%u,%u,%u)\n",
           ok ? "PASS" : "FAIL", (unsigned long)usedBefore, aliasBefore, aliasAfter,
           (unsigned long)bA.heapOffset, (unsigned long)ht.heapOffset, got[0], got[1], got[7]);
    return ok ? 0 : 1;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc < 3) {
            fprintf(stderr, "Usage: %s <XnuCpuMetal.bundle> <tri.metallib> [no-write|no-stderr]\n", argv[0]);
            return 2;
        }
        // "no-write": the process may write no file from here on
        bool noWrite = argc > 3 && !strcmp(argv[3], "no-write");
        if (noWrite) {
            char *why = nullptr;
            if (sandbox_init("(version 1)(allow default)(deny file-write*)", 0, &why) != 0) {
                fprintf(stderr, "sandbox_init: %s\n", why ?: "?");
                return 1;
            }
            int fd = open("/tmp/test_render_ci.probe", O_CREAT | O_WRONLY, 0600);
            if (fd >= 0) { fprintf(stderr, "the sandbox still lets the process write a file\n"); return 1; }
        }
        // "no-stderr": every write to stderr fails from here on (a pipe nobody reads), as in a service started without
        // one; what the test says after this is on stdout
        bool noStderr = argc > 3 && !strcmp(argv[3], "no-stderr");
        if (noStderr) {
            int p[2];
            signal(SIGPIPE, SIG_IGN);
            if (pipe(p) != 0 || close(p[0]) != 0 || dup2(p[1], 2) != 2) { printf("no pipe for stderr\n"); return 1; }
            if (write(2, "x", 1) >= 0) { printf("stderr still takes a write\n"); return 1; }
        }
        NSBundle *bundle = [NSBundle bundleWithPath:[NSString stringWithUTF8String:argv[1]]];
        NSError *loadErr = nil;
        if (!bundle || ![bundle loadAndReturnError:&loadErr]) {
            fprintf(stderr, "Failed to load bundle: %s\n", loadErr.localizedDescription.UTF8String);
            return 1;
        }
        id<MTLDevice> dev = [[[bundle principalClass] alloc] initWithAcceleratorPort:0];
        if (!dev) {
            printf("initWithAcceleratorPort returned nil\n");
            return 1;
        }
        printf("Loaded device: %s\n", dev.name.UTF8String);
        int rc1 = run_render_pass_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc3 = run_browser_pass_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc4 = run_barycentric_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc5 = run_array_reference_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc6 = run_reflection_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc7 = run_long_line_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc8 = run_argument_sampler_test(dev, [NSString stringWithUTF8String:argv[2]], false);
        int rc9 = run_argument_sampler_test(dev, [NSString stringWithUTF8String:argv[2]], true);
        int rc10 = run_indirect_commands_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc11 = run_parallel_encoder_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc12 = run_patches_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc13 = run_pipeline_calls_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc14 = run_function_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc15 = run_stage_in_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc16 = run_stitched_test(dev, [NSString stringWithUTF8String:argv[2]]);
        int rc17 = run_heap_test(dev, [NSString stringWithUTF8String:argv[2]]);
        // (the comparison with the Mac's own GPU is not this device's business under the sandbox)
        int rc2 = noWrite ? 0 : run_coreimage_blur_test(dev);
        return (rc1 == 0 && rc2 == 0 && rc3 == 0 && rc4 == 0 && rc5 == 0 && rc6 == 0 && rc7 == 0 && rc8 == 0 && rc9 == 0 && rc10 == 0 && rc11 == 0 &&
                rc12 == 0 && rc13 == 0 && rc14 == 0 && rc15 == 0 && rc16 == 0 && rc17 == 0) ? 0 : 1;
    }
}
