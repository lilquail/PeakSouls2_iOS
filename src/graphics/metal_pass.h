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

// Classify a pass exactly once, at the same decision that ends its encoder.
// Check color first so a simultaneous depth change isn't a depth-only split.
typedef enum {
    PS_PASS_KEEP = -1,
    PS_PASS_COLOR_INPUT, PS_PASS_COLOR_CHANGE, PS_PASS_DEPTH_CHANGE,
    PS_PASS_NATIVE, PS_PASS_MOTION, PS_PASS_STENCIL, PS_PASS_VISIBILITY,
    PS_PASS_CLEAR, PS_PASS_DRAIN, PS_PASS_TRANSFER, PS_PASS_UPSCALE,
    PS_PASS_PRESENT, PS_PASS_SUBMIT, PS_PASS_RELEASE,
    PS_PASS_END_COUNT
} PSMetalPassEnd;

static inline PSMetalPassEnd PSMetalDrawTransition(const PSMetalTargets *a, const PSMetalTargets *b,
                                                   int nativeChanged, int motionChanged,
                                                   int missingStencil, int missingVisibility) {
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i)
        if (a->rtv[i] != b->rtv[i]) return PS_PASS_COLOR_CHANGE;
    if (a->dsv != b->dsv) return PS_PASS_DEPTH_CHANGE;
    if (nativeChanged) return PS_PASS_NATIVE;
    if (motionChanged) return PS_PASS_MOTION;
    if (missingStencil) return PS_PASS_STENCIL;
    if (missingVisibility) return PS_PASS_VISIBILITY;
    return PS_PASS_KEEP;
}

// Logical color attachment areas for guest draws. These are the pixels
// covered by the requested actions, independent of compression and caching.
typedef struct {
    unsigned mask, loads;
    uint32_t pixels[PS_D3D11_MAX_RTV];
} PSMetalGuestColors;

typedef struct {
    uint64_t loaded, stored;
    unsigned passes;
} PSMetalColorTotals;

typedef struct {
    PSMetalColorTotals ends[PS_PASS_END_COUNT];
} PSMetalColorStats;

static inline void PSMetalGuestAttachment(PSMetalGuestColors *c, unsigned index,
                                           uint32_t width, uint32_t height, int load) {
    c->mask |= 1u << index;
    if (load) c->loads |= 1u << index;
    c->pixels[index] = width * height;
}

static inline void PSMetalRecordGuestEnd(PSMetalColorStats *stats, PSMetalPassEnd reason,
                                          const PSMetalGuestColors *colors, unsigned discards) {
    if (!colors->mask || (unsigned)reason >= PS_PASS_END_COUNT) return;
    PSMetalColorTotals *end = &stats->ends[reason];
    ++end->passes;
    for (unsigned bits = colors->mask; bits; bits &= bits - 1) {
        unsigned i = (unsigned)__builtin_ctz(bits);
        if (colors->loads & (1u << i)) end->loaded += colors->pixels[i];
        if (!(discards & (1u << i))) end->stored += colors->pixels[i];
    }
}

static inline void PSMetalAccumulateColors(PSMetalColorStats *sum, const PSMetalColorStats *frame) {
    for (unsigned i = 0; i < PS_PASS_END_COUNT; ++i) {
        sum->ends[i].passes += frame->ends[i].passes;
        sum->ends[i].loaded += frame->ends[i].loaded;
        sum->ends[i].stored += frame->ends[i].stored;
    }
}

// Follow stores from "other color change" until the first subsequent use.
// Keep one observation on the owning texture, never on a recyclable view.
// Observations describe actual commands. They cannot authorize a discard.
typedef enum {
    PS_USE_SHADER, PS_USE_LOAD, PS_USE_READ, PS_USE_CLEAR, PS_USE_REPLACE,
    PS_USE_PARTIAL, PS_USE_RELEASE, PS_USE_UNTRACKED, PS_USE_COUNT
} PSMetalColorUse;

typedef enum { PS_ORIGIN_CURRENT, PS_ORIGIN_WORLD, PS_ORIGIN_OTHER, PS_ORIGIN_COUNT } PSMetalColorOrigin;

typedef struct {
    uint32_t width, height, format;
} PSMetalColorShape;

typedef struct {
    uint32_t pixels;
    PSMetalColorOrigin origin;
    PSMetalColorShape initialized; // zero when the pass loaded the old contents
} PSMetalStoredColor;

typedef struct {
    uint64_t pixels[PS_USE_COUNT], laterFrame, noLoadCandidates;
    PSMetalColorShape largest;
} PSMetalFirstUses;

typedef struct {
    PSMetalFirstUses totals[PS_ORIGIN_COUNT];
    // At Present only visit resources written this frame. IDs survive view
    // churn, and a released texture leaves no pointer into a dead slot.
    uint64_t fresh[(PS_D3D11_MAX_OBJECTS + 63u) / 64u];
    unsigned words;
} PSMetalColorTrace;

// A pass with neither an incoming load nor an observed consumer is worth
// inspecting. Other passes on that resource may still need persistent storage.
static inline void PSMetalNoteCandidate(PSMetalFirstUses *sum, uint64_t pixels, PSMetalColorShape shape) {
    sum->noLoadCandidates += pixels;
    if (shape.width * shape.height > sum->largest.width * sum->largest.height)
        sum->largest = shape;
}

