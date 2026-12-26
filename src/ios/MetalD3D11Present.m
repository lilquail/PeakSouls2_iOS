// Presentation, swapchain, MetalFX Temporal upscaler, motion-vector / native-UI / blit / movie pipelines, and display/scale management.
#import "MetalD3D11Private.h"

// ---- Native Color Scaling & MetalFX Temporal Upscaler ----
// Scale only when crossing between native composition and guest pixel coordinates.
// Preserve alpha for subsequent blending, thumbnail copies and readback.
void ps_metal_encode_scale_color(id<MTLRenderPipelineState> pipeline, id<MTLRenderCommandEncoder> enc,
                                 id<MTLTexture> src) {
    [enc setRenderPipelineState:pipeline];
    [enc setFragmentTexture:src atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
}

BOOL ps_metal_restore_guest_color(PSMetalD3D11 *self, PSMetalD3D11Slot *res, BOOL willWrite) {
    ps_metal_end_pass(self, PS_PASS_TRANSFER);
    ps_metal_end_blit(self);
    @autoreleasepool {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        MTLRenderPassColorAttachmentDescriptor *ca = pass.colorAttachments[0];
        ca.texture = res->texture;
        ca.loadAction = MTLLoadActionDontCare;
        ca.storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [ps_metal_batch(self) renderCommandEncoderWithDescriptor:pass];
        if (!enc) return 0;
        ps_metal_encode_scale_color(self->_scaleColor[PS_SCALE_PSO_COLOR], enc, res->nativeColor);
        [enc endEncoding];
        ++self->_renderPasses;
        ++self->_work.passes.restores;
    }
    markTextureUse(self, res, PS_USE_REPLACE);
    if (willWrite) res->nativeStamp = 0;
    return 1;
}

// A depth-tested guest draw needs the native image at guest resolution.
// Match the encoder's attachment formats, including a stencil plane attached
// just for a folded clear. The scale draw runs with depth/stencil disabled.
BOOL ps_metal_prepare_guest_restore(PSMetalD3D11 *self, const PSD3D11PipelineState *st,
                                    PSMetalD3D11Slot *dsv, BOOL wantStencil, PSMetalDrawTemporal *draw) {
    PSMetalD3D11Slot *color = draw->color;
    id<MTLTexture> depth = dsv ? dsv->texture : nil;
    if (PSMetalCanMergeRestore(st, draw->motionPS != nil, color->texture.width, color->texture.height,
                               depth.width, depth.height)) {
        unsigned slot = PS_SCALE_PSO_COLOR;
        if (depth) {
            switch (dsv->pixelFormat) {
                case MTLPixelFormatDepth16Unorm: slot = PS_SCALE_PSO_D16; break;
                case MTLPixelFormatDepth32Float: slot = PS_SCALE_PSO_D32; break;
                case MTLPixelFormatDepth32Float_Stencil8:
                    slot = wantStencil ? PS_SCALE_PSO_D32S8_STENCIL : PS_SCALE_PSO_D32S8;
                    break;
                default: slot = PS_SCALE_PSO_COUNT; break;
            }
        }
        if (slot < PS_SCALE_PSO_COUNT) {
            if (depth && !self->_scaleColor[slot]) {
                @autoreleasepool {
                    MTLRenderPipelineDescriptor *pd = self->_scaleDesc;
                    pd.depthAttachmentPixelFormat = dsv->pixelFormat;
                    pd.stencilAttachmentPixelFormat = wantStencil ? dsv->pixelFormat : 0;
                    self->_scaleColor[slot] = [self->_device newRenderPipelineStateWithDescriptor:pd error:NULL];
                }
            }
            draw->restorePSO = self->_scaleColor[slot];
            if (draw->restorePSO) return 1;
        }
    }
    if (!ps_metal_restore_guest_color(self, color, 1)) return 0;
    ++self->_work.passes.drawRestores;
    return 1;
}

static BOOL ensureNativeColor(PSMetalD3D11 *self, PSMetalD3D11Slot *res,
                              uint32_t width, uint32_t height) {
    if (!res->nativeColor) {
        uint32_t w = PSMetalNativeExtent(width, self->_rt.display_width, self->_outputWidth);
        uint32_t h = PSMetalNativeExtent(height, self->_rt.display_height, self->_outputHeight);
        res->nativeColor = ps_metal_make_private_tex2d(self->_device, MTLPixelFormatRGBA8Unorm, w, h,
                                                       MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    }
    return res->nativeColor != nil;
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
    if (self->_temporalScaler && self->_temporalDepthTex && self->_temporalOutHdrTex &&
        self->_temporalDepthTex.width == sceneW && self->_temporalDepthTex.height == sceneH &&
        self->_temporalOutHdrTex.width == outW && self->_temporalOutHdrTex.height == outH) {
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

        id<MTLTexture> dTex = ps_metal_make_private_tex2d(self->_device, MTLPixelFormatR32Float, sceneW, sceneH, depthUsage);
        id<MTLTexture> mTex = ps_metal_make_private_tex2d(self->_device, MTLPixelFormatRG16Float, sceneW, sceneH, motionUsage);
        id<MTLTexture> ohTex = ps_metal_make_private_tex2d(self->_device, MTLPixelFormatRGBA16Float, outW, outH, outHdrUsage);
        if (!dTex || !mTex || !ohTex) {
            self->_temporalScaler = nil;
            self->_temporal.scalerReady = 0;
            return 0;
        }
        self->_temporalScaler = scaler;
        self->_temporalDepthTex = dTex;
        self->_temporalMotionTex = mTex;
        self->_temporalOutHdrTex = ohTex;
        self->_temporal.scalerReady = 1;
        PSMetalTemporalResetHistory(&self->_temporal);
        return 1;
    }
}

static BOOL runTemporalUpscale(PSMetalD3D11 *self, __unsafe_unretained PSMetalD3D11Slot *hdr) {
    if (!self->_temporalScaler || !hdr || !hdr->texture || !self->_sceneDepth ||
        !self->_temporalDepthTex || !self->_temporalMotionTex || !self->_temporalOutHdrTex)
        return 0;
    // Only the two inputs need their clears now. The tone-map target can
    // still absorb its clear as a load action after MetalFX.
    ps_metal_end_pass(self, PS_PASS_UPSCALE);
    PSHandleId inputs[] = {hdr->parentRes, self->_sceneDepth->parentRes};
    ps_metal_drain_resource_clears(self, inputs, 2);
    ps_metal_end_blit(self);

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
        id<MTLCommandBuffer> cb = ps_metal_batch(self);
        id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
        if (!ce) return 0;
        // The scene passes may have been submitted in an earlier batch.
        // Keep subsequent texture uploads ordered after both reads here.
        markTextureUse(self, self->_sceneDepth, PS_USE_READ);
        markTextureUse(self, hdr, PS_USE_READ);
        [ce setComputePipelineState:self->_temporalMotionCS];
        [ce setTexture:self->_sceneDepth->texture atIndex:0];
        [ce setTexture:self->_temporalDepthTex atIndex:1];
        [ce setTexture:self->_temporalMotionTex atIndex:2];
        [ce setTexture:reproj.useObjects ? self->_objectMotion : self->_dummyTex[2] atIndex:3];
        [ce setBytes:&reproj length:sizeof(reproj) atIndex:0];
        MTLSize grid = {self->_temporalDepthTex.width, self->_temporalDepthTex.height, 1};
        MTLSize group = {16, 16, 1};
        [ce dispatchThreads:grid threadsPerThreadgroup:group];
        [ce endEncoding];

        id<MTLFXTemporalScaler> scaler = self->_temporalScaler;
        scaler.colorTexture = hdr->texture;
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
        if (reproj.useObjects) ++self->_temporal.stats.objectFrames;
        if (doReset) self->_temporal.stats.historyResets++;
        self->_temporal.resetPending = 0u;
    }
    return 1;
}

static inline const PSD3D11Tex2DDesc *tex2dDescOf(PSMetalD3D11 *self, PSHandleId res_id) {
    const PSD3D11Object *o = PSD3D11GetObject(&self->_rt, res_id);
    return (o && o->kind == PS_OBJ_TEX2D) ? &o->u.tex2d : NULL;
}

static BOOL isSwapchainColor(PSMetalD3D11 *self, PSHandleId color) {
    for (unsigned i = 0; i < PS_D3D11_MAX_SWAPCHAINS; ++i) {
        if (!self->_rt.swapchain_used[i]) continue;
        for (unsigned j = 0; j < PS_D3D11_MAX_BACKBUF; ++j)
            if (self->_rt.swapchain_pool[i].backbuffers[j] == color) return 1;
    }
    return 0;
}

BOOL ps_metal_prepare_temporal_draw(
    __unsafe_unretained PSMetalD3D11 *self, const PSD3D11PipelineState *st,
    const PSD3D11DepthStencilDesc *dsDesc,
    __unsafe_unretained PSMetalD3D11Slot *vsSlot, __unsafe_unretained PSMetalD3D11Slot *psSlot,
    const PSDxbcShaderInfo *vs, const PSDxbcShaderInfo *ps,
    __unsafe_unretained PSMetalD3D11Slot *rtv0Slot, __unsafe_unretained PSMetalD3D11Slot *dsvSlot,
    PSMetalDrawTemporal *out) {
    // Match depth to the active scene. The tone mapper can sample a different
    // HDR texture after post-processing, so its live t0 is the color authority.
    uint32_t activeW = self->_rt.display_width, activeH = self->_rt.display_height;
    BOOL resolving = self->_temporal.enabled && self->_temporal.currHasWorld &&
                     !self->_temporal.resolvedThisFrame;
    // The capture programs exchange current and previous clip positions.
    // Bind them as a pair so their varying signatures always agree.
    if (resolving && vs->shader_role == PS_DXBC_ROLE_VELOMAP_VS &&
        ps && ps->shader_role == PS_DXBC_ROLE_VELOMAP_PS && rtv0Slot &&
        rtv0Slot->pixelFormat == MTLPixelFormatRGBA8Unorm && psSlot->canonId &&
        psSlot->canonId <= PS_SHADER_SLOTS && vsSlot->canonId && vsSlot->canonId <= PS_SHADER_SLOTS) {
        const PSD3D11Tex2DDesc *td = tex2dDescOf(self, rtv0Slot->parentRes);
        if (PSMetalVelocityTarget(td, st, activeW, activeH)) {
            if (vsSlot->shader || psSlot->shader)
                ps_metal_resolve_shader_pair(self, vsSlot, st->vs, psSlot, st->ps);
            __unsafe_unretained PSShaderJob *vj = self->_shaderJobs[vsSlot->canonId - 1u];
            __unsafe_unretained PSShaderJob *pj = self->_shaderJobs[psSlot->canonId - 1u];
            if (vj && pj && vj->motionResult && pj->motionResult) {
                if (!self->_objectMotion)
                    self->_objectMotion = ps_metal_make_private_tex2d(self->_device, MTLPixelFormatRGBA16Float,
                        td->Width, td->Height, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
                if (self->_objectMotion) {
                    out->motionVS = vj->motionResult;
                    out->motionPS = pj->motionResult;
                }
                if (!vsSlot->meshSign) vsSlot->meshSign = (int8_t)PSVelocityMeshSign(vs);
            }
        }
    }
    if (resolving && rtv0Slot && dsvSlot && dsvSlot->texture &&
        rtv0Slot->pixelFormat == MTLPixelFormatRGBA16Float &&
        dsvSlot->pixelFormat == MTLPixelFormatDepth32Float_Stencil8 &&
        self->_sceneDepth != dsvSlot) {
        uint32_t w = (uint32_t)dsvSlot->texture.width, h = (uint32_t)dsvSlot->texture.height;
        if (PSMetalSceneExtent(w, h, activeW, activeH) &&
            rtv0Slot->texture.width == w && rtv0Slot->texture.height == h) {
            self->_sceneDepth = dsvSlot;
            self->_sceneW = w;
            self->_sceneH = h;
        }
    }

    if (self->_temporalRequested && (self->_outputWidth > activeW || self->_outputHeight > activeH) &&
        rtv0Slot && rtv0Slot->pixelFormat == MTLPixelFormatRGBA8Unorm) {
        PSHandleId dst = rtv0Slot->parentRes;
        __unsafe_unretained PSMetalD3D11Slot *color = slotOf(self, dst);
        out->color = color;
        if (dst == self->_gammaTarget) self->_gammaTarget = 0;
        const PSD3D11Tex2DDesc *td = tex2dDescOf(self, dst);
        if (color && td && td->Format == PS_FMT_R8G8B8A8_UNORM && td->ArraySize == 1 && td->MipLevels == 1 &&
            PSMetalSceneExtent(td->Width, td->Height, activeW, activeH) &&
            PSMetalCanComposite(st, dsDesc, ps)) {
            __unsafe_unretained PSMetalD3D11Slot *srv0 = (ps->srv_mask & 1u) ? slotOf(self, st->ps_srv[0]) : nil;
            __unsafe_unretained PSMetalD3D11Slot *src = nativeResource(self, srv0);
            out->samplesWorld = src && self->_temporal.resolvedThisFrame &&
                                src->nativeWorldFrame == self->_temporal.frameIndex;
            // The embedded gamma shader loads by integer position. Only fold
            // the actual native composite -> swapchain edge into presentation.
            if (src && PSMetalGammaDraw(ps) && self->_screenGamma && isSwapchainColor(self, dst)) {
                __unsafe_unretained PSMetalD3D11Slot *lut = slotOf(self, st->ps_srv[1]);
                if (lut && lut->texture) {
                    observeColor(self, slotOf(self, lut->parentRes), PS_USE_READ);
                    self->_gammaSource = src->nativeColor;
                    self->_gammaLutTex = lut->texture;
                    self->_gammaTarget = dst;
                    self->_gammaHasWorld = out->samplesWorld;
                    return 0;
                }
            }
            BOOL tone = resolving && ps->shader_role == PS_DXBC_ROLE_TONEMAP_PS &&
                        self->_sceneDepth && srv0 && srv0->pixelFormat == MTLPixelFormatRGBA16Float &&
                        srv0->texture.width == self->_sceneW && srv0->texture.height == self->_sceneH;
            if (tone && ensureNativeColor(self, color, td->Width, td->Height) &&
                ensureTemporalScaler(self, self->_sceneW, self->_sceneH) &&
                runTemporalUpscale(self, srv0)) {
                out->overrideSrv0 = self->_temporalOutHdrTex;
            }
            out->nativeDraw = PSMetalNativeColorDraw(ps, color->nativeStamp != 0, src != nil, out->overrideSrv0 != nil) &&
                              (color->nativeColor || ensureNativeColor(self, color, td->Width, td->Height));
        }
    }
    return 1;
}

void ps_metal_release_temporal_targets(PSMetalD3D11 *self) {
    self->_objectMotion = nil;
    self->_temporalScaler = nil;
    self->_temporalDepthTex = nil;
    self->_temporalMotionTex = nil;
    self->_temporalOutHdrTex = nil;
    self->_sceneDepth = nil;
    self->_objectsWritten = 0;
}

// ---- Movie Upload & Swapchain Present ----
static int uploadMovie(void *context, const uint8_t *planes[3], const int strides[3]) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)context;
    if (!self->_movieScreen) return 0;
    // Use fresh textures per decoded frame. A previous present may still be
    // sampling the old planes. Metal retains them until that submission retires.
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t w = PS_MOVIE_W >> !!i, h = PS_MOVIE_H >> !!i;
        id<MTLTexture> tex = ps_metal_create_texture(self->_device, MTLTextureType2D, MTLPixelFormatR8Unorm,
                                                     w, h, 1, 1, 1, MTLStorageModeShared, MTLTextureUsageShaderRead);
        if (!tex) return 0;
        MTLRegion region = {{0, 0, 0}, {w, h, 1}};
        [(id<MTLTexture>)tex replaceRegion:region mipmapLevel:0 slice:0
                                        withBytes:planes[i] bytesPerRow:strides[i] bytesPerImage:0];
        self->_moviePlanes[i] = tex;
    }
    return 1;
}

