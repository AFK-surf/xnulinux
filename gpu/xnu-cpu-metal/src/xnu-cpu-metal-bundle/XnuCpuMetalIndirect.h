// SPDX-License-Identifier: GPL-2.0-or-later
// Indirect command buffers. WebKit draws a WebGPU render bundle through one. Included by XnuCpuMetalPlugin.mm, whose
// buffer and pipeline classes the commands take.
#pragma once

static void xcmIndirectFailed(const char *call) {
    os_log_error(OS_LOG_DEFAULT, "XnuCpuMetal: indirect command buffer %{public}s: %{public}s", call, xm2v_last_error() ?: "?");
}

static Xm2vBuffer *xcmBufferHandle(id<MTLBuffer> buffer) {
    return [(id)buffer isKindOfClass:[XcmBuffer class]] ? ((XcmBuffer *)buffer)->_handle : nullptr;
}

static Xm2vSize xcmSize(MTLSize s) { return {s.width, s.height, s.depth}; }

@interface XcmIndirectRenderCommand : NSObject {
@public
    Xm2vIndirectRenderCommand *_handle;
}
@end

@implementation XcmIndirectRenderCommand
- (void)dealloc { xm2v_indirect_render_command_release(_handle); }
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pso {
    Xm2vRenderPipeline *h = [(id)pso isKindOfClass:[XcmRenderPipeline class]] ? ((XcmRenderPipeline *)pso)->_handle : nullptr;
    if (!xm2v_indirect_render_set_pipeline(_handle, h)) xcmIndirectFailed("setRenderPipelineState");
}
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (!xm2v_indirect_render_set_vertex_buffer(_handle, xcmBufferHandle(buffer), offset, (uint32_t)index))
        xcmIndirectFailed("setVertexBuffer");
}
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    if (!xm2v_indirect_render_set_vertex_buffer_stride(_handle, xcmBufferHandle(buffer), offset, stride, (uint32_t)index))
        xcmIndirectFailed("setVertexBuffer(stride)");
}
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (!xm2v_indirect_render_set_fragment_buffer(_handle, xcmBufferHandle(buffer), offset, (uint32_t)index))
        xcmIndirectFailed("setFragmentBuffer");
}
- (void)drawPrimitives:(MTLPrimitiveType)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance {
    if (!xm2v_indirect_render_draw(_handle, type, start, count, instances, baseInstance)) xcmIndirectFailed("drawPrimitives");
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type indexCount:(NSUInteger)count indexType:(MTLIndexType)indexType
                  indexBuffer:(id<MTLBuffer>)indexBuffer indexBufferOffset:(NSUInteger)offset instanceCount:(NSUInteger)instances
                   baseVertex:(NSInteger)baseVertex baseInstance:(NSUInteger)baseInstance {
    if (!xm2v_indirect_render_draw_indexed(_handle, type, count, indexType, xcmBufferHandle(indexBuffer), offset, instances,
                                           baseVertex, baseInstance))
        xcmIndirectFailed("drawIndexedPrimitives");
}
- (void)setBarrier { if (!xm2v_indirect_render_set_barrier(_handle, true)) xcmIndirectFailed("setBarrier"); }
- (void)clearBarrier { if (!xm2v_indirect_render_set_barrier(_handle, false)) xcmIndirectFailed("clearBarrier"); }
- (void)reset { if (!xm2v_indirect_render_reset(_handle)) xcmIndirectFailed("reset"); }
@end

@interface XcmIndirectComputeCommand : NSObject {
@public
    Xm2vIndirectComputeCommand *_handle;
}
@end

@implementation XcmIndirectComputeCommand
- (void)dealloc { xm2v_indirect_compute_command_release(_handle); }
- (void)setComputePipelineState:(id<MTLComputePipelineState>)pso {
    Xm2vComputePipeline *h = [(id)pso isKindOfClass:[XcmComputePipeline class]] ? ((XcmComputePipeline *)pso)->_handle : nullptr;
    if (!xm2v_indirect_compute_set_pipeline(_handle, h)) xcmIndirectFailed("setComputePipelineState");
}
- (void)setKernelBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (!xm2v_indirect_compute_set_buffer(_handle, xcmBufferHandle(buffer), offset, (uint32_t)index))
        xcmIndirectFailed("setKernelBuffer");
}
- (void)setKernelBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    if (!xm2v_indirect_compute_set_buffer_stride(_handle, xcmBufferHandle(buffer), offset, stride, (uint32_t)index))
        xcmIndirectFailed("setKernelBuffer(stride)");
}
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index {
    if (!xm2v_indirect_compute_set_threadgroup_memory(_handle, (uint32_t)length, (uint32_t)index))
        xcmIndirectFailed("setThreadgroupMemoryLength");
}
- (void)setStageInRegion:(MTLRegion)r {
    if (!xm2v_indirect_compute_set_stage_in_region(_handle, r.origin.x, r.origin.y, r.origin.z, xcmSize(r.size)))
        xcmIndirectFailed("setStageInRegion");
}
- (void)concurrentDispatchThreadgroups:(MTLSize)grid threadsPerThreadgroup:(MTLSize)group {
    if (!xm2v_indirect_compute_dispatch(_handle, false, xcmSize(grid), xcmSize(group)))
        xcmIndirectFailed("concurrentDispatchThreadgroups");
}
- (void)concurrentDispatchThreads:(MTLSize)grid threadsPerThreadgroup:(MTLSize)group {
    if (!xm2v_indirect_compute_dispatch(_handle, true, xcmSize(grid), xcmSize(group)))
        xcmIndirectFailed("concurrentDispatchThreads");
}
- (void)setBarrier { if (!xm2v_indirect_compute_set_barrier(_handle, true)) xcmIndirectFailed("setBarrier"); }
- (void)clearBarrier { if (!xm2v_indirect_compute_set_barrier(_handle, false)) xcmIndirectFailed("clearBarrier"); }
- (void)reset { if (!xm2v_indirect_compute_reset(_handle)) xcmIndirectFailed("reset"); }
@end

