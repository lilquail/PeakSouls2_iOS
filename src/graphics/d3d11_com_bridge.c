#include "d3d11_com_bridge.h"
#include "ps_mem.h"

#define cb_zero ps_zero
#define cb_copy ps_copy

// Interface IDs encoded in vtable/thunk addresses
enum {
    IFACE_UNKNOWN    = 0,
    IFACE_FACTORY    = 1,
    IFACE_ADAPTER    = 2,
    IFACE_OUTPUT     = 3,
    IFACE_SWAPCHAIN  = 4,
    IFACE_DXGI_DEV   = 5,
    IFACE_DEVICE     = 6,
    IFACE_CONTEXT    = PS_D3D11_IFACE_CONTEXT,
    IFACE_BUFFER     = 8,
    IFACE_TEX1D      = 9,
    IFACE_TEX2D      = 10,
    IFACE_TEX3D      = 11,
    IFACE_CHILD      = 12 // views, shaders, states, input layout, query
};

static PSD3D11MappedEntry *map_find(PSD3D11ComBridge *b, PSHandleId id) {
    if (!id) return NULL;
    for (uint32_t i = 0; i < PS_D3D11_MAX_MAPPED; ++i) {
        if (b->mapped[i].id == id) return &b->mapped[i];
    }
    return NULL;
}

static void map_set(PSD3D11ComBridge *b, PSHandleId id, void *host_ptr, uint32_t size) {
    PSD3D11MappedEntry *e = map_find(b, id);
    if (!e) {
        for (uint32_t i = 0; i < PS_D3D11_MAX_MAPPED; ++i) {
            if (b->mapped[i].id == 0) { e = &b->mapped[i]; break; }
        }
    }
    if (e) {
        e->id = id;
        e->host_ptr = host_ptr;
        e->size = size;
    }
}

static void map_clear(PSD3D11ComBridge *b, PSHandleId id) {
    PSD3D11MappedEntry *e = map_find(b, id);
    if (e) {
        e->id = 0;
        e->host_ptr = NULL;
        e->size = 0;
    }
}

static uint32_t kind_to_iface(PSObjKind k) {
    switch (k) {
        case PS_OBJ_FACTORY:     return IFACE_FACTORY;
        case PS_OBJ_ADAPTER:     return IFACE_ADAPTER;
        case PS_OBJ_OUTPUT:      return IFACE_OUTPUT;
        case PS_OBJ_SWAPCHAIN:   return IFACE_SWAPCHAIN;
        case PS_OBJ_DXGI_DEVICE: return IFACE_DXGI_DEV;
        case PS_OBJ_DEVICE:      return IFACE_DEVICE;
        case PS_OBJ_CONTEXT:     return IFACE_CONTEXT;
        case PS_OBJ_BUFFER:      return IFACE_BUFFER;
        case PS_OBJ_TEX1D:       return IFACE_TEX1D;
        case PS_OBJ_TEX2D:       return IFACE_TEX2D;
        case PS_OBJ_TEX3D:       return IFACE_TEX3D;
        case PS_OBJ_FREE:        return IFACE_UNKNOWN;
        default:                 return IFACE_CHILD;
    }
}

void PSD3D11ComInit(PSD3D11ComBridge *b, PSD3D11Runtime *rt, const PSGuestMemOps *mem) {
    cb_zero(b, sizeof(*b));
    b->rt = rt;
    b->obj_base = PS_D3D11_OBJ_BASE;
    b->vtbl_base = PS_D3D11_VTBL_BASE;
    if (mem) b->mem = *mem;
}

static inline uint64_t cb_obj_base(const PSD3D11ComBridge *b) {
    return (b && b->obj_base) ? b->obj_base : PS_D3D11_OBJ_BASE;
}

static inline uint64_t cb_vtbl_base(const PSD3D11ComBridge *b) {
    return (b && b->vtbl_base) ? b->vtbl_base : PS_D3D11_VTBL_BASE;
}

uint64_t PSD3D11ComHandleToGuestEx(const PSD3D11ComBridge *b, PSHandleId id) {
    if (!id || id >= PS_D3D11_MAX_OBJECTS) return 0;
    uint64_t va = cb_obj_base(b) + (uint64_t)id * 16ULL;
    // Materialize the vtable only when publishing a native pointer to the guest.
    // Reused IDs can refer to a different interface than the previous object.
    if (b && b->direct_host_mem && b->obj_base && b->obj_base != PS_D3D11_OBJ_BASE) {
        const PSD3D11Object *obj = PSD3D11GetObject(b->rt, id);
        if (!obj || !b->mem.write_mem) return 0;
        uint64_t table = cb_vtbl_base(b) + (uint64_t)kind_to_iface(obj->kind) * 0x1000ULL;
        if (!b->mem.write_mem(b->mem.user, va, &table, sizeof table)) return 0;
    }
    return va;
}

PSHandleId PSD3D11ComGuestToHandleEx(const PSD3D11ComBridge *b, uint64_t va) {
    uint64_t off = va - cb_obj_base(b);
    if (__builtin_expect(off >= (uint64_t)PS_D3D11_MAX_OBJECTS * 16ULL || (off & 15ULL) != 0, 0)) return 0;
    return (PSHandleId)(off >> 4);
}

uint64_t PSD3D11ComHandleToGuest(PSHandleId id) {
    return PSD3D11ComHandleToGuestEx(NULL, id);
}

PSHandleId PSD3D11ComGuestToHandle(uint64_t va) {
    return PSD3D11ComGuestToHandleEx(NULL, va);
}

int PSD3D11ComIsThunk(uint64_t ip) {
    return ip >= PS_D3D11_THUNK_BASE && ip < PS_D3D11_THUNK_END;
}

int PSD3D11ComTryRead(PSD3D11ComBridge *b, uint64_t va, void *dst, size_t size) {
    if (!b || !b->rt || !dst || size == 0) return 0;

    uint64_t obj_base = cb_obj_base(b);
    uint64_t obj_end = obj_base + (uint64_t)PS_D3D11_MAX_OBJECTS * 16ULL;
    uint64_t vtbl_base = cb_vtbl_base(b);
    uint64_t vtbl_end = vtbl_base + 0x20000ULL;

    // Synthetic COM object read: offset 0..7 holds the 64-bit vtable guest VA
    if (va >= obj_base && va < obj_end) {
        uint64_t off = va - obj_base;
        PSHandleId id = (PSHandleId)(off >> 4);
        uint32_t field = (uint32_t)(off & 15ULL);
        const PSD3D11Object *o = PSD3D11GetObject(b->rt, id);
        if (!o || field + size > 16u) return 0;
        uint64_t obj_words[2] = { vtbl_base + (uint64_t)kind_to_iface(o->kind) * 0x1000ULL, 0ULL };
        cb_copy(dst, ((const uint8_t *)obj_words) + field, size);
        return 1;
    }

    // Synthetic COM vtable read: entry[slot] holds the 64-bit thunk guest VA (supports 1/2/4/8-byte reads)
    if (va >= vtbl_base && va < vtbl_end) {
        uint64_t rel = va - vtbl_base;
        uint32_t iface = (uint32_t)(rel >> 12);
        uint32_t off = (uint32_t)(rel & 0xfffu);
        uint32_t slot = off >> 3;
        uint32_t byte_off = off & 7u;
        if (slot >= 128u || byte_off + size > 8u) return 0;
        uint64_t thunk = PS_D3D11_THUNK_BASE + ((uint64_t)iface << 12) + (uint64_t)slot * 8ULL;
        cb_copy(dst, ((const uint8_t *)&thunk) + byte_off, size);
        return 1;
    }

    // Mapped resource window read (e.g. STAGING CPU_READ texture/buffer)
    if (va >= PS_D3D11_MAP_BASE && va < PS_D3D11_MAP_END) {
        uint64_t rel = va - PS_D3D11_MAP_BASE;
        PSHandleId id = (PSHandleId)(rel >> 24);
        uint64_t off = rel & 0xffffffULL;
        PSD3D11MappedEntry *e = map_find(b, id);
        if (!e || !e->host_ptr || off + size > e->size) return 0;
        cb_copy(dst, (const uint8_t *)e->host_ptr + off, size);
        return 1;
    }

    return 0;
}

int PSD3D11ComTryWrite(PSD3D11ComBridge *b, uint64_t va, const void *src, size_t size) {
    if (!b || !src || size == 0) return 0;
    if (va >= PS_D3D11_MAP_BASE && va < PS_D3D11_MAP_END) {
        uint64_t rel = va - PS_D3D11_MAP_BASE;
        PSHandleId id = (PSHandleId)(rel >> 24);
        uint64_t off = rel & 0xffffffULL;
        PSD3D11MappedEntry *e = map_find(b, id);
        if (!e || !e->host_ptr || off + size > e->size) return 0;
        cb_copy((uint8_t *)e->host_ptr + off, src, size);
        return 1;
    }
    return 0;
}

