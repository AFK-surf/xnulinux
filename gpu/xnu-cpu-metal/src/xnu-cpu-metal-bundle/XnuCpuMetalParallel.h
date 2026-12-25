// SPDX-License-Identifier: GPL-2.0-or-later
// MTLParallelRenderCommandEncoder. A pass has one encoder in metal2vulkan, so each of the parallel ones keeps its calls,
// and endEncoding makes them on the pass's encoder in the order in which the parallel ones were made. Included by
// XnuCpuMetalPlugin.mm after the render encoder and the command buffer's interface.
#pragma once

typedef void (^XcmRecordedCall)(id<MTLRenderCommandEncoder> encoder);

// Not an XcmObject: the stubs of XnuCpuMetalShim.h would take the calls it keeps.
@interface XcmRecordedRenderEncoder : NSObject {
@public
    NSMutableArray<XcmRecordedCall> *_calls;
    id _device;
}
@property (nonatomic, copy) NSString *label;
@end

@implementation XcmRecordedRenderEncoder
- (instancetype)initWithDevice:(id)device {
    if ((self = [super init])) { _calls = [NSMutableArray array]; _device = device; }
    return self;
}
- (id<MTLDevice>)device { return _device; }
- (void)endEncoding {}

// Every call whose arguments are numbers, structures and objects
- (BOOL)respondsToSelector:(SEL)selector {
    return [super respondsToSelector:selector] || [XcmRenderEncoder instancesRespondToSelector:selector];
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)selector {
    return [super methodSignatureForSelector:selector] ?: [XcmRenderEncoder instanceMethodSignatureForSelector:selector];
}
- (void)forwardInvocation:(NSInvocation *)call {
    call.target = nil;
    [call retainArguments];
    [_calls addObject:^(id<MTLRenderCommandEncoder> encoder) { [call invokeWithTarget:encoder]; }];
}

