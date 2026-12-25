// Guest D3D11 / DXGI COM bridge and UI placement integration.
#include "recomp_internal.h"

// ---------------- D3D11 / DXGI COM bridge integration ----------------

// Fallback headless runtime is allocated lazily only when no external renderer
// (e.g. PSMetalD3D11 on iOS) is installed, keeping iOS BSS lean.
static PSD3D11Runtime *g_d3d_rt_owned;
PSD3D11Runtime *g_d3d_rt_ptr;
PSD3D11ComBridge g_d3d_bridge;
uint8_t *g_d3d_obj_mem;
uint8_t *g_d3d_vtbl_mem;
int g_d3d_com_mapped;

uint8_t g_ps_ui_wide;
uint32_t g_ps_ui_stats[4];

static PSMetalTemporalState *g_ps_temporal;
static PSMetalTemporalState  g_ps_temporal_fallback;

void PSAOTBindTemporalState(PSMetalTemporalState *state) {
    g_ps_temporal = state;
}

static inline PSMetalTemporalState *ps_temporal_state(void) {
    return g_ps_temporal ? g_ps_temporal : &g_ps_temporal_fallback;
}

static int ps_read_camera_pose(uint64_t cam_va, PSMetalCameraPose *out) {
    if (!cam_va || !out) return 0;
    for (int i = 0; i < 16; ++i) out->matrix[i] = rdf(cam_va + (uint64_t)(i * 4));
    out->fov    = rdf(cam_va + 0x50ull);
    out->nearZ  = rdf(cam_va + 0x54ull);
    out->farZ   = rdf(cam_va + 0x58ull);
    out->width  = rd32(cam_va + 0x5cull);
    out->height = rd32(cam_va + 0x60ull);
    out->aspect = rdf(cam_va + 0x64ull);
    out->valid  = (out->width >= 64u && out->height >= 64u && out->fov > 0.0f) ? 1u : 0u;
    return out->valid;
}

static int ps_same_camera_pose(const PSMetalCameraPose *a, const PSMetalCameraPose *b) {
    if (!a->valid || !b->valid) return 0;
    if (a->width != b->width || a->height != b->height) return 0;
    if (a->fov != b->fov || a->nearZ != b->nearZ || a->farZ != b->farZ) return 0;
    return a->matrix[12] == b->matrix[12] &&
           a->matrix[13] == b->matrix[13] &&
           a->matrix[14] == b->matrix[14] &&
           a->matrix[8]  == b->matrix[8]  &&
           a->matrix[9]  == b->matrix[9]  &&
           a->matrix[10] == b->matrix[10];
}

void PSRecompWorldCameraBegin(uint64_t cam_va) {
    PSMetalTemporalState *st = ps_temporal_state();
    PSMetalCameraPose pose;
    if (!ps_read_camera_pose(cam_va, &pose)) return;
    PSMetalTemporalBeginWorldFrame(st, &pose);
    if (!st->enabled) return;
    // Only tag the standard projection branch (+0x70 == 0). Keep a strictly
    // non-zero tag in +0x74 so copies inherit it while unjittered copies
    // (e.g. 0x140b82c00 which explicitly zeros +0x74) remain unjittered.
    if (rd8(cam_va + 0x70ull) == 0u) {
        float tag = (st->jitterX != 0.0f) ? st->jitterX : 1e-6f;
        wrf(cam_va + 0x74ull, tag);
    }
}

int PSRecompCameraJitterXY(uint64_t cam_va, float *jx_out, float *jy_out) {
    PSMetalTemporalState *st = ps_temporal_state();
    if (!st->enabled || !cam_va) return 0;
    // Explicitly zeroed +0x74 (shadow, cubemap, menu, or 0x140b82c00 unjittered copy).
    if (rdf(cam_va + 0x74ull) == 0.0f) return 0;
    PSMetalCameraPose pose;
    if (!ps_read_camera_pose(cam_va, &pose)) return 0;
    if (ps_same_camera_pose(&pose, &st->currCam)) {
        *jx_out = st->jitterX;
        *jy_out = st->jitterY;
        return 1;
    }
    if (ps_same_camera_pose(&pose, &st->prevCam)) {
        *jx_out = st->prevJitterX;
        *jy_out = st->prevJitterY;
        return 1;
    }
    return 0;
}

