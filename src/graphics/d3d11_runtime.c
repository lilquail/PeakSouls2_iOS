#include "d3d11_runtime.h"
#include "ps_mem.h"

#define rt_zero ps_zero
#define rt_copy ps_copy

// Exact Windows GUIDs verified against DarkSoulsII.exe (0x1411d6300, 0x141162068)
const uint8_t PS_IID_IDXGIFactory[16] = {
    0xec,0x66,0x71,0x7b, 0xc7,0x21, 0xae,0x44, 0xb2,0x1a, 0xc9,0xae,0x32,0x1a,0xe3,0x69
};
const uint8_t PS_IID_IDXGIDevice[16] = {
    0xfa,0x77,0xec,0x54, 0x77,0x13, 0xe6,0x44, 0x8c,0x32, 0x88,0xfd,0x5f,0x44,0xc8,0x4c
};
const uint8_t PS_IID_ID3D11Texture2D[16] = {
    0xf2,0xaa,0x15,0x6f, 0x08,0xd2, 0x89,0x4e, 0x9a,0xb4, 0x48,0x95,0x35,0xd3,0x4f,0x9c
};

static int rt_guid_eq(const uint8_t a[16], const uint8_t b[16]) {
    if (!a || !b) return 0;
    for (int i = 0; i < 16; ++i) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static PSD3D11Object *obj_ptr(PSD3D11Runtime *rt, PSHandleId id) {
    if (!rt || id == 0 || id >= PS_D3D11_MAX_OBJECTS) return NULL;
    PSD3D11Object *o = &rt->objects[id];
    return (o->kind != PS_OBJ_FREE && o->refs > 0) ? o : NULL;
}

static PSHandleId obj_alloc(PSD3D11Runtime *rt, PSObjKind kind, PSHandleId parent) {
    PSHandleId id = rt->free_head;
    if (id) {
        rt->free_head = rt->objects[id].u.next_free;
    } else if (rt->next_unused < PS_D3D11_MAX_OBJECTS) {
        id = rt->next_unused++;
    } else {
        rt->stats.allocation_failures++;
        rt->stats.errors++;
        return 0;
    }
    PSD3D11Object *o = &rt->objects[id];
    rt_zero(o, sizeof(*o));
    o->kind = kind;
    o->refs = 1;
    o->parent = parent;
    if (parent) PSD3D11AddRef(rt, parent);
    if (++rt->stats.live_objects > rt->stats.peak_objects)
        rt->stats.peak_objects = rt->stats.live_objects;
    rt->stats.total_created++;
    return id;
}

static PSD3D11SwapChainState *sc_state(PSD3D11Runtime *rt, const PSD3D11Object *o) {
    if (!o || o->kind != PS_OBJ_SWAPCHAIN ||
        o->u.swapchain_idx == 0 || o->u.swapchain_idx > PS_D3D11_MAX_SWAPCHAINS)
        return NULL;
    return &rt->swapchain_pool[o->u.swapchain_idx - 1u];
}

static void recycle_object(PSD3D11Runtime *rt, PSHandleId id) {
    PSD3D11Object *o = &rt->objects[id];
    if (o->kind == PS_OBJ_BLEND_STATE && o->u.blend_idx > 0 && o->u.blend_idx <= PS_D3D11_MAX_BLEND_STATES) {
        rt->blend_used[o->u.blend_idx - 1u] = 0;
    } else if (o->kind == PS_OBJ_SWAPCHAIN && o->u.swapchain_idx > 0 && o->u.swapchain_idx <= PS_D3D11_MAX_SWAPCHAINS) {
        rt->swapchain_used[o->u.swapchain_idx - 1u] = 0;
    }
    o->kind = PS_OBJ_FREE;
    o->parent = 0;
    o->u.next_free = rt->free_head;
    rt->free_head = id;
    rt->stats.live_objects--;
    rt->stats.total_released++;
}

static void bind_slot(PSD3D11Runtime *rt, PSHandleId *slot, PSHandleId next) {
    if (*slot == next) return;
    if (next) PSD3D11AddRef(rt, next);
    if (*slot) PSD3D11Release(rt, *slot);
    *slot = next;
}

static int is_resource_kind(PSObjKind k) {
    return k == PS_OBJ_BUFFER || k == PS_OBJ_TEX1D || k == PS_OBJ_TEX2D || k == PS_OBJ_TEX3D;
}

static uint32_t default_srv_format(uint32_t fmt) {
    if (fmt == PS_FMT_R24G8_TYPELESS) return PS_FMT_R24_UNORM_X8_TYPELESS;
    if (fmt == PS_FMT_R16_TYPELESS)   return PS_FMT_R16_UNORM;
    if (fmt == PS_FMT_R32_TYPELESS)   return PS_FMT_R32_FLOAT;
    if (fmt == PS_FMT_R8G8B8A8_TYPELESS) return PS_FMT_R8G8B8A8_UNORM;
    if (fmt == PS_FMT_BC1_TYPELESS)   return PS_FMT_BC1_UNORM;
    if (fmt == PS_FMT_BC2_TYPELESS)   return PS_FMT_BC2_UNORM;
    if (fmt == PS_FMT_BC3_TYPELESS)   return PS_FMT_BC3_UNORM;
    return fmt;
}

static uint32_t default_dsv_format(uint32_t fmt) {
    if (fmt == PS_FMT_R24G8_TYPELESS) return PS_FMT_D24_UNORM_S8_UINT;
    if (fmt == PS_FMT_R16_TYPELESS)   return PS_FMT_D16_UNORM;
    if (fmt == PS_FMT_R32_TYPELESS)   return PS_FMT_D32_FLOAT;
    return fmt;
}

// ---- Lifecycle ----
void PSD3D11Init(PSD3D11Runtime *rt, const PSD3D11Backend *backend, uint32_t display_w, uint32_t display_h) {
    rt_zero(rt, sizeof(*rt));
    rt_zero(rt->blend_used, sizeof(rt->blend_used));
    rt_zero(rt->swapchain_used, sizeof(rt->swapchain_used));
    rt->next_unused = 1;
    if (backend) rt->backend = *backend;
    rt->display_width  = display_w ? display_w : 1280u;
    rt->display_height = display_h ? display_h : 720u;
    rt->immediate.sample_mask = 0xffffffffu;
    rt->immediate.blend_factor[0] = 1.0f;
    rt->immediate.blend_factor[1] = 1.0f;
    rt->immediate.blend_factor[2] = 1.0f;
    rt->immediate.blend_factor[3] = 1.0f;
}

void PSD3D11Shutdown(PSD3D11Runtime *rt) {
    if (!rt) return;
    if (rt->imm_ctx_id) PSD3D11CtxClearState(rt, rt->imm_ctx_id);
    // Destroy any remaining objects cleanly (e.g. abrupt shutdown)
    for (uint32_t i = 1; i < rt->next_unused; ++i) {
        if (rt->objects[i].kind != PS_OBJ_FREE) {
            PSObjKind k = rt->objects[i].kind;
            if (rt->backend.destroy_object) rt->backend.destroy_object(rt->backend.user, i, k);
            rt_zero(&rt->objects[i], sizeof(rt->objects[i]));
            if (rt->stats.live_objects) rt->stats.live_objects--;
        }
    }
    rt_zero(rt->blend_used, sizeof(rt->blend_used));
    rt_zero(rt->swapchain_used, sizeof(rt->swapchain_used));
    rt->next_unused = 1;
    rt->free_head = 0;
    rt->device_id = 0;
    rt->imm_ctx_id = 0;
    rt->adapter_id = 0;
}

// ---- COM Common ----
uint32_t PSD3D11AddRef(PSD3D11Runtime *rt, PSHandleId id) {
    PSD3D11Object *o = obj_ptr(rt, id);
    if (!o) { if (rt) { rt->stats.invalid_addrefs++; rt->stats.errors++; } return 0; }
    return ++o->refs;
}

uint32_t PSD3D11Release(PSD3D11Runtime *rt, PSHandleId id) {
    PSD3D11Object *o = obj_ptr(rt, id);
    if (!o) { if (rt) { rt->stats.invalid_releases++; rt->stats.errors++; } return 0; }
    if (--o->refs > 0) return o->refs;

    PSObjKind kind = o->kind;
    PSHandleId parent = o->parent;

    if (kind == PS_OBJ_CONTEXT && id == rt->imm_ctx_id) {
        PSD3D11CtxClearState(rt, id);
        rt->imm_ctx_id = 0;
    } else if (kind == PS_OBJ_SWAPCHAIN) {
        PSHandleId bbs[PS_D3D11_MAX_BACKBUF];
        PSD3D11SwapChainState *scs = sc_state(rt, o);
        uint32_t n = scs ? scs->desc.BufferCount : 0u;
        if (n > PS_D3D11_MAX_BACKBUF) n = PS_D3D11_MAX_BACKBUF;
        for (uint32_t i = 0; i < n; ++i) bbs[i] = scs->backbuffers[i];
        recycle_object(rt, id);
        for (uint32_t i = 0; i < n; ++i) {
            if (bbs[i]) PSD3D11Release(rt, bbs[i]);
        }
        if (parent) PSD3D11Release(rt, parent);
        return 0;
    } else if (kind == PS_OBJ_DEVICE && id == rt->device_id) {
        rt->device_id = 0;
    } else if (kind == PS_OBJ_ADAPTER && id == rt->adapter_id) {
        rt->adapter_id = 0;
    }

    if (rt->backend.destroy_object) {
        rt->backend.destroy_object(rt->backend.user, id, kind);
    }
    recycle_object(rt, id);

    if (parent) PSD3D11Release(rt, parent);
    return 0;
}

uint32_t PSD3D11QueryInterface(PSD3D11Runtime *rt, PSHandleId id, const uint8_t iid[16], PSHandleId *out_id) {
    PSD3D11Object *o = obj_ptr(rt, id);
    if (!o || !iid || !out_id) return PS_E_INVALIDARG;
    *out_id = 0;
    if (o->kind == PS_OBJ_DEVICE && rt_guid_eq(iid, PS_IID_IDXGIDevice)) {
        PSHandleId d = obj_alloc(rt, PS_OBJ_DXGI_DEVICE, id);
        if (!d) return PS_E_OUTOFMEMORY;
        *out_id = d;
        return PS_S_OK;
    }
    if (o->kind == PS_OBJ_TEX2D && rt_guid_eq(iid, PS_IID_ID3D11Texture2D)) {
        PSD3D11AddRef(rt, id);
        *out_id = id;
        return PS_S_OK;
    }
    if (o->kind == PS_OBJ_FACTORY && rt_guid_eq(iid, PS_IID_IDXGIFactory)) {
        PSD3D11AddRef(rt, id);
        *out_id = id;
        return PS_S_OK;
    }
    return PS_E_NOINTERFACE;
}

const PSD3D11Object *PSD3D11GetObject(const PSD3D11Runtime *rt, PSHandleId id) {
    if (!rt || id == 0 || id >= PS_D3D11_MAX_OBJECTS) return NULL;
    return (rt->objects[id].kind != PS_OBJ_FREE && rt->objects[id].refs > 0) ? &rt->objects[id] : NULL;
}

// ---- DXGI 1.0 ----
uint32_t PSDxgiCreateFactory(PSD3D11Runtime *rt, const uint8_t iid[16], PSHandleId *out_factory) {
    if (!rt || !iid || !out_factory) return PS_E_INVALIDARG;
    *out_factory = 0;
    if (!rt_guid_eq(iid, PS_IID_IDXGIFactory)) return PS_E_NOINTERFACE;
    PSHandleId id = obj_alloc(rt, PS_OBJ_FACTORY, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    *out_factory = id;
    return PS_S_OK;
}

uint32_t PSDxgiEnumAdapters(PSD3D11Runtime *rt, PSHandleId factory, uint32_t index, PSHandleId *out_adapter) {
    PSD3D11Object *f = obj_ptr(rt, factory);
    if (!f || f->kind != PS_OBJ_FACTORY || !out_adapter) return PS_E_INVALIDARG;
    *out_adapter = 0;
    if (index > 0) return PS_DXGI_ERR_NOT_FOUND;
    PSHandleId id = obj_alloc(rt, PS_OBJ_ADAPTER, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    if (!rt->adapter_id) rt->adapter_id = id;
    *out_adapter = id;
    return PS_S_OK;
}

uint32_t PSDxgiEnumOutputs(PSD3D11Runtime *rt, PSHandleId adapter, uint32_t index, PSHandleId *out_output) {
    PSD3D11Object *a = obj_ptr(rt, adapter);
    if (!a || a->kind != PS_OBJ_ADAPTER || !out_output) return PS_E_INVALIDARG;
    *out_output = 0;
    if (index > 0) return PS_DXGI_ERR_NOT_FOUND;
    PSHandleId id = obj_alloc(rt, PS_OBJ_OUTPUT, adapter);
    if (!id) return PS_E_OUTOFMEMORY;
    *out_output = id;
    return PS_S_OK;
}

uint32_t PSDxgiGetDisplayModeList(PSD3D11Runtime *rt, PSHandleId output, uint32_t format, uint32_t flags,
                                  uint32_t *num_modes, PSDxgiModeDesc *modes) {
    (void)flags;
    PSD3D11Object *o = obj_ptr(rt, output);
    if (!o || o->kind != PS_OBJ_OUTPUT || !num_modes) return PS_E_INVALIDARG;
    static const uint32_t dims[3][2] = { {800, 450}, {1280, 720}, {1920, 1080} };
    uint32_t count = rt->fixed_display ? 1u : 3u;
    if (!modes) {
        *num_modes = count;
        return PS_S_OK;
    }
    uint32_t cap = *num_modes;
    uint32_t n = (cap < count) ? cap : count;
    for (uint32_t i = 0; i < n; ++i) {
        modes[i].Width = rt->fixed_display ? rt->display_width : dims[i][0];
        modes[i].Height = rt->fixed_display ? rt->display_height : dims[i][1];
        modes[i].RefreshNum = 60;
        modes[i].RefreshDen = 1;
        modes[i].Format = format;
        modes[i].ScanlineOrdering = 1; // PROGRESSIVE
        modes[i].Scaling = 0;
    }
    *num_modes = n;
    return PS_S_OK;
}

static uint32_t create_swapchain_backbuffers(PSD3D11Runtime *rt, PSHandleId dev_parent, PSD3D11SwapChainState *scs) {
    uint32_t n = scs->desc.BufferCount;
    if (n == 0 || n > PS_D3D11_MAX_BACKBUF) return PS_E_INVALIDARG;
    PSD3D11Tex2DDesc td;
    rt_zero(&td, sizeof(td));
    td.Width = scs->desc.Width ? scs->desc.Width : rt->display_width;
    td.Height = scs->desc.Height ? scs->desc.Height : rt->display_height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = scs->desc.Format ? scs->desc.Format : PS_FMT_R8G8B8A8_UNORM;
    td.SampleCount = 1;
    td.Usage = PS_D3D_USAGE_DEFAULT;
    td.BindFlags = PS_D3D_BIND_RTV | PS_D3D_BIND_SRV;
    for (uint32_t i = 0; i < n; ++i) {
        PSHandleId bb = 0;
        uint32_t hr = PSD3D11CreateTexture2D(rt, dev_parent, &td, NULL, &bb);
        if (hr != PS_S_OK) {
            for (uint32_t j = 0; j < i; ++j) {
                PSD3D11Release(rt, scs->backbuffers[j]);
                scs->backbuffers[j] = 0;
            }
            return hr;
        }
        scs->backbuffers[i] = bb;
    }
    return PS_S_OK;
}

uint32_t PSDxgiCreateSwapChain(PSD3D11Runtime *rt, PSHandleId factory, PSHandleId device,
                               const PSDxgiSwapChainDesc *desc, PSHandleId *out_sc) {
    PSD3D11Object *f = obj_ptr(rt, factory);
    PSD3D11Object *d = obj_ptr(rt, device);
    if (d && d->kind == PS_OBJ_DXGI_DEVICE && d->parent) {
        device = d->parent;
        d = obj_ptr(rt, device);
    }
    if (!f || f->kind != PS_OBJ_FACTORY || !d || d->kind != PS_OBJ_DEVICE || !desc || !out_sc)
        return PS_E_INVALIDARG;
    *out_sc = 0;
    uint32_t count = desc->BufferCount ? desc->BufferCount : 2u;
    if (count > PS_D3D11_MAX_BACKBUF) return PS_E_INVALIDARG;

    uint16_t slot = 0;
    for (uint16_t i = 0; i < PS_D3D11_MAX_SWAPCHAINS; ++i) {
        if (!rt->swapchain_used[i]) { slot = (uint16_t)(i + 1u); break; }
    }
    if (!slot) return PS_E_OUTOFMEMORY;

    PSHandleId id = obj_alloc(rt, PS_OBJ_SWAPCHAIN, device);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->swapchain_used[slot - 1u] = 1;
    PSD3D11SwapChainState *scs = &rt->swapchain_pool[slot - 1u];
    rt_zero(scs, sizeof(*scs));
    rt->objects[id].u.swapchain_idx = slot;
    scs->desc = *desc;
    scs->desc.BufferCount = count;

    uint32_t hr = create_swapchain_backbuffers(rt, device, scs);
    if (hr != PS_S_OK) {
        PSD3D11Release(rt, id);
        return hr;
    }
    *out_sc = id;
    return PS_S_OK;
}

uint32_t PSDxgiSwapChainGetBuffer(PSD3D11Runtime *rt, PSHandleId sc_id, uint32_t index,
                                  const uint8_t iid[16], PSHandleId *out_tex) {
    PSD3D11SwapChainState *scs = sc_state(rt, obj_ptr(rt, sc_id));
    if (!scs || !iid || !out_tex) return PS_E_INVALIDARG;
    *out_tex = 0;
    if (!rt_guid_eq(iid, PS_IID_ID3D11Texture2D)) return PS_E_NOINTERFACE;
    if (index >= scs->desc.BufferCount) return PS_DXGI_ERR_INVALID_CALL;
    PSHandleId bb = scs->backbuffers[index];
    if (!bb) return PS_E_FAIL;
    PSD3D11AddRef(rt, bb);
    *out_tex = bb;
    return PS_S_OK;
}

uint32_t PSDxgiSwapChainPresent(PSD3D11Runtime *rt, PSHandleId sc_id, uint32_t sync_interval, uint32_t flags) {
    PSD3D11SwapChainState *scs = sc_state(rt, obj_ptr(rt, sc_id));
    if (!scs) return PS_E_INVALIDARG;
    // D3D11 DXGI_SWAP_EFFECT_DISCARD / SEQUENTIAL always renders to GetBuffer(0).
    PSHandleId bb = scs->backbuffers[0];
    if (rt->backend.present) {
        if (!rt->backend.present(rt->backend.user, sc_id, bb, sync_interval, flags))
            return PS_E_FAIL;
    }
    rt->stats.presents++;
    return PS_S_OK;
}

uint32_t PSDxgiSwapChainResizeBuffers(PSD3D11Runtime *rt, PSHandleId sc_id, uint32_t buffer_count,
                                      uint32_t width, uint32_t height, uint32_t format, uint32_t flags) {
    PSD3D11Object *sc = obj_ptr(rt, sc_id);
    PSD3D11SwapChainState *scs = sc_state(rt, sc);
    if (!scs) return PS_E_INVALIDARG;
    uint32_t old_n = scs->desc.BufferCount;
    // D3D11 requires all application references (including RTVs) to back buffers be released first!
    for (uint32_t i = 0; i < old_n; ++i) {
        PSHandleId bb = scs->backbuffers[i];
        if (bb && rt->objects[bb].refs > 1) return PS_DXGI_ERR_INVALID_CALL;
    }
    for (uint32_t i = 0; i < old_n; ++i) {
        if (scs->backbuffers[i]) {
            PSD3D11Release(rt, scs->backbuffers[i]);
            scs->backbuffers[i] = 0;
        }
    }
    if (buffer_count) scs->desc.BufferCount = buffer_count;
    if (width)        scs->desc.Width = width;
    if (height)       scs->desc.Height = height;
    if (format)       scs->desc.Format = format;
    scs->desc.Flags = flags;
    uint32_t hr = create_swapchain_backbuffers(rt, sc->parent, scs);
    if (hr == PS_S_OK) rt->stats.resizes++;
    return hr;
}

const PSDxgiSwapChainDesc *PSD3D11GetSwapChainDesc(const PSD3D11Runtime *rt, PSHandleId id) {
    const PSD3D11Object *o = PSD3D11GetObject(rt, id);
    if (!o || o->kind != PS_OBJ_SWAPCHAIN ||
        o->u.swapchain_idx == 0 || o->u.swapchain_idx > PS_D3D11_MAX_SWAPCHAINS)
        return NULL;
    return &rt->swapchain_pool[o->u.swapchain_idx - 1u].desc;
}

uint32_t PSDxgiDeviceGetAdapter(PSD3D11Runtime *rt, PSHandleId dxgi_dev, PSHandleId *out_adapter) {
    PSD3D11Object *d = obj_ptr(rt, dxgi_dev);
    if (!d || d->kind != PS_OBJ_DXGI_DEVICE || !out_adapter) return PS_E_INVALIDARG;
    *out_adapter = 0;
    if (rt->adapter_id && obj_ptr(rt, rt->adapter_id)) {
        PSD3D11AddRef(rt, rt->adapter_id);
        *out_adapter = rt->adapter_id;
        return PS_S_OK;
    }
    PSHandleId a = obj_alloc(rt, PS_OBJ_ADAPTER, 0);
    if (!a) return PS_E_OUTOFMEMORY;
    rt->adapter_id = a;
    *out_adapter = a;
    return PS_S_OK;
}

// ---- D3D11.0 Device ----
uint32_t PSD3D11CreateDevice(PSD3D11Runtime *rt, PSHandleId adapter, uint32_t flags,
                             uint32_t *out_feature_level, PSHandleId *out_dev, PSHandleId *out_ctx) {
    if (!rt) return PS_E_INVALIDARG;
    if (adapter && !obj_ptr(rt, adapter)) return PS_E_INVALIDARG;
    PSHandleId dev = obj_alloc(rt, PS_OBJ_DEVICE, 0);
    if (!dev) return PS_E_OUTOFMEMORY;
    PSHandleId ctx = obj_alloc(rt, PS_OBJ_CONTEXT, dev);
    if (!ctx) { PSD3D11Release(rt, dev); return PS_E_OUTOFMEMORY; }
    rt->device_id = dev;
    rt->imm_ctx_id = ctx;
    rt->feature_level = 0xb000u; // D3D_FEATURE_LEVEL_11_0
    rt->creation_flags = flags;
    if (out_feature_level) *out_feature_level = rt->feature_level;
    if (out_dev) *out_dev = dev; else PSD3D11Release(rt, dev);
    if (out_ctx) *out_ctx = ctx; else PSD3D11Release(rt, ctx);
    return PS_S_OK;
}

uint32_t PSD3D11CreateBuffer(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11BufferDesc *desc,
                             const PSD3D11SubresourceData *init, PSHandleId *out_buf) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !desc->ByteWidth || !out_buf) return PS_E_INVALIDARG;
    if ((desc->BindFlags & PS_D3D_BIND_CB) && (desc->ByteWidth & 15u)) return PS_E_INVALIDARG;
    if (desc->Usage == PS_D3D_USAGE_IMMUTABLE && (!init || !init->pSysMem)) return PS_E_INVALIDARG;
    *out_buf = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_BUFFER, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.buf = *desc;
    if (rt->backend.create_buffer && !rt->backend.create_buffer(rt->backend.user, id, desc, init)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    rt->stats.buffers_created++;
    *out_buf = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateTexture1D(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11Tex1DDesc *desc,
                                const PSD3D11SubresourceData *init, PSHandleId *out_tex) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !desc->Width || !desc->ArraySize || !out_tex)
        return PS_E_INVALIDARG;
    *out_tex = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_TEX1D, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.tex1d = *desc;
    if (rt->backend.create_tex1d && !rt->backend.create_tex1d(rt->backend.user, id, desc, init)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    rt->stats.tex1d_created++;
    *out_tex = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateTexture2D(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11Tex2DDesc *desc,
                                const PSD3D11SubresourceData *init, PSHandleId *out_tex) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !desc->Width || !desc->Height || !desc->ArraySize || !out_tex)
        return PS_E_INVALIDARG;
    if ((desc->MiscFlags & PS_D3D_MISC_CUBE) && (desc->ArraySize < 6 || (desc->ArraySize % 6u) != 0))
        return PS_E_INVALIDARG;
    *out_tex = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_TEX2D, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.tex2d = *desc;
    if (rt->backend.create_tex2d && !rt->backend.create_tex2d(rt->backend.user, id, desc, init)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    rt->stats.tex2d_created++;
    *out_tex = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateTexture3D(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11Tex3DDesc *desc,
                                const PSD3D11SubresourceData *init, PSHandleId *out_tex) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !desc->Width || !desc->Height || !desc->Depth || !out_tex)
        return PS_E_INVALIDARG;
    *out_tex = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_TEX3D, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.tex3d = *desc;
    if (rt->backend.create_tex3d && !rt->backend.create_tex3d(rt->backend.user, id, desc, init)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    *out_tex = id;
    return PS_S_OK;
}

static uint32_t create_view_common(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId res,
                                   PSObjKind kind, uint32_t req_bind,
                                   const PSD3D11ViewDesc *desc, PSHandleId *out_view) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    PSD3D11Object *r = obj_ptr(rt, res);
    if (!d || d->kind != PS_OBJ_DEVICE || !r || !is_resource_kind(r->kind) || !out_view)
        return PS_E_INVALIDARG;
    uint32_t bind = (r->kind == PS_OBJ_BUFFER) ? r->u.buf.BindFlags :
                    (r->kind == PS_OBJ_TEX1D)  ? r->u.tex1d.BindFlags :
                    (r->kind == PS_OBJ_TEX2D)  ? r->u.tex2d.BindFlags : r->u.tex3d.BindFlags;
    if (!(bind & req_bind)) return PS_E_INVALIDARG;

    PSD3D11ViewDesc vd;
    if (desc) {
        vd = *desc;
    } else {
        rt_zero(&vd, sizeof(vd));
        uint32_t base_fmt = (r->kind == PS_OBJ_TEX1D) ? r->u.tex1d.Format :
                            (r->kind == PS_OBJ_TEX2D) ? r->u.tex2d.Format :
                            (r->kind == PS_OBJ_TEX3D) ? r->u.tex3d.Format : PS_FMT_UNKNOWN;
        vd.Format = (kind == PS_OBJ_DSV) ? default_dsv_format(base_fmt) : default_srv_format(base_fmt);
        if (r->kind == PS_OBJ_TEX1D) {
            vd.ViewDimension = (r->u.tex1d.ArraySize > 1) ? 3u : 2u; // 1DARRAY : 1D
            vd.MipCount = (kind == PS_OBJ_SRV) ? r->u.tex1d.MipLevels : 1u;
            vd.SliceCount = r->u.tex1d.ArraySize;
        } else if (r->kind == PS_OBJ_TEX2D) {
            if (kind == PS_OBJ_SRV && (r->u.tex2d.MiscFlags & PS_D3D_MISC_CUBE)) vd.ViewDimension = 9u; // TEXTURECUBE
            else vd.ViewDimension = (r->u.tex2d.ArraySize > 1) ? 5u : 4u; // 2DARRAY : 2D
            vd.MipCount = (kind == PS_OBJ_SRV) ? r->u.tex2d.MipLevels : 1u;
            vd.SliceCount = r->u.tex2d.ArraySize;
        } else if (r->kind == PS_OBJ_TEX3D) {
            vd.ViewDimension = 8u; // TEXTURE3D
            vd.MipCount = (kind == PS_OBJ_SRV) ? r->u.tex3d.MipLevels : 1u;
            vd.SliceCount = r->u.tex3d.Depth;
        }
    }

    *out_view = 0;
    PSHandleId id = obj_alloc(rt, kind, res);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.view = vd;
    if (rt->backend.create_view && !rt->backend.create_view(rt->backend.user, id, kind, res, &vd)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    *out_view = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateSRV(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId res,
                          const PSD3D11ViewDesc *desc, PSHandleId *out_view) {
    return create_view_common(rt, dev, res, PS_OBJ_SRV, PS_D3D_BIND_SRV, desc, out_view);
}

uint32_t PSD3D11CreateRTV(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId res,
                          const PSD3D11ViewDesc *desc, PSHandleId *out_view) {
    return create_view_common(rt, dev, res, PS_OBJ_RTV, PS_D3D_BIND_RTV, desc, out_view);
}

uint32_t PSD3D11CreateDSV(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId res,
                          const PSD3D11ViewDesc *desc, PSHandleId *out_view) {
    return create_view_common(rt, dev, res, PS_OBJ_DSV, PS_D3D_BIND_DSV, desc, out_view);
}

static uint32_t create_shader_common(PSD3D11Runtime *rt, PSHandleId dev, PSObjKind kind,
                                     const void *dxbc, size_t len, PSHandleId *out_sh) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !dxbc || len < 32 || !out_sh) return PS_E_INVALIDARG;
    *out_sh = 0;

    uint8_t stage = (kind == PS_OBJ_VS) ? PS_DXBC_VERTEX : PS_DXBC_PIXEL;
    uint64_t h1 = 0, h2 = 0;
    PSDxbcHash128(dxbc, len, stage, &h1, &h2);
    if (rt->backend.reuse_shader &&
        rt->backend.reuse_shader(rt->backend.user, 0, kind, h1, h2) > 0) {
        PSHandleId id = obj_alloc(rt, kind, 0);
        if (!id) return PS_E_OUTOFMEMORY;
        if (!rt->backend.reuse_shader(rt->backend.user, id, kind, h1, h2)) {
            PSD3D11Release(rt, id);
            return PS_E_FAIL;
        }
        rt->stats.shaders_created++;
        *out_sh = id;
        return PS_S_OK;
    }

    char entry[24];
    PSDxbcFormatEntry(stage, h1, entry);
    size_t msl_len = 0;
    PSDxbcShaderInfo info;
    int rc = PSDxbcToMsl(dxbc, len, entry, rt->msl_scratch, sizeof(rt->msl_scratch),
                         &msl_len, &info, rt->last_error, sizeof(rt->last_error));
    if (rc != 0 || (kind == PS_OBJ_VS && info.stage != PS_DXBC_VERTEX) ||
        (kind == PS_OBJ_PS && info.stage != PS_DXBC_PIXEL)) {
        rt->stats.shader_errors++;
        rt->stats.errors++;
        return PS_E_INVALIDARG;
    }

    PSHandleId id = obj_alloc(rt, kind, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    if (rt->backend.create_shader &&
        !rt->backend.create_shader(rt->backend.user, id, kind, dxbc, len, rt->msl_scratch, msl_len, &info)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    rt->stats.shaders_created++;
    *out_sh = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateVertexShader(PSD3D11Runtime *rt, PSHandleId dev, const void *dxbc, size_t len, PSHandleId *out_vs) {
    return create_shader_common(rt, dev, PS_OBJ_VS, dxbc, len, out_vs);
}

uint32_t PSD3D11CreatePixelShader(PSD3D11Runtime *rt, PSHandleId dev, const void *dxbc, size_t len, PSHandleId *out_ps) {
    return create_shader_common(rt, dev, PS_OBJ_PS, dxbc, len, out_ps);
}

uint32_t PSD3D11CreateInputLayout(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11InputLayoutDesc *desc, PSHandleId *out_layout) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || desc->Count > 16 || !out_layout) return PS_E_INVALIDARG;
    *out_layout = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_INPUT_LAYOUT, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    if (rt->backend.create_input_layout && !rt->backend.create_input_layout(rt->backend.user, id, desc)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    *out_layout = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateBlendState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11BlendDesc *desc, PSHandleId *out) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !out) return PS_E_INVALIDARG;
    *out = 0;
    uint16_t slot = 0;
    for (uint16_t i = 0; i < PS_D3D11_MAX_BLEND_STATES; ++i) {
        if (!rt->blend_used[i]) { slot = (uint16_t)(i + 1u); break; }
    }
    if (!slot) {
        rt->stats.allocation_failures++;
        rt->stats.errors++;
        return PS_E_OUTOFMEMORY;
    }
    PSHandleId id = obj_alloc(rt, PS_OBJ_BLEND_STATE, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->blend_used[slot - 1u] = 1;
    rt->blend_pool[slot - 1u] = *desc;
    rt->objects[id].u.blend_idx = slot;
    if (rt->backend.create_blend_state && !rt->backend.create_blend_state(rt->backend.user, id, desc)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    *out = id;
    return PS_S_OK;
}

const PSD3D11BlendDesc *PSD3D11GetBlendDesc(const PSD3D11Runtime *rt, PSHandleId id) {
    const PSD3D11Object *o = PSD3D11GetObject(rt, id);
    if (!o || o->kind != PS_OBJ_BLEND_STATE || o->u.blend_idx == 0 || o->u.blend_idx > PS_D3D11_MAX_BLEND_STATES)
        return NULL;
    return &rt->blend_pool[o->u.blend_idx - 1u];
}

const PSD3D11DepthStencilDesc *PSD3D11GetDSDesc(const PSD3D11Runtime *rt, PSHandleId id) {
    const PSD3D11Object *o = PSD3D11GetObject(rt, id);
    return (o && o->kind == PS_OBJ_DS_STATE) ? &o->u.ds : NULL;
}

uint32_t PSD3D11GetDSVFlags(const PSD3D11Runtime *rt, PSHandleId dsv_id) {
    const PSD3D11Object *o = PSD3D11GetObject(rt, dsv_id);
    return (o && o->kind == PS_OBJ_DSV) ? (o->u.view.Flags & 3u) : 0u;
}

void PSD3D11RecordError(PSD3D11Runtime *rt) {
    if (rt) rt->stats.errors++;
}

uint32_t PSD3D11QueryDataSize(uint32_t type) {
    switch (type) {
        case 0: return 4;  // EVENT
        case 1: return 8;  // OCCLUSION
        case 2: return 8;  // TIMESTAMP
        case 3: return 16; // TIMESTAMP_DISJOINT
        default: return 0;
    }
}

uint32_t PSD3D11CtxBeginQuery(PSD3D11Runtime *rt, PSHandleId id) {
    PSD3D11Object *q = obj_ptr(rt, id);
    if (!q || q->kind != PS_OBJ_QUERY) return PS_E_INVALIDARG;
    q->u.query.ready = 0;
    if (rt->backend.begin_query)
        rt->backend.begin_query(rt->backend.user, id, q->u.query.query_type);
    return PS_S_OK;
}

uint32_t PSD3D11CtxEndQuery(PSD3D11Runtime *rt, PSHandleId id, uint64_t timestamp_ns) {
    PSD3D11Object *q = obj_ptr(rt, id);
    if (!q || q->kind != PS_OBJ_QUERY) return PS_E_INVALIDARG;
    uint32_t type = q->u.query.query_type;
    if (type == 1 && rt->backend.end_query) {
        rt->backend.end_query(rt->backend.user, id, type);
        q->u.query.ready = 0;
    } else {
        if (type == 2) {
            q->u.query.value = timestamp_ns;
        } else {
            // Disjoint reports a stable 1 GHz clock. EVENT returns TRUE.
            q->u.query.value = type == 3 ? 1000000000ULL :
                               type == 1 ? PS_D3D11_VISIBLE_SAMPLES : 1;
        }
        q->u.query.ready = 1;
    }
    rt->stats.queries_ended++;
    if (type == 1) rt->stats.occlusion_ended++;
    return PS_S_OK;
}

uint32_t PSD3D11CtxGetQueryData(PSD3D11Runtime *rt, PSHandleId id, uint32_t flags,
                                uint64_t out_result[2], uint32_t *out_size) {
    PSD3D11Object *q = obj_ptr(rt, id);
    if (!q || q->kind != PS_OBJ_QUERY) return PS_E_INVALIDARG;
    uint32_t type = q->u.query.query_type;
    uint32_t sz = PSD3D11QueryDataSize(type);
    if (out_size) *out_size = sz;
    if (type == 1 && rt->backend.get_query_data) {
        uint64_t val = 0;
        if (!rt->backend.get_query_data(rt->backend.user, id, type, flags, &val))
            return PS_S_FALSE;
        if (out_result) {
            out_result[0] = val;
            out_result[1] = 0;
            rt->stats.queries_read++;
        }
        return PS_S_OK;
    }
    if (!q->u.query.ready) return PS_S_FALSE;
    if (out_result) {
        out_result[0] = q->u.query.value;
        out_result[1] = 0;
        rt->stats.queries_read++;
    }
    return PS_S_OK;
}

uint32_t PSD3D11CreateDepthStencilState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11DepthStencilDesc *desc, PSHandleId *out) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !out) return PS_E_INVALIDARG;
    *out = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_DS_STATE, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.ds = *desc;
    if (rt->backend.create_ds_state && !rt->backend.create_ds_state(rt->backend.user, id, desc)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    *out = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateRasterizerState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11RasterizerDesc *desc, PSHandleId *out) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !out) return PS_E_INVALIDARG;
    *out = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_RS_STATE, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.rs = *desc;
    if (rt->backend.create_rs_state && !rt->backend.create_rs_state(rt->backend.user, id, desc)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    *out = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateSamplerState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11SamplerDesc *desc, PSHandleId *out) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !desc || !out) return PS_E_INVALIDARG;
    *out = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_SAMPLER, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.sampler = *desc;
    if (rt->backend.create_sampler && !rt->backend.create_sampler(rt->backend.user, id, desc)) {
        PSD3D11Release(rt, id);
        return PS_E_FAIL;
    }
    *out = id;
    return PS_S_OK;
}

