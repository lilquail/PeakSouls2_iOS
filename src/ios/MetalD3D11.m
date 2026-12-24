#import "MetalD3D11.h"
#include "ps_mem.h"
#include "texture_bc.h"
#include "metal_blend.h"
#include "metal_pass.h"
#include "scholar_ui.h"
#include "frame_timing.h"
#include "metal_cache.h"
#include "Prologue.h"
#ifdef PS_AOT
#include "recomp_ios.h"
#endif

#if !__has_include(<Metal/Metal.h>)
@protocol PSCAMetalLayerLatency
- (void)setMaximumDrawableCount:(NSUInteger)count;
@end
#endif

// Supplemental freestanding Metal declarations not in Platform.h (avoids touching Platform.h).
#if __has_include(<Metal/Metal.h>)
#define MTLDevicePSD3D11 MTLDevice
#define MTLTexturePSD3D11 MTLTexture
#define MTLCommandBufferPSD3D11 MTLCommandBuffer
#define MTLRenderCommandEncoderPSD3D11 MTLRenderCommandEncoder
#else
enum {
    MTLPixelFormatA8Unorm                = 1,
    MTLPixelFormatR8Unorm                = 10,
    MTLPixelFormatR16Unorm               = 20,
    MTLPixelFormatR16Float               = 25,
    MTLPixelFormatRG16Unorm              = 60,
    MTLPixelFormatRG16Float              = 65,
    MTLPixelFormatR32Float               = 55,
    MTLPixelFormatRGBA8Unorm_sRGB        = 71,
    MTLPixelFormatBGRA8Unorm_sRGB        = 81,
    MTLPixelFormatRGB10A2Unorm           = 90,
    MTLPixelFormatRG11B10Float           = 92,
    MTLPixelFormatRGBA16Unorm            = 110,
    MTLPixelFormatRGBA16Float            = 115,
    MTLPixelFormatRGBA32Float            = 125,
    MTLPixelFormatBC1_RGBA               = 130,
    MTLPixelFormatBC1_RGBA_sRGB          = 131,
    MTLPixelFormatBC2_RGBA               = 132,
    MTLPixelFormatBC2_RGBA_sRGB          = 133,
    MTLPixelFormatBC3_RGBA               = 134,
    MTLPixelFormatBC3_RGBA_sRGB          = 135,
    MTLPixelFormatDepth16Unorm           = 250,
    MTLPixelFormatDepth32Float_Stencil8  = 260,

    MTLTextureType1D                     = 0,
    MTLTextureType1DArray                = 1,
    MTLTextureType2D                     = 2,
    MTLTextureType2DArray                = 3,
    MTLTextureTypeCube                   = 5,
    MTLTextureType3D                     = 7,

    MTLLoadActionLoad                    = 1,
    MTLIndexTypeUInt32                   = 1,
    MTLCullModeNone                      = 0,
    MTLCullModeFront                     = 1,
    MTLCullModeBack                      = 2,
    MTLWindingClockwise                  = 0,
    MTLWindingCounterClockwise           = 1,
    MTLTriangleFillModeFill              = 0,
    MTLTriangleFillModeLines             = 1,
    MTLDepthClipModeClip                 = 0,
    MTLDepthClipModeClamp                = 1,

    MTLVertexFormatUChar4                = 3,
    MTLVertexFormatUChar4Normalized      = 9,
    MTLVertexFormatShort2                = 16,
    MTLVertexFormatShort4                = 18,
    MTLVertexFormatShort2Normalized      = 22,
    MTLVertexFormatShort4Normalized      = 24,
    MTLVertexFormatHalf2                 = 25,
    MTLVertexFormatHalf4                 = 27,
    MTLVertexFormatFloat                 = 28,
    MTLVertexFormatFloat2                = 29,
    MTLVertexFormatFloat3                = 30,
    MTLVertexFormatFloat4                = 31,

    MTLSamplerMinMagFilterNearest        = 0,
    MTLSamplerMinMagFilterLinear         = 1,
    MTLSamplerMipFilterNotMipmapped      = 0,
    MTLSamplerMipFilterNearest           = 1,
    MTLSamplerMipFilterLinear            = 2,
    MTLSamplerAddressModeClampToEdge     = 0,
    MTLSamplerAddressModeRepeat          = 2,
    MTLSamplerAddressModeMirrorRepeat    = 3,
    MTLSamplerAddressModeClampToBorderColor = 5
};

typedef struct { double originX, originY, width, height, znear, zfar; } MTLViewport;
typedef struct { NSUInteger x, y, width, height; } MTLScissorRect;

@interface NSObject (PSD3D11Init)
- (instancetype)init;
@end

@interface NSString (PSD3D11Ext)
+ (instancetype)stringWithUTF8String:(const char *)nullTerminatedCString;
@end

@interface NSCache : NSObject
@property NSUInteger countLimit;
- (id)objectForKey:(id)key;
- (void)setObject:(id)object forKey:(id)key;
@end

enum { NSOperationQueuePriorityVeryHigh = 8 };
@interface NSOperation : NSObject
@property NSInteger queuePriority;
- (BOOL)isFinished;
- (BOOL)isCancelled;
- (void)waitUntilFinished;
- (void)main;
@end
@interface NSOperationQueue : NSObject
@property NSInteger maxConcurrentOperationCount;
- (void)addOperation:(NSOperation *)op;
- (void)cancelAllOperations;
- (void)waitUntilAllOperationsAreFinished;
@end

@interface MTLTextureDescriptor (PSD3D11Ext)
@property NSUInteger textureType;
@property NSUInteger pixelFormat;
@property NSUInteger width;
@property NSUInteger height;
@property NSUInteger depth;
@property NSUInteger mipmapLevelCount;
@property NSUInteger arrayLength;
@end

typedef struct { NSUInteger location,length; } NSRange;
@protocol MTLTexturePSD3D11 <MTLTexture>
@property(readonly) NSUInteger textureType;
- (id<MTLTexture>)newTextureViewWithPixelFormat:(NSUInteger)fmt textureType:(NSUInteger)type
                                         levels:(NSRange)levels slices:(NSRange)slices;
@property(readonly) NSUInteger pixelFormat;
@property(readonly) NSUInteger depth;
@property(readonly) NSUInteger mipmapLevelCount;
@property(readonly) NSUInteger arrayLength;
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice
            withBytes:(const void *)bytes bytesPerRow:(NSUInteger)bpr bytesPerImage:(NSUInteger)bpi;
@end

@interface MTLRenderPassStencilAttachmentDescriptor : NSObject
@property(strong) id<MTLTexture> texture;
@property NSUInteger loadAction;
@property NSUInteger storeAction;
@property uint32_t clearStencil;
@end

@interface MTLRenderPassDescriptor (PSD3D11Ext)
@property(readonly) MTLRenderPassStencilAttachmentDescriptor *stencilAttachment;
@end

@interface MTLVertexAttributeDescriptor : NSObject
@property NSUInteger format;
@property NSUInteger offset;
@property NSUInteger bufferIndex;
@end
@interface MTLVertexAttributeDescriptorArray : NSObject
- (MTLVertexAttributeDescriptor *)objectAtIndexedSubscript:(NSUInteger)index;
@end
@interface MTLVertexBufferLayoutDescriptor : NSObject
@property NSUInteger stride;
@property NSUInteger stepFunction;
@property NSUInteger stepRate;
@end
@interface MTLVertexBufferLayoutDescriptorArray : NSObject
- (MTLVertexBufferLayoutDescriptor *)objectAtIndexedSubscript:(NSUInteger)index;
@end
@interface MTLVertexDescriptor : NSObject
+ (instancetype)vertexDescriptor;
@property(readonly) MTLVertexAttributeDescriptorArray *attributes;
@property(readonly) MTLVertexBufferLayoutDescriptorArray *layouts;
@end

@interface MTLRenderPipelineColorAttachmentDescriptor (PSD3D11Ext)
@property(nonatomic, getter=isBlendingEnabled) BOOL blendingEnabled;
@property NSUInteger sourceRGBBlendFactor;
@property NSUInteger destinationRGBBlendFactor;
@property NSUInteger rgbBlendOperation;
@property NSUInteger sourceAlphaBlendFactor;
@property NSUInteger destinationAlphaBlendFactor;
@property NSUInteger alphaBlendOperation;
@property NSUInteger writeMask;
@end

@interface MTLRenderPipelineDescriptor (PSD3D11Ext)
@property NSUInteger stencilAttachmentPixelFormat;
@property (getter=isAlphaToCoverageEnabled) BOOL alphaToCoverageEnabled;
@property(copy) MTLVertexDescriptor *vertexDescriptor;
@end

@interface NSProcessInfo : NSObject
+ (instancetype)processInfo;
@property(readonly) NSInteger thermalState;
@end

@interface MTLStencilDescriptor : NSObject
@property NSUInteger stencilCompareFunction;
@property NSUInteger stencilFailureOperation;
@property NSUInteger depthFailureOperation;
@property NSUInteger depthStencilPassOperation;
@property uint32_t readMask;
@property uint32_t writeMask;
@end

@interface MTLDepthStencilDescriptor (PSD3D11Ext)
@property(copy) MTLStencilDescriptor *frontFaceStencil;
@property(copy) MTLStencilDescriptor *backFaceStencil;
@end

@protocol MTLSamplerState @end
@interface MTLSamplerDescriptor : NSObject
@property NSUInteger minFilter;
@property NSUInteger magFilter;
@property NSUInteger mipFilter;
@property NSUInteger maxAnisotropy;
@property NSUInteger sAddressMode;
@property NSUInteger tAddressMode;
@property NSUInteger rAddressMode;
@property NSUInteger compareFunction;
@property float lodMinClamp;
@property float lodMaxClamp;
@end

@protocol MTLBlitCommandEncoder
- (void)copyFromTexture:(id<MTLTexture>)src toTexture:(id<MTLTexture>)dst;
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl
           sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)sz toTexture:(id<MTLTexture>)dst
       destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl destinationOrigin:(MTLOrigin)doff;
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)so toBuffer:(id<MTLBuffer>)dst
     destinationOffset:(NSUInteger)doff size:(NSUInteger)sz;
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)so
     sourceBytesPerRow:(NSUInteger)bpr sourceBytesPerImage:(NSUInteger)bpi
            sourceSize:(MTLSize)sz toTexture:(id<MTLTexture>)dst
      destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl
     destinationOrigin:(MTLOrigin)doff;
- (void)endEncoding;
@end

@protocol MTLCommandBufferPSD3D11 <MTLCommandBuffer>
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
@end

@protocol MTLRenderCommandEncoderPSD3D11 <MTLRenderCommandEncoder>
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setVertexTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index;
- (void)setVertexSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index;
- (void)setFragmentSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index;
- (void)setViewport:(MTLViewport)vp;
- (void)setScissorRect:(MTLScissorRect)rect;
- (void)setCullMode:(NSUInteger)mode;
- (void)setFrontFacingWinding:(NSUInteger)winding;
- (void)setTriangleFillMode:(NSUInteger)mode;
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp;
- (void)setDepthClipMode:(NSUInteger)mode;
- (void)setStencilReferenceValue:(uint32_t)ref;
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a;
- (void)drawPrimitives:(NSUInteger)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)insts baseInstance:(NSUInteger)baseInst;
@end

@protocol MTLDevicePSD3D11 <MTLDevice>
@property(readonly) BOOL supportsBCTextureCompression;
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)desc;
@end
#endif

// ---- Format & Enum Translators ----
static NSUInteger dxgiToMetalFormat(uint32_t fmt, BOOL supportsBC) {
    switch (fmt) {
        case PS_FMT_R8G8B8A8_UNORM:
        case PS_FMT_R8G8B8A8_TYPELESS:    return MTLPixelFormatRGBA8Unorm;
        case PS_FMT_R8G8B8A8_UNORM_SRGB:  return MTLPixelFormatRGBA8Unorm_sRGB;
        case PS_FMT_B8G8R8A8_UNORM:       return MTLPixelFormatBGRA8Unorm;
        case PS_FMT_B8G8R8A8_UNORM_SRGB:  return MTLPixelFormatBGRA8Unorm_sRGB;
        case PS_FMT_R11G11B10_FLOAT:      return MTLPixelFormatRG11B10Float;
        case PS_FMT_R16G16B16A16_FLOAT:   return MTLPixelFormatRGBA16Float;
        case PS_FMT_R16G16B16A16_UNORM:   return MTLPixelFormatRGBA16Unorm;
        case PS_FMT_R10G10B10A2_UNORM:    return MTLPixelFormatRGB10A2Unorm;
        case PS_FMT_R32_FLOAT:
        case PS_FMT_R32_TYPELESS:         return MTLPixelFormatR32Float;
        case PS_FMT_D32_FLOAT:            return MTLPixelFormatDepth32Float;
        // Apple Silicon has no D24S8: promote R24G8_TYPELESS / D24_UNORM_S8_UINT to Depth32Float_Stencil8.
        case PS_FMT_R24G8_TYPELESS:
        case PS_FMT_D24_UNORM_S8_UINT:
        case PS_FMT_R24_UNORM_X8_TYPELESS: return MTLPixelFormatDepth32Float_Stencil8;
        case PS_FMT_R16_TYPELESS:
        case PS_FMT_D16_UNORM:            return MTLPixelFormatDepth16Unorm;
        case PS_FMT_R16_UNORM:            return MTLPixelFormatR16Unorm;
        case PS_FMT_R16_FLOAT:            return MTLPixelFormatR16Float;
        case PS_FMT_R16G16_UNORM:         return MTLPixelFormatRG16Unorm;
        case PS_FMT_R16G16_FLOAT:         return MTLPixelFormatRG16Float;
        case PS_FMT_R8_UNORM:             return MTLPixelFormatR8Unorm;
        case PS_FMT_A8_UNORM:             return MTLPixelFormatA8Unorm;
        case PS_FMT_R32G32B32A32_FLOAT:   return MTLPixelFormatRGBA32Float;
        case PS_FMT_BC1_UNORM:
        case PS_FMT_BC1_TYPELESS:         return supportsBC ? MTLPixelFormatBC1_RGBA : MTLPixelFormatRGBA8Unorm;
        case PS_FMT_BC1_UNORM_SRGB:       return supportsBC ? MTLPixelFormatBC1_RGBA_sRGB : MTLPixelFormatRGBA8Unorm_sRGB;
        case PS_FMT_BC2_UNORM:
        case PS_FMT_BC2_TYPELESS:         return supportsBC ? MTLPixelFormatBC2_RGBA : MTLPixelFormatRGBA8Unorm;
        case PS_FMT_BC2_UNORM_SRGB:       return supportsBC ? MTLPixelFormatBC2_RGBA_sRGB : MTLPixelFormatRGBA8Unorm_sRGB;
        case PS_FMT_BC3_UNORM:
        case PS_FMT_BC3_TYPELESS:         return supportsBC ? MTLPixelFormatBC3_RGBA : MTLPixelFormatRGBA8Unorm;
        case PS_FMT_BC3_UNORM_SRGB:       return supportsBC ? MTLPixelFormatBC3_RGBA_sRGB : MTLPixelFormatRGBA8Unorm_sRGB;
        default:                          return MTLPixelFormatRGBA8Unorm;
    }
}

