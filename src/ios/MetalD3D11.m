// Core MetalD3D11 device, command batching, buffer/stage pools, shader/PSO archive, prewarm, and telemetry.
#import "MetalD3D11Private.h"

// ---- Shader Compilation Job ----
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

@interface PSArchiveOp : NSOperation {
@public
    __unsafe_unretained PSMetalD3D11 *owner;
    MTLRenderPipelineDescriptor *desc;
    BOOL serialize;
}
@end

@implementation PSMetalD3D11Slot @end
@implementation PSBufferBatch @end
@implementation PSStageBatch @end

// ---- Shared Device, Pool, Batch, and Failure Helpers ----
void ps_metal_set_failure(PSMetalD3D11 *self, NSString *msg) {
    if (!msg) return;
    @synchronized(self) {
        if (!self->_failure) self->_failure = msg;
    }
}

id<MTLBuffer> ps_metal_acquire_buffer(PSMetalD3D11 *self, uint32_t byteWidth) {
    if (!byteWidth) byteWidth = 16u;
    ps_fast_lock(&self->_poolLock);
    unsigned i = PSBufferTake(&self->_buffers, byteWidth);
    if (i) {
        id<MTLBuffer> b = self->_bufPool[i];
        self->_bufPool[i] = nil;
        ps_fast_unlock(&self->_poolLock);
        ++self->_work.reuses;
        return b;
    }
    ps_fast_unlock(&self->_poolLock);
    ++self->_work.allocations;
    return [self->_device newBufferWithLength:byteWidth options:MTLResourceStorageModeShared];
}

void ps_metal_retire_buffer(PSMetalD3D11 *self, id<MTLBuffer> buf, unsigned size) {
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
    if (__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) {
        [self->_submission unlock];
        return 0;
    }
    return 1;
}

