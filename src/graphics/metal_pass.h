// Render pass compatibility and deferred load actions, also used by host tests.
#ifndef PEAKSOULS_METAL_PASS_H
#define PEAKSOULS_METAL_PASS_H
#include "d3d11_runtime.h"

// Both the layer's CGSize and acquired textures are measured in pixels.
// Rotation, crop and the screen scale only affect the enclosing view.
static inline int PSMetalDrawableMatches(uint32_t width, uint32_t height, double dw, double dh) {
    return dw == width && dh == height;
}

typedef struct PSMetalTargets {
    PSHandleId rtv[PS_D3D11_MAX_RTV], dsv;
} PSMetalTargets;

typedef struct PSMetalClear {
    PSHandleId view;
    float rgba[4];
} PSMetalClear;

#define PS_METAL_MAX_RTV_CLEARS 16u
#define PS_METAL_MAX_DSV_CLEARS 8u

typedef struct PSMetalDepthClear {
    PSHandleId dsv;
    uint32_t flags;
    float depth;
    uint8_t stencil;
} PSMetalDepthClear;

typedef struct PSMetalClears {
    PSMetalClear colors[PS_METAL_MAX_RTV_CLEARS];
    unsigned count;
    PSMetalDepthClear depths[PS_METAL_MAX_DSV_CLEARS];
    unsigned depthCount;
} PSMetalClears;

// Only the prefixes covered by the counts are live. Each queued clear writes
// its complete entry, so resetting a list never needs to touch the arrays.
static inline void PSMetalResetClears(PSMetalClears *pending) {
    pending->count = pending->depthCount = 0;
}

static inline int PSMetalHasPendingClears(const PSMetalClears *pending) {
    return pending->count != 0 || pending->depthCount != 0;
}

static inline PSMetalTargets PSMetalDrawTargets(const PSD3D11PipelineState *state) {
    PSMetalTargets out = {0};
    out.dsv = state->dsv;
    for (unsigned i = 0; i < state->rtv_count && i < PS_D3D11_MAX_RTV; i++)
        out.rtv[i] = state->rtv[i];
    return out;
}

static inline int PSMetalSameTargets(const PSMetalTargets *a, const PSMetalTargets *b) {
    if (a->dsv != b->dsv) return 0;
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; i++)
        if (a->rtv[i] != b->rtv[i]) return 0;
    return 1;
}

static inline int PSMetalHasColor(const PSMetalTargets *targets, PSHandleId view) {
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; i++)
        if (targets->rtv[i] == view) return 1;
    return 0;
}

static inline const float *PSMetalClearColor(const PSMetalClears *pending, PSHandleId view) {
    for (unsigned i = 0; i < pending->count; i++)
        if (pending->colors[i].view == view) return pending->colors[i].rgba;
    return NULL;
}

static inline const PSMetalDepthClear *PSMetalClearDepth(const PSMetalClears *pending, PSHandleId dsv) {
    if (!dsv) return NULL;
    for (unsigned i = pending->depthCount; i--;)
        if (pending->depths[i].dsv == dsv) return &pending->depths[i];
    return NULL;
}

static inline int PSMetalQueueColor(PSMetalClears *pending, PSHandleId view, const float rgba[4]) {
    for (unsigned i = 0; i < pending->count; i++) {
        if (pending->colors[i].view == view) {
            for (unsigned c = 0; c < 4; c++) pending->colors[i].rgba[c] = rgba[c];
            return 1;
        }
    }
    if (pending->count >= PS_METAL_MAX_RTV_CLEARS) return 0;
    PSMetalClear *item = &pending->colors[pending->count++];
    item->view = view;
    for (unsigned c = 0; c < 4; c++) item->rgba[c] = rgba[c];
    return 1;
}

static inline int PSMetalQueueDepth(PSMetalClears *pending, PSHandleId view,
                                    uint32_t flags, float depth, uint8_t stencil) {
    for (unsigned i = 0; i < pending->depthCount; i++) {
        if (pending->depths[i].dsv == view) {
            pending->depths[i].flags |= flags;
            if (flags & PS_D3D_CLEAR_DEPTH) pending->depths[i].depth = depth;
            if (flags & PS_D3D_CLEAR_STENCIL) pending->depths[i].stencil = stencil;
            return 1;
        }
    }
    if (pending->depthCount >= PS_METAL_MAX_DSV_CLEARS) return 0;
    PSMetalDepthClear *d = &pending->depths[pending->depthCount++];
    d->dsv = view;
    d->flags = flags;
    d->depth = (flags & PS_D3D_CLEAR_DEPTH) ? depth : 1.0f;
    d->stencil = (flags & PS_D3D_CLEAR_STENCIL) ? stencil : 0u;
    return 1;
}

typedef int (*PSMetalClearMatchFn)(PSHandleId view, int isDepth, const void *ctx);

static inline unsigned PSMetalPartitionClears(PSMetalClears *pending, PSMetalClearMatchFn match,
                                              const void *ctx, PSMetalClears *out) {
    PSMetalResetClears(out);
    unsigned extracted = 0;
    unsigned keepDepth = 0;
    for (unsigned i = 0; i < pending->depthCount; i++) {
        if (match(pending->depths[i].dsv, 1, ctx)) {
            out->depths[out->depthCount++] = pending->depths[i];
            ++extracted;
        } else {
            pending->depths[keepDepth++] = pending->depths[i];
        }
    }
    pending->depthCount = keepDepth;
    unsigned keep = 0;
    for (unsigned i = 0; i < pending->count; i++) {
        if (match(pending->colors[i].view, 0, ctx)) {
            out->colors[out->count++] = pending->colors[i];
            ++extracted;
        } else {
            pending->colors[keep++] = pending->colors[i];
        }
    }
    pending->count = keep;
    return extracted;
}

static inline int PSMetalMatchTargets(PSHandleId view, int isDepth, const void *ctx) {
    const PSMetalTargets *targets = (const PSMetalTargets *)ctx;
    return isDepth ? (targets->dsv && view == targets->dsv) : PSMetalHasColor(targets, view);
}

static inline unsigned PSMetalExtractClears(PSMetalClears *pending, const PSMetalTargets *targets,
                                            PSMetalClears *out) {
    return PSMetalPartitionClears(pending, PSMetalMatchTargets, targets, out);
}
#endif
