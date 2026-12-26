"""Tests for the general D3D11/DXGI runtime (src/graphics/d3d11_runtime.c) and Metal backend."""
import csv
from pathlib import Path
import subprocess
import tempfile
import unittest

from tests import _build
from tools import config

CSV_PATH = config.ROOT / "docs" / "data" / "scholar-9527516-first-present.csv"


HARNESS_C = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d11_runtime.h"
#include "metal_pass.h"
#include "scholar_ui.h"
#include "metal_cache.h"

typedef struct MockSlot {
    uint8_t *data;
    uint32_t size;
    uint32_t width, height, depth, array_size, format, misc;
    PSObjKind kind;
    int alive;
    int msl_ok;
} MockSlot;

typedef struct MockBackend {
    MockSlot slots[PS_D3D11_MAX_OBJECTS];
    PSBufferPool upload_pool;
    float staging[3][1025];
    const float *pending_ramp[3];
    uint32_t draws;
    uint32_t clears;
    uint32_t presents;
    uint32_t last_present_bb;
    uint32_t query_begins;
    uint32_t query_ends;
    uint32_t last_query_flags;
    int      query_ready;
    uint64_t query_value;
    uint64_t cached_shader_h1[8];
    uint64_t cached_shader_h2[8];
    uint8_t  cached_shader_stage[8];
    uint32_t cached_shader_count;
    uint32_t shader_translates;
    uint32_t shader_reuses;
    uint32_t shader_reuse_calls;
} MockBackend;

static int mk_create_buf(void *u, PSHandleId id, const PSD3D11BufferDesc *d, const PSD3D11SubresourceData *init) {
    MockBackend *m = (MockBackend *)u;
    MockSlot *s = &m->slots[id];
    memset(s, 0, sizeof(*s));
    s->data = (uint8_t *)calloc(1, d->ByteWidth);
    assert(s->data != NULL);
    if (init && init->pSysMem) memcpy(s->data, init->pSysMem, d->ByteWidth);
    s->size = d->ByteWidth;
    s->kind = PS_OBJ_BUFFER;
    s->alive = 1;
    return 1;
}

static int mk_create_t1(void *u, PSHandleId id, const PSD3D11Tex1DDesc *d, const PSD3D11SubresourceData *init) {
    (void)init;
    MockBackend *m = (MockBackend *)u;
    MockSlot *s = &m->slots[id];
    memset(s, 0, sizeof(*s));
    s->width = d->Width; s->array_size = d->ArraySize; s->format = d->Format;
    s->kind = PS_OBJ_TEX1D; s->alive = 1;
    return 1;
}

static int mk_create_t2(void *u, PSHandleId id, const PSD3D11Tex2DDesc *d, const PSD3D11SubresourceData *init) {
    (void)init;
    MockBackend *m = (MockBackend *)u;
    MockSlot *s = &m->slots[id];
    memset(s, 0, sizeof(*s));
    s->width = d->Width; s->height = d->Height; s->array_size = d->ArraySize;
    s->format = d->Format; s->misc = d->MiscFlags;
    s->kind = PS_OBJ_TEX2D; s->alive = 1;
    return 1;
}

static int mk_create_t3(void *u, PSHandleId id, const PSD3D11Tex3DDesc *d, const PSD3D11SubresourceData *init) {
    (void)init;
    MockBackend *m = (MockBackend *)u;
    MockSlot *s = &m->slots[id];
    memset(s, 0, sizeof(*s));
    s->width = d->Width; s->height = d->Height; s->depth = d->Depth; s->format = d->Format;
    s->kind = PS_OBJ_TEX3D; s->alive = 1;
    return 1;
}

static int mk_create_view(void *u, PSHandleId id, PSObjKind kind, PSHandleId res_id, const PSD3D11ViewDesc *d) {
    MockBackend *m = (MockBackend *)u;
    assert(m->slots[res_id].alive);
    MockSlot *s = &m->slots[id];
    memset(s, 0, sizeof(*s));
    s->format = d->Format; s->kind = kind; s->alive = 1;
    return 1;
}

static int mk_reuse_shader(void *u, PSHandleId id, PSObjKind kind, uint64_t h1, uint64_t h2) {
    MockBackend *m = (MockBackend *)u;
    m->shader_reuse_calls++;
    uint8_t stage = (kind == PS_OBJ_VS) ? PS_DXBC_VERTEX : PS_DXBC_PIXEL;
    for (uint32_t i = 0; i < m->cached_shader_count; ++i) {
        if (m->cached_shader_h1[i] == h1 && m->cached_shader_h2[i] == h2 && m->cached_shader_stage[i] == stage) {
            if (id) {
                MockSlot *s = &m->slots[id];
                memset(s, 0, sizeof(*s));
                s->kind = kind; s->alive = 1; s->msl_ok = 1;
                m->shader_reuses++;
            }
            return 1;
        }
    }
    return 0;
}

static int mk_create_shader(void *u, PSHandleId id, PSObjKind kind, const void *dxbc, size_t len,
                            const char *msl, size_t msl_len, const PSDxbcShaderInfo *info) {
    (void)info;
    MockBackend *m = (MockBackend *)u;
    assert(msl && msl_len > 32 && strstr(msl, "#include <metal_stdlib>") != NULL);
    uint8_t stage = (kind == PS_OBJ_VS) ? PS_DXBC_VERTEX : PS_DXBC_PIXEL;
    if (dxbc && len && m->cached_shader_count < 8) {
        uint64_t h1 = 0, h2 = 0;
        PSDxbcHash128(dxbc, len, stage, &h1, &h2);
        char expected[24];
        PSDxbcFormatEntry(stage, h1, expected);
        assert(strstr(msl, expected) != NULL);
        uint32_t idx = m->cached_shader_count++;
        m->cached_shader_h1[idx] = h1;
        m->cached_shader_h2[idx] = h2;
        m->cached_shader_stage[idx] = stage;
    }
    m->shader_translates++;
    MockSlot *s = &m->slots[id];
    memset(s, 0, sizeof(*s));
    s->kind = kind; s->alive = 1; s->msl_ok = 1;
    return 1;
}

static void mk_destroy(void *u, PSHandleId id, PSObjKind kind) {
    (void)kind;
    MockBackend *m = (MockBackend *)u;
    if (m->slots[id].data) { free(m->slots[id].data); m->slots[id].data = NULL; }
    m->slots[id].alive = 0;
}

static int mk_update(void *u, PSHandleId res_id, uint32_t subres, const PSD3D11Box *box,
                     const void *data, uint32_t rp, uint32_t dp) {
    (void)dp;
    MockBackend *m = (MockBackend *)u;
    MockSlot *s = &m->slots[res_id];
    if (s->alive && s->kind == PS_OBJ_TEX1D) {
        assert(!box && s->format == PS_FMT_R32_FLOAT && s->width == 1025 && s->array_size == 3);
        assert(subres < s->array_size && !m->pending_ramp[subres] && rp == sizeof m->staging[0]);
        unsigned slot = PSBufferTake(&m->upload_pool, rp);
        assert(slot && slot <= 3);
        memcpy(m->staging[slot - 1], data, rp);
        m->pending_ramp[subres] = m->staging[slot - 1];
        return 1;
    }
    if (!s->alive || !s->data) return 0;
    uint32_t off = box ? box->left : 0;
    uint32_t len = box ? (box->right - box->left) : s->size;
    if (off + len > s->size) return 0;
    memcpy(s->data + off, data, len);
    return 1;
}

