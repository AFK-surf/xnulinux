// SPDX-License-Identifier: GPL-2.0-or-later
// The reflection of a pipeline or a function in Metal's classes, from the JSON of xnu-m2v-bridge/src/reflection.rs: each key is the name of
// the property its value is set on.
#pragma once
#import <Metal/Metal.h>
#import <objc/runtime.h>
#include "xnu_m2v.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" // MTLArgument, which programs still ask for

#define XCM_IS(type) - (MTLDataType)dataType { return type; }

@interface XcmTextureReferenceType : MTLTextureReferenceType
@property (readwrite, nonatomic) MTLDataType textureDataType;
@property (readwrite, nonatomic) MTLTextureType textureType;
@property (readwrite, nonatomic) MTLBindingAccess access;
@property (readwrite, nonatomic, getter=isDepthTexture) BOOL depthTexture;
@end
@implementation XcmTextureReferenceType
@synthesize textureDataType = _textureDataType, textureType = _textureType, access = _access, depthTexture = _depthTexture;
XCM_IS(MTLDataTypeTexture)
@end

@interface XcmStructType : MTLStructType
@property (readwrite, nonatomic, copy) NSArray<MTLStructMember *> *members;
@end
@implementation XcmStructType
@synthesize members = _members;
XCM_IS(MTLDataTypeStruct)
- (MTLStructMember *)memberByName:(NSString *)name {
    for (MTLStructMember *m in _members) if ([m.name isEqualToString:name]) return m;
    return nil;
}
@end

@interface XcmPointerType : MTLPointerType
@property (readwrite, nonatomic) MTLDataType elementType;
@property (readwrite, nonatomic) MTLBindingAccess access;
@property (readwrite, nonatomic) NSUInteger alignment;
@property (readwrite, nonatomic) NSUInteger dataSize;
@property (readwrite, nonatomic) BOOL elementIsArgumentBuffer;
@property (readwrite, nonatomic, strong) MTLStructType *elementStructType;
@property (readwrite, nonatomic, strong) MTLArrayType *elementArrayType;
@end
@implementation XcmPointerType
@synthesize elementType = _elementType, access = _access, alignment = _alignment, dataSize = _dataSize;
@synthesize elementIsArgumentBuffer = _elementIsArgumentBuffer, elementStructType = _elementStructType, elementArrayType = _elementArrayType;
XCM_IS(MTLDataTypePointer)
@end

@interface XcmArrayType : MTLArrayType
@property (readwrite, nonatomic) MTLDataType elementType;
@property (readwrite, nonatomic) NSUInteger arrayLength;
@property (readwrite, nonatomic) NSUInteger stride;
@property (readwrite, nonatomic) NSUInteger argumentIndexStride;
@property (readwrite, nonatomic, strong) MTLStructType *elementStructType;
@property (readwrite, nonatomic, strong) MTLArrayType *elementArrayType;
@property (readwrite, nonatomic, strong) MTLTextureReferenceType *elementTextureReferenceType;
@property (readwrite, nonatomic, strong) MTLPointerType *elementPointerType;
@end
@implementation XcmArrayType
@synthesize elementType = _elementType, arrayLength = _arrayLength, stride = _stride, argumentIndexStride = _argumentIndexStride;
@synthesize elementStructType = _elementStructType, elementArrayType = _elementArrayType;
@synthesize elementTextureReferenceType = _elementTextureReferenceType, elementPointerType = _elementPointerType;
XCM_IS(MTLDataTypeArray)
@end

@interface XcmStructMember : MTLStructMember
@property (readwrite, nonatomic, copy) NSString *name;
@property (readwrite, nonatomic) NSUInteger offset;
@property (readwrite, nonatomic) MTLDataType dataType;
@property (readwrite, nonatomic) NSUInteger argumentIndex;
@property (readwrite, nonatomic, strong) MTLStructType *structType;
@property (readwrite, nonatomic, strong) MTLArrayType *arrayType;
@property (readwrite, nonatomic, strong) MTLTextureReferenceType *textureReferenceType;
@property (readwrite, nonatomic, strong) MTLPointerType *pointerType;
@end
@implementation XcmStructMember
@synthesize name = _name, offset = _offset, dataType = _dataType, argumentIndex = _argumentIndex;
@synthesize structType = _structType, arrayType = _arrayType, textureReferenceType = _textureReferenceType, pointerType = _pointerType;
@end

