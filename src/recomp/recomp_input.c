// Guest USER32 windowing, WINMM timing, XInput, and DirectInput8 shims.
#include "recomp_internal.h"

// ---------------- USER32.DLL ----------------

static const uint64_t MAIN_HWND = 0x00010001ULL;
static const uint64_t DESKTOP_HWND = 0x00010000ULL;
static uint64_t g_window_proc;
static uint32_t g_window_tid;
static _Atomic uint32_t g_client_extent;
// Store both coordinates in one word so input and render threads agree.
static uint64_t g_cursor_pos;
static void set_window_extent(uint32_t w, uint32_t h) {
    atomic_store_explicit(&g_client_extent, w | (h << 16), memory_order_relaxed);
    __atomic_store_n(&g_cursor_pos, ((uint64_t)(h / 2) << 32) | (w / 2), __ATOMIC_RELAXED);
}
void ps_recomp_init_window(void) {
    g_window_proc = 0;
    g_window_tid = 0;
    set_window_extent(g_d3d_rt_ptr->display_width, g_d3d_rt_ptr->display_height);
}

void I_user32_dll_RegisterClassExW(CPU *c) {
    uint64_t wndproc = c->rcx ? rd64(c->rcx + 8) : 0;
    g_window_proc = wndproc;
    PSRecompLog("[recomp/user32] RegisterClassExW(wndproc=0x%llx)\n", (unsigned long long)wndproc);
    c->rax = 0xc001;
}
void I_user32_dll_CreateWindowExW(CPU *c) {
    g_window_tid = cur_tid(c);
    char title[256] = {0};
    if (c->r8) w16_to_utf8(c->r8, title, sizeof title);
    PSRecompLog("[recomp/user32] CreateWindowExW(title=\"%s\", w=%d, h=%d) -> HWND 0x%llx\n",
                title, (int)arg7(c), (int)arg8(c), (unsigned long long)MAIN_HWND);
    c->rax = MAIN_HWND;
}
void I_user32_dll_ShowWindow(CPU *c) { (void)c; c->rax = 1; }
void I_user32_dll_UpdateWindow(CPU *c) { (void)c; c->rax = 1; }
void I_user32_dll_SetForegroundWindow(CPU *c) { (void)c; c->rax = 1; }
void I_user32_dll_SetWindowPos(CPU *c) { (void)c; c->rax = 1; }
void I_user32_dll_GetWindowRect(CPU *c) {
    if (c->rdx) {
        wr32(c->rdx, 0); wr32(c->rdx+4, 0);
        uint32_t size = atomic_load_explicit(&g_client_extent, memory_order_relaxed);
        wr32(c->rdx+8, size & 0xffffu); wr32(c->rdx+12, size >> 16);
    }
    c->rax = 1;
}
void I_user32_dll_GetClientRect(CPU *c) {
    I_user32_dll_GetWindowRect(c);
}
void I_user32_dll_AdjustWindowRectEx(CPU *c) { (void)c; c->rax = 1; }

// Build 9527516 asks the platform for its final window dimensions after
// reading GraphicsConfig. These out parameters are also the renderer size.
static void scholar_window_size(CPU *c) {
    wr32(c->rdx, g_d3d_rt_ptr->display_width);
    wr32(c->r8, g_d3d_rt_ptr->display_height);
    wr8(c->r9, 1);
    c->rax = 1;
}

int PSRecompInstallDisplay(void) {
    if (!g_d3d_rt_ptr || !g_d3d_rt_ptr->fixed_display) return 1;
    const uint64_t slot = 0x1410db028ull + 0x110;
    if (slot < gimage_base || slot + 8 > gimage_base + gimage_size || rd64(slot) != 0x1402ee690ull) {
        PSRecompLog("[display] Unexpected Scholar window callback\n");
        return 0;
    }
    wr64(slot, PSRecompHostFn(scholar_window_size, "Scholar window size"));
    return 1;
}
void I_user32_dll_GetSystemMetrics(CPU *c) {
    int idx = (int)c->rcx;
    uint32_t size = atomic_load_explicit(&g_client_extent, memory_order_relaxed);
    if (idx == 0 || idx == 16 || idx == 78) c->rax = size & 0xffffu;
    else if (idx == 1 || idx == 17 || idx == 79) c->rax = size >> 16;
    else c->rax = 0;
}
void I_user32_dll_LoadCursorW(CPU *c) { (void)c; c->rax = 0x1001; }
void I_user32_dll_LoadIconW(CPU *c) { (void)c; c->rax = 0x1002; }
void I_user32_dll_SetCursor(CPU *c) { (void)c; c->rax = 0x1001; }
void I_user32_dll_ShowCursor(CPU *c) { (void)c; c->rax = 0; }
void I_user32_dll_GetWindowLongW(CPU *c) { (void)c; c->rax = 0x10cf0000; }
void I_user32_dll_SetWindowLongW(CPU *c) { (void)c; c->rax = 0x10cf0000; }
void I_user32_dll_GetDesktopWindow(CPU *c) { c->rax = DESKTOP_HWND; }
void I_user32_dll_GetActiveWindow(CPU *c) { (void)c; c->rax = MAIN_HWND; }
void I_user32_dll_IsIconic(CPU *c) { (void)c; c->rax = 0; }
void I_user32_dll_IsZoomed(CPU *c) { (void)c; c->rax = 0; }