uint32_t PSD3D11CreateQuery(PSD3D11Runtime *rt, PSHandleId dev, uint32_t query_type, PSHandleId *out_query) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !out_query) return PS_E_INVALIDARG;
    *out_query = 0;
    PSHandleId id = obj_alloc(rt, PS_OBJ_QUERY, 0);
    if (!id) return PS_E_OUTOFMEMORY;
    rt->objects[id].u.query.query_type = query_type;
    rt->stats.queries_created++;
    *out_query = id;
    return PS_S_OK;
}

uint32_t PSD3D11CheckFormatSupport(PSD3D11Runtime *rt, PSHandleId dev, uint32_t format, uint32_t *out_support) {
    PSD3D11Object *d = obj_ptr(rt, dev);
    if (!d || d->kind != PS_OBJ_DEVICE || !out_support) return PS_E_INVALIDARG;
    // D3D11_FORMAT_SUPPORT bits. Resource formats and typed views have
    // different capabilities. No multisampling or automatic mip generation.
    enum {
        VB=0x2, IB=0x4, TEX1=0x10, TEX2=0x20, TEX3=0x40, CUBE=0x80,
        LOAD=0x100, SAMPLE=0x200, COMPARE=0x400, MIP=0x1000,
        TARGET=0x4000, BLEND=0x8000, DEPTH=0x10000, DISPLAY=0x80000,
        IMAGE=TEX2|CUBE|MIP, COLOR=IMAGE|TEX1|TEX3|LOAD|SAMPLE,
        RENDER=COLOR|TARGET|BLEND
    };
    uint32_t bits = 0;
    switch (format) {
        case PS_FMT_R8G8B8A8_UNORM:
        case PS_FMT_B8G8R8A8_UNORM:
            bits = RENDER | VB | DISPLAY; break;
        case PS_FMT_R8G8B8A8_UNORM_SRGB:
        case PS_FMT_B8G8R8A8_UNORM_SRGB:
        case PS_FMT_R10G10B10A2_UNORM:
        case PS_FMT_R11G11B10_FLOAT:
        case PS_FMT_R8_UNORM:
        case PS_FMT_R16_FLOAT:
            bits = RENDER; break;
        case PS_FMT_R16G16_FLOAT:
        case PS_FMT_R16G16_UNORM:
        case PS_FMT_R16G16B16A16_UNORM:
        case PS_FMT_R16G16B16A16_FLOAT:
            bits = RENDER | VB; break;
        case PS_FMT_R32G32B32A32_FLOAT:
            bits = COLOR | TARGET | VB; break;
        case PS_FMT_R16_UNORM:
            bits = RENDER | COMPARE; break;
        case PS_FMT_R32_FLOAT:
            bits = COLOR | TARGET | VB | COMPARE; break;
        case PS_FMT_R24_UNORM_X8_TYPELESS:
            bits = IMAGE | LOAD | SAMPLE | COMPARE; break;
        case PS_FMT_D16_UNORM:
        case PS_FMT_D24_UNORM_S8_UINT:
        case PS_FMT_D32_FLOAT:
            bits = IMAGE | DEPTH; break;
        case PS_FMT_R16_TYPELESS:
        case PS_FMT_R24G8_TYPELESS:
        case PS_FMT_R32_TYPELESS:
            bits = IMAGE; break;
        case PS_FMT_R8G8B8A8_TYPELESS:
            bits = IMAGE | TEX1 | TEX3; break;
        case PS_FMT_BC1_TYPELESS:
        case PS_FMT_BC2_TYPELESS:
        case PS_FMT_BC3_TYPELESS:
            bits = IMAGE; break;
        case PS_FMT_BC1_UNORM_SRGB:
        case PS_FMT_BC2_UNORM_SRGB:
        case PS_FMT_BC3_UNORM_SRGB:
        case PS_FMT_BC1_UNORM:
        case PS_FMT_BC2_UNORM:
        case PS_FMT_BC3_UNORM:
        case PS_FMT_A8_UNORM:
            bits = IMAGE | LOAD | SAMPLE; break;
        case PS_FMT_R16_UINT:
            bits = IB; break;
        case PS_FMT_R32_UINT:
            bits = VB | IB; break;
        case PS_FMT_R32G32B32_FLOAT:
        case PS_FMT_R32G32_FLOAT:
        case PS_FMT_R16G16B16A16_SNORM:
        case PS_FMT_R16G16B16A16_SINT:
        case PS_FMT_R16G16_SINT:
        case PS_FMT_R8G8B8A8_UINT:
        case PS_FMT_R8G8B8A8_SNORM:
        case PS_FMT_R32G32B32A32_UINT:
        case PS_FMT_R16G16B16A16_UINT:
        case PS_FMT_R32G32_UINT:
        case PS_FMT_R8G8B8A8_SINT:
        case PS_FMT_R16G16_UINT:
        case PS_FMT_R16G16_SNORM:
            bits = VB; break;
        default: break;
    }
    *out_support = bits;
    return PS_S_OK;
}