// An id<MTLBinding> and the MTLArgument that came before it. The kinds below differ in their protocols alone, which
// XcmReflectionClasses adds: the two declare `type` with different enums.
@interface XcmBinding : MTLArgument
@property (readwrite, nonatomic, copy) NSString *name;
@property (readwrite, nonatomic) MTLArgumentType type;
@property (readwrite, nonatomic) MTLBindingAccess access;
@property (readwrite, nonatomic) NSUInteger index;
@property (readwrite, nonatomic, getter=isUsed) BOOL used;
@property (readwrite, nonatomic, getter=isArgument) BOOL argument;
@property (readwrite, nonatomic) NSUInteger bufferAlignment;
@property (readwrite, nonatomic) NSUInteger bufferDataSize;
@property (readwrite, nonatomic) MTLDataType bufferDataType;
@property (readwrite, nonatomic, strong) MTLStructType *bufferStructType;
@property (readwrite, nonatomic, strong) MTLPointerType *bufferPointerType;
@property (readwrite, nonatomic) NSUInteger threadgroupMemoryAlignment;
@property (readwrite, nonatomic) NSUInteger threadgroupMemoryDataSize;
@property (readwrite, nonatomic) NSUInteger objectPayloadAlignment;
@property (readwrite, nonatomic) NSUInteger objectPayloadDataSize;
@property (readwrite, nonatomic) MTLTextureType textureType;
@property (readwrite, nonatomic) MTLDataType textureDataType;
@property (readwrite, nonatomic, getter=isDepthTexture) BOOL depthTexture;
@property (readwrite, nonatomic) NSUInteger arrayLength;
@end
@implementation XcmBinding
@synthesize name = _name, type = _type, access = _access, index = _index;
@synthesize bufferAlignment = _bufferAlignment, bufferDataSize = _bufferDataSize, bufferDataType = _bufferDataType;
@synthesize bufferStructType = _bufferStructType, bufferPointerType = _bufferPointerType;
@synthesize threadgroupMemoryAlignment = _threadgroupMemoryAlignment, threadgroupMemoryDataSize = _threadgroupMemoryDataSize;
@synthesize textureType = _textureType, textureDataType = _textureDataType, depthTexture = _depthTexture, arrayLength = _arrayLength;
- (BOOL)isActive { return _used; }
- (NSString *)description {
    return [NSString stringWithFormat:@"<%@: %p> %@ type=%lu index=%lu access=%lu used=%d", self.class, self, _name,
                                      (unsigned long)_type, (unsigned long)_index, (unsigned long)_access, _used];
}
@end
@interface XcmBufferBinding : XcmBinding
@end
@implementation XcmBufferBinding
@end
@interface XcmThreadgroupBinding : XcmBinding
@end
@implementation XcmThreadgroupBinding
@end
@interface XcmTextureBinding : XcmBinding
@end
@implementation XcmTextureBinding
@end
@interface XcmObjectPayloadBinding : XcmBinding
@end
@implementation XcmObjectPayloadBinding
@end

@interface XcmComputeReflection : MTLComputePipelineReflection
@property (readwrite, nonatomic, copy) NSArray<id<MTLBinding>> *bindings;
@end
@implementation XcmComputeReflection
@synthesize bindings = _bindings;
- (NSArray<MTLArgument *> *)arguments { return (NSArray *)_bindings; }
@end

@interface XcmRenderReflection : MTLRenderPipelineReflection
@property (readwrite, nonatomic, copy) NSArray<id<MTLBinding>> *vertexBindings;
@property (readwrite, nonatomic, copy) NSArray<id<MTLBinding>> *fragmentBindings;
@property (readwrite, nonatomic, copy) NSArray<id<MTLBinding>> *tileBindings;
@property (readwrite, nonatomic, copy) NSArray<id<MTLBinding>> *objectBindings;
@property (readwrite, nonatomic, copy) NSArray<id<MTLBinding>> *meshBindings;
@end
@implementation XcmRenderReflection
@synthesize vertexBindings = _vertexBindings, fragmentBindings = _fragmentBindings, tileBindings = _tileBindings;
@synthesize objectBindings = _objectBindings, meshBindings = _meshBindings;
- (NSArray<MTLArgument *> *)vertexArguments { return (NSArray *)_vertexBindings; }
- (NSArray<MTLArgument *> *)fragmentArguments { return (NSArray *)_fragmentBindings; }
- (NSArray<MTLArgument *> *)tileArguments { return (NSArray *)_tileBindings; }
@end

@interface XcmFunctionConstant : MTLFunctionConstant
@property (readwrite, nonatomic, copy) NSString *name;
@property (readwrite, nonatomic) MTLDataType type;
@property (readwrite, nonatomic) NSUInteger index;
@property (readwrite, nonatomic) BOOL required;
@end
@implementation XcmFunctionConstant
@synthesize name = _name, type = _type, index = _index, required = _required;
@end

