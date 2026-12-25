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

typedef struct { uint32_t numer, denom; } PSMetalMachTimebase;
extern int mach_timebase_info(PSMetalMachTimebase *info);
typedef struct { uint32_t _os_unfair_lock_opaque; } PSMetalUnfairLock;
extern void os_unfair_lock_lock(PSMetalUnfairLock *lock);
extern void os_unfair_lock_unlock(PSMetalUnfairLock *lock);
extern _Bool os_unfair_lock_trylock(PSMetalUnfairLock *lock);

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
    MTLSamplerAddressModeClampToBorderColor = 5,
    MTLVisibilityResultModeDisabled         = 0,
    MTLVisibilityResultModeCounting         = 2
};

typedef struct { double originX, originY, width, height, znear, zfar; } MTLViewport;
typedef struct { NSUInteger x, y, width, height; } MTLScissorRect;

@interface NSObject (PSD3D11Init)
- (instancetype)init;
- (id)copy;
@end

@interface NSString (PSD3D11Ext)
+ (instancetype)stringWithUTF8String:(const char *)nullTerminatedCString;
- (instancetype)initWithBytes:(const void *)bytes length:(NSUInteger)len encoding:(NSUInteger)encoding;
@end

enum { NSOperationQueuePriorityVeryHigh = 8, MTLPipelineOptionFailOnBinaryArchiveMiss = 4 };
@interface NSOperation : NSObject
@property NSInteger queuePriority;
- (BOOL)isFinished;
- (BOOL)isCancelled;
- (void)waitUntilFinished;
- (void)main;
@end
@interface NSOperationQueue : NSObject
@property NSInteger maxConcurrentOperationCount;
@property NSInteger qualityOfService;
@property(getter=isSuspended) BOOL suspended;
- (void)addOperation:(NSOperation *)op;
- (void)cancelAllOperations;
- (void)waitUntilAllOperationsAreFinished;
@end

@interface MTLBinaryArchiveDescriptor : NSObject
@property(copy) NSURL *url;
@end

@protocol MTLBinaryArchive
- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor error:(NSError **)error;
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error;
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
@property(strong) id<MTLBuffer> visibilityResultBuffer;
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
@property(copy) NSArray *binaryArchives;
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
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl
           sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)sz
               toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)doff
     destinationBytesPerRow:(NSUInteger)bpr destinationBytesPerImage:(NSUInteger)bpi;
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
- (void)setVisibilityResultMode:(NSUInteger)mode offset:(NSUInteger)offset;
- (void)drawPrimitives:(NSUInteger)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)insts baseInstance:(NSUInteger)baseInst;
@end

@protocol MTLDevicePSD3D11 <MTLDevice>
@property(readonly) BOOL supportsBCTextureCompression;
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)desc;
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)desc error:(NSError **)error;
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc
                                                           options:(NSUInteger)options
                                                        reflection:(id *)reflection
                                                             error:(NSError **)error;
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
// Either the background queue or the urgent draw thread claims compilation via
// `claimed`, eliminating queue head-of-line blocking on first-use draws.
@interface PSShaderJob : NSOperation {
@public
    id<MTLDevice> device;
    NSString *source, *entry;
    id<MTLFunction> result;
    NSError *failure;
    int claimed;
    int done;
    NSCondition *ready;
}
@end
static void finishShaderJob(PSShaderJob *job) {
    [job->ready lock];
    __atomic_store_n(&job->done, 1, __ATOMIC_RELEASE);
    [job->ready broadcast];
    [job->ready unlock];
}
static void compileShaderJob(PSShaderJob *job) {
    if (__atomic_exchange_n(&job->claimed, 1, __ATOMIC_ACQ_REL) != 0) return;
    @autoreleasepool {
        NSError *error = nil;
        id<MTLLibrary> lib = [job->device newLibraryWithSource:job->source options:nil error:&error];
        job->result = [lib newFunctionWithName:job->entry];
        if (!job->result) job->failure = error;
        job->source = nil;
        job->device = nil;
    }
    finishShaderJob(job);
}
@implementation PSShaderJob
- (void)main {
    if (![self isCancelled]) {
        compileShaderJob(self);
    } else if (__atomic_exchange_n(&self->claimed, 1, __ATOMIC_ACQ_REL) == 0) {
        source = nil;
        device = nil;
        finishShaderJob(self);
    }
}
@end

enum { PS_SHADER_SLOTS = 4096 };
typedef struct {
    uint64_t h1, h2;
    uint32_t len;
    uint8_t  stage;
} PSShaderKey;

static PSShaderKey hashShaderMsl(const char *msl, size_t len, uint8_t stage) {
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 0x9e3779b97f4a7c15ULL ^ ((uint64_t)stage << 56);
    const uint8_t *p = (const uint8_t *)msl;
    for (size_t i = 0; i < len; ++i) {
        uint64_t b = p[i];
        h1 = (h1 ^ b) * 1099511628211ULL;
        h2 = ((h2 << 7) | (h2 >> 57)) ^ (b * 0xbf58476d1ce4e5b9ULL);
    }
    if (!h1) h1 = 1;
    return (PSShaderKey){h1, h2, (uint32_t)len, stage};
}

@interface PSArchiveOp : NSOperation {
@public
    __unsafe_unretained PSMetalD3D11 *owner;
    MTLRenderPipelineDescriptor *desc;
    BOOL serialize;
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
    NSUInteger                 textureType;
    unsigned                   dsvFlags;
    uint32_t                   dxgiFormat;
    uint32_t                   byteWidth;
    void                      *constantBytes; // aliases this slot's shared buffer
    NSMutableData             *mapData;
    uint32_t                   mapCap;
    uint32_t                   mapSub;
    uint32_t                   mapPitch;
    uint32_t                   mapType;
    BOOL                       isPrivate;
    uint32_t                   visSlot;
    uint64_t                   visBatchSeq;
    uint64_t                   visResult;
    uint8_t                    visState; // 0=idle, 1=active, 2=pending, 3=resolved
    uint8_t                    visDrew;
    uint8_t                    visPolls;
}
@end
@implementation PSMetalD3D11Slot @end

#define PS_BUF_RETIRE_MAX   128u
#define PS_VIS_SLOTS        2048u
#define PS_STAGE_SLAB_BYTES (2u << 20)
#define PS_STAGE_POOL_MAX   8u
#define PS_STAGE_FLUSH_BYTES (16u << 20)
#define PS_STAGE_RETIRE_MAX 16u
@interface PSBufferBatch : NSObject {
@public
    id<MTLBuffer> items[PS_BUF_RETIRE_MAX];
    unsigned sizes[PS_BUF_RETIRE_MAX], count;
    PSBufferBatch *previous;
}
@end
@implementation PSBufferBatch @end

@interface PSStageBatch : NSObject {
@public
    id<MTLBuffer> items[PS_STAGE_RETIRE_MAX];
    unsigned count;
    PSStageBatch *previous;
}
@end
@implementation PSStageBatch @end

typedef struct {
    unsigned vertex, fragment, noOutput, topology, pipeline, encoder, depth;
} PSDrawFailures;

@implementation PSMetalD3D11 {
    PSD3D11Runtime      _rt;
    id<MTLDevice>       _device;
    id<MTLCommandQueue> _queue;
    BOOL                _supportsBC;
    id<MTLCommandBuffer> _batch;
    id<MTLBlitCommandEncoder> _blit;
    id<MTLCommandBuffer> _uploadBatch;
    id<MTLBlitCommandEncoder> _uploadBlit;
    uint32_t _uploadBytes;
    id<MTLBuffer> _stagePool[PS_STAGE_POOL_MAX];
    unsigned _stagePoolCount;
    id<MTLBuffer> _curStage;
    uint32_t _curStageOff;
    id<MTLBuffer> _upStage;
    uint32_t _upStageOff;
    PSStageBatch *_batchStageRetire;
    PSStageBatch *_uploadStageRetire;
    id<MTLRenderCommandEncoderPSD3D11> _render;
    MTLRenderPassDescriptor *_passDesc;
    MTLRenderPassDescriptor *_presentPassDesc;
    unsigned _passColorMask;
    BOOL _passHasDepth, _passHasStencil;
    id<MTLBuffer> _visBuf;
    uint64_t *_visBytes;
    uint32_t _visCursor;
    PSHandleId _activeOcclusion;
    uint64_t _batchSeq;
    uint64_t _completedBatchSeq;
    unsigned _occCulled, _occVisible;
    double _tickToSeconds;
    PSMetalTargets _targets;
    PSMetalClears _clears;
    NSUInteger _passWidth, _passHeight;
    unsigned _lastOcclusion;
    PSEncoderBindings _bindings;
    uint64_t _bindingSerial;
    unsigned _skippedBinds;
    unsigned _inlineWrites, _unchangedWrites;
    PSShaderKey _shaderKeys[PS_SHADER_SLOTS];
    PSShaderJob *_shaderJobs[PS_SHADER_SLOTS];
    NSOperationQueue *_compiler;
    NSURL *_archiveURL;
    id<MTLBinaryArchive> _archive;
    NSArray *_archiveArray;
    NSOperationQueue *_archiveQueue;
    PSMetalUnfairLock _archiveLock;
    PSMetalUnfairLock _poolLock;
    int _archivePending;
    int _archiveHasEntries;
    BOOL _archiveDirty;
    unsigned _shaderWaits;
    uint64_t _shaderWaitUS, _shaderMaxUS;
    BOOL _sampledRGB;
    NSUInteger _bytesBeforeDrain;
    id<MTLDepthStencilState> _defaultDepth[2];
    id<MTLSamplerState> _defaultSampler;
    id<MTLBuffer> _zeroConstants;
    id<MTLTexture> _dummyTex[6]; // 1D, 1DArray, 2D, 2DArray, Cube, 3D
    unsigned _shaderHits, _shaderQueued, _renderPasses, _mergedDraws, _foldedClears;
    NSCondition *_submission;
    id<MTLCommandBuffer> _lastCommitted;
    BOOL _paused;
    unsigned _inFlight;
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
    PSPsoKey            _lastPsoKey;
    id<MTLRenderPipelineState> _lastPso;
    PSHandleId          _lastPresentTex;
    PSHandleId          _lastSceneTex;
    unsigned            _scenePeak;
    unsigned            _outPeak;
    float               _lutMid;
    BOOL                _lutSeen;
}