static NSUInteger dxgiToVertexFormat(uint32_t fmt) {
    switch (fmt) {
        case PS_FMT_R32G32B32A32_FLOAT: return MTLVertexFormatFloat4;
        case PS_FMT_R32G32B32_FLOAT:    return MTLVertexFormatFloat3;
        case PS_FMT_R32G32_FLOAT:       return MTLVertexFormatFloat2;
        case PS_FMT_R32_FLOAT:          return MTLVertexFormatFloat;
        case PS_FMT_R16G16B16A16_FLOAT: return MTLVertexFormatHalf4;
        case PS_FMT_R16G16_FLOAT:       return MTLVertexFormatHalf2;
        case PS_FMT_R16G16B16A16_SINT:  return MTLVertexFormatShort4;
        case PS_FMT_R16G16_SINT:        return MTLVertexFormatShort2;
        case PS_FMT_R16G16B16A16_SNORM: return MTLVertexFormatShort4Normalized;
        case PS_FMT_R16G16_UNORM:       return 19; // UShort2Normalized
        case PS_FMT_R16G16B16A16_UNORM: return 21;
        case PS_FMT_R16G16B16A16_UINT: return 15; // UShort4
        case PS_FMT_R16G16_UINT: return 13; // UShort2
        case PS_FMT_R16G16_SNORM: return MTLVertexFormatShort2Normalized;
        case PS_FMT_R8G8B8A8_SNORM: return 12;
        case PS_FMT_R8G8B8A8_SINT: return 6; // Char4
        case PS_FMT_R32_UINT: return 36; // UInt
        case PS_FMT_R32G32_UINT: return 37; // UInt2
        case PS_FMT_R32G32B32A32_UINT: return 39; // UInt4
        case PS_FMT_R8G8B8A8_UINT:      return MTLVertexFormatUChar4;
        case PS_FMT_R8G8B8A8_UNORM:     return MTLVertexFormatUChar4Normalized;
        case PS_FMT_B8G8R8A8_UNORM:     return 42;
        default:                        return 0;
    }
}

static NSUInteger d3dCompareToMetal(uint32_t f) {
    // D3D11_COMPARISON_FUNC (1..8) maps to MTLCompareFunction (0..7)
    return (f >= 1 && f <= 8) ? (NSUInteger)(f - 1) : 7u;
}

static NSUInteger d3dAddressToMetal(uint32_t a) {
    switch (a) {
        case 1: return MTLSamplerAddressModeRepeat;
        case 2: return MTLSamplerAddressModeMirrorRepeat;
        case 3: return MTLSamplerAddressModeClampToEdge;
        case 4: return MTLSamplerAddressModeClampToBorderColor;
        default: return MTLSamplerAddressModeClampToEdge;
    }
}

// A job owns its immutable source. Never access a guest handle, D3D lock,
// renderer or the translator's reusable scratch buffer on a compiler thread.
@interface PSShaderJob : NSOperation {
@public
    id<MTLDevice> device;
    NSString *source, *entry;
    id<MTLFunction> result;
    NSError *failure;
}
@end
@implementation PSShaderJob
- (void)main {
    @autoreleasepool {
        if (![self isCancelled]) {
            NSError *error = nil;
            id<MTLLibrary> lib = [device newLibraryWithSource:source options:nil error:&error];
            result = [lib newFunctionWithName:entry];
            if (!result) failure = error;
        }
        source = nil;
        device = nil;
    }
}
@end

@interface PSMetalD3D11Slot : NSObject {
@public
    id<MTLBuffer>              buffer;
    id<MTLTexture>             texture;
    id<MTLFunction>            function;
    PSShaderJob               *shader;
    id<MTLDepthStencilState>   dsState[4]; // indexed by read-only DSV flags
    id<MTLSamplerState>        sampler;
    union {
        PSD3D11InputLayoutDesc layout;
        PSDxbcShaderInfo       reflection;
    } input;
    unsigned                   bc;
    unsigned                   inputSlots;
    uint64_t                   bindingStamp;
    PSD3D11BlendDesc           blendDesc;
    PSD3D11RasterizerDesc      rsDesc;
    PSHandleId                 viewRes;
    NSUInteger                 pixelFormat;
    uint32_t                   dxgiFormat;
    uint32_t                   byteWidth;
    void                      *constantBytes; // aliases this slot's shared buffer
    NSMutableData             *mapData;
    uint32_t                   mapCap;
    uint32_t                   mapSub;
    uint32_t                   mapPitch;
    uint32_t                   mapType;
}
@end
@implementation PSMetalD3D11Slot @end

#define PS_BUF_RETIRE_MAX 128u
@interface PSBufferBatch : NSObject {
@public
    id<MTLBuffer> items[PS_BUF_RETIRE_MAX];
    unsigned sizes[PS_BUF_RETIRE_MAX], count;
    PSBufferBatch *previous;
}
@end
@implementation PSBufferBatch @end

typedef struct {
    unsigned vertex, fragment, noOutput, topology, pipeline, encoder, depth;
} PSDrawFailures;

@implementation PSMetalD3D11 {
    PSD3D11Runtime      _rt;
    id<MTLDevice>       _device;
    id<MTLCommandQueue> _queue;
    BOOL                _supportsBC;
    id<MTLCommandBuffer> _batch;
    id<MTLRenderCommandEncoderPSD3D11> _render;
    PSMetalTargets _targets;
    PSMetalClears _clears;
    NSUInteger _passWidth, _passHeight;
    unsigned _lastOcclusion;
    PSEncoderBindings _bindings;
    uint64_t _bindingSerial;
    unsigned _skippedBinds;
    unsigned _inlineWrites, _unchangedWrites;
    NSCache *_functions;
    NSOperationQueue *_compiler;
    unsigned _shaderWaits;
    uint64_t _shaderWaitUS, _shaderMaxUS;
    BOOL _sampledRGB;
    NSUInteger _bytesBeforeDrain;
    id<MTLDepthStencilState> _defaultDepth[2];
    id<MTLSamplerState> _defaultSampler;
    id<MTLBuffer> _zeroConstants;
    unsigned _shaderHits, _shaderQueued, _renderPasses, _mergedDraws, _foldedClears;
    NSCondition *_submission;
    id<MTLCommandBuffer> _lastCommitted;
    BOOL _paused;
    id<MTLRenderPipelineState> _screen;
    id<MTLRenderPipelineState> _movieScreen;
    id<MTLTexture> _moviePlanes[3];
    id<PSDrawableSource> _output;
    unsigned _batchSize, _retiredCount, _retiredBytes;
    NSString *_failure, *_gpuFailure;
    unsigned _scheduled, _displayed, _missed, _gpuErrors, _suspended;
    PSFrameTiming _timing;
    unsigned _backWidth, _backHeight, _drawableWidth, _drawableHeight;
    PSFrameCost         _work;
#ifdef PS_AOT
    PSRecompPerfStats   _prevPerf;
    uint64_t            _prevThreadNs;
    BOOL                _hasPrevPerf;
#endif
    PSDrawFailures      _drawFailures;
    NSString           *_firstRejected;
    id<MTLBuffer>       _bufPool[PS_BUF_POOL_MAX + 1];
    PSBufferPool        _buffers;
    PSBufferBatch      *_batchRetire;
    PSMetalD3D11Slot   *_slots[PS_D3D11_MAX_OBJECTS];
    PSPsoCache          _pipelines;
    id<MTLRenderPipelineState> _psoCache[PS_PSO_CACHE_MAX + 1];
    PSHandleId          _lastPresentTex;
    PSHandleId          _lastSceneTex;
    unsigned            _scenePeak;
    unsigned            _outPeak;
    float               _lutMid;
    BOOL                _lutSeen;
}

static id<MTLBuffer> acquireBuffer(PSMetalD3D11 *self, uint32_t byteWidth) {
    if (!byteWidth) byteWidth = 16u;
    @synchronized(self) {
        unsigned i = PSBufferTake(&self->_buffers, byteWidth);
        if (i) {
            id<MTLBuffer> b = self->_bufPool[i];
            self->_bufPool[i] = nil;
            ++self->_work.reuses;
            return b;
        }
    }
    ++self->_work.allocations;
    return [self->_device newBufferWithLength:byteWidth options:MTLResourceStorageModeShared];
}

static void retireBuffer(PSMetalD3D11 *self, id<MTLBuffer> buf, unsigned size) {
    if (!buf || !size || size > PS_BUF_SINGLE_MAX || self->_retiredCount >= PS_BUF_POOL_MAX ||
        self->_retiredBytes + size > PS_BUF_POOL_BYTES) return;
    PSBufferBatch *chunk = self->_batchRetire;
    if (!chunk || chunk->count == PS_BUF_RETIRE_MAX) {
        chunk = [PSBufferBatch new];
        chunk->previous = self->_batchRetire;
        self->_batchRetire = chunk;
    }
    chunk->sizes[chunk->count] = size;
    chunk->items[chunk->count++] = buf;
    ++self->_retiredCount;
    self->_retiredBytes += size;
}

// A scene transition may happen in the middle of encoding. Keep the pending
// batch intact and serialize commits with the transition to the inactive state.
static BOOL lockForSubmission(PSMetalD3D11 *self) {
    [self->_submission lock];
    while (self->_paused) [self->_submission wait];
    if (__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) {
        [self->_submission unlock];
        return 0;
    }
    return 1;
}

static void endPass(PSMetalD3D11 *self) {
    if (!self->_render) return;
    [self->_render endEncoding];
    self->_skippedBinds += self->_bindings.skipped;
    self->_render = nil;
    self->_targets = (PSMetalTargets){0};
}

static void drainClears(PSMetalD3D11 *self);

static void commitBatch(PSMetalD3D11 *self, BOOL wait) {
    endPass(self);
    id<MTLCommandBuffer> cb=self->_batch;
    PSBufferBatch *retired=self->_batchRetire;
    self->_batch=nil;
    self->_batchSize=0;
    self->_batchRetire=nil;
    self->_retiredCount=self->_retiredBytes=0;
    if (__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) {
        return;
    }
    if (!cb && wait) cb=[self->_queue commandBuffer];
    if (!cb) return;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> finished) {
        double start = finished.GPUStartTime, end = finished.GPUEndTime;
        if (start > 0 && end > start) {
            @synchronized(self) { PSTimingAdd(&self->_timing.gpuBatch, end - start); }
        }
        if (finished.status==MTLCommandBufferStatusError) {
            @synchronized(self) {
                ++self->_gpuErrors;
                if (!self->_gpuFailure) self->_gpuFailure=[NSString stringWithFormat:@"GPU error • %@",finished.error];
            }
        }
        for (PSBufferBatch *chunk = retired; chunk; chunk = chunk->previous) {
            @synchronized(self) {
                for (unsigned i = 0; i < chunk->count; ++i) {
                    unsigned slot = PSBufferReturn(&self->_buffers, chunk->sizes[i]);
                    if (slot) self->_bufPool[slot] = chunk->items[i];
                }
            }
        }
    }];
    if (!lockForSubmission(self)) return;
    [cb commit];
    self->_lastCommitted=cb;
    [self->_submission unlock];
    if (wait) {
        double start = CACurrentMediaTime();
        [cb waitUntilCompleted];
        self->_work.waits += CACurrentMediaTime() - start;
        ++self->_work.fences;
    }
}
static void finishBatch(PSMetalD3D11 *self, BOOL wait) {
    drainClears(self);
    commitBatch(self,wait);
}
static void bkFlush(void *u) {
    finishBatch((__bridge PSMetalD3D11 *)u, 0);
}
static id<MTLCommandBuffer> batch(PSMetalD3D11 *self) {
    if (__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) return nil;
    if (self->_batchSize>=1024) commitBatch(self,0);
    if (!self->_batch) self->_batch=[self->_queue commandBuffer];
    self->_batchSize++;
    return self->_batch;
}
static PSMetalD3D11Slot *slotOf(PSMetalD3D11 *self, PSHandleId hid) {
    if (hid == 0 || hid >= PS_D3D11_MAX_OBJECTS) return nil;
    return self->_slots[hid];
}

static PSMetalD3D11Slot *allocSlot(PSMetalD3D11 *self, PSHandleId hid) {
    if (hid == 0 || hid >= PS_D3D11_MAX_OBJECTS) return nil;
    PSMetalD3D11Slot *s = [PSMetalD3D11Slot new];
    s->bindingStamp = ++self->_bindingSerial;
    self->_slots[hid] = s;
    return s;
}

static int bkCreateBuffer(void *u, PSHandleId hid, const PSD3D11BufferDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    double start = CACurrentMediaTime();
    id<MTLBuffer> buf = (init && init->pSysMem)
        ? [self->_device newBufferWithBytes:init->pSysMem length:desc->ByteWidth options:MTLResourceStorageModeShared]
        : [self->_device newBufferWithLength:desc->ByteWidth options:MTLResourceStorageModeShared];
    if (!buf) return 0;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->buffer = buf;
    s->byteWidth = desc->ByteWidth;
    if (PSInlineConstants(desc)) s->constantBytes = [buf contents];
    ++self->_work.newBuffers;
    self->_work.creation += CACurrentMediaTime() - start;
    return 1;
}

