// Canonical MetalFX Temporal Upscaling math, validation, and frame state.
// Single source of truth shared across host tests, AOT camera hooks, and iOS Metal.
#ifndef PEAKSOULS_METAL_TEMPORAL_H
#define PEAKSOULS_METAL_TEMPORAL_H

#include "d3d11_runtime.h"

// Freestanding IEEE-754 log2f (accurate to <1e-5 for all positive normal floats,
// zero libm dependency under -ffreestanding).
static inline float PSMetalLog2f(float x) {
    if (!(x > 0.0f)) return 0.0f;
    union { float f; uint32_t u; } v = { .f = x };
    int32_t exp = (int32_t)((v.u >> 23) & 0xffu) - 127;
    v.u = (v.u & 0x007fffffu) | 0x3f800000u; // m in [1, 2)
    // Remez/minimax approximation for log2(m) on [1, 2) via t = (m - 1) / (m + 1)
    float t = (v.f - 1.0f) / (v.f + 1.0f);
    float t2 = t * t;
    // log2(m) = (2 / ln(2)) * t * (1 + t^2/3 + t^4/5 + t^6/7)
    float poly = 1.0f + t2 * (0.33333334f + t2 * (0.20000000f + t2 * 0.14285715f));
    return (float)exp + 2.88539008f * t * poly;
}

static inline int PSMetalIsFinitef(float x) {
    union { float f; uint32_t u; } v = { .f = x };
    return (v.u & 0x7f800000u) != 0x7f800000u;
}

// 1-based radical inverse in `base` (returns value in (0, 1)).
static inline float PSMetalHalton(uint32_t index, uint32_t base) {
    float f = 1.0f;
    float r = 0.0f;
    while (index > 0u) {
        f /= (float)base;
        r += f * (float)(index % base);
        index /= base;
    }
    return r;
}

// Apple WWDC22 / FSR2 phase length: ceil(8 * scale^2), clamped to [8, 64].
// Uses the larger linear scale axis so both axes are well-covered.
static inline uint32_t PSMetalJitterPhaseCount(uint32_t inputW, uint32_t inputH,
                                               uint32_t outputW, uint32_t outputH) {
    if (!inputW || !inputH || !outputW || !outputH) return 8u;
    float sx = (float)outputW / (float)inputW;
    float sy = (float)outputH / (float)inputH;
    float s = sx > sy ? sx : sy;
    if (s < 1.0f) s = 1.0f;
    float raw = 8.0f * s * s;
    uint32_t n = (uint32_t)raw;
    if ((float)n < raw) ++n;
    if (n < 8u) n = 8u;
    if (n > 64u) n = 64u;
    return n;
}

// Returns image displacement (jx, jy) in input pixels in [-0.5, +0.5],
// positive right and down, using 1-based Halton(2, 3).
static inline void PSMetalJitterSample(uint32_t frameIndex,
                                       uint32_t inputW, uint32_t inputH,
                                       uint32_t outputW, uint32_t outputH,
                                       float *jxOut, float *jyOut) {
    uint32_t phases = PSMetalJitterPhaseCount(inputW, inputH, outputW, outputH);
    uint32_t idx = (frameIndex % phases) + 1u;
    if (jxOut) *jxOut = PSMetalHalton(idx, 2u) - 0.5f;
    if (jyOut) *jyOut = PSMetalHalton(idx, 3u) - 0.5f;
}

// Compile these scalar functions as both C and Metal. The object's NDC delta
// already includes camera motion. Replace the camera vector, never add to it.
// The signed half-pixel footprint includes rounding error from RGBA16Float.
#define PS_MOTION_MATH \
    static inline float PSObjectMotionX(float dx, float width, float jx, float prevJx) { \
        return -0.5f * width * dx + (jx - prevJx); \
    } \
    static inline float PSObjectMotionY(float dy, float height, float jy, float prevJy) { \
        return 0.5f * height * dy + (jy - prevJy); \
    } \
    static inline int PSObjectDepthMatch(float viewZ, float objZ, float footprint) { \
        float error = footprint < 0.0f ? -footprint : footprint; \
        return viewZ > 0.0f && objZ > 0.0f && error > 0.0f && error < objZ && \
               viewZ >= objZ - error && viewZ <= objZ + error; \
    } \
    static inline int PSObjectNeighborMatches(float viewZ, float objZ, float footprint, float center) { \
        return (footprint < 0.0f) == (center < 0.0f) && PSObjectDepthMatch(viewZ,objZ,footprint); \
    }