static int bkPresent(void *u, PSHandleId sc_id, PSHandleId backbuf_id, uint32_t sync_interval, uint32_t flags) {
    (void)sc_id; (void)sync_interval; (void)flags;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    ps_metal_end_pass(self, PS_PASS_PRESENT);
    ps_metal_drain_present_colors(self);
    // Capture before EndFrame resets the camera marker and before the
    // asynchronous presentation handler can observe a different frame.
    BOOL world = self->_temporal.currHasWorld;
    unsigned fps = __atomic_load_n(&self->_frameRateLimit, __ATOMIC_RELAXED);
    uint64_t deadline = 0;
    self->_work.fps = fps;
    self->_work.scene = world;
    PSMetalD3D11Slot *bb = slotOf(self, backbuf_id);
    id<MTLTexture> bbTex = (bb && bb->texture) ? bb->texture : nil;
    unsigned bw = bbTex ? (unsigned)bbTex.width : 0u;
    unsigned bh = bbTex ? (unsigned)bbTex.height : 0u;
    // Submit all off-screen scene draws and queued texture uploads BEFORE blocking
    // on _inFlight / nextDrawable so GPU work overlaps with the ~14-16 ms VSync wait
    // and _batch/_uploadBatch stay clean while g_d3d_lock is released.
    BOOL hadScene = (self->_batch != nil);
    if (self->_uploadBatch || self->_batch) ps_metal_commit_batch_internal(self, 0, 0, 1);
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
        double request = CACurrentMediaTime();
        id<CAMetalDrawable> drawable = [self->_output nextDrawable];
        double acquired = CACurrentMediaTime();
#ifdef PS_AOT
        PSRecompD3DEndWait();
#endif
        if (inFlightWait > 0.0) self->_work.waits += inFlightWait;
        unsigned dw = 0, dh = 0;
        BOOL presenting = drawable && bbTex && self->_screen;
        if (presenting) {
            dw = (unsigned)drawable.texture.width;
            dh = (unsigned)drawable.texture.height;
            BOOL movie = PSMoviePresent(uploadMovie, u) && self->_moviePlanes[0];
            BOOL gammaReady = self->_gammaTarget == backbuf_id && self->_gammaSource && self->_gammaLutTex;
            __unsafe_unretained id<MTLTexture> screenColor = gammaReady ? self->_gammaSource :
                (bb->nativeStamp ? bb->nativeColor : bbTex);
            ps_metal_end_blit(self);
            MTLRenderPassDescriptor *pass = self->_presentPassDesc;
            pass.colorAttachments[0].texture = drawable.texture;
            pass.colorAttachments[0].loadAction = movie ? MTLLoadActionClear : MTLLoadActionDontCare;
            if (movie) pass.colorAttachments[0].clearColor = (MTLClearColor){0, 0, 0, 1};
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> cb = ps_metal_batch(self);
            id<MTLRenderCommandEncoder> enc = (id<MTLRenderCommandEncoder>)[cb renderCommandEncoderWithDescriptor:pass];
            pass.colorAttachments[0].texture = nil;
            if (movie) {
                // The original movie is always 16:9, including in Wide mode.
                double scale = __builtin_fmin((double)dw / PS_MOVIE_W, (double)dh / PS_MOVIE_H);
                double w = PS_MOVIE_W * scale, h = PS_MOVIE_H * scale;
                [enc setViewport:(MTLViewport){(dw - w) * 0.5, (dh - h) * 0.5, w, h, 0, 1}];
                [enc setRenderPipelineState:self->_movieScreen];
                for (unsigned i = 0; i < 3; i++) [enc setFragmentTexture:self->_moviePlanes[i] atIndex:i];
            } else {
                if (self->_moviePlanes[0]) for (unsigned i = 0; i < 3; i++) self->_moviePlanes[i] = nil;
                if (gammaReady) {
                    [enc setRenderPipelineState:self->_screenGamma];
                    [enc setFragmentTexture:self->_gammaLutTex atIndex:1];
                    ++self->_temporal.stats.gammaFolded;
                } else {
                    [enc setRenderPipelineState:self->_screen];
                    if (!bb->nativeStamp) observeColor(self, bb, PS_USE_READ);
                }
                [enc setFragmentTexture:screenColor atIndex:0];
            }
            if (!movie && gammaReady && self->_gammaHasWorld) ++self->_temporal.stats.worldComposites;
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
            [drawable addPresentedHandler:^(id<MTLDrawable> frame) {
                double shown = frame.presentedTime;
                if (shown > 0) {
                    __atomic_add_fetch(&self->_displayed, 1, __ATOMIC_RELAXED);
                    @synchronized(self) { PSTimingDisplay(&self->_timing, shown, world, fps); }
                }
            }];
            ++self->_scheduled;
            // Keep Metal's 60 Hz presentation ceiling. Pace the producer
            // separately so 45 FPS can alternate intervals at 60 or 120 Hz.
            [cb presentDrawable:drawable afterMinimumDuration:0.015];
        } else ++self->_missed;
        ps_metal_drain_present_colors(self);
        ps_metal_commit_batch_internal(self, 0, 1, !hadScene);
        self->_sceneDepth = nil;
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
            NSInteger want = (thermal >= NSProcessInfoThermalStateFair) ? 1 : self->_compilerMaxOps;
            if (self->_compiler.maxConcurrentOperationCount != want)
                self->_compiler.maxConcurrentOperationCount = want;
        }
        double submitted = CACurrentMediaTime();
        @synchronized(self) {
            PSMetalColorOrigin origin = PS_ORIGIN_CURRENT;
            PSTimingAdd(&self->_timing.drawable, acquired - request);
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
                    if (cur.focus_tid == prev->focus_tid && self->_prevThreadNs && threadNs >= self->_prevThreadNs) {
                        self->_work.cpuThread = (threadNs - self->_prevThreadNs) * 1e-9;
                        self->_work.hasThreadTime = 1;
                    }
                }
                self->_prevPerf = cur;
                self->_prevThreadNs = threadNs;
                self->_hasPrevPerf = 1;