static NSUInteger d3dBindToMetalUsage(uint32_t bind) {
    NSUInteger u = 0;
    if (bind & PS_D3D_BIND_SRV) u |= MTLTextureUsageShaderRead;
    if (bind & (PS_D3D_BIND_RTV | PS_D3D_BIND_DSV)) u |= MTLTextureUsageRenderTarget;
    if (!u) u = MTLTextureUsageShaderRead;
    return u;
}

static int bkCreateTex1D(void *u, PSHandleId hid, const PSD3D11Tex1DDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    NSUInteger fmt = dxgiToMetalFormat(desc->Format, self->_supportsBC);
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = (desc->ArraySize > 1) ? MTLTextureType1DArray : MTLTextureType1D;
    td.pixelFormat = fmt;
    td.width = desc->Width;
    td.height = 1;
    td.depth = 1;
    td.mipmapLevelCount = 1;
    td.arrayLength = desc->ArraySize ? desc->ArraySize : 1;
    td.storageMode = MTLStorageModeShared;
    td.usage = d3dBindToMetalUsage(desc->BindFlags) | 16u; // PixelFormatView
    id<MTLTexture> tex = [self->_device newTextureWithDescriptor:td];
    if (!tex) return 0;
    if (init && init->pSysMem) {
        for (uint32_t a = 0; a < desc->ArraySize; ++a) {
            MTLRegion r = {{0,0,0}, {desc->Width, 1, 1}};
            [(id<MTLTexturePSD3D11>)tex replaceRegion:r mipmapLevel:0 slice:a
                                            withBytes:init[a].pSysMem bytesPerRow:0 bytesPerImage:0];
        }
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->texture = tex;
    s->pixelFormat = fmt;
    s->dxgiFormat = desc->Format;
    if (init && init->pSysMem && desc->Width >= 1025 && desc->Format == PS_FMT_R32_FLOAT) {
        self->_lutMid = ((const float *)init[0].pSysMem)[512];
        self->_lutSeen = 1;
    }
    return 1;
}

static int upload2D(id<MTLTexture> tex, unsigned bc, MTLRegion region, unsigned mip, unsigned slice,
                    const void *bytes, unsigned pitch) {
    NSMutableData *decoded=nil;
    if (bc) {
        unsigned w=(unsigned)region.size.width,h=(unsigned)region.size.height;
        if (!w || !h || w>16384 || h>16384) return 0;
        decoded=[NSMutableData dataWithLength:(NSUInteger)w*h*4];
        if (!PSDecodeBC(bc,bytes,pitch,w,h,decoded.mutableBytes)) return 0;
        bytes=decoded.mutableBytes;
        pitch=w*4;
    }
    [(id<MTLTexturePSD3D11>)tex replaceRegion:region mipmapLevel:mip slice:slice
                                 withBytes:bytes bytesPerRow:pitch bytesPerImage:0];
    return 1;
}
static void setFailure(PSMetalD3D11 *self, NSString *msg) {
    if (!msg) return;
    @synchronized(self) {
        if (!self->_failure) self->_failure = msg;
    }
}

static int bkCreateTex2D(void *u, PSHandleId hid, const PSD3D11Tex2DDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    double start = CACurrentMediaTime();
    NSUInteger fmt = dxgiToMetalFormat(desc->Format, self->_supportsBC);
    unsigned bc = !self->_supportsBC && ps_is_bc_format(desc->Format) ? 1 + (desc->Format - 70) / 3 : 0;
    if (desc->Format==PS_FMT_R32_TYPELESS && (desc->BindFlags&PS_D3D_BIND_DSV)) fmt=MTLPixelFormatDepth32Float;
    if (desc->SampleCount>1 || ((desc->MiscFlags&PS_D3D_MISC_CUBE) && desc->ArraySize!=6)) return 0;
    BOOL isDepth = (desc->BindFlags & PS_D3D_BIND_DSV) != 0 ||
                   fmt == MTLPixelFormatDepth32Float ||
                   fmt == MTLPixelFormatDepth32Float_Stencil8 || fmt == MTLPixelFormatDepth16Unorm;
    BOOL isCube = (desc->MiscFlags & PS_D3D_MISC_CUBE) != 0;
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = isCube ? MTLTextureTypeCube : (desc->ArraySize > 1 ? MTLTextureType2DArray : MTLTextureType2D);
    td.pixelFormat = fmt;
    td.width = desc->Width;
    td.height = desc->Height;
    td.depth = 1;
    td.mipmapLevelCount = desc->MipLevels ? desc->MipLevels : 1;
    td.arrayLength = isCube ? (desc->ArraySize / 6u) : (desc->ArraySize ? desc->ArraySize : 1);
    td.storageMode = isDepth ? MTLStorageModePrivate : MTLStorageModeShared;
    td.usage = d3dBindToMetalUsage(desc->BindFlags) | 16u; // PixelFormatView
    id<MTLTexture> tex = [self->_device newTextureWithDescriptor:td];
    if (!tex) return 0;
    if (init && init->pSysMem && !isDepth) {
        uint32_t mips = desc->MipLevels ? desc->MipLevels : 1;
        uint32_t slices = desc->ArraySize ? desc->ArraySize : 1;
        for (uint32_t a = 0; a < slices; ++a) {
            for (uint32_t m = 0; m < mips; ++m) {
                uint32_t mw = desc->Width >> m; if (!mw) mw = 1;
                uint32_t mh = desc->Height >> m; if (!mh) mh = 1;
                const PSD3D11SubresourceData *sd = &init[a * mips + m];
                if (sd->pSysMem) {
                    MTLRegion r = {{0,0,0}, {mw, mh, 1}};
                    if (!upload2D(tex,bc,r,m,a,sd->pSysMem,sd->SysMemPitch)) return 0;
                }
            }
        }
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->texture = tex;
    s->pixelFormat = fmt;
    s->dxgiFormat = desc->Format;
    s->bc=bc;
    ++self->_work.textures;
    self->_work.creation += CACurrentMediaTime() - start;
    return 1;
}

static int bkCreateTex3D(void *u, PSHandleId hid, const PSD3D11Tex3DDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    NSUInteger fmt = dxgiToMetalFormat(desc->Format, self->_supportsBC);
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = MTLTextureType3D;
    td.pixelFormat = fmt;
    td.width = desc->Width;
    td.height = desc->Height;
    td.depth = desc->Depth;
    td.mipmapLevelCount = desc->MipLevels ? desc->MipLevels : 1;
    td.arrayLength = 1;
    td.storageMode = MTLStorageModeShared;
    td.usage = d3dBindToMetalUsage(desc->BindFlags) | 16u; // PixelFormatView
    id<MTLTexture> tex = [self->_device newTextureWithDescriptor:td];
    if (!tex) return 0;
    if (init && init->pSysMem) {
        for (unsigned m=0;m<td.mipmapLevelCount;m++) {
            unsigned w=desc->Width>>m,h=desc->Height>>m,d=desc->Depth>>m;
            MTLRegion r={{0,0,0},{w?w:1,h?h:1,d?d:1}};
            if (!init[m].pSysMem) return 0;
            [(id<MTLTexturePSD3D11>)tex replaceRegion:r mipmapLevel:m slice:0
                withBytes:init[m].pSysMem bytesPerRow:init[m].SysMemPitch bytesPerImage:init[m].SysMemSlicePitch];
        }
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->texture = tex;
    s->pixelFormat = fmt;
    s->dxgiFormat = desc->Format;
    return 1;
}

static int bkCreateView(void *u, PSHandleId hid, PSObjKind kind, PSHandleId res_id, const PSD3D11ViewDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *rs=slotOf(self,res_id);
    if (!rs || !rs->texture) return 0;
    id<MTLTexturePSD3D11> tex=(id)rs->texture;
    NSUInteger fmt=desc->Format?dxgiToMetalFormat(desc->Format,self->_supportsBC):rs->pixelFormat;
    if (rs->pixelFormat==MTLPixelFormatDepth32Float || rs->pixelFormat==MTLPixelFormatDepth16Unorm ||
        rs->pixelFormat==MTLPixelFormatDepth32Float_Stencil8) fmt=rs->pixelFormat;
    NSUInteger type=tex.textureType, slices=type==MTLTextureTypeCube?6:tex.arrayLength;
    NSUInteger level=desc->Param0,levels=kind==PS_OBJ_SRV?desc->Param1:1;
    if (level>=tex.mipmapLevelCount) return 0;
    if (!levels || levels==0xffffffffu) levels=tex.mipmapLevelCount-level;
    NSUInteger first=0,count=slices;
    if (desc->ViewDimension==5 || desc->ViewDimension==3) {
        first=kind==PS_OBJ_SRV?desc->Param2:desc->Param1;
        count=kind==PS_OBJ_SRV?desc->Param3:desc->Param2;
        if (!count || count==0xffffffffu) count=slices-first;
        if (type==MTLTextureTypeCube) type=MTLTextureType2DArray;
    }
    if (first>=slices || count>slices-first || levels>tex.mipmapLevelCount-level) return 0;
    id<MTLTexture> view=tex;
    if (fmt!=rs->pixelFormat || level || levels!=tex.mipmapLevelCount || count!=slices || type!=tex.textureType)
        view=[tex newTextureViewWithPixelFormat:fmt textureType:type levels:(NSRange){level,levels} slices:(NSRange){first,count}];
    if (!view) return 0;
    PSMetalD3D11Slot *s=allocSlot(self,hid);
    s->texture=view;
    s->pixelFormat=fmt;
    s->viewRes = res_id;
    return 1;
}

static int bkCreateShader(void *u, PSHandleId hid, PSObjKind kind, const void *dxbc, size_t len,
                          const char *msl, size_t msl_len, const PSDxbcShaderInfo *info) {
    (void)dxbc; (void)len; (void)msl_len;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    NSString *src = [NSString stringWithUTF8String:msl];
    if (!src) return 0;
    // The source includes the stage and entry point. Keep D3D handles and
    // reflection independent even when two DXBC blobs emit identical MSL.
    PSShaderJob *job = [self->_functions objectForKey:src];
    if (job) {
        ++self->_shaderHits;
    } else {
        job = [PSShaderJob new];
        job->source = src;
        job->device = self->_device;
        job->entry = kind == PS_OBJ_VS ? @"vsMain" : @"psMain";
        [self->_functions setObject:job forKey:src];
        ++self->_shaderQueued;
        [self->_compiler addOperation:job];
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->shader = job;
    s->input.reflection = *info;
    return 1;
}

static int bkCreateInputLayout(void *u, PSHandleId hid, const PSD3D11InputLayoutDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s=allocSlot(self,hid);
    s->input.layout=*desc;
    for (unsigned i = 0; i < desc->Count; ++i) {
        unsigned slot = desc->Elements[i].InputSlot;
        if (slot < 15) s->inputSlots |= 1u << slot;
    }
    return 1;
}

static int bkCreateBlendState(void *u, PSHandleId hid, const PSD3D11BlendDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->blendDesc = *desc;
    return 1;
}

static MTLStencilDescriptor *stencilFace(PSD3D11StencilOpDesc op,const PSD3D11DepthStencilDesc *d) {
    MTLStencilDescriptor *f=[MTLStencilDescriptor new];
    f.stencilCompareFunction=d3dCompareToMetal(op.StencilFunc);
    f.readMask=d->StencilReadMask;
    f.writeMask=d->StencilWriteMask;
    f.stencilFailureOperation=op.StencilFailOp?op.StencilFailOp-1:0;
    f.depthFailureOperation=op.StencilDepthFailOp?op.StencilDepthFailOp-1:0;
    f.depthStencilPassOperation=op.StencilPassOp?op.StencilPassOp-1:0;
    return f;
}
static id<MTLDepthStencilState> makeDepthState(PSMetalD3D11 *self, PSD3D11DepthStencilDesc state, unsigned flags) {
    if (flags & PS_D3D_DSV_READ_ONLY_DEPTH) state.DepthWriteMask = 0;
    if (flags & PS_D3D_DSV_READ_ONLY_STENCIL) state.StencilWriteMask = 0;
    const PSD3D11DepthStencilDesc *desc = &state;
    MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = desc->DepthEnable ? d3dCompareToMetal(desc->DepthFunc) : 7u; // Always
    d.depthWriteEnabled = (desc->DepthEnable && desc->DepthWriteMask) ? 1 : 0;
    if (desc->StencilEnable) {
        d.frontFaceStencil=stencilFace(desc->FrontFace,desc);
        d.backFaceStencil=stencilFace(desc->BackFace,desc);
    }
    return [self->_device newDepthStencilStateWithDescriptor:d];
}

static int bkCreateDSState(void *u, PSHandleId hid, const PSD3D11DepthStencilDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    id<MTLDepthStencilState> st = makeDepthState(self, *desc, 0);
    if (!st) return 0;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->dsState[0] = st;
    return 1;
}

static int bkCreateRSState(void *u, PSHandleId hid, const PSD3D11RasterizerDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->rsDesc = *desc;
    return 1;
}

static int bkCreateSampler(void *u, PSHandleId hid, const PSD3D11SamplerDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    BOOL linearMin = (desc->Filter & 0x10u) != 0;
    BOOL linearMag = (desc->Filter & 0x04u) != 0;
    BOOL linearMip = (desc->Filter & 0x01u) != 0;
    sd.minFilter = linearMin ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    sd.magFilter = linearMag ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    sd.mipFilter = linearMip ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
    unsigned anisotropy=(desc->Filter&0x40u)?desc->MaxAnisotropy:1;
    sd.maxAnisotropy = anisotropy>16?16:anisotropy?anisotropy:1;
    sd.sAddressMode = d3dAddressToMetal(desc->AddressU);
    sd.tAddressMode = d3dAddressToMetal(desc->AddressV);
    sd.rAddressMode = d3dAddressToMetal(desc->AddressW);
    sd.lodMinClamp = desc->MinLOD>0 ? desc->MinLOD : 0;
    sd.lodMaxClamp = desc->MaxLOD>sd.lodMinClamp ? desc->MaxLOD : sd.lodMinClamp;
    if ((desc->Filter & 0x180u)==0x80u) {
        sd.compareFunction = d3dCompareToMetal(desc->ComparisonFunc);
    }
    id<MTLSamplerState> samp = [(id<MTLDevicePSD3D11>)self->_device newSamplerStateWithDescriptor:sd];
    if (!samp) return 0;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->sampler = samp;
    return 1;
}

static void bkDestroyObject(void *u, PSHandleId hid, PSObjKind kind) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    // View handles can be recycled immediately after the final Release.
    if (kind == PS_OBJ_RTV || kind == PS_OBJ_DSV) {
        if (self->_targets.dsv == hid || PSMetalHasColor(&self->_targets,hid)) endPass(self);
        if (self->_clears.dsv == hid || PSMetalClearColor(&self->_clears,hid)) drainClears(self);
    }
    if (kind==PS_OBJ_VS || kind==PS_OBJ_PS || kind==PS_OBJ_INPUT_LAYOUT || kind==PS_OBJ_BLEND_STATE) {
        for (unsigned i = 1; i <= self->_pipelines.used; ++i) {
            if (!PSPsoUses(&self->_pipelines.slots[i], hid)) continue;
            PSPsoRemove(&self->_pipelines, i);
            self->_psoCache[i] = nil;
        }
    }
    if (hid > 0 && hid < PS_D3D11_MAX_OBJECTS) self->_slots[hid] = nil;
}

static uint32_t dxgiBytesPerPixel(uint32_t fmt) {
    switch (fmt) {
        case PS_FMT_R32G32B32A32_FLOAT: return 16;
        case PS_FMT_R16G16B16A16_FLOAT:
        case PS_FMT_R16G16B16A16_UNORM:
        case PS_FMT_R16G16B16A16_SNORM:
        case PS_FMT_R16G16B16A16_SINT:
        case PS_FMT_R32G32_FLOAT:       return 8;
        case PS_FMT_R16_UNORM:
        case PS_FMT_R16_FLOAT:
        case PS_FMT_R16_UINT:
        case PS_FMT_R16_TYPELESS:
        case PS_FMT_D16_UNORM:          return 2;
        case PS_FMT_R8_UNORM:
        case PS_FMT_A8_UNORM:           return 1;
        default:                        return 4;
    }
}

static int upload2DAsync(PSMetalD3D11 *self, PSMetalD3D11Slot *s, id<MTLTexture> tex,
                         MTLRegion region, unsigned mip, unsigned slice,
                         const void *bytes, unsigned pitch) {
    unsigned w = (unsigned)region.size.width, h = (unsigned)region.size.height;
    if (!w || !h || w > 16384 || h > 16384) return 0;
    uint32_t bpr = 0, rows = 0;
    if (s->bc) {
        bpr = w * 4u;
        rows = h;
    } else if (ps_is_bc_format(s->dxgiFormat)) {
        uint32_t blk = (s->dxgiFormat <= 72) ? 8u : 16u;
        bpr = ((w + 3u) / 4u) * blk;
        rows = (h + 3u) / 4u;
    } else {
        bpr = w * dxgiBytesPerPixel(s->dxgiFormat);
        rows = h;
    }
    uint64_t total64 = (uint64_t)bpr * (uint64_t)rows;
    if (!total64 || total64 > PS_BUF_SINGLE_MAX) return -1; // too big for pooled async staging
    uint32_t total = (uint32_t)total64;
    id<MTLBuffer> staging = acquireBuffer(self, total);
    if (!staging) return -1;
    uint8_t *dst = (uint8_t *)[staging contents];
    if (s->bc) {
        if (!PSDecodeBC(s->bc, bytes, pitch, w, h, dst)) {
            retireBuffer(self, staging, total);
            return 0;
        }
    } else {
        uint32_t src_pitch = pitch ? pitch : bpr;
        if (src_pitch == bpr) {
            __builtin_memcpy(dst, bytes, total);
        } else {
            const uint8_t *src = (const uint8_t *)bytes;
            uint32_t copy_w = src_pitch < bpr ? src_pitch : bpr;
            for (uint32_t r = 0; r < rows; ++r) {
                __builtin_memcpy(dst + (size_t)r * bpr, src + (size_t)r * src_pitch, copy_w);
            }
        }
    }
    endPass(self);
    drainClears(self);
    id<MTLCommandBuffer> cb = batch(self);
    if (!cb) {
        retireBuffer(self, staging, total);
        return 0;
    }
    id<MTLBlitCommandEncoder> enc = [(id<MTLCommandBufferPSD3D11>)cb blitCommandEncoder];
    [enc copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:bpr sourceBytesPerImage:total
             sourceSize:region.size toTexture:tex destinationSlice:slice destinationLevel:mip
      destinationOrigin:region.origin];
    [enc endEncoding];
    retireBuffer(self, staging, total);
    return 1;
}

static int bkUpdateSubresource(void *u, PSHandleId res_id, uint32_t subres, const PSD3D11Box *box,
                               const void *data, uint32_t row_pitch, uint32_t depth_pitch) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s || !data) return 0;
    if (s->buffer) {
        uint32_t off = box ? box->left : 0;
        uint32_t len = box ? (box->right - box->left) : s->byteWidth;
        if (off > s->byteWidth || len > s->byteWidth - off) return 0;
        if (s->constantBytes) {
            uint8_t *dst = (uint8_t *)s->constantBytes + off;
            if (!__builtin_memcmp(dst, data, len)) {
                ++self->_unchangedWrites;
                return 1;
            }
            __builtin_memcpy(dst, data, len);
            s->bindingStamp = ++self->_bindingSerial;
            ++self->_inlineWrites;
            return 1;
        }
        // Preserve the bytes already referenced by queued draws using the pooled ring.
        double start = CACurrentMediaTime();
        id<MTLBuffer> old = s->buffer;
        id<MTLBuffer> next = acquireBuffer(self, s->byteWidth);
        if (!next) return 0;
        uint8_t *dst = (uint8_t *)[next contents];
        if (off > 0 || len < s->byteWidth) {
            __builtin_memcpy(dst, [old contents], s->byteWidth);
        }
        __builtin_memcpy(dst + off, data, len);
        retireBuffer(self, old, s->byteWidth);
        self->_work.buffers += CACurrentMediaTime() - start;
        s->buffer = next;
        s->bindingStamp = ++self->_bindingSerial;
        return 1;
    }
    if (s->texture) {
        id<MTLTexturePSD3D11> t=(id)s->texture;
        unsigned level=subres%t.mipmapLevelCount,slice=subres/t.mipmapLevelCount;
        NSUInteger w=t.width>>level,h=t.height>>level,d=t.depth>>level;
        if (slice>=(t.textureType==MTLTextureTypeCube?6:t.arrayLength)) return 0;
        MTLRegion r;
        if (box) {
            r = (MTLRegion){{box->left, box->top, box->front},
                            {box->right - box->left, box->bottom - box->top, box->back - box->front}};
        } else {
            r=(MTLRegion){{0,0,0},{w?w:1,h?h:1,d?d:1}};
        }
        if (t.textureType==MTLTextureType1D || t.textureType==MTLTextureType1DArray) {
            finishBatch(self,1);
            r.origin.y=0; r.origin.z=0;
            r.size.height=1; r.size.depth=1;
            [t replaceRegion:r mipmapLevel:level slice:slice withBytes:data bytesPerRow:0 bytesPerImage:0];
            if (slice==0 && r.origin.x<=512 && r.origin.x+r.size.width>512 && s->pixelFormat==MTLPixelFormatR32Float) {
                self->_lutMid=((const float *)data)[512u-(unsigned)r.origin.x];
                self->_lutSeen=1;
            }
            return 1;
        }
        if (t.textureType!=MTLTextureType3D) {
            int async = upload2DAsync(self, s, t, r, level, slice, data, row_pitch);
            if (async >= 0) return async;
            finishBatch(self,1);
            return upload2D(t,s->bc,r,level,slice,data,row_pitch);
        }
        finishBatch(self,1);
        [t replaceRegion:r mipmapLevel:level slice:0 withBytes:data bytesPerRow:row_pitch bytesPerImage:depth_pitch];
        return 1;
    }
    return 0;
}

static int bkMapResource(void *u, PSHandleId res_id, uint32_t subres, uint32_t map_type,
                         PSD3D11MappedSubresource *out) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s) return 0;
    if (s->buffer) {
        if (s->constantBytes) {
            if (map_type != PS_D3D_MAP_READ) {
                s->bindingStamp = ++self->_bindingSerial;
                ++self->_inlineWrites;
            }
        } else if (map_type == PS_D3D_MAP_WRITE_DISCARD) {
            double start = CACurrentMediaTime();
            id<MTLBuffer> next = acquireBuffer(self, s->byteWidth);
            if (!next) return 0;
            retireBuffer(self, s->buffer, s->byteWidth);
            s->buffer = next;
            s->bindingStamp = ++self->_bindingSerial;
            self->_work.buffers += CACurrentMediaTime() - start;
        } else if (map_type != PS_D3D_MAP_WRITE_NO_OVERWRITE) {
            finishBatch(self, 1);
        }
        out->pData = [s->buffer contents];
        out->RowPitch = s->byteWidth;
        out->DepthPitch = s->byteWidth;
        return 1;
    }
    if (s->texture) {
        id<MTLTexturePSD3D11> t = (id)s->texture;
        if (t.textureType == MTLTextureType3D) return 0;
        unsigned mips = (unsigned)t.mipmapLevelCount;
        if (!mips) mips = 1;
        unsigned level = subres % mips;
        unsigned slice = subres / mips;
        unsigned slices = (unsigned)(t.textureType == MTLTextureTypeCube ? 6 : t.arrayLength);
        if (slice >= slices) return 0;
        unsigned mw = (unsigned)(t.width >> level); if (!mw) mw = 1;
        unsigned mh = (unsigned)(t.height >> level); if (!mh) mh = 1;
        uint32_t pitch = 0, rows = mh;
        if (ps_is_bc_format(s->dxgiFormat)) {
            uint32_t blk = (s->dxgiFormat <= 72) ? 8u : 16u;
            pitch = ((mw + 3u) / 4u) * blk;
            rows = (mh + 3u) / 4u;
        } else {
            pitch = mw * dxgiBytesPerPixel(s->dxgiFormat);
        }
        uint64_t total64 = (uint64_t)pitch * (uint64_t)rows;
        if (!total64 || total64 > (64u << 20)) return 0;
        uint32_t total = (uint32_t)total64;
        if (!s->mapData || s->mapCap < total) {
            s->mapData = [NSMutableData dataWithLength:total];
            s->mapCap = s->mapData ? total : 0;
            if (!s->mapData) return 0;
        }
        if ((map_type == PS_D3D_MAP_READ || map_type == PS_D3D_MAP_READ_WRITE) && !s->bc && slice == 0) {
            finishBatch(self, 1);
            MTLRegion r = {{0, 0, 0}, {mw, mh, 1}};
            [t getBytes:s->mapData.mutableBytes bytesPerRow:pitch fromRegion:r mipmapLevel:level];
        }
        s->mapSub = subres;
        s->mapPitch = pitch;
        s->mapType = map_type;
        out->pData = s->mapData.mutableBytes;
        out->RowPitch = pitch;
        out->DepthPitch = total;
        return 1;
    }
    return 0;
}

