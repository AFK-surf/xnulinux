// SPDX-License-Identifier: GPL-2.0-or-later
// The attributes a pipeline fetches from buffers, a vertex function's and a kernel's, and the compute encoder's side of the
// latter. SceneKit's animation is made of such kernels. Included by XnuCpuMetalPlugin.mm after the encoder.
#pragma once

struct XcmAttributes {
    std::vector<Xm2vVertexAttribute> attributes;
    std::vector<Xm2vVertexLayout> layouts;
};

// What an MTLVertexDescriptor or an MTLStageInputOutputDescriptor says. Without an attribute it is none, whatever layouts it
// has ([MTLVertexDescriptor newSerializedDescriptor] is nil), and metal2vulkan refuses a layout that no attribute names:
// Blender sets one for a shader that reads its vertices itself.
template <class Descriptor> static XcmAttributes xcmAttributes(Descriptor *d) {
    XcmAttributes all;
    bool named[31] = {};
    for (NSUInteger i = 0; d && i < 31; i++) {
        auto a = d.attributes[i];
        if (!a || !a.format) continue; // MTLVertexFormatInvalid, MTLAttributeFormatInvalid
        all.attributes.push_back({(uint32_t)i, (uint64_t)a.format, (uint32_t)a.offset, (uint32_t)a.bufferIndex});
        if (a.bufferIndex < 31) named[a.bufferIndex] = true;
    }
    if (all.attributes.empty()) return all;
    for (NSUInteger i = 0; i < 31; i++) {
        auto l = d.layouts[i];
        if (!l || (!l.stride && !named[i])) continue;
        bool dynamic = l.stride == MTLBufferLayoutStrideDynamic;
        all.layouts.push_back({(uint32_t)i, dynamic ? 0 : (uint64_t)l.stride, (uint64_t)l.stepFunction, (uint32_t)l.stepRate, dynamic});
    }
    return all;
}

static void xcmStageInFailed(const char *call) {
    os_log_error(OS_LOG_DEFAULT, "XnuCpuMetal: %{public}s: %{public}s", call, xm2v_last_error() ?: "?");
}

@implementation XcmComputeEncoder (StageIn)
- (void)setStageInRegion:(MTLRegion)r {
    if (_handle && !xm2v_compute_encoder_set_stage_in_region(_handle, r.origin.x, r.origin.y, r.origin.z, xcmSize(r.size)))
        xcmStageInFailed("setStageInRegion");
}
- (void)setStageInRegionWithIndirectBuffer:(id<MTLBuffer>)buffer indirectBufferOffset:(NSUInteger)offset {
    if (!_handle) return;
    [_cmdBuf retainResource:buffer];
    if (!xm2v_compute_encoder_set_stage_in_region_indirect(_handle, xcmBufferHandle(buffer), offset))
        xcmStageInFailed("setStageInRegionWithIndirectBuffer");
}
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    if (!_handle) return;
    if (index < 31) _boundBuffers[index] = buffer;
    if (buffer) [_cmdBuf retainResource:buffer];
    if (!xm2v_compute_encoder_set_buffer_stride(_handle, xcmBufferHandle(buffer), offset, stride, (uint32_t)index))
        xcmStageInFailed("setBuffer(attributeStride)");
}
- (void)setBuffers:(const id<MTLBuffer> *)buffers offsets:(const NSUInteger *)offsets
    attributeStrides:(const NSUInteger *)strides withRange:(NSRange)range {
    for (NSUInteger i = 0; i < range.length; i++)
        [self setBuffer:buffers[i] offset:offsets[i] attributeStride:strides[i] atIndex:range.location + i];
}
- (void)setBufferOffset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    if (index < 31 && _boundBuffers[index])
        [self setBuffer:_boundBuffers[index] offset:offset attributeStride:stride atIndex:index];
}
- (void)setBytes:(const void *)bytes length:(NSUInteger)length attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    if (_handle && !xm2v_compute_encoder_set_bytes_stride(_handle, bytes, length, stride, (uint32_t)index))
        xcmStageInFailed("setBytes(attributeStride)");
}
@end
