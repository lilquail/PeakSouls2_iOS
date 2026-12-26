// Internal shared declarations for the freestanding Metal D3D11 backend.
#pragma once
#import "MetalD3D11.h"
#include "ps_mem.h"
#include "ps_lock.h"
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

#if !__has_include(<Metal/Metal.h>)
enum {
    MTLVertexFormatInvalid                 = 0,
    MTLVertexFormatChar4                   = 6,
    MTLVertexFormatChar4Normalized         = 12,
    MTLVertexFormatUShort2                 = 13,
    MTLVertexFormatUShort4                 = 15,
    MTLVertexFormatUShort2Normalized       = 19,
    MTLVertexFormatUShort4Normalized       = 21,
    MTLVertexFormatUInt                    = 36,
    MTLVertexFormatUInt2                   = 37,
    MTLVertexFormatUInt4                   = 39,
    MTLVertexFormatUChar4Normalized_BGRA   = 42,
    MTLCompareFunctionAlways               = 7,
    MTLVertexStepFunctionPerVertex         = 1,
    MTLVertexStepFunctionPerInstance       = 2,
    MTLLibraryOptimizationLevelDefault     = 0,
    MTLMathModeFast                        = 2,
    NSUTF8StringEncoding                   = 4,
    NSDataWritingAtomic                    = 1,
    NSQualityOfServiceUtility              = 17,
    NSQualityOfServiceUserInitiated        = 25,
    NSProcessInfoThermalStateNominal       = 0,
    NSProcessInfoThermalStateFair          = 1,
    NSProcessInfoThermalStateSerious       = 2,
    NSProcessInfoThermalStateCritical      = 3,
};
#endif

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
    PSMetalStoredColor         storedColor;
    PSHandleId                 parentRes;
    uint32_t                   canonId;
    uint32_t                   byteWidth;
    uint32_t                   dxgiFormat;
    unsigned                   bc;
    PSVertexStreams            vertexStreams;
    uint64_t                   bindingStamp;
    NSUInteger                 pixelFormat;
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

#define PS_BUF_RETIRE_MAX    128u
#define PS_VIS_SLOTS         2048u
#define PS_STAGE_POOL_MAX    4u
#define PS_STAGE_FLUSH_BYTES (4u << 20)
#define PS_STAGE_RETIRE_MAX  16u

@interface PSBufferBatch : NSObject {
@public
    id<MTLBuffer> items[PS_BUF_RETIRE_MAX];
    unsigned sizes[PS_BUF_RETIRE_MAX], count;
    PSBufferBatch *previous;
}
@end

@interface PSStageBatch : NSObject {
@public
    id<MTLBuffer> items[PS_STAGE_RETIRE_MAX];
    unsigned count;
    PSStageBatch *previous;
}
@end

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

enum { PS_SCALE_PSO_COLOR, PS_SCALE_PSO_D16, PS_SCALE_PSO_D32, PS_SCALE_PSO_D32S8, PS_SCALE_PSO_D32S8_STENCIL, PS_SCALE_PSO_COUNT };