uint8_t PSRecompVelocityGate(int inner, uint8_t stock_enabled) {
    PSMetalTemporalState *st = ps_temporal_state();
    if (inner) {
        if (stock_enabled) st->stats.gateInnerOpen++;
        else st->stats.gateInnerClosed++;
    } else {
        if (stock_enabled) st->stats.gateOuterOpen++;
        else st->stats.gateOuterClosed++;
    }
    // Respect Scholar's history and allocation gates. The renderer only
    // consumes object motion captured during the current frame.
    return stock_enabled;
}

int PSRecompSkipFXAA(void) {
    PSMetalTemporalState *st = ps_temporal_state();
    if (!st->resolvedThisFrame) return 0;
    st->stats.fxaaSkipped++;
    return 1;
}

PSUILayoutStats PSRecompUILayoutStats(void) {
    return (PSUILayoutStats){g_ps_ui_stats[0], g_ps_ui_stats[1],
                             g_ps_ui_stats[2], g_ps_ui_stats[3]};
}

uint32_t PSRecompUIPlacement(uint32_t flags, uint64_t caller) {
    const PSD3D11Runtime *rt = g_d3d_rt_ptr;
    if (!rt || !PSUIWide(rt->display_width, rt->display_height)) return flags;
    if (caller) return PSUILayerFlags(caller, flags);
    return PSUIResolveInline(flags);
}

// Only called by the AOT query methods when the wrapper or its backend is
// absent. Never wait for a result that cannot arrive. Keep geometry visible.
void PSRecompMissingQuery(CPU *c, int poll) {
    ps_fast_lock(&g_d3d_lock);
    if (g_d3d_rt_ptr) {
        if (poll) g_d3d_rt_ptr->stats.missing_query_polls++;
        else g_d3d_rt_ptr->stats.missing_query_commands++;
    }
    ps_fast_unlock(&g_d3d_lock);
    if (poll && c->rdx) wr32(c->rdx, PS_D3D11_VISIBLE_SAMPLES);
    c->rax = poll ? 1 : 0;
}

void PSRecompSetD3D11Runtime(void *ps_d3d11_runtime) {
    g_d3d_rt_ptr = ps_d3d11_runtime ? (PSD3D11Runtime *)ps_d3d11_runtime : g_d3d_rt_owned;
    g_ps_ui_wide = (g_d3d_rt_ptr && PSUIWide(g_d3d_rt_ptr->display_width, g_d3d_rt_ptr->display_height)) ? 1u : 0u;
}

void PSRecompD3DBeginWait(void) {
#ifdef __APPLE__
    if (g_d3d_rt_ptr && g_d3d_rt_ptr->stats.dispatch_started_ticks) {
        uint64_t now = PSD3D11DispatchTicks();
        if (now > g_d3d_rt_ptr->stats.dispatch_started_ticks)
            g_d3d_rt_ptr->stats.dispatch_ticks += now - g_d3d_rt_ptr->stats.dispatch_started_ticks;
        g_d3d_rt_ptr->stats.dispatch_started_ticks = 0;
    }
#endif
    ps_fast_unlock(&g_d3d_lock);
}

void PSRecompD3DEndWait(void) {
    ps_fast_lock(&g_d3d_lock);
#ifdef __APPLE__
    if (g_d3d_rt_ptr)
        g_d3d_rt_ptr->stats.dispatch_started_ticks = PSD3D11DispatchTicks();
#endif
}

static void d3d_map_com_tables(void) {
    size_t obj_sz = (size_t)PS_D3D11_MAX_OBJECTS * 16u;
    size_t vtbl_sz = 0x20000u;
    // Allocate COM object & vtable memory from regular host heap (works on both Windows x64 and iOS ARM64).
    g_d3d_obj_mem = (uint8_t *)calloc(1, obj_sz);
    g_d3d_vtbl_mem = (uint8_t *)calloc(1, vtbl_sz);
    g_d3d_com_mapped = (g_d3d_obj_mem != NULL && g_d3d_vtbl_mem != NULL);
    if (!g_d3d_com_mapped) return;
    g_d3d_bridge.obj_base = (uint64_t)(uintptr_t)g_d3d_obj_mem;
    g_d3d_bridge.vtbl_base = (uint64_t)(uintptr_t)g_d3d_vtbl_mem;
    for (uint32_t iface = 0; iface < 16; iface++) {
        for (uint32_t slot = 0; slot < 128; slot++) {
            uint64_t entry_va = g_d3d_bridge.vtbl_base + ((uint64_t)iface << 12) + (uint64_t)slot * 8ULL;
            uint64_t thunk_va = PS_D3D11_THUNK_BASE + ((uint64_t)iface << 12) + (uint64_t)slot * 8ULL;
            wr64(entry_va, thunk_va);
        }
    }
}

