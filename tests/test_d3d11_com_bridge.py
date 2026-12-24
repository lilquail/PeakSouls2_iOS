"""End-to-end Win64 x86-64 binary ABI test for src/graphics/d3d11_com_bridge.c using Unicorn.

Compiles a real x86-64 C guest program making standard Win64 D3D11/DXGI COM vtable calls,
executes its x86-64 machine code under Unicorn, and dispatches every direct import,
COM vtable read, COM method call, and Map() write through PSD3D11ComBridge -> PSD3D11Runtime -> PSDxbcToMsl.
"""
from concurrent.futures import ThreadPoolExecutor
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

try:
    import lief
    import unicorn
    from unicorn import x86_const as x86
    HAS_EMU = True
except ImportError:
    HAS_EMU = False

from tools.config import ROOT, SRC_GRAPHICS as GRAPHICS, find_clang, find_fxc

OBJ_BASE   = 0x620000000000
VTBL_BASE  = 0x620100000000
THUNK_BASE = 0x620200000000
MAP_BASE   = 0x621000000000
IMP_FACTORY = 0x600000001000
IMP_DEVICE  = 0x600000001008
RET_SENTINEL = 0x60000000FFF0


# Real Win64 x86-64 guest program compiled with Clang targeting x86_64-pc-windows-msvc!
GUEST_X64_C = r"""
#include <stdint.h>

int _fltused = 0;
void *memset(void *d, int c, uint64_t n) {
    uint8_t *p = (uint8_t *)d;
    for (uint64_t i = 0; i < n; ++i) p[i] = (uint8_t)c;
    return d;
}

typedef uint32_t HRESULT;
typedef uint32_t UINT;
typedef int32_t  INT;

typedef struct { uint64_t *vtbl; } ComObj;

#define CALL0(o, slot, ret) ((ret (*)(void *))((o)->vtbl[slot]))(o)
#define CALL1(o, slot, ret, a1) ((ret (*)(void *, uint64_t))((o)->vtbl[slot]))(o, (uint64_t)(a1))
#define CALL2(o, slot, ret, a1, a2) ((ret (*)(void *, uint64_t, uint64_t))((o)->vtbl[slot]))(o, (uint64_t)(a1), (uint64_t)(a2))
#define CALL3(o, slot, ret, a1, a2, a3) ((ret (*)(void *, uint64_t, uint64_t, uint64_t))((o)->vtbl[slot]))(o, (uint64_t)(a1), (uint64_t)(a2), (uint64_t)(a3))
#define CALL4(o, slot, ret, a1, a2, a3, a4) ((ret (*)(void *, uint64_t, uint64_t, uint64_t, uint64_t))((o)->vtbl[slot]))(o, (uint64_t)(a1), (uint64_t)(a2), (uint64_t)(a3), (uint64_t)(a4))
#define CALL5(o, slot, ret, a1, a2, a3, a4, a5) ((ret (*)(void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))((o)->vtbl[slot]))(o, (uint64_t)(a1), (uint64_t)(a2), (uint64_t)(a3), (uint64_t)(a4), (uint64_t)(a5))
#define CALL6(o, slot, ret, a1, a2, a3, a4, a5, a6) ((ret (*)(void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))((o)->vtbl[slot]))(o, (uint64_t)(a1), (uint64_t)(a2), (uint64_t)(a3), (uint64_t)(a4), (uint64_t)(a5), (uint64_t)(a6))

static const uint8_t IID_FACTORY[16] = { 0xec,0x66,0x71,0x7b, 0xc7,0x21, 0xae,0x44, 0xb2,0x1a, 0xc9,0xae,0x32,0x1a,0xe3,0x69 };
static const uint8_t IID_DXGIDEV[16] = { 0xfa,0x77,0xec,0x54, 0x77,0x13, 0xe6,0x44, 0x8c,0x32, 0x88,0xfd,0x5f,0x44,0xc8,0x4c };
static const uint8_t IID_TEX2D[16]   = { 0xf2,0xaa,0x15,0x6f, 0x08,0xd2, 0x89,0x4e, 0x9a,0xb4, 0x48,0x95,0x35,0xd3,0x4f,0x9c };

typedef struct { UINT ByteWidth, Usage, BindFlags, CPUAccessFlags, MiscFlags, Stride; } BufDesc;
typedef struct { UINT Width, Mips, Array, Fmt, Usage, Bind, Cpu, Misc; } Tex1DDesc;
typedef struct { UINT Width, Height, Mips, Array, Fmt, SC, SQ, Usage, Bind, Cpu, Misc; } Tex2DDesc;
typedef struct { uint64_t pData; UINT RowPitch, DepthPitch; } MappedSubres;
typedef struct {
    UINT Width, Height, RefNum, RefDen, Fmt, Scan, Scale;
    UINT SC, SQ, Usage, Count, pad0;
    uint64_t Hwnd;
    UINT Windowed, Effect, Flags, pad1;
} SwapDesc;

typedef HRESULT (*FnCreateFactory)(const void *iid, void **out);
typedef HRESULT (*FnCreateDevice)(void *ad, UINT drv, void *sw, UINT fl, const UINT *fls, UINT nfl,
                                  UINT sdk, void **dev, UINT *outFl, void **ctx);

uint32_t guest_main(const void *vs_dxbc, uint32_t vs_len, const void *ps_dxbc, uint32_t ps_len) {
    FnCreateFactory createFactory = (FnCreateFactory)0x600000001000ULL;
    FnCreateDevice  createDevice  = (FnCreateDevice)0x600000001008ULL;

    ComObj *fac = 0, *ad = 0, *out = 0, *dev = 0, *ctx = 0, *dxgidev = 0, *ad2 = 0, *sc = 0;
    if (createFactory(IID_FACTORY, (void **)&fac) != 0) return 101;
    if (CALL2(fac, 7, HRESULT, 0, &ad) != 0) return 102;
    if (CALL2(ad, 7, HRESULT, 0, &out) != 0) return 103;
    UINT nmodes = 0;
    if (CALL4(out, 8, HRESULT, 28, 0, &nmodes, 0) != 0 || nmodes != 3) return 104;
    CALL0(out, 2, UINT);

    UINT fl = 0;
    if (createDevice(ad, 0, 0, 0, 0, 0, 7, (void **)&dev, &fl, (void **)&ctx) != 0 || fl != 0xb000u) return 105;
    if (CALL2(dev, 0, HRESULT, IID_DXGIDEV, &dxgidev) != 0) return 106;
    if (CALL1(dxgidev, 7, HRESULT, &ad2) != 0 || ad2 != ad) return 107;
    CALL0(ad2, 2, UINT);
    CALL0(dxgidev, 2, UINT);

    // Exercise the query vtables, including status-only checks and reuse.
    for (UINT type=0; type<=3; ++type) {
        UINT desc[2]={type,0}, back[2]={99,99};
        UINT size=type==0 ? 4 : type==3 ? 16 : 8;
        ComObj *query=0;
        if (CALL2(dev,24,HRESULT,desc,0)!=1) return 141;
        if (CALL2(dev,24,HRESULT,desc,&query)!=0 || !query) return 142;
        if (CALL0(query,7,UINT)!=size) return 143;
        CALL1(query,8,void,back);
        if (back[0]!=type || back[1]!=0) return 144;
        uint64_t previous=0;
        for (UINT pass=0; pass<2; ++pass) {
            uint64_t result[3]={0,99,77};
            if (type==1 || type==3) {
                CALL1(ctx,27,void,query);
                if (CALL4(ctx,29,HRESULT,query,result,size,1)!=1 || result[0]) return 145;
            }
            CALL1(ctx,28,void,query);
            if (CALL4(ctx,29,HRESULT,query,0,0,0)!=0) return 146;
            if (CALL4(ctx,29,HRESULT,query,result,size+4,0)!=0x80070057u) return 147;
            if (CALL4(ctx,29,HRESULT,query,result,size,0)!=0 || !result[0]) return 148;
            if (type==0 && result[0]!=1) return 152;
            if (type==1 && result[0]<=10) return 153;
            if (type==2 && result[0]<=previous) return 149;
            if (type==3 && (result[0]!=1000000000ULL || result[1])) return 150;
            if ((type!=3 && result[1]!=99) || result[2]!=77) return 151;
            previous=result[0];
        }
        CALL0(query,2,UINT);
    }

    SwapDesc sd = { 1280, 720, 60, 1, 28, 0, 0, 1, 0, 32, 2, 0, 0x1234, 1, 0, 2, 0 };
    if (CALL3(fac, 10, HRESULT, dev, &sd, &sc) != 0) return 108;

    ComObj *bb0 = 0, *bb_rtv = 0;
    if (CALL3(sc, 9, HRESULT, 0, IID_TEX2D, &bb0) != 0) return 109;
    Tex2DDesc bb_desc = {0};
    CALL1(bb0, 10, void, &bb_desc);
    if (bb_desc.Width != 1280 || bb_desc.Height != 720) return 110;
    if (CALL3(dev, 9, HRESULT, bb0, 0, &bb_rtv) != 0) return 111;
    volatile UINT rtv_desc[6] = {0,0,0,0,0,0xdeadbeef};
    CALL1(bb_rtv, 8, void, rtv_desc);
    if (rtv_desc[0]!=28 || rtv_desc[1]!=4 || rtv_desc[5]!=0xdeadbeef) return 130;

    // DEFAULT constant buffer + UpdateSubresource
    BufDesc cbd = { 192, 0, 4, 0, 0, 0 };
    ComObj *cb0 = 0;
    if (CALL3(dev, 3, HRESULT, &cbd, 0, &cb0) != 0) return 112;
    uint32_t cb_vals[48];
    for (UINT i = 0; i < 48; ++i) cb_vals[i] = 0x11000000u + i;
    CALL6(ctx, 48, void, cb0, 0, 0, cb_vals, 0, 0);

    // 2 MiB DYNAMIC VB+IB buffer + Map(WRITE_DISCARD) -> write through guest mapped window -> Unmap
    BufDesc dyn = { 2097152, 2, 3, 0x10000, 0, 0 };
    ComObj *vb = 0;
    if (CALL3(dev, 3, HRESULT, &dyn, 0, &vb) != 0) return 113;
    MappedSubres ms = {0};
    if (CALL5(ctx, 14, HRESULT, vb, 0, 4, 0, &ms) != 0 || !ms.pData) return 114;
    volatile uint32_t *vp = (volatile uint32_t *)ms.pData;
    vp[0] = 0xDEADBEEFu;
    vp[1] = 0xCAFEBABEu;
    CALL2(ctx, 15, void, vb, 0);

    // R24G8_TYPELESS depth + DSV + SRV
    Tex2DDesc dd = { 1280, 720, 1, 1, 44, 1, 0, 0, 72, 0, 0 };
    ComObj *dtex = 0, *ddsv = 0, *dsrv = 0;
    if (CALL3(dev, 5, HRESULT, &dd, 0, &dtex) != 0) return 115;
    if (CALL3(dev, 10, HRESULT, dtex, 0, &ddsv) != 0) return 116;
    UINT depth_desc[6] = {0};
    CALL1(ddsv, 8, void, depth_desc);
    if (depth_desc[0]!=45 || depth_desc[1]!=3 || depth_desc[2] || depth_desc[3]) return 131;
    ComObj *ro_depth=0;
    UINT ro_desc[6]={45,3,1,0,0,0};
    if (CALL3(dev, 10, HRESULT, dtex, ro_desc, &ro_depth)) return 132;
    CALL1(ro_depth, 8, void, depth_desc);
    for (UINT n=0;n<6;n++) if (depth_desc[n]!=ro_desc[n]) return 133;
    CALL0(ro_depth, 2, UINT);
    if (CALL3(dev, 7, HRESULT, dtex, 0, &dsrv) != 0) return 117;

    // Create real VS + PS from fxc DXBC
    ComObj *vs = 0, *ps = 0;
    if (CALL4(dev, 12, HRESULT, vs_dxbc, vs_len, 0, &vs) != 0) return 118;
    if (CALL4(dev, 15, HRESULT, ps_dxbc, ps_len, 0, &ps) != 0) return 119;

    // Bind, ClearRTV, ClearDSV (with float 0.25f in XMM3!), DrawIndexed, Present
    ComObj *rtvs[1] = { bb_rtv };
    CALL3(ctx, 33, void, 1, rtvs, ddsv);
    float rgba[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
    CALL2(ctx, 50, void, bb_rtv, rgba);
    typedef void (*FnClearDSV)(void *, void *, UINT, float, uint8_t);
    ((FnClearDSV)(ctx->vtbl[53]))(ctx, ddsv, 3, 0.25f, 7);

    CALL3(ctx, 11, void, vs, 0, 0);
    CALL3(ctx, 9, void, ps, 0, 0);
    ComObj *cbs[1] = { cb0 };
    CALL3(ctx, 7, void, 0, 1, cbs);
    CALL3(ctx, 16, void, 0, 1, cbs);
    UINT stride = 32, offset = 0;
    ComObj *vbs[1] = { vb };
    CALL5(ctx, 18, void, 0, 1, vbs, &stride, &offset);
    CALL3(ctx, 19, void, vb, 57, 1024);
    CALL1(ctx, 24, void, 4);
    UINT rect[4]={0,0,16,16};
    float viewport[6]={0,0,16,16,0,1};
    CALL2(ctx, 44, void, 1, viewport);
    CALL2(ctx, 45, void, 1, rect);
    CALL3(ctx, 35, void, 0, rgba, 0xffffffffu);
    CALL2(ctx, 44, void, 0, 0);
    CALL2(ctx, 45, void, 0, 0);
    CALL3(ctx, 35, void, 0, 0, 0xffffffffu);
    CALL3(ctx, 12, void, 36, 0, 0);
    if (CALL2(sc, 8, HRESULT, 1, 0) != 0) return 120;

    // Release backbuffer refs & ResizeBuffers 1280x720 -> 800x450
    CALL3(ctx, 33, void, 0, 0, 0);
    CALL0(bb_rtv, 2, UINT);
    CALL0(bb0, 2, UINT);
    if (CALL5(sc, 13, HRESULT, 2, 800, 450, 28, 2) != 0) return 121;
    if (CALL3(sc, 9, HRESULT, 0, IID_TEX2D, &bb0) != 0) return 122;
    CALL1(bb0, 10, void, &bb_desc);
    if (bb_desc.Width != 800 || bb_desc.Height != 450) return 123;
    if (CALL2(sc, 8, HRESULT, 1, 0) != 0) return 124;

    // Clean teardown
    CALL0(ctx, 110, void); // ClearState
    CALL0(bb0, 2, UINT);
    CALL0(vs, 2, UINT);
    CALL0(ps, 2, UINT);
    CALL0(dsrv, 2, UINT);
    CALL0(ddsv, 2, UINT);
    CALL0(dtex, 2, UINT);
    CALL0(vb, 2, UINT);
    CALL0(cb0, 2, UINT);
    CALL0(sc, 2, UINT);
    CALL0(ctx, 2, UINT);
    CALL0(dev, 2, UINT);
    CALL0(ad, 2, UINT);
    CALL0(fac, 2, UINT);
    return 0xCAFE0092u;
}
"""