@interface PSMetalD3D11 () {
@package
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
    PSMetalGuestColors _guestColors;
    PSMetalColorStats _frameColors;
    PSMetalColorTrace _colorTrace;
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
    PSEncoderBindings _bindings;
    uint64_t _bindingSerial;
    unsigned _skippedBinds;
    PSShaderKey _shaderKeys[PS_SHADER_SLOTS];
    PSShaderJob *_shaderJobs[PS_SHADER_SLOTS];
    MTLCompileOptions *_compileOpts;
    NSOperationQueue *_compiler;
    NSURL *_archiveURL;
    NSURL *_archiveTmpURL;
    NSURL *_shaderCacheURL;
    NSMutableData *_shaderDiskDelta;
    BOOL _shaderDiskHasHeader;
    id<MTLBinaryArchive> _binaryArchive;
    NSArray *_binaryArchiveArray;
    NSOperationQueue *_archiveQueue;
    PSFastLock _archiveLock;
    PSFastLock _poolLock;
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
    unsigned _frameRateLimit;
    PSFramePacer _pacer;
    id<MTLRenderPipelineState> _screen;
    id<MTLRenderPipelineState> _screenGamma, _scaleColor[PS_SCALE_PSO_COUNT];
    MTLRenderPipelineDescriptor *_scaleDesc;
    id<MTLRenderPipelineState> _movieScreen;
    id<MTLComputePipelineState> _temporalMotionCS;
    id<MTLTexture> _objectMotion;
    BOOL _motionPass, _objectsWritten;
    id<MTLTexture> _moviePlanes[3];
    CAMetalLayer *_output;
    void (^_resizeCompletion)(BOOL applied);
    uint32_t _outputWidth, _outputHeight;
    BOOL _temporalRequested, _temporalSupported, _nativePass;
    float _temporalMinScale, _temporalMaxScale;
    PSMetalTemporalState _temporal;
    id<MTLFXTemporalScaler> _temporalScaler;
    id<MTLTexture> _temporalDepthTex, _temporalMotionTex;
    id<MTLTexture> _temporalOutHdrTex;
    PSMetalD3D11Slot *_sceneDepth;
    id<MTLTexture> _gammaSource, _gammaLutTex;
    PSHandleId _gammaTarget;
    BOOL _gammaHasWorld;
    uint32_t _sceneW, _sceneH;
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
}
@end

@interface PSMetalD3D11 (Present)
- (void)didResize:(NSNumber *)result;
@end

// ---- Shared Inline Format & Slot Helpers ----
static inline BOOL isDepthPixelFormat(NSUInteger fmt) {
    return fmt == MTLPixelFormatDepth32Float ||
           fmt == MTLPixelFormatDepth16Unorm ||
           fmt == MTLPixelFormatDepth32Float_Stencil8;
}

static inline uint32_t dxgiBytesPerPixel(uint32_t fmt) {
    if (fmt >= 2u && fmt <= 4u) return 16u;   // R32G32B32A32_*
    if (fmt >= 6u && fmt <= 8u) return 12u;   // R32G32B32_*
    if (fmt >= 10u && fmt <= 18u) return 8u;  // R16G16B16A16_*, R32G32_*
    if (fmt >= 53u && fmt <= 59u) return 2u;  // R16_*, D16_UNORM
    if (fmt >= 61u && fmt <= 65u) return 1u;  // R8_*, A8_UNORM
    return 4u;
}

static inline NSUInteger d3dCompareToMetal(uint32_t f) {
    // D3D11_COMPARISON_FUNC (1..8) maps to MTLCompareFunction (0..7)
    return (f >= 1 && f <= 8) ? (NSUInteger)(f - 1) : MTLCompareFunctionAlways;
}

static inline const PSDxbcShaderInfo *slotReflection(__unsafe_unretained PSMetalD3D11Slot *s) {
    return s ? s->shaderInfo : NULL;
}

static inline void *slotPtr(__unsafe_unretained PSMetalD3D11 *self, PSHandleId hid) {
    return (hid && hid < PS_D3D11_MAX_OBJECTS) ? (__bridge void *)self->_slots[hid] : NULL;
}
#define slotOf(self, hid) ((__bridge PSMetalD3D11Slot *)slotPtr((self), (hid)))

// Borrow the parent under the D3D lock, just like slotOf. Avoid ARC traffic
// for every texture binding on the draw thread.
static inline void *nativeResourcePtr(__unsafe_unretained PSMetalD3D11 *self,
                                      __unsafe_unretained PSMetalD3D11Slot *view) {
    if (!self->_temporalRequested || !view || view->pixelFormat != MTLPixelFormatRGBA8Unorm) return NULL;
    __unsafe_unretained PSMetalD3D11Slot *res = slotOf(self, view->parentRes);
    return res && res->nativeStamp ? (__bridge void *)res : NULL;
}
#define nativeResource(self, view) ((__bridge PSMetalD3D11Slot *)nativeResourcePtr((self), (view)))