// ---- Guest memory helpers ----
static inline int rd_mem(PSD3D11ComBridge *b, uint64_t va, void *dst, size_t sz) {
    if (!va) return 0;
    if (__builtin_expect(b->direct_host_mem, 1)) {
        cb_copy(dst, (const void *)(uintptr_t)va, sz);
        return 1;
    }
    if (!b->mem.read_mem) return 0;
    return b->mem.read_mem(b->mem.user, va, dst, sz);
}

static inline int wr_mem(PSD3D11ComBridge *b, uint64_t va, const void *src, size_t sz) {
    if (!va) return 0;
    if (__builtin_expect(b->direct_host_mem, 1)) {
        cb_copy((void *)(uintptr_t)va, src, sz);
        return 1;
    }
    if (!b->mem.write_mem) return 0;
    return b->mem.write_mem(b->mem.user, va, src, sz);
}

static int rd_u64(PSD3D11ComBridge *b, uint64_t va, uint64_t *out) {
    return rd_mem(b, va, out, 8);
}

static int wr_u64(PSD3D11ComBridge *b, uint64_t va, uint64_t val) {
    return wr_mem(b, va, &val, 8);
}

static int wr_u32(PSD3D11ComBridge *b, uint64_t va, uint32_t val) {
    return wr_mem(b, va, &val, 4);
}

// Win64 stack argument index k (k=5 is at [RSP + 0x28], k=6 at [RSP + 0x30], ...)
static int stack_arg(PSD3D11ComBridge *b, const uint64_t regs[16], uint32_t arg_num, uint64_t *out) {
    return rd_u64(b, regs[PS_X64_RSP] + (uint64_t)arg_num * 8ULL, out);
}

static int rd_handle_array(PSD3D11ComBridge *b, uint64_t va, uint32_t count, PSHandleId *out, uint32_t max_n) {
    if (count > max_n) count = max_n;
    if (!va) {
        for (uint32_t i = 0; i < count; ++i) out[i] = 0;
        return 1;
    }
    if (count > 32) return 0;
    if (__builtin_expect(b->direct_host_mem, 1)) {
        const uint8_t *src = (const uint8_t *)(uintptr_t)va;
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t p;
            cb_copy(&p, src + (size_t)i * 8u, 8u);
            out[i] = PSD3D11ComGuestToHandleEx(b, p);
        }
        return 1;
    }
    uint64_t ptrs[32];
    if (count && !rd_mem(b, va, ptrs, (size_t)count * 8u)) return 0;
    for (uint32_t i = 0; i < count; ++i) out[i] = PSD3D11ComGuestToHandleEx(b, ptrs[i]);
    return 1;
}

// Read exactly the D3D subresource sequence. Direct AOT addresses point into
// ordinary host memory. The interpreted path must copy each plane separately.
static unsigned full_mips(unsigned w,unsigned h,unsigned d) {
    unsigned n=0;
    for (unsigned a=w|h|d; a; a>>=1) ++n;
    return n;
}
static const PSD3D11SubresourceData *texture_data(PSD3D11ComBridge *b, uint64_t va,
        unsigned w, unsigned h, unsigned depth, unsigned fmt, unsigned mips, unsigned slices,
        PSD3D11SubresourceData *local, unsigned capacity) {
    _Static_assert(sizeof(PSD3D11SubresourceData)==16, "Win64 subresource ABI");
    if (!va || !w || !h || !depth || !slices || !mips || mips>full_mips(w,h,depth) ||
        slices>2048 || w>16384 || h>16384 || depth>2048) return NULL;
    if (b->direct_host_mem) return (const PSD3D11SubresourceData *)(uintptr_t)va;
    unsigned count=mips*slices;
    if (count>capacity) return NULL;
    size_t cursor=0;
    for (unsigned i=0;i<count;i++) {
        uint64_t src;
        if (!rd_mem(b,va+16ull*i,&src,8) || !src ||
            !rd_mem(b,va+16ull*i+8,&local[i].SysMemPitch,8)) return NULL;
        unsigned level=i%mips,rows=h>>level,planes=depth>>level;
        if (!rows) rows=1;
        if (ps_is_bc_format(fmt)) rows=(rows+3)/4;
        if (!planes) planes=1;
        uint64_t size=(uint64_t)local[i].SysMemPitch*rows;
        if (!size || (planes>1 && local[i].SysMemSlicePitch<size)) return NULL;
        size+=(uint64_t)(planes-1)*local[i].SysMemSlicePitch;
        if (size>sizeof b->scratch-cursor || !rd_mem(b,src,b->scratch+cursor,(size_t)size)) return NULL;
        local[i].pSysMem=b->scratch+cursor;
        cursor+=(size_t)size;
    }
    return local;
}

// Win64 ABI struct for D3D11_MAPPED_SUBRESOURCE (16 bytes)
typedef struct Win64MappedSubres {
    uint64_t pData;
    uint32_t RowPitch;
    uint32_t DepthPitch;
} Win64MappedSubres;

// Win64 ABI struct for D3D11_INPUT_ELEMENT_DESC (32 bytes)
typedef struct Win64InputElem {
    uint64_t SemanticName;
    uint32_t SemanticIndex;
    uint32_t Format;
    uint32_t InputSlot;
    uint32_t AlignedByteOffset;
    uint32_t InputSlotClass;
    uint32_t InstanceDataStepRate;
} Win64InputElem;

// Win64 ABI DXGI_SWAP_CHAIN_DESC (72 bytes)
typedef struct Win64SwapChainDesc {
    uint32_t Width, Height, RefreshNum, RefreshDen, Format, ScanlineOrdering, Scaling;
    uint32_t SampleCount, SampleQuality;
    uint32_t BufferUsage, BufferCount;
    uint32_t _pad0;
    uint64_t OutputWindow;
    uint32_t Windowed, SwapEffect, Flags;
    uint32_t _pad1;
} Win64SwapChainDesc;

// ---- Direct Imports ----
int PSD3D11ComCreateDXGIFactory(PSD3D11ComBridge *b, uint64_t regs[16]) {
    uint8_t iid[16];
    if (!rd_mem(b, regs[PS_X64_RCX], iid, 16) || !regs[PS_X64_RDX]) {
        regs[PS_X64_RAX] = PS_E_INVALIDARG;
        return 1;
    }
    PSHandleId fac = 0;
    uint32_t hr = PSDxgiCreateFactory(b->rt, iid, &fac);
    if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_RDX], PSD3D11ComHandleToGuestEx(b, fac))) {
        PSD3D11Release(b->rt, fac);
        hr = PS_E_INVALIDARG;
    }
    regs[PS_X64_RAX] = hr;
    b->dispatch_count++;
    return 1;
}

int PSD3D11ComD3D11CreateDevice(PSD3D11ComBridge *b, uint64_t regs[16]) {
    // Win64 args:
    //   1 RCX: pAdapter, 2 RDX: DriverType, 3 R8: Software, 4 R9: Flags
    //   5 [RSP+0x28]: pFeatureLevels, 6 [RSP+0x30]: FeatureLevels, 7 [RSP+0x38]: SDKVersion
    //   8 [RSP+0x40]: ppDevice, 9 [RSP+0x48]: pFeatureLevel, 10 [RSP+0x50]: ppImmediateContext
    uint64_t sdk_ver = 0, pp_dev = 0, p_fl = 0, pp_ctx = 0;
    if (!stack_arg(b, regs, 7, &sdk_ver) || !stack_arg(b, regs, 8, &pp_dev) ||
        !stack_arg(b, regs, 9, &p_fl) || !stack_arg(b, regs, 10, &pp_ctx)) {
        regs[PS_X64_RAX] = PS_E_INVALIDARG;
        return 1;
    }
    if ((uint32_t)sdk_ver != 7u) {
        regs[PS_X64_RAX] = PS_E_INVALIDARG;
        return 1;
    }
    PSHandleId adapter = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RCX]);
    uint32_t flags = (uint32_t)regs[PS_X64_R9];
    uint32_t fl = 0;
    PSHandleId dev = 0, ctx = 0;
    uint32_t hr = PSD3D11CreateDevice(b->rt, adapter, flags, &fl,
                                      pp_dev ? &dev : NULL, pp_ctx ? &ctx : NULL);
    if (hr == PS_S_OK) {
        if (pp_dev && !wr_u64(b, pp_dev, PSD3D11ComHandleToGuestEx(b, dev))) hr = PS_E_INVALIDARG;
        if (p_fl   && !wr_u32(b, p_fl, fl)) hr = PS_E_INVALIDARG;
        if (pp_ctx && !wr_u64(b, pp_ctx, PSD3D11ComHandleToGuestEx(b, ctx))) hr = PS_E_INVALIDARG;
    }
    regs[PS_X64_RAX] = hr;
    b->dispatch_count++;
    return 1;
}