void ps_metal_end_pass(PSMetalD3D11 *self, PSMetalPassEnd reason) {
    if (!self->_render) return;
    PSMetalRecordGuestEnd(&self->_frameColors, reason, &self->_guestColors, self->_passColorDiscardMask);
    unsigned cm = self->_passColorMask;
    while (cm) {
        unsigned i = (unsigned)__builtin_ctz(cm);
        cm &= cm - 1u;
        BOOL discard = (self->_passColorDiscardMask & (1u << i)) != 0;
        if (!discard && reason == PS_PASS_COLOR_CHANGE && (self->_guestColors.mask & (1u << i))) {
            PSHandleId resource = PSMetalViewResource(&self->_rt, self->_targets.rtv[i]);
            const PSD3D11Object *o = PSD3D11GetObject(&self->_rt, resource);
            PSMetalTrackColor(&self->_colorTrace, findStoredColor((__bridge void *)self, resource), resource,
                              o && o->kind == PS_OBJ_TEX2D ? &o->u.tex2d : NULL,
                              self->_guestColors.pixels[i], self->_guestColors.loads & (1u << i));
        }
        [self->_render setColorStoreAction:discard ? MTLStoreActionDontCare : MTLStoreActionStore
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

void ps_metal_end_blit(PSMetalD3D11 *self) {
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
    ps_fast_lock(&self->_poolLock);
    for (PSStageBatch *chunk = head; chunk; chunk = chunk->previous) {
        for (unsigned i = 0; i < chunk->count; ++i) {
            if (self->_stagePoolCount < PS_STAGE_POOL_MAX) {
                self->_stagePool[self->_stagePoolCount++] = chunk->items[i];
            }
        }
    }
    ps_fast_unlock(&self->_poolLock);
}

static id<MTLBuffer> acquireStageSlab(PSMetalD3D11 *self) {
    ps_fast_lock(&self->_poolLock);
    if (self->_stagePoolCount > 0) {
        id<MTLBuffer> slab = self->_stagePool[--self->_stagePoolCount];
        self->_stagePool[self->_stagePoolCount] = nil;
        ps_fast_unlock(&self->_poolLock);
        return slab;
    }
    ps_fast_unlock(&self->_poolLock);
    return [self->_device newBufferWithLength:PS_STAGE_SLAB_BYTES options:MTLResourceStorageModeShared];
}

uint8_t *ps_metal_reserve_stage(__unsafe_unretained PSMetalD3D11 *self, PSStageArena *arena,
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

id<MTLBuffer> ps_metal_alloc_texture_stage(PSMetalD3D11 *self, uint32_t bytes, BOOL forUpload,
                                           uint32_t *offOut, uint8_t **dst) {
    if (bytes > PS_STAGE_SLAB_BYTES) {
        id<MTLBuffer> oneShot = [self->_device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        *offOut = 0;
        *dst = [oneShot contents];
        return *dst ? oneShot : nil;
    }
    PSStageArena *arena = forUpload ? &self->_upStage : &self->_curStage;
    *dst = ps_metal_reserve_stage(self, arena, bytes, offOut);
    return *dst ? arena->slab : nil;
}

void ps_metal_commit_upload_batch(PSMetalD3D11 *self) {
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

id<MTLBlitCommandEncoder> ps_metal_upload_blit_encoder(PSMetalD3D11 *self) {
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

static void releaseInFlightFrame(PSMetalD3D11 *self) {
    [self->_submission lock];
    if (self->_inFlight > 0) --self->_inFlight;
    [self->_submission broadcast];
    [self->_submission unlock];
}

void ps_metal_commit_batch_internal(PSMetalD3D11 *self, BOOL wait, BOOL releaseFrame, BOOL recordGpu) {
    ps_metal_end_blit(self);
    ps_metal_end_pass(self, PS_PASS_SUBMIT);
    if (self->_uploadBatch) ps_metal_commit_upload_batch(self);
    id<MTLCommandBuffer> cb = self->_batch;
    uint64_t seq = cb ? self->_batchSeq : 0;
    PSBufferBatch *retired = self->_batchRetire;
    PSStageBatch *stageRetired = finishStage(&self->_curStage);
    self->_batch = nil;
    self->_batchSize = 0;
    self->_batchRetire = nil;
    self->_retiredCount = self->_retiredBytes = 0;
    if (__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) {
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
    BOOL world = self->_temporal.currHasWorld;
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
                @synchronized(self) { PSTimingGpuBatch(&self->_timing, end - start, world); }
            }
        }
        if (finished.status == MTLCommandBufferStatusError) {
            @synchronized(self) {
                ++self->_gpuErrors;
                if (!self->_gpuFailure) self->_gpuFailure = [NSString stringWithFormat:@"GPU error • %@", finished.error];
            }
        }
        for (PSBufferBatch *chunk = retired; chunk; chunk = chunk->previous) {
            ps_fast_lock(&self->_poolLock);
            for (unsigned i = 0; i < chunk->count; ++i) {
                unsigned slot = PSBufferReturn(&self->_buffers, chunk->sizes[i]);
                if (slot) self->_bufPool[slot] = chunk->items[i];
            }
            ps_fast_unlock(&self->_poolLock);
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
    self->_lastCommitted = cb;
    [self->_submission unlock];
    if (wait) {
        double start = CACurrentMediaTime();
        [cb waitUntilCompleted];
        self->_work.waits += CACurrentMediaTime() - start;
        ++self->_work.fences;
    }
}

void ps_metal_commit_batch(PSMetalD3D11 *self, BOOL wait) {
    ps_metal_commit_batch_internal(self, wait, 0, 1);
}

void ps_metal_finish_batch(PSMetalD3D11 *self, BOOL wait) {
    ps_metal_drain_clears(self);
    ps_metal_commit_batch(self, wait);
}

static void bkFlush(void *u) {
    ps_metal_finish_batch((__bridge PSMetalD3D11 *)u, 0);
}

id<MTLCommandBuffer> ps_metal_batch(PSMetalD3D11 *self) {
    if (__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) return nil;
    if (self->_batchSize >= 1024) ps_metal_commit_batch(self, 0);
    if (!self->_batch) {
        @autoreleasepool { self->_batch = [self->_queue commandBuffer]; }
        if (self->_batch) ++self->_batchSeq;
    }
    self->_batchSize++;
    return self->_batch;
}

id<MTLBlitCommandEncoder> ps_metal_blit_encoder(PSMetalD3D11 *self) {
    ps_metal_end_pass(self, PS_PASS_TRANSFER);
    if (self->_blit) return self->_blit;
    id<MTLCommandBuffer> cb = ps_metal_batch(self);
    if (!cb) return nil;
    @autoreleasepool {
        self->_blit = [(id<MTLCommandBuffer>)cb blitCommandEncoder];
    }
    return self->_blit;
}

PSMetalD3D11Slot *ps_metal_alloc_slot(PSMetalD3D11 *self, PSHandleId hid) {
    if (hid == 0 || hid >= PS_D3D11_MAX_OBJECTS) return nil;
    PSMetalD3D11Slot *s = [PSMetalD3D11Slot new];
    s->bindingStamp = ++self->_bindingSerial;
    self->_slots[hid] = s;
    return s;
}

id<MTLTexture> ps_metal_create_texture(id<MTLDevice> device, NSUInteger type, NSUInteger fmt,
                                       uint32_t w, uint32_t h, uint32_t d,
                                       uint32_t mips, uint32_t arrayLen,
                                       NSUInteger storageMode, NSUInteger usage) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = type;
    td.pixelFormat = fmt;
    td.width = w;
    td.height = h;
    td.depth = d;
    td.mipmapLevelCount = mips;
    td.arrayLength = arrayLen;
    td.storageMode = storageMode;
    td.usage = usage;
    return [device newTextureWithDescriptor:td];
}

id<MTLTexture> ps_metal_make_private_tex2d(id<MTLDevice> dev, NSUInteger fmt,
                                           uint32_t w, uint32_t h, NSUInteger usage) {
    return ps_metal_create_texture(dev, MTLTextureType2D, fmt, w, h, 1, 1, 1, MTLStorageModePrivate, usage);
}

static id<MTLTexture> makeDummyTexture(id<MTLDevice> device, NSUInteger type) {
    id<MTLTexture> tex = ps_metal_create_texture(device, type, MTLPixelFormatRGBA8Unorm, 1, 1, 1, 1, 1,
                                                 MTLStorageModeShared, MTLTextureUsageShaderRead);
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

static MTLStencilDescriptor *stencilFace(PSD3D11StencilOpDesc op, const PSD3D11DepthStencilDesc *d) {
    MTLStencilDescriptor *f = [MTLStencilDescriptor new];
    f.stencilCompareFunction = d3dCompareToMetal(op.StencilFunc);
    f.readMask = d->StencilReadMask;
    f.writeMask = d->StencilWriteMask;
    f.stencilFailureOperation = op.StencilFailOp ? op.StencilFailOp - 1 : 0;
    f.depthFailureOperation = op.StencilDepthFailOp ? op.StencilDepthFailOp - 1 : 0;
    f.depthStencilPassOperation = op.StencilPassOp ? op.StencilPassOp - 1 : 0;
    return f;
}

id<MTLDepthStencilState> ps_metal_make_depth_state(PSMetalD3D11 *self,
                                                   PSD3D11DepthStencilDesc state, unsigned flags) {
    @autoreleasepool {
        if (flags & PS_D3D_DSV_READ_ONLY_DEPTH) state.DepthWriteMask = 0;
        if (flags & PS_D3D_DSV_READ_ONLY_STENCIL) state.StencilWriteMask = 0;
        const PSD3D11DepthStencilDesc *desc = &state;
        MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
        d.depthCompareFunction = desc->DepthEnable ? d3dCompareToMetal(desc->DepthFunc) : MTLCompareFunctionAlways;
        d.depthWriteEnabled = (desc->DepthEnable && desc->DepthWriteMask) ? 1 : 0;
        if (desc->StencilEnable) {
            d.frontFaceStencil = stencilFace(desc->FrontFace, desc);
            d.backFaceStencil = stencilFace(desc->BackFace, desc);
        }
        return [self->_device newDepthStencilStateWithDescriptor:d];
    }
}

// ---- Shader Cache, Prewarm, and Async Compilation ----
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
    ps_fast_lock(&self->_archiveLock);
    if (!self->_shaderDiskDelta) {
        self->_shaderDiskDelta = [NSMutableData dataWithLength:0];
        if (!self->_shaderDiskHasHeader) {
            PSShaderDiskHeader hdr = {
                PS_SHADER_CACHE_MAGIC, PS_SHADER_CACHE_VER, (uint32_t)sizeof(PSDxbcShaderInfo), 0u
            };
            [self->_shaderDiskDelta appendBytes:&hdr length:sizeof(hdr)];
        }
    }
    PSShaderDiskRecord rec = {0};
    rec.h1 = h1;
    rec.h2 = h2;
    rec.mslLen = (uint32_t)msl_len;
    rec.stage = stage;
    rec.info = *info;
    [self->_shaderDiskDelta appendBytes:&rec length:sizeof(rec)];
    [self->_shaderDiskDelta appendBytes:msl length:msl_len];
    ps_fast_unlock(&self->_archiveLock);
}

static PSShaderJob *queueShaderJob(PSMetalD3D11 *self, uint64_t h1, uint64_t h2, uint8_t stage,
                                   unsigned empty, const char *msl, size_t msl_len,
                                   NSString *entry, const PSDxbcShaderInfo *info, uint32_t *canonIdOut) {
    NSString *src = [[NSString alloc] initWithBytes:msl length:msl_len encoding:NSUTF8StringEncoding];
    if (!src) return nil;
    if (!entry) {
        char entryBuf[24];
        PSDxbcFormatEntry(stage, h1, entryBuf);
        entry = [NSString stringWithUTF8String:entryBuf];
        if (!entry) return nil;
    }
    PSShaderJob *job = [PSShaderJob new];
    job->source = src;
    job->device = self->_device;
    job->options = self->_compileOpts;
    job->entry = entry;
    job->info = *info;
    // A session launched at Native can switch to upscaling during play.
    job->captureMotion = self->_temporalRequested && self->_temporalSupported;
    job->ready = [NSCondition new];
    if (empty < PS_SHADER_SLOTS) {
        self->_shaderKeys[empty] = (PSShaderKey){h1, h2, stage};
        self->_shaderJobs[empty] = job;
        if (canonIdOut) *canonIdOut = empty + 1u;
    }
    [self->_compiler addOperation:job];
    return job;
}

static void bindShaderSlot(PSMetalD3D11 *self, PSHandleId hid, PSShaderJob *job, uint32_t canonId) {
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->canonId = canonId ? canonId : (uint32_t)hid;
    s->shaderInfo = &job->info;
    if (__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) s->function = job->result;
    else s->shader = job;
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
    @autoreleasepool {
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

        self->_shaderDiskHasHeader = 1;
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
            queueShaderJob(self, rec.h1, rec.h2, rec.stage, empty, msl, rec.mslLen, nil, &rec.info, NULL);
        }
    }
}

static int bkReuseShader(void *u, PSHandleId hid, PSObjKind kind, uint64_t h1, uint64_t h2) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    uint8_t stage = (kind == PS_OBJ_VS) ? PS_DXBC_VERTEX : PS_DXBC_PIXEL;
    int found = findShaderSlot(self, h1, h2, stage, NULL);
    if (found < 0) return 0;
    if (!hid) return 1;
    ++self->_shaderHits;
    bindShaderSlot(self, hid, self->_shaderJobs[found], (uint32_t)found + 1u);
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
        NSString *entry = (dxbc && len) ? nil : ((kind == PS_OBJ_VS) ? @"vsMain" : @"psMain");
        job = queueShaderJob(self, h1, h2, stage, empty, msl, msl_len, entry, info, &canonId);
        if (!job) return 0;
        if (canonId && dxbc && len) appendDiskShader(self, h1, h2, stage, info, msl, msl_len);
        ++self->_shaderQueued;
    }
    bindShaderSlot(self, hid, job, canonId);
    return 1;
}

static void finalizeResolvedShader(PSMetalD3D11 *self, PSMetalD3D11Slot *slot,
                                   PSShaderJob *job, PSHandleId hid) {
    slot->function = job->result;
    slot->shader = nil;
    if (!slot->function && ![job isCancelled]) {
        ++self->_rt.stats.shader_errors;
        @autoreleasepool {
            ps_metal_set_failure(self, [NSString stringWithFormat:@"Shader %u (%@) failed • %@",
                hid, job->entry, (id)job->failure ?: @"missing entry point"]);
        }
    }
}

void ps_metal_resolve_shader_pair(PSMetalD3D11 *self,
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

// ---- PSO Cache & Binary Archive ----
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
        case PS_FMT_R16G16_UNORM:       return MTLVertexFormatUShort2Normalized;
        case PS_FMT_R16G16B16A16_UNORM: return MTLVertexFormatUShort4Normalized;
        case PS_FMT_R16G16B16A16_UINT:  return MTLVertexFormatUShort4;
        case PS_FMT_R16G16_UINT:        return MTLVertexFormatUShort2;
        case PS_FMT_R16G16_SNORM:       return MTLVertexFormatShort2Normalized;
        case PS_FMT_R8G8B8A8_SNORM:     return MTLVertexFormatChar4Normalized;
        case PS_FMT_R8G8B8A8_SINT:      return MTLVertexFormatChar4;
        case PS_FMT_R32_UINT:           return MTLVertexFormatUInt;
        case PS_FMT_R32G32_UINT:        return MTLVertexFormatUInt2;
        case PS_FMT_R32G32B32A32_UINT:  return MTLVertexFormatUInt4;
        case PS_FMT_R8G8B8A8_UINT:      return MTLVertexFormatUChar4;
        case PS_FMT_R8G8B8A8_UNORM:     return MTLVertexFormatUChar4Normalized;
        case PS_FMT_B8G8R8A8_UNORM:     return MTLVertexFormatUChar4Normalized_BGRA;
        default:                        return MTLVertexFormatInvalid;
    }
}

static MTLVertexDescriptor *makeLayout(const PSD3D11InputLayoutDesc *layout,
                                       const PSDxbcShaderInfo *info, const PSPsoKey *key) {
    MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
    unsigned offsets[15] = {0}, found = 0;
    for (unsigned i = 0; i < layout->Count; i++) {
        const PSD3D11InputElement *e = &layout->Elements[i];
        // An unused stream may be outside Metal's available vertex slots.
        // The found mask below still rejects a missing live attribute.
        if (e->InputSlot >= 15) continue;
        unsigned offset = e->AlignedByteOffset == 0xffffffffu ? offsets[e->InputSlot] : e->AlignedByteOffset;
        offsets[e->InputSlot] = offset + dxgiBytesPerPixel(e->Format);
        for (unsigned j = 0; j < info->vs_input_count; j++) {
            const PSDxbcInputAttr *attr = &info->vs_inputs[j];
            if (e->SemanticIndex != attr->semantic_index || !PSSemanticEq(e->SemanticName, attr->name)) continue;
            unsigned fmt = dxgiToVertexFormat(e->Format);
            if (!fmt || attr->reg >= 31 || !key->strides[e->InputSlot]) return nil;
            unsigned b = 16 + e->InputSlot;
            vd.attributes[attr->reg].format = fmt;
            vd.attributes[attr->reg].offset = offset;
            vd.attributes[attr->reg].bufferIndex = b;
            vd.layouts[b].stride = key->strides[e->InputSlot];
            vd.layouts[b].stepFunction = e->InputSlotClass ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
            vd.layouts[b].stepRate = e->InstanceDataStepRate ? e->InstanceDataStepRate : 1;
            found |= 1u << j;
        }
    }
    return found == ((1u << info->vs_input_count) - 1) ? vd : nil;
}

static void applyBlend(MTLRenderPipelineColorAttachmentDescriptor *a, const PSD3D11RTBlendDesc *d) {
    unsigned m = d->RenderTargetWriteMask;
    a.writeMask = ((m & 1) << 3) | ((m & 2) << 1) | ((m & 4) >> 1) | ((m & 8) >> 3);
    a.blendingEnabled = d->BlendEnable != 0;
    if (!d->BlendEnable) return;
    a.sourceRGBBlendFactor = PSMetalBlendFactor(d->SrcBlend, 0);
    a.destinationRGBBlendFactor = PSMetalBlendFactor(d->DestBlend, 0);
    a.sourceAlphaBlendFactor = PSMetalBlendFactor(d->SrcBlendAlpha, 1);
    a.destinationAlphaBlendFactor = PSMetalBlendFactor(d->DestBlendAlpha, 1);
    a.rgbBlendOperation = d->BlendOp ? d->BlendOp - 1 : 0;
    a.alphaBlendOperation = d->BlendOpAlpha ? d->BlendOpAlpha - 1 : 0;
}

static void enqueueArchivePso(PSMetalD3D11 *self, MTLRenderPipelineDescriptor *pd) {
    if (!self->_archiveQueue || !self->_binaryArchive || !self->_archiveURL) return;
    if (__atomic_load_n(&self->_archivePending, __ATOMIC_RELAXED) >= 128) return;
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

BOOL ps_metal_get_or_build_pso(
    __unsafe_unretained PSMetalD3D11 *self, const PSD3D11PipelineState *st, PSHandleId depthView, BOOL wantStencil,
    __unsafe_unretained id<MTLFunction> motionVS, __unsafe_unretained id<MTLFunction> motionPS,
    __unsafe_unretained PSMetalD3D11Slot *vs,
    __unsafe_unretained PSMetalD3D11Slot *ps,
    const PSDxbcShaderInfo *info,
    __unsafe_unretained id<MTLRenderPipelineState> *psoOut,
    unsigned *streamsOut) {
    if ((vs && vs->shader) || (ps && ps->shader))
        ps_metal_resolve_shader_pair(self, vs, st->vs, ps, st->ps);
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

    unsigned cached = PSPsoFind(&self->_pipelines, &key);
    if (cached) {
        *psoOut = self->_psoCache[cached];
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
                ps_metal_set_failure(self, [NSString stringWithFormat:@"Layout %u incompatible with VS %u", st->input_layout, st->vs]);
                return 0;
            }
            pd.vertexDescriptor = vd;
        }
        const PSD3D11BlendDesc *blendDesc = (bs && bs->canonId && bs->canonId <= self->_canonBlends.count)
            ? &self->_canonBlends.items[bs->canonId - 1u]
            : PSD3D11GetBlendDesc(&self->_rt, st->blend_state);
        if (blendDesc) pd.alphaToCoverageEnabled = blendDesc->AlphaToCoverageEnable != 0;
        for (unsigned i = 0; i < PS_D3D11_MAX_RTV; i++) {
            if (!key.rtv_fmt[i]) continue;
            pd.colorAttachments[i].pixelFormat = key.rtv_fmt[i];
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
        // Synchronize binary archive lookup with background add/serialize ops.
        if (self->_binaryArchiveArray) {
            pd.binaryArchives = self->_binaryArchiveArray;
            ps_fast_lock(&self->_archiveLock);
            pso = [(id<MTLDevice>)self->_device
                newRenderPipelineStateWithDescriptor:pd
                                             options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                          reflection:NULL
                                               error:&err];
            ps_fast_unlock(&self->_archiveLock);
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
            ps_metal_set_failure(self, [NSString stringWithFormat:@"Pipeline VS %u PS %u • %@", st->vs, st->ps, err]);
    }
    if (pso) {
        ++self->_work.builds;
        if (self->_pipelines.count == PS_PSO_CACHE_MAX) ++self->_work.evictions;
        unsigned index = PSPsoInsert(&self->_pipelines, &key);
        self->_psoCache[index] = pso;
        *psoOut = pso;
        return 1;
    }
    ++self->_drawFailures.pipeline;
    return 0;
}

static void serializeArchivesNow(PSMetalD3D11 *s) {
    if (!s) return;
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL archiveWrote = 0;
    ps_fast_lock(&s->_archiveLock);
    if (s->_archiveDirty && s->_binaryArchive && s->_archiveURL && s->_archiveTmpURL) {
        NSError *err = nil;
        [fm removeItemAtURL:s->_archiveTmpURL error:NULL];
        archiveWrote = [s->_binaryArchive serializeToURL:s->_archiveTmpURL error:&err];
    }
    if (s->_shaderDiskDelta && s->_shaderDiskDelta.length && s->_shaderCacheURL) {
        const char *path = s->_shaderCacheURL.fileSystemRepresentation;
        if (path) {
            int flags = s->_shaderDiskHasHeader ? (O_WRONLY | O_CREAT | O_APPEND) : (O_WRONLY | O_CREAT | O_TRUNC);
            int fd = open(path, flags, 0644);
            if (fd >= 0) {
                const uint8_t *p = (const uint8_t *)s->_shaderDiskDelta.bytes;
                NSUInteger rem = s->_shaderDiskDelta.length;
                while (rem) {
                    long w = write(fd, p, rem);
                    if (w <= 0) break;
                    p += w;
                    rem -= (NSUInteger)w;
                }
                close(fd);
                if (!rem) {
                    s->_shaderDiskHasHeader = 1;
                    s->_shaderDiskDelta = nil;
                }
            }
        }
    }
    ps_fast_unlock(&s->_archiveLock);
    if (archiveWrote) {
        NSError *err = nil;
        [fm removeItemAtURL:s->_archiveURL error:NULL];
        if ([fm moveItemAtURL:s->_archiveTmpURL toURL:s->_archiveURL error:&err]) {
            ps_fast_lock(&s->_archiveLock);
            s->_archiveDirty = 0;
            s->_archiveUnsaved = 0;
            ps_fast_unlock(&s->_archiveLock);
        } else {
            [fm removeItemAtURL:s->_archiveTmpURL error:NULL];
        }
    }
}

static void runArchiveOp(PSMetalD3D11 *s, MTLRenderPipelineDescriptor *desc, BOOL serialize, BOOL cancelled) {
    if (!s) return;
    if (!serialize) __atomic_sub_fetch(&s->_archivePending, 1, __ATOMIC_RELAXED);
    if (!s->_binaryArchive || !s->_archiveURL) return;
    if (serialize) {
        serializeArchivesNow(s);
        return;
    }
    if (cancelled || !desc) return;
    BOOL flush = 0;
    ps_fast_lock(&s->_archiveLock);
    NSError *err = nil;
    if ([s->_binaryArchive addRenderPipelineFunctionsWithDescriptor:desc error:&err]) {
        s->_archiveDirty = 1;
        ++s->_archiveAdded;
        if (++s->_archiveUnsaved >= 256u) flush = 1;
    }
    ps_fast_unlock(&s->_archiveLock);
    if (flush) serializeArchivesNow(s);
}

@implementation PSArchiveOp
- (void)main {
    @autoreleasepool {
        runArchiveOp(self->owner, self->desc, self->serialize, [self isCancelled]);
        self->desc = nil;
    }
}
@end

static void stopSubmissionAndCompiler(PSMetalD3D11 *self, BOOL cancelArchives) {
    [self->_submission lock];
    __atomic_store_n(&self->_suspended, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&self->_completedBatchSeq, UINT64_MAX, __ATOMIC_RELEASE);
    self->_paused = 0;
    [self->_submission broadcast];
    [self->_submission unlock];
    [self->_compiler cancelAllOperations];
    self->_archiveQueue.suspended = 0;
    if (cancelArchives) [self->_archiveQueue cancelAllOperations];
}

// ---- PSMetalD3D11 Lifecycle & Telemetry ----
NSString *PSThermalStateName(NSInteger state) {
    switch (state) {
        case NSProcessInfoThermalStateNominal: return @"nominal";
        case NSProcessInfoThermalStateFair: return @"fair";
        case NSProcessInfoThermalStateSerious: return @"serious";
        case NSProcessInfoThermalStateCritical: return @"critical";
        default: return @"unknown";
    }
}

static void appendFrameTotals(NSMutableString *report, NSString *label, const PSFrameTotals *sum) {
    if (!sum->frames) return;
    double n = sum->frames, ms = 1000.0 / n;
    [report appendFormat:@"%@ • session mean over %u frames, %.0f draws, D3D %.2f ms, GPU wait %.2f ms, drawable wait %.2f ms",
        label, sum->frames, sum->draws / n, sum->d3d * ms, sum->waits * ms, sum->drawable * ms];
    if (sum->threadSamples)
        [report appendFormat:@", present thread CPU %.2f ms (%u samples), CS wait %.2f ms",
            sum->cpuThread * 1000.0 / sum->threadSamples, sum->threadSamples, sum->cpuCs * ms];
    [report appendFormat:@"\n%@ constants per frame • %.1f changed, %.1f unchanged (%.1f KiB), %.1f write maps, %.1f KiB staged\n",
        label, sum->changed / n, sum->unchanged / n, sum->unchangedBytes / (1024.0 * n),
        sum->writeMaps / n, sum->stagedBytes / (1024.0 * n)];
    PSRenderPassCounts p = sum->passes;
    [report appendFormat:@"%@ passes per frame • %.2f total (%.2f guest color, %.2f depth only, %.2f native, %.2f clear only, %.2f restores), %.3f backgrounds merged, %.3f tone-map clears folded, %.3f depth clears replaced\n",
        label, PSRenderPassTotal(p) / n, p.color / n, p.depthOnly / n, p.native / n,
        p.clearOnly / n, p.restores / n, p.backgrounds / n, p.toneClears / n, p.replacedDepthClears / n];
    [report appendFormat:@"%@ guest restores per frame • %.3f merged with draws, %.3f separate for draws, %.3f for transfers\n",
        label, p.mergedRestores / n, p.drawRestores / n, (p.restores - p.drawRestores) / n];
    if (!p.color) return;
    static const char *const names[PS_PASS_END_COUNT] = {
        [PS_PASS_COLOR_INPUT] = "color to input", [PS_PASS_COLOR_CHANGE] = "other color change",
        [PS_PASS_DEPTH_CHANGE] = "depth change", [PS_PASS_NATIVE] = "native",
        [PS_PASS_MOTION] = "motion", [PS_PASS_STENCIL] = "stencil", [PS_PASS_VISIBILITY] = "visibility",
        [PS_PASS_CLEAR] = "clear", [PS_PASS_DRAIN] = "pending clear", [PS_PASS_TRANSFER] = "transfer",
        [PS_PASS_UPSCALE] = "upscale", [PS_PASS_PRESENT] = "present", [PS_PASS_SUBMIT] = "submit",
        [PS_PASS_RELEASE] = "release"
    };
    [report appendFormat:@"%@ guest color ends per frame • passes (MP loaded/stored)", label];
    for (unsigned i = 0; i < PS_PASS_END_COUNT; ++i) {
        const PSMetalColorTotals *end = &sum->colors.ends[i];
        if (end->passes)
            [report appendFormat:@", %s %.3f (%.3f/%.3f)", names[i], end->passes / n,
                end->loaded / (n * 1e6), end->stored / (n * 1e6)];
    }
    [report appendString:@"\n"];
    uint64_t stored = sum->colors.ends[PS_PASS_COLOR_CHANGE].stored;
    if (stored) {
        const PSMetalFirstUses *uses = &sum->firstUses;
        const uint64_t *pixels = uses->pixels;
        double mp = 1.0 / (n * 1e6);
        [report appendFormat:@"%@ other color change first use (MP/frame) • %.3f stored, %.3f shader, %.3f load, "
            "%.3f other read, %.3f clear, %.3f replaced, %.3f partial, %.3f released, %.3f untracked, "
            "%.3f unresolved, %.3f first used in later frames\n",
            label, stored * mp, pixels[PS_USE_SHADER] * mp, pixels[PS_USE_LOAD] * mp,
            pixels[PS_USE_READ] * mp, pixels[PS_USE_CLEAR] * mp, pixels[PS_USE_REPLACE] * mp,
            pixels[PS_USE_PARTIAL] * mp, pixels[PS_USE_RELEASE] * mp, pixels[PS_USE_UNTRACKED] * mp,
            PSMetalUnresolvedColors(uses, stored) * mp, uses->laterFrame * mp];
        if (uses->noLoadCandidates)
            [report appendFormat:@"%@ stored without load or observed read • %.3f MP/frame, largest %ux%u DXGI %u\n",
                label, uses->noLoadCandidates * mp, uses->largest.width, uses->largest.height, uses->largest.format];
    }
}

@implementation PSMetalD3D11

- (instancetype)initWithDevice:(id<MTLDevice>)device width:(uint32_t)width height:(uint32_t)height
                   outputWidth:(uint32_t)outputWidth outputHeight:(uint32_t)outputHeight
                      temporal:(BOOL)temporal {
    self = [super init];
    if (!self || !device) return nil;
    _device = device;
    _frameRateLimit = PS_DEFAULT_FPS;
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
    ps_fast_init(&_archiveLock);
    ps_fast_init(&_poolLock);
    _compileOpts = [MTLCompileOptions new];
    if (_compileOpts) {
        _compileOpts.optimizationLevel = MTLLibraryOptimizationLevelDefault;
        _compileOpts.mathMode = MTLMathModeFast;
    }
    _compilerMaxOps = 2;
    _compiler = [NSOperationQueue new];
    _compiler.maxConcurrentOperationCount = _compilerMaxOps;
    _compiler.qualityOfService = NSQualityOfServiceUtility;
    _archiveQueue = [NSOperationQueue new];
    _archiveQueue.maxConcurrentOperationCount = 1;
    _archiveQueue.qualityOfService = NSQualityOfServiceUtility;
    // Load a single shared MTLBinaryArchive (synchronized via _archiveLock)
    // and batched persistent shader cache at session start.
    @autoreleasepool {
        NSFileManager *fm = [NSFileManager defaultManager];
        NSURL *appSup = [fm URLForDirectory:NSApplicationSupportDirectory inDomain:NSUserDomainMask
                          appropriateForURL:nil create:1 error:NULL];
        NSURL *dir = [appSup URLByAppendingPathComponent:@"PeakSouls" isDirectory:1];
        if (dir) {
            [fm createDirectoryAtURL:dir withIntermediateDirectories:1 attributes:nil error:NULL];
            _archiveURL = [dir URLByAppendingPathComponent:@"pso-cache-v6.metallib" isDirectory:0];
            _archiveTmpURL = [dir URLByAppendingPathComponent:@"pso-cache-v6.tmp" isDirectory:0];
            _shaderCacheURL = [dir URLByAppendingPathComponent:@"shaders-v2.bin" isDirectory:0];
            if (_archiveURL) {
                MTLBinaryArchiveDescriptor *bd = [MTLBinaryArchiveDescriptor new];
                NSError *err = nil;
                if ([fm fileExistsAtPath:_archiveURL.path]) {
                    bd.url = _archiveURL;
                    _binaryArchive = [(id<MTLDevice>)device newBinaryArchiveWithDescriptor:bd error:&err];
                    if (!_binaryArchive) [fm removeItemAtURL:_archiveURL error:NULL];
                }
                if (!_binaryArchive) {
                    bd.url = nil;
                    err = nil;
                    _binaryArchive = [(id<MTLDevice>)device newBinaryArchiveWithDescriptor:bd error:&err];
                }
                if (_binaryArchive) _binaryArchiveArray = @[_binaryArchive];
            }
            loadPrewarmedShaders(self);
        }
    }
    PSD3D11DepthStencilDesc depth = {.DepthEnable=1, .DepthWriteMask=1, .DepthFunc=2}; // LESS
    _defaultDepth[0] = ps_metal_make_depth_state(self, depth, 0);
    _defaultDepth[1] = ps_metal_make_depth_state(self, depth, PS_D3D_DSV_READ_ONLY_DEPTH);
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
    __builtin_memset(_zeroConstants.contents, 0, 65536);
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
    bk.user         = (__bridge void *)self;
    bk.reuse_shader = bkReuseShader;
    bk.create_shader = bkCreateShader;
    bk.flush        = bkFlush;
    ps_metal_backend_bind(&bk);
    ps_metal_present_bind(&bk);
    PSD3D11Init(&_rt, &bk, width, height);
    _rt.fixed_display = 1;
    return self;
}

- (PSD3D11Runtime *)runtime { return &_rt; }
- (BOOL)supportsBC { return _supportsBC; }
- (uint32_t)cachedPipelineCount { return _pipelines.count; }

- (BOOL)attachOutput:(CAMetalLayer *)output {
    return ps_metal_attach_output(self, output);
}
- (void)requestWidth:(uint32_t)width height:(uint32_t)height completion:(void (^)(BOOL applied))completion {
    ps_metal_request_size(self, width, height, completion);
}

- (NSString *)failure {
    @synchronized(self) { return _failure ?: _gpuFailure; }
}
- (unsigned)displayedFrames { return __atomic_load_n(&_displayed, __ATOMIC_RELAXED); }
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
    NSString *thermal = PSThermalStateName([NSProcessInfo processInfo].thermalState);
    return [NSString stringWithFormat:
        @"submitted %u, displayed %u, age ms %.0f/%.0f, GPU errors %u, Metal %.0f MiB, thermal %@",
        frame, self.displayedFrames, submitted ? (now - submitted) * 1000 : -1,
        displayed ? (now - displayed) * 1000 : -1, errors, (double)_device.currentAllocatedSize / 1048576.0, thermal];
}

- (unsigned)discardReusableBuffers {
    // Only completed command buffers return storage here. Never release a
    // mapped resource or a buffer the current encoder is still referencing.
    ps_fast_lock(&_poolLock);
    unsigned bytes = _buffers.bytes;
    for (unsigned i = 1; i <= _buffers.used; ++i) _bufPool[i] = nil;
    _buffers = (PSBufferPool){0};
    for (unsigned i = 0; i < _stagePoolCount; ++i) {
        _stagePool[i] = nil;
        bytes += PS_STAGE_SLAB_BYTES;
    }
    _stagePoolCount = 0;
    ps_fast_unlock(&_poolLock);
    return bytes;
}

- (void)setFrameRateLimit:(unsigned)fps {
    __atomic_store_n(&_frameRateLimit, PSFrameRateAt(PSFrameRateIndex(fps)), __ATOMIC_RELAXED);
}

- (unsigned)frameRateLimit {
    return __atomic_load_n(&_frameRateLimit, __ATOMIC_RELAXED);
}

- (double)activeSeconds {
    @synchronized(self) { return _timing.activeSeconds; }
}

- (void)setPaused:(BOOL)paused {
    [_submission lock];
    if (__atomic_load_n(&_suspended, __ATOMIC_ACQUIRE) || paused == _paused) {
        [_submission unlock];
        return;
    }
    _paused = paused;
    if (!paused) {
        PSMetalTemporalResetHistory(&_temporal);
        // Exclude the time spent in the background from the next interval.
        @synchronized(self) {
            _timing.displayed.previous = 0;
            _timing.submitted.previous = 0;
            _pacer = (PSFramePacer){0};
        }
    }
    id<MTLCommandBuffer> pending = paused ? _lastCommitted : nil;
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
    stopSubmissionAndCompiler(self, 1);
}

- (void)finishRendering {
    // All guest workers have exited. Don't submit another command buffer
    // or encode pending clears for a surface that is going away, but DO
    // let pending PSO archive insertions finish before serializing to disk.
    stopSubmissionAndCompiler(self, 0);
    _bytesBeforeDrain = _device.currentAllocatedSize;
    PSMetalResetClears(&_clears);
    ps_metal_end_blit(self);
    ps_metal_end_pass(self, PS_PASS_RELEASE);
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
    PSAOTLogLine("metal", "wait for last submission");
#endif
    [pending waitUntilCompleted];
    pending = nil;
#ifdef PS_AOT
    PSAOTLogLine("metal", "drain compiler");
#endif
    [_compiler waitUntilAllOperationsAreFinished];
    [_archiveQueue waitUntilAllOperationsAreFinished];
    serializeArchivesNow(self);
#ifdef PS_AOT
    PSAOTLogLine("metal", "release resources");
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
        _binaryArchiveArray = nil;
        _binaryArchive = nil;
        _archiveQueue = nil;
        _archiveURL = nil;
        _archiveTmpURL = nil;
        _shaderCacheURL = nil;
        _shaderDiskDelta = nil;
        for (unsigned i = 1; i <= _pipelines.used; ++i) _psoCache[i] = nil;
        for (unsigned i = 1; i < _rt.next_unused; ++i) _slots[i] = nil;
        _screen = nil;
        _screenGamma = nil;
        _movieScreen = nil;
        _temporalMotionCS = nil;
        ps_metal_release_temporal_targets(self);
        for (unsigned i = 0; i < PS_SCALE_PSO_COUNT; ++i) _scaleColor[i] = nil;
        _scaleDesc = nil;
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
    malloc_zone_pressure_relief(NULL, 0);
#ifdef PS_AOT
    PSAOTLogLine("metal", [NSString stringWithFormat:@"drained %.1f -> %.1f MiB, session cache only",
        (double)_bytesBeforeDrain / 1048576.0, (double)_device.currentAllocatedSize / 1048576.0].UTF8String);
#endif
}

- (NSString *)timingReport {
    PSFrameTiming snapshot;
    unsigned bw, bh, dw, dh, shaderWaits;
    uint64_t shaderUS, shaderMaxUS;
    @synchronized(self) {
        snapshot = _timing;
        shaderWaits = _shaderWaits;
        shaderUS = _shaderWaitUS;
        shaderMaxUS = _shaderMaxUS;
        bw = _backWidth; bh = _backHeight; dw = _drawableWidth; dh = _drawableHeight;
    }
    PSTimingSummary display = PSTimingSummarize(&snapshot.displayed);
    PSTimingSummary submit = PSTimingSummarize(&snapshot.submitted);
    PSTimingSummary drawable = PSTimingSummarize(&snapshot.drawable);
    PSTimingSummary gpu = PSTimingSummarize(&snapshot.gpuBatch);
    PSFrameCost worst = PSTimingWorst(&snapshot);
    double d3d = 0, pipelines = 0, waits = 0;
    unsigned builds = 0, evictions = 0, reuses = 0, allocations = 0;
    for (unsigned i = 0; i < snapshot.submitted.count; ++i) {
        const PSFrameCost *f = &snapshot.costs[i];
        d3d += f->d3d;
        pipelines += f->pipelines;
        waits += f->waits;
        builds += f->builds;
        evictions += f->evictions;
        reuses += f->reuses;
        allocations += f->allocations;
    }
    double meanMS = snapshot.submitted.count ? 1000.0 / snapshot.submitted.count : 0;
    NSMutableString *report = [NSMutableString stringWithCapacity:2048];
    [report appendString:@"FPS cap • submitted frames"];
    for (unsigned i = 0; i < PS_FPS_COUNT; ++i)
        if (snapshot.capFrames[i])
            [report appendFormat:@", %u at %u FPS", snapshot.capFrames[i], PSFrameRateAt(i)];
    [report appendString:@"\n"];
    [report appendFormat:@"Resolution • requested %ux%u, backbuffer %ux%u, drawable %ux%u, %u mismatched frames\n",
        _rt.display_width, _rt.display_height, bw, bh, dw, dh, snapshot.drawableMismatches];
    const unsigned *samples = snapshot.thermalSamples;
    [report appendFormat:@"Thermal samples • %.0f s active, nominal %u, fair %u, serious %u, critical %u",
        snapshot.activeSeconds, samples[0], samples[1], samples[2], samples[3]];
    if (samples[2] || samples[3])
        [report appendFormat:@", first serious or critical at %.1f s", snapshot.firstSerious];
    [report appendString:@"\n"];
#ifdef PS_AOT
    if (PSUIWide(_rt.display_width, _rt.display_height)) {
        PSUILayoutStats layout = PSRecompUILayoutStats();
        [report appendFormat:@"Wide UI • native transforms centered %u, left %u, right %u, full width %u\n",
            layout.centered, layout.left, layout.right, layout.bleed];
    }
#endif
    if (_temporalRequested) {
        const PSMetalTemporalStats *ts = &_temporal.stats;
        NSString *status = _rt.display_width == _outputWidth && _rt.display_height == _outputHeight ? @"native"
            : !_temporalSupported ? @"unsupported"
            : !_temporal.enabled ? @"unavailable"
            : _temporal.scalerReady ? @"active" : @"waiting";
        [report appendFormat:
            @"MetalFX Temporal • %@ (%ux%u -> %ux%u, scale %.2f-%.2f), world %u, resolved %u, composited %u, resets %u (cuts %u), "
             "objects %u frames (%u rigid / %u skinned), fxaa skipped %u, native UI %u, gamma %u\n",
            status, _rt.display_width, _rt.display_height, _outputWidth, _outputHeight,
            _temporalMinScale, _temporalMaxScale,
            ts->worldFrames, ts->temporalResolves, ts->worldComposites, ts->historyResets, ts->cameraCuts,
            ts->objectFrames, ts->rigidDraws, ts->skinnedDraws,
            ts->fxaaSkipped, ts->nativeUIDraws, ts->gammaFolded];
    }
    [report appendFormat:@"Shader first use • %u waits, %.1f ms total, %.1f ms longest\n",
        shaderWaits, shaderUS / 1000.0, shaderMaxUS / 1000.0];
    appendFrameTotals(report, @"Gameplay", &snapshot.world);
    appendFrameTotals(report, @"No world", &snapshot.other);
    if (snapshot.worldDisplay.count) {
        PSTimingSummary world = PSTimingSummarize(&snapshot.worldDisplay);
        [report appendFormat:@"Gameplay display • last %u intervals, %.1f FPS, p95 %.1f ms, %u over %.1f ms\n",
            snapshot.worldDisplay.count, 1000.0 / world.mean, world.p95, world.longIntervals,
            PSLongFrameMs(snapshot.worldDisplay.fps)];
    }
    if (snapshot.worldGpuBatch.count) {
        PSTimingSummary batches = PSTimingSummarize(&snapshot.worldGpuBatch);
        [report appendFormat:@"Gameplay GPU • last %u batches, mean %.2f ms, p95 %.2f ms\n",
            snapshot.worldGpuBatch.count, batches.mean, batches.p95];
    }
    [report appendFormat:
        @"Frame timing • %u display intervals, %.1f FPS, %u over %.1f ms\n"
        "Timing p95/max (ms) • display %.1f/%.1f, submit gap %.1f/%.1f, drawable wait %.1f/%.1f, GPU batch %.1f/%.1f\n"
        "Last %u submit gaps • mean D3D %.2f ms (pipeline %.2f, GPU wait %.2f), %u builds, %u evicted, buffers %u reused / %u new\n"
        "Slowest submit (ms) • %u draws, D3D %.2f, outside D3D ~%.2f (cpu %.2f, wait %.2f, cs %.2f, io %.2f, fmod %.2f), pipelines %.2f (%u builds), shader wait %.2f, buffers %.2f (%u new), GPU wait %.2f (%u fences), drawable %.2f",
        snapshot.displayed.count, display.mean > 0 ? 1000.0 / display.mean : 0.0, display.longIntervals,
        PSLongFrameMs(snapshot.displayed.fps),
        display.p95, display.max, submit.p95, submit.max, drawable.p95, drawable.max, gpu.p95, gpu.max,
        snapshot.submitted.count, d3d * meanMS, pipelines * meanMS, waits * meanMS, builds, evictions, reuses, allocations,
        worst.draws, worst.d3d * 1000, submit.max > worst.d3d * 1000 ? submit.max - worst.d3d * 1000 : 0,
        worst.cpuThread * 1000, worst.cpuWait * 1000, worst.cpuCs * 1000, worst.cpuIo * 1000, worst.cpuFmod * 1000,
        worst.pipelines * 1000, worst.builds, worst.shaders * 1000, worst.buffers * 1000, worst.allocations,
        worst.waits * 1000, worst.fences, worst.drawable * 1000];
    if (snapshot.bursts) {
        [report appendFormat:@"\nHitches • %u bursts >=1.8 frame intervals, latest first. BDT peak marks the longest gap near archive reads during world rendering.", snapshot.bursts];
        unsigned peakFrame = snapshot.scenePeak.frame;
        for (unsigned i = 0; i <= PS_HITCH_HISTORY; ++i) {
            BOOL extra = i == PS_HITCH_HISTORY;
            const PSHitch *h = extra ? &snapshot.scenePeak : &snapshot.hitches[i];
            if (!h->frame || (extra && !peakFrame)) continue;
            const PSFrameCost *p = &h->peak;
            BOOL peak = h->frame == peakFrame;
            if (peak) peakFrame = 0;
            [report appendFormat:
                @"\n%@ #%u %.1f ms • %u draws, CPU %.1f, wait %.1f, CS %.1f, D3D %.1f, lock %.1f, GPU wait %.1f, drawable %.1f, audio %.1f"
                 "\nReads %u (%.2f MiB), writes/flushes %u, I/O main/all %.1f/%.1f ms, BDT %.2f MiB/%.1f ms, prior ~500 ms %.2f MiB/%u tex, new %u tex/%u buf %.1f ms, PSO %u/%.1f ms, shader wait %.1f",
                peak ? @"BDT peak" : @"Hitch", h->frame, h->gap * 1000, p->draws,
                p->cpuThread * 1000, p->cpuWait * 1000, p->cpuCs * 1000, p->d3d * 1000, p->d3dLock * 1000,
                p->waits * 1000, p->drawable * 1000, p->cpuFmod * 1000,
                p->reads, p->readBytes / 1048576.0, p->writes, p->mainIo * 1000, p->cpuIo * 1000,
                p->archiveBytes / 1048576.0, p->archive * 1000, h->priorBytes / 1048576.0, h->priorTextures,
                p->textures, p->newBuffers, p->creation * 1000, p->builds, p->pipelines * 1000, p->shaders * 1000];
        }
    }
    return report;
}

- (NSString *)displayReport {
    NSString *timing = [NSString stringWithFormat:@"%@\nOcclusion queries %u (culled %u, visible %u)",
                        [self timingReport], _rt.stats.occlusion_ended, _occCulled, _occVisible];
    @synchronized(self) {
        NSString *errors = @"";
        if (_rt.stats.errors) {
            errors = [NSString stringWithFormat:
                @"\nD3D failures • AddRef %u, Release %u, unmap %u, shader %u, missing VS %u, missing PS %u, no PS or depth %u, topology %u, pipeline %u, encoder %u, depth %u%@%@",
                _rt.stats.invalid_addrefs, _rt.stats.invalid_releases, _rt.stats.invalid_unmaps, _rt.stats.shader_errors,
                _drawFailures.vertex, _drawFailures.fragment, _drawFailures.noOutput, _drawFailures.topology,
                _drawFailures.pipeline, _drawFailures.encoder, _drawFailures.depth, _firstRejected ? @"\n" : @"", _firstRejected ?: @""];
        }
        return [NSString stringWithFormat:@"Metal submitted %u, displayed %u, missed %u, GPU errors %u, D3D errors %u, allocated %.1f MiB\n%@\nMetal passes %u, draws sharing a pass %u, folded clears %u, shaders queued %u, cache hits %u\nPipeline hits %u, builds %u, archive %u hits / %u saved, evicted %u, redundant binds skipped %u%@\nD3D objects %u, peak %u, full %u, queries created %u, ended %u, read %u, missing commands %u, missing polls %u",
            _scheduled, __atomic_load_n(&_displayed, __ATOMIC_RELAXED), _missed, _gpuErrors, _rt.stats.errors,
            (double)(_bytesBeforeDrain ?: _device.currentAllocatedSize) / 1048576.0,
            timing, _renderPasses, _mergedDraws, _foldedClears, _shaderQueued, _shaderHits,
            _pipelines.hits, _pipelines.builds, _archiveHits, _archiveAdded, _pipelines.evictions, _skippedBinds, errors,
            _rt.stats.live_objects, _rt.stats.peak_objects, _rt.stats.allocation_failures,
            _rt.stats.queries_created, _rt.stats.queries_ended, _rt.stats.queries_read,
            _rt.stats.missing_query_commands, _rt.stats.missing_query_polls];
    }
}

- (void)shutdown {
    // finishRendering already released all backend slots and GPU objects.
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