static inline uint32_t bufByteWidth(__unsafe_unretained PSMetalD3D11 *self, PSHandleId hid) {
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (s && s->byteWidth) return s->byteWidth;
    const PSD3D11Object *o = PSD3D11GetObject(&self->_rt, hid);
    return (o && o->kind == PS_OBJ_BUFFER) ? o->u.buf.ByteWidth : 0u;
}

static inline uint32_t resDxgiFormat(__unsafe_unretained PSMetalD3D11 *self, PSHandleId hid) {
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (s && s->dxgiFormat) return s->dxgiFormat;
    const PSD3D11Object *o = PSD3D11GetObject(&self->_rt, hid);
    if (!o) return 0u;
    if (o->kind == PS_OBJ_TEX2D) return o->u.tex2d.Format;
    if (o->kind == PS_OBJ_TEX1D) return o->u.tex1d.Format;
    if (o->kind == PS_OBJ_TEX3D) return o->u.tex3d.Format;
    return 0u;
}

static inline PSMetalStoredColor *findStoredColor(void *ctx, PSHandleId resource) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)ctx;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, resource);
    return s ? &s->storedColor : NULL;
}

static inline void observeColor(__unsafe_unretained PSMetalD3D11 *self,
                                 __unsafe_unretained PSMetalD3D11Slot *resource, PSMetalColorUse use) {
    if (resource && resource->storedColor.pixels)
        PSMetalObserveColor(&self->_colorTrace, &resource->storedColor, use);
}

static inline void markTextureUse(__unsafe_unretained PSMetalD3D11 *self,
                                  __unsafe_unretained PSMetalD3D11Slot *s, PSMetalColorUse use) {
    if (!s) return;
    __unsafe_unretained PSMetalD3D11Slot *resource = s->parentRes ? slotOf(self, s->parentRes) : s;
    if (!resource) return;
    resource->lastReadBatchSeq = self->_batchSeq;
    observeColor(self, resource, use);
}

// ---- Core (MetalD3D11.m) Internal Helpers ----
extern size_t malloc_zone_pressure_relief(void *zone, size_t goal);
void ps_metal_set_failure(PSMetalD3D11 *self, NSString *msg);
id<MTLBuffer> ps_metal_acquire_buffer(PSMetalD3D11 *self, uint32_t byteWidth);
void ps_metal_retire_buffer(PSMetalD3D11 *self, id<MTLBuffer> buf, unsigned size);
uint8_t *ps_metal_reserve_stage(__unsafe_unretained PSMetalD3D11 *self, PSStageArena *arena,
                                uint32_t bytes, uint32_t *offOut);
id<MTLBuffer> ps_metal_alloc_texture_stage(PSMetalD3D11 *self, uint32_t bytes, BOOL forUpload,
                                           uint32_t *offOut, uint8_t **dst);
void ps_metal_end_pass(PSMetalD3D11 *self, PSMetalPassEnd reason);
void ps_metal_end_blit(PSMetalD3D11 *self);
void ps_metal_commit_upload_batch(PSMetalD3D11 *self);
id<MTLBlitCommandEncoder> ps_metal_upload_blit_encoder(PSMetalD3D11 *self);
void ps_metal_commit_batch_internal(PSMetalD3D11 *self, BOOL wait, BOOL releaseFrame, BOOL recordGpu);
void ps_metal_commit_batch(PSMetalD3D11 *self, BOOL wait);
void ps_metal_finish_batch(PSMetalD3D11 *self, BOOL wait);
id<MTLCommandBuffer> ps_metal_batch(PSMetalD3D11 *self);
id<MTLBlitCommandEncoder> ps_metal_blit_encoder(PSMetalD3D11 *self);
PSMetalD3D11Slot *ps_metal_alloc_slot(PSMetalD3D11 *self, PSHandleId hid);
id<MTLTexture> ps_metal_create_texture(id<MTLDevice> device, NSUInteger type, NSUInteger fmt,
                                       uint32_t w, uint32_t h, uint32_t d,
                                       uint32_t mips, uint32_t arrayLen,
                                       NSUInteger storageMode, NSUInteger usage);