static void bkUnmapResource(void *u, PSHandleId res_id, uint32_t subres) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s || !s->texture || !s->mapData || !s->mapType) return;
    if (s->mapType != PS_D3D_MAP_READ) {
        id<MTLTexturePSD3D11> t = (id)s->texture;
        unsigned mips = (unsigned)t.mipmapLevelCount;
        if (!mips) mips = 1;
        unsigned sub = subres ? subres : s->mapSub;
        unsigned level = sub % mips;
        unsigned slice = sub / mips;
        unsigned slices = (unsigned)(t.textureType == MTLTextureTypeCube ? 6 : t.arrayLength);
        if (slice < slices) {
            unsigned mw = (unsigned)(t.width >> level); if (!mw) mw = 1;
            unsigned mh = (unsigned)(t.height >> level); if (!mh) mh = 1;
            MTLRegion r = {{0, 0, 0}, {mw, mh, 1}};
            if (t.textureType == MTLTextureType1D || t.textureType == MTLTextureType1DArray) {
                finishBatch(self, 1);
                MTLRegion r1 = {{0, 0, 0}, {mw, 1, 1}};
                [t replaceRegion:r1 mipmapLevel:level slice:slice
                       withBytes:s->mapData.mutableBytes bytesPerRow:0 bytesPerImage:0];
            } else if (upload2DAsync(self, s, t, r, level, slice, s->mapData.mutableBytes, s->mapPitch) < 0) {
                finishBatch(self, 1);
                upload2D(t, s->bc, r, level, slice, s->mapData.mutableBytes, s->mapPitch);
            }
        }
    }
    s->mapType = 0;
}

// A blit can read or change the shared backing store asynchronously.
// From the first GPU copy onward both handles use the normal buffer ring.
static void useGPUBuffer(PSMetalD3D11 *self, PSMetalD3D11Slot *s) {
    if (s->constantBytes) {
        s->constantBytes = NULL;
        s->bindingStamp = ++self->_bindingSerial;
    }
}

static void bkCopyResource(void *u, PSHandleId dst_id, PSHandleId src_id) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    endPass(self);
    drainClears(self);
    PSMetalD3D11Slot *d = slotOf(self, dst_id);
    PSMetalD3D11Slot *s = slotOf(self, src_id);
    if (!d || !s) return;
    id<MTLCommandBuffer> cb = batch(self);
    id<MTLBlitCommandEncoder> enc = [(id<MTLCommandBufferPSD3D11>)cb blitCommandEncoder];
    if (d->texture && s->texture) {
        [enc copyFromTexture:s->texture toTexture:d->texture];
    } else if (d->buffer && s->buffer) {
        useGPUBuffer(self, s);
        useGPUBuffer(self, d);
        uint32_t n = d->byteWidth < s->byteWidth ? d->byteWidth : s->byteWidth;
        [enc copyFromBuffer:s->buffer sourceOffset:0 toBuffer:d->buffer destinationOffset:0 size:n];
    }
    [enc endEncoding];
}