PS_MOTION_MATH
#define PS_MOTION_STRING_IMPL(...) #__VA_ARGS__
#define PS_MOTION_STRING(...) PS_MOTION_STRING_IMPL(__VA_ARGS__)

static inline int PSMetalSingleColorTarget(const PSD3D11PipelineState *draw) {
    if (!draw->rtv_count || !draw->rtv[0]) return 0;
    for (unsigned i = 1; i < draw->rtv_count && i < PS_D3D11_MAX_RTV; ++i)
        if (draw->rtv[i]) return 0;
    return 1;
}

static inline int PSMetalVelocityTarget(const PSD3D11Tex2DDesc *desc,
                                        const PSD3D11PipelineState *draw,
                                        uint32_t activeW, uint32_t activeH) {
    // Both projection matrices (b0/b3) and both object palettes (b12/b13)
    // must be bound. Unbound D3D constants read as zero, not valid history.
    if (!draw->vs_cb[0] || !draw->vs_cb[3] || !draw->vs_cb[12] || !draw->vs_cb[13]) return 0;
    if (!desc || !PSMetalSingleColorTarget(draw) || desc->Format != PS_FMT_R8G8B8A8_UNORM ||
        desc->ArraySize != 1 || desc->MipLevels != 1 || desc->SampleCount != 1) return 0;
    return desc->Width == ((activeW + 3u) & ~3u) / 2u &&
           desc->Height == ((activeH + 3u) & ~3u) / 2u;
}

// Apple WWDC22 temporal mip bias: log2(renderW / outputW) - 1.0f (e.g. -2.0 at 2x).
static inline float PSMetalTemporalMipBias(uint32_t renderW, uint32_t outputW) {
    if (!renderW || !outputW || renderW >= outputW) return 0.0f;
    return PSMetalLog2f((float)renderW / (float)outputW) - 1.0f;
}

// Validate descriptor & content dimensions against MetalFX device scale limits
// and uniform aspect ratio (allowing small odd-size rounding like 1311x603 -> 2622x1206).
static inline int PSMetalTemporalConfigValid(uint32_t inputW, uint32_t inputH,
                                             uint32_t contentW, uint32_t contentH,
                                             uint32_t outputW, uint32_t outputH,
                                             float minScale, float maxScale) {
    if (!inputW || !inputH || !contentW || !contentH || !outputW || !outputH) return 0;
    if (contentW > inputW || contentH > inputH) return 0;
    if (outputW < contentW || outputH < contentH) return 0;
    if (outputW == contentW && outputH == contentH) return 0; // Native: skip upscaling.
    float sx = (float)outputW / (float)contentW;
    float sy = (float)outputH / (float)contentH;
    if (minScale < 1.0f) minScale = 1.0f;
    if (maxScale < minScale) return 0;
    if (sx < minScale - 1e-3f || sy < minScale - 1e-3f) return 0;
    if (sx > maxScale + 1e-3f || sy > maxScale + 1e-3f) return 0;
    // Uniform aspect ratio check (within 1.5% for integer-rounded odd viewports).
    float ratio = sx > sy ? (sx / sy) : (sy / sx);
    if (ratio > 1.015f) return 0;
    return 1;
}

// Scholar pads scene targets to four pixels. Keep the same active-to-backing
// ratio for normalized sampling by the final quad, including odd display sizes.
static inline int PSMetalSceneExtent(uint32_t w, uint32_t h, uint32_t activeW, uint32_t activeH) {
    return (w == activeW && h == activeH) ||
           (w == ((activeW + 3u) & ~3u) && h == ((activeH + 3u) & ~3u));
}