#define XCM_ATTRIBUTE(cls, of)                                                                                                    \
    @interface cls : of                                                                                                           \
    @property (readwrite, nonatomic, copy) NSString *name;                                                                        \
    @property (readwrite, nonatomic) NSUInteger attributeIndex;                                                                   \
    @property (readwrite, nonatomic) MTLDataType attributeType;                                                                   \
    @property (readwrite, nonatomic, getter=isActive) BOOL active;                                                                \
    @property (readwrite, nonatomic, getter=isPatchData) BOOL patchData;                                                          \
    @property (readwrite, nonatomic, getter=isPatchControlPointData) BOOL patchControlPointData;                                  \
    @end                                                                                                                          \
    @implementation cls                                                                                                           \
    @synthesize name = _name, attributeIndex = _attributeIndex, attributeType = _attributeType, active = _active;                 \
    @synthesize patchData = _patchData, patchControlPointData = _patchControlPointData;                                           \
    @end
XCM_ATTRIBUTE(XcmAttribute, MTLAttribute)
XCM_ATTRIBUTE(XcmVertexAttribute, MTLVertexAttribute)

static Class xcmBindingClass(NSDictionary *d) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        class_addProtocol([XcmBinding class], @protocol(MTLBinding));
        class_addProtocol([XcmBufferBinding class], @protocol(MTLBufferBinding));
        class_addProtocol([XcmThreadgroupBinding class], @protocol(MTLThreadgroupBinding));
        class_addProtocol([XcmTextureBinding class], @protocol(MTLTextureBinding));
        class_addProtocol([XcmObjectPayloadBinding class], @protocol(MTLObjectPayloadBinding));
    });
    return d[@"bufferDataType"]               ? [XcmBufferBinding class]
           : d[@"textureType"]                ? [XcmTextureBinding class]
           : d[@"threadgroupMemoryAlignment"] ? [XcmThreadgroupBinding class]
           : d[@"objectPayloadAlignment"]     ? [XcmObjectPayloadBinding class]
                                              : [XcmBinding class];
}

// An object of class `cls` with the values of `d`
static id xcmReflect(Class cls, NSDictionary *d) {
    id o = [[cls alloc] init];
    for (NSString *key in d) {
        id v = d[key];
        if ([v isKindOfClass:[NSArray class]]) {
            NSMutableArray *all = [NSMutableArray array];
            for (NSDictionary *e in v)
                [all addObject:xcmReflect([key isEqualToString:@"members"] ? [XcmStructMember class] : xcmBindingClass(e), e)];
            v = all;
        } else if ([v isKindOfClass:[NSDictionary class]]) {
            NSString *kind = key.lowercaseString;
            v = xcmReflect([kind hasSuffix:@"structtype"]    ? [XcmStructType class]
                           : [kind hasSuffix:@"arraytype"]   ? [XcmArrayType class]
                           : [kind hasSuffix:@"pointertype"] ? [XcmPointerType class]
                                                             : [XcmTextureReferenceType class],
                           v);
        }
        [o setValue:v forKey:key];
    }
    return o;
}

// What `json` says, which this releases. nil without one: metal2vulkan refused to describe something.
static NSDictionary *xcmParsed(char *json) {
    if (!json) {
        if (xcmTraceOn()) fprintf(stderr, "XCM no reflection: %s\n", xm2v_last_error());
        return nil;
    }
    NSData *text = [NSData dataWithBytes:json length:strlen(json)];
    xm2v_string_release(json);
    return [NSJSONSerialization JSONObjectWithData:text options:0 error:nil];
}

// The reflection of a pipeline. nil where the caller's options ask for none, as Metal answers, and where there is none: the
// pipeline is good without.
static id xcmReflection(Class cls, char *json) {
    NSDictionary *d = xcmParsed(json);
    return d ? xcmReflect(cls, d) : nil;
}

static NSArray *xcmReflectEach(Class cls, NSArray<NSDictionary *> *of) {
    if (!of) return nil;
    NSMutableArray *all = [NSMutableArray array];
    for (NSDictionary *d in of) [all addObject:xcmReflect(cls, d)];
    return all;
}

static bool xcmWantsReflection(MTLPipelineOption options) {
    return (options & (MTLPipelineOptionArgumentInfo | MTLPipelineOptionBufferTypeInfo)) != 0;
}

#pragma clang diagnostic pop