// WM_SIZE reads GetClientRect, presents the old frame, then releases and
// rebuilds the swapchain, depth, HDR and post-process targets. Never enter
// the window procedure with the D3D lock held or from the UIKit thread.
static void resize_window(CPU *c, PSD3D11Runtime *rt, uint32_t size) {
    uint32_t w = size & 0xffffu, h = size >> 16;
    int applied = rt->display_width == w && rt->display_height == h;
    if (!applied && g_window_proc) {
        set_window_extent(w, h);
        const uint64_t args[] = { MAIN_HWND, 5 /* WM_SIZE */, 0 /* SIZE_RESTORED */, size };
        CPU callback = *c;
        PSRecompGuestCall(&callback, g_window_proc, 4, args);
    }
    ps_fast_lock(&g_d3d_lock);
    for (unsigned i = 0; !applied && i < PS_D3D11_MAX_SWAPCHAINS; ++i) {
        if (!rt->swapchain_used[i] || rt->swapchain_pool[i].desc.OutputWindow != MAIN_HWND) continue;
        PSHandleId bb = rt->swapchain_pool[i].backbuffers[0];
        if (!bb) continue;
        const PSD3D11Tex2DDesc *desc = &rt->objects[bb].u.tex2d;
        applied = desc->Width == w && desc->Height == h;
    }
    if (applied) {
        rt->display_width = w;
        rt->display_height = h;
    } else {
        set_window_extent(rt->display_width, rt->display_height);
    }
    if (rt->backend.display_changed) rt->backend.display_changed(rt->backend.user, applied);
    ps_fast_unlock(&g_d3d_lock);
}

// Scholar pumps messages once per game loop. Discovery and gameplay may
// both call XInputGetState in that loop, in either order.
static _Atomic uint32_t g_input_frame;
void I_user32_dll_PeekMessageW(CPU *c) {
    atomic_fetch_add_explicit(&g_input_frame, 1, memory_order_relaxed);
#ifdef __APPLE__
    if (PSAOTCancelled()) {
        PSAOTExit(0);
        I_kernel32_dll_ExitThread(c);
        return;
    }
#endif
    PSD3D11Runtime *rt = g_d3d_rt_ptr;
    if (rt && __atomic_load_n(&rt->display_request, __ATOMIC_RELAXED) && g_window_tid == cur_tid(c)) {
        uint32_t size = __atomic_exchange_n(&rt->display_request, 0, __ATOMIC_ACQUIRE);
        if (size) resize_window(c, rt, size);
    }
    static int peek_log = 0;
    if (peek_log < 5) {
        peek_log++;
        PSRecompLog("[recomp/user32] PeekMessageW #%d (in main loop! draws=%u presents=%u shaders=%u tex2d=%u bufs=%u)\n",
                    peek_log, g_d3d_rt_ptr->stats.draws, g_d3d_rt_ptr->stats.presents,
                    g_d3d_rt_ptr->stats.shaders_created, g_d3d_rt_ptr->stats.tex2d_created, g_d3d_rt_ptr->stats.buffers_created);
    }
#ifdef _WIN32
    else if ((++peek_log % 60) == 0) {
        PSRecompLog("[recomp/user32] PeekMessageW #%d (in main loop! draws=%u presents=%u shaders=%u tex2d=%u bufs=%u)\n",
                    peek_log, g_d3d_rt_ptr->stats.draws, g_d3d_rt_ptr->stats.presents,
                    g_d3d_rt_ptr->stats.shaders_created, g_d3d_rt_ptr->stats.tex2d_created, g_d3d_rt_ptr->stats.buffers_created);
    }
#endif
    c->rax = 0;
}
void I_user32_dll_TranslateMessage(CPU *c) { (void)c; c->rax = 0; }
void I_user32_dll_DispatchMessageW(CPU *c) { (void)c; c->rax = 0; }
void I_user32_dll_DefWindowProcW(CPU *c) { (void)c; c->rax = 0; }
void I_user32_dll_GetProcessWindowStation(CPU *c) { (void)c; c->rax = 0x2001; }
void I_user32_dll_GetUserObjectInformationW(CPU *c) {
    if (c->r8 && c->r9 >= 12) { wr32(c->r8 + 8, 1); } // WSF_VISIBLE
    c->rax = 1;
}
void I_user32_dll_LoadStringW(CPU *c) {
    uint32_t id = (uint32_t)c->rdx;
    uint64_t buf = c->r8;
    int cap = (int)c->r9;
    const char *s = (id == 109) ? "DarkSouls2" : "DARK SOULS II";
    if (!buf || cap <= 0) { c->rax = 0; return; }
    c->rax = utf8_to_w16(s, buf, (size_t)cap);
}
void I_user32_dll_FindWindowW(CPU *c) { (void)c; c->rax = 0; }
void I_user32_dll_LoadAcceleratorsW(CPU *c) { (void)c; c->rax = 0; }
void I_user32_dll_GetCursorPos(CPU *c) {
    if (!c->rcx) { *cur_last_error(c) = 87; c->rax = 0; return; }
    uint64_t xy = __atomic_load_n(&g_cursor_pos, __ATOMIC_RELAXED);
    wr32(c->rcx, (uint32_t)xy);
    wr32(c->rcx+4, (uint32_t)(xy >> 32));
    c->rax = 1;
}
void I_user32_dll_SetCursorPos(CPU *c) {
    int32_t x = (int32_t)c->rcx, y = (int32_t)c->rdx;
    uint32_t size = atomic_load_explicit(&g_client_extent, memory_order_relaxed);
    int32_t w = size & 0xffffu, h = size >> 16;
    x = x < 0 ? 0 : x >= w ? w-1 : x;
    y = y < 0 ? 0 : y >= h ? h-1 : y;
    __atomic_store_n(&g_cursor_pos, ((uint64_t)y << 32) | (uint32_t)x, __ATOMIC_RELAXED);
    c->rax = 1;
}
// The borderless guest window and desktop share an origin. Converting a
// point preserves its signed coordinates, including points outside the window.
static void convert_point(CPU *c) {
    if (c->rcx != MAIN_HWND && c->rcx != DESKTOP_HWND) {
        *cur_last_error(c) = 1400; c->rax = 0; return;
    }
    if (!c->rdx) { *cur_last_error(c) = 87; c->rax = 0; return; }
    c->rax = 1;
}
void I_user32_dll_ClientToScreen(CPU *c) { convert_point(c); }
void I_user32_dll_ScreenToClient(CPU *c) { convert_point(c); }
void I_user32_dll_SetMenu(CPU *c) { (void)c; c->rax = 1; }
void I_advapi32_dll_InitializeSecurityDescriptor(CPU *c) {
    if (c->rcx) memset((void *)(uintptr_t)c->rcx, 0, 40);
    c->rax = 1;
}
void I_advapi32_dll_SetSecurityDescriptorDacl(CPU *c) { (void)c; c->rax = 1; }