// ---- D3D11.0 DeviceContext ----
static inline int valid_ctx(PSD3D11Runtime *rt, PSHandleId ctx) {
    if (__builtin_expect(rt && ctx && ctx == rt->imm_ctx_id, 1)) return 1;
    PSD3D11Object *c = obj_ptr(rt, ctx);
    return c && c->kind == PS_OBJ_CONTEXT;
}

void PSD3D11CtxVSSetShader(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId vs) {
    if (!valid_ctx(rt, ctx)) return;
    bind_slot(rt, &rt->immediate.vs, vs);
}

void PSD3D11CtxPSSetShader(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId ps) {
    if (!valid_ctx(rt, ctx)) return;
    bind_slot(rt, &rt->immediate.ps, ps);
}

static void set_slots(PSD3D11Runtime *rt, PSHandleId *dst, uint32_t max_n,
                      uint32_t start, uint32_t count, const PSHandleId *src) {
    if (start >= max_n) return;
    if (count > max_n - start) count = max_n - start;
    for (uint32_t i = 0; i < count; ++i) {
        bind_slot(rt, &dst[start + i], src ? src[i] : 0u);
    }
}

void PSD3D11CtxVSSetConstantBuffers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *cbs) {
    if (!valid_ctx(rt, ctx)) return;
    set_slots(rt, rt->immediate.vs_cb, PS_D3D11_MAX_CB, start, count, cbs);
}
void PSD3D11CtxPSSetConstantBuffers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *cbs) {
    if (!valid_ctx(rt, ctx)) return;
    set_slots(rt, rt->immediate.ps_cb, PS_D3D11_MAX_CB, start, count, cbs);
}
// A cube face is an array slice. A 3D mip is one subresource, regardless of W range.
static int ranges_overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
    // A default/UINT_MAX count includes the rest of the resource.
    return a <= b ? (!an || b - a < an) : (!bn || a - b < bn);
}