#endif
                PSFrameTotals *sum = PSTimingSubmit(&self->_timing, submitted, self->_work);
                if (sum) {
                    PSMetalAccumulateColors(&sum->colors, &self->_frameColors);
                    origin = world ? PS_ORIGIN_WORLD : PS_ORIGIN_OTHER;
                }
                deadline = PSFrameDeadline(&self->_pacer, fps, mach_absolute_time(), self->_tickToSeconds);
                if (thermal >= 0) PSTimingThermal(&self->_timing, (unsigned)thermal);
            }
            PSMetalSubmitColors(&self->_colorTrace, origin, findStoredColor, (__bridge void *)self);
            self->_timing.world.firstUses = self->_colorTrace.totals[PS_ORIGIN_WORLD];
            self->_timing.other.firstUses = self->_colorTrace.totals[PS_ORIGIN_OTHER];
            self->_work = (PSFrameCost){0};
            self->_frameColors = (PSMetalColorStats){0};
        }
    }
    // The frame is already committed. Let workers stream resources while
    // the presenting thread sleeps, outside the renderer and timing locks.
    if (deadline) {
#ifdef PS_AOT
        PSRecompD3DBeginWait();
#endif
        mach_wait_until(deadline);
#ifdef PS_AOT
        PSRecompD3DEndWait();
#endif
    }
    return 1;
}

