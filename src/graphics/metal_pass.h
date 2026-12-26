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

// Presentation reads color only. Depth and stencil remain private to the
// renderer until an attachment, resource access or explicit flush needs them.
static inline void PSMetalExtractPresentColors(PSMetalClears *pending, PSMetalClears *out) {
    out->count = pending->count;
    out->depthCount = 0;
    for (unsigned i = 0; i < pending->count; ++i) out->colors[i] = pending->colors[i];
    pending->count = 0;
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

typedef enum {
    PS_METAL_QUEUE_FULL, PS_METAL_DEPTH_QUEUED, PS_METAL_DEPTH_REPLACED
} PSMetalDepthQueueResult;

static inline PSMetalDepthQueueResult PSMetalQueueDepth(PSMetalClears *pending, PSHandleId view,
                                                         uint32_t flags, float depth, uint8_t stencil) {
    for (unsigned i = 0; i < pending->depthCount; i++) {
        if (pending->depths[i].dsv == view) {
            uint32_t preserved = pending->depths[i].flags & ~flags;
            pending->depths[i].flags |= flags;
            if (flags & PS_D3D_CLEAR_DEPTH) pending->depths[i].depth = depth;
            if (flags & PS_D3D_CLEAR_STENCIL) pending->depths[i].stencil = stencil;
            return preserved ? PS_METAL_DEPTH_QUEUED : PS_METAL_DEPTH_REPLACED;
        }
    }
    if (pending->depthCount >= PS_METAL_MAX_DSV_CLEARS) return PS_METAL_QUEUE_FULL;
    PSMetalDepthClear *d = &pending->depths[pending->depthCount++];
    d->dsv = view;
    d->flags = flags;
    d->depth = (flags & PS_D3D_CLEAR_DEPTH) ? depth : 1.0f;
    d->stencil = (flags & PS_D3D_CLEAR_STENCIL) ? stencil : 0u;
    return PS_METAL_DEPTH_QUEUED;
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

static inline PSHandleId PSMetalViewResource(const PSD3D11Runtime *rt, PSHandleId view) {
    const PSD3D11Object *o = PSD3D11GetObject(rt, view);
    return (o && o->parent) ? o->parent : view;
}

// Distinct views can overlap only part of the parent texture. Preserve the
// older write before accepting a new clear through a different view.
static inline int PSMetalHasDepthAlias(const PSD3D11Runtime *rt, const PSMetalClears *pending,
                                       PSHandleId view, PSHandleId resource) {
    for (unsigned i = 0; i < pending->depthCount; ++i) {
        PSHandleId other = pending->depths[i].dsv;
        if (other != view && PSMetalViewResource(rt, other) == resource) return 1;
    }
    return 0;
}

static inline int PSMetalTargetsUseResource(const PSD3D11Runtime *rt, const PSMetalTargets *targets,
                                            PSHandleId resource) {
    if (!resource) return 0;
    if (targets->dsv && PSMetalViewResource(rt, targets->dsv) == resource) return 1;
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i)
        if (targets->rtv[i] && PSMetalViewResource(rt, targets->rtv[i]) == resource) return 1;
    return 0;
}

typedef struct {
    const PSD3D11Runtime *rt;
    const PSMetalTargets *targets;
    const PSHandleId *resources;
    unsigned count;
} PSMetalClearConflicts;

// Reads must observe clears through any view of the same resource. Only an
// exact attachment match can defer its clear to the next pass's load action.
static inline int PSMetalMatchConflict(PSHandleId view, int isDepth, const void *context) {
    const PSMetalClearConflicts *ctx = (const PSMetalClearConflicts *)context;
    PSHandleId resource = PSMetalViewResource(ctx->rt, view);
    for (unsigned i = 0; i < ctx->count; ++i)
        if (ctx->resources[i] == resource) return 1;
    return ctx->targets && !PSMetalMatchTargets(view, isDepth, ctx->targets) &&
           PSMetalTargetsUseResource(ctx->rt, ctx->targets, resource);
}
#endif