static int conflicts_with_output(const PSD3D11Object *srv, const PSD3D11Object *out) {
    if (!out || out->parent != srv->parent) return 0;
    const PSD3D11ViewDesc *s = &srv->u.view, *o = &out->u.view;
    if (out->kind == PS_OBJ_DSV) {
        uint32_t read_only = s->Format == PS_FMT_X24_TYPELESS_G8_UINT
            ? PS_D3D_DSV_READ_ONLY_STENCIL : PS_D3D_DSV_READ_ONLY_DEPTH;
        if (o->Flags & read_only) return 0;
    }
    if (s->ViewDimension == 1 || s->ViewDimension == 11) return 1; // buffers
    if (!ranges_overlap(s->FirstMip, s->MipCount, o->FirstMip, 1)) return 0;
    uint32_t first = 0, count = 1;
    switch (s->ViewDimension) {
        case 3: case 5: first = s->FirstSlice; count = s->SliceCount; break;
        case 9: count = 6; break;
        case 10: first = s->FirstSlice; count = s->SliceCount > UINT32_MAX/6 ? 0 : 6*s->SliceCount; break;
        default: break;
    }
    if (o->ViewDimension == 3 || o->ViewDimension == 5)
        return ranges_overlap(first, count, o->FirstSlice, o->SliceCount);
    return first == 0;
}