static id<MTLBuffer> acquireBuffer(PSMetalD3D11 *self, uint32_t byteWidth) {
    if (!byteWidth) byteWidth = 16u;
    os_unfair_lock_lock(&self->_poolLock);
    unsigned i = PSBufferTake(&self->_buffers, byteWidth);
    if (i) {
        id<MTLBuffer> b = self->_bufPool[i];
        self->_bufPool[i] = nil;
        os_unfair_lock_unlock(&self->_poolLock);
        ++self->_work.reuses;
        return b;
    }
    os_unfair_lock_unlock(&self->_poolLock);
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

static void endBlit(PSMetalD3D11 *self) {
    if (!self->_blit) return;
    [self->_blit endEncoding];
    self->_blit = nil;
}

static void pushStageRetire(PSStageBatch *__strong *head, id<MTLBuffer> slab) {
    if (!slab) return;
    PSStageBatch *chunk = *head;
    if (!chunk || chunk->count == PS_STAGE_RETIRE_MAX) {
        chunk = [PSStageBatch new];
        chunk->previous = *head;
        *head = chunk;
    }
    chunk->items[chunk->count++] = slab;
}

static void returnStageBatches(PSMetalD3D11 *self, PSStageBatch *head) {
    if (!head) return;
    os_unfair_lock_lock(&self->_poolLock);
    for (PSStageBatch *chunk = head; chunk; chunk = chunk->previous) {
        for (unsigned i = 0; i < chunk->count; ++i) {
            if (self->_stagePoolCount < PS_STAGE_POOL_MAX) {
                self->_stagePool[self->_stagePoolCount++] = chunk->items[i];
            }
        }
    }
    os_unfair_lock_unlock(&self->_poolLock);
}

static id<MTLBuffer> acquireStageSlab(PSMetalD3D11 *self) {
    os_unfair_lock_lock(&self->_poolLock);
    if (self->_stagePoolCount > 0) {
        id<MTLBuffer> slab = self->_stagePool[--self->_stagePoolCount];
        self->_stagePool[self->_stagePoolCount] = nil;
        os_unfair_lock_unlock(&self->_poolLock);
        return slab;
    }
    os_unfair_lock_unlock(&self->_poolLock);
    return [self->_device newBufferWithLength:PS_STAGE_SLAB_BYTES options:MTLResourceStorageModeShared];
}

static id<MTLBuffer> allocStageBytes(PSMetalD3D11 *self, uint32_t bytes, BOOL forUpload,
                                     uint32_t *offOut) {
    if (!bytes) return nil;
    uint32_t aligned = (bytes + 15u) & ~15u;
    if (aligned > PS_STAGE_SLAB_BYTES) {
        id<MTLBuffer> oneShot = [self->_device newBufferWithLength:aligned options:MTLResourceStorageModeShared];
        if (!oneShot) return nil;
        *offOut = 0;
        return oneShot;
    }
    if (forUpload) {
        if (!self->_upStage || self->_upStageOff + aligned > PS_STAGE_SLAB_BYTES) {
            pushStageRetire(&self->_uploadStageRetire, self->_upStage);
            self->_upStage = acquireStageSlab(self);
            self->_upStageOff = 0;
            if (!self->_upStage) return nil;
        }
        *offOut = self->_upStageOff;
        self->_upStageOff += aligned;
        return self->_upStage;
    }
    if (!self->_curStage || self->_curStageOff + aligned > PS_STAGE_SLAB_BYTES) {
        pushStageRetire(&self->_batchStageRetire, self->_curStage);
        self->_curStage = acquireStageSlab(self);
        self->_curStageOff = 0;
        if (!self->_curStage) return nil;
    }
    *offOut = self->_curStageOff;
    self->_curStageOff += aligned;
    return self->_curStage;
}

static void commitUploadBatch(PSMetalD3D11 *self) {
    if (self->_uploadBlit) {
        [self->_uploadBlit endEncoding];
        self->_uploadBlit = nil;
    }
    if (self->_upStage) {
        pushStageRetire(&self->_uploadStageRetire, self->_upStage);
        self->_upStage = nil;
        self->_upStageOff = 0;
    }
    id<MTLCommandBuffer> ucb = self->_uploadBatch;
    PSStageBatch *retired = self->_uploadStageRetire;
    self->_uploadBatch = nil;
    self->_uploadStageRetire = nil;
    self->_uploadBytes = 0;
    if (!ucb || __atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) return;
    [ucb addCompletedHandler:^(id<MTLCommandBuffer> finished) {
        if (finished.status == MTLCommandBufferStatusError) {
            @synchronized(self) {
                ++self->_gpuErrors;
                if (!self->_gpuFailure) self->_gpuFailure = [NSString stringWithFormat:@"GPU error • %@", finished.error];
            }
        }
        returnStageBatches(self, retired);
    }];
    if (!lockForSubmission(self)) return;
    @autoreleasepool {
        [ucb commit];
    }
    self->_lastCommitted = ucb;
    [self->_submission unlock];
}

static id<MTLBlitCommandEncoder> uploadBlitEncoder(PSMetalD3D11 *self) {
    if (__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) return nil;
    if (self->_uploadBlit) return self->_uploadBlit;
    if (!self->_uploadBatch) {
        @autoreleasepool { self->_uploadBatch = [self->_queue commandBuffer]; }
    }
    if (!self->_uploadBatch) return nil;
    @autoreleasepool {
        self->_uploadBlit = [(id<MTLCommandBufferPSD3D11>)self->_uploadBatch blitCommandEncoder];
    }
    return self->_uploadBlit;
}

static void drainClears(PSMetalD3D11 *self);

static void commitBatchInternal(PSMetalD3D11 *self, BOOL wait, BOOL releaseFrame) {
    endBlit(self);
    endPass(self);
    if (self->_uploadBatch) commitUploadBatch(self);
    if (self->_curStage) {
        pushStageRetire(&self->_batchStageRetire, self->_curStage);
        self->_curStage = nil;
        self->_curStageOff = 0;
    }
    id<MTLCommandBuffer> cb=self->_batch;
    uint64_t seq = cb ? self->_batchSeq : 0;
    PSBufferBatch *retired=self->_batchRetire;
    PSStageBatch *stageRetired=self->_batchStageRetire;
    self->_batch=nil;
    self->_batchSize=0;
    self->_batchRetire=nil;
    self->_batchStageRetire=nil;
    self->_retiredCount=self->_retiredBytes=0;
    if (__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) {
        if (seq) {
            uint64_t prev = __atomic_load_n(&self->_completedBatchSeq, __ATOMIC_RELAXED);
            while (seq > prev && !__atomic_compare_exchange_n(
                &self->_completedBatchSeq, &prev, seq, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
        }
        if (releaseFrame) {
            [self->_submission lock];
            if (self->_inFlight > 0) --self->_inFlight;
            [self->_submission broadcast];
            [self->_submission unlock];
        }
        return;
    }
    if (!cb && wait) {
        @autoreleasepool { cb = [self->_queue commandBuffer]; }
    }
    if (!cb) {
        if (releaseFrame) {
            [self->_submission lock];
            if (self->_inFlight > 0) --self->_inFlight;
            [self->_submission broadcast];
            [self->_submission unlock];
        }
        return;
    }
    [cb addCompletedHandler:^(id<MTLCommandBuffer> finished) {
        if (seq) {
            uint64_t prev = __atomic_load_n(&self->_completedBatchSeq, __ATOMIC_RELAXED);
            while (seq > prev && !__atomic_compare_exchange_n(
                &self->_completedBatchSeq, &prev, seq, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
        }
        if (releaseFrame) {
            [self->_submission lock];
            if (self->_inFlight > 0) --self->_inFlight;
            [self->_submission broadcast];
            [self->_submission unlock];
        }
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
            os_unfair_lock_lock(&self->_poolLock);
            for (unsigned i = 0; i < chunk->count; ++i) {
                unsigned slot = PSBufferReturn(&self->_buffers, chunk->sizes[i]);
                if (slot) self->_bufPool[slot] = chunk->items[i];
            }
            os_unfair_lock_unlock(&self->_poolLock);
        }
        returnStageBatches(self, stageRetired);
    }];
    if (!lockForSubmission(self)) {
        if (releaseFrame) {
            [self->_submission lock];
            if (self->_inFlight > 0) --self->_inFlight;
            [self->_submission broadcast];
            [self->_submission unlock];
        }
        return;
    }
    @autoreleasepool {
        [cb commit];
    }
    self->_lastCommitted=cb;
    [self->_submission unlock];
    if (wait) {
        double start = CACurrentMediaTime();
        [cb waitUntilCompleted];
        self->_work.waits += CACurrentMediaTime() - start;
        ++self->_work.fences;
    }
}
static void commitBatch(PSMetalD3D11 *self, BOOL wait) {
    commitBatchInternal(self, wait, 0);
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
    if (!self->_batch) {
        @autoreleasepool { self->_batch = [self->_queue commandBuffer]; }
        if (self->_batch) ++self->_batchSeq;
    }
    self->_batchSize++;
    return self->_batch;
}
static id<MTLBlitCommandEncoder> blitEncoder(PSMetalD3D11 *self) {
    endPass(self);
    if (self->_blit) return self->_blit;
    id<MTLCommandBuffer> cb = batch(self);
    if (!cb) return nil;
    @autoreleasepool {
        self->_blit = [(id<MTLCommandBufferPSD3D11>)cb blitCommandEncoder];
    }
    return self->_blit;
}
static inline void *slotPtr(PSMetalD3D11 *self, PSHandleId hid) {
    return (hid && hid < PS_D3D11_MAX_OBJECTS) ? (__bridge void *)self->_slots[hid] : NULL;
}
#define slotOf(self, hid) ((__bridge PSMetalD3D11Slot *)slotPtr((self), (hid)))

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
    BOOL inlineConst = PSInlineConstants(desc) != 0;
    id<MTLBuffer> buf = nil;
    if (!inlineConst && desc->ByteWidth && desc->ByteWidth <= PS_BUF_SINGLE_MAX) {
        buf = acquireBuffer(self, desc->ByteWidth);
        if (buf && init && init->pSysMem)
            __builtin_memcpy([buf contents], init->pSysMem, desc->ByteWidth);
    } else {
        buf = (init && init->pSysMem)
            ? [self->_device newBufferWithBytes:init->pSysMem length:desc->ByteWidth options:MTLResourceStorageModeShared]
            : [self->_device newBufferWithLength:desc->ByteWidth options:MTLResourceStorageModeShared];
    }
    if (!buf) return 0;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->buffer = buf;
    s->byteWidth = desc->ByteWidth;
    if (inlineConst) s->constantBytes = [buf contents];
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

// Only request PixelFormatView when D3D can legally reinterpret the pixel format
// (typeless color formats). Leaving it off for concrete and depth formats lets
// Apple Silicon enable lossless texture and framebuffer compression.
static BOOL needsFormatView(uint32_t fmt, BOOL isDepth) {
    switch (fmt) {
        case PS_FMT_R8G8B8A8_TYPELESS:
        case PS_FMT_BC1_TYPELESS:
        case PS_FMT_BC2_TYPELESS:
        case PS_FMT_BC3_TYPELESS:
            return 1;
        case PS_FMT_R32_TYPELESS:
            return !isDepth;
        default:
            return 0;
    }
}

static PSHandleId resOfView(PSMetalD3D11 *self, PSHandleId view_id) {
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, view_id);
    return (s && s->viewRes) ? s->viewRes : view_id;
}

static BOOL targetsUseRes(PSMetalD3D11 *self, const PSMetalTargets *targets, PSHandleId res_id) {
    if (!res_id) return 0;
    if (targets->dsv && resOfView(self, targets->dsv) == res_id) return 1;
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i)
        if (targets->rtv[i] && resOfView(self, targets->rtv[i]) == res_id) return 1;
    return 0;
}

static BOOL clearsConflictWithRes(PSMetalD3D11 *self, PSHandleId res_id) {
    if (!res_id) return 0;
    const PSMetalClears *c = &self->_clears;
    for (unsigned i = 0; i < c->depthCount; ++i)
        if (resOfView(self, c->depths[i].dsv) == res_id) return 1;
    for (unsigned i = 0; i < c->count; ++i)
        if (resOfView(self, c->colors[i].view) == res_id) return 1;
    return 0;
}

static void drainClearsSubset(PSMetalD3D11 *self, PSMetalClears *clear);

static void drainClearsForRes(PSMetalD3D11 *self, PSHandleId res_id) {
    if (!res_id || !PSMetalHasPendingClears(&self->_clears)) return;
    PSMetalClears *c = &self->_clears;
    PSMetalClears hit = {0};
    unsigned keepD = 0;
    for (unsigned i = 0; i < c->depthCount; ++i) {
        if (resOfView(self, c->depths[i].dsv) == res_id)
            hit.depths[hit.depthCount++] = c->depths[i];
        else
            c->depths[keepD++] = c->depths[i];
    }
    c->depthCount = keepD;
    unsigned keepC = 0;
    for (unsigned i = 0; i < c->count; ++i) {
        if (resOfView(self, c->colors[i].view) == res_id)
            hit.colors[hit.count++] = c->colors[i];
        else
            c->colors[keepC++] = c->colors[i];
    }
    c->count = keepC;
    if (PSMetalHasPendingClears(&hit)) drainClearsSubset(self, &hit);
}

static BOOL extractConflictingClears(PSMetalD3D11 *self, const PSD3D11PipelineState *st,
                                     const PSDxbcShaderInfo *vs, const PSDxbcShaderInfo *ps,
                                     const PSMetalTargets *targets, PSMetalClears *hitOut) {
    *hitOut = (PSMetalClears){0};
    if (!PSMetalHasPendingClears(&self->_clears)) return 0;
    PSHandleId srvRes[PS_D3D11_MAX_SRV * 2];
    unsigned srvN = 0;
    uint32_t vmask = vs->srv_mask;
    while (vmask) {
        unsigned i = (unsigned)__builtin_ctz(vmask);
        vmask &= vmask - 1u;
        if (i < PS_D3D11_MAX_SRV && st->vs_srv[i])
            srvRes[srvN++] = resOfView(self, st->vs_srv[i]);
    }
    uint32_t pmask = ps ? ps->srv_mask : 0u;
    while (pmask) {
        unsigned i = (unsigned)__builtin_ctz(pmask);
        pmask &= pmask - 1u;
        if (i < PS_D3D11_MAX_SRV && st->ps_srv[i])
            srvRes[srvN++] = resOfView(self, st->ps_srv[i]);
    }
    PSMetalClears *c = &self->_clears;
    unsigned keepD = 0;
    for (unsigned i = 0; i < c->depthCount; ++i) {
        PSHandleId v = c->depths[i].dsv;
        PSHandleId r = resOfView(self, v);
        BOOL conflict = (targets && v != targets->dsv && targetsUseRes(self, targets, r));
        for (unsigned s = 0; !conflict && s < srvN; ++s)
            if (srvRes[s] == r) conflict = 1;
        if (conflict) hitOut->depths[hitOut->depthCount++] = c->depths[i];
        else c->depths[keepD++] = c->depths[i];
    }
    c->depthCount = keepD;
    unsigned keepC = 0;
    for (unsigned i = 0; i < c->count; ++i) {
        PSHandleId v = c->colors[i].view;
        PSHandleId r = resOfView(self, v);
        BOOL conflict = (targets && !PSMetalHasColor(targets, v) && targetsUseRes(self, targets, r));
        for (unsigned s = 0; !conflict && s < srvN; ++s)
            if (srvRes[s] == r) conflict = 1;
        if (conflict) hitOut->colors[hitOut->count++] = c->colors[i];
        else c->colors[keepC++] = c->colors[i];
    }
    c->count = keepC;
    return PSMetalHasPendingClears(hitOut);
}

static id<MTLTexture> makeDummyTexture(id<MTLDevice> device, NSUInteger type) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = type;
    td.pixelFormat = MTLPixelFormatRGBA8Unorm;
    td.width = 1;
    td.height = 1;
    td.depth = 1;
    td.mipmapLevelCount = 1;
    td.arrayLength = 1;
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [device newTextureWithDescriptor:td];
    if (!tex) return nil;
    static const uint32_t zero = 0;
    NSUInteger slices = (type == MTLTextureTypeCube) ? 6u : 1u;
    NSUInteger bpr = (type == MTLTextureType1D || type == MTLTextureType1DArray) ? 0u : 4u;
    NSUInteger bpi = (type == MTLTextureType3D) ? 4u : 0u;
    MTLRegion r = {{0, 0, 0}, {1, 1, 1}};
    for (NSUInteger s = 0; s < slices; ++s) {
        [(id<MTLTexturePSD3D11>)tex replaceRegion:r mipmapLevel:0 slice:s
                                        withBytes:&zero bytesPerRow:bpr bytesPerImage:bpi];
    }
    return tex;
}

static id<MTLTexture> dummyForSrv(PSMetalD3D11 *self, const PSDxbcShaderInfo *info,
                                  unsigned slot, uint64_t *stampOut) {
    if ((info->depth_srv_mask | info->ld_srv_mask) & (1u << slot)) {
        *stampOut = 1u;
        return nil;
    }
    unsigned idx = 2u;
    switch (info->srv_dim[slot]) {
        case PS_DXBC_DIM_TEXTURE1D:      idx = 0u; break;
        case PS_DXBC_DIM_TEXTURE1DARRAY: idx = 1u; break;
        case PS_DXBC_DIM_TEXTURE2D:      idx = 2u; break;
        case PS_DXBC_DIM_TEXTURE2DARRAY: idx = 3u; break;
        case PS_DXBC_DIM_TEXTURECUBE:    idx = 4u; break;
        case PS_DXBC_DIM_TEXTURE3D:      idx = 5u; break;
        default: break;
    }
    *stampOut = 2u + idx;
    return self->_dummyTex[idx];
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
    td.usage = d3dBindToMetalUsage(desc->BindFlags) | (needsFormatView(desc->Format, 0) ? 16u : 0u);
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
    s->textureType = td.textureType;
    s->dxgiFormat = desc->Format;
    if (init && init->pSysMem && desc->Width >= 1025 && desc->Format == PS_FMT_R32_FLOAT) {
        self->_lutMid = ((const float *)init[0].pSysMem)[512];
        self->_lutSeen = 1;
    }
    return 1;
}

static int upload2D(id<MTLTexture> tex, unsigned bc, MTLRegion region, unsigned mip, unsigned slice,
                    const void *bytes, unsigned pitch) {
    @autoreleasepool {
        NSMutableData *decoded = nil;
        if (bc) {
            unsigned w = (unsigned)region.size.width, h = (unsigned)region.size.height;
            if (!w || !h || w > 16384 || h > 16384) return 0;
            decoded = [NSMutableData dataWithLength:(NSUInteger)w * h * 4];
            if (!PSDecodeBC(bc, bytes, pitch, w, h, decoded.mutableBytes)) return 0;
            bytes = decoded.mutableBytes;
            pitch = w * 4;
        }
        [(id<MTLTexturePSD3D11>)tex replaceRegion:region mipmapLevel:mip slice:slice
                                     withBytes:bytes bytesPerRow:pitch bytesPerImage:0];
        return 1;
    }
}
static void setFailure(PSMetalD3D11 *self, NSString *msg) {
    if (!msg) return;
    @synchronized(self) {
        if (!self->_failure) self->_failure = msg;
    }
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

static int stageTex2DToBlit(PSMetalD3D11 *self, id<MTLBlitCommandEncoder> enc, id<MTLTexture> tex,
                            uint32_t dxgiFmt, unsigned bc, MTLRegion region, unsigned mip,
                            unsigned slice, const void *bytes, unsigned pitch, BOOL forUpload) {
    unsigned w = (unsigned)region.size.width, h = (unsigned)region.size.height;
    if (!w || !h || w > 16384 || h > 16384) return 0;
    uint32_t bpr = 0, rows = 0;
    if (bc) {
        bpr = w * 4u;
        rows = h;
    } else if (ps_is_bc_format(dxgiFmt)) {
        uint32_t blk = (dxgiFmt <= 72) ? 8u : 16u;
        bpr = ((w + 3u) / 4u) * blk;
        rows = (h + 3u) / 4u;
    } else {
        bpr = w * dxgiBytesPerPixel(dxgiFmt);
        rows = h;
    }
    uint64_t total64 = (uint64_t)bpr * (uint64_t)rows;
    if (!total64 || total64 > (64u << 20)) return 0;
    uint32_t total = (uint32_t)total64;
    uint32_t stageOff = 0;
    id<MTLBuffer> staging = allocStageBytes(self, total, forUpload, &stageOff);
    if (!staging) return 0;
    uint8_t *dst = (uint8_t *)[staging contents] + stageOff;
    if (bc) {
        if (!PSDecodeBC(bc, bytes, pitch, w, h, dst)) return 0;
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
    [enc copyFromBuffer:staging sourceOffset:stageOff sourceBytesPerRow:bpr sourceBytesPerImage:total
             sourceSize:region.size toTexture:tex destinationSlice:slice destinationLevel:mip
      destinationOrigin:region.origin];
    if (forUpload) self->_uploadBytes += total;
    return 1;
}

static int stageTex3DToBlit(PSMetalD3D11 *self, id<MTLBlitCommandEncoder> enc, id<MTLTexture> tex,
                            uint32_t dxgiFmt, MTLRegion region, unsigned mip,
                            const void *bytes, unsigned row_pitch, unsigned depth_pitch, BOOL forUpload) {
    unsigned w = (unsigned)region.size.width;
    unsigned h = (unsigned)region.size.height;
    unsigned d = (unsigned)region.size.depth;
    if (!w || !h || !d || w > 4096 || h > 4096 || d > 4096) return 0;
    uint32_t bpr = 0, rows = 0;
    if (ps_is_bc_format(dxgiFmt)) {
        uint32_t blk = (dxgiFmt <= 72) ? 8u : 16u;
        bpr = ((w + 3u) / 4u) * blk;
        rows = (h + 3u) / 4u;
    } else {
        bpr = w * dxgiBytesPerPixel(dxgiFmt);
        rows = h;
    }
    uint64_t bpi64 = (uint64_t)bpr * (uint64_t)rows;
    uint64_t total64 = bpi64 * (uint64_t)d;
    if (!total64 || total64 > (64u << 20)) return 0;
    uint32_t bpi = (uint32_t)bpi64;
    uint32_t total = (uint32_t)total64;
    uint32_t stageOff = 0;
    id<MTLBuffer> staging = allocStageBytes(self, total, forUpload, &stageOff);
    if (!staging) return 0;
    uint8_t *dst = (uint8_t *)[staging contents] + stageOff;
    uint32_t src_bpr = row_pitch ? row_pitch : bpr;
    uint32_t src_bpi = depth_pitch ? depth_pitch : src_bpr * rows;
    if (src_bpr == bpr && (d == 1 || src_bpi == bpi)) {
        __builtin_memcpy(dst, bytes, total);
    } else {
        const uint8_t *src = (const uint8_t *)bytes;
        uint32_t copy_w = src_bpr < bpr ? src_bpr : bpr;
        for (uint32_t z = 0; z < d; ++z) {
            const uint8_t *sz = src + (size_t)z * src_bpi;
            uint8_t *dz = dst + (size_t)z * bpi;
            for (uint32_t r = 0; r < rows; ++r) {
                __builtin_memcpy(dz + (size_t)r * bpr, sz + (size_t)r * src_bpr, copy_w);
            }
        }
    }
    [enc copyFromBuffer:staging sourceOffset:stageOff sourceBytesPerRow:bpr sourceBytesPerImage:bpi
             sourceSize:region.size toTexture:tex destinationSlice:0 destinationLevel:mip
      destinationOrigin:region.origin];
    if (forUpload) self->_uploadBytes += total;
    return 1;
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
    BOOL cpuAccessible = desc->CPUAccessFlags != 0 ||
                         desc->Usage == PS_D3D_USAGE_STAGING ||
                         desc->Usage == PS_D3D_USAGE_DYNAMIC;
    // Keep all non-CPU-accessible DEFAULT/IMMUTABLE textures in MTLStorageModePrivate
    // so Apple Silicon enables lossless compression and optimal tiled layout.
    BOOL isPrivate = isDepth || !cpuAccessible;
    td.storageMode = isPrivate ? MTLStorageModePrivate : MTLStorageModeShared;
    td.usage = d3dBindToMetalUsage(desc->BindFlags) |
               ((needsFormatView(desc->Format, isDepth) || isCube) ? 16u : 0u);
    id<MTLTexture> tex = [self->_device newTextureWithDescriptor:td];
    if (!tex) return 0;
    if (init && init->pSysMem) {
        uint32_t mips = desc->MipLevels ? desc->MipLevels : 1;
        uint32_t slices = desc->ArraySize ? desc->ArraySize : 1;
        if (isPrivate) {
            id<MTLBlitCommandEncoder> enc = uploadBlitEncoder(self);
            if (enc) {
                for (uint32_t a = 0; a < slices; ++a) {
                    for (uint32_t m = 0; m < mips; ++m) {
                        uint32_t mw = desc->Width >> m; if (!mw) mw = 1;
                        uint32_t mh = desc->Height >> m; if (!mh) mh = 1;
                        const PSD3D11SubresourceData *sd = &init[a * mips + m];
                        if (sd->pSysMem) {
                            MTLRegion r = {{0,0,0}, {mw, mh, 1}};
                            if (!stageTex2DToBlit(self, enc, tex, desc->Format, bc, r, m, a,
                                                  sd->pSysMem, sd->SysMemPitch, 1))
                                return 0;
                        }
                    }
                }
                if (self->_uploadBytes >= PS_STAGE_FLUSH_BYTES) commitUploadBatch(self);
            }
        } else {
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
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->texture = tex;
    s->pixelFormat = fmt;
    s->textureType = td.textureType;
    s->dxgiFormat = desc->Format;
    s->bc=bc;
    s->isPrivate = isPrivate;
    ++self->_work.textures;
    self->_work.creation += CACurrentMediaTime() - start;
    return 1;
}

static int bkCreateTex3D(void *u, PSHandleId hid, const PSD3D11Tex3DDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    NSUInteger fmt = dxgiToMetalFormat(desc->Format, self->_supportsBC);
    BOOL cpuAccessible = desc->CPUAccessFlags != 0 ||
                         desc->Usage == PS_D3D_USAGE_STAGING ||
                         desc->Usage == PS_D3D_USAGE_DYNAMIC;
    BOOL isPrivate = !cpuAccessible && (self->_supportsBC || !ps_is_bc_format(desc->Format));
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = MTLTextureType3D;
    td.pixelFormat = fmt;
    td.width = desc->Width;
    td.height = desc->Height;
    td.depth = desc->Depth;
    td.mipmapLevelCount = desc->MipLevels ? desc->MipLevels : 1;
    td.arrayLength = 1;
    td.storageMode = isPrivate ? MTLStorageModePrivate : MTLStorageModeShared;
    td.usage = d3dBindToMetalUsage(desc->BindFlags) | (needsFormatView(desc->Format, 0) ? 16u : 0u);
    id<MTLTexture> tex = [self->_device newTextureWithDescriptor:td];
    if (!tex) return 0;
    if (init && init->pSysMem) {
        if (isPrivate) {
            id<MTLBlitCommandEncoder> enc = uploadBlitEncoder(self);
            if (enc) {
                for (unsigned m=0;m<td.mipmapLevelCount;m++) {
                    unsigned w=desc->Width>>m,h=desc->Height>>m,d=desc->Depth>>m;
                    MTLRegion r={{0,0,0},{w?w:1,h?h:1,d?d:1}};
                    if (!init[m].pSysMem) return 0;
                    if (!stageTex3DToBlit(self, enc, tex, desc->Format, r, m, init[m].pSysMem,
                                          init[m].SysMemPitch, init[m].SysMemSlicePitch, 1))
                        return 0;
                }
                if (self->_uploadBytes >= PS_STAGE_FLUSH_BYTES) commitUploadBatch(self);
            }
        } else {
            for (unsigned m=0;m<td.mipmapLevelCount;m++) {
                unsigned w=desc->Width>>m,h=desc->Height>>m,d=desc->Depth>>m;
                MTLRegion r={{0,0,0},{w?w:1,h?h:1,d?d:1}};
                if (!init[m].pSysMem) return 0;
                [(id<MTLTexturePSD3D11>)tex replaceRegion:r mipmapLevel:m slice:0
                    withBytes:init[m].pSysMem bytesPerRow:init[m].SysMemPitch bytesPerImage:init[m].SysMemSlicePitch];
            }
        }
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->texture = tex;
    s->pixelFormat = fmt;
    s->textureType = MTLTextureType3D;
    s->dxgiFormat = desc->Format;
    s->isPrivate = isPrivate;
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
    s->textureType = type;
    s->viewRes = res_id;
    s->isPrivate = rs->isPrivate;
    if (kind == PS_OBJ_DSV) s->dsvFlags = PSD3D11GetDSVFlags(&self->_rt, hid);
    return 1;
}

static int bkCreateShader(void *u, PSHandleId hid, PSObjKind kind, const void *dxbc, size_t len,
                          const char *msl, size_t msl_len, const PSDxbcShaderInfo *info) {
    (void)dxbc; (void)len;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!msl) return 0;
    uint8_t stage = (kind == PS_OBJ_VS) ? 1u : 0u;
    PSShaderKey key = hashShaderMsl(msl, msl_len, stage);
    unsigned idx = (unsigned)(key.h1 & (PS_SHADER_SLOTS - 1u));
    PSShaderJob *job = nil;
    unsigned empty = PS_SHADER_SLOTS;
    for (unsigned step = 0; step < PS_SHADER_SLOTS; ++step) {
        unsigned slot = (idx + step) & (PS_SHADER_SLOTS - 1u);
        const PSShaderKey *k = &self->_shaderKeys[slot];
        if (!k->h1) { empty = slot; break; }
        if (k->h1 == key.h1 && k->h2 == key.h2 && k->len == key.len && k->stage == key.stage) {
            job = self->_shaderJobs[slot];
            break;
        }
    }
    if (job) {
        ++self->_shaderHits;
    } else {
        NSString *src = [[NSString alloc] initWithBytes:msl length:msl_len encoding:4u];
        if (!src) return 0;
        job = [PSShaderJob new];
        job->source = src;
        job->device = self->_device;
        job->entry = (kind == PS_OBJ_VS) ? @"vsMain" : @"psMain";
        job->ready = [NSCondition new];
        if (empty < PS_SHADER_SLOTS) {
            self->_shaderKeys[empty] = key;
            self->_shaderJobs[empty] = job;
        }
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
    @autoreleasepool {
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
    // Cap anisotropic filtering at 4x to cut mobile texture-unit bandwidth and power.
    sd.maxAnisotropy = anisotropy>4?4:anisotropy?anisotropy:1;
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
    if (kind == PS_OBJ_QUERY && self->_activeOcclusion == hid) {
        if (self->_render)
            [self->_render setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        self->_activeOcclusion = 0;
    }
    // View handles can be recycled immediately after the final Release.
    if (kind == PS_OBJ_RTV || kind == PS_OBJ_DSV) {
        if (self->_targets.dsv == hid || PSMetalHasColor(&self->_targets,hid)) endPass(self);
        if (PSMetalClearDepth(&self->_clears, hid) || PSMetalClearColor(&self->_clears, hid))
            drainClearsForRes(self, resOfView(self, hid));
    }
    if (kind==PS_OBJ_VS || kind==PS_OBJ_PS || kind==PS_OBJ_INPUT_LAYOUT || kind==PS_OBJ_BLEND_STATE) {
        for (unsigned i = 1; i <= self->_pipelines.used; ++i) {
            if (!PSPsoUses(&self->_pipelines.slots[i], hid)) continue;
            if (self->_lastPso == self->_psoCache[i]) self->_lastPso = nil;
            PSPsoRemove(&self->_pipelines, i);
            self->_psoCache[i] = nil;
        }
    }
    if (kind == PS_OBJ_BUFFER && hid > 0 && hid < PS_D3D11_MAX_OBJECTS) {
        PSMetalD3D11Slot *s = self->_slots[hid];
        if (s && s->buffer && !s->constantBytes && s->byteWidth <= PS_BUF_SINGLE_MAX)
            retireBuffer(self, s->buffer, s->byteWidth);
    }
    if (hid > 0 && hid < PS_D3D11_MAX_OBJECTS) self->_slots[hid] = nil;
}

static int upload2DAsync(PSMetalD3D11 *self, PSHandleId res_id, __unsafe_unretained PSMetalD3D11Slot *s,
                         id<MTLTexture> tex, MTLRegion region, unsigned mip, unsigned slice,
                         const void *bytes, unsigned pitch) {
    if (clearsConflictWithRes(self, res_id)) drainClearsForRes(self, res_id);
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return s->isPrivate ? 0 : -1;
    return stageTex2DToBlit(self, enc, tex, s->dxgiFormat, s->bc, region, mip, slice, bytes, pitch, 0);
}

static int upload1DAsync(PSMetalD3D11 *self, PSHandleId res_id, __unsafe_unretained PSMetalD3D11Slot *s,
                         id<MTLTexture> tex, MTLRegion region, unsigned mip, unsigned slice,
                         const void *bytes) {
    unsigned w = (unsigned)region.size.width;
    if (!w || w > 16384) return 0;
    uint64_t total64 = (uint64_t)w * dxgiBytesPerPixel(s->dxgiFormat);
    if (!total64 || total64 > (64u << 20)) return s->isPrivate ? 0 : -1;
    uint32_t total = (uint32_t)total64;
    if (clearsConflictWithRes(self, res_id)) drainClearsForRes(self, res_id);
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return s->isPrivate ? 0 : -1;
    // Keep each 1D array slice in its own zero-offset upload. In particular
    // the three gamma ramps are sampled independently in the last color pass.
    id<MTLBuffer> staging = acquireBuffer(self, total);
    if (!staging) return s->isPrivate ? 0 : -1;
    __builtin_memcpy([staging contents], bytes, total);
    [enc copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:0 sourceBytesPerImage:0
             sourceSize:region.size toTexture:tex destinationSlice:slice destinationLevel:mip
      destinationOrigin:region.origin];
    retireBuffer(self, staging, total);
    return 1;
}

static int upload3DAsync(PSMetalD3D11 *self, PSHandleId res_id, __unsafe_unretained PSMetalD3D11Slot *s,
                         id<MTLTexture> tex, MTLRegion region, unsigned mip,
                         const void *bytes, unsigned row_pitch, unsigned depth_pitch) {
    if (s->bc) return -1;
    if (clearsConflictWithRes(self, res_id)) drainClearsForRes(self, res_id);
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return s->isPrivate ? 0 : -1;
    return stageTex3DToBlit(self, enc, tex, s->dxgiFormat, region, mip, bytes, row_pitch, depth_pitch, 0);
}

static int bkUpdateSubresource(void *u, PSHandleId res_id, uint32_t subres, const PSD3D11Box *box,
                               const void *data, uint32_t row_pitch, uint32_t depth_pitch) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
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
            r.origin.y=0; r.origin.z=0;
            r.size.height=1; r.size.depth=1;
            if (slice==0 && r.origin.x<=512 && r.origin.x+r.size.width>512 && s->pixelFormat==MTLPixelFormatR32Float) {
                self->_lutMid=((const float *)data)[512u-(unsigned)r.origin.x];
                self->_lutSeen=1;
            }
            int async = upload1DAsync(self, res_id, s, t, r, level, slice, data);
            if (async >= 0) return async;
            finishBatch(self,1);
            [t replaceRegion:r mipmapLevel:level slice:slice withBytes:data bytesPerRow:0 bytesPerImage:0];
            return 1;
        }
        if (t.textureType!=MTLTextureType3D) {
            int async = upload2DAsync(self, res_id, s, t, r, level, slice, data, row_pitch);
            if (async >= 0) return async;
            finishBatch(self,1);
            return upload2D(t,s->bc,r,level,slice,data,row_pitch);
        }
        int async3 = upload3DAsync(self, res_id, s, t, r, level, data, row_pitch, depth_pitch);
        if (async3 >= 0) return async3;
        finishBatch(self,1);
        [t replaceRegion:r mipmapLevel:level slice:0 withBytes:data bytesPerRow:row_pitch bytesPerImage:depth_pitch];
        return 1;
    }
    return 0;
}

static int bkMapResource(void *u, PSHandleId res_id, uint32_t subres, uint32_t map_type,
                         PSD3D11MappedSubresource *out) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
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
        @autoreleasepool {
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
                if (s->isPrivate) {
                    id<MTLBuffer> tmp = [self->_device newBufferWithLength:total options:MTLResourceStorageModeShared];
                    id<MTLCommandBuffer> cb = tmp ? [self->_queue commandBuffer] : nil;
                    if (!cb) return 0;
                    id<MTLBlitCommandEncoder> enc = [(id<MTLCommandBufferPSD3D11>)cb blitCommandEncoder];
                    [enc copyFromTexture:t sourceSlice:0 sourceLevel:level
                            sourceOrigin:r.origin sourceSize:r.size
                                toBuffer:tmp destinationOffset:0
                  destinationBytesPerRow:pitch destinationBytesPerImage:total];
                    [enc endEncoding];
                    [cb commit];
                    [cb waitUntilCompleted];
                    __builtin_memcpy(s->mapData.mutableBytes, [tmp contents], total);
                } else {
                    [t getBytes:s->mapData.mutableBytes bytesPerRow:pitch fromRegion:r mipmapLevel:level];
                }
            }
            s->mapSub = subres;
            s->mapPitch = pitch;
            s->mapType = map_type;
            out->pData = s->mapData.mutableBytes;
            out->RowPitch = pitch;
            out->DepthPitch = total;
            return 1;
        }
    }
    return 0;
}

static void bkUnmapResource(void *u, PSHandleId res_id, uint32_t subres) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s || !s->texture || !s->mapData || !s->mapType) return;
    if (s->mapType != PS_D3D_MAP_READ) {
        @autoreleasepool {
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
                    MTLRegion r1 = {{0, 0, 0}, {mw, 1, 1}};
                    if (upload1DAsync(self, res_id, s, t, r1, level, slice, s->mapData.mutableBytes) < 0) {
                        finishBatch(self, 1);
                        [t replaceRegion:r1 mipmapLevel:level slice:slice
                               withBytes:s->mapData.mutableBytes bytesPerRow:0 bytesPerImage:0];
                    }
                } else if (upload2DAsync(self, res_id, s, t, r, level, slice, s->mapData.mutableBytes, s->mapPitch) < 0) {
                    finishBatch(self, 1);
                    upload2D(t, s->bc, r, level, slice, s->mapData.mutableBytes, s->mapPitch);
                }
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
    if (clearsConflictWithRes(self, dst_id)) drainClearsForRes(self, dst_id);
    if (clearsConflictWithRes(self, src_id)) drainClearsForRes(self, src_id);
    __unsafe_unretained PSMetalD3D11Slot *d = slotOf(self, dst_id);
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, src_id);
    if (!d || !s) return;
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return;
    if (d->texture && s->texture) {
        [enc copyFromTexture:s->texture toTexture:d->texture];
    } else if (d->buffer && s->buffer) {
        useGPUBuffer(self, s);
        useGPUBuffer(self, d);
        uint32_t n = d->byteWidth < s->byteWidth ? d->byteWidth : s->byteWidth;
        [enc copyFromBuffer:s->buffer sourceOffset:0 toBuffer:d->buffer destinationOffset:0 size:n];
    }
}