static int mk_map(void *u, PSHandleId res_id, uint32_t subres, uint32_t map_type, PSD3D11MappedSubresource *out) {
    (void)subres; (void)map_type;
    MockBackend *m = (MockBackend *)u;
    MockSlot *s = &m->slots[res_id];
    if (!s->alive || !s->data) return 0;
    out->pData = s->data;
    out->RowPitch = s->size;
    out->DepthPitch = s->size;
    return 1;
}

static void mk_clear_rtv(void *u, PSHandleId id, const float rgba[4]) { (void)id; (void)rgba; ((MockBackend *)u)->clears++; }
static void mk_clear_dsv(void *u, PSHandleId id, uint32_t f, float d, uint8_t s) { (void)id; (void)f; (void)d; (void)s; ((MockBackend *)u)->clears++; }
static void mk_draw(void *u, const PSD3D11PipelineState *st, const PSD3D11DrawArgs *a) {
    MockBackend *m = (MockBackend *)u;
    assert(st->vs && st->ps && a->count > 0);
    m->draws++;
}
static void mk_begin_query(void *u, PSHandleId id, uint32_t type) {
    (void)id;
    MockBackend *m = (MockBackend *)u;
    if (type == 1) m->query_begins++;
}
static void mk_end_query(void *u, PSHandleId id, uint32_t type) {
    (void)id;
    MockBackend *m = (MockBackend *)u;
    if (type == 1) m->query_ends++;
}
static int mk_get_query_data(void *u, PSHandleId id, uint32_t type, uint32_t flags, uint64_t *out) {
    (void)id;
    MockBackend *m = (MockBackend *)u;
    if (type != 1) return 0;
    m->last_query_flags = flags;
    if (!m->query_ready) return 0;
    if (out) *out = m->query_value;
    return 1;
}
static int mk_present(void *u, PSHandleId sc, PSHandleId bb, uint32_t si, uint32_t fl) {
    (void)sc; (void)si; (void)fl;
    MockBackend *m = (MockBackend *)u;
    m->presents++;
    m->last_present_bb = bb;
    return 1;
}

static uint8_t *read_file(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *len_out = (size_t)sz;
    return buf;
}

// Replays the exact 49 pre-Present resources from scholar-9527516-first-present.csv
// plus independent CB writes, dynamic VB+IB map/unmap, shaders, draw, 5x Present,
// and 1280x720 -> 800x450 ResizeBuffers lifecycle.
static void check_passes(void) {
    PSD3D11PipelineState state = {.rtv_count=2, .rtv={10,11}, .dsv=12};
    PSMetalTargets first = PSMetalDrawTargets(&state);
    state.ps = 32;
    state.blend_state = 33;
    PSMetalTargets next = PSMetalDrawTargets(&state);
    assert(PSMetalDrawTransition(&first, &next, 0, 0, 0, 0) == PS_PASS_KEEP);
    assert(PSMetalDrawTransition(&first, &next, 1, 0, 0, 0) == PS_PASS_NATIVE);
    assert(PSMetalDrawTransition(&first, &next, 0, 1, 0, 0) == PS_PASS_MOTION);
    assert(PSMetalDrawTransition(&first, &next, 0, 0, 1, 0) == PS_PASS_STENCIL);
    assert(PSMetalDrawTransition(&first, &next, 0, 0, 0, 1) == PS_PASS_VISIBILITY);
    PSMetalClears clears = {0};
    assert(PSMetalQueueColor(&clears, 11, (const float[4]){0,0,0,1}));
    assert(PSMetalQueueColor(&clears, 11, (const float[4]){1,0,0,1}));
    assert(clears.count == 1);
    PSMetalQueueDepth(&clears, 12, PS_D3D_CLEAR_DEPTH, 0.75f, 0);
    PSMetalQueueDepth(&clears, 12, PS_D3D_CLEAR_STENCIL, 0, 7);
    const PSMetalDepthClear *dc12 = PSMetalClearDepth(&clears, 12);
    assert(clears.depthCount == 1 && dc12 && dc12->flags == 3 && dc12->depth == 0.75f && dc12->stencil == 7);
    assert(!PSMetalClearColor(&clears,10) && PSMetalClearColor(&clears,11)[0] == 1);
    next.dsv = 0;
    assert(PSMetalDrawTransition(&first, &next, 0, 0, 0, 0) == PS_PASS_DEPTH_CHANGE);
    next.rtv[0] = 15;
    assert(PSMetalDrawTransition(&first, &next, 0, 0, 0, 0) == PS_PASS_COLOR_CHANGE);
    state.rtv_count = 1;
    next = PSMetalDrawTargets(&state);
    assert(PSMetalDrawTransition(&first, &next, 0, 0, 0, 0) == PS_PASS_COLOR_CHANGE);
    state.rtv_count = 2;
    state.rtv[0] = 11;
    state.rtv[1] = 10;
    next = PSMetalDrawTargets(&state);
    assert(PSMetalDrawTransition(&first, &next, 0, 0, 0, 0) == PS_PASS_COLOR_CHANGE);

    // Partial clear extraction, in-place color replacement, and multi-DSV folding
    PSMetalClears multi = {0};
    float c1[4] = {0.1f, 0.2f, 0.3f, 1.0f}, c2[4] = {0.4f, 0.5f, 0.6f, 1.0f}, c3[4] = {0.7f, 0.8f, 0.9f, 1.0f};
    assert(PSMetalQueueColor(&multi, 10, c1));
    assert(PSMetalQueueColor(&multi, 11, c2));
    assert(PSMetalQueueColor(&multi, 10, c3)); // overwrites 10 in place
    assert(multi.count == 2 && PSMetalClearColor(&multi, 10)[0] == 0.7f);
    assert(PSMetalQueueDepth(&multi, 12, PS_D3D_CLEAR_DEPTH, 0.5f, 0));
    assert(PSMetalQueueDepth(&multi, 13, PS_D3D_CLEAR_DEPTH, 1.0f, 0));
    assert(PSMetalQueueDepth(&multi, 14, PS_D3D_CLEAR_DEPTH, 0.25f, 0));
    assert(multi.depthCount == 3);
    PSMetalTargets only10 = {.rtv = {10}, .dsv = 12};
    PSMetalClears taken;
    assert(PSMetalExtractClears(&multi, &only10, &taken) == 2);
    assert(taken.count == 1 && taken.colors[0].view == 10 && taken.depthCount == 1 && taken.depths[0].dsv == 12);
    assert(multi.count == 1 && multi.colors[0].view == 11 && multi.depthCount == 2);
    PSMetalTargets only11 = {.rtv = {11}, .dsv = 13};
    assert(PSMetalExtractClears(&multi, &only11, &taken) == 2);
    assert(taken.count == 1 && taken.colors[0].view == 11 && taken.depthCount == 1 && taken.depths[0].dsv == 13);
    assert(multi.count == 0 && multi.depthCount == 1 && multi.depths[0].dsv == 14);
    PSMetalTargets only14 = {.dsv = 14};
    assert(PSMetalExtractClears(&multi, &only14, &taken) == 1);
    assert(taken.depthCount == 1 && taken.depths[0].dsv == 14 && !PSMetalHasPendingClears(&multi));
    // Verify widened deferred clear capacities (16 RTVs, 8 DSVs) prevent premature clear drains
    for (unsigned i = 0; i < PS_METAL_MAX_RTV_CLEARS; ++i) assert(PSMetalQueueColor(&multi, 100 + i, c1));
    for (unsigned i = 0; i < PS_METAL_MAX_DSV_CLEARS; ++i) assert(PSMetalQueueDepth(&multi, 200 + i, PS_D3D_CLEAR_DEPTH, 1.0f, 0));
    assert(multi.count == 16 && multi.depthCount == 8);
    // Retired storage can contain stale depth/stencil and color values.
    // Reusing the lists must expose only the newly queued entries.
    PSMetalResetClears(&multi);
    assert(!PSMetalHasPendingClears(&multi));
    assert(!PSMetalClearColor(&multi, 100) && !PSMetalClearDepth(&multi, 200));
    assert(PSMetalQueueDepth(&multi, 200, PS_D3D_CLEAR_STENCIL, 0.0f, 9));
    assert(PSMetalQueueColor(&multi, 100, c2));
    PSMetalTargets fresh = {.rtv = {100}, .dsv = 200};
    assert(PSMetalExtractClears(&multi, &fresh, &taken) == 2);
    assert(taken.depthCount == 1 && taken.depths[0].flags == PS_D3D_CLEAR_STENCIL);
    assert(taken.depths[0].depth == 1.0f && taken.depths[0].stencil == 9);
    assert(taken.count == 1 && taken.colors[0].rgba[0] == 0.4f);
    assert(!PSMetalExtractClears(&multi, &fresh, &taken) && !PSMetalHasPendingClears(&taken));

    // Present consumes color. A later depth-only clear cannot overwrite a
    // pending stencil value, even across several presents without a draw.
    unsigned both = PS_D3D_CLEAR_DEPTH | PS_D3D_CLEAR_STENCIL;
    assert(PSMetalQueueDepth(&multi, 200, both, 0.25f, 9) == PS_METAL_DEPTH_QUEUED);
    assert(PSMetalQueueColor(&multi, 100, c1));
    PSMetalExtractPresentColors(&multi, &taken);
    assert(taken.count == 1 && taken.colors[0].view == 100 && !taken.depthCount);
    assert(!multi.count && multi.depthCount == 1);
    assert(PSMetalQueueDepth(&multi, 200, PS_D3D_CLEAR_DEPTH, 0.5f, 0) == PS_METAL_DEPTH_QUEUED);
    PSMetalExtractPresentColors(&multi, &taken);
    assert(!PSMetalHasPendingClears(&taken));
    assert(PSMetalExtractClears(&multi, &fresh, &taken) == 1);
    assert(taken.depths[0].flags == both && taken.depths[0].stencil == 9 && taken.depths[0].depth == 0.5f);
    assert(PSMetalQueueDepth(&multi, 200, both, 0.25f, 9) == PS_METAL_DEPTH_QUEUED);
    for (unsigned i = 0; i < 60; ++i) {
        PSMetalExtractPresentColors(&multi, &taken);
        assert(PSMetalQueueDepth(&multi, 200, both, 1.0f, i) == PS_METAL_DEPTH_REPLACED);
    }
    assert(PSMetalExtractClears(&multi, &fresh, &taken) == 1 && !PSMetalHasPendingClears(&multi));
    assert(taken.depths[0].stencil == 59 && taken.depths[0].depth == 1.0f);
    // Compact handle table invariant (swapchain stored out-of-line)
    assert(sizeof(PSD3D11Object) <= 80);

    // PSO hash distinguishes MRT formats and secondary vertex strides
    PSPsoKey k1 = {.vs = 1, .ps = 2, .layout = 3, .blend = 4, .strides = {32, 16}, .rtv_fmt = {70, 115}, .dsv_fmt = 260};
    PSPsoKey k2 = k1;
    k2.rtv_fmt[1] = 92;
    PSPsoKey k3 = k1;
    k3.strides[1] = 24;
    assert(PSPsoBucket(&k1) != PSPsoBucket(&k2));
    assert(PSPsoBucket(&k1) != PSPsoBucket(&k3));
    PSPsoCache *cache = (PSPsoCache *)calloc(1, sizeof(PSPsoCache));
    assert(cache);
    unsigned s1 = PSPsoInsert(cache, &k1);
    unsigned s2 = PSPsoInsert(cache, &k2);
    assert(s1 && s2 && s1 != s2);
    assert(PSPsoFind(cache, &k1) == s1 && PSPsoFind(cache, &k2) == s2 && PSPsoFind(cache, &k3) == 0);
    free(cache);
}