static int srv_conflicts_outputs(const PSD3D11Object *srv, const PSD3D11Object *dsv,
                                 const PSD3D11Object *const rtvs[PS_D3D11_MAX_RTV], uint32_t rtv_count) {
    if (!srv || srv->kind != PS_OBJ_SRV) return 0;
    if (dsv && conflicts_with_output(srv, dsv)) return 1;
    for (uint32_t i = 0; i < rtv_count; ++i)
        if (rtvs[i] && conflicts_with_output(srv, rtvs[i])) return 1;
    return 0;
}

static void set_srvs(PSD3D11Runtime *rt, PSHandleId *dst, uint32_t *mask, uint32_t start,
                     uint32_t count, const PSHandleId *src) {
    if (start >= PS_D3D11_MAX_SRV) return;
    if (count > PS_D3D11_MAX_SRV - start) count = PS_D3D11_MAX_SRV - start;
    const PSD3D11PipelineState *st = &rt->immediate;
    int outputs_loaded = 0;
    const PSD3D11Object *dsv_obj = NULL;
    const PSD3D11Object *rtv_objs[PS_D3D11_MAX_RTV];
    uint32_t rtv_count = st->rtv_count;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t slot = start + i;
        PSHandleId id = src ? src[i] : 0;
        if (id == dst[slot]) continue;
        if (id && (rtv_count || st->dsv)) {
            if (!outputs_loaded) {
                dsv_obj = obj_ptr(rt, st->dsv);
                for (uint32_t r = 0; r < rtv_count; ++r) rtv_objs[r] = obj_ptr(rt, st->rtv[r]);
                outputs_loaded = 1;
            }
            if (srv_conflicts_outputs(obj_ptr(rt, id), dsv_obj, rtv_objs, rtv_count)) id = 0;
        }
        bind_slot(rt, &dst[slot], id);
        if (id) *mask |= (1u << slot);
        else *mask &= ~(1u << slot);
    }
}