static inline uint32_t PSMetalNativeExtent(uint32_t backing, uint32_t active, uint32_t output) {
    return active ? (uint32_t)(((uint64_t)backing * output + active / 2u) / active) : 0;
}

// A DSV can stay bound throughout the menu and HUD even with both tests off.
// D3D's null depth state, on the other hand, enables depth testing.
static inline int PSMetalCanComposite(const PSD3D11PipelineState *draw,
                                      const PSD3D11DepthStencilDesc *ds,
                                      const PSDxbcShaderInfo *ps) {
    if (!ps || ps->writes_depth || !PSMetalSingleColorTarget(draw)) return 0;
    if (draw->dsv && (!ds || ds->DepthEnable || ds->StencilEnable)) return 0;
    return 1;
}

// The scale triangle must cover the entire guest texture before the first
// guest draw, including padding outside its viewport. Motion adds a second RTV.
static inline int PSMetalCanMergeRestore(const PSD3D11PipelineState *draw, int motion,
                                          uint32_t width, uint32_t height,
                                          uint32_t depthWidth, uint32_t depthHeight) {
    if (motion || !PSMetalSingleColorTarget(draw) || !width || !height) return 0;
    return !draw->dsv || (width == depthWidth && height == depthHeight);
}

// Native contents belong to the texture resource shared by its RTV and SRV.
// Same-sized offscreen draws cannot inherit a different target's contents.
static inline int PSMetalNativeColorDraw(const PSDxbcShaderInfo *ps, int targetNative,
                                          int sourceNative, int resolvedHdr) {
    return targetNative || resolvedHdr || ps->shader_role == PS_DXBC_ROLE_UI_PS ||
           (sourceNative && (ps->srv_mask & 1u));
}

// A first blended draw can expose guest pixels behind the UI. A clear or
// the resolved tone map already supplies the starting color for that pass.
static inline int PSMetalNeedsNativeBackground(int targetNative, int resolvedHdr, int hasClear) {
    return !targetNative && !resolvedHdr && !hasClear;
}

static inline int PSMetalGammaDraw(const PSDxbcShaderInfo *ps) {
    return ps && ps->srv_mask == 3u && ps->ld_srv_mask == 1u &&
           ps->srv_dim[0] == PS_DXBC_DIM_TEXTURE2D &&
           ps->srv_dim[1] == PS_DXBC_DIM_TEXTURE1DARRAY;
}

// Scale a guest viewport (in active render pixels) into native output pixels.
static inline void PSMetalScaleViewport(double inX, double inY, double inW, double inH,
                                        uint32_t activeW, uint32_t activeH,
                                        uint32_t outW, uint32_t outH,
                                        double *outX, double *outY,
                                        double *outWPtr, double *outHPtr) {
    double sx = activeW ? ((double)outW / (double)activeW) : 1.0;
    double sy = activeH ? ((double)outH / (double)activeH) : 1.0;
    if (outX) *outX = inX * sx;
    if (outY) *outY = inY * sy;
    if (outWPtr) *outWPtr = inW * sx;
    if (outHPtr) *outHPtr = inH * sy;
}

// Scale and clamp a guest scissor rectangle into native output pixel bounds.
// Returns 0 if the resulting rectangle is empty.
static inline int PSMetalScaleScissor(int left, int top, int right, int bottom,
                                      uint32_t activeW, uint32_t activeH,
                                      uint32_t outW, uint32_t outH,
                                      uint32_t *xOut, uint32_t *yOut,
                                      uint32_t *wOut, uint32_t *hOut) {
    if (!activeW || !activeH || !outW || !outH) return 0;
    double sx = (double)outW / (double)activeW;
    double sy = (double)outH / (double)activeH;
    int x0 = (int)(left * sx + 0.5);
    int y0 = (int)(top * sy + 0.5);
    int x1 = (int)(right * sx + 0.5);
    int y1 = (int)(bottom * sy + 0.5);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)outW) x1 = (int)outW;
    if (y1 > (int)outH) y1 = (int)outH;
    if (x0 >= x1 || y0 >= y1) return 0;
    if (xOut) *xOut = (uint32_t)x0;
    if (yOut) *yOut = (uint32_t)y0;
    if (wOut) *wOut = (uint32_t)(x1 - x0);
    if (hOut) *hOut = (uint32_t)(y1 - y0);
    return 1;
}