// ---- Display & Scale Management ----
void ps_metal_request_size(PSMetalD3D11 *self, uint32_t width, uint32_t height,
                           void (^completion)(BOOL applied)) {
    if (self->_resizeCompletion || !PSD3D11RequestDisplaySize(&self->_rt, width, height)) {
        completion(0);
        return;
    }
    self->_resizeCompletion = completion;
}

@implementation PSMetalD3D11 (Present)
- (void)didResize:(NSNumber *)result {
    void (^completion)(BOOL) = _resizeCompletion;
    _resizeCompletion = nil;
    if (completion) completion(result.longLongValue != 0);
}
@end

static void bkDisplayChanged(void *u, int applied) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    @autoreleasepool {
        if (applied) {
            ps_metal_release_temporal_targets(self);
            uint32_t w = self->_rt.display_width, h = self->_rt.display_height;
            if (!self->_temporalRequested) {
                self->_outputWidth = w;
                self->_outputHeight = h;
            }
            PSMetalTemporalConfigure(&self->_temporal, w, h, self->_outputWidth, self->_outputHeight,
                                     self->_temporalMotionCS != nil, self->_temporalMinScale, self->_temporalMaxScale);
        }
        [self performSelectorOnMainThread:@selector(didResize:) withObject:[NSNumber numberWithBool:applied]
                            waitUntilDone:0];
    }
}