void PSD3D11CtxVSSetShaderResources(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *srvs) {
    if (!valid_ctx(rt, ctx)) return;
    set_srvs(rt, rt->immediate.vs_srv, &rt->immediate.vs_srv_mask, start, count, srvs);
}
void PSD3D11CtxPSSetShaderResources(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *srvs) {
    if (!valid_ctx(rt, ctx)) return;
    set_srvs(rt, rt->immediate.ps_srv, &rt->immediate.ps_srv_mask, start, count, srvs);
}
void PSD3D11CtxVSSetSamplers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *samps) {
    if (!valid_ctx(rt, ctx)) return;
    set_slots(rt, rt->immediate.vs_sampler, PS_D3D11_MAX_SAMPLER, start, count, samps);
}
void PSD3D11CtxPSSetSamplers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *samps) {
    if (!valid_ctx(rt, ctx)) return;
    set_slots(rt, rt->immediate.ps_sampler, PS_D3D11_MAX_SAMPLER, start, count, samps);
}

void PSD3D11CtxIASetInputLayout(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId layout) {
    if (!valid_ctx(rt, ctx)) return;
    bind_slot(rt, &rt->immediate.input_layout, layout);
}

void PSD3D11CtxIASetVertexBuffers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count,
                                  const PSHandleId *vbs, const uint32_t *strides, const uint32_t *offsets) {
    if (!valid_ctx(rt, ctx) || start >= PS_D3D11_MAX_VB) return;
    if (start + count > PS_D3D11_MAX_VB) count = PS_D3D11_MAX_VB - start;
    for (uint32_t i = 0; i < count; ++i) {
        bind_slot(rt, &rt->immediate.vb[start + i], vbs ? vbs[i] : 0u);
        rt->immediate.vb_stride[start + i] = strides ? strides[i] : 0u;
        rt->immediate.vb_offset[start + i] = offsets ? offsets[i] : 0u;
    }
}