static void bkCopySubresource(void *u, PSHandleId dst_id, uint32_t dst_sub,
                              uint32_t dx, uint32_t dy, uint32_t dz,
                              PSHandleId src_id, uint32_t src_sub, const PSD3D11Box *src_box) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    endPass(self);
    drainClears(self);
    PSMetalD3D11Slot *d = slotOf(self, dst_id);
    PSMetalD3D11Slot *s = slotOf(self, src_id);
    if (!d || !s) return;
    id<MTLCommandBuffer> cb = batch(self);
    if (!cb) return;
    id<MTLBlitCommandEncoder> enc = [(id<MTLCommandBufferPSD3D11>)cb blitCommandEncoder];
    if (d->texture && s->texture) {
        id<MTLTexturePSD3D11> st = (id)s->texture;
        id<MTLTexturePSD3D11> dt = (id)d->texture;
        unsigned s_mips = (unsigned)st.mipmapLevelCount; if (!s_mips) s_mips = 1;
        unsigned d_mips = (unsigned)dt.mipmapLevelCount; if (!d_mips) d_mips = 1;
        unsigned s_lvl = src_sub % s_mips, s_slc = src_sub / s_mips;
        unsigned d_lvl = dst_sub % d_mips, d_slc = dst_sub / d_mips;
        unsigned s_slices = (unsigned)(st.textureType == MTLTextureTypeCube ? 6 : st.arrayLength);
        unsigned d_slices = (unsigned)(dt.textureType == MTLTextureTypeCube ? 6 : dt.arrayLength);
        if (s_slc < s_slices && d_slc < d_slices) {
            unsigned sw = (unsigned)(st.width >> s_lvl); if (!sw) sw = 1;
            unsigned sh = (unsigned)(st.height >> s_lvl); if (!sh) sh = 1;
            unsigned sd = (unsigned)(st.depth >> s_lvl); if (!sd) sd = 1;
            MTLOrigin so = src_box ? (MTLOrigin){src_box->left, src_box->top, src_box->front} : (MTLOrigin){0, 0, 0};
            MTLSize sz = src_box
                ? (MTLSize){src_box->right - src_box->left, src_box->bottom - src_box->top, src_box->back - src_box->front}
                : (MTLSize){sw, sh, sd};
            if (sz.width && sz.height && sz.depth &&
                so.x + sz.width <= sw && so.y + sz.height <= sh && so.z + sz.depth <= sd) {
                [enc copyFromTexture:s->texture sourceSlice:s_slc sourceLevel:s_lvl
                        sourceOrigin:so sourceSize:sz
                           toTexture:d->texture destinationSlice:d_slc destinationLevel:d_lvl
                   destinationOrigin:(MTLOrigin){dx, dy, dz}];
            }
        }
    } else if (d->buffer && s->buffer) {
        uint32_t so = src_box ? src_box->left : 0;
        uint32_t sz = src_box ? (src_box->right - src_box->left) : s->byteWidth;
        if (sz && so <= s->byteWidth && sz <= s->byteWidth - so &&
            dx <= d->byteWidth && sz <= d->byteWidth - dx) {
            useGPUBuffer(self, s);
            useGPUBuffer(self, d);
            [enc copyFromBuffer:s->buffer sourceOffset:so toBuffer:d->buffer destinationOffset:dx size:sz];
        }
    }
    [enc endEncoding];
}

// Load actions can absorb clears only when the very next draw uses those
// exact views. Copies, readbacks, presentation and view destruction drain them.
static void beginPass(PSMetalD3D11 *self, const PSMetalTargets *targets, const PSMetalClears *clear) {
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLTexture> extent = nil;
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; i++) {
        if (!targets->rtv[i]) continue;
        PSMetalD3D11Slot *rv = slotOf(self, targets->rtv[i]);
        if (!rv || !rv->texture) continue;
        if (!extent) extent = rv->texture;
        const float *rgba = PSMetalClearColor(clear, targets->rtv[i]);
        rp.colorAttachments[i].texture = rv->texture;
        rp.colorAttachments[i].loadAction = rgba ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.colorAttachments[i].storeAction = MTLStoreActionStore;
        if (rgba) rp.colorAttachments[i].clearColor = (MTLClearColor){rgba[0],rgba[1],rgba[2],rgba[3]};
    }
    PSMetalD3D11Slot *dv = slotOf(self, targets->dsv);
    if (dv && dv->texture) {
        if (!extent) extent = dv->texture;
        unsigned flags = clear->dsv == targets->dsv ? clear->flags : 0;
        rp.depthAttachment.texture = dv->texture;
        rp.depthAttachment.loadAction = (flags & PS_D3D_CLEAR_DEPTH) ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.depthAttachment.storeAction = MTLStoreActionStore;
        if (flags & PS_D3D_CLEAR_DEPTH) rp.depthAttachment.clearDepth = clear->depth;
        if (dv->pixelFormat == MTLPixelFormatDepth32Float_Stencil8) {
            rp.stencilAttachment.texture = dv->texture;
            rp.stencilAttachment.loadAction = (flags & PS_D3D_CLEAR_STENCIL) ? MTLLoadActionClear : MTLLoadActionLoad;
            rp.stencilAttachment.storeAction = MTLStoreActionStore;
            if (flags & PS_D3D_CLEAR_STENCIL) rp.stencilAttachment.clearStencil = clear->stencil;
        }
    }
    if (!extent) return;
    id<MTLCommandBuffer> cb = batch(self);
    self->_render = (id<MTLRenderCommandEncoderPSD3D11>)[cb renderCommandEncoderWithDescriptor:rp];
    if (!self->_render) return;
    self->_targets = *targets;
    self->_passWidth = extent.width;
    self->_passHeight = extent.height;
    self->_bindings = (PSEncoderBindings){0};
    ++self->_renderPasses;
}

static void drainClears(PSMetalD3D11 *self) {
    PSMetalClears *clear = &self->_clears;
    if (!clear->count && !clear->dsv) return;
    endPass(self);
    for (unsigned i = 0; i < clear->count; i++) {
        PSMetalTargets targets = {.rtv = {clear->colors[i].view}};
        PSMetalClears one = {.colors = {clear->colors[i]}, .count = 1};
        beginPass(self, &targets, &one);
        endPass(self);
    }
    if (clear->dsv) {
        PSMetalTargets targets = {.dsv = clear->dsv};
        beginPass(self, &targets, clear);
        endPass(self);
    }
    *clear = (PSMetalClears){0};
}

static void bkClearRTV(void *u, PSHandleId rtv_id, const float rgba[4]) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!rtv_id || !rgba) return;
    endPass(self);
    if (self->_clears.count == PS_D3D11_MAX_RTV) drainClears(self);
    PSMetalClear *item = &self->_clears.colors[self->_clears.count++];
    item->view = rtv_id;
    __builtin_memcpy(item->rgba, rgba, sizeof item->rgba);
}

static void bkClearDSV(void *u, PSHandleId dsv_id, uint32_t flags, float depth, uint8_t stencil) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = slotOf(self, dsv_id);
    if (!s || !s->texture) return;
    if (s->pixelFormat != MTLPixelFormatDepth32Float_Stencil8) flags &= PS_D3D_CLEAR_DEPTH;
    if (!flags) return;
    endPass(self);
    if (self->_clears.dsv && self->_clears.dsv != dsv_id) drainClears(self);
    PSMetalQueueDepth(&self->_clears, dsv_id, flags, depth, stencil);
}

static BOOL semanticEqual(const char *a,const char *b) {
    for (unsigned i=0;i<32;i++) {
        char x=a[i],y=b[i];
        if (x>='a' && x<='z') x-=32;
        if (y>='a' && y<='z') y-=32;
        if (x!=y) return 0;
        if (!x) return 1;
    }
    return 0;
}
static unsigned elementSize(unsigned f) {
    if (f>=2 && f<=4) return 16;
    if (f>=6 && f<=8) return 12;
    if (f>=10 && f<=18) return 8;
    if (f>=54 && f<=59) return 2;
    if (f>=61 && f<=65) return 1;
    return 4;
}
static MTLVertexDescriptor *makeLayout(const PSD3D11InputLayoutDesc *layout,
                                        const PSDxbcShaderInfo *info, const PSPsoKey *key) {
    MTLVertexDescriptor *vd=[MTLVertexDescriptor vertexDescriptor];
    unsigned offsets[15]={0},found=0;
    for (unsigned i=0;i<layout->Count;i++) {
        const PSD3D11InputElement *e=&layout->Elements[i];
        // An unused stream may be outside Metal's available vertex slots.
        // The found mask below still rejects a missing live attribute.
        if (e->InputSlot>=15) continue;
        unsigned offset=e->AlignedByteOffset==0xffffffffu?offsets[e->InputSlot]:e->AlignedByteOffset;
        offsets[e->InputSlot]=offset+elementSize(e->Format);
        for (unsigned j=0;j<info->vs_input_count;j++) {
            const PSDxbcInputAttr *attr=&info->vs_inputs[j];
            if (e->SemanticIndex!=attr->semantic_index || !semanticEqual(e->SemanticName,attr->name)) continue;
            unsigned fmt=dxgiToVertexFormat(e->Format);
            if (!fmt || attr->reg>=31 || !key->strides[e->InputSlot]) return nil;
            unsigned b=16+e->InputSlot;
            vd.attributes[attr->reg].format=fmt;
            vd.attributes[attr->reg].offset=offset;
            vd.attributes[attr->reg].bufferIndex=b;
            vd.layouts[b].stride=key->strides[e->InputSlot];
            vd.layouts[b].stepFunction=e->InputSlotClass?2:1;
            vd.layouts[b].stepRate=e->InstanceDataStepRate?e->InstanceDataStepRate:1;
            found|=1u<<j;
        }
    }
    return found==((1u<<info->vs_input_count)-1)?vd:nil;
}
static void applyBlend(MTLRenderPipelineColorAttachmentDescriptor *a,const PSD3D11RTBlendDesc *d) {
    unsigned m=d->RenderTargetWriteMask;
    a.writeMask=((m&1)<<3)|((m&2)<<1)|((m&4)>>1)|((m&8)>>3);
    a.blendingEnabled=d->BlendEnable!=0;
    if (!d->BlendEnable) return;
    a.sourceRGBBlendFactor=PSMetalBlendFactor(d->SrcBlend,0);
    a.destinationRGBBlendFactor=PSMetalBlendFactor(d->DestBlend,0);
    a.sourceAlphaBlendFactor=PSMetalBlendFactor(d->SrcBlendAlpha,1);
    a.destinationAlphaBlendFactor=PSMetalBlendFactor(d->DestBlendAlpha,1);
    a.rgbBlendOperation=d->BlendOp?d->BlendOp-1:0;
    a.alphaBlendOperation=d->BlendOpAlpha?d->BlendOpAlpha-1:0;
}
static void resolveShader(PSMetalD3D11 *self, PSMetalD3D11Slot *slot, PSHandleId hid) {
    PSShaderJob *job = slot->shader;
    if (![job isFinished]) {
        double start = CACurrentMediaTime();
        [job waitUntilFinished];
        double elapsed = CACurrentMediaTime() - start;
        self->_work.shaders += elapsed;
        uint64_t us = (uint64_t)(elapsed * 1000000.0);
        @synchronized(self) {
            ++self->_shaderWaits;
            self->_shaderWaitUS += us;
            if (us > self->_shaderMaxUS) self->_shaderMaxUS = us;
        }
    }
    slot->function = job->result;
    slot->shader = nil;
    if (!slot->function && ![job isCancelled]) {
        ++self->_rt.stats.shader_errors;
        setFailure(self, [NSString stringWithFormat:@"Shader %u (%@) failed • %@",
            hid, job->entry, (id)job->failure ?: @"missing entry point"]);
    }
}

static id<MTLRenderPipelineState> getOrBuildPso(PSMetalD3D11 *self, const PSD3D11PipelineState *st) {
    PSMetalD3D11Slot *vs = slotOf(self, st->vs);
    PSMetalD3D11Slot *ps = slotOf(self, st->ps);
    // Promote BOTH stages before waiting. A scene can register hundreds of
    // variants, but only the ones in this draw can block its first pipeline.
    if ((vs && vs->shader) || (ps && ps->shader)) {
        if (vs && vs->shader && ![vs->shader isFinished]) vs->shader.queuePriority = NSOperationQueuePriorityVeryHigh;
        if (ps && ps->shader && ![ps->shader isFinished]) ps->shader.queuePriority = NSOperationQueuePriorityVeryHigh;
        if (vs && vs->shader) resolveShader(self, vs, st->vs);
        if (ps && ps->shader) resolveShader(self, ps, st->ps);
    }
    if (!vs || !vs->function) { ++self->_drawFailures.vertex; return nil; }
    if (st->ps && (!ps || !ps->function)) { ++self->_drawFailures.fragment; return nil; }
    if (!ps && !st->dsv) { ++self->_drawFailures.noOutput; return nil; }

    PSPsoKey key = {0};
    const PSDxbcShaderInfo *info=&vs->input.reflection;
    PSMetalD3D11Slot *il=info->vs_input_count ? slotOf(self,st->input_layout) : nil;
    if (il) PSPsoSetInputs(&key, st->input_layout, il->inputSlots, st->vb_stride);
    key.vs = st->vs;
    key.ps = st->ps;
    key.blend = st->blend_state;
    for (uint32_t i = 0; i < PS_D3D11_MAX_RTV && i < st->rtv_count; ++i) {
        PSMetalD3D11Slot *rv = slotOf(self, st->rtv[i]);
        key.rtv_fmt[i] = rv ? rv->pixelFormat : 0;
    }
    PSMetalD3D11Slot *dv = slotOf(self, st->dsv);
    key.dsv_fmt = dv ? dv->pixelFormat : 0;

    unsigned cached = PSPsoFind(&self->_pipelines, &key);
    if (cached) return self->_psoCache[cached];

    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = vs->function;
    pd.fragmentFunction = ps?ps->function:nil;
    if (info->vs_input_count) {
        MTLVertexDescriptor *vd=il?makeLayout(&il->input.layout,info,&key):nil;
        if (!vd) {
            ++self->_drawFailures.pipeline;
            setFailure(self, [NSString stringWithFormat:@"Layout %u incompatible with VS %u", st->input_layout, st->vs]);
            return nil;
        }
        pd.vertexDescriptor=vd;
    }
    PSMetalD3D11Slot *blend=slotOf(self,st->blend_state);
    if (blend) pd.alphaToCoverageEnabled=blend->blendDesc.AlphaToCoverageEnable!=0;
    for (unsigned i=0;i<PS_D3D11_MAX_RTV;i++) {
        if (!key.rtv_fmt[i]) continue;
        pd.colorAttachments[i].pixelFormat=key.rtv_fmt[i];
        if (blend) applyBlend(pd.colorAttachments[i],&blend->blendDesc.RenderTarget[blend->blendDesc.IndependentBlendEnable?i:0]);
    }
    if (key.dsv_fmt) {
        pd.depthAttachmentPixelFormat = key.dsv_fmt;
        if (key.dsv_fmt == MTLPixelFormatDepth32Float_Stencil8)
            pd.stencilAttachmentPixelFormat = key.dsv_fmt;
    }
    NSError *err = nil;
    double start = CACurrentMediaTime();
    id<MTLRenderPipelineState> pso = [self->_device newRenderPipelineStateWithDescriptor:pd error:&err];
    self->_work.pipelines += CACurrentMediaTime() - start;
    if (!pso)
        setFailure(self, [NSString stringWithFormat:@"Pipeline VS %u PS %u • %@", st->vs, st->ps, err]);
    if (pso) {
        ++self->_work.builds;
        if (self->_pipelines.count == PS_PSO_CACHE_MAX) ++self->_work.evictions;
        unsigned index = PSPsoInsert(&self->_pipelines, &key);
        self->_psoCache[index] = pso;
    } else ++self->_drawFailures.pipeline;
    return pso;
}