_Static_assert(offsetof(CPU, rax) == PS_X64_RAX * 8 &&
               offsetof(CPU, rcx) == PS_X64_RCX * 8 &&
               offsetof(CPU, rdx) == PS_X64_RDX * 8 &&
               offsetof(CPU, rsp) == PS_X64_RSP * 8 &&
               offsetof(CPU, r8)  == PS_X64_R8  * 8 &&
               offsetof(CPU, r9)  == PS_X64_R9  * 8,
               "CPU GPR layout must match PS_X64_* register array");

int ps_recomp_d3d_unknown_call(CPU *c, uint64_t target) {
    if (PSD3D11ComIsThunk(target)) {
        if (!g_d3d_com_mapped) return 0;
        if (target == PS_D3D11_THUNK_PRESENT) {
            ps_exit_if_cancelled(c);
            atomic_store_explicit(&g_perf_focus_tid, cur_tid(c), memory_order_relaxed);
#ifdef __APPLE__
            PSRecompThreadState *ts = PSRecompThread(c);
            if (ts && !ts->qos_promoted) {
                ts->qos_promoted = 1;
                pthread_set_qos_class_self_np(0x19u, 0); // QOS_CLASS_USER_INITIATED (P-core capable without max-turbo DVFS pinning)
            }
#endif
        }
        uint64_t *regs = &c->rax;
        if (!ps_fast_trylock(&g_d3d_lock)) {
            int presenting = cur_tid(c) == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed);
            uint64_t start = presenting ? host_monotonic_ns() : 0;
            if (presenting) ps_focus_blocked(start, c->fn, WAIT_D3D);
            ps_fast_lock(&g_d3d_lock);
            if (presenting) ps_focus_resumed(start);
            if (presenting)
                atomic_fetch_add_explicit(&g_perf_main_d3d_wait_ns, host_monotonic_ns() - start, memory_order_relaxed);
        }
#ifdef __APPLE__
        PSD3D11Stats *stats = &g_d3d_rt_ptr->stats;
        stats->dispatch_started_ticks = PSD3D11DispatchTicks();
        // Only push a per-call autorelease pool for non-Context interfaces
        // (Device creation, SwapChain Present); Context hot calls use reused
        // descriptors and local pools on rare cache/encoder allocations.
        uint32_t iface = (uint32_t)((target - PS_D3D11_THUNK_BASE) >> 12);
        void *pool = (iface != PS_D3D11_IFACE_CONTEXT) ? objc_autoreleasePoolPush() : NULL;
#endif
        int ok = PSD3D11ComDispatchXmm(&g_d3d_bridge, regs, c->xmm[3].u[0], target);
#ifdef __APPLE__
        if (pool) objc_autoreleasePoolPop(pool);
        // Present may have split this interval at the submission boundary.
        uint64_t end_ticks = PSD3D11DispatchTicks();
        if (end_ticks > stats->dispatch_started_ticks)
            stats->dispatch_ticks += end_ticks - stats->dispatch_started_ticks;
        stats->dispatch_started_ticks = 0;
#endif
        uint32_t u_iface = g_d3d_bridge.last_unhandled_iface;
        uint32_t u_slot = g_d3d_bridge.last_unhandled_slot;
        ps_fast_unlock(&g_d3d_lock);
        c->rsp += 8;
        if (__builtin_expect(!ok, 0)) {
            PSRecompLog("[recomp/d3d11] unhandled COM thunk 0x%llx (iface=%u slot=%u)\n",
                        (unsigned long long)target, u_iface, u_slot);
        } else if (__builtin_expect((c->rax & 0x80000000ULL) != 0, 0)) {
            uint64_t rel = target - PS_D3D11_THUNK_BASE;
            PSRecompLog("[recomp/d3d11] COM FAILED hr=0x%x (iface=%u slot=%u self=0x%llx rdx=0x%llx r8=0x%llx r9=0x%llx)\n",
                        (unsigned)c->rax, (unsigned)(rel >> 12), (unsigned)((rel & 0xfffu) >> 3),
                        (unsigned long long)c->rcx, (unsigned long long)c->rdx,
                        (unsigned long long)c->r8, (unsigned long long)c->r9);
        }
        return 1;
    }
    return 0;
}


// ---------------- D3D11.DLL & DXGI.DLL (wired to PSD3D11ComBridge!) ----------------