// ---- Presentation, Motion-Vector, Native-UI, Blit & Movie Pipelines ----
BOOL ps_metal_attach_output(PSMetalD3D11 *self, CAMetalLayer *output) {
    if (!output) { ps_metal_set_failure(self, @"Metal drawable layer unavailable."); return 0; }
    output.device = self->_device;
    output.framebufferOnly = 1;
    output.pixelFormat = MTLPixelFormatBGRA8Unorm;
    NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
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
    NSError *error = nil;
    id<MTLLibrary> lib = [self->_device newLibraryWithSource:source options:nil error:&error];
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"screenVS"];
    pd.fragmentFunction = [lib newFunctionWithName:@"screenPS"];
    pd.colorAttachments[0].pixelFormat = output.pixelFormat;
    if (lib) self->_screen = [self->_device newRenderPipelineStateWithDescriptor:pd error:&error];
    if (!self->_screen) { ps_metal_set_failure(self, [NSString stringWithFormat:@"Screen pipeline • %@", error]); return 0; }
    if (self->_temporalRequested) {
        pd.fragmentFunction = [lib newFunctionWithName:@"screenGammaPS"];
        if (pd.fragmentFunction) self->_screenGamma = [self->_device newRenderPipelineStateWithDescriptor:pd error:&error];
        MTLRenderPipelineDescriptor *scale = [MTLRenderPipelineDescriptor new];
        scale.vertexFunction = pd.vertexFunction;
        scale.fragmentFunction = [lib newFunctionWithName:@"scaleColorPS"];
        scale.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        if (scale.fragmentFunction)
            self->_scaleColor[PS_SCALE_PSO_COLOR] = [self->_device newRenderPipelineStateWithDescriptor:scale error:&error];
        if (!self->_scaleColor[PS_SCALE_PSO_COLOR]) {
            ps_metal_set_failure(self, [NSString stringWithFormat:@"Native color pipeline • %@", error]);
            return 0;
        }
        self->_scaleDesc = scale;
    }
    // Compute unjittered current-to-previous camera motion vectors from raw
    // device depth, blending in depth-matched half-resolution object motion.
    NSString *motionSrc = @"#include <metal_stdlib>\nusing namespace metal;\n"
    PS_MOTION_MSL "\n" PS_MOTION_STRING(
        inline float3 motionTap(float4 sampleValue, float viewZ, float footprint, float weight) {
            if (!all(isfinite(sampleValue)) || !PSObjectNeighborMatches(viewZ,sampleValue.z,sampleValue.w,footprint))
                return float3(0);
            return float3(sampleValue.x,sampleValue.y,1.0f) * weight;
        }
        inline float2 filteredMotion(texture2d<half,access::read> geometry, uint2 gid, float4 center, float viewZ) {
            uint2 base = gid / 2u;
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
            return sum.xy / sum.z;
        }
        inline float2 sceneMotion(texture2d<half,access::read> geometry, uint2 gid, float d,
                                  constant PSMetalCameraReproj &p) {
            float4 center = p.useObjects ? float4(geometry.read(gid / 2u)) : float4(0);
            // The cleared motion target has zero footprint. Only reconstruct
            // view-space depth for pixels that could have object motion.
            if (center.w != 0.0f && all(isfinite(center))) {
                float viewZ = p.qNear / d;
                if (PSObjectDepthMatch(viewZ,center.z,center.w)) {
                    float2 delta = filteredMotion(geometry,gid,center,viewZ);
                    return float2(PSObjectMotionX(delta.x,p.activeW,p.jCurrX,p.prevJitterX),
                                  PSObjectMotionY(delta.y,p.activeH,p.jCurrY,p.prevJitterY));
                }
            }
            PSCameraVector mv = PSCameraMotion(&p,float(gid.x),float(gid.y),d);
            return float2(mv.x,mv.y);
        }
        kernel void temporalMotionCS(
            depth2d<float,access::read> depthIn [[texture(0)]],
            texture2d<float,access::write> depthOut [[texture(1)]],
            texture2d<half,access::write> motionOut [[texture(2)]],
            texture2d<half,access::read> geometry [[texture(3)]],
            constant PSMetalCameraReproj &p [[buffer(0)]],
            uint2 gid [[thread_position_in_grid]]) {
            if (gid.x>=depthOut.get_width() || gid.y>=depthOut.get_height()) return;
            float z = depthIn.read(gid,0);
            depthOut.write(float4(z,0,0,1),gid);
            float2 mv = sceneMotion(geometry,gid,max(p.q-z,1e-6f),p);
            motionOut.write(half4(half2(mv),0,1),gid);
        }
    );
    if (self->_temporalRequested && self->_temporalSupported) {
        id<MTLLibrary> motionLib = [self->_device newLibraryWithSource:motionSrc options:nil error:&error];
        id<MTLFunction> motionFn = [motionLib newFunctionWithName:@"temporalMotionCS"];
        if (motionFn) self->_temporalMotionCS = [self->_device newComputePipelineStateWithFunction:motionFn error:&error];
        if (!self->_temporalMotionCS) {
            self->_temporal.enabled = 0;
            ps_metal_set_failure(self, [NSString stringWithFormat:@"Temporal motion • %@", error]);
        }
    }
    // Keep the optional movie shader independent of the normal screen pipeline.
    NSString *movie = @"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 pos [[position]]; float2 uv; };"
    "fragment half4 moviePS(V v [[stage_in]], texture2d<half> luma [[texture(0)]],"
    " texture2d<half> cb [[texture(1)]], texture2d<half> cr [[texture(2)]]) {"
    " constexpr sampler s(filter::linear,address::clamp_to_edge);"
    " half y=fma(luma.sample(s,v.uv).r,half(1.1643836),half(-0.0730594));"
    " half u=fma(cb.sample(s,v.uv).r,half(1.1383929),half(-0.5714286));"
    " half r=fma(cr.sample(s,v.uv).r,half(1.1383929),half(-0.5714286));"
    " return half4(fma(half(1.5748),r,y),fma(half(-0.468124),r,fma(half(-0.187324),u,y)),fma(half(1.8556),u,y),half(1)); }";
    id<MTLLibrary> movieLib = [self->_device newLibraryWithSource:movie options:nil error:&error];
    pd.fragmentFunction = [movieLib newFunctionWithName:@"moviePS"];
    if (pd.fragmentFunction) self->_movieScreen = [self->_device newRenderPipelineStateWithDescriptor:pd error:&error];
    self->_output = output;
    return 1;
}

void ps_metal_present_bind(PSD3D11Backend *bk) {
    bk->present         = bkPresent;
    bk->display_changed = bkDisplayChanged;
}