static void rejectedDraw(PSMetalD3D11 *self, const PSD3D11PipelineState *st) {
    PSD3D11RecordError(&self->_rt);
    @synchronized(self) {
        if (!self->_firstRejected) {
            self->_firstRejected=[NSString stringWithFormat:
                @"First rejected draw at frame %u • VS %u PS %u layout %u topology %u RTV0 %u DSV %u",
                self->_scheduled,st->vs,st->ps,st->input_layout,st->topology,st->rtv[0],st->dsv];
        }
    }
}

static void bkDraw(void *u, const PSD3D11PipelineState *st, const PSD3D11DrawArgs *args) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) return;
    ++self->_work.draws;
    if (st->topology<1 || st->topology>5) {
        ++self->_drawFailures.topology;
        rejectedDraw(self, st);
        return;
    }
    id<MTLRenderPipelineState> pso = getOrBuildPso(self, st);
    if (!pso) {
        if (!__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) rejectedDraw(self, st);
        return;
    }
    NSUInteger primitive=st->topology-1;

    PSMetalTargets targets = PSMetalDrawTargets(st);
    if (self->_render && PSMetalSameTargets(&self->_targets, &targets)) {
        ++self->_mergedDraws;
    } else {
        endPass(self);
        if (!PSMetalCanFold(&self->_clears, &targets)) drainClears(self);
        beginPass(self, &targets, &self->_clears);
        if (!self->_render) { ++self->_drawFailures.encoder; rejectedDraw(self, st); return; }
        self->_foldedClears += self->_clears.count + (self->_clears.dsv != 0);
        self->_clears = (PSMetalClears){0};
    }
    id<MTLRenderCommandEncoderPSD3D11> enc = self->_render;
    PSEncoderBindings *bindings = &self->_bindings;
    uintptr_t psoPtr = (uintptr_t)(__bridge void *)pso;
    if (bindings->pso != psoPtr) {
        bindings->pso = psoPtr;
        [enc setRenderPipelineState:pso];
    } else {
        ++bindings->skipped;
    }

    // Every draw must also restore defaults when a D3D state becomes NULL.
    PSMetalD3D11Slot *ds = slotOf(self, st->ds_state);
    if (st->dsv) {
        unsigned flags = PSD3D11GetDSVFlags(&self->_rt, st->dsv);
        if (ds && !ds->dsState[flags]) {
            const PSD3D11DepthStencilDesc *dsDesc = PSD3D11GetDSDesc(&self->_rt, st->ds_state);
            if (dsDesc) ds->dsState[flags] = makeDepthState(self, *dsDesc, flags);
        }
        id<MTLDepthStencilState> depth = ds ? ds->dsState[flags] : self->_defaultDepth[flags & 1u];
        if (!depth) { ++self->_drawFailures.depth; rejectedDraw(self, st); return; }
        uintptr_t depthPtr = (uintptr_t)(__bridge void *)depth;
        if (bindings->depth != depthPtr) {
            bindings->depth = depthPtr;
            [enc setDepthStencilState:depth];
        } else {
            ++bindings->skipped;
        }
    }
    if (!bindings->hasStencil || bindings->stencilRef != st->stencil_ref) {
        bindings->hasStencil = 1;
        bindings->stencilRef = st->stencil_ref;
        [enc setStencilReferenceValue:st->stencil_ref];
    } else {
        ++bindings->skipped;
    }
    if (!bindings->hasBlend ||
        __builtin_memcmp(bindings->blendFactor, st->blend_factor, sizeof bindings->blendFactor) != 0) {
        bindings->hasBlend = 1;
        __builtin_memcpy(bindings->blendFactor, st->blend_factor, sizeof bindings->blendFactor);
        [enc setBlendColorRed:st->blend_factor[0] green:st->blend_factor[1]
                         blue:st->blend_factor[2] alpha:st->blend_factor[3]];
    } else {
        ++bindings->skipped;
    }
    PSMetalD3D11Slot *rs = slotOf(self, st->rs_state);
    PSD3D11RasterizerDesc raster = rs ? rs->rsDesc :
        (PSD3D11RasterizerDesc){.FillMode=3, .CullMode=3, .DepthClipEnable=1};
    uint64_t rsStamp = rs ? rs->bindingStamp : 1u;
    if (bindings->rsStamp != rsStamp) {
        bindings->rsStamp = rsStamp;
        [enc setCullMode:raster.CullMode == 2 ? MTLCullModeFront :
                         raster.CullMode == 3 ? MTLCullModeBack : MTLCullModeNone];
        [enc setFrontFacingWinding:raster.FrontCounterClockwise ? MTLWindingCounterClockwise : MTLWindingClockwise];
        [enc setTriangleFillMode:raster.FillMode == 2 ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
        [enc setDepthBias:(float)raster.DepthBias slopeScale:raster.SlopeScaledDepthBias clamp:raster.DepthBiasClamp];
        [enc setDepthClipMode:raster.DepthClipEnable ? MTLDepthClipModeClip : MTLDepthClipModeClamp];
    } else {
        bindings->skipped += 5;
    }

    MTLViewport vp = {0, 0, self->_passWidth, self->_passHeight, 0, 1};
    if (st->vp_count) {
        vp = (MTLViewport){st->vp[0].TopLeftX, st->vp[0].TopLeftY, st->vp[0].Width, st->vp[0].Height,
                           st->vp[0].MinDepth, st->vp[0].MaxDepth};
    }
    // Scholar has already applied the layer's anchor to its transform
    // and clip. Preserve the resulting viewport and scissor together.
    double vpArr[6] = {vp.originX, vp.originY, vp.width, vp.height, vp.znear, vp.zfar};
    if (!bindings->hasVp || __builtin_memcmp(bindings->vp, vpArr, sizeof vpArr) != 0) {
        bindings->hasVp = 1;
        __builtin_memcpy(bindings->vp, vpArr, sizeof vpArr);
        [enc setViewport:vp];
    } else {
        ++bindings->skipped;
    }
    MTLScissorRect scissor = {0, 0, self->_passWidth, self->_passHeight};
    if (raster.ScissorEnable) {
        if (!st->scissor_count) return;
        int x=st->scissor[0].left, y=st->scissor[0].top;
        int r=st->scissor[0].right, bottom=st->scissor[0].bottom;
        if (x<0) x=0;
        if (y<0) y=0;
        if (r>(int)self->_passWidth) r=(int)self->_passWidth;
        if (bottom>(int)self->_passHeight) bottom=(int)self->_passHeight;
        if (x>=r || y>=bottom) return;
        scissor = (MTLScissorRect){x,y,r-x,bottom-y};
    }
    uint64_t scArr[4] = {scissor.x, scissor.y, scissor.width, scissor.height};
    if (!bindings->hasScissor || __builtin_memcmp(bindings->scissor, scArr, sizeof scArr) != 0) {
        bindings->hasScissor = 1;
        __builtin_memcpy(bindings->scissor, scArr, sizeof scArr);
        [enc setScissorRect:scissor];
    } else {
        ++bindings->skipped;
    }

    // Metal keeps bindings on the encoder. Track the storage generation, not
    // just the D3D handle, so DISCARD, updates and handle recycling rebind.
    const PSDxbcShaderInfo *vs = &self->_slots[st->vs]->input.reflection;
    const PSDxbcShaderInfo *ps = st->ps ? &self->_slots[st->ps]->input.reflection : NULL;
    for (unsigned i = 0; i < PS_D3D11_MAX_CB; i++) {
        if (vs->cb_mask & (1u<<i)) {
            PSMetalD3D11Slot *vc = slotOf(self, st->vs_cb[i]);
            if (PSBindChanged(bindings, &bindings->cb[0][i], vc ? vc->bindingStamp : 1)) {
                if (vc && vc->constantBytes)
                    [enc setVertexBytes:vc->constantBytes length:vc->byteWidth atIndex:i];
                else [enc setVertexBuffer:vc ? vc->buffer : self->_zeroConstants offset:0 atIndex:i];
            }
        }
        if (ps && (ps->cb_mask & (1u<<i))) {
            PSMetalD3D11Slot *pc = slotOf(self, st->ps_cb[i]);
            if (PSBindChanged(bindings, &bindings->cb[1][i], pc ? pc->bindingStamp : 1)) {
                if (pc && pc->constantBytes)
                    [enc setFragmentBytes:pc->constantBytes length:pc->byteWidth atIndex:i];
                else [enc setFragmentBuffer:pc ? pc->buffer : self->_zeroConstants offset:0 atIndex:i];
            }
        }
    }
    for (unsigned i = 0; i < 15; i++) {
        PSMetalD3D11Slot *vb = slotOf(self, st->vb[i]);
        if (vb && vb->buffer) {
            if (PSVertexBindChanged(bindings, i, vb->bindingStamp, st->vb_offset[i]))
                [enc setVertexBuffer:vb->buffer offset:st->vb_offset[i] atIndex:16u+i];
        } else if (bindings->vb[i]) {
            bindings->vb[i] = 0;
            [enc setVertexBuffer:nil offset:0 atIndex:16u+i];
        }
    }
    for (unsigned i = 0; i < PS_D3D11_MAX_SRV; i++) {
        if (vs->srv_mask & (1u<<i)) {
            PSMetalD3D11Slot *vt = slotOf(self, st->vs_srv[i]);
            if (PSBindChanged(bindings, &bindings->textures[0][i], vt ? vt->bindingStamp : 1))
                [enc setVertexTexture:vt ? vt->texture : nil atIndex:i];
        }
        if (ps && (ps->srv_mask & (1u<<i))) {
            PSMetalD3D11Slot *pt = slotOf(self, st->ps_srv[i]);
            if (PSBindChanged(bindings, &bindings->textures[1][i], pt ? pt->bindingStamp : 1))
                [enc setFragmentTexture:pt ? pt->texture : nil atIndex:i];
        }
    }
    if (st->ps_srv[0] && st->ps_srv[1]) {
        PSMetalD3D11Slot *lut = slotOf(self, st->ps_srv[1]);
        if (lut && lut->texture && ((id<MTLTexturePSD3D11>)lut->texture).textureType == MTLTextureType1DArray) {
            self->_lastSceneTex = st->ps_srv[0];
        }
    }
    for (uint32_t i = 0; i < PS_D3D11_MAX_SAMPLER; ++i) {
        if (vs->sampler_mask & (1u<<i)) {
            PSMetalD3D11Slot *vsmp = slotOf(self, st->vs_sampler[i]);
            if (PSBindChanged(bindings, &bindings->samplers[0][i], vsmp ? vsmp->bindingStamp : 1))
                [enc setVertexSamplerState:vsmp ? vsmp->sampler : self->_defaultSampler atIndex:i];
        }
        if (ps && (ps->sampler_mask & (1u<<i))) {
            PSMetalD3D11Slot *psmp = slotOf(self, st->ps_sampler[i]);
            if (PSBindChanged(bindings, &bindings->samplers[1][i], psmp ? psmp->bindingStamp : 1))
                [enc setFragmentSamplerState:psmp ? psmp->sampler : self->_defaultSampler atIndex:i];
        }
    }

    if (args->indexed) {
        PSMetalD3D11Slot *ib = slotOf(self, st->ib);
        if (ib && ib->buffer) {
            NSUInteger idxType = (st->ib_format == PS_FMT_R32_UINT) ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
            NSUInteger elemSz = (idxType == MTLIndexTypeUInt32) ? 4u : 2u;
            [enc drawIndexedPrimitives:primitive indexCount:args->count indexType:idxType
                           indexBuffer:ib->buffer indexBufferOffset:st->ib_offset + (NSUInteger)args->start * elemSz
                         instanceCount:args->instance_count baseVertex:args->base_vertex baseInstance:args->start_instance];
        }
    } else {
        [enc drawPrimitives:primitive vertexStart:args->start vertexCount:args->count
              instanceCount:args->instance_count baseInstance:args->start_instance];
    }
}