void I_dxgi_dll_CreateDXGIFactory(CPU *c) {
    if (!g_d3d_com_mapped) { c->rax=0x8007000eu; return; }
    PSRecompLog("[recomp/dxgi] CreateDXGIFactory(riid=0x%llx, ppFactory=0x%llx)\n",
                (unsigned long long)c->rcx, (unsigned long long)c->rdx);
    uint64_t regs[16] = {
        c->rax, c->rcx, c->rdx, c->rbx, c->rsp, c->rbp, c->rsi, c->rdi,
        c->r8,  c->r9,  c->r10, c->r11, c->r12, c->r13, c->r14, c->r15
    };
    ps_fast_lock(&g_d3d_lock);
    PSD3D11ComCreateDXGIFactory(&g_d3d_bridge, regs);
    ps_fast_unlock(&g_d3d_lock);
    c->rax = regs[PS_X64_RAX];
}

void I_d3d11_dll_D3D11CreateDevice(CPU *c) {
    if (!g_d3d_com_mapped) { c->rax=0x8007000eu; return; }
    PSRecompLog("[recomp/d3d11] D3D11CreateDevice(adapter=0x%llx, driver=%u, flags=0x%x)\n",
                (unsigned long long)c->rcx, (unsigned)c->rdx, (unsigned)c->r9);
    uint64_t regs[16] = {
        c->rax, c->rcx, c->rdx, c->rbx, c->rsp, c->rbp, c->rsi, c->rdi,
        c->r8,  c->r9,  c->r10, c->r11, c->r12, c->r13, c->r14, c->r15
    };
    ps_fast_lock(&g_d3d_lock);
    PSD3D11ComD3D11CreateDevice(&g_d3d_bridge, regs);
    ps_fast_unlock(&g_d3d_lock);
    c->rax = regs[PS_X64_RAX];
}


#ifndef __APPLE__
// ---------------- Headless CPU-RAM D3D11 backend (for local bring-up) ----------------

typedef struct HeadlessRes {
    void *mem;
    uint32_t size;
    uint32_t row_pitch;
} HeadlessRes;

static HeadlessRes *g_hl_res;

static int hl_create_buffer(void *u, PSHandleId id, const PSD3D11BufferDesc *desc, const PSD3D11SubresourceData *init) {
    (void)u;
    if (!g_hl_res || id >= PS_D3D11_MAX_OBJECTS) return 0;
    uint32_t sz = desc->ByteWidth ? desc->ByteWidth : 16u;
    void *m = calloc(1, sz);
    if (!m) return 0;
    if (init && init->pSysMem) memcpy(m, init->pSysMem, sz);
    g_hl_res[id].mem = m;
    g_hl_res[id].size = sz;
    g_hl_res[id].row_pitch = sz;
    return 1;
}

static int hl_create_tex2d(void *u, PSHandleId id, const PSD3D11Tex2DDesc *desc, const PSD3D11SubresourceData *init) {
    (void)u; (void)init;
#ifdef _WIN32
    if (g_d3d_rt_ptr->fixed_display && (desc->BindFlags & (PS_D3D_BIND_RTV | PS_D3D_BIND_DSV)) &&
        desc->Width >= 600 && desc->Height != desc->Width)
        PSRecompLog("[display] target %ux%u format %u bind %u\n", desc->Width, desc->Height, desc->Format, desc->BindFlags);
#endif
    if (!g_hl_res || id >= PS_D3D11_MAX_OBJECTS) return 0;
    uint32_t rp = (desc->Width ? desc->Width : 1u) * 4u;
    uint32_t sz = rp * (desc->Height ? desc->Height : 1u);
    if (sz > (64u << 20)) sz = 64u << 20;
    void *m = calloc(1, sz);
    if (!m) return 0;
    g_hl_res[id].mem = m;
    g_hl_res[id].size = sz;
    g_hl_res[id].row_pitch = rp;
    return 1;
}

static void hl_destroy(void *u, PSHandleId id, PSObjKind kind) {
    (void)u; (void)kind;
    if (g_hl_res && id < PS_D3D11_MAX_OBJECTS && g_hl_res[id].mem) {
        free(g_hl_res[id].mem);
        g_hl_res[id].mem = NULL;
        g_hl_res[id].size = 0;
    }
}