static void bkCopySubresource(void *u, PSHandleId dst_id, uint32_t dst_sub,
                              uint32_t dx, uint32_t dy, uint32_t dz,
                              PSHandleId src_id, uint32_t src_sub, const PSD3D11Box *src_box) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (clearsConflictWithRes(self, dst_id)) drainClearsForRes(self, dst_id);
    if (clearsConflictWithRes(self, src_id)) drainClearsForRes(self, src_id);
    __unsafe_unretained PSMetalD3D11Slot *d = slotOf(self, dst_id);
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, src_id);
    if (!d || !s) return;
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return;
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
}

// Load actions can absorb clears only when the very next draw uses those
// exact views. Copies, readbacks, presentation and view destruction drain them.
static void beginPass(PSMetalD3D11 *self, const PSMetalTargets *targets, const PSMetalClears *clear) {
    endBlit(self);
    @autoreleasepool {
        MTLRenderPassDescriptor *rp = self->_passDesc;
        unsigned prevColors = self->_passColorMask;
        unsigned nextColors = 0;
        __unsafe_unretained id<MTLTexture> extent = nil;
        for (unsigned i = 0; i < PS_D3D11_MAX_RTV; i++) {
            if (!targets->rtv[i]) {
                if (prevColors & (1u << i)) rp.colorAttachments[i].texture = nil;
                continue;
            }
            __unsafe_unretained PSMetalD3D11Slot *rv = slotOf(self, targets->rtv[i]);
            if (!rv || !rv->texture) {
                if (prevColors & (1u << i)) rp.colorAttachments[i].texture = nil;
                continue;
            }
            if (!extent) extent = rv->texture;
            nextColors |= (1u << i);
            const float *rgba = PSMetalClearColor(clear, targets->rtv[i]);
            MTLRenderPassColorAttachmentDescriptor *ca = rp.colorAttachments[i];
            ca.texture = rv->texture;
            ca.loadAction = rgba ? MTLLoadActionClear : MTLLoadActionLoad;
            ca.storeAction = MTLStoreActionStore;
            if (rgba) ca.clearColor = (MTLClearColor){rgba[0],rgba[1],rgba[2],rgba[3]};
        }
        self->_passColorMask = nextColors;
        __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, targets->dsv);
        BOOL nextDepth = (dv && dv->texture != nil);
        BOOL nextStencil = nextDepth && (dv->pixelFormat == MTLPixelFormatDepth32Float_Stencil8);
        if (nextDepth) {
            if (!extent) extent = dv->texture;
            const PSMetalDepthClear *dc = PSMetalClearDepth(clear, targets->dsv);
            unsigned flags = dc ? dc->flags : 0u;
            MTLRenderPassDepthAttachmentDescriptor *da = rp.depthAttachment;
            da.texture = dv->texture;
            da.loadAction = (flags & PS_D3D_CLEAR_DEPTH) ? MTLLoadActionClear : MTLLoadActionLoad;
            da.storeAction = MTLStoreActionStore;
            if (flags & PS_D3D_CLEAR_DEPTH) da.clearDepth = dc->depth;
            if (nextStencil) {
                MTLRenderPassStencilAttachmentDescriptor *sa = rp.stencilAttachment;
                sa.texture = dv->texture;
                sa.loadAction = (flags & PS_D3D_CLEAR_STENCIL) ? MTLLoadActionClear : MTLLoadActionLoad;
                sa.storeAction = MTLStoreActionStore;
                if (flags & PS_D3D_CLEAR_STENCIL) sa.clearStencil = dc->stencil;
            } else if (self->_passHasStencil) {
                rp.stencilAttachment.texture = nil;
            }
        } else {
            if (self->_passHasDepth) rp.depthAttachment.texture = nil;
            if (self->_passHasStencil) rp.stencilAttachment.texture = nil;
        }
        self->_passHasDepth = nextDepth;
        self->_passHasStencil = nextStencil;
        if (!extent) return;
        id<MTLCommandBuffer> cb = batch(self);
        if (!cb) return;
        self->_render = (id<MTLRenderCommandEncoderPSD3D11>)[cb renderCommandEncoderWithDescriptor:rp];
        if (!self->_render) return;
        if (self->_activeOcclusion) {
            __unsafe_unretained PSMetalD3D11Slot *qs = slotOf(self, self->_activeOcclusion);
            if (qs) [self->_render setVisibilityResultMode:MTLVisibilityResultModeCounting
                                                    offset:(NSUInteger)qs->visSlot * 8u];
        }
        self->_targets = *targets;
        self->_passWidth = extent.width;
        self->_passHeight = extent.height;
        self->_bindings = (PSEncoderBindings){0};
        ++self->_renderPasses;
    }
}

