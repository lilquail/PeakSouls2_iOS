#import "MetalD3D11.h"
#include "ps_mem.h"
#include "texture_bc.h"
#include "metal_blend.h"
#include "metal_pass.h"
#include "metal_temporal.h"
#include "scholar_ui.h"
#include "frame_timing.h"
#include "metal_cache.h"
#include "Prologue.h"
#ifdef PS_AOT
#include "recomp_ios.h"
#endif

typedef struct { uint32_t _os_unfair_lock_opaque; } PSMetalUnfairLock;
extern void os_unfair_lock_lock(PSMetalUnfairLock *lock);
extern void os_unfair_lock_unlock(PSMetalUnfairLock *lock);
extern _Bool os_unfair_lock_trylock(PSMetalUnfairLock *lock);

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
// `claimed`, eliminating head-of-line blocking and keeping 1-shader MTLLibrary AIR
// bitcode identical across cold/pre-warmed runs for MTLBinaryArchive hits.
@interface PSShaderJob : NSOperation {
@public
    id<MTLDevice> device;
    MTLCompileOptions *options;
    NSString *source, *entry;
    PSDxbcShaderInfo info;
    id<MTLFunction> result, motionResult;
    BOOL captureMotion;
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
static void compileShaderJobBody(PSShaderJob *job) {
    @autoreleasepool {
        NSError *error = nil;
        id<MTLLibrary> lib = [job->device newLibraryWithSource:job->source options:job->options error:&error];
        job->result = [lib newFunctionWithName:job->entry];
        if (!job->result) job->failure = error;
        if (job->result && job->captureMotion &&
            (job->info.shader_role == PS_DXBC_ROLE_VELOMAP_VS ||
             job->info.shader_role == PS_DXBC_ROLE_VELOMAP_PS)) {
            NSString *source = [NSString stringWithFormat:@"#define PS_CAPTURE_MOTION 1\n%@", job->source];
            id<MTLLibrary> motion = [job->device newLibraryWithSource:source options:job->options error:&error];
            job->motionResult = [motion newFunctionWithName:job->entry];
            if (!job->motionResult) job->failure = error;
        }
        job->source = nil;
        job->options = nil;
        job->device = nil;
    }
    finishShaderJob(job);
}
static void compileShaderJob(PSShaderJob *job) {
    if (__atomic_exchange_n(&job->claimed, 1, __ATOMIC_ACQ_REL) != 0) return;
    compileShaderJobBody(job);
}
@implementation PSShaderJob
- (void)main {
    if (![self isCancelled]) {
        compileShaderJob(self);
    } else if (__atomic_exchange_n(&self->claimed, 1, __ATOMIC_ACQ_REL) == 0) {
        source = nil;
        options = nil;
        device = nil;
        finishShaderJob(self);
    }
}
@end

enum { PS_SHADER_SLOTS = 4096, PS_SHADER_CACHE_MAGIC = 0x50535348u, PS_SHADER_CACHE_VER = 5u };
typedef struct {
    uint64_t h1, h2;
    uint8_t  stage;
} PSShaderKey;

typedef struct {
    uint32_t magic, version, infoSize, reserved;
} PSShaderDiskHeader;

typedef struct {
    uint64_t h1, h2;
    uint32_t mslLen;
    uint8_t  stage, pad[3];
    PSDxbcShaderInfo info;
} PSShaderDiskRecord;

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
    // Only the owning 2D resource holds a native rendition, never individual views.
    id<MTLTexture>             nativeColor;
    uint64_t                   nativeStamp; // nonzero while nativeColor owns the latest pixels
    uint32_t                   nativeWorldFrame;
    id<MTLFunction>            function;
    PSShaderJob               *shader;
    const PSDxbcShaderInfo    *shaderInfo;
    id<MTLDepthStencilState>   dsState[4]; // indexed by read-only DSV flags
    id<MTLSamplerState>        sampler;
    NSMutableData             *cbData;     // CPU shadow for small inline CBs (no wasted MTLBuffer)
    __unsafe_unretained id<MTLBuffer> ringBuf;
    uint32_t                   ringOffset;
    uint64_t                   ringBatchSeq;
    uint64_t                   lastReadBatchSeq;
    PSHandleId                 parentRes;
    uint32_t                   canonId;
    uint32_t                   byteWidth;
    uint32_t                   dxgiFormat;
    unsigned                   bc;
    PSVertexStreams            vertexStreams;
    uint64_t                   bindingStamp;
    NSUInteger                 pixelFormat;
    NSUInteger                 textureType;
    void                      *constantBytes;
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
    int8_t                     meshSign;
}
@end
@implementation PSMetalD3D11Slot @end

static inline const PSDxbcShaderInfo *slotReflection(__unsafe_unretained PSMetalD3D11Slot *s) {
    return s ? s->shaderInfo : NULL;
}

#define PS_BUF_RETIRE_MAX   128u
#define PS_VIS_SLOTS        2048u
#define PS_STAGE_POOL_MAX   4u
#define PS_STAGE_FLUSH_BYTES (4u << 20)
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

// The arena owns the current slab and every full slab until commit. The
// completion handler then owns the whole list until the GPU is done.
typedef struct {
    id<MTLBuffer> slab;
    PSStageBatch *retired;
    uint8_t *base;
    uint32_t used;
} PSStageArena;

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
    PSStageArena _curStage, _upStage;
    id<MTLRenderCommandEncoder> _render;
    MTLRenderPassDescriptor *_passDesc;
    MTLRenderPassDescriptor *_presentPassDesc;
    unsigned _passColorMask;
    uint8_t _passColorDiscardMask;
    BOOL _passHasDepth, _passHasStencil, _passHasVis;
    BOOL _passDepthDiscard, _passStencilDiscard;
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
    MTLCompileOptions *_compileOpts;
    NSOperationQueue *_compiler;
    NSURL *_archiveURL;
    NSURL *_archiveTmpURL;
    NSURL *_shaderCacheURL;
    NSMutableData *_shaderDiskBuf;
    BOOL _shaderDiskDirty;
    id<MTLBinaryArchive> _readArchive;
    NSArray *_readArchiveArray;
    id<MTLBinaryArchive> _writeArchive;
    NSOperationQueue *_archiveQueue;
    PSMetalUnfairLock _archiveLock;
    PSMetalUnfairLock _poolLock;
    int _archivePending;
    BOOL _archiveDirty;
    unsigned _archiveHits, _archiveAdded, _archiveUnsaved;
    unsigned _quietBuildFrames;
    NSInteger _compilerMaxOps;
    unsigned _shaderWaits;
    uint64_t _shaderWaitUS, _shaderMaxUS;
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
    id<MTLRenderPipelineState> _screenGamma, _scaleColor;
    id<MTLRenderPipelineState> _movieScreen;
    id<MTLComputePipelineState> _temporalMotionCS;
    id<MTLRenderPipelineState> _motionScreen;
    id<MTLTexture> _objectMotion;
    BOOL _motionPass, _objectsWritten;
    unsigned _motionView, _motionSources;
    PSMetalCameraReproj _motionParams;
    id<MTLTexture> _moviePlanes[3];
    CAMetalLayer *_output;
    void (^_resizeCompletion)(BOOL applied);
    uint32_t _outputWidth, _outputHeight;
    BOOL _temporalRequested, _temporalSupported, _nativePass;
    float _temporalMinScale, _temporalMaxScale;
    PSMetalTemporalState _temporal;
    id<MTLFXTemporalScaler> _temporalScaler;
    uint32_t _temporalInW, _temporalInH, _temporalOutW, _temporalOutH;
    id<MTLTexture> _temporalDepthTex, _temporalMotionTex;
    id<MTLTexture> _temporalOutHdrTex, _sceneDepthTex;
    id<MTLTexture> _gammaSource, _gammaLutTex;
    PSHandleId _gammaTarget;
    BOOL _gammaHasWorld;
    uint32_t _sceneW, _sceneH, _velomapLastW, _velomapLastH;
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
    PSLayoutCache       _canonLayouts;
    PSBlendCache        _canonBlends;
    PSPsoCache          _pipelines;
    id<MTLRenderPipelineState> _psoCache[PS_PSO_CACHE_MAX + 1];
    PSPsoKey            _lastPsoKey;
    id<MTLRenderPipelineState> _lastPso;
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
    unsigned cm = self->_passColorMask;
    while (cm) {
        unsigned i = (unsigned)__builtin_ctz(cm);
        cm &= cm - 1u;
        [self->_render setColorStoreAction:(self->_passColorDiscardMask & (1u << i))
                                            ? MTLStoreActionDontCare : MTLStoreActionStore
                                   atIndex:i];
    }
    if (self->_passHasDepth) {
        [self->_render setDepthStoreAction:self->_passDepthDiscard
                                           ? MTLStoreActionDontCare : MTLStoreActionStore];
    }
    if (self->_passHasStencil) {
        [self->_render setStencilStoreAction:self->_passStencilDiscard
                                             ? MTLStoreActionDontCare : MTLStoreActionStore];
    }
    self->_passColorDiscardMask = 0;
    self->_passDepthDiscard = 0;
    self->_passStencilDiscard = 0;
    [self->_render endEncoding];
    self->_skippedBinds += self->_bindings.skipped;
    self->_render = nil;
    self->_nativePass = 0;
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

static inline uint8_t *reserveStage(__unsafe_unretained PSMetalD3D11 *self, PSStageArena *arena,
                                    uint32_t bytes, uint32_t *offOut) {
    if (!arena->base || !PSStageReserve(&arena->used, bytes, offOut)) {
        pushStageRetire(&arena->retired, arena->slab);
        arena->slab = acquireStageSlab(self);
        arena->base = [arena->slab contents];
        arena->used = 0;
        if (!arena->base || !PSStageReserve(&arena->used, bytes, offOut)) return NULL;
    }
    return arena->base + *offOut;
}

static PSStageBatch *finishStage(PSStageArena *arena) {
    pushStageRetire(&arena->retired, arena->slab);
    PSStageBatch *list = arena->retired;
    *arena = (PSStageArena){0};
    return list;
}

static id<MTLBuffer> allocTextureStage(PSMetalD3D11 *self, uint32_t bytes, BOOL forUpload,
                                      uint32_t *offOut, uint8_t **dst) {
    if (bytes > PS_STAGE_SLAB_BYTES) {
        id<MTLBuffer> oneShot = [self->_device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        *offOut = 0;
        *dst = [oneShot contents];
        return *dst ? oneShot : nil;
    }
    PSStageArena *arena = forUpload ? &self->_upStage : &self->_curStage;
    *dst = reserveStage(self, arena, bytes, offOut);
    return *dst ? arena->slab : nil;
}

static void commitUploadBatch(PSMetalD3D11 *self) {
    if (self->_uploadBlit) {
        [self->_uploadBlit endEncoding];
        self->_uploadBlit = nil;
    }
    id<MTLCommandBuffer> ucb = self->_uploadBatch;
    PSStageBatch *retired = finishStage(&self->_upStage);
    self->_uploadBatch = nil;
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
        self->_uploadBlit = [(id<MTLCommandBuffer>)self->_uploadBatch blitCommandEncoder];
    }
    return self->_uploadBlit;
}

static void drainClears(PSMetalD3D11 *self);

static void releaseInFlightFrame(PSMetalD3D11 *self) {
    [self->_submission lock];
    if (self->_inFlight > 0) --self->_inFlight;
    [self->_submission broadcast];
    [self->_submission unlock];
}