// Unjittered camera pose snapshot (matches Scholar's 4x4 row-major world matrix
// at camera+0x00 and fov/near/far/width/height/aspect at camera+0x50..+0x64).
typedef struct PSMetalCameraPose {
    float matrix[16]; // row 0=right, row 1=up, row 2=forward, row 3=position
    float fov;
    float nearZ;
    float farZ;
    float aspect;     // explicit aspect override at +0x64 (0 => width / height)
    uint32_t width;
    uint32_t height;
    uint8_t valid;
} PSMetalCameraPose;

// Freestanding sinf/cosf (provided by libSystem on iOS and libm/CRT on host).
extern float sinf(float);
extern float cosf(float);

// Share the parameter layout and projection with the Metal kernel. Each axis
// maps a centered pixel and q - depth to one homogeneous previous-frame coordinate.
#define PS_CAMERA_MATH(ADDR, U32) \
    typedef struct { float dx, dy, bias, depth; } PSProjectionAxis; \
    typedef struct { \
        PSProjectionAxis axis[3]; \
        float originX, originY, q, qNear; \
        float jCurrX, jCurrY, activeW, activeH; \
        float prevJitterX, prevJitterY, minZScale; \
        U32 useObjects; \
    } PSMetalCameraReproj; \
    typedef struct { float x, y; } PSCameraVector; \
    static inline float PSProjectAxis(ADDR PSProjectionAxis *a, float x, float y, float d) { \
        return x * a->dx + y * a->dy + a->bias + d * a->depth; \
    } \
    static inline PSCameraVector PSCameraMotion(ADDR PSMetalCameraReproj *p, float col, float row, float d) { \
        float x = col + p->originX, y = row + p->originY; \
        float z = PSProjectAxis(&p->axis[2], x, y, d); \
        PSCameraVector mv = {0.0f, 0.0f}; \
        if (z > d * p->minZScale) { \
            float invZ = 1.0f / z; \
            mv.x = PSProjectAxis(&p->axis[0], x, y, d) * invZ - x; \
            mv.y = PSProjectAxis(&p->axis[1], x, y, d) * invZ - y; \
        } \
        return mv; \
    }
PS_CAMERA_MATH(const, uint32_t)
#define PS_MOTION_MSL PS_MOTION_STRING(PS_MOTION_MATH PS_CAMERA_MATH(constant, uint))