// The others: what the pointers point to belongs to the caller
#define XCM_RECORD_BYTES(...) \
    NSData *data = bytes ? [NSData dataWithBytes:bytes length:length] : nil; \
    [_calls addObject:^(id<MTLRenderCommandEncoder> encoder) { __VA_ARGS__; }]
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    XCM_RECORD_BYTES([encoder setVertexBytes:data.bytes length:length atIndex:index]);
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    XCM_RECORD_BYTES([encoder setVertexBytes:data.bytes length:length attributeStride:stride atIndex:index]);
}
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    XCM_RECORD_BYTES([encoder setFragmentBytes:data.bytes length:length atIndex:index]);
}
- (void)setViewports:(const MTLViewport *)bytes count:(NSUInteger)count {
    NSUInteger length = count * sizeof(*bytes);
    XCM_RECORD_BYTES([encoder setViewports:(const MTLViewport *)data.bytes count:count]);
}
- (void)setScissorRects:(const MTLScissorRect *)bytes count:(NSUInteger)count {
    NSUInteger length = count * sizeof(*bytes);
    XCM_RECORD_BYTES([encoder setScissorRects:(const MTLScissorRect *)data.bytes count:count]);
}
#undef XCM_RECORD_BYTES
#define XCM_EACH(...) for (NSUInteger i = 0; i < range.length; i++) { NSUInteger at = range.location + i; __VA_ARGS__; }
#define XCM_RECORD_ARRAYS(STAGE) \
- (void)set##STAGE##Buffers:(const id<MTLBuffer> *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range { \
    XCM_EACH([(id<MTLRenderCommandEncoder>)self set##STAGE##Buffer:buffers[i] offset:offsets[i] atIndex:at]) \
} \
- (void)set##STAGE##Textures:(const id<MTLTexture> *)textures withRange:(NSRange)range { \
    XCM_EACH([(id<MTLRenderCommandEncoder>)self set##STAGE##Texture:textures[i] atIndex:at]) \
} \
- (void)set##STAGE##SamplerStates:(const id<MTLSamplerState> *)samplers withRange:(NSRange)range { \
    XCM_EACH([(id<MTLRenderCommandEncoder>)self set##STAGE##SamplerState:samplers[i] atIndex:at]) \
} \
- (void)set##STAGE##SamplerStates:(const id<MTLSamplerState> *)samplers lodMinClamps:(const float *)mins \
                     lodMaxClamps:(const float *)maxs withRange:(NSRange)range { \
    XCM_EACH([(id<MTLRenderCommandEncoder>)self set##STAGE##SamplerState:samplers[i] lodMinClamp:mins[i] \
                                                             lodMaxClamp:maxs[i] atIndex:at]) \
}
XCM_RECORD_ARRAYS(Vertex)
XCM_RECORD_ARRAYS(Fragment)
- (void)setVertexBuffers:(const id<MTLBuffer> *)buffers offsets:(const NSUInteger *)offsets
        attributeStrides:(const NSUInteger *)strides withRange:(NSRange)range {
    XCM_EACH([(id<MTLRenderCommandEncoder>)self setVertexBuffer:buffers[i] offset:offsets[i] attributeStride:strides[i] atIndex:at])
}
#undef XCM_RECORD_ARRAYS
#undef XCM_EACH
- (void)useResources:(const id<MTLResource> *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage
              stages:(MTLRenderStages)stages {
    for (NSUInteger i = 0; i < count; i++)
        [(id<MTLRenderCommandEncoder>)self useResource:resources[i] usage:usage stages:stages];
}
- (void)useResources:(const id<MTLResource> *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage {
    [self useResources:resources count:count usage:usage stages:MTLRenderStageVertex | MTLRenderStageFragment];
}
- (void)useHeaps:(const id<MTLHeap> *)heaps count:(NSUInteger)count stages:(MTLRenderStages)stages {
    for (NSUInteger i = 0; i < count; i++) [(id<MTLRenderCommandEncoder>)self useHeap:heaps[i] stages:stages];
}
- (void)useHeaps:(const id<MTLHeap> *)heaps count:(NSUInteger)count {
    [self useHeaps:heaps count:count stages:MTLRenderStageVertex | MTLRenderStageFragment];
}
- (void)memoryBarrierWithResources:(const id<MTLResource> *)resources count:(NSUInteger)count
                       afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before {
    [(id<MTLRenderCommandEncoder>)self memoryBarrierWithScope:MTLBarrierScopeBuffers | MTLBarrierScopeTextures
                                                  afterStages:after beforeStages:before];
}
@end

@interface XcmParallelRenderEncoder : XcmObject {
@public
    XcmCommandBuffer *_cmdBuf;
    MTLRenderPassDescriptor *_descriptor;
    NSMutableArray<XcmRecordedRenderEncoder *> *_encoders;
    XcmRecordedRenderEncoder *_last;   // the parallel encoder's own calls
}
@end

// An encoder starts with Metal's defaults, not with what the one before it has set
static void xcmResetRenderState(id<MTLRenderCommandEncoder> encoder, MTLRenderPassDescriptor *descriptor) {
    MTLRenderPassAttachmentDescriptor *sized = nil;
    for (int i = 0; i < 8 && !sized; i++)
        if (descriptor.colorAttachments[i].texture) sized = descriptor.colorAttachments[i];
    if (!sized && descriptor.depthAttachment.texture) sized = descriptor.depthAttachment;
    if (!sized && descriptor.stencilAttachment.texture) sized = descriptor.stencilAttachment;
    NSUInteger width = sized ? MAX(sized.texture.width >> sized.level, 1u) : descriptor.renderTargetWidth;
    NSUInteger height = sized ? MAX(sized.texture.height >> sized.level, 1u) : descriptor.renderTargetHeight;
    [encoder setViewport:(MTLViewport){0, 0, (double)width, (double)height, 0, 1}];
    [encoder setScissorRect:(MTLScissorRect){0, 0, width, height}];
    [encoder setCullMode:MTLCullModeNone];
    [encoder setFrontFacingWinding:MTLWindingClockwise];
    [encoder setTriangleFillMode:MTLTriangleFillModeFill];
    [encoder setDepthClipMode:MTLDepthClipModeClip];
    [encoder setDepthBias:0 slopeScale:0 clamp:0];
    [encoder setDepthStencilState:nil];
    [encoder setStencilReferenceValue:0];
    [encoder setBlendColorRed:0 green:0 blue:0 alpha:0];
    if (descriptor.visibilityResultBuffer) [encoder setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
}

@implementation XcmParallelRenderEncoder
- (instancetype)initWithDescriptor:(MTLRenderPassDescriptor *)descriptor device:(id)device commandBuffer:(XcmCommandBuffer *)cb {
    if ((self = [super init])) {
        _cmdBuf = cb;
        _descriptor = [descriptor copy];
        _encoders = [NSMutableArray array];
        _last = [[XcmRecordedRenderEncoder alloc] initWithDevice:device];
    }
    return self;
}
- (id<MTLDevice>)device { return _last.device; }
- (id<MTLRenderCommandEncoder>)renderCommandEncoder {
    XcmRecordedRenderEncoder *encoder = [[XcmRecordedRenderEncoder alloc] initWithDevice:_last.device];
    @synchronized(self) { [_encoders addObject:encoder]; }
    return (id<MTLRenderCommandEncoder>)encoder;
}
- (void)setColorStoreAction:(MTLStoreAction)action atIndex:(NSUInteger)index {
    [(id<MTLRenderCommandEncoder>)_last setColorStoreAction:action atIndex:index];
}
- (void)setDepthStoreAction:(MTLStoreAction)action { [(id<MTLRenderCommandEncoder>)_last setDepthStoreAction:action]; }
- (void)setStencilStoreAction:(MTLStoreAction)action { [(id<MTLRenderCommandEncoder>)_last setStencilStoreAction:action]; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup {}
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (void)endEncoding {
    if (!_cmdBuf) return;
    id<MTLRenderCommandEncoder> pass = [(id<MTLCommandBuffer>)_cmdBuf renderCommandEncoderWithDescriptor:_descriptor];
    BOOL first = YES;
    for (XcmRecordedRenderEncoder *encoder in _encoders) {
        if (!first) xcmResetRenderState(pass, _descriptor);
        first = NO;
        for (XcmRecordedCall call in encoder->_calls) call(pass);
        [encoder->_calls removeAllObjects];
    }
    for (XcmRecordedCall call in _last->_calls) call(pass);
    [pass endEncoding];
    _cmdBuf = nil;
}
@end