void I_user32_dll_MessageBoxW(CPU *c) {
    char body[512] = {0}, cap[256] = {0};
    w16_to_utf8(c->rdx, body, sizeof body);
    w16_to_utf8(c->r8, cap, sizeof cap);
    PSRecompLog("[recomp/user32] MessageBoxW(\"%s\", \"%s\")\n", cap, body);
    c->rax = 1; // IDOK
}

// ---------------- OLE32 / ADVAPI32 / SHELL32 / WINMM / INPUT ----------------

void I_ole32_dll_CoInitialize(CPU *c) { (void)c; c->rax = 0; }
void I_ole32_dll_CoInitializeEx(CPU *c) { (void)c; c->rax = 0; }
void I_ole32_dll_CoUninitialize(CPU *c) { (void)c; }
void I_ole32_dll_CoTaskMemAlloc(CPU *c) { c->rax = ps_heap_alloc((size_t)c->rcx, 1); }
void I_ole32_dll_CoTaskMemFree(CPU *c) { ps_heap_free(c->rcx); }
void I_advapi32_dll_GetUserNameW(CPU *c) {
    if (c->rcx && c->rdx) {
        uint32_t cap = rd32(c->rdx);
        size_t n = utf8_to_w16("Player", c->rcx, cap);
        wr32(c->rdx, (uint32_t)(n + 1));
    }
    c->rax = 1;
}
void I_kernel32_dll_SetErrorMode(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_FormatMessageW(CPU *c) { (void)c; c->rax = 0; }
void I_shell32_dll_CommandLineToArgvW(CPU *c) {
    uint64_t out_argc = c->rdx;
    uint64_t arr = ps_heap_alloc(16 + 128, 1);
    uint64_t str = arr + 16;
    utf8_to_w16("C:\\Game\\DarkSoulsII.exe", str, 64);
    wr64(arr, str);
    wr64(arr + 8, 0);
    if (out_argc) wr32(out_argc, 1);
    c->rax = arr;
}
void I_ws2_32_dll__115(CPU *c) { // WSAStartup
    if (c->rdx) {
        memset((void *)(uintptr_t)c->rdx, 0, 408);
        wr16(c->rdx + 0, (uint16_t)c->rcx);
        wr16(c->rdx + 2, 0x0202);
    }
    c->rax = 0;
}
void I_ws2_32_dll__116(CPU *c) { (void)c; c->rax = 0; } // WSACleanup
// Only Scholar's WinSock imports use the offline service. Valve's native
// HTTPS/WebSocket traffic is handled by the phone, outside this guest.
static void offline_error(CPU *c, uint32_t error, uint64_t value) {
    PSRecompThread(c)->wsa_error=error;
    c->rax=value;
}
void I_ws2_32_dll__111(CPU *c) { c->rax=PSRecompThread(c)->wsa_error; }
void I_ws2_32_dll__112(CPU *c) { PSRecompThread(c)->wsa_error=(uint32_t)c->rcx; }
void I_ws2_32_dll__23(CPU *c) { offline_error(c,10050,~0ULL); } // socket
void I_ws2_32_dll_WSASocketW(CPU *c) { offline_error(c,10050,~0ULL); }
void I_ws2_32_dll__4(CPU *c) { offline_error(c,10051,~0ULL); } // connect
void I_ws2_32_dll_getaddrinfo(CPU *c) {
    if (c->r9) wr64(c->r9,0);
    offline_error(c,11001,11001);
}
void I_ws2_32_dll_freeaddrinfo(CPU *c) { (void)c; }
void I_ws2_32_dll__51(CPU *c) { offline_error(c,11001,0); }
void I_ws2_32_dll__52(CPU *c) { offline_error(c,11001,0); }
void I_ws2_32_dll__55(CPU *c) { offline_error(c,11004,0); }
void I_ws2_32_dll__56(CPU *c) { offline_error(c,11004,0); }
void I_ws2_32_dll__57(CPU *c) {
    if (!c->rcx || (int)c->rdx<10) { offline_error(c,10014,~0ULL); return; }
    memcpy((void *)(uintptr_t)c->rcx,"localhost",10);
    c->rax=0;
}
void I_ws2_32_dll__8(CPU *c) { c->rax=__builtin_bswap32((uint32_t)c->rcx); }
void I_ws2_32_dll__9(CPU *c) { c->rax=__builtin_bswap16((uint16_t)c->rcx); }
void I_ws2_32_dll__15(CPU *c) { I_ws2_32_dll__9(c); }
void I_ws2_32_dll__11(CPU *c) {
    const char *s=(const char *)(uintptr_t)c->rcx;
    uint32_t addr=0;
    c->rax=0xffffffff;
    if (!s) return;
    for (unsigned i=0;i<4;i++) {
        unsigned v=0;
        if (*s<'0' || *s>'9') return;
        do { v=v*10+(*s++-'0'); if (v>255) return; } while (*s>='0' && *s<='9');
        if (*s++!=(i==3?0:'.')) return;
        addr|=v<<(8*i);
    }
    c->rax=addr;
}
void I_ws2_32_dll__12(CPU *c) {
    char *s=PSRecompThread(c)->ipv4;
    uint32_t a=(uint32_t)c->rcx;
    snprintf(s,16,"%u.%u.%u.%u",a&255,(a>>8)&255,(a>>16)&255,a>>24);
    c->rax=(uintptr_t)s;
}
void I_ws2_32_dll__151(CPU *c) { c->rax=0; } // no socket in a read/write set
// No socket handles exist while offline. Reject socket-only operations.
#define BAD_SOCKET(name) void I_ws2_32_dll_##name(CPU *c) { offline_error(c,10038,~0ULL); }
BAD_SOCKET(_1) BAD_SOCKET(_2) BAD_SOCKET(_3) BAD_SOCKET(_5) BAD_SOCKET(_6)
BAD_SOCKET(_7) BAD_SOCKET(_10) BAD_SOCKET(_13) BAD_SOCKET(_16) BAD_SOCKET(_17)
BAD_SOCKET(_18) BAD_SOCKET(_19) BAD_SOCKET(_20) BAD_SOCKET(_21) BAD_SOCKET(_22)
BAD_SOCKET(_101) BAD_SOCKET(WSAEventSelect)
#undef BAD_SOCKET
void I_ws2_32_dll_WSAEnumNetworkEvents(CPU *c) {
    if (c->rdx) {
        ps_mutex_lock(&g_sync_lock);
        GuestHandle *h = ps_get_handle_locked(c->rdx);
        if (h && h->kind == H_EVENT) ps_event_reset_locked(h);
        ps_mutex_unlock(&g_sync_lock);
    }
    offline_error(c, 10038, ~0ULL);
}

// DirectShow is unavailable on the phone. Never return S_OK with a null
// interface. Scholar handles a negative HRESULT by disposing the graph.
void I_ole32_dll_CoCreateInstance(CPU *c) {
    uint64_t output=arg5(c);
    if (output) wr64(output,0);
    c->rax=output ? 0x80040154u : 0x80004003u;
}
void I_ws2_32_dll_WSACreateEvent(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_EVENT);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (gh) ps_event_init_locked(gh, 1, 0);
    ps_mutex_unlock(&g_sync_lock);
    if (gh) c->rax=h;
    else offline_error(c,8,0);
}
void I_ws2_32_dll_WSAResetEvent(CPU *c) { I_kernel32_dll_ResetEvent(c); }
void I_ws2_32_dll_WSASetEvent(CPU *c) { I_kernel32_dll_SetEvent(c); }
void I_ws2_32_dll_WSACloseEvent(CPU *c) { I_kernel32_dll_CloseHandle(c); }
void I_ws2_32_dll_WSAWaitForMultipleEvents(CPU *c) {
    if (!c->rdx || !c->rcx || c->rcx>64) { offline_error(c,10022,0xffffffffu); return; }
    ps_mutex_lock(&g_sync_lock);
    for (unsigned i=0;i<c->rcx;i++) {
        GuestHandle *h=ps_get_handle_locked(rd64(c->rdx+i*8));
        if (!h || h->kind!=H_EVENT) {
            ps_mutex_unlock(&g_sync_lock);
            offline_error(c,6,0xffffffffu);
            return;
        }
    }
    ps_mutex_unlock(&g_sync_lock);
    I_kernel32_dll_WaitForMultipleObjects(c);
}