static void drainClearsSubset(PSMetalD3D11 *self, PSMetalClears *clear) {
    if (!PSMetalHasPendingClears(clear)) return;
    endPass(self);
    // Batch standalone clears that share dimensions into a single render pass.
    uint8_t done[PS_D3D11_MAX_RTV] = {0};
    uint8_t dsvDone[PS_METAL_MAX_DSV_CLEARS] = {0};
    for (unsigned d = 0; d < clear->depthCount; ++d) {
        __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, clear->depths[d].dsv);
        if (!dv || !dv->texture) dsvDone[d] = 1;
    }
    for (unsigned i = 0; i < clear->count; ++i) {
        if (done[i]) continue;
        __unsafe_unretained PSMetalD3D11Slot *rv = slotOf(self, clear->colors[i].view);
        if (!rv || !rv->texture) { done[i] = 1; continue; }
        NSUInteger w = rv->texture.width, h = rv->texture.height;
        PSMetalTargets targets = {0};
        PSMetalClears batchClear = {0};
        PSHandleId usedRes[PS_D3D11_MAX_RTV] = {0};
        unsigned n = 0;
        for (unsigned j = i; j < clear->count && n < PS_D3D11_MAX_RTV; ++j) {
            if (done[j]) continue;
            __unsafe_unretained PSMetalD3D11Slot *cj = slotOf(self, clear->colors[j].view);
            if (!cj || !cj->texture) { done[j] = 1; continue; }
            if (cj->texture.width != w || cj->texture.height != h) continue;
            PSHandleId res = cj->viewRes ? cj->viewRes : clear->colors[j].view;
            BOOL dup = 0;
            for (unsigned k = 0; k < n; ++k) if (usedRes[k] == res) { dup = 1; break; }
            if (dup) continue;
            usedRes[n] = res;
            targets.rtv[n] = clear->colors[j].view;
            batchClear.colors[n] = clear->colors[j];
            ++n;
            done[j] = 1;
        }
        batchClear.count = n;
        for (unsigned d = 0; d < clear->depthCount; ++d) {
            if (dsvDone[d]) continue;
            __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, clear->depths[d].dsv);
            if (dv && dv->texture && dv->texture.width == w && dv->texture.height == h) {
                targets.dsv = clear->depths[d].dsv;
                batchClear.depths[0] = clear->depths[d];
                batchClear.depthCount = 1;
                dsvDone[d] = 1;
                break;
            }
        }
        if (n || targets.dsv) {
            beginPass(self, &targets, &batchClear);
            endPass(self);
        }
    }
    for (unsigned d = 0; d < clear->depthCount; ++d) {
        if (dsvDone[d]) continue;
        PSMetalTargets targets = {.dsv = clear->depths[d].dsv};
        PSMetalClears depthOnly = {0};
        depthOnly.depths[0] = clear->depths[d];
        depthOnly.depthCount = 1;
        beginPass(self, &targets, &depthOnly);
        endPass(self);
    }
}