@interface XcmIndirectCommandBuffer : XcmObject {
@public
    Xm2vIndirect *_handle;
    id _device;
    MTLResourceOptions _options;
    MTLPurgeableState _purgeable;
}
@end

@implementation XcmIndirectCommandBuffer
- (void)dealloc { xm2v_indirect_release(_handle); }
- (id<MTLDevice>)device { return _device; }
- (NSUInteger)size { return xm2v_indirect_size(_handle); }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){xm2v_indirect_gpu_resource_id(_handle)}; }
- (void)resetWithRange:(NSRange)range {
    if (!xm2v_indirect_reset(_handle, range.location, range.length)) xcmIndirectFailed("resetWithRange");
}
- (id)indirectRenderCommandAtIndex:(NSUInteger)index {
    XcmIndirectRenderCommand *c = [XcmIndirectRenderCommand new];
    c->_handle = xm2v_indirect_render_command(_handle, index);
    if (!c->_handle) xcmIndirectFailed("indirectRenderCommandAtIndex");
    return c->_handle ? c : nil;
}
- (id)indirectComputeCommandAtIndex:(NSUInteger)index {
    XcmIndirectComputeCommand *c = [XcmIndirectComputeCommand new];
    c->_handle = xm2v_indirect_compute_command(_handle, index);
    if (!c->_handle) xcmIndirectFailed("indirectComputeCommandAtIndex");
    return c->_handle ? c : nil;
}
- (MTLResourceOptions)resourceOptions { return _options; }
- (MTLStorageMode)storageMode { return (MTLStorageMode)((_options & MTLResourceStorageModeMask) >> MTLResourceStorageModeShift); }
- (MTLCPUCacheMode)cpuCacheMode { return (MTLCPUCacheMode)((_options & MTLResourceCPUCacheModeMask) >> MTLResourceCPUCacheModeShift); }
- (MTLHazardTrackingMode)hazardTrackingMode {
    return (MTLHazardTrackingMode)((_options & MTLResourceHazardTrackingModeMask) >> MTLResourceHazardTrackingModeShift);
}
- (NSUInteger)allocatedSize { return xm2v_indirect_allocated_size(_handle); }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
    MTLPurgeableState before = _purgeable;
    if (state != MTLPurgeableStateKeepCurrent) _purgeable = state;
    return before;
}
@end