static inline int PSMetalBuildCameraReproj(const PSMetalCameraPose *curr,
                                           const PSMetalCameraPose *prev,
                                           uint32_t activeW, uint32_t activeH,
                                           float jCurrX, float jCurrY,
                                           PSMetalCameraReproj *out) {
    if (!curr || !prev || !out || !curr->valid || !prev->valid || !activeW || !activeH)
        return 0;
    float cNear = curr->nearZ, cFar = curr->farZ;
    if (!(cNear > 0.0f) || !(cFar > cNear) || !(curr->fov > 0.0f) || !(prev->fov > 0.0f))
        return 0;

    float cAspect = (curr->aspect > 0.0f) ? curr->aspect : ((float)curr->width / (float)curr->height);
    float pAspect = (prev->aspect > 0.0f) ? prev->aspect : ((float)prev->width / (float)prev->height);
    if (!(cAspect > 0.0f) || !(pAspect > 0.0f)) return 0;

    float cHalf = curr->fov * 0.5f;
    float pHalf = prev->fov * 0.5f;
    float cSin = sinf(cHalf), pSin = sinf(pHalf);
    if (cSin < 1e-6f && cSin > -1e-6f) return 0;
    if (pSin < 1e-6f && pSin > -1e-6f) return 0;
    float cY = cosf(cHalf) / cSin;
    float cX = cY / cAspect;
    float pY = cosf(pHalf) / pSin;
    float pX = pY / pAspect;
    if (cX == 0.0f || cY == 0.0f) return 0;

    // Divide the previous view vector by current view Z before projection.
    // Rotation then depends only on the pixel ray. Translation is multiplied
    // by 1/viewZ = (q - depth)/qNear. The perspective divide cancels this scale.
    const float *cm = curr->matrix;
    const float *pm = prev->matrix;
    float halfW = 0.5f * activeW, halfH = 0.5f * activeH;
    float rayX = 1.0f / (halfW * cX), rayY = -1.0f / (halfH * cY);
    float scale[3] = {halfW * pX, -halfH * pY, 1.0f};
    float q = cFar / (cFar - cNear);
    out->q = q;
    out->qNear = q * cNear;
    out->minZScale = 1e-4f / out->qNear;
    for (int i = 0; i < 3; ++i) {
        const float *basis = pm + 4 * i;
        PSProjectionAxis a = {0};
        for (int k = 0; k < 3; ++k) {
            a.dx += cm[k] * basis[k];
            a.dy += cm[4+k] * basis[k];
            a.bias += cm[8+k] * basis[k];
            a.depth += (cm[12+k] - pm[12+k]) * basis[k];
        }
        out->axis[i] = (PSProjectionAxis){a.dx * rayX * scale[i], a.dy * rayY * scale[i],
                                         a.bias * scale[i], a.depth * scale[i] / out->qNear};
    }
    out->originX = 0.5f - halfW - jCurrX;
    out->originY = 0.5f - halfH - jCurrY;
    out->jCurrX = jCurrX;
    out->jCurrY = jCurrY;
    out->activeW = (float)activeW;
    out->activeH = (float)activeH;
    out->prevJitterX = out->prevJitterY = 0.0f;
    out->useObjects = 0;
    return 1;
}

// Detect hard camera cuts (teleports, bonfire warps, cutscene snaps, FOV jumps,
// or non-finite history) that require scaler.reset = 1.
static inline int PSMetalCameraCut(const PSMetalCameraPose *curr,
                                   const PSMetalCameraPose *prev) {
    if (!curr || !prev || !curr->valid || !prev->valid) return 1;
    if (curr->width != prev->width || curr->height != prev->height) return 1;
    for (int i = 0; i < 16; ++i) {
        if (!PSMetalIsFinitef(curr->matrix[i]) || !PSMetalIsFinitef(prev->matrix[i])) return 1;
    }
    if (!PSMetalIsFinitef(curr->fov) || !PSMetalIsFinitef(prev->fov)) return 1;

    // Position teleport > 3.0 world units in a single frame.
    float dx = curr->matrix[12] - prev->matrix[12];
    float dy = curr->matrix[13] - prev->matrix[13];
    float dz = curr->matrix[14] - prev->matrix[14];
    if (dx * dx + dy * dy + dz * dz > 9.0f) return 1;

    // Orientation snap > 45 degrees (cos(45 deg) ~= 0.7071) on up or forward axis.
    float upDot = curr->matrix[4] * prev->matrix[4] +
                  curr->matrix[5] * prev->matrix[5] +
                  curr->matrix[6] * prev->matrix[6];
    float fwdDot = curr->matrix[8] * prev->matrix[8] +
                   curr->matrix[9] * prev->matrix[9] +
                   curr->matrix[10] * prev->matrix[10];
    if (upDot < 0.7071f || fwdDot < 0.7071f) return 1;

    // FOV jump > 15% (binoculars, cutscene camera, menu preview).
    float denom = prev->fov > 1e-4f ? prev->fov : 1e-4f;
    float fovDiff = curr->fov - prev->fov;
    if (fovDiff < 0.0f) fovDiff = -fovDiff;
    if (fovDiff / denom > 0.15f) return 1;

    return 0;
}