static inline PSMetalColorUse PSMetalRegionUse(unsigned x, unsigned y, unsigned z,
                                               unsigned w, unsigned h, unsigned d,
                                               unsigned width, unsigned height, unsigned depth) {
    return !x && !y && !z && w == width && h == height && d == depth
           ? PS_USE_REPLACE : PS_USE_PARTIAL;
}

static inline void PSMetalObserveColor(PSMetalColorTrace *trace, PSMetalStoredColor *color,
                                        PSMetalColorUse use) {
    if (!color->pixels) return;
    PSMetalFirstUses *sum = &trace->totals[color->origin];
    sum->pixels[use] += color->pixels;
    if (color->origin != PS_ORIGIN_CURRENT) sum->laterFrame += color->pixels;
    if (color->initialized.width && (use == PS_USE_CLEAR || use == PS_USE_REPLACE || use == PS_USE_RELEASE))
        PSMetalNoteCandidate(sum, color->pixels, color->initialized);
    color->pixels = 0;
}

static inline void PSMetalTrackColor(PSMetalColorTrace *trace, PSMetalStoredColor *color,
                                      PSHandleId resource, const PSD3D11Tex2DDesc *desc, uint32_t pixels, int loaded) {
    // Array slices and mip views can have independent lifetimes. Internal
    // motion vectors also have no unique guest texture to follow.
    if (!color || !resource || resource >= PS_D3D11_MAX_OBJECTS || !desc ||
        desc->ArraySize != 1 || desc->MipLevels != 1 || (uint64_t)desc->Width * desc->Height != pixels) {
        trace->totals[PS_ORIGIN_CURRENT].pixels[PS_USE_UNTRACKED] += pixels;
        return;
    }
    PSMetalObserveColor(trace, color, PS_USE_UNTRACKED);
    *color = (PSMetalStoredColor){.pixels = pixels, .origin = PS_ORIGIN_CURRENT};
    if (!loaded) color->initialized = (PSMetalColorShape){desc->Width, desc->Height, desc->Format};
    unsigned word = resource / 64u;
    trace->fresh[word] |= 1ull << (resource % 64u);
    if (word >= trace->words) trace->words = word + 1;
}

// Only Present knows the final world marker. Charge later reads to the
// producing frame, even when the game has since returned to the menu.
typedef PSMetalStoredColor *(*PSMetalFindColor)(void *ctx, PSHandleId resource);
static inline void PSMetalSubmitColors(PSMetalColorTrace *trace, PSMetalColorOrigin origin,
                                        PSMetalFindColor find, void *ctx) {
    for (unsigned w = 0; w < trace->words; ++w) {
        for (uint64_t bits = trace->fresh[w]; bits; bits &= bits - 1) {
            PSMetalStoredColor *color = find(ctx, w * 64u + (unsigned)__builtin_ctzll(bits));
            if (!color || !color->pixels) continue;
            if (origin == PS_ORIGIN_CURRENT) color->pixels = 0; // excluded interval
            else color->origin = origin;
        }
        trace->fresh[w] = 0;
    }
    trace->words = 0;
    PSMetalFirstUses *current = &trace->totals[PS_ORIGIN_CURRENT];
    if (origin != PS_ORIGIN_CURRENT) {
        for (unsigned i = 0; i < PS_USE_COUNT; ++i)
            trace->totals[origin].pixels[i] += current->pixels[i];
        PSMetalNoteCandidate(&trace->totals[origin], current->noLoadCandidates, current->largest);
    }
    *current = (PSMetalFirstUses){0};
}

static inline uint64_t PSMetalUnresolvedColors(const PSMetalFirstUses *uses, uint64_t stored) {
    uint64_t observed = 0;
    for (unsigned i = 0; i < PS_USE_COUNT; ++i) observed += uses->pixels[i];
    return stored > observed ? stored - observed : 0;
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

// Pending clears and pass diagnostics must agree about the resources in use.
// Ignore stale SRVs in slots the active shaders don't reference.
static inline unsigned PSMetalDrawInputs(const PSD3D11Runtime *rt, const PSD3D11PipelineState *draw,
                                          uint32_t vsMask, uint32_t psMask,
                                          PSHandleId out[PS_D3D11_MAX_SRV * 2]) {
    unsigned count = 0;
    for (unsigned stage = 0; stage < 2; ++stage) {
        const PSHandleId *srvs = stage ? draw->ps_srv : draw->vs_srv;
        uint32_t mask = (stage ? psMask : vsMask) & ((1u << PS_D3D11_MAX_SRV) - 1u);
        while (mask) {
            unsigned i = (unsigned)__builtin_ctz(mask);
            mask &= mask - 1u;
            if (srvs[i]) out[count++] = PSMetalViewResource(rt, srvs[i]);
        }
    }
    return count;
}

// A changed target whose next draw binds a previous color as a shader input
// has a possible producer/consumer dependency, even through a different view.
static inline int PSMetalUsesPriorColor(const PSD3D11Runtime *rt, const PSMetalTargets *prior,
                                         const PSHandleId *inputs, unsigned count) {
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i) {
        if (!prior->rtv[i]) continue;
        PSHandleId resource = PSMetalViewResource(rt, prior->rtv[i]);
        for (unsigned j = 0; j < count; ++j)
            if (resource == inputs[j]) return 1;
    }
    return 0;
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