HOST_BRIDGE_DLL_C = r"""
#include <stdlib.h>
#include <string.h>
#include "d3d11_com_bridge.h"

typedef struct HostState {
    PSD3D11Runtime rt;
    PSD3D11ComBridge bridge;
    uint8_t *buf_mem[PS_D3D11_MAX_OBJECTS];
    uint32_t buf_sz[PS_D3D11_MAX_OBJECTS];
    uint32_t last_vb_word0, last_vb_word1, last_cb_word47;
    float    last_clear_depth;
    uint8_t  last_clear_stencil;
} HostState;

static int bk_buf(void *u, PSHandleId id, const PSD3D11BufferDesc *d, const PSD3D11SubresourceData *init) {
    HostState *h = (HostState *)u;
    h->buf_mem[id] = (uint8_t *)calloc(1, d->ByteWidth);
    h->buf_sz[id] = d->ByteWidth;
    if (init && init->pSysMem) memcpy(h->buf_mem[id], init->pSysMem, d->ByteWidth);
    return h->buf_mem[id] != NULL;
}
static void bk_destroy(void *u, PSHandleId id, PSObjKind k) {
    (void)k;
    HostState *h = (HostState *)u;
    if (h->buf_mem[id]) { free(h->buf_mem[id]); h->buf_mem[id] = NULL; h->buf_sz[id] = 0; }
}
static int bk_upd(void *u, PSHandleId id, uint32_t s, const PSD3D11Box *box, const void *d, uint32_t rp, uint32_t dp) {
    (void)s; (void)box; (void)rp; (void)dp;
    HostState *h = (HostState *)u;
    if (!h->buf_mem[id]) return 0;
    memcpy(h->buf_mem[id], d, h->buf_sz[id]);
    if (h->buf_sz[id] == 192) memcpy(&h->last_cb_word47, h->buf_mem[id] + 47*4, 4);
    return 1;
}
static int bk_map(void *u, PSHandleId id, uint32_t s, uint32_t mt, PSD3D11MappedSubresource *out) {
    (void)s; (void)mt;
    HostState *h = (HostState *)u;
    if (!h->buf_mem[id]) return 0;
    out->pData = h->buf_mem[id];
    out->RowPitch = h->buf_sz[id];
    out->DepthPitch = h->buf_sz[id];
    return 1;
}
static void bk_unmap(void *u, PSHandleId id, uint32_t s) {
    (void)s;
    HostState *h = (HostState *)u;
    if (h->buf_mem[id] && h->buf_sz[id] >= 8) {
        memcpy(&h->last_vb_word0, h->buf_mem[id], 4);
        memcpy(&h->last_vb_word1, h->buf_mem[id] + 4, 4);
    }
}
static void bk_clear_dsv(void *u, PSHandleId id, uint32_t fl, float depth, uint8_t st) {
    (void)id; (void)fl;
    HostState *h = (HostState *)u;
    h->last_clear_depth = depth;
    h->last_clear_stencil = st;
}
static void bk_draw(void *u, const PSD3D11PipelineState *state, const PSD3D11DrawArgs *args) {
    (void)args;
    HostState *h=(HostState *)u;
    if (state->vp_count || state->scissor_count) h->rt.stats.errors++;
    for (unsigned i=0;i<4;i++) if (state->blend_factor[i]!=1.0f) h->rt.stats.errors++;
}

typedef int (*ReadCb)(void *, uint64_t, void *, size_t);
typedef int (*WriteCb)(void *, uint64_t, const void *, size_t);

__declspec(dllexport) HostState *host_create(ReadCb rcb, WriteCb wcb) {
    HostState *h = (HostState *)calloc(1, sizeof(HostState));
    PSD3D11Backend bk = {0};
    bk.user = h;
    bk.create_buffer = bk_buf;
    bk.destroy_object = bk_destroy;
    bk.update_subresource = bk_upd;
    bk.map_resource = bk_map;
    bk.unmap_resource = bk_unmap;
    bk.clear_dsv = bk_clear_dsv;
    bk.draw = bk_draw;
    PSD3D11Init(&h->rt, &bk, 1280, 720);
    PSGuestMemOps ops = { NULL, rcb, wcb };
    PSD3D11ComInit(&h->bridge, &h->rt, &ops);
    return h;
}
__declspec(dllexport) void host_destroy(HostState *h) { PSD3D11Shutdown(&h->rt); free(h); }
__declspec(dllexport) int host_try_read(HostState *h, uint64_t va, void *dst, size_t sz) {
    return PSD3D11ComTryRead(&h->bridge, va, dst, sz);
}
__declspec(dllexport) int host_try_write(HostState *h, uint64_t va, const void *src, size_t sz) {
    return PSD3D11ComTryWrite(&h->bridge, va, src, sz);
}
__declspec(dllexport) int host_create_factory(HostState *h, uint64_t regs[16]) {
    return PSD3D11ComCreateDXGIFactory(&h->bridge, regs);
}
__declspec(dllexport) int host_create_device(HostState *h, uint64_t regs[16]) {
    return PSD3D11ComD3D11CreateDevice(&h->bridge, regs);
}
__declspec(dllexport) int host_dispatch(HostState *h, uint64_t regs[16], uint32_t xmm3, uint64_t ip) {
    return PSD3D11ComDispatchXmm(&h->bridge, regs, xmm3, ip);
}
__declspec(dllexport) void host_summary(HostState *h, uint32_t out[12]) {
    out[0] = h->rt.stats.live_objects;
    out[1] = h->rt.stats.errors;
    out[2] = h->rt.stats.draws;
    out[3] = h->rt.stats.presents;
    out[4] = h->rt.stats.resizes;
    out[5] = h->rt.stats.shaders_created;
    out[6] = h->bridge.dispatch_count;
    out[7] = h->bridge.unhandled_count;
    out[8] = h->last_vb_word0;
    out[9] = h->last_vb_word1;
    out[10] = h->last_cb_word47;
    uint32_t dbits = 0; memcpy(&dbits, &h->last_clear_depth, 4);
    out[11] = (dbits & 0xffffff00u) | h->last_clear_stencil;
}
"""


