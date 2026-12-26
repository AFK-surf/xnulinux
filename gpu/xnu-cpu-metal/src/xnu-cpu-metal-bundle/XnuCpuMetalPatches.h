// SPDX-License-Identifier: GPL-2.0-or-later
// The render encoder's patch draws (tessellation) and vertex buffers whose stride the encoder gives. Included by
// XnuCpuMetalPlugin.mm after the encoder.
#pragma once

static void xcmPatchesFailed(const char *call) {
    os_log_error(OS_LOG_DEFAULT, "XnuCpuMetal: %{public}s: %{public}s", call, xm2v_last_error() ?: "?");
}

// The pipeline's tessellation; NO where the vertex function takes no patch
static BOOL xcmTessellation(MTLRenderPipelineDescriptor *desc, Xm2vTessellation *t) {
    if (!xm2v_function_patch_type(((XcmFunction *)desc.vertexFunction)->_handle)) return NO;
    t->max_factor = desc.maxTessellationFactor;
    t->partition_mode = desc.tessellationPartitionMode;
    t->factor_format = desc.tessellationFactorFormat;
    t->factor_step_function = desc.tessellationFactorStepFunction;
    t->output_winding_order = desc.tessellationOutputWindingOrder;
    t->control_point_index_type = desc.tessellationControlPointIndexType;
    t->factor_scale_enabled = desc.isTessellationFactorScaleEnabled;
    return YES;
}

@implementation XcmFunction (Patches)
- (MTLPatchType)patchType { return (MTLPatchType)xm2v_function_patch_type(_handle); }
- (NSInteger)patchControlPointCount { return (NSInteger)xm2v_function_patch_control_point_count(_handle); }
@end

@implementation XcmRenderEncoder (Patches)
- (void)setTessellationFactorBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset instanceStride:(NSUInteger)instanceStride {
    if (!_handle) return;
    if (buffer) [_cmdBuf retainResource:buffer];
    if (!xm2v_render_encoder_set_tessellation_factor_buffer(_handle, xcmBufferHandle(buffer), offset, instanceStride))
        xcmPatchesFailed("setTessellationFactorBuffer");
}
- (void)setTessellationFactorScale:(float)scale {
    if (_handle && !xm2v_render_encoder_set_tessellation_factor_scale(_handle, scale)) xcmPatchesFailed("setTessellationFactorScale");
}
- (void)xcmDrawPatches:(NSUInteger)controlPoints start:(NSUInteger)start count:(NSUInteger)count
          patchIndices:(id<MTLBuffer>)patches offset:(NSUInteger)patchesOffset
   controlPointIndices:(id<MTLBuffer>)indices offset:(NSUInteger)indicesOffset
             instances:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance {
    if (!_handle || !_hasPipeline) return;
    if (patches) [_cmdBuf retainResource:patches];
    if (indices) [_cmdBuf retainResource:indices];
    if (!xm2v_render_encoder_draw_patches(_handle, controlPoints, start, count, xcmBufferHandle(patches), patchesOffset,
                                          xcmBufferHandle(indices), indicesOffset, instances, baseInstance))
        xcmPatchesFailed("drawPatches");
}
- (void)drawPatches:(NSUInteger)controlPoints patchStart:(NSUInteger)start patchCount:(NSUInteger)count
    patchIndexBuffer:(id<MTLBuffer>)patches patchIndexBufferOffset:(NSUInteger)patchesOffset
       instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance {
    [self xcmDrawPatches:controlPoints start:start count:count patchIndices:patches offset:patchesOffset
     controlPointIndices:nil offset:0 instances:instances baseInstance:baseInstance];
}
- (void)drawIndexedPatches:(NSUInteger)controlPoints patchStart:(NSUInteger)start patchCount:(NSUInteger)count
           patchIndexBuffer:(id<MTLBuffer>)patches patchIndexBufferOffset:(NSUInteger)patchesOffset
    controlPointIndexBuffer:(id<MTLBuffer>)indices controlPointIndexBufferOffset:(NSUInteger)indicesOffset
              instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance {
    if (!indices) return;
    [self xcmDrawPatches:controlPoints start:start count:count patchIndices:patches offset:patchesOffset
     controlPointIndices:indices offset:indicesOffset instances:instances baseInstance:baseInstance];
}
- (void)xcmDrawPatches:(NSUInteger)controlPoints patchIndices:(id<MTLBuffer>)patches offset:(NSUInteger)patchesOffset
    controlPointIndices:(id<MTLBuffer>)indices offset:(NSUInteger)indicesOffset
               indirect:(id<MTLBuffer>)indirect offset:(NSUInteger)indirectOffset {
    if (!_handle || !_hasPipeline || !indirect) return;
    if (patches) [_cmdBuf retainResource:patches];
    if (indices) [_cmdBuf retainResource:indices];
    [_cmdBuf retainResource:indirect];
    if (!xm2v_render_encoder_draw_patches_indirect(_handle, controlPoints, xcmBufferHandle(patches), patchesOffset,
                                                   xcmBufferHandle(indices), indicesOffset, xcmBufferHandle(indirect),
                                                   indirectOffset))
        xcmPatchesFailed("drawPatches(indirect)");
}
- (void)drawPatches:(NSUInteger)controlPoints patchIndexBuffer:(id<MTLBuffer>)patches
    patchIndexBufferOffset:(NSUInteger)patchesOffset indirectBuffer:(id<MTLBuffer>)indirect
      indirectBufferOffset:(NSUInteger)indirectOffset {
    [self xcmDrawPatches:controlPoints patchIndices:patches offset:patchesOffset controlPointIndices:nil offset:0
                indirect:indirect offset:indirectOffset];
}
- (void)drawIndexedPatches:(NSUInteger)controlPoints patchIndexBuffer:(id<MTLBuffer>)patches
     patchIndexBufferOffset:(NSUInteger)patchesOffset controlPointIndexBuffer:(id<MTLBuffer>)indices
    controlPointIndexBufferOffset:(NSUInteger)indicesOffset indirectBuffer:(id<MTLBuffer>)indirect
       indirectBufferOffset:(NSUInteger)indirectOffset {
    if (!indices) return;
    [self xcmDrawPatches:controlPoints patchIndices:patches offset:patchesOffset controlPointIndices:indices
                  offset:indicesOffset indirect:indirect offset:indirectOffset];
}

- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    if (!_handle) return;
    if (!_vbufs) _vbufs = [NSMutableDictionary dictionary];
    if (buffer) { _vbufs[@(index)] = buffer; [_cmdBuf retainResource:buffer]; } else [_vbufs removeObjectForKey:@(index)];
    if (!xm2v_render_encoder_set_vertex_buffer_stride(_handle, xcmBufferHandle(buffer), offset, stride, (uint32_t)index))
        xcmPatchesFailed("setVertexBuffer(attributeStride)");
}
- (void)setVertexBuffers:(const id<MTLBuffer> *)buffers offsets:(const NSUInteger *)offsets
        attributeStrides:(const NSUInteger *)strides withRange:(NSRange)range {
    for (NSUInteger i = 0; i < range.length; i++)
        [self setVertexBuffer:buffers[i] offset:offsets[i] attributeStride:strides[i] atIndex:range.location + i];
}
- (void)setVertexBufferOffset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    id buffer = _vbufs[@(index)];
    if (buffer) [self setVertexBuffer:buffer offset:offset attributeStride:stride atIndex:index];
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    if (_handle && !xm2v_render_encoder_set_vertex_bytes_stride(_handle, bytes, length, stride, (uint32_t)index))
        xcmPatchesFailed("setVertexBytes(attributeStride)");
}
@end