static void check_formats(PSD3D11Runtime *rt, PSHandleId dev) {
    uint32_t f = 0;
    assert(PSD3D11CheckFormatSupport(rt, dev, PS_FMT_R8G8B8A8_UNORM, &f) == PS_S_OK);
    assert((f & 0xD310u) == 0xD310u && !(f & 4u)); // mips, load, sample, 1D, render, blend
    assert(PSD3D11CheckFormatSupport(rt, dev, PS_FMT_BC3_UNORM_SRGB, &f) == PS_S_OK);
    assert((f & 0x12A0u) == 0x12A0u && !(f & 0xE004u));
    assert(PSD3D11CheckFormatSupport(rt, dev, PS_FMT_R24_UNORM_X8_TYPELESS, &f) == PS_S_OK);
    assert((f & 0x600u) == 0x600u && !(f & 0x10000u));
    assert(PSD3D11CheckFormatSupport(rt, dev, PS_FMT_D24_UNORM_S8_UINT, &f) == PS_S_OK);
    assert((f & 0x10000u) && !(f & 0x600u));
    assert(PSD3D11CheckFormatSupport(rt, dev, PS_FMT_R16_UINT, &f) == PS_S_OK && f == 4);
    assert(PSD3D11CheckFormatSupport(rt, dev, 0xffff, &f) == PS_S_OK && !f);
}

static void check_cube(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId ctx) {
    PSD3D11Tex2DDesc desc = {64,64,4,6,PS_FMT_R8G8B8A8_UNORM,1,0,
        PS_D3D_USAGE_DEFAULT,PS_D3D_BIND_SRV|PS_D3D_BIND_RTV,0,PS_D3D_MISC_CUBE};
    PSHandleId tex, rtv, srvs[4];
    assert(PSD3D11CreateTexture2D(rt, dev, &desc, NULL, &tex) == PS_S_OK);
    PSD3D11ViewDesc out = {desc.Format, 5, .FirstMip=2, .MipCount=1, .FirstSlice=3, .SliceCount=1}; // mip 2 of face 3
    assert(PSD3D11CreateRTV(rt,dev,tex,&out,&rtv) == PS_S_OK);
    PSD3D11ViewDesc inputs[] = {
        {desc.Format, 9, .FirstMip=0, .MipCount=2},
        {desc.Format, 5, .FirstMip=2, .MipCount=1, .FirstSlice=2, .SliceCount=1},
        {desc.Format, 5, .FirstMip=1, .MipCount=UINT32_MAX, .FirstSlice=3, .SliceCount=1},
        {desc.Format, 9, .FirstMip=0, .MipCount=UINT32_MAX}
    };
    for (unsigned i=0; i<4; i++) assert(PSD3D11CreateSRV(rt,dev,tex,&inputs[i],&srvs[i]) == PS_S_OK);
    PSD3D11CtxVSSetShaderResources(rt,ctx,0,4,srvs);
    PSD3D11CtxOMSetRenderTargets(rt,ctx,1,&rtv,0);
    PSD3D11CtxPSSetShaderResources(rt,ctx,13,4,srvs);
    for (unsigned i=0; i<4; i++) {
        assert(rt->immediate.vs_srv[i] == (i<2 ? srvs[i] : 0));
        assert(rt->immediate.ps_srv[13+i] == (i<2 ? srvs[i] : 0));
        assert(PSD3D11GetObject(rt,srvs[i])->refs == (i<2 ? 3u : 1u));
        PSD3D11Release(rt,srvs[i]);
    }
    PSD3D11Release(rt,rtv);
    PSD3D11Release(rt,tex);
    PSD3D11CtxClearState(rt,ctx);
    assert(!PSD3D11GetObject(rt,tex));
}