// Follow the guest's command order. Approximate visibility conservatively
// and measure submission time, without blocking on the GPU.
static uint32_t query_command(PSD3D11ComBridge *b, uint32_t slot, const uint64_t regs[16]) {
    PSHandleId id = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]);
    if (slot == 27) return PSD3D11CtxBeginQuery(b->rt, id);
    if (slot == 28) {
        uint64_t now = b->clock_ns ? b->clock_ns() : 0;
        if (now <= b->last_timestamp) now = b->last_timestamp + 1;
        b->last_timestamp = now;
        return PSD3D11CtxEndQuery(b->rt, id, now);
    }
    uint64_t dst = regs[PS_X64_R8];
    uint32_t size = (uint32_t)regs[PS_X64_R9];
    uint64_t flags = 0;
    stack_arg(b, regs, 5, &flags);
    uint64_t result[2] = {0, 0};
    uint32_t expected = 0;
    uint32_t hr = PSD3D11CtxGetQueryData(b->rt, id, (uint32_t)flags, dst ? result : NULL, &expected);
    if (size != (dst ? expected : 0)) return PS_E_INVALIDARG;
    if (hr != PS_S_OK) return hr;
    if (dst && !wr_mem(b, dst, result, size)) return PS_E_INVALIDARG;
    return PS_S_OK;
}

// ---- Per-interface COM Method Dispatchers ----

static int dispatch_dxgi(PSD3D11ComBridge *b, uint32_t iface, uint32_t slot, PSHandleId self, uint64_t regs[16]) {
    // ---- IDXGIObject shared methods (#3..#6) ----
    if (iface >= IFACE_FACTORY && iface <= IFACE_DXGI_DEV) {
        if (slot == 3 || slot == 4 || slot == 5) { // SetPrivateData / SetPrivateDataInterface / GetPrivateData
            regs[PS_X64_RAX] = PS_S_OK;
            return 1;
        }
        if (slot == 6) { // GetParent(REFIID riid, void **ppParent)
            uint8_t iid[16];
            if (!rd_mem(b, regs[PS_X64_RDX], iid, 16) || !regs[PS_X64_R8]) {
                regs[PS_X64_RAX] = PS_E_INVALIDARG;
                return 1;
            }
            const PSD3D11Object *o = PSD3D11GetObject(b->rt, self);
            PSHandleId parent = o ? o->parent : 0;
            uint32_t hr = PS_S_OK;
            if (iface == IFACE_ADAPTER || iface == IFACE_SWAPCHAIN) {
                const PSD3D11Object *po = parent ? PSD3D11GetObject(b->rt, parent) : NULL;
                if (po && po->kind == PS_OBJ_FACTORY) {
                    PSD3D11AddRef(b->rt, parent);
                } else {
                    parent = 0;
                    hr = PSDxgiCreateFactory(b->rt, iid, &parent);
                }
            } else if (parent && PSD3D11GetObject(b->rt, parent)) {
                PSD3D11AddRef(b->rt, parent);
            } else if (iface == IFACE_DXGI_DEV) {
                hr = PSDxgiDeviceGetAdapter(b->rt, self, &parent);
            } else {
                hr = PS_E_NOINTERFACE;
            }
            if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, parent))) {
                PSD3D11Release(b->rt, parent);
                hr = PS_E_INVALIDARG;
            }
            regs[PS_X64_RAX] = hr;
            return 1;
        }
    }

    // ---- IDXGIFactory ----
    if (iface == IFACE_FACTORY) {
        if (slot == 7) { // EnumAdapters(idx, ppAdapter)
            PSHandleId ad = 0;
            uint32_t hr = PSDxgiEnumAdapters(b->rt, self, (uint32_t)regs[PS_X64_RDX], &ad);
            if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, ad))) hr = PS_E_INVALIDARG;
            regs[PS_X64_RAX] = hr;
            return 1;
        }
        if (slot == 8) { // MakeWindowAssociation
            regs[PS_X64_RAX] = PS_S_OK;
            return 1;
        }
        if (slot == 10) { // CreateSwapChain(pDevice, pDesc, ppSwapChain)
            Win64SwapChainDesc wd;
            if (!rd_mem(b, regs[PS_X64_R8], &wd, sizeof(wd)) || !regs[PS_X64_R9]) {
                regs[PS_X64_RAX] = PS_E_INVALIDARG;
                return 1;
            }
            PSDxgiSwapChainDesc d = {
                wd.Width, wd.Height, wd.RefreshNum, wd.RefreshDen, wd.Format, wd.ScanlineOrdering, wd.Scaling,
                wd.SampleCount, wd.SampleQuality, wd.BufferUsage, wd.BufferCount,
                wd.OutputWindow, wd.Windowed, wd.SwapEffect, wd.Flags
            };
            PSHandleId dev = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]);
            PSHandleId sc = 0;
            uint32_t hr = PSDxgiCreateSwapChain(b->rt, self, dev, &d, &sc);
            if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R9], PSD3D11ComHandleToGuestEx(b, sc))) hr = PS_E_INVALIDARG;
            regs[PS_X64_RAX] = hr;
            return 1;
        }
    }

    // ---- IDXGIAdapter ----
    if (iface == IFACE_ADAPTER) {
        if (slot == 7) { // EnumOutputs(idx, ppOutput)
            PSHandleId out = 0;
            uint32_t hr = PSDxgiEnumOutputs(b->rt, self, (uint32_t)regs[PS_X64_RDX], &out);
            if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, out))) hr = PS_E_INVALIDARG;
            regs[PS_X64_RAX] = hr;
            return 1;
        }
        if (slot == 8) { // GetDesc(DXGI_ADAPTER_DESC*: 304 bytes on x64)
            uint8_t desc[304];
            cb_zero(desc, sizeof(desc));
            // Write L"Apple Metal GPU" as UTF-16LE description
            static const char name[] = "Apple Metal GPU";
            for (size_t i = 0; i < sizeof(name); ++i) desc[i * 2] = (uint8_t)name[i];
            // DedicatedVideoMemory at offset 272 (2 GiB)
            uint64_t vram = 2ULL * 1024ULL * 1024ULL * 1024ULL;
            cb_copy(desc + 272, &vram, 8);
            regs[PS_X64_RAX] = wr_mem(b, regs[PS_X64_RDX], desc, sizeof(desc)) ? PS_S_OK : PS_E_INVALIDARG;
            return 1;
        }
    }

    // ---- IDXGIOutput ----
    if (iface == IFACE_OUTPUT) {
        if (slot == 7) { // GetDesc(DXGI_OUTPUT_DESC*: 96 bytes on x64)
            uint8_t desc[96];
            cb_zero(desc, sizeof(desc));
            static const char name[] = "\\\\.\\DISPLAY1";
            for (size_t i = 0; i < sizeof(name); ++i) desc[i * 2] = (uint8_t)name[i];
            uint32_t rect[4] = { 0, 0, b->rt->display_width, b->rt->display_height };
            cb_copy(desc + 64, rect, 16);
            uint32_t attached = 1;
            cb_copy(desc + 80, &attached, 4);
            regs[PS_X64_RAX] = wr_mem(b, regs[PS_X64_RDX], desc, sizeof(desc)) ? PS_S_OK : PS_E_INVALIDARG;
            return 1;
        }
        if (slot == 8) { // GetDisplayModeList(EnumFormat, Flags, pNumModes, pDesc)
            uint64_t p_desc = 0;
            uint32_t num = 0;
            if (!stack_arg(b, regs, 5, &p_desc) || !rd_mem(b, regs[PS_X64_R9], &num, 4)) {
                regs[PS_X64_RAX] = PS_E_INVALIDARG;
                return 1;
            }
            PSDxgiModeDesc modes[8];
            if (num > 8) num = 8;
            uint32_t hr = PSDxgiGetDisplayModeList(b->rt, self, (uint32_t)regs[PS_X64_RDX],
                                                   (uint32_t)regs[PS_X64_R8], &num, p_desc ? modes : NULL);
            if (hr == PS_S_OK) {
                if (!wr_u32(b, regs[PS_X64_R9], num)) hr = PS_E_INVALIDARG;
                else if (p_desc && num && !wr_mem(b, p_desc, modes, (size_t)num * sizeof(PSDxgiModeDesc)))
                    hr = PS_E_INVALIDARG;
            }
            regs[PS_X64_RAX] = hr;
            return 1;
        }
        if (slot == 9) { // FindClosestMatchingMode(pModeToMatch, pClosestMatch, pConcernedDevice)
            PSDxgiModeDesc m;
            if (!rd_mem(b, regs[PS_X64_RDX], &m, sizeof(m)) || !regs[PS_X64_R8]) {
                regs[PS_X64_RAX] = PS_E_INVALIDARG;
                return 1;
            }
            if (b->rt->fixed_display || !m.Width) m.Width = b->rt->display_width;
            if (b->rt->fixed_display || !m.Height) m.Height = b->rt->display_height;
            if (!m.RefreshNum) { m.RefreshNum = 60; m.RefreshDen = 1; }
            if (!m.Format) m.Format = PS_FMT_R8G8B8A8_UNORM;
            regs[PS_X64_RAX] = wr_mem(b, regs[PS_X64_R8], &m, sizeof(m)) ? PS_S_OK : PS_E_INVALIDARG;
            return 1;
        }
        if (slot == 10) { // WaitForVBlank
            regs[PS_X64_RAX] = PS_S_OK;
            return 1;
        }
    }

    // ---- IDXGIDevice ----
    if (iface == IFACE_DXGI_DEV) {
        if (slot == 7) { // GetAdapter(ppAdapter)
            PSHandleId ad = 0;
            uint32_t hr = PSDxgiDeviceGetAdapter(b->rt, self, &ad);
            if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_RDX], PSD3D11ComHandleToGuestEx(b, ad))) hr = PS_E_INVALIDARG;
            regs[PS_X64_RAX] = hr;
            return 1;
        }
    }

    // ---- IDXGISwapChain ----
    if (iface == IFACE_SWAPCHAIN) {
        if (slot == 8) { // Present(SyncInterval, Flags)
            regs[PS_X64_RAX] = PSDxgiSwapChainPresent(b->rt, self, (uint32_t)regs[PS_X64_RDX], (uint32_t)regs[PS_X64_R8]);
            return 1;
        }
        if (slot == 9) { // GetBuffer(Buffer, riid, ppSurface)
            uint8_t iid[16];
            PSHandleId tex = 0;
            if (!rd_mem(b, regs[PS_X64_R8], iid, 16) || !regs[PS_X64_R9]) {
                regs[PS_X64_RAX] = PS_E_INVALIDARG;
                return 1;
            }
            uint32_t hr = PSDxgiSwapChainGetBuffer(b->rt, self, (uint32_t)regs[PS_X64_RDX], iid, &tex);
            if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R9], PSD3D11ComHandleToGuestEx(b, tex))) hr = PS_E_INVALIDARG;
            regs[PS_X64_RAX] = hr;
            return 1;
        }
        if (slot == 10) { // SetFullscreenState(Fullscreen, pTarget)
            // iOS Metal surface is always windowed (no Win32 exclusive fullscreen mode).
            // Returning DXGI_ERROR_NOT_CURRENTLY_AVAILABLE keeps Scholar in windowed mode
            // using the host client rect instead of zeroed exclusive-fullscreen rects.
            regs[PS_X64_RAX] = ((uint32_t)regs[PS_X64_RDX] != 0u) ? 0x887A0022u : PS_S_OK;
            return 1;
        }
        if (slot == 11) { // GetFullscreenState(pFullscreen, ppTarget)
            if (regs[PS_X64_RDX]) wr_u32(b, regs[PS_X64_RDX], 0);
            if (regs[PS_X64_R8])  wr_u64(b, regs[PS_X64_R8], 0);
            regs[PS_X64_RAX] = PS_S_OK;
            return 1;
        }
        if (slot == 12) { // GetDesc
            const PSDxgiSwapChainDesc *d = PSD3D11GetSwapChainDesc(b->rt, self);
            if (!d) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
            Win64SwapChainDesc wd;
            cb_zero(&wd, sizeof(wd));
            wd.Width = d->Width; wd.Height = d->Height; wd.RefreshNum = d->RefreshNum; wd.RefreshDen = d->RefreshDen;
            wd.Format = d->Format; wd.SampleCount = d->SampleCount; wd.SampleQuality = d->SampleQuality;
            wd.BufferUsage = d->BufferUsage; wd.BufferCount = d->BufferCount;
            wd.OutputWindow = d->OutputWindow; wd.Windowed = d->Windowed; wd.SwapEffect = d->SwapEffect; wd.Flags = d->Flags;
            regs[PS_X64_RAX] = wr_mem(b, regs[PS_X64_RDX], &wd, sizeof(wd)) ? PS_S_OK : PS_E_INVALIDARG;
            return 1;
        }
        if (slot == 13) { // ResizeBuffers(BufferCount, Width, Height, NewFormat, SwapChainFlags)
            uint64_t a5 = 0, a6 = 0;
            if (!stack_arg(b, regs, 5, &a5) || !stack_arg(b, regs, 6, &a6)) {
                regs[PS_X64_RAX] = PS_E_INVALIDARG;
                return 1;
            }
            regs[PS_X64_RAX] = PSDxgiSwapChainResizeBuffers(
                b->rt, self, (uint32_t)regs[PS_X64_RDX], (uint32_t)regs[PS_X64_R8],
                (uint32_t)regs[PS_X64_R9], (uint32_t)a5, (uint32_t)a6);
            return 1;
        }
        if (slot == 14) { // ResizeTarget
            regs[PS_X64_RAX] = PS_S_OK;
            return 1;
        }
    }
    return 0;
}