void I_shell32_dll_SHGetFolderPathW(CPU *c) {
    if (arg5(c)) utf8_to_w16("C:\\Users\\Player\\AppData\\Roaming", arg5(c), 260);
    c->rax = 0; // S_OK
}
void I_winmm_dll_timeBeginPeriod(CPU *c) { (void)c; c->rax = 0; }
void I_winmm_dll_timeEndPeriod(CPU *c) { (void)c; c->rax = 0; }
void I_winmm_dll_timeGetTime(CPU *c) { c->rax = (uint32_t)(host_monotonic_ns() / 1000000ULL); }
// The overlay can publish its initial state before the guest thread starts.
static PSFastLock g_pad_lock = PS_FAST_LOCK_INIT;

// Store only changes in controls that can be tapped. Sampling every stick
// motion or analog trigger step would turn a rapid pull into a long backlog.
enum {
    PAD_LT = 1u << 16, PAD_RT = 1u << 17,
    PAD_TRIGGER_THRESHOLD = 30, // XINPUT_GAMEPAD_TRIGGER_THRESHOLD
    PAD_TRANSITIONS = 8,
};
typedef struct {
    uint32_t down;
    uint8_t lt, rt;
} PadTransition;
static PadTransition g_pending[PAD_TRANSITIONS];
static unsigned g_pending_head, g_pending_count;
static PSRecompGamepadState g_live_pad, g_reported_pad;
static uint32_t g_pad_frame, g_gamepad_packet;