static void check_wide_ui(void) {
    // All fractional presets select the same layer rules. A rounded 16:9
    // viewport stays on the original path.
    assert(!PSUIWide(1280,720) && !PSUIWide(2144,1206) && !PSUIWide(1601,900));
    assert(PSUIWide(2622,1206) && PSUIWide(1311,603) && PSUIWide(1748,804));
    assert(PSUIResolveFlags(0) == PS_UI_CENTER);
    assert(PSUIResolveFlags(PS_UI_TOP) == (PS_UI_CENTER | PS_UI_TOP));
    assert(PSUIResolveFlags(PS_UI_ABSOLUTE) == PS_UI_ABSOLUTE);
    // Anchor the entire status layer regardless of HP, stamina or texture
    // dimensions. Bonfire rows share the ordinary menu transform.
    assert(PSUIResolveFlags(PSUILayerFlags(0x1405089fcULL,0)) == (PS_UI_LEFT|PS_UI_TOP));
    assert(PSUIResolveFlags(PSUILayerFlags(0x1405080a2ULL,0)) == (PS_UI_RIGHT|PS_UI_BOTTOM));
    assert(PSUIResolveFlags(PSUILayerFlags(0x1405081a5ULL,0)) == PS_UI_CENTER);
    assert(PSUIResolveFlags(PSUILayerFlags(0x1400eeab9ULL,0)) == PS_UI_CENTER);
    assert(PSUIResolveFlags(PSUILayerFlags(0x140508607ULL,0)) == 0);
    for (unsigned flags=0; flags<256; ++flags) {
        unsigned result=PSUIResolveFlags(flags);
        assert((result & ~15u) == (flags & ~15u));
        if (flags & (PS_UI_LEFT|PS_UI_RIGHT)) assert(result == flags);
        assert(PSUILayerFlags(0x140000000ULL, flags) == flags);
    }
}

static void check_inline_constants(void) {
    PSD3D11BufferDesc cb = {.ByteWidth=64, .BindFlags=PS_D3D_BIND_CB};
    assert(PSInlineConstants(&cb));
    cb.Usage=PS_D3D_USAGE_DYNAMIC; cb.ByteWidth=65536;
    assert(PSInlineConstants(&cb));
    cb.ByteWidth=65552;
    assert(!PSInlineConstants(&cb));
    cb.ByteWidth=128; cb.BindFlags|=PS_D3D_BIND_VB;
    assert(!PSInlineConstants(&cb));
    cb.BindFlags=PS_D3D_BIND_CB; cb.Usage=PS_D3D_USAGE_STAGING;
    assert(!PSInlineConstants(&cb));
}