id<MTLTexture> ps_metal_make_private_tex2d(id<MTLDevice> dev, NSUInteger fmt,
                                           uint32_t w, uint32_t h, NSUInteger usage);
id<MTLDepthStencilState> ps_metal_make_depth_state(PSMetalD3D11 *self,
                                                   PSD3D11DepthStencilDesc state, unsigned flags);
void ps_metal_resolve_shader_pair(PSMetalD3D11 *self,
                                  __unsafe_unretained PSMetalD3D11Slot *vs, PSHandleId vsId,
                                  __unsafe_unretained PSMetalD3D11Slot *ps, PSHandleId psId);
BOOL ps_metal_get_or_build_pso(
    __unsafe_unretained PSMetalD3D11 *self, const PSD3D11PipelineState *st, PSHandleId depthView, BOOL wantStencil,
    __unsafe_unretained id<MTLFunction> motionVS, __unsafe_unretained id<MTLFunction> motionPS,
    __unsafe_unretained PSMetalD3D11Slot *vs,
    __unsafe_unretained PSMetalD3D11Slot *ps,
    const PSDxbcShaderInfo *info,
    __unsafe_unretained id<MTLRenderPipelineState> *psoOut,
    unsigned *streamsOut);

// ---- Backend (MetalD3D11Backend.m) Internal Helpers ----
void ps_metal_drain_clears(PSMetalD3D11 *self);
void ps_metal_drain_present_colors(PSMetalD3D11 *self);
void ps_metal_drain_resource_clears(PSMetalD3D11 *self, const PSHandleId *resources, unsigned count);
void ps_metal_backend_bind(PSD3D11Backend *bk);

typedef struct {
    __unsafe_unretained id<MTLFunction> motionVS;
    __unsafe_unretained id<MTLFunction> motionPS;
    __unsafe_unretained id<MTLTexture> overrideSrv0;
    __unsafe_unretained id<MTLRenderPipelineState> restorePSO;
    __unsafe_unretained PSMetalD3D11Slot *color;
    BOOL nativeDraw;
    BOOL samplesWorld;
} PSMetalDrawTemporal;

// ---- Present (MetalD3D11Present.m) Internal Helpers ----
void ps_metal_encode_scale_color(id<MTLRenderPipelineState> pipeline, id<MTLRenderCommandEncoder> enc,
                                 id<MTLTexture> src);
BOOL ps_metal_prepare_guest_restore(PSMetalD3D11 *self, const PSD3D11PipelineState *st,
                                    PSMetalD3D11Slot *dsv, BOOL wantStencil, PSMetalDrawTemporal *draw);
BOOL ps_metal_restore_guest_color(PSMetalD3D11 *self, PSMetalD3D11Slot *res, BOOL willWrite);
BOOL ps_metal_prepare_temporal_draw(
    __unsafe_unretained PSMetalD3D11 *self, const PSD3D11PipelineState *st,
    const PSD3D11DepthStencilDesc *dsDesc,
    __unsafe_unretained PSMetalD3D11Slot *vsSlot, __unsafe_unretained PSMetalD3D11Slot *psSlot,
    const PSDxbcShaderInfo *vs, const PSDxbcShaderInfo *ps,
    __unsafe_unretained PSMetalD3D11Slot *rtv0Slot, __unsafe_unretained PSMetalD3D11Slot *dsvSlot,
    PSMetalDrawTemporal *out);
void ps_metal_release_temporal_targets(PSMetalD3D11 *self);
BOOL ps_metal_attach_output(PSMetalD3D11 *self, CAMetalLayer *output);
void ps_metal_request_size(PSMetalD3D11 *self, uint32_t width, uint32_t height,
                           void (^completion)(BOOL applied));
void ps_metal_present_bind(PSD3D11Backend *bk);
