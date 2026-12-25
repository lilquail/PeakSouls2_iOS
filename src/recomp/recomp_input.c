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
BAD_SOCKET(_101) BAD_SOCKET(WSAEnumNetworkEvents) BAD_SOCKET(WSAEventSelect)
#undef BAD_SOCKET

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
    if (gh) { gh->manual_reset = 1; gh->signaled = 0; }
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
#ifdef _WIN32
static SRWLOCK g_pad_lock = SRWLOCK_INIT;
static void pad_lock(void) { AcquireSRWLockExclusive(&g_pad_lock); }
static void pad_unlock(void) { ReleaseSRWLockExclusive(&g_pad_lock); }
#else
static PSMutex g_pad_lock = PTHREAD_MUTEX_INITIALIZER;
static void pad_lock(void) { ps_mutex_lock(&g_pad_lock); }
static void pad_unlock(void) { ps_mutex_unlock(&g_pad_lock); }
#endif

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
    pad_lock();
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
    pad_unlock();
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
    pad_lock();
    uint32_t frame = atomic_load_explicit(&g_input_frame, memory_order_relaxed);
    if (g_live_pad.connected && (!g_reported_pad.connected || g_pad_frame != frame))
        sample_pad_locked(frame);
    PSRecompGamepadState pad = g_reported_pad;
    uint32_t pkt = g_gamepad_packet;
    pad_unlock();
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
    pad_lock();
    int conn = g_live_pad.connected;
    pad_unlock();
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

