// Render pass compatibility and deferred load actions, also used by host tests.
#ifndef PEAKSOULS_METAL_PASS_H
#define PEAKSOULS_METAL_PASS_H
#include "d3d11_runtime.h"

typedef struct PSMetalTargets {
    PSHandleId rtv[PS_D3D11_MAX_RTV], dsv;
} PSMetalTargets;

typedef struct PSMetalClear {
    PSHandleId view;
    float rgba[4];
} PSMetalClear;

typedef struct PSMetalClears {
    PSMetalClear colors[PS_D3D11_MAX_RTV];
    unsigned count;
    PSHandleId dsv;
    uint32_t flags;
    float depth;
    uint8_t stencil;
} PSMetalClears;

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

static inline int PSMetalCanFold(const PSMetalClears *pending, const PSMetalTargets *targets) {
    if (pending->dsv && pending->dsv != targets->dsv) return 0;
    for (unsigned i = 0; i < pending->count; i++)
        if (!PSMetalHasColor(targets, pending->colors[i].view)) return 0;
    return 1;
}

static inline const float *PSMetalClearColor(const PSMetalClears *pending, PSHandleId view) {
    // The last clear of a view wins. Preserve insertion order for standalone clears.
    for (unsigned i = pending->count; i--;)
        if (pending->colors[i].view == view) return pending->colors[i].rgba;
    return NULL;
}

static inline int PSMetalQueueColor(PSMetalClears *pending, PSHandleId view, const float rgba[4]) {
    for (unsigned i = 0; i < pending->count; i++) {
        if (pending->colors[i].view == view) {
            for (unsigned c = 0; c < 4; c++) pending->colors[i].rgba[c] = rgba[c];
            return 1;
        }
    }
    if (pending->count >= PS_D3D11_MAX_RTV) return 0;
    PSMetalClear *item = &pending->colors[pending->count++];
    item->view = view;
    for (unsigned c = 0; c < 4; c++) item->rgba[c] = rgba[c];
    return 1;
}

static inline unsigned PSMetalExtractClears(PSMetalClears *pending, const PSMetalTargets *targets,
                                            PSMetalClears *out) {
    *out = (PSMetalClears){0};
    unsigned folded = 0;
    if (pending->dsv && pending->dsv == targets->dsv) {
        out->dsv = pending->dsv;
        out->flags = pending->flags;
        out->depth = pending->depth;
        out->stencil = pending->stencil;
        pending->dsv = 0;
        pending->flags = 0;
        ++folded;
    }
    unsigned keep = 0;
    for (unsigned i = 0; i < pending->count; i++) {
        if (PSMetalHasColor(targets, pending->colors[i].view)) {
            out->colors[out->count++] = pending->colors[i];
            ++folded;
        } else {
            pending->colors[keep++] = pending->colors[i];
        }
    }
    pending->count = keep;
    return folded;
}

static inline void PSMetalQueueDepth(PSMetalClears *pending, PSHandleId view,
                                     uint32_t flags, float depth, uint8_t stencil) {
    pending->dsv = view;
    pending->flags |= flags;
    if (flags & PS_D3D_CLEAR_DEPTH) pending->depth = depth;
    if (flags & PS_D3D_CLEAR_STENCIL) pending->stencil = stencil;
}
#endif