static PadTransition *pad_transition(unsigned offset) {
    return &g_pending[(g_pending_head + offset) % PAD_TRANSITIONS];
}

static uint32_t pad_down(const PSRecompGamepadState *pad) {
    return pad->buttons |
           (pad->left_trigger > PAD_TRIGGER_THRESHOLD ? PAD_LT : 0) |
           (pad->right_trigger > PAD_TRIGGER_THRESHOLD ? PAD_RT : 0);
}

void PSRecompSetGamepad(const PSRecompGamepadState *state) {
    ps_fast_lock(&g_pad_lock);
    if (!state || !state->connected) {
        g_live_pad = g_reported_pad = (PSRecompGamepadState){0};
        g_pending_count = 0;
    } else {
        uint32_t down = pad_down(state);
        if (down != pad_down(&g_live_pad)) {
            // Resynchronize on overflow instead of replaying old actions
            // after a stall. The live state always includes held controls.
            if (g_pending_count == PAD_TRANSITIONS) g_pending_count = 0;
            *pad_transition(g_pending_count++) = (PadTransition){down, state->left_trigger, state->right_trigger};
        } else if (g_pending_count) {
            PadTransition *last = pad_transition(g_pending_count - 1);
            if (state->left_trigger > last->lt) last->lt = state->left_trigger;
            if (state->right_trigger > last->rt) last->rt = state->right_trigger;
        }
        g_live_pad = *state;
        g_live_pad._pad = 0;
    }
    ps_fast_unlock(&g_pad_lock);
}

static void sample_pad_locked(uint32_t frame) {
    PSRecompGamepadState pad = g_live_pad;
    uint32_t previous = pad_down(&g_reported_pad);
    uint32_t held = previous, pressed = 0;
    uint8_t peak_lt = 0, peak_rt = 0;
    unsigned used = 0;
    for (; used < g_pending_count; ++used) {
        PadTransition next = *pad_transition(used);
        uint32_t rising = next.down & ~held;
        // A newly pressed control needs a visible down frame. A re-press
        // needs a visible up frame. Separate successive presses, but keep
        // simultaneous buttons from the same hardware report together.
        if ((pressed & ~next.down) || (rising && (pressed || (rising & previous)))) break;
        pressed |= rising;
        held = next.down;
        pad.buttons = (uint16_t)held;
        pad.left_trigger = next.lt;
        pad.right_trigger = next.rt;
        if (next.lt > peak_lt) peak_lt = next.lt;
        if (next.rt > peak_rt) peak_rt = next.rt;
    }
    if (used) {
        g_pending_head = (g_pending_head + used) % PAD_TRANSITIONS;
        g_pending_count -= used;
        if (!g_pending_count) pad = g_live_pad;
        if (pressed & PAD_LT) pad.left_trigger = peak_lt;
        if (pressed & PAD_RT) pad.right_trigger = peak_rt;
    }
    // XInput packet numbers track what the guest actually sees, including
    // releases and re-presses delivered after hardware callbacks stop.
    if (memcmp(&pad, &g_reported_pad, sizeof pad)) ++g_gamepad_packet;
    g_reported_pad = pad;
    g_pad_frame = frame;
}

void I_xinput1_3_dll__2(CPU *c) { // XInputGetState(dwUserIndex, pState)
    uint64_t out = c->rdx;
    if ((uint32_t)c->rcx != 0 || !out) { c->rax = 1167; return; }
    ps_fast_lock(&g_pad_lock);
    uint32_t frame = atomic_load_explicit(&g_input_frame, memory_order_relaxed);
    if (g_live_pad.connected && (!g_reported_pad.connected || g_pad_frame != frame))
        sample_pad_locked(frame);
    PSRecompGamepadState pad = g_reported_pad;
    uint32_t pkt = g_gamepad_packet;
    ps_fast_unlock(&g_pad_lock);
    if (!pad.connected) { c->rax = 1167; return; } // ERROR_DEVICE_NOT_CONNECTED
    wr32(out + 0, pkt);
    wr16(out + 4, pad.buttons);
    wr8(out + 6, pad.left_trigger);
    wr8(out + 7, pad.right_trigger);
    wr16(out + 8, (uint16_t)pad.thumb_lx);
    wr16(out + 10, (uint16_t)pad.thumb_ly);
    wr16(out + 12, (uint16_t)pad.thumb_rx);
    wr16(out + 14, (uint16_t)pad.thumb_ry);
    c->rax = 0;
}
void I_xinput1_3_dll__3(CPU *c) { // XInputSetState(dwUserIndex, pVibration)
    if ((uint32_t)c->rcx != 0) { c->rax = 1167; return; }
    ps_fast_lock(&g_pad_lock);
    int conn = g_live_pad.connected;
    ps_fast_unlock(&g_pad_lock);
    c->rax = conn ? 0 : 1167;
}
static uint64_t g_di8_vtbl[16];
static uint64_t g_di8_obj;
static uint64_t g_di8_dev_vtbl[32];
static uint64_t g_di8_dev_obj;