static int hl_map(void *u, PSHandleId id, uint32_t sub, uint32_t map_type, PSD3D11MappedSubresource *out) {
    (void)u; (void)sub; (void)map_type;
    if (!g_hl_res || id >= PS_D3D11_MAX_OBJECTS) return 0;
    if (!g_hl_res[id].mem) {
        g_hl_res[id].mem = calloc(1, 65536);
        g_hl_res[id].size = 65536;
        g_hl_res[id].row_pitch = 65536;
    }
    out->pData = g_hl_res[id].mem;
    out->RowPitch = g_hl_res[id].row_pitch;
    out->DepthPitch = g_hl_res[id].size;
    return 1;
}

#ifdef _WIN32
typedef struct {
    unsigned start_frame;
    unsigned end_frame;
    uint16_t mask;
} HLPressEvent;

static uint16_t hl_button_mask(const char *name, size_t len) {
    static const struct { const char *name; uint16_t mask; } map[] = {
        {"Up", 0x0001}, {"Down", 0x0002}, {"Left", 0x0004}, {"Right", 0x0008},
        {"Start", 0x0010}, {"Back", 0x0020}, {"LS", 0x0040}, {"RS", 0x0080},
        {"LB", 0x0100}, {"RB", 0x0200},
        {"A", 0x1000}, {"B", 0x2000}, {"X", 0x4000}, {"Y", 0x8000},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        if (strlen(map[i].name) == len && _strnicmp(map[i].name, name, len) == 0) {
            return map[i].mask;
        }
    }
    return 0;
}
#endif

static int hl_present(void *u, PSHandleId sc, PSHandleId bb, uint32_t sync, uint32_t flags) {
    (void)u; (void)sc; (void)bb; (void)sync; (void)flags;
    static uint32_t frame = 0;
    frame++;
#ifdef _WIN32
    static unsigned test_frames;
    static HLPressEvent press_events[32];
    static unsigned press_count;
    static uint16_t prev_buttons;
    static PSRecompGamepadState test_pad;
    static unsigned prev_w, prev_h;
    static const char *resizes;
    const PSD3D11Tex2DDesc *back = &g_d3d_rt_ptr->objects[bb].u.tex2d;
    if (prev_w != back->Width || prev_h != back->Height || frame == 60) {
        prev_w = back->Width;
        prev_h = back->Height;
        const PSD3D11Viewport *vp = g_d3d_rt_ptr->immediate.vp;
        PSRecompLog("[display] frame %u client %ux%u backbuffer %ux%u viewport %.0fx%.0f at %.0f,%.0f\n",
                    frame, g_d3d_rt_ptr->display_width, g_d3d_rt_ptr->display_height,
                    prev_w, prev_h, vp->Width, vp->Height, vp->TopLeftX, vp->TopLeftY);
    }
    if (frame == 1) {
        resizes = getenv("PEAKSOULS_TEST_RESIZE");
        const char *limit = getenv("PEAKSOULS_TEST_FRAMES");
        if (limit) test_frames = (unsigned)strtoul(limit, NULL, 10);
        const char *press = getenv("PEAKSOULS_TEST_PRESS");
        if (press && *press) {
            const char *p = press;
            while (*p && press_count < 32) {
                while (*p == ',' || *p == ' ' || *p == ';') ++p;
                if (!*p) break;
                char *end = NULL;
                unsigned long when = strtoul(p, &end, 10);
                if (!when || when > UINT32_MAX - 600 || *end != ':') {
                    PSRecompLog("[headless] expected PEAKSOULS_TEST_PRESS=frame:Button[:hold][,...] (e.g. 920:A,1040:Down,1080:A)\n");
                    exit(2);
                }
                const char *btn = end + 1;
                const char *sep = btn;
                while (*sep && *sep != ',' && *sep != ';' && *sep != ':' && *sep != ' ') ++sep;
                uint16_t mask = hl_button_mask(btn, (size_t)(sep - btn));
                if (!mask) {
                    PSRecompLog("[headless] unknown button in PEAKSOULS_TEST_PRESS near '%s'\n", btn);
                    exit(2);
                }
                unsigned long hold = 6;
                if (*sep == ':') {
                    char *hend = NULL;
                    hold = strtoul(sep + 1, &hend, 10);
                    if (!hold || hold > 600) hold = 6;
                    sep = hend;
                }
                press_events[press_count++] = (HLPressEvent){
                    .start_frame = (unsigned)when,
                    .end_frame = (unsigned)(when + hold),
                    .mask = mask,
                };
                p = sep;
            }
            if (press_count > 0) {
                test_pad.connected = 1;
                PSRecompSetGamepad(&test_pad);
            }
        }
    }
    if (resizes && *resizes) {
        unsigned when, w, h;
        if (sscanf(resizes, "%u:%ux%u", &when, &w, &h) != 3 || when < frame) {
            PSRecompLog("[headless] expected PEAKSOULS_TEST_RESIZE=frame:WIDTHxHEIGHT[,...]\n");
            exit(2);
        }
        if (when == frame) {
            if (!PSD3D11RequestDisplaySize(g_d3d_rt_ptr, w, h)) exit(2);
            resizes = strchr(resizes, ',');
            if (resizes) ++resizes;
        }
    }
    if (press_count > 0) {
        uint16_t buttons = 0;
        for (unsigned i = 0; i < press_count; ++i) {
            if (frame >= press_events[i].start_frame && frame < press_events[i].end_frame) {
                buttons |= press_events[i].mask;
            }
        }
        if (buttons != prev_buttons) {
            prev_buttons = buttons;
            test_pad.buttons = buttons;
            PSRecompSetGamepad(&test_pad);
            PSRecompLog("[headless] frame %u XInput buttons 0x%04x\n", frame, buttons);
        }
    }
    if (test_frames && frame == test_frames) {
        PSRecompLog("[headless] completed %u frames with %u draws\n", frame, g_d3d_rt_ptr->stats.draws);
        exit(0);
    }
#endif
    if (frame <= 10 || (frame % 60) == 0) {
        PSRecompLog("[recomp/d3d11] PRESENT FRAME #%u! (draws=%u clears=%u shaders=%u tex2d=%u bufs=%u)\n",
                    frame, g_d3d_rt_ptr->stats.draws, g_d3d_rt_ptr->stats.clears,
                    g_d3d_rt_ptr->stats.shaders_created, g_d3d_rt_ptr->stats.tex2d_created, g_d3d_rt_ptr->stats.buffers_created);
    }
    return 1;
}