static void drainClears(PSMetalD3D11 *self) {
    if (!PSMetalHasPendingClears(&self->_clears)) return;
    PSMetalClears all = self->_clears;
    self->_clears = (PSMetalClears){0};
    drainClearsSubset(self, &all);
}

static void bkClearRTV(void *u, PSHandleId rtv_id, const float rgba[4]) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!rtv_id || !rgba) return;
    if (self->_render && targetsUseRes(self, &self->_targets, resOfView(self, rtv_id)))
        endPass(self);
    if (!PSMetalQueueColor(&self->_clears, rtv_id, rgba)) {
        drainClears(self);
        PSMetalQueueColor(&self->_clears, rtv_id, rgba);
    }
}

static void bkClearDSV(void *u, PSHandleId dsv_id, uint32_t flags, float depth, uint8_t stencil) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = slotOf(self, dsv_id);
    if (!s || !s->texture) return;
    if (s->pixelFormat != MTLPixelFormatDepth32Float_Stencil8) flags &= PS_D3D_CLEAR_DEPTH;
    if (!flags) return;
    if (self->_render && targetsUseRes(self, &self->_targets, resOfView(self, dsv_id)))
        endPass(self);
    if (!PSMetalQueueDepth(&self->_clears, dsv_id, flags, depth, stencil)) {
        drainClears(self);
        PSMetalQueueDepth(&self->_clears, dsv_id, flags, depth, stencil);
    }
}