static void commitBatchInternal(PSMetalD3D11 *self, BOOL wait, BOOL releaseFrame, BOOL recordGpu) {
    endBlit(self);
    endPass(self);
    if (self->_uploadBatch) commitUploadBatch(self);
    id<MTLCommandBuffer> cb=self->_batch;
    uint64_t seq = cb ? self->_batchSeq : 0;
    PSBufferBatch *retired=self->_batchRetire;
    PSStageBatch *stageRetired = finishStage(&self->_curStage);
    self->_batch=nil;
    self->_batchSize=0;
    self->_batchRetire=nil;
    self->_retiredCount=self->_retiredBytes=0;
    if (__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) {
        if (seq) {
            uint64_t prev = __atomic_load_n(&self->_completedBatchSeq, __ATOMIC_RELAXED);
            while (seq > prev && !__atomic_compare_exchange_n(
                &self->_completedBatchSeq, &prev, seq, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
        }
        if (releaseFrame) releaseInFlightFrame(self);
        return;
    }
    if (!cb && wait) {
        @autoreleasepool { cb = [self->_queue commandBuffer]; }
    }
    if (!cb) {
        if (releaseFrame) releaseInFlightFrame(self);
        return;
    }
    [cb addCompletedHandler:^(id<MTLCommandBuffer> finished) {
        if (seq) {
            uint64_t prev = __atomic_load_n(&self->_completedBatchSeq, __ATOMIC_RELAXED);
            while (seq > prev && !__atomic_compare_exchange_n(
                &self->_completedBatchSeq, &prev, seq, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
        }
        if (releaseFrame) releaseInFlightFrame(self);
        if (recordGpu) {
            double start = finished.GPUStartTime, end = finished.GPUEndTime;
            if (start > 0 && end > start) {
                @synchronized(self) { PSTimingAdd(&self->_timing.gpuBatch, end - start); }
            }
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
        if (releaseFrame) releaseInFlightFrame(self);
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
    commitBatchInternal(self, wait, 0, 1);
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
        self->_blit = [(id<MTLCommandBuffer>)cb blitCommandEncoder];
    }
    return self->_blit;
}
static inline void *slotPtr(PSMetalD3D11 *self, PSHandleId hid) {
    return (hid && hid < PS_D3D11_MAX_OBJECTS) ? (__bridge void *)self->_slots[hid] : NULL;
}
#define slotOf(self, hid) ((__bridge PSMetalD3D11Slot *)slotPtr((self), (hid)))

static inline uint32_t bufByteWidth(PSMetalD3D11 *self, PSHandleId hid) {
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (s && s->byteWidth) return s->byteWidth;
    const PSD3D11Object *o = PSD3D11GetObject(&self->_rt, hid);
    return (o && o->kind == PS_OBJ_BUFFER) ? o->u.buf.ByteWidth : 0u;
}

static inline uint32_t resDxgiFormat(PSMetalD3D11 *self, PSHandleId hid) {
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (s && s->dxgiFormat) return s->dxgiFormat;
    const PSD3D11Object *o = PSD3D11GetObject(&self->_rt, hid);
    if (!o) return 0u;
    if (o->kind == PS_OBJ_TEX2D) return o->u.tex2d.Format;
    if (o->kind == PS_OBJ_TEX1D) return o->u.tex1d.Format;
    if (o->kind == PS_OBJ_TEX3D) return o->u.tex3d.Format;
    return 0u;
}

typedef struct {
    unsigned level, slice, w, h, d;
} PSSubresInfo;

static inline BOOL decodeSubres(id<MTLTexture> t, uint32_t subres, PSSubresInfo *out) {
    unsigned mips = (unsigned)t.mipmapLevelCount;
    if (!mips) mips = 1;
    unsigned level = subres % mips;
    unsigned slice = subres / mips;
    unsigned slices = (unsigned)(t.textureType == MTLTextureTypeCube ? 6 : t.arrayLength);
    if (slice >= slices) return 0;
    unsigned w = (unsigned)(t.width >> level);
    unsigned h = (unsigned)(t.height >> level);
    unsigned d = (unsigned)(t.depth >> level);
    *out = (PSSubresInfo){level, slice, w ? w : 1u, h ? h : 1u, d ? d : 1u};
    return 1;
}

static inline void textureRowLayout(uint32_t dxgiFmt, unsigned bcDecode, unsigned w, unsigned h,
                                    uint32_t *bprOut, uint32_t *rowsOut) {
    if (bcDecode) {
        *bprOut = w * 4u;
        *rowsOut = h;
    } else if (ps_is_bc_format(dxgiFmt)) {
        uint32_t blk = (dxgiFmt <= 72) ? 8u : 16u;
        *bprOut = ((w + 3u) / 4u) * blk;
        *rowsOut = (h + 3u) / 4u;
    } else {
        *bprOut = w * dxgiBytesPerPixel(dxgiFmt);
        *rowsOut = h;
    }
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
    BOOL inlineConst = PSInlineConstants(desc) != 0;
    if (inlineConst) {
        NSMutableData *shadow = [NSMutableData dataWithLength:desc->ByteWidth];
        if (!shadow) return 0;
        if (init && init->pSysMem)
            __builtin_memcpy(shadow.mutableBytes, init->pSysMem, desc->ByteWidth);
        PSMetalD3D11Slot *s = allocSlot(self, hid);
        s->cbData = shadow;
        s->constantBytes = shadow.mutableBytes;
        s->byteWidth = desc->ByteWidth;
        ++self->_work.newBuffers;
        self->_work.creation += CACurrentMediaTime() - start;
        return 1;
    }
    id<MTLBuffer> buf = nil;
    if (desc->ByteWidth && desc->ByteWidth <= PS_BUF_SINGLE_MAX) {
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
    const PSD3D11Object *o = PSD3D11GetObject(&self->_rt, view_id);
    return (o && o->parent) ? o->parent : view_id;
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
    PSMetalClears hit;
    PSMetalResetClears(&hit);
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

static BOOL extractConflictingClears(__unsafe_unretained PSMetalD3D11 *self, const PSD3D11PipelineState *st,
                                     const PSDxbcShaderInfo *vs, const PSDxbcShaderInfo *ps,
                                     const PSMetalTargets *targets, PSMetalClears *hitOut) {
    PSMetalResetClears(hitOut);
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
        [(id<MTLTexture>)tex replaceRegion:r mipmapLevel:0 slice:s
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
            [(id<MTLTexture>)tex replaceRegion:r mipmapLevel:0 slice:a
                                            withBytes:init[a].pSysMem bytesPerRow:0 bytesPerImage:0];
        }
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->texture = tex;
    s->pixelFormat = fmt;
    s->textureType = td.textureType;
    s->dxgiFormat = desc->Format;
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
        [(id<MTLTexture>)tex replaceRegion:region mipmapLevel:mip slice:slice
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
        case PS_FMT_R32G32B32A32_FLOAT:
        case PS_FMT_R32G32B32A32_UINT:  return 16;
        case PS_FMT_R32G32B32_FLOAT:    return 12;
        case PS_FMT_R16G16B16A16_FLOAT:
        case PS_FMT_R16G16B16A16_UNORM:
        case PS_FMT_R16G16B16A16_SNORM:
        case PS_FMT_R16G16B16A16_SINT:
        case PS_FMT_R32G32_FLOAT:
        case PS_FMT_R32G32_UINT:        return 8;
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
    textureRowLayout(dxgiFmt, bc, w, h, &bpr, &rows);
    uint64_t total64 = (uint64_t)bpr * (uint64_t)rows;
    if (!total64 || total64 > (64u << 20)) return 0;
    uint32_t total = (uint32_t)total64;
    uint32_t stageOff = 0;
    uint8_t *dst;
    id<MTLBuffer> staging = allocTextureStage(self, total, forUpload, &stageOff, &dst);
    if (!staging) return 0;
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
    textureRowLayout(dxgiFmt, 0, w, h, &bpr, &rows);
    uint64_t bpi64 = (uint64_t)bpr * (uint64_t)rows;
    uint64_t total64 = bpi64 * (uint64_t)d;
    if (!total64 || total64 > (64u << 20)) return 0;
    uint32_t bpi = (uint32_t)bpi64;
    uint32_t total = (uint32_t)total64;
    uint32_t stageOff = 0;
    uint8_t *dst;
    id<MTLBuffer> staging = allocTextureStage(self, total, forUpload, &stageOff, &dst);
    if (!staging) return 0;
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
                [(id<MTLTexture>)tex replaceRegion:r mipmapLevel:m slice:0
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
    id<MTLTexture> tex=(id)rs->texture;
    NSUInteger fmt=desc->Format?dxgiToMetalFormat(desc->Format,self->_supportsBC):rs->pixelFormat;
    if (rs->pixelFormat==MTLPixelFormatDepth32Float || rs->pixelFormat==MTLPixelFormatDepth16Unorm ||
        rs->pixelFormat==MTLPixelFormatDepth32Float_Stencil8) fmt=rs->pixelFormat;
    NSUInteger type=tex.textureType, slices=type==MTLTextureTypeCube?6:tex.arrayLength;
    NSUInteger level=desc->FirstMip, levels=(kind==PS_OBJ_SRV)?desc->MipCount:1;
    if (level>=tex.mipmapLevelCount) return 0;
    if (!levels || levels==0xffffffffu) levels=tex.mipmapLevelCount-level;
    NSUInteger first=0,count=slices;
    if (desc->ViewDimension==5 || desc->ViewDimension==3) {
        first=desc->FirstSlice;
        count=desc->SliceCount;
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
    s->isPrivate = rs->isPrivate;
    s->parentRes = res_id;
    return 1;
}

static int findShaderSlot(PSMetalD3D11 *self, uint64_t h1, uint64_t h2, uint8_t stage, unsigned *emptyOut) {
    unsigned idx = (unsigned)(h1 & (PS_SHADER_SLOTS - 1u));
    if (emptyOut) *emptyOut = PS_SHADER_SLOTS;
    for (unsigned step = 0; step < PS_SHADER_SLOTS; ++step) {
        unsigned slot = (idx + step) & (PS_SHADER_SLOTS - 1u);
        const PSShaderKey *k = &self->_shaderKeys[slot];
        if (!k->h1) {
            if (emptyOut) *emptyOut = slot;
            return -1;
        }
        if (k->h1 == h1 && k->h2 == h2 && k->stage == stage) return (int)slot;
    }
    return -1;
}

static void appendDiskShader(PSMetalD3D11 *self, uint64_t h1, uint64_t h2, uint8_t stage,
                             const PSDxbcShaderInfo *info, const char *msl, size_t msl_len) {
    if (!self->_shaderCacheURL || !msl || !msl_len || msl_len > (1u << 20)) return;
    os_unfair_lock_lock(&self->_archiveLock);
    if (!self->_shaderDiskBuf) {
        PSShaderDiskHeader hdr = {
            PS_SHADER_CACHE_MAGIC, PS_SHADER_CACHE_VER, (uint32_t)sizeof(PSDxbcShaderInfo), 0u
        };
        self->_shaderDiskBuf = [NSMutableData dataWithLength:0];
        [self->_shaderDiskBuf appendBytes:&hdr length:sizeof(hdr)];
    }
    PSShaderDiskRecord rec = {0};
    rec.h1 = h1;
    rec.h2 = h2;
    rec.mslLen = (uint32_t)msl_len;
    rec.stage = stage;
    rec.info = *info;
    [self->_shaderDiskBuf appendBytes:&rec length:sizeof(rec)];
    [self->_shaderDiskBuf appendBytes:msl length:msl_len];
    self->_shaderDiskDirty = 1;
    os_unfair_lock_unlock(&self->_archiveLock);
}

static void loadPrewarmedShaders(PSMetalD3D11 *self) {
    if (!self->_shaderCacheURL) return;
    const char *path = self->_shaderCacheURL.fileSystemRepresentation;
    if (!path) return;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    long long size = lseek(fd, 0, SEEK_END);
    if (size <= (long long)sizeof(PSShaderDiskHeader) || size > (32LL << 20) || lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return;
    }
    NSMutableData *raw = [NSMutableData dataWithLength:(NSUInteger)size];
    if (!raw) { close(fd); return; }
    uint8_t *buf = (uint8_t *)raw.mutableBytes;
    NSUInteger got = 0;
    while (got < (NSUInteger)size) {
        long r = read(fd, buf + got, (NSUInteger)size - got);
        if (r <= 0) break;
        got += (NSUInteger)r;
    }
    close(fd);
    if (got != (NSUInteger)size) return;

    PSShaderDiskHeader hdr;
    __builtin_memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != PS_SHADER_CACHE_MAGIC || hdr.version != PS_SHADER_CACHE_VER ||
        hdr.infoSize != (uint32_t)sizeof(PSDxbcShaderInfo)) {
        return;
    }

    self->_shaderDiskBuf = raw;
    NSUInteger pos = sizeof(hdr);
    while (pos + sizeof(PSShaderDiskRecord) <= got) {
        PSShaderDiskRecord rec;
        __builtin_memcpy(&rec, buf + pos, sizeof(rec));
        pos += sizeof(PSShaderDiskRecord);
        if (!rec.h1 || !rec.mslLen || pos + rec.mslLen > got) break;
        const char *msl = (const char *)(buf + pos);
        pos += rec.mslLen;

        unsigned empty = PS_SHADER_SLOTS;
        if (findShaderSlot(self, rec.h1, rec.h2, rec.stage, &empty) >= 0 || empty >= PS_SHADER_SLOTS)
            continue;
        NSString *src = [[NSString alloc] initWithBytes:msl length:rec.mslLen encoding:4u];
        if (!src) continue;
        char entryBuf[24];
        PSDxbcFormatEntry(rec.stage, rec.h1, entryBuf);
        NSString *entry = [NSString stringWithUTF8String:entryBuf];
        if (!entry) continue;

        PSShaderJob *job = [PSShaderJob new];
        job->source = src;
        job->device = self->_device;
        job->options = self->_compileOpts;
        job->entry = entry;
        job->info = rec.info;
        // A session launched at Native can switch to upscaling during play.
        job->captureMotion = self->_temporalRequested && self->_temporalSupported;
        job->ready = [NSCondition new];
        self->_shaderKeys[empty] = (PSShaderKey){rec.h1, rec.h2, rec.stage};
        self->_shaderJobs[empty] = job;
        [self->_compiler addOperation:job];
    }
}

static int bkReuseShader(void *u, PSHandleId hid, PSObjKind kind, uint64_t h1, uint64_t h2) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    uint8_t stage = (kind == PS_OBJ_VS) ? PS_DXBC_VERTEX : PS_DXBC_PIXEL;
    int found = findShaderSlot(self, h1, h2, stage, NULL);
    if (found < 0) return 0;
    if (!hid) return 1;
    PSShaderJob *job = self->_shaderJobs[found];
    ++self->_shaderHits;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->canonId = (uint32_t)found + 1u;
    s->shaderInfo = &job->info;
    if (__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) s->function = job->result;
    else s->shader = job;
    return 1;
}

static int bkCreateShader(void *u, PSHandleId hid, PSObjKind kind, const void *dxbc, size_t len,
                          const char *msl, size_t msl_len, const PSDxbcShaderInfo *info) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!msl || !info) return 0;
    uint8_t stage = (kind == PS_OBJ_VS) ? PS_DXBC_VERTEX : PS_DXBC_PIXEL;
    uint64_t h1 = 0, h2 = 0;
    if (dxbc && len) PSDxbcHash128(dxbc, len, stage, &h1, &h2);
    else PSDxbcHash128(msl, msl_len, stage, &h1, &h2);

    unsigned empty = PS_SHADER_SLOTS;
    int found = findShaderSlot(self, h1, h2, stage, &empty);
    PSShaderJob *job = nil;
    uint32_t canonId = 0;
    if (found >= 0) {
        job = self->_shaderJobs[found];
        canonId = (uint32_t)found + 1u;
        ++self->_shaderHits;
    } else {
        NSString *src = [[NSString alloc] initWithBytes:msl length:msl_len encoding:4u];
        if (!src) return 0;
        char entryBuf[24];
        PSDxbcFormatEntry(stage, h1, entryBuf);
        NSString *entry = (dxbc && len) ? [NSString stringWithUTF8String:entryBuf]
                                        : ((kind == PS_OBJ_VS) ? @"vsMain" : @"psMain");
        job = [PSShaderJob new];
        job->source = src;
        job->device = self->_device;
        job->options = self->_compileOpts;
        job->entry = entry;
        job->info = *info;
        job->captureMotion = self->_temporalRequested && self->_temporalSupported;
        job->ready = [NSCondition new];
        if (empty < PS_SHADER_SLOTS) {
            self->_shaderKeys[empty] = (PSShaderKey){h1, h2, stage};
            self->_shaderJobs[empty] = job;
            canonId = empty + 1u;
            if (dxbc && len) appendDiskShader(self, h1, h2, stage, info, msl, msl_len);
        }
        ++self->_shaderQueued;
        [self->_compiler addOperation:job];
    }
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->canonId = canonId ? canonId : (uint32_t)hid;
    s->shaderInfo = &job->info;
    if (__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) s->function = job->result;
    else s->shader = job;
    return 1;
}

static int bkCreateInputLayout(void *u, PSHandleId hid, const PSD3D11InputLayoutDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    uint32_t cid = PSLayoutIntern(&self->_canonLayouts, desc);
    if (!cid) return 0;
    PSMetalD3D11Slot *s=allocSlot(self,hid);
    s->canonId = cid;
    return 1;
}

static int bkCreateBlendState(void *u, PSHandleId hid, const PSD3D11BlendDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->canonId = PSBlendIntern(&self->_canonBlends, desc);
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
    (void)desc;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    allocSlot(self, hid);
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
    id<MTLSamplerState> samp = [(id<MTLDevice>)self->_device newSamplerStateWithDescriptor:sd];
    if (!samp) return 0;
    PSMetalD3D11Slot *s = allocSlot(self, hid);
    s->sampler = samp;
    return 1;
}

static void bkDestroyObject(void *u, PSHandleId hid, PSObjKind kind) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (self->_gammaTarget == hid) self->_gammaTarget = 0;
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
    if (kind == PS_OBJ_BUFFER && hid > 0 && hid < PS_D3D11_MAX_OBJECTS) {
        PSMetalD3D11Slot *s = self->_slots[hid];
        uint32_t bw = s ? s->byteWidth : bufByteWidth(self, hid);
        if (s && s->buffer && !s->constantBytes && bw <= PS_BUF_SINGLE_MAX)
            retireBuffer(self, s->buffer, bw);
    }
    if (hid > 0 && hid < PS_D3D11_MAX_OBJECTS) self->_slots[hid] = nil;
}

static inline void markTextureRead(__unsafe_unretained PSMetalD3D11 *self, __unsafe_unretained PSMetalD3D11Slot *s) {
    if (!s) return;
    if (s->parentRes) {
        __unsafe_unretained PSMetalD3D11Slot *p = slotOf(self, s->parentRes);
        if (p) p->lastReadBatchSeq = self->_batchSeq;
    } else {
        s->lastReadBatchSeq = self->_batchSeq;
    }
}

// Scale only when crossing between native composition and guest pixel coordinates.
// Preserve alpha for subsequent blending, thumbnail copies and readback.
static BOOL scaleColor(PSMetalD3D11 *self, id<MTLTexture> src, id<MTLTexture> dst) {
    endPass(self);
    endBlit(self);
    @autoreleasepool {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        MTLRenderPassColorAttachmentDescriptor *ca = pass.colorAttachments[0];
        ca.texture = dst;
        ca.loadAction = MTLLoadActionDontCare;
        ca.storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [batch(self) renderCommandEncoderWithDescriptor:pass];
        if (!enc) return 0;
        [enc setRenderPipelineState:self->_scaleColor];
        [enc setFragmentTexture:src atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        ++self->_renderPasses;
        return 1;
    }
}

static BOOL restoreGuestColor(PSMetalD3D11 *self, PSMetalD3D11Slot *res, BOOL willWrite) {
    if (!scaleColor(self, res->nativeColor, res->texture)) return 0;
    markTextureRead(self, res);
    if (willWrite) res->nativeStamp = 0;
    return 1;
}

static int uploadTextureAsync(PSMetalD3D11 *self, PSHandleId res_id, __unsafe_unretained PSMetalD3D11Slot *s,
                              id<MTLTexture> t, MTLRegion region, unsigned mip, unsigned slice,
                              const void *bytes, unsigned row_pitch, unsigned depth_pitch) {
    uint32_t dxgiFmt = resDxgiFormat(self, res_id);
    NSUInteger tt = t.textureType;
    if (tt == MTLTextureType3D && s->bc) return -1;
    if (clearsConflictWithRes(self, res_id)) drainClearsForRes(self, res_id);
    // If this texture has not been read or attached yet in the current command buffer,
    // stage onto _uploadBatch (committed strictly before _batch) without breaking _render!
    BOOL canPrepend = (tt != MTLTextureType1D && tt != MTLTextureType1DArray) &&
                      (!self->_batch || s->lastReadBatchSeq != self->_batchSeq) &&
                      !(self->_render && targetsUseRes(self, &self->_targets, res_id));
    if (canPrepend) {
        id<MTLBlitCommandEncoder> uenc = uploadBlitEncoder(self);
        if (uenc) {
            int ok = (tt == MTLTextureType3D)
                ? stageTex3DToBlit(self, uenc, t, dxgiFmt, region, mip, bytes, row_pitch, depth_pitch, 1)
                : stageTex2DToBlit(self, uenc, t, dxgiFmt, s->bc, region, mip, slice, bytes, row_pitch, 1);
            if (ok && self->_uploadBytes >= PS_STAGE_FLUSH_BYTES) commitUploadBatch(self);
            return ok;
        }
    }
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return s->isPrivate ? 0 : -1;
    if (tt == MTLTextureType1D || tt == MTLTextureType1DArray) {
        unsigned w = (unsigned)region.size.width;
        if (!w || w > 16384) return 0;
        uint64_t total64 = (uint64_t)w * dxgiBytesPerPixel(dxgiFmt);
        if (!total64 || total64 > (64u << 20)) return s->isPrivate ? 0 : -1;
        uint32_t total = (uint32_t)total64;
        id<MTLBuffer> staging = acquireBuffer(self, total);
        if (!staging) return s->isPrivate ? 0 : -1;
        __builtin_memcpy([staging contents], bytes, total);
        [enc copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:0 sourceBytesPerImage:0
                 sourceSize:region.size toTexture:t destinationSlice:slice destinationLevel:mip
          destinationOrigin:region.origin];
        retireBuffer(self, staging, total);
        return 1;
    }
    if (tt == MTLTextureType3D)
        return stageTex3DToBlit(self, enc, t, dxgiFmt, region, mip, bytes, row_pitch, depth_pitch, 0);
    return stageTex2DToBlit(self, enc, t, dxgiFmt, s->bc, region, mip, slice, bytes, row_pitch, 0);
}

// The game session owns the renderer until guest workers exit. Synchronous
// updates and draws borrow it under the D3D lock. Completion blocks keep
// their own strong references to work that outlives the callback.
static int bkUpdateSubresource(void *u, PSHandleId res_id, uint32_t subres, const PSD3D11Box *box,
                               const void *data, uint32_t row_pitch, uint32_t depth_pitch) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s || !data) return 0;
    if (s->constantBytes || s->buffer) {
        uint32_t bw = s->byteWidth ? s->byteWidth : bufByteWidth(self, res_id);
        uint32_t off = box ? box->left : 0;
        uint32_t len = box ? (box->right - box->left) : bw;
        if (off > bw || len > bw - off) return 0;
        if (s->constantBytes) {
            uint8_t *dst = (uint8_t *)s->constantBytes + off;
            if (!__builtin_memcmp(dst, data, len)) {
                ++self->_unchangedWrites;
                return 1;
            }
            __builtin_memcpy(dst, data, len);
            s->ringBatchSeq = 0;
            s->bindingStamp = ++self->_bindingSerial;
            ++self->_inlineWrites;
            return 1;
        }
        // Preserve the bytes already referenced by queued draws using the pooled ring.
        double start = CACurrentMediaTime();
        id<MTLBuffer> old = s->buffer;
        id<MTLBuffer> next = acquireBuffer(self, bw);
        if (!next) return 0;
        uint8_t *dst = (uint8_t *)[next contents];
        if (off > 0 || len < bw) {
            __builtin_memcpy(dst, [old contents], bw);
        }
        __builtin_memcpy(dst + off, data, len);
        retireBuffer(self, old, bw);
        self->_work.buffers += CACurrentMediaTime() - start;
        s->buffer = next;
        s->bindingStamp = ++self->_bindingSerial;
        return 1;
    }
    if (s->texture) {
        if (s->nativeStamp && !restoreGuestColor(self, s, 1)) return 0;
        if (self->_gammaTarget == res_id) self->_gammaTarget = 0;
        id<MTLTexture> t = (id)s->texture;
        PSSubresInfo sub;
        if (!decodeSubres(t, subres, &sub)) return 0;
        MTLRegion r = box
            ? (MTLRegion){{box->left, box->top, box->front},
                          {box->right - box->left, box->bottom - box->top, box->back - box->front}}
            : (MTLRegion){{0, 0, 0}, {sub.w, sub.h, sub.d}};
        if (t.textureType == MTLTextureType1D || t.textureType == MTLTextureType1DArray) {
            r.origin.y = 0; r.origin.z = 0;
            r.size.height = 1; r.size.depth = 1;
        }
        int async = uploadTextureAsync(self, res_id, s, t, r, sub.level, sub.slice, data, row_pitch, depth_pitch);
        if (async >= 0) return async;
        finishBatch(self, 1);
        if (t.textureType == MTLTextureType1D || t.textureType == MTLTextureType1DArray) {
            [t replaceRegion:r mipmapLevel:sub.level slice:sub.slice withBytes:data bytesPerRow:0 bytesPerImage:0];
            return 1;
        }
        if (t.textureType == MTLTextureType3D) {
            [t replaceRegion:r mipmapLevel:sub.level slice:0 withBytes:data bytesPerRow:row_pitch bytesPerImage:depth_pitch];
            return 1;
        }
        return upload2D(t, s->bc, r, sub.level, sub.slice, data, row_pitch);
    }
    return 0;
}

static int bkMapResource(void *u, PSHandleId res_id, uint32_t subres, uint32_t map_type,
                         PSD3D11MappedSubresource *out) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s) return 0;
    if (s->nativeStamp && !restoreGuestColor(self, s, map_type != PS_D3D_MAP_READ)) return 0;
    if (s->constantBytes) {
        uint32_t bw = s->byteWidth ? s->byteWidth : bufByteWidth(self, res_id);
        if (map_type != PS_D3D_MAP_READ) {
            s->ringBatchSeq = 0;
            s->bindingStamp = ++self->_bindingSerial;
            ++self->_inlineWrites;
        }
        out->pData = s->constantBytes;
        out->RowPitch = bw;
        out->DepthPitch = bw;
        return 1;
    }
    if (s->buffer) {
        uint32_t bw = s->byteWidth ? s->byteWidth : bufByteWidth(self, res_id);
        if (map_type == PS_D3D_MAP_WRITE_DISCARD) {
            double start = CACurrentMediaTime();
            id<MTLBuffer> next = acquireBuffer(self, bw);
            if (!next) return 0;
            retireBuffer(self, s->buffer, bw);
            s->buffer = next;
            s->bindingStamp = ++self->_bindingSerial;
            self->_work.buffers += CACurrentMediaTime() - start;
        } else if (map_type != PS_D3D_MAP_WRITE_NO_OVERWRITE) {
            finishBatch(self, 1);
        }
        out->pData = [s->buffer contents];
        out->RowPitch = bw;
        out->DepthPitch = bw;
        return 1;
    }
    if (s->texture) {
        @autoreleasepool {
            id<MTLTexture> t = (id)s->texture;
            if (t.textureType == MTLTextureType3D) return 0;
            PSSubresInfo sub;
            if (!decodeSubres(t, subres, &sub)) return 0;
            uint32_t pitch = 0, rows = 0;
            textureRowLayout(resDxgiFormat(self, res_id), 0, sub.w, sub.h, &pitch, &rows);
            uint64_t total64 = (uint64_t)pitch * (uint64_t)rows;
            if (!total64 || total64 > (64u << 20)) return 0;
            uint32_t total = (uint32_t)total64;
            if (!s->mapData || s->mapCap < total) {
                s->mapData = [NSMutableData dataWithLength:total];
                s->mapCap = s->mapData ? total : 0;
                if (!s->mapData) return 0;
            }
            if ((map_type == PS_D3D_MAP_READ || map_type == PS_D3D_MAP_READ_WRITE) && !s->bc && sub.slice == 0) {
                MTLRegion r = {{0, 0, 0}, {sub.w, sub.h, 1}};
                if (s->isPrivate) {
                    if (clearsConflictWithRes(self, res_id)) drainClearsForRes(self, res_id);
                    BOOL pooled = (total <= PS_BUF_SINGLE_MAX);
                    id<MTLBuffer> tmp = pooled
                        ? acquireBuffer(self, total)
                        : [self->_device newBufferWithLength:total options:MTLResourceStorageModeShared];
                    id<MTLBlitCommandEncoder> enc = tmp ? blitEncoder(self) : nil;
                    if (!enc) {
                        if (pooled && tmp) retireBuffer(self, tmp, total);
                        return 0;
                    }
                    [enc copyFromTexture:t sourceSlice:0 sourceLevel:sub.level
                            sourceOrigin:r.origin sourceSize:r.size
                                toBuffer:tmp destinationOffset:0
                  destinationBytesPerRow:pitch destinationBytesPerImage:total];
                    // Single GPU drain: scene/previous draws + readback blit finish together.
                    finishBatch(self, 1);
                    __builtin_memcpy(s->mapData.mutableBytes, [tmp contents], total);
                    if (pooled) retireBuffer(self, tmp, total);
                } else {
                    finishBatch(self, 1);
                    [t getBytes:s->mapData.mutableBytes bytesPerRow:pitch fromRegion:r mipmapLevel:sub.level];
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
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s) return;
    if (!s->texture || !s->mapData || !s->mapType) return;
    if (s->mapType != PS_D3D_MAP_READ) {
        @autoreleasepool {
            id<MTLTexture> t = (id)s->texture;
            PSSubresInfo sub;
            if (decodeSubres(t, subres ? subres : s->mapSub, &sub)) {
                BOOL is1D = (t.textureType == MTLTextureType1D || t.textureType == MTLTextureType1DArray);
                MTLRegion r = {{0, 0, 0}, {sub.w, is1D ? 1u : sub.h, 1}};
                if (uploadTextureAsync(self, res_id, s, t, r, sub.level, sub.slice,
                                       s->mapData.mutableBytes, s->mapPitch, 0) < 0) {
                    finishBatch(self, 1);
                    if (is1D) {
                        [t replaceRegion:r mipmapLevel:sub.level slice:sub.slice
                               withBytes:s->mapData.mutableBytes bytesPerRow:0 bytesPerImage:0];
                    } else {
                        upload2D(t, s->bc, r, sub.level, sub.slice, s->mapData.mutableBytes, s->mapPitch);
                    }
                }
            }
        }
    }
    s->mapType = 0;
    if (s->mapCap > 65536u) {
        s->mapData = nil;
        s->mapCap = 0;
    }
}

// A blit can read or change the shared backing store asynchronously.
// From the first GPU copy onward both handles use the normal buffer ring.
static void useGPUBuffer(PSMetalD3D11 *self, PSMetalD3D11Slot *s) {
    if (s->constantBytes) {
        if (!s->buffer) {
            uint32_t bw = s->byteWidth ? s->byteWidth : 16u;
            s->buffer = [self->_device newBufferWithBytes:s->constantBytes length:bw options:MTLResourceStorageModeShared];
        }
        s->constantBytes = NULL;
        s->cbData = nil;
        s->ringBatchSeq = 0;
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
    if (s->nativeStamp && !restoreGuestColor(self, s, 0)) return;
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return;
    if (d->texture && s->texture) {
        d->nativeStamp = 0;
        if (self->_gammaTarget == dst_id) self->_gammaTarget = 0;
        markTextureRead(self, d);
        markTextureRead(self, s);
        [enc copyFromTexture:s->texture toTexture:d->texture];
    } else if ((d->buffer || d->constantBytes) && (s->buffer || s->constantBytes)) {
        useGPUBuffer(self, s);
        useGPUBuffer(self, d);
        if (!d->buffer || !s->buffer) return;
        uint32_t dbw = bufByteWidth(self, dst_id), sbw = bufByteWidth(self, src_id);
        uint32_t n = dbw < sbw ? dbw : sbw;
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
    if (s->nativeStamp && !restoreGuestColor(self, s, 0)) return;
    if (d->nativeStamp && !restoreGuestColor(self, d, 1)) return;
    id<MTLBlitCommandEncoder> enc = blitEncoder(self);
    if (!enc) return;
    if (d->texture && s->texture) {
        PSSubresInfo si, di;
        if (decodeSubres((id)s->texture, src_sub, &si) && decodeSubres((id)d->texture, dst_sub, &di)) {
            MTLOrigin so = src_box ? (MTLOrigin){src_box->left, src_box->top, src_box->front} : (MTLOrigin){0, 0, 0};
            MTLSize sz = src_box
                ? (MTLSize){src_box->right - src_box->left, src_box->bottom - src_box->top, src_box->back - src_box->front}
                : (MTLSize){si.w, si.h, si.d};
            if (sz.width && sz.height && sz.depth &&
                so.x + sz.width <= si.w && so.y + sz.height <= si.h && so.z + sz.depth <= si.d) {
                if (self->_gammaTarget == dst_id) self->_gammaTarget = 0;
                markTextureRead(self, d);
                markTextureRead(self, s);
                [enc copyFromTexture:s->texture sourceSlice:si.slice sourceLevel:si.level
                        sourceOrigin:so sourceSize:sz
                           toTexture:d->texture destinationSlice:di.slice destinationLevel:di.level
                   destinationOrigin:(MTLOrigin){dx, dy, dz}];
            }
        }
    } else if ((d->buffer || d->constantBytes) && (s->buffer || s->constantBytes)) {
        uint32_t sbw = bufByteWidth(self, src_id), dbw = bufByteWidth(self, dst_id);
        uint32_t so = src_box ? src_box->left : 0;
        uint32_t sz = src_box ? (src_box->right - src_box->left) : sbw;
        if (sz && so <= sbw && sz <= sbw - so && dx <= dbw && sz <= dbw - dx) {
            useGPUBuffer(self, s);
            useGPUBuffer(self, d);
            if (!d->buffer || !s->buffer) return;
            [enc copyFromBuffer:s->buffer sourceOffset:so toBuffer:d->buffer destinationOffset:dx size:sz];
        }
    }
}

// Load actions can absorb clears only when the very next draw uses those
// exact views. Copies, readbacks, presentation and view destruction drain them.
// Only attach stencilAttachment when stencil is active/cleared so Apple Silicon
// TBDR skips loading and storing the separate stencil plane on depth-only passes,
// and only attach visibilityResultBuffer on passes with an active occlusion query.
static void beginPass(PSMetalD3D11 *self, const PSMetalTargets *targets,
                      const PSMetalClears *clear, BOOL wantStencil, id<MTLTexture> nativeColor,
                      BOOL captureMotion) {
    endBlit(self);
    @autoreleasepool {
        MTLRenderPassDescriptor *rp = self->_passDesc;
        unsigned prevColors = self->_passColorMask;
        unsigned nextColors = 0;
        __unsafe_unretained id<MTLTexture> extent = nil;
        __unsafe_unretained PSMetalD3D11Slot *rtvSlots[PS_D3D11_MAX_RTV] = {0};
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
            rtvSlots[i] = rv;
            __unsafe_unretained id<MTLTexture> color = nativeColor && !i ? nativeColor : rv->texture;
            if (!extent) extent = color;
            nextColors |= (1u << i);
            const float *rgba = PSMetalClearColor(clear, targets->rtv[i]);
            MTLRenderPassColorAttachmentDescriptor *ca = rp.colorAttachments[i];
            ca.texture = color;
            ca.loadAction = rgba ? MTLLoadActionClear : MTLLoadActionLoad;
            ca.storeAction = MTLStoreActionUnknown;
            if (rgba) ca.clearColor = (MTLClearColor){rgba[0],rgba[1],rgba[2],rgba[3]};
        }
        if (captureMotion) {
            MTLRenderPassColorAttachmentDescriptor *ca = rp.colorAttachments[1];
            ca.texture = self->_objectMotion;
            ca.loadAction = self->_objectsWritten ? MTLLoadActionLoad : MTLLoadActionClear;
            ca.clearColor = (MTLClearColor){0,0,0,0};
            ca.storeAction = MTLStoreActionUnknown;
            nextColors |= 2u;
        }
        self->_passColorMask = nextColors;
        self->_passColorDiscardMask = 0;
        __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, targets->dsv);
        BOOL nextDepth = (dv && dv->texture != nil);
        BOOL nextStencil = nextDepth && wantStencil &&
                           (dv->pixelFormat == MTLPixelFormatDepth32Float_Stencil8);
        if (nextDepth) {
            if (!extent) extent = dv->texture;
            const PSMetalDepthClear *dc = PSMetalClearDepth(clear, targets->dsv);
            unsigned flags = dc ? dc->flags : 0u;
            MTLRenderPassDepthAttachmentDescriptor *da = rp.depthAttachment;
            da.texture = dv->texture;
            da.loadAction = (flags & PS_D3D_CLEAR_DEPTH) ? MTLLoadActionClear : MTLLoadActionLoad;
            da.storeAction = MTLStoreActionUnknown;
            if (flags & PS_D3D_CLEAR_DEPTH) da.clearDepth = dc->depth;
            if (nextStencil) {
                MTLRenderPassStencilAttachmentDescriptor *sa = rp.stencilAttachment;
                sa.texture = dv->texture;
                sa.loadAction = (flags & PS_D3D_CLEAR_STENCIL) ? MTLLoadActionClear : MTLLoadActionLoad;
                sa.storeAction = MTLStoreActionUnknown;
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
        self->_passDepthDiscard = 0;
        self->_passStencilDiscard = 0;
        // Attach visibilityResultBuffer on depth passes so occlusion queries never
        // force mid-pass TBDR store+reload splits, while depthless post-process/UI
        // passes still omit it.
        BOOL nextVis = (nextDepth || self->_activeOcclusion != 0);
        if (nextVis != self->_passHasVis) {
            rp.visibilityResultBuffer = nextVis ? self->_visBuf : nil;
            self->_passHasVis = nextVis;
        }
        if (!extent) return;
        id<MTLCommandBuffer> cb = batch(self);
        if (!cb) return;
        for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i)
            if (rtvSlots[i]) markTextureRead(self, rtvSlots[i]);
        if (nextDepth) markTextureRead(self, dv);
        self->_render = (id<MTLRenderCommandEncoder>)[cb renderCommandEncoderWithDescriptor:rp];
        if (!self->_render) return;
        if (self->_activeOcclusion) {
            __unsafe_unretained PSMetalD3D11Slot *qs = slotOf(self, self->_activeOcclusion);
            if (qs) [self->_render setVisibilityResultMode:MTLVisibilityResultModeCounting
                                                    offset:(NSUInteger)qs->visSlot * 8u];
        }
        self->_targets = *targets;
        self->_nativePass = nativeColor != nil;
        self->_motionPass = captureMotion;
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
    uint8_t done[PS_METAL_MAX_RTV_CLEARS] = {0};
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
        PSMetalClears batchClear;
        PSMetalResetClears(&batchClear);
        PSHandleId usedRes[PS_D3D11_MAX_RTV] = {0};
        unsigned n = 0;
        for (unsigned j = i; j < clear->count && n < PS_D3D11_MAX_RTV; ++j) {
            if (done[j]) continue;
            __unsafe_unretained PSMetalD3D11Slot *cj = slotOf(self, clear->colors[j].view);
            if (!cj || !cj->texture) { done[j] = 1; continue; }
            if (cj->texture.width != w || cj->texture.height != h) continue;
            PSHandleId res = resOfView(self, clear->colors[j].view);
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
            BOOL wantStencil = (batchClear.depthCount &&
                                (batchClear.depths[0].flags & PS_D3D_CLEAR_STENCIL) != 0);
            beginPass(self, &targets, &batchClear, wantStencil, nil, 0);
            endPass(self);
        }
    }
    for (unsigned d = 0; d < clear->depthCount; ++d) {
        if (dsvDone[d]) continue;
        PSMetalTargets targets = {.dsv = clear->depths[d].dsv};
        PSMetalClears depthOnly;
        PSMetalResetClears(&depthOnly);
        depthOnly.depths[0] = clear->depths[d];
        depthOnly.depthCount = 1;
        BOOL wantStencil = (depthOnly.depths[0].flags & PS_D3D_CLEAR_STENCIL) != 0;
        beginPass(self, &targets, &depthOnly, wantStencil, nil, 0);
        endPass(self);
    }
}

static void drainClears(PSMetalD3D11 *self) {
    if (!PSMetalHasPendingClears(&self->_clears)) return;
    PSMetalClears all = self->_clears;
    PSMetalResetClears(&self->_clears);
    drainClearsSubset(self, &all);
}

static void bkClearRTV(void *u, PSHandleId rtv_id, const float rgba[4]) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!rtv_id || !rgba) return;
    PSHandleId color = resOfView(self, rtv_id);
    __unsafe_unretained PSMetalD3D11Slot *res = slotOf(self, color);
    if (res) res->nativeStamp = 0;
    if (self->_gammaTarget == color) self->_gammaTarget = 0;
    if (self->_render && targetsUseRes(self, &self->_targets, color)) {
        // Immediate full-view clear overwrites this attachment before any read: skip TBDR store.
        for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i) {
            if (self->_targets.rtv[i] == rtv_id) self->_passColorDiscardMask |= (uint8_t)(1u << i);
        }
        endPass(self);
    }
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
    if (self->_render && targetsUseRes(self, &self->_targets, resOfView(self, dsv_id))) {
        if (self->_targets.dsv == dsv_id) {
            if (flags & PS_D3D_CLEAR_DEPTH) self->_passDepthDiscard = 1;
            if (flags & PS_D3D_CLEAR_STENCIL) self->_passStencilDiscard = 1;
        }
        endPass(self);
    }
    if (!PSMetalQueueDepth(&self->_clears, dsv_id, flags, depth, stencil)) {
        drainClears(self);
        PSMetalQueueDepth(&self->_clears, dsv_id, flags, depth, stencil);
    }
}

static void bkBeginQuery(void *u, PSHandleId hid, uint32_t query_type) {
    if (query_type != 1u) return;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!self->_visBuf || !self->_visBytes) return;
    if (self->_activeOcclusion && self->_activeOcclusion != hid && self->_render && self->_passHasVis) {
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
    if (self->_render && self->_passHasVis) {
        [self->_render setVisibilityResultMode:MTLVisibilityResultModeCounting
                                        offset:(NSUInteger)slot * 8u];
    }
}

static void bkEndQuery(void *u, PSHandleId hid, uint32_t query_type) {
    if (query_type != 1u) return;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (self->_activeOcclusion == hid) {
        if (self->_render && self->_passHasVis)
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
            if (e->SemanticIndex!=attr->semantic_index || !PSSemanticEq(e->SemanticName,attr->name)) continue;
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
static void finalizeResolvedShader(PSMetalD3D11 *self, PSMetalD3D11Slot *slot,
                                   PSShaderJob *job, PSHandleId hid) {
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

static void resolveShaderPair(PSMetalD3D11 *self,
                              __unsafe_unretained PSMetalD3D11Slot *vs, PSHandleId vsId,
                              __unsafe_unretained PSMetalD3D11Slot *ps, PSHandleId psId) {
    PSShaderJob *vj = (vs && vs->shader) ? vs->shader : nil;
    PSShaderJob *pj = (ps && ps->shader) ? ps->shader : nil;
    if (!vj && !pj) return;

    BOOL vPending = vj && !__atomic_load_n(&vj->done, __ATOMIC_ACQUIRE);
    BOOL pPending = pj && !__atomic_load_n(&pj->done, __ATOMIC_ACQUIRE);
    if (vPending || pPending) {
        if (vPending) vj.queuePriority = NSOperationQueuePriorityVeryHigh;
        if (pPending) pj.queuePriority = NSOperationQueuePriorityVeryHigh;
        double start = CACurrentMediaTime();
        // Claim any unclaimed stage right away so if a worker already claimed VS,
        // the render thread compiles PS in parallel before waiting on VS!
        if (vPending) compileShaderJob(vj);
        if (pPending && pj != vj) compileShaderJob(pj);
        if (vPending && !__atomic_load_n(&vj->done, __ATOMIC_ACQUIRE)) {
            [vj->ready lock];
            while (!__atomic_load_n(&vj->done, __ATOMIC_ACQUIRE))
                [vj->ready wait];
            [vj->ready unlock];
        }
        if (pPending && !__atomic_load_n(&pj->done, __ATOMIC_ACQUIRE)) {
            [pj->ready lock];
            while (!__atomic_load_n(&pj->done, __ATOMIC_ACQUIRE))
                [pj->ready wait];
            [pj->ready unlock];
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
    if (vj) finalizeResolvedShader(self, vs, vj, vsId);
    if (pj) finalizeResolvedShader(self, ps, pj, psId);
}

static void enqueueArchivePso(PSMetalD3D11 *self, MTLRenderPipelineDescriptor *pd) {
    if (!self->_archiveQueue || !self->_writeArchive || !self->_archiveURL) return;
    if (__atomic_load_n(&self->_archivePending, __ATOMIC_RELAXED) >= PS_PSO_CACHE_MAX) return;
    MTLRenderPipelineDescriptor *copy = [pd copy];
    if (!copy) return;
    copy.binaryArchives = nil;
    // Defer background archive writes until a quiet frame (0 PSO builds) so
    // cold bursts never compete for compiler cores.
    self->_archiveQueue.suspended = 1;
    PSArchiveOp *op = [PSArchiveOp new];
    op->owner = self;
    op->desc = copy;
    __atomic_add_fetch(&self->_archivePending, 1, __ATOMIC_RELAXED);
    [self->_archiveQueue addOperation:op];
}

static BOOL getOrBuildPso(
    __unsafe_unretained PSMetalD3D11 *self, const PSD3D11PipelineState *st, PSHandleId depthView, BOOL wantStencil,
    __unsafe_unretained id<MTLFunction> motionVS, __unsafe_unretained id<MTLFunction> motionPS,
    __unsafe_unretained PSMetalD3D11Slot *vs,
    __unsafe_unretained PSMetalD3D11Slot *ps,
    const PSDxbcShaderInfo *info,
    __unsafe_unretained id<MTLRenderPipelineState> *psoOut,
    unsigned *streamsOut) {
    if ((vs && vs->shader) || (ps && ps->shader))
        resolveShaderPair(self, vs, st->vs, ps, st->ps);
    if (!vs || !vs->function) { ++self->_drawFailures.vertex; return 0; }
    if (st->ps && (!ps || !ps->function)) { ++self->_drawFailures.fragment; return 0; }

    PSPsoKey key = {0};
    __unsafe_unretained PSMetalD3D11Slot *il = info->vs_input_count ? slotOf(self, st->input_layout) : nil;
    *streamsOut = 0;
    if (il) {
        *streamsOut = PSPsoActiveInputMask(&vs->vertexStreams, &self->_canonLayouts, il->canonId, info);
        PSPsoSetInputs(&key, il->canonId, *streamsOut, st->vb_stride);
    }
    __unsafe_unretained PSMetalD3D11Slot *bs = st->blend_state ? slotOf(self, st->blend_state) : nil;
    key.vs = vs->canonId ? vs->canonId : st->vs;
    key.ps = ps ? (ps->canonId ? ps->canonId : st->ps) : 0u;
    key.blend = bs ? bs->canonId : 0u;
    for (uint32_t i = 0; i < PS_D3D11_MAX_RTV && i < st->rtv_count; ++i) {
        __unsafe_unretained PSMetalD3D11Slot *rv = slotOf(self, st->rtv[i]);
        key.rtv_fmt[i] = rv ? rv->pixelFormat : 0;
    }
    if (motionPS) key.rtv_fmt[1] = MTLPixelFormatRGBA16Float;
    __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, depthView);
    key.dsv_fmt = dv ? dv->pixelFormat : 0;
    key.stencil_fmt = (wantStencil && key.dsv_fmt == MTLPixelFormatDepth32Float_Stencil8)
        ? key.dsv_fmt : 0;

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
        pd.vertexFunction = motionVS ? motionVS : vs->function;
        pd.fragmentFunction = motionPS ? motionPS : (ps ? ps->function : nil);
        if (info->vs_input_count) {
            MTLVertexDescriptor *vd = *streamsOut
                ? makeLayout(&self->_canonLayouts.items[key.layout - 1u], info, &key) : nil;
            if (!vd) {
                ++self->_drawFailures.pipeline;
                setFailure(self, [NSString stringWithFormat:@"Layout %u incompatible with VS %u", st->input_layout, st->vs]);
                return 0;
            }
            pd.vertexDescriptor=vd;
        }
        const PSD3D11BlendDesc *blendDesc = (bs && bs->canonId && bs->canonId <= self->_canonBlends.count)
            ? &self->_canonBlends.items[bs->canonId - 1u]
            : PSD3D11GetBlendDesc(&self->_rt, st->blend_state);
        if (blendDesc) pd.alphaToCoverageEnabled = blendDesc->AlphaToCoverageEnable != 0;
        for (unsigned i=0;i<PS_D3D11_MAX_RTV;i++) {
            if (!key.rtv_fmt[i]) continue;
            pd.colorAttachments[i].pixelFormat=key.rtv_fmt[i];
            if (motionPS && i == 1) continue; // Never blend or mask raw motion.
            if (blendDesc) applyBlend(pd.colorAttachments[i], &blendDesc->RenderTarget[blendDesc->IndependentBlendEnable ? i : 0]);
        }
        if (key.dsv_fmt) {
            pd.depthAttachmentPixelFormat = key.dsv_fmt;
            if (key.stencil_fmt) pd.stencilAttachmentPixelFormat = key.stencil_fmt;
        }
        NSError *err = nil;
        double start = CACurrentMediaTime();
        BOOL archiveHit = 0;
        // _readArchive is immutable for the entire session: zero lock contention!
        if (self->_readArchiveArray) {
            pd.binaryArchives = self->_readArchiveArray;
            pso = [(id<MTLDevice>)self->_device
                newRenderPipelineStateWithDescriptor:pd
                                             options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                          reflection:NULL
                                               error:&err];
            if (pso) {
                archiveHit = 1;
                ++self->_archiveHits;
            } else {
                pd.binaryArchives = nil;
                err = nil;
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

static void bindStageCb(__unsafe_unretained PSMetalD3D11 *self, __unsafe_unretained id<MTLRenderCommandEncoder> enc,
                        PSEncoderBindings *bindings, unsigned stage, unsigned i,
                        __unsafe_unretained PSMetalD3D11Slot *cbSlot) {
    // The slot, renderer and current batch own these buffers throughout
    // encoding. Only consult a borrowed ring pointer in its original batch.
    __unsafe_unretained id<MTLBuffer> buf = nil;
    uint32_t off = 0;
    if (cbSlot && cbSlot->constantBytes) {
        if (cbSlot->ringBatchSeq == self->_batchSeq) {
            buf = cbSlot->ringBuf;
            off = cbSlot->ringOffset;
        } else {
            uint8_t *dst = reserveStage(self, &self->_curStage, cbSlot->byteWidth, &off);
            if (dst) {
                __builtin_memcpy(dst, cbSlot->constantBytes, cbSlot->byteWidth);
                buf = self->_curStage.slab;
                cbSlot->ringBuf = buf;
                cbSlot->ringOffset = off;
                cbSlot->ringBatchSeq = self->_batchSeq;
            }
        }
    } else if (cbSlot) {
        buf = cbSlot->buffer;
    }
    uint64_t stamp = buf ? cbSlot->bindingStamp : 1;
    if (!buf) buf = self->_zeroConstants;
    int diff = PSCbBindChanged(bindings, stage, i, stamp, (uintptr_t)(__bridge void *)buf, off);
    if (diff == PS_BIND_BUFFER) {
        if (stage == 0) [enc setVertexBuffer:buf offset:off atIndex:i];
        else [enc setFragmentBuffer:buf offset:off atIndex:i];
    } else if (diff == PS_BIND_OFFSET) {
        if (stage == 0) [enc setVertexBufferOffset:off atIndex:i];
        else [enc setFragmentBufferOffset:off atIndex:i];
    }
}

static id<MTLTexture> makePrivateTex2D(id<MTLDevice> dev, NSUInteger fmt,
                                       uint32_t w, uint32_t h, NSUInteger usage) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = MTLTextureType2D;
    td.pixelFormat = fmt;
    td.width = w;
    td.height = h;
    td.depth = 1;
    td.mipmapLevelCount = 1;
    td.arrayLength = 1;
    td.storageMode = MTLStorageModePrivate;
    td.usage = usage;
    return [dev newTextureWithDescriptor:td];
}

static BOOL ensureTemporalScaler(PSMetalD3D11 *self, uint32_t sceneW, uint32_t sceneH) {
    if (!self->_temporalRequested || !self->_temporalSupported || !self->_temporalMotionCS) {
        self->_temporal.scalerReady = 0;
        return 0;
    }
    uint32_t activeW = self->_rt.display_width;
    uint32_t activeH = self->_rt.display_height;
    uint32_t outW = self->_outputWidth;
    uint32_t outH = self->_outputHeight;
    if (!PSMetalTemporalConfigValid(sceneW, sceneH, activeW, activeH, outW, outH,
                                    self->_temporalMinScale, self->_temporalMaxScale)) {
        self->_temporal.scalerReady = 0;
        return 0;
    }
    if (self->_temporalScaler &&
        self->_temporalInW == sceneW && self->_temporalInH == sceneH &&
        self->_temporalOutW == outW && self->_temporalOutH == outH) {
        self->_temporal.scalerReady = 1;
        return 1;
    }
    @autoreleasepool {
        MTLFXTemporalScalerDescriptor *desc = [MTLFXTemporalScalerDescriptor new];
        desc.colorTextureFormat = MTLPixelFormatRGBA16Float;
        desc.depthTextureFormat = MTLPixelFormatR32Float;
        desc.motionTextureFormat = MTLPixelFormatRG16Float;
        desc.outputTextureFormat = MTLPixelFormatRGBA16Float;
        desc.inputWidth = sceneW;
        desc.inputHeight = sceneH;
        desc.outputWidth = outW;
        desc.outputHeight = outH;
        desc.inputContentPropertiesEnabled = 1;
        desc.inputContentMinScale = self->_temporalMinScale;
        desc.inputContentMaxScale = self->_temporalMaxScale;
        desc.autoExposureEnabled = 1;
        desc.requiresSynchronousInitialization = 1;

        id<MTLFXTemporalScaler> scaler = [desc newTemporalScalerWithDevice:self->_device];
        if (!scaler) {
            self->_temporalScaler = nil;
            self->_temporal.scalerReady = 0;
            return 0;
        }
        NSUInteger depthUsage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead | scaler.depthTextureUsage;
        NSUInteger motionUsage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead | scaler.motionTextureUsage;
        NSUInteger outHdrUsage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget | scaler.outputTextureUsage;

        id<MTLTexture> dTex = makePrivateTex2D(self->_device, MTLPixelFormatR32Float, sceneW, sceneH, depthUsage);
        id<MTLTexture> mTex = makePrivateTex2D(self->_device, MTLPixelFormatRG16Float, sceneW, sceneH, motionUsage);
        id<MTLTexture> ohTex = makePrivateTex2D(self->_device, MTLPixelFormatRGBA16Float, outW, outH, outHdrUsage);
        if (!dTex || !mTex || !ohTex) {
            self->_temporalScaler = nil;
            self->_temporal.scalerReady = 0;
            return 0;
        }
        self->_temporalScaler = scaler;
        self->_temporalDepthTex = dTex;
        self->_temporalMotionTex = mTex;
        self->_temporalOutHdrTex = ohTex;
        self->_temporalInW = sceneW;
        self->_temporalInH = sceneH;
        self->_temporalOutW = outW;
        self->_temporalOutH = outH;
        self->_temporal.scalerReady = 1;
        PSMetalTemporalResetHistory(&self->_temporal);
        return 1;
    }
}

static BOOL runTemporalUpscale(PSMetalD3D11 *self, id<MTLTexture> hdr) {
    if (!self->_temporalScaler || !hdr || !self->_sceneDepthTex ||
        !self->_temporalDepthTex || !self->_temporalMotionTex || !self->_temporalOutHdrTex)
        return 0;
    // End active render pass, resolve pending clears, and close any open blit encoder
    // before dispatching compute and MetalFX on the same command buffer.
    endPass(self);
    drainClears(self);
    endBlit(self);

    uint32_t activeW = self->_rt.display_width;
    uint32_t activeH = self->_rt.display_height;
    PSMetalCameraReproj reproj = {0};
    const PSMetalCameraPose *prevCam = self->_temporal.prevCam.valid ? &self->_temporal.prevCam : &self->_temporal.currCam;
    if (!PSMetalBuildCameraReproj(&self->_temporal.currCam, prevCam, activeW, activeH,
                                  self->_temporal.jitterX, self->_temporal.jitterY, &reproj)) {
        self->_temporal.resetPending = 1u;
        return 0;
    }
    reproj.prevJitterX = self->_temporal.prevJitterX;
    reproj.prevJitterY = self->_temporal.prevJitterY;
    reproj.useObjects = self->_objectsWritten && !self->_temporal.resetPending;

    @autoreleasepool {
        id<MTLCommandBuffer> cb = batch(self);
        id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
        if (!ce) return 0;
        [ce setComputePipelineState:self->_temporalMotionCS];
        [ce setTexture:self->_sceneDepthTex atIndex:0];
        [ce setTexture:self->_temporalDepthTex atIndex:1];
        [ce setTexture:self->_temporalMotionTex atIndex:2];
        [ce setTexture:reproj.useObjects ? self->_objectMotion : self->_dummyTex[2] atIndex:3];
        [ce setBytes:&reproj length:sizeof(reproj) atIndex:0];
        MTLSize grid = {self->_temporalInW, self->_temporalInH, 1};
        MTLSize group = {16, 16, 1};
        [ce dispatchThreads:grid threadsPerThreadgroup:group];
        [ce endEncoding];

        id<MTLFXTemporalScaler> scaler = self->_temporalScaler;
        scaler.colorTexture = hdr;
        scaler.depthTexture = self->_temporalDepthTex;
        scaler.motionTexture = self->_temporalMotionTex;
        scaler.outputTexture = self->_temporalOutHdrTex;
        scaler.inputContentWidth = activeW;
        scaler.inputContentHeight = activeH;
        scaler.motionVectorScaleX = 1.0f;
        scaler.motionVectorScaleY = 1.0f;
        scaler.jitterOffsetX = self->_temporal.jitterX;
        scaler.jitterOffsetY = self->_temporal.jitterY;
        scaler.depthReversed = 0;
        scaler.preExposure = 1.0f;
        BOOL doReset = self->_temporal.resetPending != 0;
        scaler.reset = doReset;
        [scaler encodeToCommandBuffer:cb];
        self->_motionParams = reproj;
        if (reproj.useObjects) ++self->_temporal.stats.objectFrames;
        if (doReset) self->_temporal.stats.historyResets++;
        self->_temporal.resetPending = 0u;
    }
    return 1;
}

// Borrow the parent under the D3D lock, just like slotOf. Avoid ARC traffic
// for every texture binding on the draw thread.
static inline void *nativeResourcePtr(__unsafe_unretained PSMetalD3D11 *self,
                                      __unsafe_unretained PSMetalD3D11Slot *view) {
    if (!self->_temporalRequested || !view || view->pixelFormat != MTLPixelFormatRGBA8Unorm) return NULL;
    __unsafe_unretained PSMetalD3D11Slot *res = slotOf(self, view->parentRes);
    return res && res->nativeStamp ? (__bridge void *)res : NULL;
}
#define nativeResource(self, view) ((__bridge PSMetalD3D11Slot *)nativeResourcePtr((self), (view)))

static BOOL ensureNativeColor(PSMetalD3D11 *self, PSMetalD3D11Slot *res,
                              uint32_t width, uint32_t height) {
    if (!res->nativeColor) {
        uint32_t w = PSMetalNativeExtent(width, self->_rt.display_width, self->_outputWidth);
        uint32_t h = PSMetalNativeExtent(height, self->_rt.display_height, self->_outputHeight);
        res->nativeColor = makePrivateTex2D(self->_device, MTLPixelFormatRGBA8Unorm, w, h,
                                           MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    }
    return res->nativeColor != nil;
}

static BOOL isSwapchainColor(PSMetalD3D11 *self, PSHandleId color) {
    for (unsigned i = 0; i < PS_D3D11_MAX_SWAPCHAINS; ++i) {
        if (!self->_rt.swapchain_used[i]) continue;
        for (unsigned j = 0; j < PS_D3D11_MAX_BACKBUF; ++j)
            if (self->_rt.swapchain_pool[i].backbuffers[j] == color) return 1;
    }
    return 0;
}

static void bkDraw(void *u, const PSD3D11PipelineState *st, const PSD3D11DrawArgs *args) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) return;
    ++self->_work.draws;
    if (st->topology<1 || st->topology>5) {
        ++self->_drawFailures.topology;
        rejectedDraw(self, st);
        return;
    }
    __unsafe_unretained PSMetalD3D11Slot *vsSlot = slotOf(self, st->vs);
    __unsafe_unretained PSMetalD3D11Slot *psSlot = st->ps ? slotOf(self, st->ps) : nil;
    const PSDxbcShaderInfo *vs = slotReflection(vsSlot);
    const PSDxbcShaderInfo *ps = psSlot ? slotReflection(psSlot) : NULL;
    if (!vs) { ++self->_drawFailures.vertex; rejectedDraw(self, st); return; }
    if (st->ps && !ps) { ++self->_drawFailures.fragment; rejectedDraw(self, st); return; }
    if (!psSlot && !st->dsv) { ++self->_drawFailures.noOutput; rejectedDraw(self, st); return; }

    const PSD3D11DepthStencilDesc *dsDesc = st->ds_state ? PSD3D11GetDSDesc(&self->_rt, st->ds_state) : NULL;
    PSMetalTargets targets = PSMetalDrawTargets(st);
    __unsafe_unretained PSMetalD3D11Slot *rtv0Slot = slotOf(self, targets.rtv[0]);
    __unsafe_unretained PSMetalD3D11Slot *dsvSlot = slotOf(self, targets.dsv);

    // Live First-Experiment telemetry: track Velomap and CMB draw coverage
    // regardless of whether Temporal MetalFX is enabled.
    if (vs->shader_role == PS_DXBC_ROLE_VELOMAP_VS) {
        self->_temporal.stats.velomapDraws++;
        self->_temporal.frameVelomapDraws++;
        if (rtv0Slot && rtv0Slot->texture) {
            self->_velomapLastW = (uint32_t)rtv0Slot->texture.width;
            self->_velomapLastH = (uint32_t)rtv0Slot->texture.height;
        }
    }
    if (ps && ps->shader_role == PS_DXBC_ROLE_CMB_PS) {
        self->_temporal.stats.cmbDraws++;
    }

    // Match depth to the active scene. The tone mapper can sample a different
    // HDR texture after post-processing, so its live t0 is the color authority.
    uint32_t activeW = self->_rt.display_width, activeH = self->_rt.display_height;
    BOOL resolving = self->_temporal.enabled && self->_temporal.currHasWorld &&
                     !self->_temporal.resolvedThisFrame;
    // The capture programs exchange current and previous clip positions.
    // Bind them as a pair so their varying signatures always agree.
    __unsafe_unretained id<MTLFunction> motionVS = nil, motionPS = nil;
    if (resolving && vs->shader_role == PS_DXBC_ROLE_VELOMAP_VS &&
        ps && ps->shader_role == PS_DXBC_ROLE_VELOMAP_PS && rtv0Slot &&
        rtv0Slot->pixelFormat == MTLPixelFormatRGBA8Unorm && psSlot->canonId &&
        psSlot->canonId <= PS_SHADER_SLOTS && vsSlot->canonId && vsSlot->canonId <= PS_SHADER_SLOTS) {
        const PSD3D11Tex2DDesc *td = &self->_rt.objects[rtv0Slot->parentRes].u.tex2d;
        if (PSMetalVelocityTarget(td, st, activeW, activeH)) {
            if (vsSlot->shader || psSlot->shader)
                resolveShaderPair(self, vsSlot, st->vs, psSlot, st->ps);
            __unsafe_unretained PSShaderJob *vj = self->_shaderJobs[vsSlot->canonId - 1u];
            __unsafe_unretained PSShaderJob *pj = self->_shaderJobs[psSlot->canonId - 1u];
            if (vj && pj && vj->motionResult && pj->motionResult) {
                if (!self->_objectMotion)
                    self->_objectMotion = makePrivateTex2D(self->_device, MTLPixelFormatRGBA16Float,
                        td->Width, td->Height, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
                if (self->_objectMotion) {
                    motionVS = vj->motionResult;
                    motionPS = pj->motionResult;
                }
                if (!vsSlot->meshSign) vsSlot->meshSign = (int8_t)PSVelocityMeshSign(vs);
            }
        }
    }
    if (resolving && rtv0Slot && dsvSlot && dsvSlot->texture &&
        rtv0Slot->pixelFormat == MTLPixelFormatRGBA16Float &&
        dsvSlot->pixelFormat == MTLPixelFormatDepth32Float_Stencil8 &&
        self->_sceneDepthTex != dsvSlot->texture) {
        uint32_t w = (uint32_t)dsvSlot->texture.width, h = (uint32_t)dsvSlot->texture.height;
        if (PSMetalSceneExtent(w, h, activeW, activeH) &&
            rtv0Slot->texture.width == w && rtv0Slot->texture.height == h) {
            self->_sceneDepthTex = dsvSlot->texture;
            self->_sceneW = w;
            self->_sceneH = h;
        }
    }

    BOOL nativeDraw = 0;
    BOOL samplesWorld = 0;
    __unsafe_unretained id<MTLTexture> overrideSrv0 = nil;
    __unsafe_unretained PSMetalD3D11Slot *color = nil;
    if (self->_temporalRequested && (self->_outputWidth > activeW || self->_outputHeight > activeH) &&
        rtv0Slot && rtv0Slot->pixelFormat == MTLPixelFormatRGBA8Unorm) {
        PSHandleId dst = rtv0Slot->parentRes;
        color = slotOf(self, dst);
        if (dst == self->_gammaTarget) self->_gammaTarget = 0;
        const PSD3D11Tex2DDesc *td = &self->_rt.objects[dst].u.tex2d;
        if (color && td->Format == PS_FMT_R8G8B8A8_UNORM && td->ArraySize == 1 && td->MipLevels == 1 &&
            PSMetalSceneExtent(td->Width, td->Height, activeW, activeH) &&
            PSMetalCanComposite(st, dsDesc, ps)) {
            __unsafe_unretained PSMetalD3D11Slot *srv0 = (ps->srv_mask & 1u) ? slotOf(self, st->ps_srv[0]) : nil;
            __unsafe_unretained PSMetalD3D11Slot *src = nativeResource(self, srv0);
            samplesWorld = src && self->_temporal.resolvedThisFrame &&
                           src->nativeWorldFrame == self->_temporal.frameIndex;
            // The embedded gamma shader loads by integer position. Only fold
            // the actual native composite -> swapchain edge into presentation.
            if (src && PSMetalGammaDraw(ps) && self->_screenGamma && isSwapchainColor(self, dst)) {
                __unsafe_unretained PSMetalD3D11Slot *lut = slotOf(self, st->ps_srv[1]);
                if (lut && lut->texture) {
                    self->_gammaSource = src->nativeColor;
                    self->_gammaLutTex = lut->texture;
                    self->_gammaTarget = dst;
                    self->_gammaHasWorld = samplesWorld;
                    return;
                }
            }
            BOOL tone = resolving && ps->shader_role == PS_DXBC_ROLE_TONEMAP_PS &&
                        self->_sceneDepthTex && srv0 && srv0->pixelFormat == MTLPixelFormatRGBA16Float &&
                        srv0->texture.width == self->_sceneW && srv0->texture.height == self->_sceneH;
            if (tone && ensureNativeColor(self, color, td->Width, td->Height) &&
                ensureTemporalScaler(self, self->_sceneW, self->_sceneH) &&
                runTemporalUpscale(self, srv0->texture)) {
                overrideSrv0 = self->_temporalOutHdrTex;
                markTextureRead(self, srv0);
            }
            nativeDraw = PSMetalNativeColorDraw(ps, color->nativeStamp != 0, src != nil, overrideSrv0 != nil) &&
                         (color->nativeColor || ensureNativeColor(self, color, td->Width, td->Height));
        }
        // A depth-tested pass must use matching guest dimensions again.
        if (!nativeDraw && color && color->nativeStamp && !restoreGuestColor(self, color, 1)) return;
    }
    if (nativeDraw) targets.dsv = 0;
    BOOL dsvHasStencilFmt = targets.dsv && dsvSlot && dsvSlot->pixelFormat == MTLPixelFormatDepth32Float_Stencil8;
    BOOL drawUsesStencil = dsvHasStencilFmt && dsDesc && dsDesc->StencilEnable;
    BOOL keepPass = self->_render && self->_nativePass == nativeDraw && self->_motionPass == (motionPS != nil) &&
                    PSMetalSameTargets(&self->_targets, &targets) &&
                    !(drawUsesStencil && !self->_passHasStencil) &&
                    !(self->_activeOcclusion && !self->_passHasVis);
    if (!keepPass) endPass(self);
    if (PSMetalHasPendingClears(&self->_clears)) {
        PSMetalClears conflicts;
        if (extractConflictingClears(self, st, vs, ps, keepPass ? NULL : &targets, &conflicts)) {
            drainClearsSubset(self, &conflicts);
            keepPass = 0;
        }
    }
    PSMetalClears passClears;
    unsigned folded = 0;
    BOOL wantStencil = self->_passHasStencil;
    if (!keepPass) {
        folded = PSMetalExtractClears(&self->_clears, &targets, &passClears);
        const PSMetalDepthClear *dc = PSMetalClearDepth(&passClears, targets.dsv);
        wantStencil = dsvHasStencilFmt &&
                      (drawUsesStencil || (dc && (dc->flags & PS_D3D_CLEAR_STENCIL) != 0));
    }

    unsigned vertexStreams;
    __unsafe_unretained id<MTLRenderPipelineState> pso = nil;
    if (!getOrBuildPso(self, st, targets.dsv, wantStencil, motionVS, motionPS, vsSlot, psSlot, vs, &pso, &vertexStreams) || !pso) {
        if (folded) drainClearsSubset(self, &passClears);
        if (!__atomic_load_n(&self->_suspended,__ATOMIC_ACQUIRE)) rejectedDraw(self, st);
        return;
    }

    if (keepPass) {
        ++self->_mergedDraws;
    } else {
        // A menu can begin with a blended glyph over an existing low-res
        // background. A pending full clear or tone map needs no background copy.
        if (nativeDraw && !color->nativeStamp && !overrideSrv0 &&
            !PSMetalClearColor(&passClears, targets.rtv[0]) &&
            !scaleColor(self, color->texture, color->nativeColor)) {
            if (folded) drainClearsSubset(self, &passClears);
            ++self->_drawFailures.encoder;
            rejectedDraw(self, st);
            return;
        }
        beginPass(self, &targets, &passClears, wantStencil, nativeDraw ? color->nativeColor : nil, motionPS != nil);
        if (!self->_render) { ++self->_drawFailures.encoder; rejectedDraw(self, st); return; }
        self->_foldedClears += folded;
    }
    NSUInteger primitive = st->topology - 1;
    __unsafe_unretained id<MTLRenderCommandEncoder> enc = self->_render;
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
    if (targets.dsv) {
        unsigned flags = PSD3D11GetDSVFlags(&self->_rt, targets.dsv);
        if (ds && !ds->dsState[flags]) {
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
    uint64_t rsStamp = rs ? rs->bindingStamp : 1u;
    const PSD3D11Object *rsObj = PSD3D11GetObject(&self->_rt, st->rs_state);
    BOOL scissorEnable = (rsObj && rsObj->kind == PS_OBJ_RS_STATE) ? (rsObj->u.rs.ScissorEnable != 0) : 0;
    if (bindings->rsStamp != rsStamp) {
        PSD3D11RasterizerDesc raster = (rsObj && rsObj->kind == PS_OBJ_RS_STATE) ? rsObj->u.rs :
            (PSD3D11RasterizerDesc){.FillMode=3, .CullMode=3, .DepthClipEnable=1};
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
        if (nativeDraw) {
            double ox, oy, ow, oh;
            PSMetalScaleViewport(st->vp[0].TopLeftX, st->vp[0].TopLeftY,
                                 st->vp[0].Width, st->vp[0].Height,
                                 self->_rt.display_width, self->_rt.display_height,
                                 self->_outputWidth, self->_outputHeight,
                                 &ox, &oy, &ow, &oh);
            vp = (MTLViewport){ox, oy, ow, oh, st->vp[0].MinDepth, st->vp[0].MaxDepth};
        } else {
            vp = (MTLViewport){st->vp[0].TopLeftX, st->vp[0].TopLeftY, st->vp[0].Width, st->vp[0].Height,
                               st->vp[0].MinDepth, st->vp[0].MaxDepth};
        }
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
    if (scissorEnable) {
        if (!st->scissor_count) return;
        if (nativeDraw) {
            uint32_t sx, sy, sw, sh;
            if (!PSMetalScaleScissor(st->scissor[0].left, st->scissor[0].top,
                                     st->scissor[0].right, st->scissor[0].bottom,
                                     self->_rt.display_width, self->_rt.display_height,
                                     self->_outputWidth, self->_outputHeight,
                                     &sx, &sy, &sw, &sh)) return;
            scissor = (MTLScissorRect){sx, sy, sw, sh};
        } else {
            int x=st->scissor[0].left, y=st->scissor[0].top;
            int r=st->scissor[0].right, bottom=st->scissor[0].bottom;
            if (x<0) x=0;
            if (y<0) y=0;
            if (r>(int)self->_passWidth) r=(int)self->_passWidth;
            if (bottom>(int)self->_passHeight) bottom=(int)self->_passHeight;
            if (x>=r || y>=bottom) return;
            scissor = (MTLScissorRect){x,y,r-x,bottom-y};
        }
    }
    uint64_t scArr[4] = {scissor.x, scissor.y, scissor.width, scissor.height};
    if (!bindings->hasScissor || __builtin_memcmp(bindings->scissor, scArr, sizeof scArr) != 0) {
        bindings->hasScissor = 1;
        __builtin_memcpy(bindings->scissor, scArr, sizeof scArr);
        [enc setScissorRect:scissor];
    } else {
        ++bindings->skipped;
    }

    // Stage inline CBs once per command buffer into _curStage and reuse by offset
    // across all passes and VS/PS stages.
    uint32_t mask = vs->cb_mask & ((1u << PS_D3D11_MAX_CB) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        bindStageCb(self, enc, bindings, 0u, i, slotOf(self, st->vs_cb[i]));
    }
    mask = ps ? (ps->cb_mask & ((1u << PS_D3D11_MAX_CB) - 1u)) : 0u;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        bindStageCb(self, enc, bindings, 1u, i, slotOf(self, st->ps_cb[i]));
    }
    if (motionPS && bindings->meshSign != vsSlot->meshSign) {
        float sign = vsSlot->meshSign;
        [enc setFragmentBytes:&sign length:sizeof(sign) atIndex:14];
        bindings->meshSign = vsSlot->meshSign;
    }
    if (ps && ps->has_mip_bias) {
        BOOL isWorldPass = !nativeDraw && dsvSlot && dsvSlot->texture &&
                           (uint32_t)dsvSlot->texture.width >= self->_rt.display_width;
        float bias = (self->_temporal.enabled && self->_temporal.scalerReady && isWorldPass)
            ? self->_temporal.mipBias : 0.0f;
        if (!bindings->hasMipBias || bindings->mipBias != bias) {
            bindings->hasMipBias = 1;
            bindings->mipBias = bias;
            [enc setFragmentBytes:&bias length:sizeof(bias) atIndex:15];
        } else {
            ++bindings->skipped;
        }
    }
    mask = vertexStreams;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *vb = slotOf(self, st->vb[i]);
        if (vb && vb->buffer) {
            int diff = PSVertexBindChanged(bindings, i, vb->bindingStamp, st->vb_offset[i]);
            if (diff == PS_BIND_BUFFER)
                [enc setVertexBuffer:vb->buffer offset:st->vb_offset[i] atIndex:16u+i];
            else if (diff == PS_BIND_OFFSET)
                [enc setVertexBufferOffset:st->vb_offset[i] atIndex:16u+i];
        } else if (bindings->vb[i]) {
            bindings->vb[i] = 0;
            [enc setVertexBuffer:nil offset:0 atIndex:16u+i];
        }
    }
    // Each encoder starts with empty bindings. Its first bind already marks
    // the parent resource as read for the entire command buffer.
    mask = vs->srv_mask & ((1u << PS_D3D11_MAX_SRV) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *vt = slotOf(self, st->vs_srv[i]);
        uint64_t stamp;
        __unsafe_unretained id<MTLTexture> tex = nil;
        if (vt && vt->texture) {
            __unsafe_unretained PSMetalD3D11Slot *native = nativeResource(self, vt);
            stamp = native ? native->nativeStamp : vt->bindingStamp;
            tex = native ? native->nativeColor : vt->texture;
        } else {
            tex = dummyForSrv(self, vs, i, &stamp);
        }
        if (PSBindChanged(bindings, &bindings->textures[0][i], stamp)) {
            if (vt && vt->texture) markTextureRead(self, vt);
            [enc setVertexTexture:tex atIndex:i];
        }
    }
    mask = ps ? (ps->srv_mask & ((1u << PS_D3D11_MAX_SRV) - 1u)) : 0u;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *pt = slotOf(self, st->ps_srv[i]);
        uint64_t stamp;
        __unsafe_unretained id<MTLTexture> tex = nil;
        if (i == 0 && overrideSrv0) {
            tex = overrideSrv0;
            stamp = 0xffffffffffffffffull;
        } else if (pt && pt->texture) {
            __unsafe_unretained PSMetalD3D11Slot *native = nativeResource(self, pt);
            stamp = native ? native->nativeStamp : pt->bindingStamp;
            tex = native ? native->nativeColor : pt->texture;
        } else {
            tex = dummyForSrv(self, ps, i, &stamp);
        }
        if (PSBindChanged(bindings, &bindings->textures[1][i], stamp)) {
            if (!(i == 0 && overrideSrv0) && pt && pt->texture) markTextureRead(self, pt);
            [enc setFragmentTexture:tex atIndex:i];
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
        } else return;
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
    if (motionPS && args->count && args->instance_count) {
        self->_objectsWritten = 1;
        if (vsSlot->meshSign < 0) ++self->_temporal.stats.skinnedDraws;
        else ++self->_temporal.stats.rigidDraws;
    }
    if (nativeDraw && args->count && args->instance_count) {
        if (!color->nativeStamp) {
            color->nativeStamp = ++self->_bindingSerial;
            color->nativeWorldFrame = 0;
        }
        if (overrideSrv0) {
            self->_temporal.resolvedThisFrame = 1u;
            ++self->_temporal.stats.temporalResolves;
        }
        if (overrideSrv0 || samplesWorld) color->nativeWorldFrame = self->_temporal.frameIndex;
        if (ps->shader_role == PS_DXBC_ROLE_UI_PS) ++self->_temporal.stats.nativeUIDraws;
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
        [(id<MTLTexture>)tex replaceRegion:region mipmapLevel:0 slice:0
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
    PSMetalD3D11Slot *bb = slotOf(self, backbuf_id);
    id<MTLTexture> bbTex = (bb && bb->texture) ? bb->texture : nil;
    unsigned bw = bbTex ? (unsigned)bbTex.width : 0u;
    unsigned bh = bbTex ? (unsigned)bbTex.height : 0u;
    // Submit all off-screen scene draws and queued texture uploads BEFORE blocking
    // on _inFlight / nextDrawable so GPU work overlaps with the ~14-16 ms VSync wait
    // and _batch/_uploadBatch stay clean while g_d3d_lock is released.
    BOOL hadScene = (self->_batch != nil);
    if (self->_uploadBatch || self->_batch) commitBatchInternal(self, 0, 0, 1);
    // Bound in-flight frames to 2 on the GPU queue while keeping CAMetalLayer's
    // default 3 drawables, so iOS CoreAnimation sustains 60 Hz without letting
    // the CPU race 3 frames ahead of the screen. Release g_d3d_lock across the
    // VSync / drawable wait so streaming workers never stall or priority-boost
    // P-cores during the ~12-16 ms idle window, and exclude VSync sleep from D3D CPU time.
#ifdef PS_AOT
    PSRecompD3DBeginWait();
#endif
    double inFlightWait = 0.0;
    [self->_submission lock];
    if ((self->_paused || self->_inFlight >= 2u) &&
        !__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) {
        BOOL wasPaused = self->_paused;
        double w0 = CACurrentMediaTime();
        while ((self->_paused || self->_inFlight >= 2u) &&
               !__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) {
            if (self->_paused) wasPaused = 1;
            [self->_submission wait];
        }
        if (!wasPaused) inFlightWait = CACurrentMediaTime() - w0;
    }
    if (__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) {
        [self->_submission unlock];
#ifdef PS_AOT
        PSRecompD3DEndWait();
#endif
        return 1;
    }
    ++self->_inFlight;
    [self->_submission unlock];
    @autoreleasepool {
        double request=CACurrentMediaTime();
        id<CAMetalDrawable> drawable=[self->_output nextDrawable];
        double acquired=CACurrentMediaTime();
#ifdef PS_AOT
        PSRecompD3DEndWait();
#endif
        if (inFlightWait > 0.0) self->_work.waits += inFlightWait;
        unsigned dw=0, dh=0;
        BOOL presenting = drawable && bbTex && self->_screen;
        if (presenting) {
            dw=(unsigned)drawable.texture.width;
            dh=(unsigned)drawable.texture.height;
            BOOL movie = PSMoviePresent(uploadMovie, u) && self->_moviePlanes[0];
            unsigned mode = __atomic_load_n(&self->_motionView, __ATOMIC_RELAXED);
            BOOL gammaReady = self->_gammaTarget == backbuf_id && self->_gammaSource && self->_gammaLutTex;
            PSMetalPresentPass screenPass = PSMetalChoosePresentPass(movie, mode && self->_motionScreen,
                self->_temporal.resolvedThisFrame, gammaReady);
            // Use the same current color image behind MV as normal presentation.
            // The gamma source is only valid for its own swapchain target.
            __unsafe_unretained id<MTLTexture> screenColor = gammaReady ? self->_gammaSource :
                (bb->nativeStamp ? bb->nativeColor : bbTex);
            unsigned sources = 0;
            if (!movie && self->_temporal.resolvedThisFrame) {
                sources = PSMotionHasCamera;
                if (self->_motionParams.useObjects) sources |= PSMotionHasObjects;
            }
            __atomic_store_n(&self->_motionSources, sources, __ATOMIC_RELAXED);
            endBlit(self);
            MTLRenderPassDescriptor *pass = self->_presentPassDesc;
            pass.colorAttachments[0].texture=drawable.texture;
            pass.colorAttachments[0].loadAction=movie ? MTLLoadActionClear : MTLLoadActionDontCare;
            if (movie) pass.colorAttachments[0].clearColor=(MTLClearColor){0,0,0,1};
            pass.colorAttachments[0].storeAction=MTLStoreActionStore;
            id<MTLCommandBuffer> cb=batch(self);
            id<MTLRenderCommandEncoder> enc=(id<MTLRenderCommandEncoder>)[cb renderCommandEncoderWithDescriptor:pass];
            pass.colorAttachments[0].texture = nil;
            if (screenPass == PSMetalPresentMovie) {
                // The original movie is always 16:9, including in Wide mode.
                double scale=__builtin_fmin((double)dw/PS_MOVIE_W,(double)dh/PS_MOVIE_H);
                double w=PS_MOVIE_W*scale, h=PS_MOVIE_H*scale;
                [enc setViewport:(MTLViewport){(dw-w)*0.5,(dh-h)*0.5,w,h,0,1}];
                [enc setRenderPipelineState:self->_movieScreen];
                for (unsigned i=0; i<3; i++) [enc setFragmentTexture:self->_moviePlanes[i] atIndex:i];
            } else if (screenPass == PSMetalPresentMotion) {
                self->_motionParams.debugView = mode;
                [enc setRenderPipelineState:self->_motionScreen];
                [enc setFragmentTexture:screenColor atIndex:0];
                [enc setFragmentTexture:self->_temporalDepthTex atIndex:1];
                [enc setFragmentTexture:self->_temporalMotionTex atIndex:2];
                [enc setFragmentTexture:self->_motionParams.useObjects ? self->_objectMotion : self->_dummyTex[2] atIndex:3];
                [enc setFragmentBytes:&self->_motionParams length:sizeof(self->_motionParams) atIndex:0];
                ++self->_temporal.stats.motionViews;
                if (!gammaReady || !self->_gammaHasWorld) ++self->_temporal.stats.motionViewsOutsideGamma;
            } else {
                if (self->_moviePlanes[0]) for (unsigned i=0; i<3; i++) self->_moviePlanes[i]=nil;
                if (screenPass == PSMetalPresentGamma) {
                    [enc setRenderPipelineState:self->_screenGamma];
                    [enc setFragmentTexture:self->_gammaLutTex atIndex:1];
                    ++self->_temporal.stats.gammaFolded;
                } else {
                    [enc setRenderPipelineState:self->_screen];
                }
                [enc setFragmentTexture:screenColor atIndex:0];
            }
            if (!movie && gammaReady && self->_gammaHasWorld) ++self->_temporal.stats.worldComposites;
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
            // 15 ms sits cleanly between ProMotion 80 Hz (12.5 ms) and 60 Hz (16.67 ms),
            // locking steady 60 Hz presentation without slipping to 48 Hz on sub-ms jitter.
            [cb presentDrawable:drawable afterMinimumDuration:0.015];
        } else ++self->_missed;
        drainClears(self);
        commitBatchInternal(self, 0, 1, !hadScene);
        self->_sceneDepthTex = nil;
        self->_gammaSource = nil;
        self->_gammaLutTex = nil;
        self->_gammaTarget = 0;
        self->_objectsWritten = 0;
        PSMetalTemporalEndFrame(&self->_temporal);
        if (self->_work.builds == 0) {
            if (self->_quietBuildFrames < 30u) ++self->_quietBuildFrames;
            if (self->_archiveQueue && self->_archiveQueue.suspended && self->_quietBuildFrames >= 15u)
                self->_archiveQueue.suspended = 0;
        } else {
            self->_quietBuildFrames = 0;
        }
        NSInteger thermal = -1;
        if (presenting && (self->_scheduled == 1 || !(self->_scheduled & 127u))) {
            thermal = [NSProcessInfo processInfo].thermalState;
            NSInteger want = (thermal >= 1) ? 2 : self->_compilerMaxOps;
            if (self->_compiler.maxConcurrentOperationCount != want)
                self->_compiler.maxConcurrentOperationCount = want;
        }
        double submitted=CACurrentMediaTime();
        @synchronized(self) {
            PSTimingAdd(&self->_timing.drawable,acquired-request);
            self->_work.drawable += acquired - request;
            if (presenting) {
                self->_backWidth = bw; self->_backHeight = bh;
                self->_drawableWidth = dw; self->_drawableHeight = dh;
                if (!PSMetalDrawableMatches(self->_outputWidth, self->_outputHeight, dw, dh))
                    ++self->_timing.drawableMismatches;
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
                if (thermal >= 0) PSTimingThermal(&self->_timing, (unsigned)thermal);
                self->_work = (PSFrameCost){0};
            } else {
                self->_work = (PSFrameCost){0};
            }
        }
    }
    return 1;
}

static void serializeArchivesNow(PSMetalD3D11 *s) {
    if (!s) return;
    NSFileManager *fm = [NSFileManager defaultManager];
    os_unfair_lock_lock(&s->_archiveLock);
    if (s->_archiveDirty && s->_writeArchive && s->_archiveURL && s->_archiveTmpURL) {
        NSError *err = nil;
        [fm removeItemAtURL:s->_archiveTmpURL error:NULL];
        if ([s->_writeArchive serializeToURL:s->_archiveTmpURL error:&err]) {
            [fm removeItemAtURL:s->_archiveURL error:NULL];
            if ([fm moveItemAtURL:s->_archiveTmpURL toURL:s->_archiveURL error:&err]) {
                s->_archiveDirty = 0;
                s->_archiveUnsaved = 0;
            } else {
                [fm removeItemAtURL:s->_archiveTmpURL error:NULL];
            }
        }
    }
    if (s->_shaderDiskDirty && s->_shaderDiskBuf && s->_shaderCacheURL) {
        NSError *err = nil;
        if ([s->_shaderDiskBuf writeToURL:s->_shaderCacheURL options:1u error:&err]) {
            s->_shaderDiskDirty = 0;
        }
    }
    os_unfair_lock_unlock(&s->_archiveLock);
}

static void releaseTemporalTargets(PSMetalD3D11 *self) {
    self->_objectMotion = nil;
    self->_temporalScaler = nil;
    self->_temporalDepthTex = nil;
    self->_temporalMotionTex = nil;
    self->_temporalOutHdrTex = nil;
    self->_sceneDepthTex = nil;
    self->_objectsWritten = 0;
    __atomic_store_n(&self->_motionSources, 0, __ATOMIC_RELAXED);
}

// UIKit owns the pending completion, while the guest owns all GPU state.
- (void)requestWidth:(uint32_t)width height:(uint32_t)height completion:(void (^)(BOOL))completion {
    if (_resizeCompletion || !PSD3D11RequestDisplaySize(&_rt, width, height)) {
        completion(0);
        return;
    }
    _resizeCompletion = completion;
}
- (void)didResize:(NSNumber *)result {
    void (^completion)(BOOL) = _resizeCompletion;
    _resizeCompletion = nil;
    if (completion) completion(result.longLongValue != 0);
}
static void bkDisplayChanged(void *u, int applied) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    @autoreleasepool {
        if (applied) {
            releaseTemporalTargets(self);
            uint32_t w = self->_rt.display_width, h = self->_rt.display_height;
            if (!self->_temporalRequested) {
                self->_outputWidth = w;
                self->_outputHeight = h;
            }
            PSMetalTemporalConfigure(&self->_temporal, w, h, self->_outputWidth, self->_outputHeight,
                                     self->_temporalMotionCS != nil, self->_temporalMinScale, self->_temporalMaxScale);
            if (!self->_temporal.enabled) [self setMotionView:PSMotionOff];
        }
        [self performSelectorOnMainThread:@selector(didResize:) withObject:[NSNumber numberWithBool:applied]
                            waitUntilDone:0];
    }
}

- (instancetype)initWithDevice:(id<MTLDevice>)device width:(uint32_t)width height:(uint32_t)height
                   outputWidth:(uint32_t)outputWidth outputHeight:(uint32_t)outputHeight
                      temporal:(BOOL)temporal {
    self = [super init];
    if (!self || !device) return nil;
    _device = device;
    _outputWidth = outputWidth ? outputWidth : width;
    _outputHeight = outputHeight ? outputHeight : height;
    _temporalRequested = temporal;
    _temporalSupported = [MTLFXTemporalScalerDescriptor supportsDevice:device];
    if (_temporalSupported) {
        _temporalMinScale = [MTLFXTemporalScalerDescriptor supportedInputContentMinScaleForDevice:device];
        _temporalMaxScale = [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:device];
    }
    PSMetalTemporalConfigure(&_temporal, width, height, _outputWidth, _outputHeight,
                             _temporalRequested && _temporalSupported, _temporalMinScale, _temporalMaxScale);
#ifdef PS_AOT
    PSAOTBindTemporalState(&_temporal);
#endif
    _submission = [NSCondition new];
    _queue = [device newCommandQueue];
    // Reserve stamps 1..7 for nil and the 6 dummy zero textures.
    _bindingSerial = 16;
    if (!_queue) return nil;
    _passDesc = [MTLRenderPassDescriptor new];
    _presentPassDesc = [MTLRenderPassDescriptor new];
    if (!_passDesc || !_presentPassDesc) return nil;
    _tickToSeconds = PSD3D11DispatchTickSeconds();
    _compileOpts = [MTLCompileOptions new];
    if (_compileOpts) {
        _compileOpts.optimizationLevel = 0; // MTLLibraryOptimizationLevelDefault: best runtime GPU ISA & lower watts
        _compileOpts.mathMode = 2;          // MTLMathModeFast (iOS 18+)
    }
    NSUInteger cores = [NSProcessInfo processInfo].activeProcessorCount;
    _compilerMaxOps = (cores >= 6) ? 4 : 2;
    _compiler = [NSOperationQueue new];
    _compiler.maxConcurrentOperationCount = _compilerMaxOps;
    _compiler.qualityOfService = 25; // NSQualityOfServiceUserInitiated
    _archiveQueue = [NSOperationQueue new];
    _archiveQueue.maxConcurrentOperationCount = 1;
    _archiveQueue.qualityOfService = 17; // NSQualityOfServiceUtility
    // Load immutable _readArchive (lock-free lookups), writable _writeArchive,
    // and batched persistent shader cache at session start.
    @autoreleasepool {
        NSFileManager *fm = [NSFileManager defaultManager];
        NSURL *appSup = [fm URLForDirectory:NSApplicationSupportDirectory inDomain:NSUserDomainMask
                          appropriateForURL:nil create:1 error:NULL];
        NSURL *dir = [appSup URLByAppendingPathComponent:@"PeakSouls" isDirectory:1];
        if (dir) {
            [fm createDirectoryAtURL:dir withIntermediateDirectories:1 attributes:nil error:NULL];
            NSURL *staleV2 = [dir URLByAppendingPathComponent:@"pso-cache-v2.metallib" isDirectory:0];
            if (staleV2 && [fm fileExistsAtPath:staleV2.path]) [fm removeItemAtURL:staleV2 error:NULL];
            NSURL *staleV3 = [dir URLByAppendingPathComponent:@"pso-cache-v3.metallib" isDirectory:0];
            if (staleV3 && [fm fileExistsAtPath:staleV3.path]) [fm removeItemAtURL:staleV3 error:NULL];
            NSURL *staleV4 = [dir URLByAppendingPathComponent:@"pso-cache-v4.metallib" isDirectory:0];
            if (staleV4 && [fm fileExistsAtPath:staleV4.path]) [fm removeItemAtURL:staleV4 error:NULL];
            NSURL *staleV5 = [dir URLByAppendingPathComponent:@"pso-cache-v5.metallib" isDirectory:0];
            if (staleV5 && [fm fileExistsAtPath:staleV5.path]) [fm removeItemAtURL:staleV5 error:NULL];
            _archiveURL = [dir URLByAppendingPathComponent:@"pso-cache-v6.metallib" isDirectory:0];
            _archiveTmpURL = [dir URLByAppendingPathComponent:@"pso-cache-v6.tmp" isDirectory:0];
            _shaderCacheURL = [dir URLByAppendingPathComponent:@"shaders-v2.bin" isDirectory:0];
            if (_archiveURL) {
                MTLBinaryArchiveDescriptor *bd = [MTLBinaryArchiveDescriptor new];
                BOOL existed = [fm fileExistsAtPath:_archiveURL.path];
                NSError *err = nil;
                if (existed) {
                    bd.url = _archiveURL;
                    _readArchive = [(id<MTLDevice>)device newBinaryArchiveWithDescriptor:bd error:&err];
                    if (_readArchive) {
                        _readArchiveArray = @[_readArchive];
                        _writeArchive = [(id<MTLDevice>)device newBinaryArchiveWithDescriptor:bd error:&err];
                    } else {
                        [fm removeItemAtURL:_archiveURL error:NULL];
                    }
                }
                if (!_writeArchive) {
                    bd.url = nil;
                    err = nil;
                    _writeArchive = [(id<MTLDevice>)device newBinaryArchiveWithDescriptor:bd error:&err];
                }
            }
            loadPrewarmedShaders(self);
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
    _defaultSampler = [(id<MTLDevice>)device newSamplerStateWithDescriptor:sampler];
    _zeroConstants = [device newBufferWithLength:65536 options:MTLResourceStorageModeShared];
    _visBuf = [device newBufferWithLength:PS_VIS_SLOTS * 8u options:MTLResourceStorageModeShared];
    if (!_defaultSampler || !_zeroConstants || !_visBuf) return nil;
    __builtin_memset(_zeroConstants.contents,0,65536);
    _visBytes = (uint64_t *)[_visBuf contents];
    __builtin_memset(_visBytes, 0, PS_VIS_SLOTS * 8u);
    static const NSUInteger kDummyTypes[6] = {
        MTLTextureType1D, MTLTextureType1DArray, MTLTextureType2D,
        MTLTextureType2DArray, MTLTextureTypeCube, MTLTextureType3D
    };
    for (unsigned i = 0; i < 6; ++i) {
        _dummyTex[i] = makeDummyTexture(device, kDummyTypes[i]);
        if (!_dummyTex[i]) return nil;
    }
    _supportsBC = [(id<MTLDevice>)device supportsBCTextureCompression];

    PSD3D11Backend bk = {0};
    bk.user                = (__bridge void *)self;
    bk.create_buffer       = bkCreateBuffer;
    bk.create_tex1d        = bkCreateTex1D;
    bk.create_tex2d        = bkCreateTex2D;
    bk.create_tex3d        = bkCreateTex3D;
    bk.create_view         = bkCreateView;
    bk.reuse_shader        = bkReuseShader;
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
    bk.display_changed     = bkDisplayChanged;
    PSD3D11Init(&_rt, &bk, width, height);
    _rt.fixed_display = 1;
    return self;
}

- (PSD3D11Runtime *)runtime { return &_rt; }
- (BOOL)supportsBC { return _supportsBC; }
- (BOOL)hasMotionViewsForWidth:(uint32_t)width height:(uint32_t)height {
    return _temporalRequested && _motionScreen &&
        PSMetalTemporalConfigValid(width, height, width, height, _outputWidth, _outputHeight,
                                   _temporalMinScale, _temporalMaxScale);
}
- (void)setMotionView:(PSMotionView)mode {
    __atomic_store_n(&_motionView, mode, __ATOMIC_RELAXED);
}
- (unsigned)motionSources { return __atomic_load_n(&_motionSources, __ATOMIC_RELAXED); }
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
        PSMetalTemporalResetHistory(&_temporal);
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
static void stopSubmissionAndCompiler(PSMetalD3D11 *self, BOOL cancelArchives) {
    [self->_submission lock];
    __atomic_store_n(&self->_suspended,1,__ATOMIC_RELEASE);
    __atomic_store_n(&self->_completedBatchSeq, UINT64_MAX, __ATOMIC_RELEASE);
    self->_paused=0;
    [self->_submission broadcast];
    [self->_submission unlock];
    [self->_compiler cancelAllOperations];
    self->_archiveQueue.suspended = 0;
    if (cancelArchives) [self->_archiveQueue cancelAllOperations];
}
- (void)suspendOutput {
    stopSubmissionAndCompiler(self, 1);
}
- (void)finishRendering {
    // All guest workers have exited. Don't submit another command buffer
    // or encode pending clears for a surface that is going away, but DO
    // let pending PSO archive insertions finish before serializing to disk.
    stopSubmissionAndCompiler(self, 0);
    _bytesBeforeDrain = _device.currentAllocatedSize;
    PSMetalResetClears(&_clears);
    endBlit(self);
    endPass(self);
    if (_uploadBlit) { [_uploadBlit endEncoding]; _uploadBlit = nil; }
    _uploadBatch = nil;
    _upStage = (PSStageArena){0};
    _uploadBytes = 0;
    _batch = nil;
    _batchRetire = nil;
    _curStage = (PSStageArena){0};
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
    serializeArchivesNow(self);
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
        _compileOpts = nil;
        _readArchiveArray = nil;
        _readArchive = nil;
        _writeArchive = nil;
        _archiveQueue = nil;
        _archiveURL = nil;
        _archiveTmpURL = nil;
        _shaderCacheURL = nil;
        _shaderDiskBuf = nil;
        _lastPso = nil;
        _lastPsoKey = (PSPsoKey){0};
        for (unsigned i = 1; i <= _pipelines.used; ++i) _psoCache[i] = nil;
        for (unsigned i = 1; i < _rt.next_unused; ++i) _slots[i] = nil;
        _screen = nil;
        _screenGamma = nil;
        _movieScreen = nil;
        _temporalMotionCS = nil;
        _motionScreen = nil;
        releaseTemporalTargets(self);
        _scaleColor = nil;
        _gammaSource = nil;
        _gammaLutTex = nil;
#ifdef PS_AOT
        PSAOTBindTemporalState(NULL);
#endif
        for (unsigned i = 0; i < 3; ++i) _moviePlanes[i] = nil;
        _defaultDepth[0] = nil;
        _defaultDepth[1] = nil;
        _defaultSampler = nil;
        _zeroConstants = nil;
        _visBuf = nil;
        _visBytes = NULL;
        _activeOcclusion = 0;
        _passHasVis = 0;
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
    [report appendFormat:@"Resolution • requested %ux%u, backbuffer %ux%u, drawable %ux%u, %u mismatched frames\n",
        _rt.display_width, _rt.display_height, bw, bh, dw, dh, snapshot.drawableMismatches];
    const unsigned *samples = snapshot.thermalSamples;
    [report appendFormat:@"Thermal samples • %.0f s active, nominal %u, fair %u, serious %u, critical %u",
        snapshot.activeSeconds, samples[0], samples[1], samples[2], samples[3]];
    if (samples[2] || samples[3])
        [report appendFormat:@", first serious or critical at %.1f s",snapshot.firstSerious];
    [report appendString:@"\n"];
#ifdef PS_AOT
    if (PSUIWide(_rt.display_width, _rt.display_height)) {
        PSUILayoutStats layout = PSRecompUILayoutStats();
        [report appendFormat:@"Wide UI • native transforms centered %u, left %u, right %u, full width %u\n",
            layout.centered, layout.left, layout.right, layout.bleed];
    }
#endif
    if (_temporalRequested || _temporal.stats.velomapDraws || _temporal.stats.worldFrames) {
        const PSMetalTemporalStats *ts = &_temporal.stats;
        NSString *status = !_temporalRequested ? @"off"
            : _rt.display_width == _outputWidth && _rt.display_height == _outputHeight ? @"native"
            : !_temporalSupported ? @"unsupported"
            : !_temporal.enabled ? @"unavailable"
            : _temporal.scalerReady ? @"active" : @"waiting";
        [report appendFormat:
            @"MetalFX Temporal • %@ (%ux%u -> %ux%u, scale %.2f-%.2f), world %u, resolved %u, composited %u, resets %u (cuts %u), "
             "velomap %u draws/%u frames (%ux%u), object input %u frames (%u rigid / %u skinned draws), "
             "cmb %u, gates out %u/%u in %u/%u, fxaa skipped %u, native UI %u, gamma %u\n",
            status, _rt.display_width, _rt.display_height, _outputWidth, _outputHeight,
            _temporalMinScale, _temporalMaxScale,
            ts->worldFrames, ts->temporalResolves, ts->worldComposites, ts->historyResets, ts->cameraCuts,
            ts->velomapDraws, ts->velomapFrames, _velomapLastW, _velomapLastH,
            ts->objectFrames, ts->rigidDraws, ts->skinnedDraws,
            ts->cmbDraws, ts->gateOuterOpen, ts->gateOuterClosed, ts->gateInnerOpen, ts->gateInnerClosed,
            ts->fxaaSkipped, ts->nativeUIDraws, ts->gammaFolded];
        if (ts->motionViews)
            [report appendFormat:@"MV • %u frames shown, %u without a traced world-to-gamma path\n",
                ts->motionViews, ts->motionViewsOutsideGamma];
    }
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
        return [NSString stringWithFormat:@"Metal submitted %u, displayed %u, missed %u, GPU errors %u, D3D errors %u, allocated %.1f MiB\n%@\nMetal passes %u, draws sharing a pass %u, folded clears %u, shaders queued %u, cache hits %u\nPipeline hits %u, builds %u, archive %u hits / %u saved, evicted %u, redundant binds skipped %u%@\nD3D objects %u, peak %u, full %u, queries created %u, ended %u, read %u, missing commands %u, missing polls %u",
            _scheduled,__atomic_load_n(&_displayed,__ATOMIC_RELAXED),_missed,_gpuErrors,_rt.stats.errors,
            (double)(_bytesBeforeDrain ?: _device.currentAllocatedSize)/1048576.0,
            timing,_renderPasses,_mergedDraws,_foldedClears,_shaderQueued,_shaderHits,
            _pipelines.hits,_pipelines.builds,_archiveHits,_archiveAdded,_pipelines.evictions,_skippedBinds,errors,
            _rt.stats.live_objects,_rt.stats.peak_objects,_rt.stats.allocation_failures,
            _rt.stats.queries_created,_rt.stats.queries_ended,_rt.stats.queries_read,
            _rt.stats.missing_query_commands,_rt.stats.missing_query_polls];
    }
}
- (BOOL)attachOutput:(CAMetalLayer *)output {
    if (!output) { setFailure(self, @"Metal drawable layer unavailable."); return 0; }
    output.device = _device;
    output.framebufferOnly = 1;
    output.pixelFormat = MTLPixelFormatBGRA8Unorm;
    NSString *source=@"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 pos [[position]]; float2 uv; };"
    "vertex V screenVS(uint i [[vertex_id]]) { float2 p=float2((i<<1)&2,i&2);"
    "return V{float4(p*float2(2,-2)+float2(-1,1),0,1),p}; }"
    "fragment half4 screenPS(V v [[stage_in]],texture2d<half> t [[texture(0)]]) {"
    "constexpr sampler s(filter::linear,address::clamp_to_edge);return half4(t.sample(s,v.uv).rgb,half(1)); }"
    "fragment half4 scaleColorPS(V v [[stage_in]],texture2d<half> t [[texture(0)]]) {"
    "constexpr sampler s(filter::linear,address::clamp_to_edge);return t.sample(s,v.uv); }"
    "fragment half4 screenGammaPS(V v [[stage_in]],texture2d<half> t [[texture(0)]],"
    " texture1d_array<float> lut [[texture(1)]]) {"
    " constexpr sampler s(filter::linear,address::clamp_to_edge);"
    " float3 c=saturate(float3(t.sample(s,v.uv).rgb));"
    " return half4(half3(lut.sample(s,c.r,0u).r,lut.sample(s,c.g,1u).r,lut.sample(s,c.b,2u).r),half(1)); }";
    NSError *error=nil;
    id<MTLLibrary> lib=[_device newLibraryWithSource:source options:nil error:&error];
    MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[lib newFunctionWithName:@"screenVS"];
    pd.fragmentFunction=[lib newFunctionWithName:@"screenPS"];
    pd.colorAttachments[0].pixelFormat=output.pixelFormat;
    if (lib) _screen=[_device newRenderPipelineStateWithDescriptor:pd error:&error];
    if (!_screen) { setFailure(self, [NSString stringWithFormat:@"Screen pipeline • %@", error]); return 0; }
    if (_temporalRequested) {
        pd.fragmentFunction=[lib newFunctionWithName:@"screenGammaPS"];
        if (pd.fragmentFunction) _screenGamma=[_device newRenderPipelineStateWithDescriptor:pd error:&error];
        pd.fragmentFunction=[lib newFunctionWithName:@"scaleColorPS"];
        pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
        if (pd.fragmentFunction) _scaleColor=[_device newRenderPipelineStateWithDescriptor:pd error:&error];
        if (!_scaleColor) { setFailure(self, [NSString stringWithFormat:@"Native color pipeline • %@", error]); return 0; }
        pd.colorAttachments[0].pixelFormat=output.pixelFormat;
    }
    // The compute and debug pipelines share coordinate conversion, depth
    // rejection, jitter and camera reprojection. No visualization pass runs
    // in normal play.
    NSString *motionSrc = @"#include <metal_stdlib>\nusing namespace metal;\n"
    PS_MOTION_MSL "\n" PS_MOTION_STRING(
        enum { PS_MOTION_VIEWS };
        struct Reproj {
            float4 m0,m1,m2,m3;
            float invX,invY,q,qNear,prevX,prevY,clipJx,clipJy,jCurrX,jCurrY,activeW,activeH;
            float prevJitterX,prevJitterY;
            uint useObjects,debugView;
        };
        inline float2 cameraMotion(uint2 gid, float viewZ, constant Reproj &p) {
            float2 size = float2(p.activeW,p.activeH);
            float2 uv = (float2(gid)+0.5f)/size;
            float2 ndc = uv * float2(2,-2) + float2(-1,1) - float2(p.clipJx,p.clipJy);
            float2 xy = ndc * viewZ * float2(p.invX,p.invY);
            float4 pv = xy.x*p.m0 + xy.y*p.m1 + viewZ*p.m2 + p.m3;
            if (pv.z <= 1e-4f) return float2(0);
            float2 prev = 0.5f + pv.xy * float2(0.5f*p.prevX,-0.5f*p.prevY) / pv.z;
            return (prev - uv)*size + float2(p.jCurrX,p.jCurrY);
        }
        inline float2 objectMotion(float4 geom, constant Reproj &p) {
            return float2(PSObjectMotionX(geom.x,p.activeW,p.jCurrX,p.prevJitterX),
                          PSObjectMotionY(geom.y,p.activeH,p.jCurrY,p.prevJitterY));
        }
        inline bool usableMotion(float viewZ, float4 geom) {
            return all(isfinite(geom)) && PSObjectDepthMatch(viewZ,geom.z,geom.w);
        }
        inline float3 motionTap(float4 sampleValue, float viewZ, float footprint, float weight) {
            if (!all(isfinite(sampleValue)) || !PSObjectNeighborMatches(viewZ,sampleValue.z,sampleValue.w,footprint))
                return float3(0);
            return float3(sampleValue.x,sampleValue.y,1.0f) * weight;
        }
        inline float4 sceneMotion(texture2d<half,access::read> geometry, uint2 gid, float viewZ) {
            uint2 base = gid / 2u;
            float4 center = float4(geometry.read(base));
            if (!usableMotion(viewZ,center)) return center;
            // A full-resolution pixel center is 1/4 texel from its containing
            // half-resolution texel center. Renormalize the 9:3:3:1 bilinear
            // weights using only taps on the same visible surface.
            int2 offset = int2(gid & 1u) * 2 - 1;
            int2 limit = int2(geometry.get_width(),geometry.get_height()) - 1;
            uint2 other = uint2(clamp(int2(base) + offset,int2(0),limit));
            float3 sum = float3(center.x,center.y,1.0f) * 9.0f;
            sum += motionTap(float4(geometry.read(uint2(other.x,base.y))),viewZ,center.w,3.0f);
            sum += motionTap(float4(geometry.read(uint2(base.x,other.y))),viewZ,center.w,3.0f);
            sum += motionTap(float4(geometry.read(other)),viewZ,center.w,1.0f);
            center.xy = sum.xy / sum.z;
            return center;
        }
        kernel void temporalMotionCS(
            depth2d<float,access::read> depthIn [[texture(0)]],
            texture2d<float,access::write> depthOut [[texture(1)]],
            texture2d<half,access::write> motionOut [[texture(2)]],
            texture2d<half,access::read> geometry [[texture(3)]],
            constant Reproj &p [[buffer(0)]],
            uint2 gid [[thread_position_in_grid]]) {
            if (gid.x>=depthOut.get_width() || gid.y>=depthOut.get_height()) return;
            float z = depthIn.read(gid,0);
            depthOut.write(float4(z,0,0,1),gid);
            float viewZ = p.qNear / max(p.q-z,1e-6f);
            float4 geom = p.useObjects ? sceneMotion(geometry,gid,viewZ) : float4(0);
            float2 mv = usableMotion(viewZ,geom) ? objectMotion(geom,p) : cameraMotion(gid,viewZ,p);
            motionOut.write(half4(half2(mv),0,1),gid);
        }
        struct V { float4 pos [[position]]; float2 uv; };
        fragment half4 motionPS(V v [[stage_in]],
            texture2d<half> scene [[texture(0)]],
            texture2d<float,access::read> depth [[texture(1)]],
            texture2d<half,access::read> vectors [[texture(2)]],
            texture2d<half,access::read> geometry [[texture(3)]],
            constant Reproj &p [[buffer(0)]]) {
            constexpr sampler s(filter::linear,address::clamp_to_edge);
            float gray = dot(float3(scene.sample(s,v.uv).rgb),float3(0.2126f,0.7152f,0.0722f));
            float3 color = float3(0.04f + gray * 0.24f);
            uint2 size = uint2(p.activeW,p.activeH);
            uint2 gid = min(uint2(v.uv*float2(size)),size-1u);
            float viewZ = p.qNear / max(p.q-depth.read(gid).r,1e-6f);
            float4 geom = p.useObjects ? float4(geometry.read(gid / 2u)) : float4(0);
            bool accepted = usableMotion(viewZ,geom);
            if (p.debugView == PSMotionCoverage) {
                if (geom.w != 0.0f) {
                    float3 kind = geom.w < 0.0f ? float3(0,0.91f,1) : float3(1,0.69f,0.12f);
                    color = accepted ? kind : float3(1,0.15f,0.25f);
                }
            } else {
                float2 mv = float2(vectors.read(gid).xy);
                if (p.debugView == PSMotionObjects)
                    mv = geom.w != 0.0f && all(isfinite(geom)) ? objectMotion(geom,p) : float2(0);
                if (p.debugView == PSMotionRelative)
                    mv = accepted ? mv - cameraMotion(gid,viewZ,p) : float2(0);
                float speed = length(mv);
                float2 dir = mv / max(speed,1e-6f);
                float3 wheel = 0.5f + 0.5f * float3(dir.x,-0.5f*dir.x + 0.8660254f*dir.y,
                                                         -0.5f*dir.x - 0.8660254f*dir.y);
                color = mix(color,wheel,speed/(speed+0.5f));
            }
            return half4(half3(color),1);
        }
    );
    if (_temporalRequested && _temporalSupported) {
        id<MTLLibrary> motionLib=[_device newLibraryWithSource:motionSrc options:nil error:&error];
        id<MTLFunction> motionFn=[motionLib newFunctionWithName:@"temporalMotionCS"];
        if (motionFn) _temporalMotionCS=[_device newComputePipelineStateWithFunction:motionFn error:&error];
        if (!_temporalMotionCS) {
            _temporal.enabled = 0;
            setFailure(self, [NSString stringWithFormat:@"Temporal motion • %@", error]);
        } else {
            pd.fragmentFunction=[motionLib newFunctionWithName:@"motionPS"];
            if (pd.fragmentFunction) _motionScreen=[_device newRenderPipelineStateWithDescriptor:pd error:&error];
            if (!_motionScreen) setFailure(self, [NSString stringWithFormat:@"Motion view • %@", error]);
        }
    }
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
    if (!s->_writeArchive || !s->_archiveURL) return;
    if (serialize) {
        serializeArchivesNow(s);
        return;
    }
    if (cancelled || !desc) return;
    BOOL flush = 0;
    os_unfair_lock_lock(&s->_archiveLock);
    NSError *err = nil;
    if ([s->_writeArchive addRenderPipelineFunctionsWithDescriptor:desc error:&err]) {
        s->_archiveDirty = 1;
        ++s->_archiveAdded;
        if (++s->_archiveUnsaved >= 64u) flush = 1;
    }
    os_unfair_lock_unlock(&s->_archiveLock);
    if (flush) serializeArchivesNow(s);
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