static int uploadMovie(void *context, const uint8_t *planes[3], const int strides[3]) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)context;
    if (!self->_movieScreen) return 0;
    // Use fresh textures per decoded frame. A previous present may still be
    // sampling the old planes. Metal retains them until that submission retires.
    for (unsigned i = 0; i < 3; ++i) {
        MTLTextureDescriptor *td = [MTLTextureDescriptor new];
        td.textureType = MTLTextureType2D;
        td.pixelFormat = MTLPixelFormatR8Unorm;
        td.width = PS_MOVIE_W >> !!i;
        td.height = PS_MOVIE_H >> !!i;
        td.storageMode = MTLStorageModeShared;
        td.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> tex = [self->_device newTextureWithDescriptor:td];
        if (!tex) return 0;
        MTLRegion region = {{0,0,0}, {td.width, td.height, 1}};
        [(id<MTLTexturePSD3D11>)tex replaceRegion:region mipmapLevel:0 slice:0
                                        withBytes:planes[i] bytesPerRow:strides[i] bytesPerImage:0];
        self->_moviePlanes[i] = tex;
    }
    return 1;
}

static int bkPresent(void *u, PSHandleId sc_id, PSHandleId backbuf_id, uint32_t sync_interval, uint32_t flags) {
    (void)sc_id; (void)sync_interval; (void)flags;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    endPass(self);
    drainClears(self);
    self->_work.scene = self->_rt.stats.occlusion_ended != self->_lastOcclusion;
    self->_lastOcclusion = self->_rt.stats.occlusion_ended;
    // Park the game thread before requesting another drawable. Never hold the
    // scene lock while the layer is waiting for one.
    if (!lockForSubmission(self)) return 1;
    [self->_submission unlock];
    self->_lastPresentTex = backbuf_id;
    @autoreleasepool {
        double request=CACurrentMediaTime();
        id<CAMetalDrawable> drawable=[self->_output nextDrawable];
        double acquired=CACurrentMediaTime();
        PSMetalD3D11Slot *bb=slotOf(self,backbuf_id);
        unsigned bw=0, bh=0, dw=0, dh=0;
        if (drawable && bb && bb->texture && self->_screen) {
            bw=(unsigned)bb->texture.width;
            bh=(unsigned)bb->texture.height;
            dw=(unsigned)drawable.texture.width;
            dh=(unsigned)drawable.texture.height;
            BOOL movie = PSMoviePresent(uploadMovie, u) && self->_moviePlanes[0];
            MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture=drawable.texture;
            pass.colorAttachments[0].loadAction=movie ? MTLLoadActionClear : MTLLoadActionDontCare;
            if (movie) pass.colorAttachments[0].clearColor=(MTLClearColor){0,0,0,1};
            pass.colorAttachments[0].storeAction=MTLStoreActionStore;
            id<MTLCommandBuffer> cb=batch(self);
            id<MTLRenderCommandEncoderPSD3D11> enc=(id<MTLRenderCommandEncoderPSD3D11>)[cb renderCommandEncoderWithDescriptor:pass];
            if (movie) {
                // The original movie is always 16:9, including in Wide mode.
                double scale=__builtin_fmin((double)dw/PS_MOVIE_W,(double)dh/PS_MOVIE_H);
                double w=PS_MOVIE_W*scale, h=PS_MOVIE_H*scale;
                [enc setViewport:(MTLViewport){(dw-w)*0.5,(dh-h)*0.5,w,h,0,1}];
                [enc setRenderPipelineState:self->_movieScreen];
                for (unsigned i=0; i<3; i++) [enc setFragmentTexture:self->_moviePlanes[i] atIndex:i];
            } else {
                if (self->_moviePlanes[0]) for (unsigned i=0; i<3; i++) self->_moviePlanes[i]=nil;
                [enc setRenderPipelineState:self->_screen];
                [enc setFragmentTexture:bb->texture atIndex:0];
            }
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
            [drawable addPresentedHandler:^(id<MTLDrawable> frame) {
                double shown=frame.presentedTime;
                if (shown>0) {
                    __atomic_add_fetch(&self->_displayed,1,__ATOMIC_RELAXED);
                    @synchronized(self) { PSTimingTick(&self->_timing.displayed,shown); }
                }
            }];
            ++self->_scheduled;
            [cb presentDrawable:drawable];
        } else ++self->_missed;
        finishBatch(self,0);
        double submitted=CACurrentMediaTime();
        @synchronized(self) {
            PSTimingAdd(&self->_timing.drawable,acquired-request);
            self->_work.drawable += acquired - request;
            if (drawable && bb && bb->texture && self->_screen) {
                self->_backWidth = bw; self->_backHeight = bh;
                self->_drawableWidth = dw; self->_drawableHeight = dh;
                PSD3D11Stats *stats = &self->_rt.stats;
                self->_work.d3d = stats->dispatch_seconds;
                if (stats->dispatch_started > 0) {
                    self->_work.d3d += submitted - stats->dispatch_started;
                    stats->dispatch_started = submitted;
                }
                stats->dispatch_seconds = 0;
#ifdef PS_AOT
                PSRecompPerfStats cur;
                uint64_t threadNs = PSAOTSamplePerf(&cur);
                if (self->_hasPrevPerf) {
                    const PSRecompPerfStats *prev = &self->_prevPerf;
                    self->_work.cpuWait = (cur.main_wait_ns - prev->main_wait_ns) * 1e-9;
                    self->_work.cpuCs = (cur.main_cs_ns - prev->main_cs_ns) * 1e-9;
                    self->_work.cpuIo = (cur.io_ns - prev->io_ns) * 1e-9;
                    self->_work.mainIo = (cur.main_io_ns - prev->main_io_ns) * 1e-9;
                    self->_work.cpuFmod = (cur.fmod_ns - prev->fmod_ns) * 1e-9;
                    self->_work.d3dLock = (cur.main_d3d_wait_ns - prev->main_d3d_wait_ns) * 1e-9;
                    self->_work.reads = (unsigned)(cur.io_reads - prev->io_reads);
                    self->_work.writes = (unsigned)(cur.io_writes - prev->io_writes);
                    self->_work.readBytes = cur.read_bytes - prev->read_bytes;
                    self->_work.archiveBytes = cur.archive_bytes - prev->archive_bytes;
                    self->_work.archive = (cur.archive_ns - prev->archive_ns) * 1e-9;
                    if (cur.focus_tid == prev->focus_tid && self->_prevThreadNs && threadNs >= self->_prevThreadNs)
                        self->_work.cpuThread = (threadNs - self->_prevThreadNs) * 1e-9;
                }
                self->_prevPerf = cur;
                self->_prevThreadNs = threadNs;
                self->_hasPrevPerf = 1;
#endif
                PSTimingSubmit(&self->_timing, submitted, self->_work);
                self->_work = (PSFrameCost){0};
            }
        }
    }
    return 1;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device width:(uint32_t)width height:(uint32_t)height {
    self = [super init];
    if (!self || !device) return nil;
    _device = device;
    _submission = [NSCondition new];
    _queue = [device newCommandQueue];
    _bindingSerial = 1;
    if (!_queue) return nil;
    _functions = [NSCache new];
    _functions.countLimit = 2048;
    _compiler = [NSOperationQueue new];
    _compiler.maxConcurrentOperationCount = 3;
    // Keep pipeline reuse session-local. Leave the old monolithic archive
    // on disk without loading it into the launcher's startup working set.
    PSD3D11DepthStencilDesc depth = {.DepthEnable=1, .DepthWriteMask=1, .DepthFunc=2}; // LESS
    _defaultDepth[0] = makeDepthState(self, depth, 0);
    _defaultDepth[1] = makeDepthState(self, depth, PS_D3D_DSV_READ_ONLY_DEPTH);
    if (!_defaultDepth[0] || !_defaultDepth[1]) return nil;
    // D3D's NULL sampler is linear/clamp, and an unbound constant buffer
    // reads zero across all 4096 float4 registers.
    MTLSamplerDescriptor *sampler = [MTLSamplerDescriptor new];
    sampler.minFilter = sampler.magFilter = MTLSamplerMinMagFilterLinear;
    sampler.mipFilter = MTLSamplerMipFilterLinear;
    sampler.sAddressMode = sampler.tAddressMode = sampler.rAddressMode = MTLSamplerAddressModeClampToEdge;
    _defaultSampler = [(id<MTLDevicePSD3D11>)device newSamplerStateWithDescriptor:sampler];
    _zeroConstants = [device newBufferWithLength:65536 options:MTLResourceStorageModeShared];
    if (!_defaultSampler || !_zeroConstants) return nil;
    __builtin_memset(_zeroConstants.contents,0,65536);
    _supportsBC = [(id<MTLDevicePSD3D11>)device supportsBCTextureCompression];

    PSD3D11Backend bk = {0};
    bk.user                = (__bridge void *)self;
    bk.create_buffer       = bkCreateBuffer;
    bk.create_tex1d        = bkCreateTex1D;
    bk.create_tex2d        = bkCreateTex2D;
    bk.create_tex3d        = bkCreateTex3D;
    bk.create_view         = bkCreateView;
    bk.create_shader       = bkCreateShader;
    bk.create_input_layout = bkCreateInputLayout;
    bk.create_blend_state  = bkCreateBlendState;
    bk.create_ds_state     = bkCreateDSState;
    bk.create_rs_state     = bkCreateRSState;
    bk.create_sampler      = bkCreateSampler;
    bk.destroy_object      = bkDestroyObject;
    bk.update_subresource  = bkUpdateSubresource;
    bk.map_resource        = bkMapResource;
    bk.unmap_resource      = bkUnmapResource;
    bk.copy_resource       = bkCopyResource;
    bk.copy_subresource    = bkCopySubresource;
    bk.clear_rtv           = bkClearRTV;
    bk.clear_dsv           = bkClearDSV;
    bk.draw                = bkDraw;
    bk.flush               = bkFlush;
    bk.present             = bkPresent;
    PSD3D11Init(&_rt, &bk, width, height);
    _rt.fixed_display = 1;
    return self;
}

- (PSD3D11Runtime *)runtime { return &_rt; }
- (id<MTLTexture>)textureForHandle:(PSHandleId)handle {
    PSMetalD3D11Slot *s = slotOf(self, handle);
    return s ? s->texture : nil;
}
- (id<MTLBuffer>)bufferForHandle:(PSHandleId)handle {
    PSMetalD3D11Slot *s = slotOf(self, handle);
    return s ? s->buffer : nil;
}
- (id<MTLTexture>)lastPresentedTexture { return [self textureForHandle:_lastPresentTex]; }
- (BOOL)supportsBC { return _supportsBC; }
- (uint32_t)cachedPipelineCount { return _pipelines.count; }

- (NSString *)failure {
    @synchronized(self) { return _failure ?: _gpuFailure; }
}
- (unsigned)displayedFrames { return __atomic_load_n(&_displayed,__ATOMIC_RELAXED); }
- (BOOL)hasSubmittedDrawable {
    @synchronized(self) { return _drawableWidth != 0 && _drawableHeight != 0; }
}
- (NSString *)progressSummary {
    // Sample the renderer's published state without taking the guest D3D lock.
    unsigned frame, errors;
    double submitted, displayed;
    @synchronized(self) {
        frame = _timing.frame;
        errors = _gpuErrors;
        submitted = _timing.submitted.previous;
        displayed = _timing.displayed.previous;
    }
    double now = CACurrentMediaTime();
    NSString *thermal;
    switch ([NSProcessInfo processInfo].thermalState) {
        case 0: thermal = @"nominal"; break;
        case 1: thermal = @"fair"; break;
        case 2: thermal = @"serious"; break;
        case 3: thermal = @"critical"; break;
        default: thermal = @"unknown"; break;
    }
    return [NSString stringWithFormat:
        @"submitted %u, displayed %u, age ms %.0f/%.0f, GPU errors %u, Metal %.0f MiB, thermal %@",
        frame, self.displayedFrames, submitted ? (now-submitted)*1000 : -1,
        displayed ? (now-displayed)*1000 : -1, errors, (double)_device.currentAllocatedSize/1048576.0, thermal];
}
- (unsigned)discardReusableBuffers {
    // Only completed command buffers return storage here. Never release a
    // mapped resource or a buffer the current encoder is still referencing.
    @synchronized(self) {
        unsigned bytes = _buffers.bytes;
        for (unsigned i = 1; i <= _buffers.used; ++i) _bufPool[i] = nil;
        _buffers = (PSBufferPool){0};
        return bytes;
    }
}
- (void)setPaused:(BOOL)paused {
    [_submission lock];
    if (__atomic_load_n(&_suspended,__ATOMIC_ACQUIRE) || paused==_paused) {
        [_submission unlock];
        return;
    }
    _paused=paused;
    if (!paused) {
        // Exclude the time spent in the background from the next interval.
        @synchronized(self) {
            _timing.displayed.previous=0;
            _timing.submitted.previous=0;
        }
    }
    id<MTLCommandBuffer> pending=paused ? _lastCommitted : nil;
    if (!paused) [_submission broadcast];
    [_submission unlock];
    // All submissions use one queue. Only the latest commit needs a fence.
    [pending waitUntilScheduled];
}
- (void)suspendOutput {
    [_submission lock];
    __atomic_store_n(&_suspended,1,__ATOMIC_RELEASE);
    _paused=0;
    [_submission broadcast];
    [_submission unlock];
    [_compiler cancelAllOperations];
}
static unsigned samplePeakRGB(id<MTLTexture> tex) {
    if (!tex) return 0;
    id<MTLTexturePSD3D11> t = (id)tex;
    if (t.textureType != MTLTextureType2D) return 0;
    NSUInteger fmt = t.pixelFormat;
    if (fmt != MTLPixelFormatRGBA8Unorm && fmt != MTLPixelFormatRGBA8Unorm_sRGB &&
        fmt != MTLPixelFormatBGRA8Unorm && fmt != MTLPixelFormatBGRA8Unorm_sRGB) return 0;
    NSUInteger w = t.width, h = t.height;
    if (!w || !h || w > 8192) return 0;
    NSMutableData *rowBuf = [NSMutableData dataWithLength:w * 4];
    uint8_t *rowBytes = (uint8_t *)rowBuf.mutableBytes;
    if (!rowBytes) return 0;
    unsigned peak = 0;
    unsigned cols = 32, rows = 18;
    for (unsigned ry = 0; ry < rows; ++ry) {
        NSUInteger y = (ry * h + h / 2) / rows;
        if (y >= h) y = h - 1;
        MTLRegion r = {{0, y, 0}, {w, 1, 1}};
        [t getBytes:rowBytes bytesPerRow:w * 4 fromRegion:r mipmapLevel:0];
        for (unsigned rx = 0; rx < cols; ++rx) {
            NSUInteger x = (rx * w + w / 2) / cols;
            if (x >= w) x = w - 1;
            const uint8_t *px = rowBytes + x * 4;
            for (unsigned c = 0; c < 3; ++c) if (px[c] > peak) peak = px[c];
        }
    }
    return peak;
}
- (void)finishRendering {
    // All guest workers have exited. Don't submit another command buffer
    // or encode pending clears for a surface that is going away.
    BOOL stopped = __atomic_load_n(&_suspended,__ATOMIC_ACQUIRE);
    [self suspendOutput];
    _bytesBeforeDrain = _device.currentAllocatedSize;
    _clears = (PSMetalClears){0};
    endPass(self);
    _batch = nil;
    _batchRetire = nil;
    _output = nil;
    [_submission lock];
    id<MTLCommandBuffer> pending = _lastCommitted;
    _lastCommitted = nil;
    [_submission unlock];
#ifdef PS_AOT
    PSAOTLogLine("metal","wait for last submission");
#endif
    [pending waitUntilCompleted];
    pending = nil;
#ifdef PS_AOT
    PSAOTLogLine("metal","drain compiler");
#endif
    [_compiler waitUntilAllOperationsAreFinished];
    if (!stopped) {
        _scenePeak = PSD3D11GetObject(&_rt, _lastSceneTex) ? samplePeakRGB([self textureForHandle:_lastSceneTex]) : 0;
        _outPeak = PSD3D11GetObject(&_rt, _lastPresentTex) ? samplePeakRGB([self textureForHandle:_lastPresentTex]) : 0;
        _sampledRGB = 1;
    }
#ifdef PS_AOT
    PSAOTLogLine("metal","release resources");
#endif
    // Preserve CPU counters and handle metadata for launchDetails. Drop
    // GPU ownership on the game thread before building the UI report.
    @autoreleasepool {
        [self discardReusableBuffers];
        _functions = nil;
        for (unsigned i = 1; i <= _pipelines.used; ++i) _psoCache[i] = nil;
        for (unsigned i = 1; i < _rt.next_unused; ++i) _slots[i] = nil;
        _screen = nil;
        _movieScreen = nil;
        for (unsigned i = 0; i < 3; ++i) _moviePlanes[i] = nil;
        _defaultDepth[0] = nil;
        _defaultDepth[1] = nil;
        _defaultSampler = nil;
        _zeroConstants = nil;
    }
#ifdef PS_AOT
    PSAOTLogLine("metal",[NSString stringWithFormat:@"drained %.1f -> %.1f MiB, session cache only",
        (double)_bytesBeforeDrain/1048576.0,(double)_device.currentAllocatedSize/1048576.0].UTF8String);
#endif
}
- (NSString *)timingReport {
    PSFrameTiming snapshot;
    unsigned bw, bh, dw, dh, shaderWaits;
    uint64_t shaderUS, shaderMaxUS;
    @synchronized(self) {
        snapshot=_timing;
        shaderWaits = _shaderWaits;
        shaderUS = _shaderWaitUS;
        shaderMaxUS = _shaderMaxUS;
        bw=_backWidth; bh=_backHeight; dw=_drawableWidth; dh=_drawableHeight;
    }
    PSTimingSummary display=PSTimingSummarize(&snapshot.displayed);
    PSTimingSummary submit=PSTimingSummarize(&snapshot.submitted);
    PSTimingSummary drawable=PSTimingSummarize(&snapshot.drawable);
    PSTimingSummary gpu=PSTimingSummarize(&snapshot.gpuBatch);
    PSFrameCost worst=PSTimingWorst(&snapshot);
    double d3d=0, pipelines=0, waits=0;
    unsigned builds=0, evictions=0, reuses=0, allocations=0;
    for (unsigned i=0; i<snapshot.submitted.count; ++i) {
        const PSFrameCost *f=&snapshot.costs[i];
        d3d+=f->d3d;
        pipelines+=f->pipelines;
        waits+=f->waits;
        builds+=f->builds;
        evictions+=f->evictions;
        reuses+=f->reuses;
        allocations+=f->allocations;
    }
    double meanMS=snapshot.submitted.count ? 1000.0/snapshot.submitted.count : 0;
    NSMutableString *report = [NSMutableString stringWithCapacity:2048];
    [report appendFormat:@"Resolution • requested %ux%u, backbuffer %ux%u, drawable %ux%u\n",
        _rt.display_width, _rt.display_height, bw, bh, dw, dh];
#ifdef PS_AOT
    if (PSUIWide(_rt.display_width, _rt.display_height)) {
        PSUILayoutStats layout = PSRecompUILayoutStats();
        [report appendFormat:@"Wide UI • native transforms centered %u, left %u, right %u, full width %u\n",
            layout.centered, layout.left, layout.right, layout.bleed];
    }
#endif
    [report appendFormat:@"Shader first use • %u waits, %.1f ms total, %.1f ms longest\n",
        shaderWaits, shaderUS / 1000.0, shaderMaxUS / 1000.0];
    [report appendFormat:
        @"Frame timing • %u display intervals, %.1f FPS, %u over 25 ms\n"
        "Timing p95/max (ms) • display %.1f/%.1f, submit gap %.1f/%.1f, drawable wait %.1f/%.1f, GPU batch %.1f/%.1f\n"
        "Last %u submit gaps • mean D3D %.2f ms (pipeline %.2f, GPU wait %.2f), %u builds, %u evicted, buffers %u reused / %u new\n"
        "Slowest submit (ms) • %u draws, D3D %.2f, outside D3D ~%.2f (cpu %.2f, wait %.2f, cs %.2f, io %.2f, fmod %.2f), pipelines %.2f (%u builds), shader wait %.2f, buffers %.2f (%u new), GPU wait %.2f (%u fences), drawable %.2f",
        snapshot.displayed.count,display.mean>0 ? 1000.0/display.mean : 0.0,display.over25,
        display.p95,display.max,submit.p95,submit.max,drawable.p95,drawable.max,gpu.p95,gpu.max,
        snapshot.submitted.count,d3d*meanMS,pipelines*meanMS,waits*meanMS,builds,evictions,reuses,allocations,
        worst.draws,worst.d3d*1000,submit.max>worst.d3d*1000 ? submit.max-worst.d3d*1000 : 0,
        worst.cpuThread*1000,worst.cpuWait*1000,worst.cpuCs*1000,worst.cpuIo*1000,worst.cpuFmod*1000,
        worst.pipelines*1000,worst.builds,worst.shaders*1000,worst.buffers*1000,worst.allocations,
        worst.waits*1000,worst.fences,worst.drawable*1000];
    if (snapshot.bursts) {
        [report appendFormat:@"\nHitches • %u bursts >=30 ms, latest first. BDT peak marks the longest gap near archive reads during world rendering.",snapshot.bursts];
        unsigned peakFrame = snapshot.scenePeak.frame;
        for (unsigned i=0; i<=PS_HITCH_HISTORY; ++i) {
            BOOL extra = i == PS_HITCH_HISTORY;
            const PSHitch *h = extra ? &snapshot.scenePeak : &snapshot.hitches[i];
            if (!h->frame || (extra && !peakFrame)) continue;
            const PSFrameCost *p = &h->peak;
            BOOL peak = h->frame == peakFrame;
            if (peak) peakFrame = 0;
            [report appendFormat:
                @"\n%@ #%u %.1f ms • %u draws, CPU %.1f, wait %.1f, CS %.1f, D3D %.1f, lock %.1f, GPU wait %.1f, drawable %.1f, audio %.1f"
                 "\nReads %u (%.2f MiB), writes/flushes %u, I/O main/all %.1f/%.1f ms, BDT %.2f MiB/%.1f ms, prior ~500 ms %.2f MiB/%u tex, new %u tex/%u buf %.1f ms, PSO %u/%.1f ms, shader wait %.1f",
                peak ? @"BDT peak" : @"Hitch",h->frame,h->gap*1000,p->draws,
                p->cpuThread*1000,p->cpuWait*1000,p->cpuCs*1000,p->d3d*1000,p->d3dLock*1000,
                p->waits*1000,p->drawable*1000,p->cpuFmod*1000,
                p->reads,p->readBytes/1048576.0,p->writes,p->mainIo*1000,p->cpuIo*1000,
                p->archiveBytes/1048576.0,p->archive*1000,h->priorBytes/1048576.0,h->priorTextures,
                p->textures,p->newBuffers,p->creation*1000,p->builds,p->pipelines*1000,p->shaders*1000];
        }
    }
    return report;
}
- (NSString *)displayReport {
    NSString *timing=[NSString stringWithFormat:@"%@\nSmall constant writes %u, unchanged %u, occlusion queries %u",
                      [self timingReport],_inlineWrites,_unchangedWrites,_rt.stats.occlusion_ended];
    @synchronized(self) {
        NSString *errors=@"";
        if (_rt.stats.errors) {
            errors=[NSString stringWithFormat:
                @"\nD3D failures • AddRef %u, Release %u, unmap %u, shader %u, missing VS %u, missing PS %u, no PS or depth %u, topology %u, pipeline %u, encoder %u, depth %u%@%@",
                _rt.stats.invalid_addrefs,_rt.stats.invalid_releases,_rt.stats.invalid_unmaps,_rt.stats.shader_errors,
                _drawFailures.vertex,_drawFailures.fragment,_drawFailures.noOutput,_drawFailures.topology,
                _drawFailures.pipeline,_drawFailures.encoder,_drawFailures.depth,_firstRejected ? @"\n" : @"",_firstRejected ?: @""];
        }
        NSString *color = _sampledRGB ? [NSString stringWithFormat:@", peak RGB %u->%u (lut %.2f)",
            _scenePeak, _outPeak, _lutSeen ? (double)_lutMid : -1.0] : @"";
        return [NSString stringWithFormat:@"Metal submitted %u, displayed %u, missed %u, GPU errors %u, D3D errors %u, allocated %.1f MiB%@\n%@\nMetal passes %u, draws sharing a pass %u, folded clears %u, shaders queued %u, cache hits %u\nPipeline hits %u, builds %u, evicted %u, redundant binds skipped %u%@\nD3D objects %u, peak %u, full %u, queries created %u, ended %u, read %u, missing commands %u, missing polls %u",
            _scheduled,__atomic_load_n(&_displayed,__ATOMIC_RELAXED),_missed,_gpuErrors,_rt.stats.errors,
            (double)(_bytesBeforeDrain ?: _device.currentAllocatedSize)/1048576.0,color,
            timing,_renderPasses,_mergedDraws,_foldedClears,_shaderQueued,_shaderHits,
            _pipelines.hits,_pipelines.builds,_pipelines.evictions,_skippedBinds,errors,
            _rt.stats.live_objects,_rt.stats.peak_objects,_rt.stats.allocation_failures,
            _rt.stats.queries_created,_rt.stats.queries_ended,_rt.stats.queries_read,
            _rt.stats.missing_query_commands,_rt.stats.missing_query_polls];
    }
}
- (BOOL)attachOutput:(id<PSDrawableSource>)output {
    NSString *source=@"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 pos [[position]]; float2 uv; };"
    "vertex V screenVS(uint i [[vertex_id]]) { float2 p=float2((i<<1)&2,i&2);"
    "return V{float4(p*float2(2,-2)+float2(-1,1),0,1),p}; }"
    "fragment float4 screenPS(V v [[stage_in]],texture2d<float> t [[texture(0)]]) {"
    "constexpr sampler s(filter::linear,address::clamp_to_edge);return float4(t.sample(s,v.uv).rgb,1); }";
    NSError *error=nil;
    id<MTLLibrary> lib=[_device newLibraryWithSource:source options:nil error:&error];
    MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[lib newFunctionWithName:@"screenVS"];
    pd.fragmentFunction=[lib newFunctionWithName:@"screenPS"];
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    if (lib) _screen=[_device newRenderPipelineStateWithDescriptor:pd error:&error];
    if (!_screen) { setFailure(self, [NSString stringWithFormat:@"Screen pipeline • %@", error]); return 0; }
    // Keep the optional movie shader independent of the normal screen pipeline.
    NSString *movie=@"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 pos [[position]]; float2 uv; };"
    "fragment float4 moviePS(V v [[stage_in]], texture2d<float> luma [[texture(0)]],"
    " texture2d<float> cb [[texture(1)]], texture2d<float> cr [[texture(2)]]) {"
    " constexpr sampler s(filter::linear,address::clamp_to_edge);"
    " float y=(255.0f*luma.sample(s,v.uv).r-16.0f)/219.0f;"
    " float u=(255.0f*cb.sample(s,v.uv).r-128.0f)/224.0f;"
    " float r=(255.0f*cr.sample(s,v.uv).r-128.0f)/224.0f;"
    " return float4(y+1.5748f*r,y-0.187324f*u-0.468124f*r,y+1.8556f*u,1.0f); }";
    id<MTLLibrary> movieLib=[_device newLibraryWithSource:movie options:nil error:&error];
    pd.fragmentFunction=[movieLib newFunctionWithName:@"moviePS"];
    if (pd.fragmentFunction) _movieScreen=[_device newRenderPipelineStateWithDescriptor:pd error:&error];
    if (!output) { setFailure(self, @"Metal drawable layer unavailable."); return 0; }
    // Bound CoreAnimation's drawable queue to 2 (double-buffered) so the CPU cannot
    // race 3 frames ahead of the screen and amplify Dark Souls II's action buffer.
    if ([(id)output respondsToSelector:@selector(setMaximumDrawableCount:)]) {
        [(id)output setMaximumDrawableCount:2];
    }
    _output=output;
    return 1;
}
- (void)shutdown {
    // finishRendering already released the backend. Avoid scanning the
    // pipeline cache once per shader as we close the D3D handle table.
    _rt.backend.destroy_object = NULL;
    PSD3D11Shutdown(&_rt);
    @synchronized(self) {
        _failure = nil;
        _gpuFailure = nil;
        _firstRejected = nil;
    }
    _queue = nil;
    _device = nil;
}
@end