static int dispatch_child(PSD3D11ComBridge *b, uint32_t iface, uint32_t slot, PSHandleId self, uint64_t regs[16]) {
    // ---- ID3D11DeviceChild (#3..#6) & ID3D11Resource (#7..#9) & GetDesc (#10) ----
    if (iface >= IFACE_CONTEXT && iface <= IFACE_CHILD) {
        if (slot == 3) { // GetDevice(ID3D11Device **ppDevice)
            if (regs[PS_X64_RDX] && b->rt->device_id) {
                PSD3D11AddRef(b->rt, b->rt->device_id);
                wr_u64(b, regs[PS_X64_RDX], PSD3D11ComHandleToGuestEx(b, b->rt->device_id));
            }
            regs[PS_X64_RAX] = 0;
            return 1;
        }
        if (slot == 4 || slot == 5 || slot == 6) { // GetPrivateData / SetPrivateData / SetPrivateDataInterface
            regs[PS_X64_RAX] = PS_S_OK;
            return 1;
        }
    }
    if (iface >= IFACE_BUFFER && iface <= IFACE_TEX3D) {
        if (slot == 7) { // ID3D11Resource::GetType(D3D11_RESOURCE_DIMENSION *pResourceDimension)
            uint32_t dim = (iface == IFACE_BUFFER) ? 1u : (iface == IFACE_TEX1D) ? 2u :
                           (iface == IFACE_TEX2D)  ? 3u : 4u;
            if (regs[PS_X64_RDX]) wr_u32(b, regs[PS_X64_RDX], dim);
            regs[PS_X64_RAX] = 0;
            return 1;
        }
        if (slot == 8 || slot == 9) { // SetEvictionPriority / GetEvictionPriority
            regs[PS_X64_RAX] = 0;
            return 1;
        }
        if (slot == 10) { // GetDesc
            const PSD3D11Object *o = PSD3D11GetObject(b->rt, self);
            if (iface == IFACE_BUFFER)      wr_mem(b, regs[PS_X64_RDX], &o->u.buf, sizeof(o->u.buf));
            else if (iface == IFACE_TEX1D)  wr_mem(b, regs[PS_X64_RDX], &o->u.tex1d, sizeof(o->u.tex1d));
            else if (iface == IFACE_TEX2D)  wr_mem(b, regs[PS_X64_RDX], &o->u.tex2d, sizeof(o->u.tex2d));
            else if (iface == IFACE_TEX3D)  wr_mem(b, regs[PS_X64_RDX], &o->u.tex3d, sizeof(o->u.tex3d));
            regs[PS_X64_RAX] = 0;
            return 1;
        }
    }

    if (iface == IFACE_CHILD) {
        const PSD3D11Object *o = PSD3D11GetObject(b->rt, self);
        if (o && o->kind == PS_OBJ_QUERY) {
            if (slot == 7) { // GetDataSize
                regs[PS_X64_RAX] = PSD3D11QueryDataSize(o->u.query.query_type);
                return 1;
            }
            if (slot == 8) { // GetDesc
                uint32_t desc[2] = {o->u.query.query_type, 0};
                regs[PS_X64_RAX] = wr_mem(b, regs[PS_X64_RDX], desc, sizeof desc) ? 0 : PS_E_INVALIDARG;
                return 1;
            }
        }
        if (o && (o->kind == PS_OBJ_SRV || o->kind == PS_OBJ_RTV || o->kind == PS_OBJ_DSV)) {
            if (slot == 7) { // ID3D11View::GetResource(ID3D11Resource **ppResource)
                if (regs[PS_X64_RDX] && o->parent) {
                    PSD3D11AddRef(b->rt, o->parent);
                    wr_u64(b, regs[PS_X64_RDX], PSD3D11ComHandleToGuestEx(b, o->parent));
                }
                regs[PS_X64_RAX] = 0;
                return 1;
            }
            if (slot == 8) { // ID3D11*View::GetDesc
                PSD3D11ViewDesc out = o->u.view;
                // The normalized internal view has four payload words. A Win64
                // RTV only has three. A DSV places Flags before those words.
                size_t bytes = sizeof(out);
                if (o->kind == PS_OBJ_RTV) bytes = offsetof(PSD3D11ViewDesc, Param3);
                if (o->kind == PS_OBJ_DSV) {
                    --out.ViewDimension;
                    out.Param3 = o->u.view.Param2;
                    out.Param2 = o->u.view.Param1;
                    out.Param1 = o->u.view.Param0;
                    out.Param0 = o->u.view.Param3;
                }
                if (regs[PS_X64_RDX]) wr_mem(b, regs[PS_X64_RDX], &out, bytes);
                regs[PS_X64_RAX] = 0;
                return 1;
            }
        } else if (o && slot == 7) {
            if (o->kind == PS_OBJ_BLEND_STATE && regs[PS_X64_RDX]) {
                const PSD3D11BlendDesc *bd = PSD3D11GetBlendDesc(b->rt, self);
                if (bd) wr_mem(b, regs[PS_X64_RDX], bd, sizeof(*bd));
                regs[PS_X64_RAX] = 0; return 1;
            }
            if (o->kind == PS_OBJ_DS_STATE && regs[PS_X64_RDX]) {
                wr_mem(b, regs[PS_X64_RDX], &o->u.ds, sizeof(o->u.ds));
                regs[PS_X64_RAX] = 0; return 1;
            }
            if (o->kind == PS_OBJ_RS_STATE && regs[PS_X64_RDX]) {
                wr_mem(b, regs[PS_X64_RDX], &o->u.rs, sizeof(o->u.rs));
                regs[PS_X64_RAX] = 0; return 1;
            }
            if (o->kind == PS_OBJ_SAMPLER && regs[PS_X64_RDX]) {
                wr_mem(b, regs[PS_X64_RDX], &o->u.sampler, sizeof(o->u.sampler));
                regs[PS_X64_RAX] = 0; return 1;
            }
        }
    }
    return 0;
}