static void di8_ok(CPU *c) { c->rax = 0; } // DI_OK / S_OK
static void di8_ref(CPU *c) { c->rax = 1; }
static void di8_qi(CPU *c) {
    if (c->r8) wr64(c->r8, c->rcx);
    c->rax = 0;
}
static void di8_create_device(CPU *c) {
    if (c->r8) wr64(c->r8, (uint64_t)(uintptr_t)&g_di8_dev_obj);
    c->rax = 0;
}
static void di8_dev_get_state(CPU *c) {
    uint32_t cb = (uint32_t)c->rdx;
    if (c->r8 && cb) memset((void *)(uintptr_t)c->r8, 0, cb);
    c->rax = 0;
}
static void di8_dev_get_data(CPU *c) {
    if (c->r9) wr32(c->r9, 0);
    c->rax = 0;
}

void ps_recomp_input_init(void) {
    uint64_t ok = PSRecompHostFn(di8_ok, "dinput8!S_OK");
    uint64_t ref = PSRecompHostFn(di8_ref, "dinput8!AddRefRelease");
    uint64_t qi = PSRecompHostFn(di8_qi, "dinput8!QueryInterface");
    for (int i = 0; i < 16; i++) g_di8_vtbl[i] = ok;
    g_di8_vtbl[0] = qi;
    g_di8_vtbl[1] = ref;
    g_di8_vtbl[2] = ref;
    g_di8_vtbl[3] = PSRecompHostFn(di8_create_device, "IDirectInput8::CreateDevice");
    g_di8_obj = (uint64_t)(uintptr_t)g_di8_vtbl;

    for (int i = 0; i < 32; i++) g_di8_dev_vtbl[i] = ok;
    g_di8_dev_vtbl[0] = qi;
    g_di8_dev_vtbl[1] = ref;
    g_di8_dev_vtbl[2] = ref;
    g_di8_dev_vtbl[9] = PSRecompHostFn(di8_dev_get_state, "IDirectInputDevice8::GetDeviceState");
    g_di8_dev_vtbl[10] = PSRecompHostFn(di8_dev_get_data, "IDirectInputDevice8::GetDeviceData");
    g_di8_dev_obj = (uint64_t)(uintptr_t)g_di8_dev_vtbl;
}

void I_dinput8_dll_DirectInput8Create(CPU *c) {
    // DirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter)
    PSRecompLog("[recomp/dinput8] DirectInput8Create(ver=0x%x, ppvOut=0x%llx) -> S_OK\n",
                (unsigned)c->rdx, (unsigned long long)c->r9);
    if (c->r9) wr64(c->r9, (uint64_t)(uintptr_t)&g_di8_obj);
    c->rax = 0; // DI_OK
}

// ---------------- Scholar Radial Stick Deadzone ----------------
// Scholar runs two axis filters in code_0217.c:
//   1. F_140f18b20 / F_140f18ec0: raw hardware axis deadzone/rescale/clamp.
//   2. F_140f18ca0 / F_140f19040: logical paired-axis deadzone + offset/clamp.
// Both apply per-axis checks (and F_140f18ca0's pass-2 offset zeroes each axis
// independently), causing DS2's notorious axial cross-deadzone snapping.
// Replacing paired 2D sticks with a radial circle preserves true 360-degree
// movement and camera control while keeping triggers, mouse, and Stock mode intact.

static const uint64_t PS_GAMEPAD_VTABLE = 0x141271aa8ull;
static _Atomic uint32_t g_ps_stick_deadzone = PS_DEADZONE_CLASSIC;
static uint8_t g_ps_raw_stick_dz[2];

void PSRecompSetStickDeadzone(unsigned mode) {
    if (mode >= PS_DEADZONE_COUNT) mode = PS_DEADZONE_CLASSIC;
    atomic_store_explicit(&g_ps_stick_deadzone, (uint32_t)mode, memory_order_relaxed);
}

unsigned PSRecompGetStickDeadzone(void) {
    return (unsigned)atomic_load_explicit(&g_ps_stick_deadzone, memory_order_relaxed);
}

static inline float ps_absf(float v) { return v < 0.0f ? -v : v; }
static inline float ps_maxf(float a, float b) { return a > b ? a : b; }
static inline float ps_clamp_sym(float v, float lim) {
    if (v > lim) return lim;
    if (v < -lim) return -lim;
    return v;
}

static void ps_eval_radial_stick(float x, float y, float dz,
                                 float full_x, float full_y,
                                 float sign_x, float sign_y,
                                 float *ox, float *oy) {
    float r = __builtin_sqrtf(x * x + y * y);
    if (!(r > dz) || r == 0.0f) {
        *ox = 0.0f;
        *oy = 0.0f;
        return;
    }
    float t = (dz < 1.0f) ? ((r - dz) / (1.0f - dz)) : 1.0f;
    if (t > 1.0f) t = 1.0f;
    float inv_r = t / r;
    *ox = x * inv_r * full_x * sign_x;
    *oy = y * inv_r * full_y * sign_y;
}

typedef struct {
    int32_t axis_id;
    float deadzone;
    float scale;
    float clamp_max;
    uint8_t rescale;
} PSRawAxisRule;