class D3D11ComBridgeUnicornTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.clang = find_clang()
        cls.fxc = find_fxc()
        if not cls.clang:
            raise unittest.SkipTest("Clang not found")
        cls.td = tempfile.TemporaryDirectory()
        cls.tmp = Path(cls.td.name)
        cls.bridge_ios_o = cls.tmp / "bridge_ios.o"
        cls.vs_bin = cls.tmp / "vs.dxbc"
        cls.ps_bin = cls.tmp / "ps.dxbc"
        cls.dll_path = cls.tmp / "com_bridge_host.dll"
        cls.guest_dll = cls.tmp / "guest.dll"

        cmds = [
            [str(cls.clang), "-target", "arm64-apple-ios18.0", "-ffreestanding",
             "-Oz", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
             f"-I{GRAPHICS}", "-c", str(GRAPHICS / "d3d11_com_bridge.c"),
             "-o", str(cls.bridge_ios_o)],
        ]
        guest_obj = cls.tmp / "guest.obj"
        if HAS_EMU and cls.fxc:
            hlsl = cls.tmp / "s.hlsl"
            hlsl.write_text(
                "cbuffer C : register(b0) { float4 m[4]; };\n"
                "float4 vs(float4 p : POSITION) : SV_Position { return p + m[0]; }\n"
                "float4 ps(float4 p : SV_Position) : SV_Target0 { return m[0]; }\n",
                encoding="ascii",
            )
            host_c = cls.tmp / "host.c"
            host_c.write_text(HOST_BRIDGE_DLL_C, encoding="ascii")
            guest_c = cls.tmp / "guest.c"
            guest_c.write_text(GUEST_X64_C, encoding="ascii")
            cmds.extend([
                [str(cls.fxc), "/nologo", "/WX", "/T", "vs_5_0", "/E", "vs", "/Fo", str(cls.vs_bin), str(hlsl)],
                [str(cls.fxc), "/nologo", "/WX", "/T", "ps_5_0", "/E", "ps", "/Fo", str(cls.ps_bin), str(hlsl)],
                [str(cls.clang), "-std=c11", "-O0", "-fuse-ld=lld", "-Wall", "-Wextra", "-Werror",
                 f"-I{GRAPHICS}", "-shared",
                 str(GRAPHICS / "dxbc_msl.c"), str(GRAPHICS / "d3d11_runtime.c"),
                 str(GRAPHICS / "d3d11_com_bridge.c"), str(host_c),
                 "-o", str(cls.dll_path)],
                [str(cls.clang), "-target", "x86_64-pc-windows-msvc", "-O2", "-ffreestanding",
                 "-fno-builtin", "-fno-stack-protector", "-mno-stack-arg-probe",
                 "-c", str(guest_c), "-o", str(guest_obj)],
            ])
        with ThreadPoolExecutor(max_workers=len(cmds)) as pool:
            for r in pool.map(lambda c: subprocess.run(c, capture_output=True, text=True), cmds):
                if r.returncode != 0:
                    raise RuntimeError(f"Build step failed:\n{r.stdout}\n{r.stderr}")
        if HAS_EMU and cls.fxc:
            lld_link = cls.clang.with_name("lld-link.exe")
            r = subprocess.run(
                [str(lld_link), "/dll", "/noentry", "/export:guest_main",
                 "/base:0x140000000", f"/out:{cls.guest_dll}", str(guest_obj)],
                capture_output=True, text=True,
            )
            if r.returncode != 0:
                raise RuntimeError(f"lld-link failed:\n{r.stdout}\n{r.stderr}")

    @classmethod
    def tearDownClass(cls):
        if hasattr(cls, "td"):
            cls.td.cleanup()

    def test_arm64_ios_freestanding_compile(self):
        self.assertGreater(self.bridge_ios_o.stat().st_size, 1000)

    @unittest.skipUnless(HAS_EMU, "Requires unicorn + lief (run with .venv)")
    def test_x64_guest_com_vtable_end_to_end(self):
        if not self.fxc:
            self.skipTest("fxc.exe not found")
        vs_bytes, ps_bytes = self.vs_bin.read_bytes(), self.ps_bin.read_bytes()
        dll_path, guest_dll = self.dll_path, self.guest_dll

        # Parse guest PE with LIEF
        pe = lief.PE.parse(str(guest_dll))
        base = pe.optional_header.imagebase
        entry_rva = pe.get_export().entries[0].address
        entry_va = base + entry_rva

        # Load host bridge DLL
        dll = ctypes.CDLL(str(dll_path))
        READ_CB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_size_t)
        WRITE_CB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_size_t)
        dll.host_create.argtypes = [READ_CB, WRITE_CB]
        dll.host_create.restype = ctypes.c_void_p
        dll.host_destroy.argtypes = [ctypes.c_void_p]
        dll.host_try_read.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_size_t]
        dll.host_try_write.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_size_t]
        dll.host_create_factory.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint64)]
        dll.host_create_device.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint64)]
        dll.host_dispatch.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint64), ctypes.c_uint32, ctypes.c_uint64]
        dll.host_summary.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]

        uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_64)
        # Map PE image
        img_sz = (pe.optional_header.sizeof_image + 0xfff) & ~0xfff
        uc.mem_map(base, img_sz)
        for sec in pe.sections:
            uc.mem_write(base + sec.virtual_address, bytes(sec.content))
        # Map stack & DXBC data area
        STACK_BASE, STACK_SZ = 0x70000000, 0x20000
        DATA_BASE, DATA_SZ = 0x71000000, 0x10000
        uc.mem_map(STACK_BASE, STACK_SZ)
        uc.mem_map(DATA_BASE, DATA_SZ)
        uc.mem_write(DATA_BASE, vs_bytes)
        uc.mem_write(DATA_BASE + 0x4000, ps_bytes)
        # Map synthetic import/thunk pages filled with RET (0xC3) so hooks fire cleanly
        uc.mem_map(0x600000000000, 0x10000)
        uc.mem_write(0x600000000000, b"\xC3" * 0x10000)
        uc.mem_map(THUNK_BASE, 0x20000)
        uc.mem_write(THUNK_BASE, b"\xC3" * 0x20000)

        def py_read(_u, va, dst, sz):
            try:
                buf = bytes(uc.mem_read(va, sz))
                ctypes.memmove(dst, buf, sz)
                return 1
            except Exception:
                return 0

        def py_write(_u, va, src, sz):
            try:
                uc.mem_write(va, ctypes.string_at(src, sz))
                return 1
            except Exception:
                return 0

        rcb, wcb = READ_CB(py_read), WRITE_CB(py_write)
        host = dll.host_create(rcb, wcb)

        # Wire MMIO for OBJ_BASE, VTBL_BASE, MAP_BASE directly to PSD3D11ComTryRead / Write!
        def mmio_rd(uc_, off, sz, base_addr):
            buf = ctypes.create_string_buffer(8)
            ok = dll.host_try_read(host, base_addr + off, buf, sz)
            assert ok == 1, f"Unexpected COM read at {base_addr+off:#x} sz={sz}"
            return int.from_bytes(buf.raw[:sz], "little")

        def mmio_wr(uc_, off, sz, val, base_addr):
            data = val.to_bytes(sz, "little")
            ok = dll.host_try_write(host, base_addr + off, data, sz)
            assert ok == 1, f"Unexpected COM write at {base_addr+off:#x} sz={sz}"

        uc.mmio_map(OBJ_BASE, 0x100000, mmio_rd, OBJ_BASE, mmio_wr, OBJ_BASE)
        uc.mmio_map(VTBL_BASE, 0x20000, mmio_rd, VTBL_BASE, mmio_wr, VTBL_BASE)
        uc.mmio_map(MAP_BASE, 0x40000000, mmio_rd, MAP_BASE, mmio_wr, MAP_BASE)

        REG_IDS = [
            x86.UC_X86_REG_RAX, x86.UC_X86_REG_RCX, x86.UC_X86_REG_RDX, x86.UC_X86_REG_RBX,
            x86.UC_X86_REG_RSP, x86.UC_X86_REG_RBP, x86.UC_X86_REG_RSI, x86.UC_X86_REG_RDI,
            x86.UC_X86_REG_R8,  x86.UC_X86_REG_R9,  x86.UC_X86_REG_R10, x86.UC_X86_REG_R11,
            x86.UC_X86_REG_R12, x86.UC_X86_REG_R13, x86.UC_X86_REG_R14, x86.UC_X86_REG_R15,
        ]

        def on_thunk(uc_, addr, size, user):
            regs = (ctypes.c_uint64 * 16)(*(uc_.reg_read(r) for r in REG_IDS))
            if addr == IMP_FACTORY:
                dll.host_create_factory(host, regs)
            elif addr == IMP_DEVICE:
                dll.host_create_device(host, regs)
            else:
                xmm3 = uc_.reg_read(x86.UC_X86_REG_XMM3) & 0xffffffff
                ok = dll.host_dispatch(host, regs, xmm3, addr)
                assert ok == 1, f"Unhandled COM thunk {addr:#x}"
            uc_.reg_write(x86.UC_X86_REG_RAX, regs[0])

        uc.hook_add(unicorn.UC_HOOK_CODE, on_thunk, begin=IMP_FACTORY, end=IMP_DEVICE)
        uc.hook_add(unicorn.UC_HOOK_CODE, on_thunk, begin=THUNK_BASE, end=THUNK_BASE + 0x20000 - 1)

        # Set up initial Win64 call frame for guest_main(vs, vs_len, ps, ps_len)
        rsp = STACK_BASE + STACK_SZ - 0x88
        uc.mem_write(rsp, struct.pack("<Q", RET_SENTINEL))
        uc.reg_write(x86.UC_X86_REG_RSP, rsp)
        uc.reg_write(x86.UC_X86_REG_RCX, DATA_BASE)
        uc.reg_write(x86.UC_X86_REG_RDX, len(vs_bytes))
        uc.reg_write(x86.UC_X86_REG_R8,  DATA_BASE + 0x4000)
        uc.reg_write(x86.UC_X86_REG_R9,  len(ps_bytes))

        try:
            uc.emu_start(entry_va, RET_SENTINEL)
            ret = uc.reg_read(x86.UC_X86_REG_RAX) & 0xffffffff
            self.assertEqual(ret, 0xCAFE0092, f"guest_main failed with code {ret}")

            summary = (ctypes.c_uint32 * 12)()
            dll.host_summary(host, summary)
            self.assertEqual(summary[0], 0, "Leaked COM objects")
            self.assertEqual(summary[1], 0, "Runtime errors")
            self.assertEqual(summary[2], 1, "Expected 1 draw")
            self.assertEqual(summary[3], 2, "Expected 2 presents")
            self.assertEqual(summary[4], 1, "Expected 1 resize")
            self.assertEqual(summary[5], 2, "Expected 2 shaders translated")
            self.assertGreater(summary[6], 35, "Expected >35 COM dispatches")
            self.assertEqual(summary[7], 0, "Unhandled COM calls")
            self.assertEqual(summary[8], 0xDEADBEEF, "Map() write word 0 mismatch")
            self.assertEqual(summary[9], 0xCAFEBABE, "Map() write word 1 mismatch")
            self.assertEqual(summary[10], 0x11000000 + 47, "UpdateSubresource CB mismatch")
            # ClearDepthStencilView passed float 0.25f (0x3e800000) via XMM3 and stencil 7 via stack arg 5
            self.assertEqual(summary[11], 0x3e800007, "XMM3 depth / stack stencil mismatch")
        finally:
            dll.host_destroy(host)
            ctypes.windll.kernel32.FreeLibrary.argtypes = [ctypes.c_void_p]
            ctypes.windll.kernel32.FreeLibrary(dll._handle)


if __name__ == "__main__":
    unittest.main()