static int dispatch_device(PSD3D11ComBridge *b, uint32_t slot, PSHandleId self, uint64_t regs[16]) {
    // ---- ID3D11Device ----
    switch (slot) {
            case 3: { // CreateBuffer(pDesc, pInitialData, ppBuffer)
                PSD3D11BufferDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R9]) {
                    regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                }
                PSD3D11SubresourceData init = {0};
                const PSD3D11SubresourceData *pinit = NULL;
                if (regs[PS_X64_R8]) {
                    uint64_t src_va = 0;
                    if (!rd_mem(b, regs[PS_X64_R8], &src_va, 8) ||
                        !rd_mem(b, regs[PS_X64_R8] + 8, &init.SysMemPitch, 8)) {
                        regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                    }
                    if (src_va) {
                        if (b->direct_host_mem) {
                            init.pSysMem = (const void *)(uintptr_t)src_va;
                            pinit = &init;
                        } else if (d.ByteWidth <= sizeof(b->scratch)) {
                            if (!rd_mem(b, src_va, b->scratch, d.ByteWidth)) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                            init.pSysMem = b->scratch;
                            pinit = &init;
                        }
                    }
                }
                PSHandleId id = 0;
                uint32_t hr = PSD3D11CreateBuffer(b->rt, self, &d, pinit, &id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R9], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 4: { // CreateTexture1D
                PSD3D11Tex1DDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R9]) {
                    regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                }
                if (!d.MipLevels) d.MipLevels=full_mips(d.Width,1,1);
                PSD3D11SubresourceData local[96];
                const PSD3D11SubresourceData *data=NULL;
                if (regs[PS_X64_R8]) {
                    data=texture_data(b,regs[PS_X64_R8],d.Width,1,1,d.Format,d.MipLevels,d.ArraySize,local,96);
                    if (!data) { regs[PS_X64_RAX]=PS_E_INVALIDARG; return 1; }
                }
                PSHandleId id=0;
                uint32_t hr=PSD3D11CreateTexture1D(b->rt,self,&d,data,&id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R9], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 5: { // CreateTexture2D
                PSD3D11Tex2DDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R9]) {
                    regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                }
                if (!d.MipLevels) d.MipLevels=full_mips(d.Width,d.Height,1);
                PSD3D11SubresourceData local[96];
                const PSD3D11SubresourceData *data=NULL;
                if (regs[PS_X64_R8]) {
                    data=texture_data(b,regs[PS_X64_R8],d.Width,d.Height,1,d.Format,d.MipLevels,d.ArraySize,local,96);
                    if (!data) { regs[PS_X64_RAX]=PS_E_INVALIDARG; return 1; }
                }
                PSHandleId id=0;
                uint32_t hr=PSD3D11CreateTexture2D(b->rt,self,&d,data,&id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R9], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 6: { // CreateTexture3D
                PSD3D11Tex3DDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R9]) {
                    regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                }
                if (!d.MipLevels) d.MipLevels=full_mips(d.Width,d.Height,d.Depth);
                PSD3D11SubresourceData local[96];
                const PSD3D11SubresourceData *data=NULL;
                if (regs[PS_X64_R8]) {
                    data=texture_data(b,regs[PS_X64_R8],d.Width,d.Height,d.Depth,d.Format,d.MipLevels,1,local,96);
                    if (!data) { regs[PS_X64_RAX]=PS_E_INVALIDARG; return 1; }
                }
                PSHandleId id=0;
                uint32_t hr=PSD3D11CreateTexture3D(b->rt,self,&d,data,&id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R9], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 7:   // CreateShaderResourceView
            case 9:   // CreateRenderTargetView
            case 10: { // CreateDepthStencilView
                PSHandleId res = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]);
                PSD3D11ViewDesc vd = {0};
                const PSD3D11ViewDesc *pvd = NULL;
                if (regs[PS_X64_R8]) {
                    // RTV has three union words, DSV has a flags word before its union.
                    size_t bytes = slot == 9 ? offsetof(PSD3D11ViewDesc, Param3) : sizeof(vd);
                    if (!rd_mem(b, regs[PS_X64_R8], &vd, bytes)) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                    if (slot == 10) {
                        if (vd.ViewDimension < 1 || vd.ViewDimension > 6) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                        ++vd.ViewDimension; // normalize to the shared SRV/RTV numbering
                        uint32_t flags = vd.Param0;
                        vd.Param0 = vd.Param1; vd.Param1 = vd.Param2; vd.Param2 = vd.Param3; vd.Param3 = flags;
                    }
                    pvd = &vd;
                }
                PSHandleId id = 0;
                uint32_t hr = (slot == 7) ? PSD3D11CreateSRV(b->rt, self, res, pvd, &id) :
                              (slot == 9) ? PSD3D11CreateRTV(b->rt, self, res, pvd, &id) :
                                            PSD3D11CreateDSV(b->rt, self, res, pvd, &id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R9], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 11: { // CreateInputLayout(pDescs, NumElements, pBytecode, Len, ppInputLayout)
                uint64_t pp_out = 0;
                uint32_t cnt = (uint32_t)regs[PS_X64_R8];
                if (!stack_arg(b, regs, 6, &pp_out) || cnt > 16) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                PSD3D11InputLayoutDesc ild;
                cb_zero(&ild, sizeof(ild));
                ild.Count = cnt;
                for (uint32_t i = 0; i < cnt; ++i) {
                    Win64InputElem we;
                    if (!rd_mem(b, regs[PS_X64_RDX] + (uint64_t)i * sizeof(we), &we, sizeof(we))) {
                        regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                    }
                    if (we.SemanticName) {
                        for (uint32_t k = 0; k < 31; ++k) {
                            char ch = 0;
                            if (!rd_mem(b, we.SemanticName + k, &ch, 1) || !ch) break;
                            ild.Elements[i].SemanticName[k] = ch;
                        }
                    }
                    ild.Elements[i].SemanticIndex = we.SemanticIndex;
                    ild.Elements[i].Format = we.Format;
                    ild.Elements[i].InputSlot = we.InputSlot;
                    ild.Elements[i].AlignedByteOffset = we.AlignedByteOffset;
                    ild.Elements[i].InputSlotClass = we.InputSlotClass;
                    ild.Elements[i].InstanceDataStepRate = we.InstanceDataStepRate;
                }
                PSHandleId id = 0;
                uint32_t hr = PSD3D11CreateInputLayout(b->rt, self, &ild, &id);
                if (hr == PS_S_OK && !wr_u64(b, pp_out, PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 12: // CreateVertexShader(pBytecode, Len, pClassLinkage, ppShader)
            case 15: { // CreatePixelShader
                uint64_t pp_sh = 0;
                size_t len = (size_t)regs[PS_X64_R8];
                if (!stack_arg(b, regs, 5, &pp_sh) || !pp_sh || len < 32) {
                    regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                }
                const void *bc = NULL;
                if (b->direct_host_mem) {
                    bc = (const void *)(uintptr_t)regs[PS_X64_RDX];
                } else {
                    if (len > sizeof(b->scratch) || !rd_mem(b, regs[PS_X64_RDX], b->scratch, len)) {
                        regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1;
                    }
                    bc = b->scratch;
                }
                PSHandleId id = 0;
                uint32_t hr = (slot == 12) ? PSD3D11CreateVertexShader(b->rt, self, bc, len, &id)
                                           : PSD3D11CreatePixelShader(b->rt, self, bc, len, &id);
                if (hr == PS_S_OK && !wr_u64(b, pp_sh, PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 20: { // CreateBlendState
                PSD3D11BlendDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R8]) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                PSHandleId id = 0;
                uint32_t hr = PSD3D11CreateBlendState(b->rt, self, &d, &id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 21: { // CreateDepthStencilState
                PSD3D11DepthStencilDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R8]) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                PSHandleId id = 0;
                uint32_t hr = PSD3D11CreateDepthStencilState(b->rt, self, &d, &id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 22: { // CreateRasterizerState
                PSD3D11RasterizerDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R8]) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                PSHandleId id = 0;
                uint32_t hr = PSD3D11CreateRasterizerState(b->rt, self, &d, &id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 23: { // CreateSamplerState
                PSD3D11SamplerDesc d;
                if (!rd_mem(b, regs[PS_X64_RDX], &d, sizeof(d)) || !regs[PS_X64_R8]) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                PSHandleId id = 0;
                uint32_t hr = PSD3D11CreateSamplerState(b->rt, self, &d, &id);
                if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, id))) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 24: { // CreateQuery
                uint32_t qdesc[2] = {0};
                if (!rd_mem(b, regs[PS_X64_RDX], qdesc, sizeof(qdesc)) || !PSD3D11QueryDataSize(qdesc[0]) || qdesc[1]) {
                    regs[PS_X64_RAX] = PS_E_INVALIDARG;
                    return 1;
                }
                if (!regs[PS_X64_R8]) { regs[PS_X64_RAX] = PS_S_FALSE; return 1; }
                PSHandleId id = 0;
                uint32_t hr = PSD3D11CreateQuery(b->rt, self, qdesc[0], &id);
                uint64_t va = PSD3D11ComHandleToGuestEx(b, id);
                if (!wr_u64(b, regs[PS_X64_R8], va) || (id && !va)) {
                    if (id) PSD3D11Release(b->rt, id);
                    hr = PS_E_INVALIDARG;
                }
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 29: { // CheckFormatSupport
                uint32_t sup = 0;
                uint32_t hr = PSD3D11CheckFormatSupport(b->rt, self, (uint32_t)regs[PS_X64_RDX], &sup);
                if (hr == PS_S_OK && !wr_u32(b, regs[PS_X64_R8], sup)) hr = PS_E_INVALIDARG;
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 30: { // CheckMultisampleQualityLevels
                uint32_t q = ((uint32_t)regs[PS_X64_R8] == 1u) ? 1u : 0u;
                regs[PS_X64_RAX] = wr_u32(b, regs[PS_X64_R9], q) ? PS_S_OK : PS_E_INVALIDARG;
                return 1;
            }
            case 33: { // CheckFeatureSupport
                uint32_t sz = (uint32_t)regs[PS_X64_R9];
                if (sz <= sizeof(b->scratch)) {
                    cb_zero(b->scratch, sz);
                    wr_mem(b, regs[PS_X64_R8], b->scratch, sz);
                }
                regs[PS_X64_RAX] = PS_S_OK;
                return 1;
            }
            case 37: // GetFeatureLevel
                regs[PS_X64_RAX] = b->rt->feature_level;
                return 1;
            case 38: // GetCreationFlags
                regs[PS_X64_RAX] = b->rt->creation_flags;
                return 1;
            case 40: { // GetImmediateContext
                if (b->rt->imm_ctx_id) PSD3D11AddRef(b->rt, b->rt->imm_ctx_id);
                wr_u64(b, regs[PS_X64_RDX], PSD3D11ComHandleToGuestEx(b, b->rt->imm_ctx_id));
                regs[PS_X64_RAX] = 0;
                return 1;
            }
            default: break;
    }
    return 0;
}

static int dispatch_context(PSD3D11ComBridge *b, uint32_t slot, PSHandleId self, uint64_t regs[16], uint32_t xmm3_f32_bits) {
    // ---- ID3D11DeviceContext ----
    switch (slot) {
            case 7:   // VSSetConstantBuffers
            case 8:   // PSSetShaderResources
            case 10:  // PSSetSamplers
            case 16:  // PSSetConstantBuffers
            case 25:  // VSSetShaderResources
            case 26: { // VSSetSamplers
                PSHandleId ids[32];
                uint32_t start = (uint32_t)regs[PS_X64_RDX];
                uint32_t count = (uint32_t)regs[PS_X64_R8];
                if (!rd_handle_array(b, regs[PS_X64_R9], count, ids, 32)) { regs[PS_X64_RAX] = 0; return 1; }
                if (slot == 7)       PSD3D11CtxVSSetConstantBuffers(b->rt, self, start, count, ids);
                else if (slot == 16) PSD3D11CtxPSSetConstantBuffers(b->rt, self, start, count, ids);
                else if (slot == 8)  PSD3D11CtxPSSetShaderResources(b->rt, self, start, count, ids);
                else if (slot == 25) PSD3D11CtxVSSetShaderResources(b->rt, self, start, count, ids);
                else if (slot == 10) PSD3D11CtxPSSetSamplers(b->rt, self, start, count, ids);
                else                 PSD3D11CtxVSSetSamplers(b->rt, self, start, count, ids);
                regs[PS_X64_RAX] = 0;
                return 1;
            }
            case 9:  // PSSetShader
                PSD3D11CtxPSSetShader(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]));
                regs[PS_X64_RAX] = 0; return 1;
            case 11: // VSSetShader
                PSD3D11CtxVSSetShader(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]));
                regs[PS_X64_RAX] = 0; return 1;
            case 12: // DrawIndexed(IndexCount, StartIndexLocation, BaseVertexLocation)
                PSD3D11CtxDrawIndexed(b->rt, self, (uint32_t)regs[PS_X64_RDX],
                                      (uint32_t)regs[PS_X64_R8], (int32_t)regs[PS_X64_R9]);
                regs[PS_X64_RAX] = 0; return 1;
            case 13: // Draw(VertexCount, StartVertexLocation)
                PSD3D11CtxDraw(b->rt, self, (uint32_t)regs[PS_X64_RDX], (uint32_t)regs[PS_X64_R8]);
                regs[PS_X64_RAX] = 0; return 1;
            case 14: { // Map(pResource, Subresource, MapType, MapFlags, pMappedResource)
                uint64_t p_map = 0;
                if (!stack_arg(b, regs, 6, &p_map) || !p_map) { regs[PS_X64_RAX] = PS_E_INVALIDARG; return 1; }
                PSHandleId res = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]);
                PSD3D11MappedSubresource m = {0};
                uint32_t hr = PSD3D11CtxMap(b->rt, self, res, (uint32_t)regs[PS_X64_R8], (uint32_t)regs[PS_X64_R9], &m);
                if (hr == PS_S_OK) {
                    uint32_t sz = m.DepthPitch ? m.DepthPitch : m.RowPitch;
                    map_set(b, res, m.pData, sz);
                    Win64MappedSubres wm;
                    wm.pData = b->direct_host_mem ? (uint64_t)(uintptr_t)m.pData
                                                  : (PS_D3D11_MAP_BASE + ((uint64_t)res << 24));
                    wm.RowPitch = m.RowPitch;
                    wm.DepthPitch = m.DepthPitch;
                    if (!wr_mem(b, p_map, &wm, sizeof(wm))) hr = PS_E_INVALIDARG;
                }
                regs[PS_X64_RAX] = hr;
                return 1;
            }
            case 15: { // Unmap(pResource, Subresource)
                PSHandleId res = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]);
                map_clear(b, res);
                PSD3D11CtxUnmap(b->rt, self, res, (uint32_t)regs[PS_X64_R8]);
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 17: // IASetInputLayout
                PSD3D11CtxIASetInputLayout(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]));
                regs[PS_X64_RAX] = 0; return 1;
            case 18: { // IASetVertexBuffers(StartSlot, NumBuffers, ppVBs, pStrides, pOffsets)
                uint64_t p_str = 0, p_off = 0;
                uint32_t start = (uint32_t)regs[PS_X64_RDX];
                uint32_t count = (uint32_t)regs[PS_X64_R8];
                if (count > 16) count = 16;
                PSHandleId vbs[16];
                if (!stack_arg(b, regs, 5, &p_str) || !stack_arg(b, regs, 6, &p_off) ||
                    !rd_handle_array(b, regs[PS_X64_R9], count, vbs, 16)) { regs[PS_X64_RAX] = 0; return 1; }
                if (__builtin_expect(b->direct_host_mem && ((p_str | p_off) & 3ULL) == 0, 1)) {
                    PSD3D11CtxIASetVertexBuffers(b->rt, self, start, count, vbs,
                                                 (const uint32_t *)(uintptr_t)p_str,
                                                 (const uint32_t *)(uintptr_t)p_off);
                } else {
                    uint32_t strides[16] = {0}, offsets[16] = {0};
                    if (p_str && count) rd_mem(b, p_str, strides, (size_t)count * 4u);
                    if (p_off && count) rd_mem(b, p_off, offsets, (size_t)count * 4u);
                    PSD3D11CtxIASetVertexBuffers(b->rt, self, start, count, vbs, strides, offsets);
                }
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 19: // IASetIndexBuffer(pIB, Format, Offset)
                PSD3D11CtxIASetIndexBuffer(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]),
                                           (uint32_t)regs[PS_X64_R8], (uint32_t)regs[PS_X64_R9]);
                regs[PS_X64_RAX] = 0; return 1;
            case 20: { // DrawIndexedInstanced
                uint64_t a5 = 0, a6 = 0;
                stack_arg(b, regs, 5, &a5); stack_arg(b, regs, 6, &a6);
                PSD3D11CtxDrawIndexedInstanced(b->rt, self, (uint32_t)regs[PS_X64_RDX], (uint32_t)regs[PS_X64_R8],
                                               (uint32_t)regs[PS_X64_R9], (int32_t)a5, (uint32_t)a6);
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 21: { // DrawInstanced
                uint64_t a5 = 0;
                stack_arg(b, regs, 5, &a5);
                PSD3D11CtxDrawInstanced(b->rt, self, (uint32_t)regs[PS_X64_RDX], (uint32_t)regs[PS_X64_R8],
                                        (uint32_t)regs[PS_X64_R9], (uint32_t)a5);
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 23: // GSSetShader
            case 60: // HSSetShader
            case 64: // DSSetShader
            case 69: // CSSetShader
            case 30: // SetPredication
            case 37: // SOSetTargets
            case 57: // ResolveSubresource
                regs[PS_X64_RAX] = 0; return 1;
            case 46: { // CopySubresourceRegion(pDst, DstSub, DstX, DstY, DstZ, pSrc, SrcSub, pSrcBox)
                uint64_t dy = 0, dz = 0, psrc = 0, src_sub = 0, pbox_va = 0;
                if (stack_arg(b, regs, 5, &dy) && stack_arg(b, regs, 6, &dz) &&
                    stack_arg(b, regs, 7, &psrc) && stack_arg(b, regs, 8, &src_sub) &&
                    stack_arg(b, regs, 9, &pbox_va)) {
                    PSD3D11Box box = {0};
                    const PSD3D11Box *pbox = NULL;
                    if (pbox_va && rd_mem(b, pbox_va, &box, sizeof(box))) pbox = &box;
                    PSD3D11CtxCopySubresourceRegion(
                        b->rt, self,
                        PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]), (uint32_t)regs[PS_X64_R8],
                        (uint32_t)regs[PS_X64_R9], (uint32_t)dy, (uint32_t)dz,
                        PSD3D11ComGuestToHandleEx(b, psrc), (uint32_t)src_sub, pbox);
                }
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 24: // IASetPrimitiveTopology
                PSD3D11CtxIASetPrimitiveTopology(b->rt, self, (uint32_t)regs[PS_X64_RDX]);
                regs[PS_X64_RAX] = 0; return 1;
            case 27: // Begin
            case 28: // End
            case 29: // GetData
                regs[PS_X64_RAX] = query_command(b, slot, regs);
                return 1;
            case 33: { // OMSetRenderTargets(NumViews, ppRTVs, pDSV)
                uint32_t count = (uint32_t)regs[PS_X64_RDX];
                PSHandleId rtvs[8];
                rd_handle_array(b, regs[PS_X64_R8], count, rtvs, 8);
                PSD3D11CtxOMSetRenderTargets(b->rt, self, count, rtvs, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_R9]));
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 35: { // OMSetBlendState(pState, BlendFactor[4], SampleMask)
                PSHandleId st = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]);
                uint64_t bf_va = regs[PS_X64_R8];
                if (__builtin_expect(b->direct_host_mem && (bf_va & 3ULL) == 0, 1)) {
                    PSD3D11CtxOMSetBlendState(b->rt, self, st,
                                              (const float *)(uintptr_t)bf_va, (uint32_t)regs[PS_X64_R9]);
                } else {
                    float bf[4] = {1.0f, 1.0f, 1.0f, 1.0f};
                    if (bf_va) rd_mem(b, bf_va, bf, sizeof(bf));
                    PSD3D11CtxOMSetBlendState(b->rt, self, st, bf_va ? bf : NULL, (uint32_t)regs[PS_X64_R9]);
                }
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 36: // OMSetDepthStencilState
                PSD3D11CtxOMSetDepthStencilState(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]),
                                                 (uint32_t)regs[PS_X64_R8]);
                regs[PS_X64_RAX] = 0; return 1;
            case 43: // RSSetState
                PSD3D11CtxRSSetState(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]));
                regs[PS_X64_RAX] = 0; return 1;
            case 44: { // RSSetViewports(NumViewports, pViewports)
                uint32_t n = (uint32_t)regs[PS_X64_RDX];
                if (n > 8) n = 8;
                uint64_t va = regs[PS_X64_R8];
                if (!n) {
                    PSD3D11CtxRSSetViewports(b->rt, self, 0, NULL);
                } else if (__builtin_expect(b->direct_host_mem && va && (va & 3ULL) == 0, 1)) {
                    PSD3D11CtxRSSetViewports(b->rt, self, n, (const PSD3D11Viewport *)(uintptr_t)va);
                } else {
                    PSD3D11Viewport vps[8];
                    if (va && rd_mem(b, va, vps, (size_t)n * sizeof(PSD3D11Viewport)))
                        PSD3D11CtxRSSetViewports(b->rt, self, n, vps);
                }
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 45: { // RSSetScissorRects(NumRects, pRects)
                uint32_t n = (uint32_t)regs[PS_X64_RDX];
                if (n > 8) n = 8;
                uint64_t va = regs[PS_X64_R8];
                if (!n) {
                    PSD3D11CtxRSSetScissorRects(b->rt, self, 0, NULL);
                } else if (__builtin_expect(b->direct_host_mem && va && (va & 3ULL) == 0, 1)) {
                    PSD3D11CtxRSSetScissorRects(b->rt, self, n, (const PSD3D11Rect *)(uintptr_t)va);
                } else {
                    PSD3D11Rect rs[8];
                    if (va && rd_mem(b, va, rs, (size_t)n * sizeof(PSD3D11Rect)))
                        PSD3D11CtxRSSetScissorRects(b->rt, self, n, rs);
                }
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 47: // CopyResource(pDst, pSrc)
                PSD3D11CtxCopyResource(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]),
                                       PSD3D11ComGuestToHandleEx(b, regs[PS_X64_R8]));
                regs[PS_X64_RAX] = 0; return 1;
            case 48: { // UpdateSubresource(pDst, DstSub, pDstBox, pSrcData, SrcRowPitch, SrcDepthPitch)
                uint64_t p_src = 0, row_p = 0, dep_p = 0;
                if (!stack_arg(b, regs, 5, &p_src) || !stack_arg(b, regs, 6, &row_p) || !stack_arg(b, regs, 7, &dep_p)) {
                    regs[PS_X64_RAX] = 0; return 1;
                }
                PSHandleId res = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]);
                if (!res || !p_src) { regs[PS_X64_RAX] = 0; return 1; }
                PSD3D11Box box;
                const PSD3D11Box *pbox = NULL;
                if (regs[PS_X64_R9] && rd_mem(b, regs[PS_X64_R9], &box, sizeof(box))) pbox = &box;
                if (__builtin_expect(b->direct_host_mem, 1)) {
                    PSD3D11CtxUpdateSubresource(b->rt, self, res, (uint32_t)regs[PS_X64_R8], pbox,
                                                (const void *)(uintptr_t)p_src, (uint32_t)row_p, (uint32_t)dep_p);
                } else {
                    const PSD3D11Object *o = PSD3D11GetObject(b->rt, res);
                    if (!o) { regs[PS_X64_RAX] = 0; return 1; }
                    uint32_t sub = (uint32_t)regs[PS_X64_R8];
                    uint64_t bytes = 0;
                    if (o->kind == PS_OBJ_BUFFER) {
                        bytes = pbox ? (pbox->right - pbox->left) : o->u.buf.ByteWidth;
                    } else if (o->kind == PS_OBJ_TEX1D) {
                        uint32_t mips = o->u.tex1d.MipLevels ? o->u.tex1d.MipLevels : 1u;
                        uint32_t mw = o->u.tex1d.Width >> (sub % mips);
                        if (!mw) mw = 1u;
                        bytes = row_p ? row_p : (uint64_t)mw * 4u;
                    } else if (o->kind == PS_OBJ_TEX2D && row_p) {
                        uint32_t mips = o->u.tex2d.MipLevels ? o->u.tex2d.MipLevels : 1u;
                        uint32_t mh = pbox ? (pbox->bottom - pbox->top) : (o->u.tex2d.Height >> (sub % mips));
                        if (!mh) mh = 1u;
                        if (ps_is_bc_format(o->u.tex2d.Format)) mh = (mh + 3u) / 4u;
                        bytes = row_p * (uint64_t)mh;
                    } else if (o->kind == PS_OBJ_TEX3D && row_p) {
                        uint32_t mips = o->u.tex3d.MipLevels ? o->u.tex3d.MipLevels : 1u;
                        uint32_t lvl = sub % mips;
                        uint32_t mh = pbox ? (pbox->bottom - pbox->top) : (o->u.tex3d.Height >> lvl);
                        uint32_t md = pbox ? (pbox->back - pbox->front) : (o->u.tex3d.Depth >> lvl);
                        if (!mh) mh = 1u;
                        if (!md) md = 1u;
                        if (ps_is_bc_format(o->u.tex3d.Format)) mh = (mh + 3u) / 4u;
                        uint64_t slice = row_p * (uint64_t)mh;
                        bytes = (md > 1u && dep_p >= slice) ? slice + (uint64_t)(md - 1u) * dep_p : slice * (uint64_t)md;
                    }
                    if (bytes > 0 && bytes <= sizeof(b->scratch) && rd_mem(b, p_src, b->scratch, (size_t)bytes)) {
                        PSD3D11CtxUpdateSubresource(b->rt, self, res, sub, pbox,
                                                    b->scratch, (uint32_t)row_p, (uint32_t)dep_p);
                    }
                }
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 50: { // ClearRenderTargetView(pRTV, ColorRGBA[4])
                uint64_t va = regs[PS_X64_R8];
                if (__builtin_expect(b->direct_host_mem && va && (va & 3ULL) == 0, 1)) {
                    PSD3D11CtxClearRTV(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]),
                                       (const float *)(uintptr_t)va);
                } else {
                    float rgba[4] = {0};
                    if (rd_mem(b, va, rgba, sizeof(rgba)))
                        PSD3D11CtxClearRTV(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]), rgba);
                }
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 53: { // ClearDepthStencilView(pDSV, ClearFlags, Depth (XMM3), Stencil)
                float depth = 1.0f;
                cb_copy(&depth, &xmm3_f32_bits, 4);
                uint64_t stencil = 0;
                stack_arg(b, regs, 5, &stencil);
                PSD3D11CtxClearDSV(b->rt, self, PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RDX]),
                                   (uint32_t)regs[PS_X64_R8], depth, (uint8_t)stencil);
                regs[PS_X64_RAX] = 0; return 1;
            }
            case 54: // GenerateMips
                regs[PS_X64_RAX] = 0; return 1;
            case 110: // ClearState
                PSD3D11CtxClearState(b->rt, self);
                regs[PS_X64_RAX] = 0; return 1;
            case 111: // Flush
                PSD3D11CtxFlush(b->rt, self);
                regs[PS_X64_RAX] = 0; return 1;
            case 112: // GetType (0 = D3D11_DEVICE_CONTEXT_IMMEDIATE)
                regs[PS_X64_RAX] = 0; return 1;
            default: break;
    }
    return 0;
}