static PSRawAxisRule ps_read_raw_rule(uint64_t entries_va, int32_t idx) {
    uint64_t p = entries_va + (uint64_t)idx * 20ull;
    PSRawAxisRule r;
    r.axis_id   = (int32_t)rd32(p + 0);
    r.deadzone  = rdf(p + 4);
    r.scale     = rdf(p + 8);
    r.clamp_max = rdf(p + 12);
    r.rescale   = rd8(p + 16);
    return r;
}

static int32_t ps_raw_stick_partner(int32_t axis) {
    switch (axis) {
        case 3: return 4; // XInput LX <-> LY
        case 4: return 3;
        case 6: return 7; // XInput RX <-> RY
        case 7: return 6;
        default: return -1;
    }
}

int PSRecompFilterRawAxes(int slot, uint64_t pad_va, uint64_t table_va, int32_t count) {
    unsigned mode = PSRecompGetStickDeadzone();
    if (mode == PS_DEADZONE_STOCK) return 0;
    if (!pad_va || rd64(pad_va) != PS_GAMEPAD_VTABLE) return 0;
    int s = slot ? 1 : 0;
    g_ps_raw_stick_dz[s] = 0;
    if (!table_va || count <= 0) return 1;
    uint64_t entries_va = rd64(table_va + 0x8ull);
    if (!entries_va) return 1;

    float raw[27];
    for (int a = 0; a < 27; ++a) raw[a] = rdf(pad_va + (uint64_t)(a + 3) * 4ull + 0x198ull);
    float target_dz = PSStickDeadzoneRadius(mode);

    for (int32_t i = 0; i < count; ++i) {
        PSRawAxisRule eA = ps_read_raw_rule(entries_va, i);
        int32_t partner = ps_raw_stick_partner(eA.axis_id);
        int32_t partner_idx = -1;
        if (partner >= 0) {
            for (int32_t j = 0; j < count; ++j) {
                if (j != i && (int32_t)rd32(entries_va + (uint64_t)j * 20ull) == partner) {
                    partner_idx = j;
                    break;
                }
            }
        }
        if (partner_idx >= 0) {
            if (partner_idx < i) continue;
            PSRawAxisRule eB = ps_read_raw_rule(entries_va, partner_idx);
            float x = raw[eA.axis_id - 3];
            float y = raw[eB.axis_id - 3];
            float vanilla_dz = ps_maxf(ps_absf(eA.deadzone), ps_absf(eB.deadzone));
            float ox, oy;
            if (vanilla_dz > 0.0f) {
                g_ps_raw_stick_dz[s] = 1;
                float fx = ps_absf(eA.scale);
                float fy = ps_absf(eB.scale);
                if (eA.clamp_max >= 0.0f && fx > eA.clamp_max) fx = eA.clamp_max;
                if (eB.clamp_max >= 0.0f && fy > eB.clamp_max) fy = eB.clamp_max;
                ps_eval_radial_stick(x, y, target_dz, fx, fy,
                                     eA.scale < 0.0f ? -1.0f : 1.0f,
                                     eB.scale < 0.0f ? -1.0f : 1.0f,
                                     &ox, &oy);
            } else {
                ox = ps_clamp_sym(x * eA.scale, ps_absf(eA.clamp_max));
                oy = ps_clamp_sym(y * eB.scale, ps_absf(eB.clamp_max));
            }
            wrf(pad_va + (uint64_t)eA.axis_id * 4ull + 0x198ull, ox);
            wrf(pad_va + (uint64_t)eB.axis_id * 4ull + 0x198ull, oy);
            continue;
        }
        // Unpaired hardware axis (triggers, etc.): exact stock 1D path.
        if (eA.axis_id < 3 || eA.axis_id > 29) continue;
        float v = raw[eA.axis_id - 3];
        float dz = eA.deadzone;
        if (v > -dz && v < dz) {
            v = 0.0f;
        } else if (eA.rescale) {
            float denom = 1.0f - dz;
            if (denom == 0.0f) v = 1.0f;
            else {
                if (v >= dz) v -= dz;
                else if (v <= -dz) v += dz;
                v /= denom;
            }
        }
        v = ps_clamp_sym(v * eA.scale, ps_absf(eA.clamp_max));
        wrf(pad_va + (uint64_t)eA.axis_id * 4ull + 0x198ull, v);
    }
    return 1;
}

typedef struct {
    int32_t axis_id;
    int32_t other_axis_id;
    float other_thresh;
    float axis_thresh;
    float offset;
    float scale;
    float clamp_max;
} PSMappedAxisRule;

static PSMappedAxisRule ps_read_mapped_rule(uint64_t entries_va, int32_t idx) {
    uint64_t p = entries_va + (uint64_t)idx * 28ull;
    PSMappedAxisRule r;
    r.axis_id       = (int32_t)rd32(p + 0);
    r.other_axis_id = (int32_t)rd32(p + 4);
    r.other_thresh  = rdf(p + 8);
    r.axis_thresh   = rdf(p + 12);
    r.offset        = rdf(p + 16);
    r.scale         = rdf(p + 20);
    r.clamp_max     = rdf(p + 24);
    return r;
}

static int32_t ps_find_mapped_partner(uint64_t entries_va, int32_t count, int32_t idx,
                                      const PSMappedAxisRule *eA) {
    if (eA->axis_id < 0 || eA->other_axis_id < 0 || eA->other_axis_id == eA->axis_id) return -1;
    for (int32_t j = 0; j < count; ++j) {
        if (j == idx) continue;
        uint64_t p = entries_va + (uint64_t)j * 28ull;
        if ((int32_t)rd32(p + 0) == eA->other_axis_id &&
            (int32_t)rd32(p + 4) == eA->axis_id) {
            return j;
        }
    }
    return -1;
}