void PSD3D11CtxIASetIndexBuffer(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId ib, uint32_t format, uint32_t offset) {
    if (!valid_ctx(rt, ctx)) return;
    bind_slot(rt, &rt->immediate.ib, ib);
    rt->immediate.ib_format = format;
    rt->immediate.ib_offset = offset;
}

void PSD3D11CtxIASetPrimitiveTopology(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t topology) {
    if (!valid_ctx(rt, ctx)) return;
    rt->immediate.topology = topology;
}

void PSD3D11CtxOMSetRenderTargets(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t count, const PSHandleId *rtvs, PSHandleId dsv) {
    if (!valid_ctx(rt, ctx)) return;
    if (count > PS_D3D11_MAX_RTV) count = PS_D3D11_MAX_RTV;
    PSD3D11PipelineState *st = &rt->immediate;
    int changed = (st->rtv_count != count) || (st->dsv != dsv);
    for (uint32_t i = 0; i < PS_D3D11_MAX_RTV; ++i) {
        PSHandleId next = (i < count && rtvs) ? rtvs[i] : 0u;
        if (st->rtv[i] != next) {
            changed = 1;
            bind_slot(rt, &st->rtv[i], next);
        }
    }
    st->rtv_count = count;
    if (st->dsv != dsv) bind_slot(rt, &st->dsv, dsv);
    if (changed && (count || dsv) && (st->vs_srv_mask || st->ps_srv_mask)) {
        const PSD3D11Object *dsv_obj = obj_ptr(rt, st->dsv);
        const PSD3D11Object *rtv_objs[PS_D3D11_MAX_RTV];
        for (uint32_t r = 0; r < count; ++r) rtv_objs[r] = obj_ptr(rt, st->rtv[r]);
        uint32_t vmask = st->vs_srv_mask;
        while (vmask) {
            uint32_t i = (uint32_t)__builtin_ctz(vmask);
            vmask &= vmask - 1u;
            if (srv_conflicts_outputs(obj_ptr(rt, st->vs_srv[i]), dsv_obj, rtv_objs, count)) {
                bind_slot(rt, &st->vs_srv[i], 0);
                st->vs_srv_mask &= ~(1u << i);
            }
        }
        uint32_t pmask = st->ps_srv_mask;
        while (pmask) {
            uint32_t i = (uint32_t)__builtin_ctz(pmask);
            pmask &= pmask - 1u;
            if (srv_conflicts_outputs(obj_ptr(rt, st->ps_srv[i]), dsv_obj, rtv_objs, count)) {
                bind_slot(rt, &st->ps_srv[i], 0);
                st->ps_srv_mask &= ~(1u << i);
            }
        }
    }
}

void PSD3D11CtxOMSetBlendState(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId state, const float factor[4], uint32_t mask) {
    if (!valid_ctx(rt, ctx)) return;
    bind_slot(rt, &rt->immediate.blend_state, state);
    if (factor) rt_copy(rt->immediate.blend_factor, factor, sizeof(rt->immediate.blend_factor));
    else for (unsigned i = 0; i < 4; ++i) rt->immediate.blend_factor[i] = 1.0f;
    rt->immediate.sample_mask = mask;
}

void PSD3D11CtxOMSetDepthStencilState(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId state, uint32_t ref) {
    if (!valid_ctx(rt, ctx)) return;
    bind_slot(rt, &rt->immediate.ds_state, state);
    rt->immediate.stencil_ref = ref;
}

void PSD3D11CtxRSSetState(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId state) {
    if (!valid_ctx(rt, ctx)) return;
    bind_slot(rt, &rt->immediate.rs_state, state);
}

void PSD3D11CtxRSSetViewports(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t count, const PSD3D11Viewport *vps) {
    if (!valid_ctx(rt, ctx)) return;
    if (count > 8) count = 8;
    rt->immediate.vp_count = count;
    if (count && vps) rt_copy(rt->immediate.vp, vps, count * sizeof(PSD3D11Viewport));
}