#endif

void ps_recomp_d3d_reset(void) {
    g_d3d_com_mapped = 0;
    g_ps_ui_wide = 0;
    g_ps_temporal = NULL;
    memset(&g_ps_temporal_fallback, 0, sizeof g_ps_temporal_fallback);
    memset(g_ps_ui_stats, 0, sizeof g_ps_ui_stats);
    memset(&g_d3d_bridge, 0, sizeof g_d3d_bridge);
    free(g_d3d_obj_mem);
    free(g_d3d_vtbl_mem);
    g_d3d_obj_mem = NULL;
    g_d3d_vtbl_mem = NULL;
    g_d3d_rt_ptr = NULL;
}

void ps_recomp_d3d_init(void) {
    memset(g_ps_ui_stats, 0, sizeof g_ps_ui_stats);
#ifndef __APPLE__
    if (!g_d3d_rt_ptr) {
        if (!g_d3d_rt_owned) g_d3d_rt_owned = (PSD3D11Runtime *)calloc(1, sizeof(*g_d3d_rt_owned));
        if (!g_hl_res) g_hl_res = (HeadlessRes *)calloc(PS_D3D11_MAX_OBJECTS, sizeof(*g_hl_res));
        g_d3d_rt_ptr = g_d3d_rt_owned;
        if (g_d3d_rt_ptr) {
            PSD3D11Backend bk;
            memset(&bk, 0, sizeof bk);
            bk.create_buffer = hl_create_buffer;
            bk.create_tex2d = hl_create_tex2d;
            bk.destroy_object = hl_destroy;
            bk.map_resource = hl_map;
            bk.present = hl_present;
            unsigned w = 1280, h = 720, fixed = 0;
#ifdef _WIN32
            const char *size = getenv("PEAKSOULS_TEST_RESOLUTION");
            unsigned x, y;
            if (size && sscanf(size, "%ux%u", &x, &y) == 2 && x >= 800 && y >= 450 && x <= 4096 && y <= 4096) {
                w = x; h = y; fixed = 1;
            }
#endif
            PSD3D11Init(g_d3d_rt_ptr, &bk, w, h);
            g_d3d_rt_ptr->fixed_display = fixed;
        }
    }
#endif
    PSD3D11ComInit(&g_d3d_bridge, g_d3d_rt_ptr, NULL);
    g_ps_ui_wide = (g_d3d_rt_ptr && PSUIWide(g_d3d_rt_ptr->display_width, g_d3d_rt_ptr->display_height)) ? 1u : 0u;
    g_d3d_bridge.clock_ns = host_monotonic_ns;
    g_d3d_bridge.direct_host_mem = 1;
    d3d_map_com_tables();
}