int PSRecompFilterMappedAxes(int slot, uint64_t buf_va, uint64_t table_va, int32_t count) {
    unsigned mode = PSRecompGetStickDeadzone();
    if (mode == PS_DEADZONE_STOCK) return 0;
    int s = slot ? 1 : 0;
    int raw_done = g_ps_raw_stick_dz[s];
    g_ps_raw_stick_dz[s] = 0;
    if (!buf_va || !table_va || count <= 0) return 1;
    uint64_t entries_va = rd64(table_va + 0x8ull);
    if (!entries_va) return 1;

    float target_dz = PSStickDeadzoneRadius(mode);

    // 1. Handle mutually paired 2D stick axes radially.
    for (int32_t i = 0; i < count; ++i) {
        PSMappedAxisRule eA = ps_read_mapped_rule(entries_va, i);
        int32_t j = ps_find_mapped_partner(entries_va, count, i, &eA);
        if (j < 0 || j < i) continue;
        PSMappedAxisRule eB = ps_read_mapped_rule(entries_va, j);

        float x = rdf(buf_va + (uint64_t)eA.axis_id * 4ull);
        float y = rdf(buf_va + (uint64_t)eB.axis_id * 4ull);
        float thresh = ps_maxf(ps_maxf(ps_absf(eA.axis_thresh), ps_absf(eB.axis_thresh)),
                               ps_maxf(ps_absf(eA.other_thresh), ps_absf(eB.other_thresh)));
        float neg_off = ps_maxf(eA.offset < 0.0f ? -eA.offset : 0.0f,
                                eB.offset < 0.0f ? -eB.offset : 0.0f);
        float vanilla_dz = ps_maxf(thresh, neg_off);
        float ox, oy;
        if (vanilla_dz == 0.0f && eA.offset == 0.0f && eB.offset == 0.0f) {
            ox = x * eA.scale;
            oy = y * eB.scale;
            if (eA.clamp_max != 0.0f) ox = ps_clamp_sym(ox, ps_absf(eA.clamp_max));
            if (eB.clamp_max != 0.0f) oy = ps_clamp_sym(oy, ps_absf(eB.clamp_max));
        } else {
            float dz = (raw_done || vanilla_dz == 0.0f) ? 0.0f : target_dz;
            float base_x = (1.0f + eA.offset > 0.0f) ? (1.0f + eA.offset) : 1.0f;
            float base_y = (1.0f + eB.offset > 0.0f) ? (1.0f + eB.offset) : 1.0f;
            float full_x = ps_absf(base_x * eA.scale);
            float full_y = ps_absf(base_y * eB.scale);
            if (eA.clamp_max != 0.0f && full_x > ps_absf(eA.clamp_max)) full_x = ps_absf(eA.clamp_max);
            if (eB.clamp_max != 0.0f && full_y > ps_absf(eB.clamp_max)) full_y = ps_absf(eB.clamp_max);
            ps_eval_radial_stick(x, y, dz, full_x, full_y,
                                 eA.scale < 0.0f ? -1.0f : 1.0f,
                                 eB.scale < 0.0f ? -1.0f : 1.0f,
                                 &ox, &oy);
        }
        wrf(buf_va + (uint64_t)eA.axis_id * 4ull, ox);
        wrf(buf_va + (uint64_t)eB.axis_id * 4ull, oy);
    }

    // 2. Unpaired / one-sided rules keep exact two-pass stock behavior.
    for (int32_t i = 0; i < count; ++i) {
        PSMappedAxisRule e = ps_read_mapped_rule(entries_va, i);
        if (e.axis_id < 0 || ps_find_mapped_partner(entries_va, count, i, &e) >= 0) continue;
        float v = rdf(buf_va + (uint64_t)e.axis_id * 4ull);
        if (v > -e.axis_thresh && v < e.axis_thresh) {
            if (e.other_axis_id == -1) {
                v = 0.0f;
            } else {
                float ov = rdf(buf_va + (uint64_t)e.other_axis_id * 4ull);
                if (ov >= -e.other_thresh && ov <= e.other_thresh) v = 0.0f;
            }
        }
        wrf(buf_va + (uint64_t)e.axis_id * 4ull, v);
    }
    for (int32_t i = 0; i < count; ++i) {
        PSMappedAxisRule e = ps_read_mapped_rule(entries_va, i);
        if (e.axis_id < 0 || ps_find_mapped_partner(entries_va, count, i, &e) >= 0) continue;
        float v = rdf(buf_va + (uint64_t)e.axis_id * 4ull);
        if (v != 0.0f) {
            if (e.offset > 0.0f) {
                v = (v > 0.0f) ? (v + e.offset) : (v - e.offset);
            } else if (e.offset < 0.0f) {
                if (v >= -e.offset) v += e.offset;
                else if (v <= e.offset) v -= e.offset;
                else v = 0.0f;
            }
        }
        v *= e.scale;
        if (e.clamp_max != 0.0f) v = ps_clamp_sym(v, ps_absf(e.clamp_max));
        wrf(buf_va + (uint64_t)e.axis_id * 4ull, v);
    }
    return 1;
}