void PSD3D11CtxRSSetScissorRects(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t count, const PSD3D11Rect *rects) {
    if (!valid_ctx(rt, ctx)) return;
    if (count > 8) count = 8;
    rt->immediate.scissor_count = count;
    if (count && rects) rt_copy(rt->immediate.scissor, rects, count * sizeof(PSD3D11Rect));
}

uint32_t PSD3D11CtxUpdateSubresource(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId res, uint32_t subres,
                                     const PSD3D11Box *box, const void *data, uint32_t row_pitch, uint32_t depth_pitch) {
    if (!valid_ctx(rt, ctx) || !data) return PS_E_INVALIDARG;
    PSD3D11Object *r = obj_ptr(rt, res);
    if (!r || !is_resource_kind(r->kind)) return PS_E_INVALIDARG;
    if (rt->backend.update_subresource) {
        if (!rt->backend.update_subresource(rt->backend.user, res, subres, box, data, row_pitch, depth_pitch))
            return PS_E_FAIL;
    }
    rt->stats.updates++;
    return PS_S_OK;
}

uint32_t PSD3D11CtxMap(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId res, uint32_t subres,
                       uint32_t map_type, PSD3D11MappedSubresource *out) {
    if (!valid_ctx(rt, ctx) || !out) return PS_E_INVALIDARG;
    PSD3D11Object *r = obj_ptr(rt, res);
    if (!r || !is_resource_kind(r->kind) || r->mapped) return PS_E_INVALIDARG;
    if (rt->backend.map_resource) {
        if (!rt->backend.map_resource(rt->backend.user, res, subres, map_type, out))
            return PS_E_FAIL;
    } else {
        rt_zero(out, sizeof(*out));
    }
    r->mapped = 1;
    rt->stats.maps++;
    return PS_S_OK;
}

void PSD3D11CtxUnmap(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId res, uint32_t subres) {
    if (!valid_ctx(rt, ctx)) return;
    PSD3D11Object *r = obj_ptr(rt, res);
    if (!r || !r->mapped) { rt->stats.invalid_unmaps++; rt->stats.errors++; return; }
    if (rt->backend.unmap_resource) rt->backend.unmap_resource(rt->backend.user, res, subres);
    r->mapped = 0;
}

void PSD3D11CtxCopyResource(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId dst, PSHandleId src) {
    if (!valid_ctx(rt, ctx) || !obj_ptr(rt, dst) || !obj_ptr(rt, src)) return;
    if (rt->backend.copy_resource) rt->backend.copy_resource(rt->backend.user, dst, src);
}

void PSD3D11CtxCopySubresourceRegion(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId dst, uint32_t dst_sub,
                                     uint32_t dx, uint32_t dy, uint32_t dz, PSHandleId src, uint32_t src_sub,
                                     const PSD3D11Box *src_box) {
    if (!valid_ctx(rt, ctx) || !obj_ptr(rt, dst) || !obj_ptr(rt, src)) return;
    if (rt->backend.copy_subresource)
        rt->backend.copy_subresource(rt->backend.user, dst, dst_sub, dx, dy, dz, src, src_sub, src_box);
}

void PSD3D11CtxClearRTV(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId rtv, const float rgba[4]) {
    PSD3D11Object *v = obj_ptr(rt, rtv);
    if (!valid_ctx(rt, ctx) || !v || v->kind != PS_OBJ_RTV || !rgba) return;
    if (rt->backend.clear_rtv) rt->backend.clear_rtv(rt->backend.user, rtv, rgba);
    rt->stats.clears++;
}

void PSD3D11CtxClearDSV(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId dsv, uint32_t flags, float depth, uint8_t stencil) {
    PSD3D11Object *v = obj_ptr(rt, dsv);
    if (!valid_ctx(rt, ctx) || !v || v->kind != PS_OBJ_DSV) return;
    if (rt->backend.clear_dsv) rt->backend.clear_dsv(rt->backend.user, dsv, flags, depth, stencil);
    rt->stats.clears++;
}

static void submit_draw(PSD3D11Runtime *rt, PSHandleId ctx, const PSD3D11DrawArgs *args) {
    if (!valid_ctx(rt, ctx)) return;
    if (rt->backend.draw) rt->backend.draw(rt->backend.user, &rt->immediate, args);
    rt->stats.draws++;
}

void PSD3D11CtxDraw(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t vertex_count, uint32_t start_vertex) {
    PSD3D11DrawArgs a = { 0, vertex_count, start_vertex, 0, 1, 0 };
    submit_draw(rt, ctx, &a);
}

void PSD3D11CtxDrawIndexed(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t index_count, uint32_t start_index, int32_t base_vertex) {
    PSD3D11DrawArgs a = { 1, index_count, start_index, base_vertex, 1, 0 };
    submit_draw(rt, ctx, &a);
}

void PSD3D11CtxDrawInstanced(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t vtx_per_inst, uint32_t inst_count,
                             uint32_t start_vtx, uint32_t start_inst) {
    PSD3D11DrawArgs a = { 0, vtx_per_inst, start_vtx, 0, inst_count, start_inst };
    submit_draw(rt, ctx, &a);
}

void PSD3D11CtxDrawIndexedInstanced(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t idx_per_inst, uint32_t inst_count,
                                    uint32_t start_idx, int32_t base_vtx, uint32_t start_inst) {
    PSD3D11DrawArgs a = { 1, idx_per_inst, start_idx, base_vtx, inst_count, start_inst };
    submit_draw(rt, ctx, &a);
}

void PSD3D11CtxClearState(PSD3D11Runtime *rt, PSHandleId ctx) {
    if (!valid_ctx(rt, ctx)) return;
    PSD3D11PipelineState *s = &rt->immediate;
    bind_slot(rt, &s->vs, 0);
    bind_slot(rt, &s->ps, 0);
    bind_slot(rt, &s->input_layout, 0);
    bind_slot(rt, &s->blend_state, 0);
    bind_slot(rt, &s->ds_state, 0);
    bind_slot(rt, &s->rs_state, 0);
    bind_slot(rt, &s->ib, 0);
    bind_slot(rt, &s->dsv, 0);
    for (uint32_t i = 0; i < PS_D3D11_MAX_CB; ++i) {
        bind_slot(rt, &s->vs_cb[i], 0);
        bind_slot(rt, &s->ps_cb[i], 0);
    }
    for (uint32_t i = 0; i < PS_D3D11_MAX_SRV; ++i) {
        bind_slot(rt, &s->vs_srv[i], 0);
        bind_slot(rt, &s->ps_srv[i], 0);
    }
    s->vs_srv_mask = 0;
    s->ps_srv_mask = 0;
    for (uint32_t i = 0; i < PS_D3D11_MAX_SAMPLER; ++i) {
        bind_slot(rt, &s->vs_sampler[i], 0);
        bind_slot(rt, &s->ps_sampler[i], 0);
    }
    for (uint32_t i = 0; i < PS_D3D11_MAX_VB; ++i) {
        bind_slot(rt, &s->vb[i], 0);
        s->vb_stride[i] = 0;
        s->vb_offset[i] = 0;
    }
    for (uint32_t i = 0; i < PS_D3D11_MAX_RTV; ++i) bind_slot(rt, &s->rtv[i], 0);
    s->rtv_count = 0;
    s->topology = 0;
    s->vp_count = 0;
    s->scissor_count = 0;
    s->sample_mask = 0xffffffffu;
    for (unsigned i = 0; i < 4; ++i) s->blend_factor[i] = 1.0f;
    s->stencil_ref = 0;
}

void PSD3D11CtxFlush(PSD3D11Runtime *rt, PSHandleId ctx) {
    if (!valid_ctx(rt, ctx)) return;
    if (rt->backend.flush) rt->backend.flush(rt->backend.user);
}