static void bkBeginQuery(void *u, PSHandleId hid, uint32_t query_type) {
    if (query_type != 1u) return;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!self->_visBuf || !self->_visBytes) return;
    if (self->_activeOcclusion && self->_activeOcclusion != hid && self->_render) {
        [self->_render setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
    }
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (!s) s = allocSlot(self, hid);
    if (!s) return;
    uint32_t slot = (self->_visCursor++) & (PS_VIS_SLOTS - 1u);
    self->_visBytes[slot] = 0;
    s->visSlot = slot;
    s->visBatchSeq = 0;
    s->visResult = 0;
    s->visState = 1;
    s->visDrew = 0;
    s->visPolls = 0;
    self->_activeOcclusion = hid;
    if (self->_render) {
        [self->_render setVisibilityResultMode:MTLVisibilityResultModeCounting
                                        offset:(NSUInteger)slot * 8u];
    }
}

static void bkEndQuery(void *u, PSHandleId hid, uint32_t query_type) {
    if (query_type != 1u) return;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (self->_activeOcclusion == hid) {
        if (self->_render)
            [self->_render setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        self->_activeOcclusion = 0;
    }
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (!s) return;
    if (!s->visDrew) {
        s->visResult = 0;
        s->visState = 3;
    } else {
        s->visState = 2;
    }
}

static int bkGetQueryData(void *u, PSHandleId hid, uint32_t query_type, uint32_t flags, uint64_t *out_value) {
    (void)flags;
    if (query_type != 1u) return 0;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (!s || s->visState <= 1) return 0;
    if (s->visState == 3) {
        if (out_value) *out_value = s->visResult;
        return 1;
    }
    uint64_t done = __atomic_load_n(&self->_completedBatchSeq, __ATOMIC_ACQUIRE);
    if (done >= s->visBatchSeq) {
        uint64_t samples = self->_visBytes ? self->_visBytes[s->visSlot] : PS_D3D11_VISIBLE_SAMPLES;
        s->visResult = samples;
        s->visState = 3;
        if (samples <= 10u) ++self->_occCulled;
        else ++self->_occVisible;
        if (out_value) *out_value = samples;
        return 1;
    }
    if (++s->visPolls >= 8) {
        // Avoid deadlocking or stalling if the guest spin-waits on an in-flight GPU batch.
        s->visResult = PS_D3D11_VISIBLE_SAMPLES;
        s->visState = 3;
        ++self->_occVisible;
        if (out_value) *out_value = s->visResult;
        return 1;
    }
    return 0;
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
    if (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) {
        double start = CACurrentMediaTime();
        // Claim immediately if still queued behind other background shaders;
        // otherwise wait only for the single worker already compiling this job.
        compileShaderJob(job);
        if (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) {
            [job->ready lock];
            while (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
                [job->ready wait];
            [job->ready unlock];
        }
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
        @autoreleasepool {
            setFailure(self, [NSString stringWithFormat:@"Shader %u (%@) failed • %@",
                hid, job->entry, (id)job->failure ?: @"missing entry point"]);
        }
    }
}

static void enqueueArchivePso(PSMetalD3D11 *self, MTLRenderPipelineDescriptor *pd) {
    if (!self->_archiveQueue || !self->_archive || !self->_archiveURL) return;
    if (__atomic_load_n(&self->_archivePending, __ATOMIC_RELAXED) >= 256) return;
    MTLRenderPipelineDescriptor *copy = [pd copy];
    if (!copy) return;
    copy.binaryArchives = nil;
    // Defer background archive writes until a quiet frame (0 PSO builds) so
    // cold bursts never contend on _archiveLock or compete for compiler cores.
    self->_archiveQueue.suspended = 1;
    PSArchiveOp *op = [PSArchiveOp new];
    op->owner = self;
    op->desc = copy;
    __atomic_add_fetch(&self->_archivePending, 1, __ATOMIC_RELAXED);
    [self->_archiveQueue addOperation:op];
}

static BOOL getOrBuildPso(
    PSMetalD3D11 *self, const PSD3D11PipelineState *st,
    __unsafe_unretained id<MTLRenderPipelineState> *psoOut,
    __unsafe_unretained PSMetalD3D11Slot **vsOut,
    __unsafe_unretained PSMetalD3D11Slot **psOut,
    __unsafe_unretained PSMetalD3D11Slot **ilOut) {
    __unsafe_unretained PSMetalD3D11Slot *vs = slotOf(self, st->vs);
    __unsafe_unretained PSMetalD3D11Slot *ps = slotOf(self, st->ps);
    if (vs && vs->shader) resolveShader(self, vs, st->vs);
    if (ps && ps->shader) resolveShader(self, ps, st->ps);
    if (!vs || !vs->function) { ++self->_drawFailures.vertex; return 0; }
    if (st->ps && (!ps || !ps->function)) { ++self->_drawFailures.fragment; return 0; }
    if (!ps && !st->dsv) { ++self->_drawFailures.noOutput; return 0; }

    PSPsoKey key = {0};
    const PSDxbcShaderInfo *info = &vs->input.reflection;
    __unsafe_unretained PSMetalD3D11Slot *il = info->vs_input_count ? slotOf(self, st->input_layout) : nil;
    if (il) PSPsoSetInputs(&key, st->input_layout, il->inputSlots, st->vb_stride);
    key.vs = st->vs;
    key.ps = st->ps;
    key.blend = st->blend_state;
    for (uint32_t i = 0; i < PS_D3D11_MAX_RTV && i < st->rtv_count; ++i) {
        __unsafe_unretained PSMetalD3D11Slot *rv = slotOf(self, st->rtv[i]);
        key.rtv_fmt[i] = rv ? rv->pixelFormat : 0;
    }
    __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, st->dsv);
    key.dsv_fmt = dv ? dv->pixelFormat : 0;

    *vsOut = vs;
    *psOut = ps;
    *ilOut = il;

    if (self->_lastPso && __builtin_memcmp(&self->_lastPsoKey, &key, sizeof key) == 0) {
        ++self->_pipelines.hits;
        *psoOut = self->_lastPso;
        return 1;
    }

    unsigned cached = PSPsoFind(&self->_pipelines, &key);
    if (cached) {
        self->_lastPsoKey = key;
        self->_lastPso = self->_psoCache[cached];
        *psoOut = self->_lastPso;
        return 1;
    }

    id<MTLRenderPipelineState> pso = nil;
    @autoreleasepool {
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = vs->function;
        pd.fragmentFunction = ps?ps->function:nil;
        if (info->vs_input_count) {
            MTLVertexDescriptor *vd=il?makeLayout(&il->input.layout,info,&key):nil;
            if (!vd) {
                ++self->_drawFailures.pipeline;
                setFailure(self, [NSString stringWithFormat:@"Layout %u incompatible with VS %u", st->input_layout, st->vs]);
                return 0;
            }
            pd.vertexDescriptor=vd;
        }
        __unsafe_unretained PSMetalD3D11Slot *blend = slotOf(self, st->blend_state);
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
        BOOL archiveHit = 0;
        if (self->_archiveArray && __atomic_load_n(&self->_archiveHasEntries, __ATOMIC_ACQUIRE)) {
            if (os_unfair_lock_trylock(&self->_archiveLock)) {
                pd.binaryArchives = self->_archiveArray;
                pso = [(id<MTLDevicePSD3D11>)self->_device
                    newRenderPipelineStateWithDescriptor:pd
                                                 options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                              reflection:NULL
                                                   error:&err];
                os_unfair_lock_unlock(&self->_archiveLock);
                if (pso) {
                    archiveHit = 1;
                } else {
                    pd.binaryArchives = nil;
                    err = nil;
                }
            }
        }
        if (!pso) {
            pso = [self->_device newRenderPipelineStateWithDescriptor:pd error:&err];
        }
        self->_work.pipelines += CACurrentMediaTime() - start;
        if (pso && !archiveHit) enqueueArchivePso(self, pd);
        if (!pso)
            setFailure(self, [NSString stringWithFormat:@"Pipeline VS %u PS %u • %@", st->vs, st->ps, err]);
    }
    if (pso) {
        ++self->_work.builds;
        if (self->_pipelines.count == PS_PSO_CACHE_MAX) ++self->_work.evictions;
        unsigned index = PSPsoInsert(&self->_pipelines, &key);
        self->_psoCache[index] = pso;
        self->_lastPsoKey = key;
        self->_lastPso = pso;
        *psoOut = pso;
        return 1;
    }
    ++self->_drawFailures.pipeline;
    return 0;
}

static void rejectedDraw(PSMetalD3D11 *self, const PSD3D11PipelineState *st) {
    PSD3D11RecordError(&self->_rt);
    @autoreleasepool {
        @synchronized(self) {
            if (!self->_firstRejected) {
                self->_firstRejected=[NSString stringWithFormat:
                    @"First rejected draw at frame %u • VS %u PS %u layout %u topology %u RTV0 %u DSV %u",
                    self->_scheduled,st->vs,st->ps,st->input_layout,st->topology,st->rtv[0],st->dsv];
            }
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
    __unsafe_unretained PSMetalD3D11Slot *vsSlot = nil;
    __unsafe_unretained PSMetalD3D11Slot *psSlot = nil;
    __unsafe_unretained PSMetalD3D11Slot *il = nil;
    __unsafe_unretained id<MTLRenderPipelineState> pso = nil;
    if (!getOrBuildPso(self, st, &pso, &vsSlot, &psSlot, &il) || !pso) {
        if (!__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) rejectedDraw(self, st);
        return;
    }
    NSUInteger primitive = st->topology - 1;
    const PSDxbcShaderInfo *vs = &vsSlot->input.reflection;
    const PSDxbcShaderInfo *ps = psSlot ? &psSlot->input.reflection : NULL;

    PSMetalTargets targets = PSMetalDrawTargets(st);
    BOOL hasPendingClears = PSMetalHasPendingClears(&self->_clears);
    if (self->_render && PSMetalSameTargets(&self->_targets, &targets)) {
        PSMetalClears conflicts;
        if (hasPendingClears && extractConflictingClears(self, st, vs, ps, NULL, &conflicts)) {
            endPass(self);
            drainClearsSubset(self, &conflicts);
            PSMetalClears empty = {0};
            beginPass(self, &targets, &empty);
            if (!self->_render) { ++self->_drawFailures.encoder; rejectedDraw(self, st); return; }
        } else {
            ++self->_mergedDraws;
        }
    } else {
        endPass(self);
        PSMetalClears conflicts;
        if (hasPendingClears && extractConflictingClears(self, st, vs, ps, &targets, &conflicts)) {
            drainClearsSubset(self, &conflicts);
        }
        PSMetalClears passClears;
        unsigned folded = PSMetalExtractClears(&self->_clears, &targets, &passClears);
        beginPass(self, &targets, &passClears);
        if (!self->_render) { ++self->_drawFailures.encoder; rejectedDraw(self, st); return; }
        self->_foldedClears += folded;
    }
    __unsafe_unretained id<MTLRenderCommandEncoderPSD3D11> enc = self->_render;
    PSEncoderBindings *bindings = &self->_bindings;
    uintptr_t psoPtr = (uintptr_t)(__bridge void *)pso;
    if (bindings->pso != psoPtr) {
        bindings->pso = psoPtr;
        [enc setRenderPipelineState:pso];
    } else {
        ++bindings->skipped;
    }

    // Every draw must also restore defaults when a D3D state becomes NULL.
    __unsafe_unretained PSMetalD3D11Slot *ds = slotOf(self, st->ds_state);
    if (st->dsv) {
        __unsafe_unretained PSMetalD3D11Slot *dsvSlot = slotOf(self, st->dsv);
        unsigned flags = dsvSlot ? dsvSlot->dsvFlags : 0u;
        if (ds && !ds->dsState[flags]) {
            const PSD3D11DepthStencilDesc *dsDesc = PSD3D11GetDSDesc(&self->_rt, st->ds_state);
            if (dsDesc) ds->dsState[flags] = makeDepthState(self, *dsDesc, flags);
        }
        __unsafe_unretained id<MTLDepthStencilState> depth = ds ? ds->dsState[flags] : self->_defaultDepth[flags & 1u];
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
    __unsafe_unretained PSMetalD3D11Slot *rs = slotOf(self, st->rs_state);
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
    uint32_t mask = vs->cb_mask & ((1u << PS_D3D11_MAX_CB) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *vc = slotOf(self, st->vs_cb[i]);
        if (PSBindChanged(bindings, &bindings->cb[0][i], vc ? vc->bindingStamp : 1)) {
            if (vc && vc->constantBytes)
                [enc setVertexBytes:vc->constantBytes length:vc->byteWidth atIndex:i];
            else [enc setVertexBuffer:vc ? vc->buffer : self->_zeroConstants offset:0 atIndex:i];
        }
    }
    mask = ps ? (ps->cb_mask & ((1u << PS_D3D11_MAX_CB) - 1u)) : 0u;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *pc = slotOf(self, st->ps_cb[i]);
        if (PSBindChanged(bindings, &bindings->cb[1][i], pc ? pc->bindingStamp : 1)) {
            if (pc && pc->constantBytes)
                [enc setFragmentBytes:pc->constantBytes length:pc->byteWidth atIndex:i];
            else [enc setFragmentBuffer:pc ? pc->buffer : self->_zeroConstants offset:0 atIndex:i];
        }
    }
    mask = il ? il->inputSlots : 0u;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *vb = slotOf(self, st->vb[i]);
        if (vb && vb->buffer) {
            if (PSVertexBindChanged(bindings, i, vb->bindingStamp, st->vb_offset[i]))
                [enc setVertexBuffer:vb->buffer offset:st->vb_offset[i] atIndex:16u+i];
        } else if (bindings->vb[i]) {
            bindings->vb[i] = 0;
            [enc setVertexBuffer:nil offset:0 atIndex:16u+i];
        }
    }
    mask = vs->srv_mask & ((1u << PS_D3D11_MAX_SRV) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *vt = slotOf(self, st->vs_srv[i]);
        uint64_t stamp;
        __unsafe_unretained id<MTLTexture> tex = (vt && vt->texture)
            ? (stamp = vt->bindingStamp, vt->texture)
            : dummyForSrv(self, vs, i, &stamp);
        if (PSBindChanged(bindings, &bindings->textures[0][i], stamp))
            [enc setVertexTexture:tex atIndex:i];
    }
    mask = ps ? (ps->srv_mask & ((1u << PS_D3D11_MAX_SRV) - 1u)) : 0u;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *pt = slotOf(self, st->ps_srv[i]);
        uint64_t stamp;
        __unsafe_unretained id<MTLTexture> tex = (pt && pt->texture)
            ? (stamp = pt->bindingStamp, pt->texture)
            : dummyForSrv(self, ps, i, &stamp);
        if (PSBindChanged(bindings, &bindings->textures[1][i], stamp))
            [enc setFragmentTexture:tex atIndex:i];
    }
    if (st->ps_srv[0] && st->ps_srv[1]) {
        __unsafe_unretained PSMetalD3D11Slot *lut = slotOf(self, st->ps_srv[1]);
        if (lut && lut->textureType == MTLTextureType1DArray) {
            self->_lastSceneTex = st->ps_srv[0];
        }
    }
    mask = vs->sampler_mask & ((1u << PS_D3D11_MAX_SAMPLER) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *vsmp = slotOf(self, st->vs_sampler[i]);
        if (PSBindChanged(bindings, &bindings->samplers[0][i], vsmp ? vsmp->bindingStamp : 1))
            [enc setVertexSamplerState:vsmp ? vsmp->sampler : self->_defaultSampler atIndex:i];
    }
    mask = ps ? (ps->sampler_mask & ((1u << PS_D3D11_MAX_SAMPLER) - 1u)) : 0u;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *psmp = slotOf(self, st->ps_sampler[i]);
        if (PSBindChanged(bindings, &bindings->samplers[1][i], psmp ? psmp->bindingStamp : 1))
            [enc setFragmentSamplerState:psmp ? psmp->sampler : self->_defaultSampler atIndex:i];
    }

    if (args->indexed) {
        __unsafe_unretained PSMetalD3D11Slot *ib = slotOf(self, st->ib);
        if (ib && ib->buffer) {
            if (self->_activeOcclusion) {
                __unsafe_unretained PSMetalD3D11Slot *qs = slotOf(self, self->_activeOcclusion);
                if (qs) {
                    qs->visDrew = 1;
                    qs->visBatchSeq = self->_batchSeq;
                }
            }
            NSUInteger idxType = (st->ib_format == PS_FMT_R32_UINT) ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
            NSUInteger elemSz = (idxType == MTLIndexTypeUInt32) ? 4u : 2u;
            [enc drawIndexedPrimitives:primitive indexCount:args->count indexType:idxType
                           indexBuffer:ib->buffer indexBufferOffset:st->ib_offset + (NSUInteger)args->start * elemSz
                         instanceCount:args->instance_count baseVertex:args->base_vertex baseInstance:args->start_instance];
        }
    } else {
        if (self->_activeOcclusion) {
            __unsafe_unretained PSMetalD3D11Slot *qs = slotOf(self, self->_activeOcclusion);
            if (qs) {
                qs->visDrew = 1;
                qs->visBatchSeq = self->_batchSeq;
            }
        }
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
    // Bound in-flight frames to 2 on the GPU queue while keeping CAMetalLayer's
    // default 3 drawables, so iOS CoreAnimation sustains 60 Hz without letting
    // the CPU race 3 frames ahead of the screen.
    [self->_submission lock];
    while ((self->_paused || self->_inFlight >= 2u) &&
           !__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) {
        [self->_submission wait];
    }
    if (__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) {
        [self->_submission unlock];
        return 1;
    }
    ++self->_inFlight;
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
            endBlit(self);
            MTLRenderPassDescriptor *pass = self->_presentPassDesc;
            pass.colorAttachments[0].texture=drawable.texture;
            pass.colorAttachments[0].loadAction=movie ? MTLLoadActionClear : MTLLoadActionDontCare;
            if (movie) pass.colorAttachments[0].clearColor=(MTLClearColor){0,0,0,1};
            pass.colorAttachments[0].storeAction=MTLStoreActionStore;
            id<MTLCommandBuffer> cb=batch(self);
            id<MTLRenderCommandEncoderPSD3D11> enc=(id<MTLRenderCommandEncoderPSD3D11>)[cb renderCommandEncoderWithDescriptor:pass];
            pass.colorAttachments[0].texture = nil;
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
        drainClears(self);
        commitBatchInternal(self, 0, 1);
        if (self->_archiveQueue && self->_archiveQueue.suspended && self->_work.builds == 0)
            self->_archiveQueue.suspended = 0;
        double submitted=CACurrentMediaTime();
        @synchronized(self) {
            PSTimingAdd(&self->_timing.drawable,acquired-request);
            self->_work.drawable += acquired - request;
            if (drawable && bb && bb->texture && self->_screen) {
                self->_backWidth = bw; self->_backHeight = bh;
                self->_drawableWidth = dw; self->_drawableHeight = dh;
                PSD3D11Stats *stats = &self->_rt.stats;
                uint64_t ticks = stats->dispatch_ticks;
                if (stats->dispatch_started_ticks) {
                    uint64_t nowTicks = PSD3D11DispatchTicks();
                    if (nowTicks > stats->dispatch_started_ticks)
                        ticks += nowTicks - stats->dispatch_started_ticks;
                    stats->dispatch_started_ticks = nowTicks;
                }
                self->_work.d3d = (double)ticks * self->_tickToSeconds;
                stats->dispatch_ticks = 0;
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
    // Reserve stamps 1..7 for nil and the 6 dummy zero textures.
    _bindingSerial = 16;
    if (!_queue) return nil;
    _passDesc = [MTLRenderPassDescriptor new];
    _presentPassDesc = [MTLRenderPassDescriptor new];
    if (!_passDesc || !_presentPassDesc) return nil;
    PSMetalMachTimebase tb = {1, 1};
    if (mach_timebase_info(&tb) == 0 && tb.denom)
        _tickToSeconds = ((double)tb.numer / (double)tb.denom) * 1e-9;
    else
        _tickToSeconds = (125.0 / 3.0) * 1e-9;
    _compiler = [NSOperationQueue new];
    _compiler.maxConcurrentOperationCount = 2;
    _compiler.qualityOfService = 25; // NSQualityOfServiceUserInitiated (keep shader compiles on P-cores)
    _archiveQueue = [NSOperationQueue new];
    _archiveQueue.maxConcurrentOperationCount = 1;
    _archiveQueue.qualityOfService = 17; // NSQualityOfServiceUtility
    // Load a single per-device PSO binary archive lazily during active gameplay
    // (never in the launcher UI), and release it completely in finishRendering.
    @autoreleasepool {
        NSFileManager *fm = [NSFileManager defaultManager];
        NSURL *appSup = [fm URLForDirectory:NSApplicationSupportDirectory inDomain:NSUserDomainMask
                          appropriateForURL:nil create:1 error:NULL];
        NSURL *dir = [appSup URLByAppendingPathComponent:@"PeakSouls" isDirectory:1];
        if (dir) {
            [fm createDirectoryAtURL:dir withIntermediateDirectories:1 attributes:nil error:NULL];
            NSURL *staleV2 = [dir URLByAppendingPathComponent:@"pso-cache-v2.metallib" isDirectory:0];
            if (staleV2 && [fm fileExistsAtPath:staleV2.path]) [fm removeItemAtURL:staleV2 error:NULL];
            _archiveURL = [dir URLByAppendingPathComponent:@"pso-cache-v3.metallib" isDirectory:0];
            if (_archiveURL) {
                MTLBinaryArchiveDescriptor *bd = [MTLBinaryArchiveDescriptor new];
                BOOL existed = [fm fileExistsAtPath:_archiveURL.path];
                if (existed) bd.url = _archiveURL;
                NSError *err = nil;
                _archive = [(id<MTLDevicePSD3D11>)device newBinaryArchiveWithDescriptor:bd error:&err];
                if (!_archive && existed) {
                    bd.url = nil;
                    existed = 0;
                    _archive = [(id<MTLDevicePSD3D11>)device newBinaryArchiveWithDescriptor:bd error:&err];
                }
                if (_archive) {
                    _archiveArray = @[_archive];
                    if (existed) __atomic_store_n(&_archiveHasEntries, 1, __ATOMIC_RELEASE);
                }
            }
        }
    }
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
    _visBuf = [device newBufferWithLength:PS_VIS_SLOTS * 8u options:MTLResourceStorageModeShared];
    if (!_defaultSampler || !_zeroConstants || !_visBuf) return nil;
    __builtin_memset(_zeroConstants.contents,0,65536);
    _visBytes = (uint64_t *)[_visBuf contents];
    __builtin_memset(_visBytes, 0, PS_VIS_SLOTS * 8u);
    _passDesc.visibilityResultBuffer = _visBuf;
    static const NSUInteger kDummyTypes[6] = {
        MTLTextureType1D, MTLTextureType1DArray, MTLTextureType2D,
        MTLTextureType2DArray, MTLTextureTypeCube, MTLTextureType3D
    };
    for (unsigned i = 0; i < 6; ++i) {
        _dummyTex[i] = makeDummyTexture(device, kDummyTypes[i]);
        if (!_dummyTex[i]) return nil;
    }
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
    bk.begin_query         = bkBeginQuery;
    bk.end_query           = bkEndQuery;
    bk.get_query_data      = bkGetQueryData;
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
    os_unfair_lock_lock(&_poolLock);
    unsigned bytes = _buffers.bytes;
    for (unsigned i = 1; i <= _buffers.used; ++i) _bufPool[i] = nil;
    _buffers = (PSBufferPool){0};
    for (unsigned i = 0; i < _stagePoolCount; ++i) {
        _stagePool[i] = nil;
        bytes += PS_STAGE_SLAB_BYTES;
    }
    _stagePoolCount = 0;
    os_unfair_lock_unlock(&_poolLock);
    return bytes;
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
    if (paused && _archiveQueue && _archiveURL) {
        _archiveQueue.suspended = 0;
        PSArchiveOp *op = [PSArchiveOp new];
        op->owner = self;
        op->serialize = 1;
        [_archiveQueue addOperation:op];
    }
}
- (void)suspendOutput {
    [_submission lock];
    __atomic_store_n(&_suspended,1,__ATOMIC_RELEASE);
    __atomic_store_n(&_completedBatchSeq, UINT64_MAX, __ATOMIC_RELEASE);
    _paused=0;
    [_submission broadcast];
    [_submission unlock];
    [_compiler cancelAllOperations];
    _archiveQueue.suspended = 0;
    [_archiveQueue cancelAllOperations];
}
static unsigned samplePeakRGB(PSMetalD3D11 *self, PSHandleId hid) {
    PSMetalD3D11Slot *slot = slotOf(self, hid);
    if (!slot || !slot->texture) return 0;
    id<MTLTexturePSD3D11> t = (id)slot->texture;
    if (t.textureType != MTLTextureType2D) return 0;
    NSUInteger fmt = t.pixelFormat;
    if (fmt != MTLPixelFormatRGBA8Unorm && fmt != MTLPixelFormatRGBA8Unorm_sRGB &&
        fmt != MTLPixelFormatBGRA8Unorm && fmt != MTLPixelFormatBGRA8Unorm_sRGB) return 0;
    NSUInteger w = t.width, h = t.height;
    if (!w || !h || w > 8192) return 0;
    unsigned peak = 0;
    unsigned cols = 32, rows = 18;
    if (slot->isPrivate) {
        NSUInteger rowBytes = w * 4;
        id<MTLBuffer> buf = [self->_device newBufferWithLength:rowBytes * rows
                                                       options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = buf ? [self->_queue commandBuffer] : nil;
        if (!cb) return 0;
        id<MTLBlitCommandEncoder> enc = [(id<MTLCommandBufferPSD3D11>)cb blitCommandEncoder];
        for (unsigned ry = 0; ry < rows; ++ry) {
            NSUInteger y = (ry * h + h / 2) / rows;
            if (y >= h) y = h - 1;
            [enc copyFromTexture:t sourceSlice:0 sourceLevel:0
                    sourceOrigin:(MTLOrigin){0, y, 0} sourceSize:(MTLSize){w, 1, 1}
                        toBuffer:buf destinationOffset:(NSUInteger)ry * rowBytes
          destinationBytesPerRow:rowBytes destinationBytesPerImage:rowBytes];
        }
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        const uint8_t *base = (const uint8_t *)[buf contents];
        for (unsigned ry = 0; ry < rows; ++ry) {
            const uint8_t *row = base + (NSUInteger)ry * rowBytes;
            for (unsigned rx = 0; rx < cols; ++rx) {
                NSUInteger x = (rx * w + w / 2) / cols;
                if (x >= w) x = w - 1;
                const uint8_t *px = row + x * 4;
                for (unsigned c = 0; c < 3; ++c) if (px[c] > peak) peak = px[c];
            }
        }
        return peak;
    }
    NSMutableData *rowBuf = [NSMutableData dataWithLength:w * 4];
    uint8_t *rowBytes = (uint8_t *)rowBuf.mutableBytes;
    if (!rowBytes) return 0;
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
    endBlit(self);
    endPass(self);
    if (_uploadBlit) { [_uploadBlit endEncoding]; _uploadBlit = nil; }
    _uploadBatch = nil;
    _uploadStageRetire = nil;
    _upStage = nil;
    _upStageOff = 0;
    _uploadBytes = 0;
    _batch = nil;
    _batchRetire = nil;
    _batchStageRetire = nil;
    _curStage = nil;
    _curStageOff = 0;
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
    [_archiveQueue waitUntilAllOperationsAreFinished];
    if (_archiveDirty && _archive && _archiveURL) {
        NSError *err = nil;
        [_archive serializeToURL:_archiveURL error:&err];
        _archiveDirty = 0;
    }
    if (!stopped) {
        _scenePeak = PSD3D11GetObject(&_rt, _lastSceneTex) ? samplePeakRGB(self, _lastSceneTex) : 0;
        _outPeak = PSD3D11GetObject(&_rt, _lastPresentTex) ? samplePeakRGB(self, _lastPresentTex) : 0;
        _sampledRGB = 1;
    }
#ifdef PS_AOT
    PSAOTLogLine("metal","release resources");
#endif
    // Preserve CPU counters and handle metadata for launchDetails. Drop
    // GPU ownership on the game thread before building the UI report.
    @autoreleasepool {
        [self discardReusableBuffers];
        for (unsigned i = 0; i < PS_SHADER_SLOTS; ++i) {
            _shaderJobs[i] = nil;
            _shaderKeys[i] = (PSShaderKey){0};
        }
        _archiveArray = nil;
        _archive = nil;
        _archiveQueue = nil;
        _archiveURL = nil;
        _lastPso = nil;
        _lastPsoKey = (PSPsoKey){0};
        for (unsigned i = 1; i <= _pipelines.used; ++i) _psoCache[i] = nil;
        for (unsigned i = 1; i < _rt.next_unused; ++i) _slots[i] = nil;
        _screen = nil;
        _movieScreen = nil;
        for (unsigned i = 0; i < 3; ++i) _moviePlanes[i] = nil;
        _defaultDepth[0] = nil;
        _defaultDepth[1] = nil;
        _defaultSampler = nil;
        _zeroConstants = nil;
        _visBuf = nil;
        _visBytes = NULL;
        _activeOcclusion = 0;
        _passDesc.visibilityResultBuffer = nil;
        _passDesc = nil;
        _presentPassDesc = nil;
        for (unsigned i = 0; i < 6; ++i) _dummyTex[i] = nil;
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
    NSString *timing=[NSString stringWithFormat:@"%@\nSmall constant writes %u, unchanged %u, occlusion queries %u (culled %u, visible %u)",
                      [self timingReport],_inlineWrites,_unchangedWrites,_rt.stats.occlusion_ended,_occCulled,_occVisible];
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
    "fragment half4 screenPS(V v [[stage_in]],texture2d<half> t [[texture(0)]]) {"
    "constexpr sampler s(filter::linear,address::clamp_to_edge);return half4(t.sample(s,v.uv).rgb,half(1)); }";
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
    "fragment half4 moviePS(V v [[stage_in]], texture2d<half> luma [[texture(0)]],"
    " texture2d<half> cb [[texture(1)]], texture2d<half> cr [[texture(2)]]) {"
    " constexpr sampler s(filter::linear,address::clamp_to_edge);"
    " half y=fma(luma.sample(s,v.uv).r,half(1.1643836),half(-0.0730594));"
    " half u=fma(cb.sample(s,v.uv).r,half(1.1383929),half(-0.5714286));"
    " half r=fma(cr.sample(s,v.uv).r,half(1.1383929),half(-0.5714286));"
    " return half4(fma(half(1.5748),r,y),fma(half(-0.468124),r,fma(half(-0.187324),u,y)),fma(half(1.8556),u,y),half(1)); }";
    id<MTLLibrary> movieLib=[_device newLibraryWithSource:movie options:nil error:&error];
    pd.fragmentFunction=[movieLib newFunctionWithName:@"moviePS"];
    if (pd.fragmentFunction) _movieScreen=[_device newRenderPipelineStateWithDescriptor:pd error:&error];
    if (!output) { setFailure(self, @"Metal drawable layer unavailable."); return 0; }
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
static void runArchiveOp(PSMetalD3D11 *s, MTLRenderPipelineDescriptor *desc, BOOL serialize, BOOL cancelled) {
    if (!s) return;
    if (!serialize) __atomic_sub_fetch(&s->_archivePending, 1, __ATOMIC_RELAXED);
    if (!s->_archive || !s->_archiveURL) return;
    if (serialize) {
        if (!s->_archiveDirty) return;
        os_unfair_lock_lock(&s->_archiveLock);
        if (s->_archiveDirty) {
            NSError *err = nil;
            [s->_archive serializeToURL:s->_archiveURL error:&err];
            s->_archiveDirty = 0;
        }
        os_unfair_lock_unlock(&s->_archiveLock);
        return;
    }
    if (cancelled || !desc) return;
    os_unfair_lock_lock(&s->_archiveLock);
    NSError *err = nil;
    if ([s->_archive addRenderPipelineFunctionsWithDescriptor:desc error:&err]) {
        s->_archiveDirty = 1;
        __atomic_store_n(&s->_archiveHasEntries, 1, __ATOMIC_RELEASE);
    }
    os_unfair_lock_unlock(&s->_archiveLock);
}
@end

@implementation PSArchiveOp
- (void)main {
    @autoreleasepool {
        runArchiveOp(self->owner, self->desc, self->serialize, [self isCancelled]);
        self->desc = nil;
    }
}
@end