// Count the tone-map draw and the final world composite separately. A resolved
// frame can still be lost between the two through a stale color binding.
typedef struct PSMetalTemporalStats {
    uint32_t worldFrames;
    uint32_t temporalResolves;
    uint32_t worldComposites;
    uint32_t historyResets;
    uint32_t cameraCuts;
    uint32_t rigidDraws, skinnedDraws, objectFrames;
    uint32_t fxaaSkipped;
    uint32_t nativeUIDraws;
    uint32_t gammaFolded;
} PSMetalTemporalStats;

typedef struct PSMetalTemporalState {
    uint32_t frameIndex;
    uint32_t activeW, activeH;
    uint32_t outputW, outputH;
    float jitterX, jitterY;
    float prevJitterX, prevJitterY;
    float mipBias;
    uint8_t enabled;
    uint8_t scalerReady;
    uint8_t resetPending;
    uint8_t prevHadWorld;
    uint8_t currHasWorld;
    uint8_t resolvedThisFrame;
    PSMetalCameraPose currCam;
    PSMetalCameraPose prevCam;
    PSMetalTemporalStats stats;
} PSMetalTemporalState;

// A resize invalidates every previous projection, even if the padded input
// extent didn't change. Keep session counters and the shader cache intact.
static inline void PSMetalTemporalConfigure(PSMetalTemporalState *st, uint32_t w, uint32_t h,
                                           uint32_t outW, uint32_t outH, int available,
                                           float minScale, float maxScale) {
    *st = (PSMetalTemporalState){
        .frameIndex = st->frameIndex, .stats = st->stats,
        .activeW = w, .activeH = h, .outputW = outW, .outputH = outH,
        .enabled = available && PSMetalTemporalConfigValid(w, h, w, h, outW, outH, minScale, maxScale),
        .resetPending = 1u
    };
}

static inline void PSMetalTemporalResetHistory(PSMetalTemporalState *st) {
    if (!st) return;
    st->resetPending = 1u;
    st->prevCam.valid = 0u;
}

static inline void PSMetalTemporalBeginWorldFrame(PSMetalTemporalState *st,
                                                  const PSMetalCameraPose *cam) {
    if (!st) return;
    st->currHasWorld = 1u;
    st->stats.worldFrames++;

    st->prevJitterX = st->jitterX;
    st->prevJitterY = st->jitterY;
    if (st->enabled && st->activeW && st->outputW > st->activeW) {
        PSMetalJitterSample(st->frameIndex, st->activeW, st->activeH,
                            st->outputW, st->outputH, &st->jitterX, &st->jitterY);
        st->mipBias = PSMetalTemporalMipBias(st->activeW, st->outputW);
    } else {
        st->jitterX = 0.0f;
        st->jitterY = 0.0f;
        st->mipBias = 0.0f;
    }
    st->frameIndex++;

    if (cam && cam->valid) {
        if (!st->prevHadWorld || PSMetalCameraCut(cam, &st->prevCam)) {
            if (st->prevHadWorld && st->prevCam.valid) st->stats.cameraCuts++;
            st->resetPending = 1u;
        }
        st->currCam = *cam;
    } else {
        st->currCam.valid = 0u;
        st->resetPending = 1u;
    }
}

static inline void PSMetalTemporalEndFrame(PSMetalTemporalState *st) {
    if (!st) return;
    if (st->currHasWorld && (!st->enabled || st->resolvedThisFrame)) {
        st->prevCam = st->currCam;
        st->prevHadWorld = 1u;
    } else {
        st->prevHadWorld = 0u;
        st->resetPending = 1u;
    }
    st->currHasWorld = 0u;
    st->resolvedThisFrame = 0u;
}

#endif