int main(int argc, char **argv) {
    check_wide_ui();
    check_inline_constants();
    assert(argc == 3);
    size_t vs_len = 0, ps_len = 0;
    uint8_t *vs_dxbc = read_file(argv[1], &vs_len);
    uint8_t *ps_dxbc = read_file(argv[2], &ps_len);

    static PSD3D11Runtime rt;
    static MockBackend mb;
    memset(&mb, 0, sizeof(mb));
    PSD3D11Backend bk = {0};
    bk.user = &mb;
    bk.create_buffer = mk_create_buf;
    bk.create_tex1d = mk_create_t1;
    bk.create_tex2d = mk_create_t2;
    bk.create_tex3d = mk_create_t3;
    bk.create_view = mk_create_view;
    bk.reuse_shader = mk_reuse_shader;
    bk.create_shader = mk_create_shader;
    bk.destroy_object = mk_destroy;
    bk.update_subresource = mk_update;
    bk.map_resource = mk_map;
    bk.clear_rtv = mk_clear_rtv;
    bk.clear_dsv = mk_clear_dsv;
    bk.begin_query = mk_begin_query;
    bk.end_query = mk_end_query;
    bk.get_query_data = mk_get_query_data;
    bk.draw = mk_draw;
    bk.present = mk_present;
    PSD3D11Init(&rt, &bk, 1280, 720);

    // 1. DXGI Factory + bad GUID rejection + Adapter/Output/Mode enumeration
    PSHandleId factory = 0, adapter = 0, output = 0;
    uint8_t bad_iid[16] = {0};
    assert(PSDxgiCreateFactory(&rt, bad_iid, &factory) == PS_E_NOINTERFACE);
    assert(PSDxgiCreateFactory(&rt, PS_IID_IDXGIFactory, &factory) == PS_S_OK);
    assert(PSDxgiEnumAdapters(&rt, factory, 1, &adapter) == PS_DXGI_ERR_NOT_FOUND);
    assert(PSDxgiEnumAdapters(&rt, factory, 0, &adapter) == PS_S_OK);
    assert(PSDxgiEnumOutputs(&rt, adapter, 0, &output) == PS_S_OK);
    uint32_t mode_cnt = 0;
    assert(PSDxgiGetDisplayModeList(&rt, output, PS_FMT_R8G8B8A8_UNORM, 0, &mode_cnt, NULL) == PS_S_OK);
    assert(mode_cnt == 3);
    PSDxgiModeDesc modes[3];
    assert(PSDxgiGetDisplayModeList(&rt, output, PS_FMT_R8G8B8A8_UNORM, 0, &mode_cnt, modes) == PS_S_OK);
    assert(modes[0].Width == 800 && modes[0].Height == 450);
    assert(modes[1].Width == 1280 && modes[1].Height == 720);
    rt.fixed_display = 1;
    rt.display_width = 1311; rt.display_height = 603;
    assert(PSDxgiGetDisplayModeList(&rt, output, PS_FMT_R8G8B8A8_UNORM, 0, &mode_cnt, NULL) == PS_S_OK);
    assert(mode_cnt == 1);
    assert(PSDxgiGetDisplayModeList(&rt, output, PS_FMT_R8G8B8A8_UNORM, 0, &mode_cnt, modes) == PS_S_OK);
    assert(modes[0].Width == 1311 && modes[0].Height == 603 && modes[0].RefreshNum == 60);
    rt.fixed_display = 0;
    rt.display_width = 1280; rt.display_height = 720;
    PSD3D11Release(&rt, output);

    // 2. D3D11CreateDevice + QueryInterface(IDXGIDevice) -> GetAdapter (DS2 startup path)
    uint32_t fl = 0;
    PSHandleId dev = 0, ctx = 0, dxgi_dev = 0, dev_adapter = 0;
    assert(PSD3D11CreateDevice(&rt, adapter, 0, &fl, &dev, &ctx) == PS_S_OK);
    assert(fl == 0xb000u);
    assert(PSD3D11QueryInterface(&rt, dev, PS_IID_IDXGIDevice, &dxgi_dev) == PS_S_OK);
    assert(PSDxgiDeviceGetAdapter(&rt, dxgi_dev, &dev_adapter) == PS_S_OK);
    assert(dev_adapter == adapter);
    PSD3D11Release(&rt, dev_adapter);
    PSD3D11Release(&rt, dxgi_dev);

    // 3. Two-buffer 1280x720 RGBA8 swap chain (CSV rows 1-2)
    PSDxgiSwapChainDesc scd = {0};
    scd.Width = 1280; scd.Height = 720; scd.RefreshNum = 60; scd.RefreshDen = 1;
    scd.Format = PS_FMT_R8G8B8A8_UNORM; scd.SampleCount = 1; scd.BufferCount = 2; scd.Windowed = 1;
    PSHandleId sc = 0;
    assert(PSDxgiCreateSwapChain(&rt, factory, dev, &scd, &sc) == PS_S_OK);
    PSHandleId bb0 = 0, bb1 = 0, bb0_rtv = 0;
    assert(PSDxgiSwapChainGetBuffer(&rt, sc, 0, PS_IID_ID3D11Texture2D, &bb0) == PS_S_OK);
    assert(PSDxgiSwapChainGetBuffer(&rt, sc, 1, PS_IID_ID3D11Texture2D, &bb1) == PS_S_OK);
    assert(bb0 != bb1);
    assert(PSD3D11CreateRTV(&rt, dev, bb0, NULL, &bb0_rtv) == PS_S_OK);

    // 4. CSV row 3: 1025x1x3 R32_FLOAT 1D array texture (gamma LUT)
    PSD3D11Tex1DDesc t1d = { 1025, 1, 3, PS_FMT_R32_FLOAT, PS_D3D_USAGE_DEFAULT, PS_D3D_BIND_SRV, 0, 0 };
    PSHandleId gamma_tex = 0, gamma_srv = 0;
    assert(PSD3D11CreateTexture1D(&rt, dev, &t1d, NULL, &gamma_tex) == PS_S_OK);
    assert(PSD3D11CreateSRV(&rt, dev, gamma_tex, NULL, &gamma_srv) == PS_S_OK);

    // Reuse one CPU array for all three uploads, then read the queued copies together.
    float ramp[1025];
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned c = 0; c < 3; ++c) assert(PSBufferReturn(&mb.upload_pool, sizeof ramp));
        for (unsigned c = 0; c < 3; ++c) {
            for (unsigned i = 0; i < 1025; ++i) ramp[i] = (float)i / (1024u << (pass + c));
            assert(PSD3D11CtxUpdateSubresource(&rt, ctx, gamma_tex, c, NULL, ramp, sizeof ramp, 0) == PS_S_OK);
        }
        memset(ramp, 0, sizeof ramp);
        assert(!PSBufferTake(&mb.upload_pool, sizeof ramp));
        for (unsigned c = 0; c < 3; ++c) {
            assert(mb.pending_ramp[c]);
            for (unsigned i = 0; i < 1025; ++i)
                assert(mb.pending_ramp[c][i] == (float)i / (1024u << (pass + c)));
            mb.pending_ramp[c] = NULL;
        }
    }

    // 5. CSV rows 4, 26, 27: three 1280x720 RGBA8 SRV+RTV targets
    PSD3D11Tex2DDesc rt_desc = { 1280, 720, 1, 1, PS_FMT_R8G8B8A8_UNORM, 1, 0,
                                 PS_D3D_USAGE_DEFAULT, PS_D3D_BIND_SRV | PS_D3D_BIND_RTV, 0, 0 };
    PSHandleId rts[3] = {0}, rt_srvs[3] = {0}, rt_rtvs[3] = {0};
    for (int i = 0; i < 3; ++i) {
        assert(PSD3D11CreateTexture2D(&rt, dev, &rt_desc, NULL, &rts[i]) == PS_S_OK);
        assert(PSD3D11CreateSRV(&rt, dev, rts[i], NULL, &rt_srvs[i]) == PS_S_OK);
        assert(PSD3D11CreateRTV(&rt, dev, rts[i], NULL, &rt_rtvs[i]) == PS_S_OK);
    }

    // 6. CSV rows 5-23: ALL 19 DEFAULT constant buffers (including repeated sizes: 4x 192B, 3x 64B, 2x 160B, 2x 320B, 2x 1024B)
    static const uint32_t cb_sizes[19] = {
        192, 160, 192, 576, 320, 224, 1024, 512, 64, 80,
        320, 192, 1344, 192, 1024, 384, 64, 64, 160
    };
    PSHandleId cbs[19] = {0};
    for (int i = 0; i < 19; ++i) {
        PSD3D11BufferDesc bd = { cb_sizes[i], PS_D3D_USAGE_DEFAULT, PS_D3D_BIND_CB, 0, 0, 0 };
        assert(PSD3D11CreateBuffer(&rt, dev, &bd, NULL, &cbs[i]) == PS_S_OK);
        // Write unique pattern to each CB via UpdateSubresource and verify independence!
        uint8_t tmp[1344];
        for (uint32_t k = 0; k < cb_sizes[i]; ++k) tmp[k] = (uint8_t)((i * 37u + k * 13u) & 0xffu);
        assert(PSD3D11CtxUpdateSubresource(&rt, ctx, cbs[i], 0, NULL, tmp, 0, 0) == PS_S_OK);
    }
    // Verify all 19 buffers retained their exact independent contents (especially equal-sized buffers!)
    for (int i = 0; i < 19; ++i) {
        for (uint32_t k = 0; k < cb_sizes[i]; ++k) {
            uint8_t expected = (uint8_t)((i * 37u + k * 13u) & 0xffu);
            assert(mb.slots[cbs[i]].data[k] == expected);
        }
    }

    // 7. CSV row 24: 2 MiB DYNAMIC VB+IB combined buffer
    PSD3D11BufferDesc dyn_desc = { 2097152u, PS_D3D_USAGE_DYNAMIC, PS_D3D_BIND_VB | PS_D3D_BIND_IB,
                                   PS_D3D_CPU_WRITE, 0, 0 };
    PSHandleId dyn_buf = 0;
    assert(PSD3D11CreateBuffer(&rt, dev, &dyn_desc, NULL, &dyn_buf) == PS_S_OK);
    PSD3D11MappedSubresource mapped = {0};
    assert(PSD3D11CtxMap(&rt, ctx, dyn_buf, 0, PS_D3D_MAP_WRITE_DISCARD, &mapped) == PS_S_OK);
    assert(mapped.pData != NULL && mapped.RowPitch == 2097152u);
    memset(mapped.pData, 0xA5, 256);
    PSD3D11CtxUnmap(&rt, ctx, dyn_buf, 0);
    assert(mb.slots[dyn_buf].data[0] == 0xA5 && mb.slots[dyn_buf].data[255] == 0xA5);

    // 8. CSV row 25: 1280x720 R24G8_TYPELESS with BOTH DSV and SRV (separate storage vs view formats)
    PSD3D11Tex2DDesc depth_desc = { 1280, 720, 1, 1, PS_FMT_R24G8_TYPELESS, 1, 0,
                                    PS_D3D_USAGE_DEFAULT, PS_D3D_BIND_SRV | PS_D3D_BIND_DSV, 0, 0 };
    PSHandleId depth_tex = 0, depth_dsv = 0, depth_srv = 0;
    assert(PSD3D11CreateTexture2D(&rt, dev, &depth_desc, NULL, &depth_tex) == PS_S_OK);
    assert(PSD3D11CreateDSV(&rt, dev, depth_tex, NULL, &depth_dsv) == PS_S_OK);
    assert(PSD3D11CreateSRV(&rt, dev, depth_tex, NULL, &depth_srv) == PS_S_OK);
    assert(PSD3D11GetObject(&rt, depth_dsv)->u.view.Format == PS_FMT_D24_UNORM_S8_UINT);
    assert(PSD3D11GetObject(&rt, depth_srv)->u.view.Format == PS_FMT_R24_UNORM_X8_TYPELESS);

    // MetalFX reads two resources through views. Clear their aliases first,
    // then let the tone-map pass consume only its own destination clear.
    {
        PSMetalClears pending = {0}, hit;
        const float rgba[4] = {0.25f, 0, 0, 1};
        for (int i = 0; i < 3; ++i) assert(PSMetalQueueColor(&pending, rt_rtvs[i], rgba));
        assert(PSMetalQueueDepth(&pending, depth_dsv, PS_D3D_CLEAR_DEPTH, 0.75f, 0));
        PSD3D11PipelineState draw = {.vs_srv = {rt_srvs[0]}, .ps_srv = {rt_srvs[1], depth_srv}};
        PSHandleId reads[PS_D3D11_MAX_SRV * 2];
        PSMetalTargets prior = {.rtv = {rt_rtvs[1], rt_rtvs[0]}, .dsv = depth_dsv};
        assert(PSMetalDrawInputs(&rt, &draw, 0, 0, reads) == 0);
        assert(PSMetalDrawInputs(&rt, &draw, 1, 0x80000006u, reads) == 2);
        assert(reads[0] == rts[0] && reads[1] == depth_tex);
        assert(PSMetalUsesPriorColor(&rt, &prior, reads, 2));
        assert(!PSMetalUsesPriorColor(&rt, &prior, reads, 0));
        prior.rtv[1] = rt_rtvs[2];
        assert(!PSMetalUsesPriorColor(&rt, &prior, reads, 2)); // Only depth aliases.
        PSMetalClearConflicts inputs = {&rt, NULL, reads, 2};
        assert(PSMetalPartitionClears(&pending, PSMetalMatchConflict, &inputs, &hit) == 2);
        assert(hit.count == 1 && hit.colors[0].view == rt_rtvs[0]);
        assert(hit.depthCount == 1 && hit.depths[0].dsv == depth_dsv && hit.depths[0].depth == 0.75f);
        PSMetalTargets tone = {.rtv = {rt_rtvs[1]}};
        inputs.targets = &tone;
        assert(!PSMetalPartitionClears(&pending, PSMetalMatchConflict, &inputs, &hit));
        assert(PSMetalExtractClears(&pending, &tone, &hit) == 1);
        assert(PSMetalClearColor(&hit, rt_rtvs[1])[0] == 0.25f);
        assert(pending.count == 1 && pending.colors[0].view == rt_rtvs[2]);
        // A different RTV of the same output cannot fold the original clear.
        PSHandleId alias;
        assert(PSD3D11CreateRTV(&rt, dev, rts[2], NULL, &alias) == PS_S_OK);
        tone.rtv[0] = alias;
        assert(PSMetalPartitionClears(&pending, PSMetalMatchConflict, &inputs, &hit) == 1);
        assert(hit.colors[0].view == rt_rtvs[2] && !PSMetalHasPendingClears(&pending));
        PSD3D11Release(&rt, alias);

        // A DSV alias forces prior clears out in order. A later read through
        // the depth SRV must see the latest clear, even after presentation.
        assert(PSD3D11CreateDSV(&rt, dev, depth_tex, NULL, &alias) == PS_S_OK);
        assert(PSMetalQueueDepth(&pending, depth_dsv, PS_D3D_CLEAR_DEPTH, 0.25f, 0));
        PSMetalExtractPresentColors(&pending, &hit);
        assert(!PSMetalHasDepthAlias(&rt, &pending, depth_dsv, depth_tex));
        assert(PSMetalHasDepthAlias(&rt, &pending, alias, depth_tex));
        inputs.targets = NULL;
        assert(PSMetalPartitionClears(&pending, PSMetalMatchConflict, &inputs, &hit) == 1);
        assert(hit.depths[0].dsv == depth_dsv && hit.depths[0].depth == 0.25f);
        assert(PSMetalQueueDepth(&pending, alias, PS_D3D_CLEAR_DEPTH, 0.5f, 0));
        PSMetalExtractPresentColors(&pending, &hit);
        assert(PSMetalPartitionClears(&pending, PSMetalMatchConflict, &inputs, &hit) == 1);
        assert(hit.depths[0].dsv == alias && hit.depths[0].depth == 0.5f);
        PSD3D11Release(&rt, alias);
    }

    // 9. CSV rows 28-49: 11 pairs of 1x1 RGBA8 textures (IMMUTABLE 2D + DEFAULT 6-face CUBE)
    uint32_t white = 0xffffffffu;
    PSD3D11SubresourceData init1x1 = { &white, 4, 4 };
    PSHandleId dummies[22] = {0}, dummy_srvs[22] = {0};
    for (int p = 0; p < 11; ++p) {
        PSD3D11Tex2DDesc d2 = { 1, 1, 1, 1, PS_FMT_R8G8B8A8_UNORM, 1, 0,
                                PS_D3D_USAGE_IMMUTABLE, PS_D3D_BIND_SRV, 0, 0 };
        PSD3D11Tex2DDesc dc = { 1, 1, 1, 6, PS_FMT_R8G8B8A8_UNORM, 1, 0,
                                PS_D3D_USAGE_DEFAULT, PS_D3D_BIND_SRV, 0, PS_D3D_MISC_CUBE };
        assert(PSD3D11CreateTexture2D(&rt, dev, &d2, &init1x1, &dummies[2*p]) == PS_S_OK);
        assert(PSD3D11CreateSRV(&rt, dev, dummies[2*p], NULL, &dummy_srvs[2*p]) == PS_S_OK);
        assert(PSD3D11CreateTexture2D(&rt, dev, &dc, NULL, &dummies[2*p+1]) == PS_S_OK);
        assert(PSD3D11CreateSRV(&rt, dev, dummies[2*p+1], NULL, &dummy_srvs[2*p+1]) == PS_S_OK);
    }

    // Verify exact 49 pre-Present resource creations (20 buffers, 1 tex1d, 28 tex2d = 49!)
    assert(rt.stats.buffers_created == 20);
    assert(rt.stats.tex1d_created == 1);
    assert(rt.stats.tex2d_created == 28);

    // 10. Create real DXBC shaders (translated to MSL inside Create*Shader), bind state, clear, draw, 5x Present
    PSHandleId vs = 0, ps = 0, vs_dup = 0, ps_dup = 0;
    assert(PSD3D11CreateVertexShader(&rt, dev, vs_dxbc, vs_len, &vs) == PS_S_OK);
    assert(PSD3D11CreatePixelShader(&rt, dev, ps_dxbc, ps_len, &ps) == PS_S_OK);
    assert(mb.slots[vs].msl_ok && mb.slots[ps].msl_ok);
    assert(mb.shader_translates == 2 && mb.shader_reuses == 0);
    // Duplicate Create*Shader hits reuse_shader in a single lookup without re-running PSDxbcToMsl!
    assert(PSD3D11CreateVertexShader(&rt, dev, vs_dxbc, vs_len, &vs_dup) == PS_S_OK && vs_dup != vs);
    assert(PSD3D11CreatePixelShader(&rt, dev, ps_dxbc, ps_len, &ps_dup) == PS_S_OK && ps_dup != ps);
    assert(mb.shader_translates == 2 && mb.shader_reuses == 2 && mb.shader_reuse_calls == 4 && rt.stats.shaders_created == 4);
    PSD3D11Release(&rt, vs_dup);
    PSD3D11Release(&rt, ps_dup);

    PSD3D11CtxOMSetRenderTargets(&rt, ctx, 1, &bb0_rtv, depth_dsv);
    float clear_col[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
    PSD3D11CtxClearRTV(&rt, ctx, bb0_rtv, clear_col);
    PSD3D11CtxClearDSV(&rt, ctx, depth_dsv, PS_D3D_CLEAR_DEPTH | PS_D3D_CLEAR_STENCIL, 1.0f, 0);
    PSD3D11CtxVSSetShader(&rt, ctx, vs);
    PSD3D11CtxPSSetShader(&rt, ctx, ps);
    PSD3D11CtxVSSetConstantBuffers(&rt, ctx, 0, 14, cbs);
    PSD3D11CtxPSSetConstantBuffers(&rt, ctx, 0, 14, cbs);
    uint32_t stride = 32, offset = 0;
    PSD3D11CtxIASetVertexBuffers(&rt, ctx, 0, 1, &dyn_buf, &stride, &offset);
    PSD3D11CtxIASetIndexBuffer(&rt, ctx, dyn_buf, PS_FMT_R16_UINT, 1024);
    PSD3D11CtxIASetPrimitiveTopology(&rt, ctx, 4);
    PSD3D11CtxDrawIndexed(&rt, ctx, 36, 0, 0);
    assert(mb.draws == 1 && mb.clears == 2);

    for (int f = 0; f < 5; ++f) {
        assert(PSDxgiSwapChainPresent(&rt, sc, 1, 0) == PS_S_OK);
        assert(mb.last_present_bb == bb0);
    }
    assert(mb.presents == 5);

    // 11. Observed DS2 resize: 1280x720 -> 800x450
    // Must fail while bb0/bb1/bb0_rtv still hold references!
    assert(PSDxgiSwapChainResizeBuffers(&rt, sc, 2, 800, 450, PS_FMT_R8G8B8A8_UNORM, 2) == PS_DXGI_ERR_INVALID_CALL);
    PSD3D11CtxOMSetRenderTargets(&rt, ctx, 0, NULL, 0);
    PSD3D11Release(&rt, bb0_rtv);
    PSD3D11Release(&rt, bb0);
    PSD3D11Release(&rt, bb1);
    // Now resize must succeed!
    assert(PSDxgiSwapChainResizeBuffers(&rt, sc, 2, 800, 450, PS_FMT_R8G8B8A8_UNORM, 2) == PS_S_OK);
    assert(rt.stats.resizes == 1);
    assert(PSDxgiSwapChainGetBuffer(&rt, sc, 0, PS_IID_ID3D11Texture2D, &bb0) == PS_S_OK);
    assert(PSD3D11GetObject(&rt, bb0)->u.tex2d.Width == 800);
    assert(PSD3D11GetObject(&rt, bb0)->u.tex2d.Height == 450);
    assert(PSDxgiSwapChainPresent(&rt, sc, 1, 0) == PS_S_OK);
    assert(mb.presents == 6);

    check_formats(&rt, dev);
    check_passes();
    check_cube(&rt, dev, ctx);
    // Overlapping reads must go away in both binding orders. A read-only
    // depth aspect can coexist with a writable stencil aspect.
    PSHandleId inputs[3] = {rt_srvs[0],rt_srvs[1],depth_srv};
    PSD3D11CtxPSSetShaderResources(&rt,ctx,0,3,inputs);
    assert(rt.immediate.ps_srv_mask == 0x7u);
    PSD3D11CtxOMSetRenderTargets(&rt,ctx,1,rt_rtvs,depth_dsv);
    PSD3D11CtxVSSetShaderResources(&rt,ctx,0,3,inputs);
    assert(!rt.immediate.ps_srv[0] && !rt.immediate.vs_srv[0]);
    assert(rt.immediate.ps_srv[1] == inputs[1] && rt.immediate.vs_srv[1] == inputs[1]);
    assert(!rt.immediate.ps_srv[2] && !rt.immediate.vs_srv[2]);
    assert(rt.immediate.ps_srv_mask == 0x2u && rt.immediate.vs_srv_mask == 0x2u);
    PSD3D11ViewDesc ro = {PS_FMT_D24_UNORM_S8_UINT, 4, .MipCount=1, .Flags=PS_D3D_DSV_READ_ONLY_DEPTH};
    PSHandleId read_only;
    assert(PSD3D11CreateDSV(&rt,dev,depth_tex,&ro,&read_only) == PS_S_OK);
    PSD3D11CtxOMSetRenderTargets(&rt,ctx,0,NULL,read_only);
    assert(!rt.immediate.ps_srv[2]); // never restore an implicitly unbound slot
    PSD3D11CtxPSSetShaderResources(&rt,ctx,2,1,&depth_srv);
    assert(rt.immediate.ps_srv[2] == depth_srv && rt.immediate.ps_srv_mask == 0x6u);
    PSD3D11CtxOMSetRenderTargets(&rt,ctx,0,NULL,depth_dsv);
    assert(!rt.immediate.ps_srv[2] && rt.immediate.ps_srv_mask == 0x2u);
    PSD3D11Release(&rt,read_only);

    // Async backend-driven occlusion query lifecycle (culled = 0, visible = 42, flags forwarded)
    {
        PSHandleId oq = 0;
        assert(PSD3D11CreateQuery(&rt, dev, 1, &oq) == PS_S_OK && oq);
        uint64_t out[2] = {99, 99};
        uint32_t sz = 0;
        mb.query_ready = 0;
        mb.query_value = 0;
        assert(PSD3D11CtxBeginQuery(&rt, oq) == PS_S_OK);
        assert(PSD3D11CtxEndQuery(&rt, oq, 0) == PS_S_OK);
        assert(mb.query_begins == 1 && mb.query_ends == 1);
        assert(PSD3D11CtxGetQueryData(&rt, oq, 1u, out, &sz) == PS_S_FALSE && sz == 8 && mb.last_query_flags == 1u);
        mb.query_ready = 1;
        mb.query_value = 0;
        assert(PSD3D11CtxGetQueryData(&rt, oq, 0u, out, &sz) == PS_S_OK && out[0] == 0);
        mb.query_value = 42;
        assert(PSD3D11CtxGetQueryData(&rt, oq, 0u, out, &sz) == PS_S_OK && out[0] == 42);
        PSD3D11Release(&rt, oq);
    }

    // 12. Clean release of every single handle -> verify ZERO leaked objects and ZERO errors!
    PSD3D11CtxClearState(&rt, ctx);
    assert(rt.immediate.vs_srv_mask == 0 && rt.immediate.ps_srv_mask == 0);
    PSD3D11Release(&rt, bb0);
    PSD3D11Release(&rt, vs);
    PSD3D11Release(&rt, ps);
    for (int i = 0; i < 22; ++i) { PSD3D11Release(&rt, dummy_srvs[i]); PSD3D11Release(&rt, dummies[i]); }
    PSD3D11Release(&rt, depth_srv); PSD3D11Release(&rt, depth_dsv); PSD3D11Release(&rt, depth_tex);
    PSD3D11Release(&rt, dyn_buf);
    for (int i = 0; i < 19; ++i) PSD3D11Release(&rt, cbs[i]);
    for (int i = 0; i < 3; ++i) { PSD3D11Release(&rt, rt_rtvs[i]); PSD3D11Release(&rt, rt_srvs[i]); PSD3D11Release(&rt, rts[i]); }
    PSD3D11Release(&rt, gamma_srv); PSD3D11Release(&rt, gamma_tex);
    PSD3D11Release(&rt, sc);
    PSD3D11Release(&rt, ctx);
    PSD3D11Release(&rt, dev);
    PSD3D11Release(&rt, adapter);
    PSD3D11Release(&rt, factory);

    assert(rt.stats.live_objects == 0);
    assert(rt.stats.errors == 0);
    assert(rt.stats.total_created == rt.stats.total_released);
    uint32_t created=rt.stats.total_created, released=rt.stats.total_released;
    // Level loading can exhaust the old 4095 handles. Cross the boundary,
    // drive the new table to capacity, then reuse a non-terminal slot.
    PSD3D11Init(&rt, NULL, 1280, 720);
    assert(PSD3D11CreateDevice(&rt, 0, 0, &fl, &dev, &ctx) == PS_S_OK);
    PSHandleId timer;
    assert(PSD3D11CreateQuery(&rt,dev,3,&timer) == PS_S_OK);
    for (unsigned i=0;i<1197;++i) assert(PSD3D11CtxEndQuery(&rt,timer,0) == PS_S_OK);
    assert(rt.stats.queries_ended == 1197 && rt.stats.occlusion_ended == 0);
    PSD3D11Release(&rt,timer);
    static PSHandleId queries[PS_D3D11_MAX_OBJECTS];
    unsigned n=PS_D3D11_MAX_OBJECTS-1-rt.stats.live_objects;
    for (unsigned i=0;i<n;++i)
        assert(PSD3D11CreateQuery(&rt,dev,1,&queries[i]) == PS_S_OK);
    assert(queries[n-1]>4095 && rt.stats.peak_objects==PS_D3D11_MAX_OBJECTS-1);
    assert(PSD3D11CtxEndQuery(&rt,queries[0],0) == PS_S_OK && rt.stats.occlusion_ended == 1);
    PSHandleId extra=123;
    assert(PSD3D11CreateQuery(&rt,dev,1,&extra)==PS_E_OUTOFMEMORY && extra==0);
    assert(rt.stats.allocation_failures==1 && rt.stats.errors==1);
    assert(PSD3D11Release(&rt,queries[4096])==0);
    assert(!PSD3D11AddRef(&rt,queries[4096]) && !PSD3D11Release(&rt,queries[4096]));
    PSD3D11CtxUnmap(&rt,ctx,queries[4096],0);
    assert(rt.stats.invalid_addrefs==1 && rt.stats.invalid_releases==1);
    assert(rt.stats.invalid_unmaps==1 && rt.stats.errors==4);
    assert(PSD3D11CreateQuery(&rt,dev,2,&extra)==PS_S_OK && extra==queries[4096]);
    assert(PSD3D11GetObject(&rt,extra)->u.query.query_type==2);
    for (unsigned i=0;i<n;++i) assert(!PSD3D11Release(&rt,queries[i]));
    assert(!PSD3D11Release(&rt,ctx) && !PSD3D11Release(&rt,dev));
    assert(!rt.stats.live_objects && rt.stats.total_created==rt.stats.total_released);
    PSD3D11Shutdown(&rt);
    assert(!rt.stats.live_objects);
    free(vs_dxbc);
    free(ps_dxbc);
    printf("PASS: 49 pre-Present resources, 19 independent CBs, 1280x720->800x450 resize, %u/%u created/released, 0 leaks\n",
           created, released);
    return 0;
}
"""


class D3D11RuntimeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not _build.CLANG or not _build.FXC:
            raise unittest.SkipTest("Clang or fxc.exe not found")
        cls.td = tempfile.TemporaryDirectory()
        cls.tmp = Path(cls.td.name)

        harness = cls.tmp / "harness.c"
        harness.write_text(HARNESS_C, encoding="ascii")
        cls.exe = cls.tmp / "d3d11_test.exe"
        cls.rt_obj = cls.tmp / "d3d11_runtime_ios.o"
        cls.mtl_objs = [cls.tmp / f"{s.stem}_ios.o" for s in config.METAL_SRCS]
        shader_cmds, cls.vs_bin, cls.ps_bin = _build.simple_vs_ps_cmds(cls.tmp)

        cmds = [
            _build.ios_obj_cmd(
                config.SRC_GRAPHICS / "d3d11_runtime.c", cls.rt_obj,
                includes=(config.SRC_GRAPHICS,),
            ),
            *[
                _build.ios_obj_cmd(
                    src, obj, objc=True,
                    includes=(config.SRC_GRAPHICS, config.SRC_IOS, config.SRC_RECOMP),
                )
                for src, obj in zip(config.METAL_SRCS, cls.mtl_objs)
            ],
            *shader_cmds,
            _build.host_cmd(
                (config.SRC_GRAPHICS / "dxbc_msl.c", config.SRC_GRAPHICS / "d3d11_runtime.c", harness),
                cls.exe, lld=True, defines=("_CRT_SECURE_NO_WARNINGS",),
                includes=(config.SRC_GRAPHICS, config.SRC_RECOMP),
            ),
        ]
        _build.run_parallel(cmds)

    @classmethod
    def tearDownClass(cls):
        if hasattr(cls, "td"):
            cls.td.cleanup()

    def test_arm64_ios_freestanding_builds(self):
        self.assertGreater(self.rt_obj.stat().st_size, 1000)
        for obj in self.mtl_objs:
            with self.subTest(obj=obj.name):
                self.assertGreater(obj.stat().st_size, 1000)

    def test_scholar_49_resources_and_resize_replay(self):
        # Confirm our test matches docs/data/scholar-9527516-first-present.csv row count & CB sizes
        with CSV_PATH.open(encoding="utf-8") as f:
            rows = list(csv.DictReader(f))
        self.assertEqual(len(rows), 49)
        cb_widths = [int(r["Width"]) for r in rows if r["kind"] == "Buffer" and int(r["BindFlags"]) == 4]
        self.assertEqual(
            cb_widths,
            [192, 160, 192, 576, 320, 224, 1024, 512, 64, 80, 320, 192, 1344, 192, 1024, 384, 64, 64, 160],
        )

        r = subprocess.run([str(self.exe), str(self.vs_bin), str(self.ps_bin)], check=True, capture_output=True, text=True)
        self.assertIn("PASS:", r.stdout)
        self.assertIn("0 leaks", r.stdout)


if __name__ == "__main__":
    unittest.main()