// ---- Main COM Method Dispatcher ----
int PSD3D11ComDispatch(PSD3D11ComBridge *b, uint64_t regs[16], uint64_t ip) {
    return PSD3D11ComDispatchXmm(b, regs, 0x3f800000u, ip);
}

int PSD3D11ComDispatchXmm(PSD3D11ComBridge *b, uint64_t regs[16], uint32_t xmm3_f32_bits, uint64_t ip) {
    if (!b || !b->rt || !PSD3D11ComIsThunk(ip)) return 0;
    uint64_t rel = ip - PS_D3D11_THUNK_BASE;
    uint32_t iface = (uint32_t)(rel >> 12);
    uint32_t slot  = (uint32_t)((rel & 0xfffu) >> 3);
    PSHandleId self = PSD3D11ComGuestToHandleEx(b, regs[PS_X64_RCX]);
    if (!self || !PSD3D11GetObject(b->rt, self)) {
        regs[PS_X64_RAX] = PS_E_INVALIDARG;
        return 1;
    }
    b->dispatch_count++;

    if (__builtin_expect(iface == IFACE_CONTEXT && slot >= 7u, 1)) {
        if (dispatch_context(b, slot, self, regs, xmm3_f32_bits)) return 1;
        goto unhandled;
    }

    // IUnknown methods (#0 QueryInterface, #1 AddRef, #2 Release) shared across all COM interfaces
    if (slot == 0) {
        uint8_t iid[16];
        PSHandleId out = 0;
        if (!rd_mem(b, regs[PS_X64_RDX], iid, 16) || !regs[PS_X64_R8]) {
            regs[PS_X64_RAX] = PS_E_INVALIDARG;
            return 1;
        }
        uint32_t hr = PSD3D11QueryInterface(b->rt, self, iid, &out);
        if (hr == PS_S_OK && !wr_u64(b, regs[PS_X64_R8], PSD3D11ComHandleToGuestEx(b, out))) {
            PSD3D11Release(b->rt, out);
            hr = PS_E_INVALIDARG;
        }
        regs[PS_X64_RAX] = hr;
        return 1;
    }
    if (slot == 1) {
        regs[PS_X64_RAX] = PSD3D11AddRef(b->rt, self);
        return 1;
    }
    if (slot == 2) {
        uint32_t r = PSD3D11Release(b->rt, self);
        if (r == 0) map_clear(b, self);
        regs[PS_X64_RAX] = r;
        return 1;
    }

    if (iface >= IFACE_FACTORY && iface <= IFACE_DXGI_DEV && dispatch_dxgi(b, iface, slot, self, regs))
        return 1;
    if (iface >= IFACE_CONTEXT && iface <= IFACE_CHILD && dispatch_child(b, iface, slot, self, regs))
        return 1;
    if (iface == IFACE_DEVICE && dispatch_device(b, slot, self, regs))
        return 1;

unhandled:
    b->unhandled_count++;
    b->last_unhandled_iface = iface;
    b->last_unhandled_slot = slot;
    regs[PS_X64_RAX] = PS_E_NOTIMPL;
    return 0;
}
