// Win32 synchronization, handle table, critical sections, TLS/FLS, waits,
// Sleep, WaitReport, and guest worker threads for src/recomp/.
#include "recomp_internal.h"

PSMutex g_sync_lock;
PSCond  g_sync_cond;
static PSMutex g_sleep_lock;
static PSCond  g_sleep_cond;
static PSFastLock g_cs_lock;
static PSFastLock g_tls_lock;
PSFastLock g_d3d_lock;
static int g_sync_locks_inited;

_Atomic uint32_t g_perf_focus_tid = 1001u;
_Atomic uint64_t g_perf_main_wait_ns, g_perf_main_wait_calls;
_Atomic uint64_t g_perf_main_cs_ns, g_perf_main_cs_contended;

// Completed timings omit the one wait that never returned. Sample the
// presenting thread without acquiring a guest lock from the iOS UI.
static _Atomic uint64_t focus_wait_start, focus_wait_fn;
static _Atomic unsigned focus_wait_kind;

void ps_focus_blocked(uint64_t start, uint64_t fn, unsigned kind) {
    atomic_store_explicit(&focus_wait_fn, fn, memory_order_relaxed);
    atomic_store_explicit(&focus_wait_kind, kind, memory_order_relaxed);
    atomic_store_explicit(&focus_wait_start, start, memory_order_release);
}

void ps_focus_resumed(uint64_t start) {
    atomic_compare_exchange_strong_explicit(&focus_wait_start, &start, 0,
                                            memory_order_relaxed, memory_order_relaxed);
}

void PSRecompWaitReport(char *out, unsigned capacity) {
    uint64_t start = atomic_load_explicit(&focus_wait_start, memory_order_acquire);
    if (!start) return;
    uint64_t now = host_monotonic_ns();
    unsigned kind = atomic_load_explicit(&focus_wait_kind, memory_order_relaxed);
    uint64_t fn = atomic_load_explicit(&focus_wait_fn, memory_order_relaxed);
    if (now < start || now - start < 100000000 || start != atomic_load(&focus_wait_start)) return;
    snprintf(out, capacity, "\nPresent thread waiting %.0f ms on %s, guest fn 0x%llx",
             (now - start) / 1e6, kind == WAIT_CS ? "critical section" :
             kind == WAIT_D3D ? "D3D lock" : "handle(s)", (unsigned long long)fn);
}

// ---------------- Last error, TLS, FLS (per-thread via PSRecompThread(c)) ----------------

static uint8_t g_tls_used[1024];
static uint8_t g_fls_used[256];

// ---------------- Handle table (Files, Events, Mutexes, Semaphores, Threads, Finds) ----------------

static GuestHandle g_handles[MAX_HANDLES];

uint64_t ps_alloc_handle_locked(int kind) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (g_handles[i].kind == H_FREE) {
            memset(&g_handles[i], 0, sizeof g_handles[i]);
            g_handles[i].kind = kind;
            return HANDLE_BASE + (uint64_t)i * 4ULL;
        }
    }
    return ~0ULL;
}

static inline unsigned handle_index(uint64_t h) {
    uint64_t offset = h - HANDLE_BASE;
    return offset < MAX_HANDLES * 4ULL && !(offset & 3u) ? (unsigned)(offset >> 2) : 0;
}

GuestHandle *ps_get_handle_locked(uint64_t h) {
    unsigned idx = handle_index(h);
    return idx && g_handles[idx].kind != H_FREE ? &g_handles[idx] : NULL;
}

// ---------------- Real Critical Section Table ----------------

#define MAX_CS_SLOTS 8192
// Recursive wrapper around PSFastLock; padded to a 128-byte Apple Silicon
// cache line on __APPLE__ so unrelated guest CRITICAL_SECTIONs never false-share.
typedef struct PSGuestCS {
    _Atomic uint32_t owner;
    uint32_t count;
    PSFastLock lock;
#ifdef __APPLE__
    uint8_t _pad[128 - 8 - sizeof(PSFastLock)];
#endif
} PSGuestCS;
#ifdef __APPLE__
_Static_assert(sizeof(PSGuestCS) == 128, "PSGuestCS must occupy one 128-byte Apple Silicon cache line");
#endif

static inline void ps_guest_cs_init(PSGuestCS *cs) {
    atomic_store_explicit(&cs->owner, 0, memory_order_relaxed);
    cs->count = 0;
    ps_fast_init(&cs->lock);
}

static inline void ps_guest_cs_destroy(PSGuestCS *cs) {
#if !defined(__APPLE__) && !defined(_WIN32)
    pthread_mutex_destroy(&cs->lock);
#else
    (void)cs;
#endif
}

static inline int ps_guest_cs_trylock(PSGuestCS *cs, uint32_t tid) {
    uint32_t id = tid ? tid : 0xffffffffu;
    uint32_t cur = atomic_load_explicit(&cs->owner, memory_order_relaxed);
    if (cur == id) {
        ++cs->count;
        return 1;
    }
    if (cur != 0) return 0;
    if (ps_fast_trylock(&cs->lock)) {
        atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
        cs->count = 1;
        return 1;
    }
    return 0;
}

static inline void ps_guest_cs_lock(PSGuestCS *cs, CPU *c, uint32_t tid, int is_focus, uint64_t fn) {
    uint32_t id = tid ? tid : 0xffffffffu;
    if (atomic_load_explicit(&cs->owner, memory_order_relaxed) == id) {
        ++cs->count;
        return;
    }
    if (ps_fast_trylock(&cs->lock)) {
        atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
        cs->count = 1;
        return;
    }
    ps_exit_if_cancelled(c);
    ps_sync_thread_qos(PSRecompThread(c));
    uint64_t t0 = 0;
    if (is_focus) {
        t0 = host_monotonic_ns();
        ps_focus_blocked(t0, fn, WAIT_CS);
    }
    ps_fast_lock(&cs->lock);
    atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
    cs->count = 1;
    if (t0) {
        ps_focus_resumed(t0);
        atomic_fetch_add_explicit(&g_perf_main_cs_ns, host_monotonic_ns() - t0, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_main_cs_contended, 1u, memory_order_relaxed);
    }
}

static inline void ps_guest_cs_unlock(PSGuestCS *cs) {
    if (cs->count > 1u) {
        --cs->count;
        return;
    }
    cs->count = 0;
    atomic_store_explicit(&cs->owner, 0, memory_order_relaxed);
    ps_fast_unlock(&cs->lock);
}

typedef struct GuestCS {
    _Atomic uint64_t guest_va;
    PSGuestCS *cs; // allocated once per slot and kept alive until PSRecompWin32Reset (zero UAF)
} GuestCS;
static GuestCS g_cs_table[MAX_CS_SLOTS];

static PSGuestCS *cs_get_or_create(uint64_t va) {
    if (!va) return NULL;
    uint32_t hint = rd32(va + 0x20);
    if (hint > 0 && hint < MAX_CS_SLOTS &&
        atomic_load_explicit(&g_cs_table[hint].guest_va, memory_order_acquire) == va) {
        return g_cs_table[hint].cs;
    }
    ps_fast_lock(&g_cs_lock);
    if (hint > 0 && hint < MAX_CS_SLOTS &&
        atomic_load_explicit(&g_cs_table[hint].guest_va, memory_order_relaxed) == va &&
        g_cs_table[hint].cs) {
        PSGuestCS *m = g_cs_table[hint].cs;
        ps_fast_unlock(&g_cs_lock);
        return m;
    }
    int free_idx = -1;
    for (int i = 1; i < MAX_CS_SLOTS; i++) {
        uint64_t cur = atomic_load_explicit(&g_cs_table[i].guest_va, memory_order_relaxed);
        if (cur == va && g_cs_table[i].cs) {
            PSGuestCS *m = g_cs_table[i].cs;
            wr32(va + 0x20, (uint32_t)i);
            ps_fast_unlock(&g_cs_lock);
            return m;
        }
        if (free_idx < 0 && cur == 0) free_idx = i;
    }
    if (free_idx < 0) {
        ps_fast_unlock(&g_cs_lock);
        PSRecompLog("[recomp] FATAL: CRITICAL_SECTION table full!\n");
        abort();
    }
    PSGuestCS *m = g_cs_table[free_idx].cs;
    if (!m) {
#ifdef __APPLE__
        if (posix_memalign((void **)&m, 128, sizeof(PSGuestCS)) != 0) m = NULL;
        if (m) memset(m, 0, sizeof(PSGuestCS));
#else
        m = (PSGuestCS *)calloc(1, sizeof(PSGuestCS));
#endif
        if (!m) { ps_fast_unlock(&g_cs_lock); abort(); }
        ps_guest_cs_init(m);
        g_cs_table[free_idx].cs = m;
    } else {
        atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
        m->count = 0;
    }
    atomic_store_explicit(&g_cs_table[free_idx].guest_va, va, memory_order_release);
    wr32(va + 0x20, (uint32_t)free_idx);
    ps_fast_unlock(&g_cs_lock);
    return m;
}

static void cs_init_va(uint64_t va) {
    if (!va) return;
    memset((void *)(uintptr_t)va, 0, 40);
    (void)cs_get_or_create(va);
}

static void cs_delete_va(uint64_t va) {
    if (!va) return;
    ps_fast_lock(&g_cs_lock);
    uint32_t hint = rd32(va + 0x20);
    int idx = -1;
    if (hint > 0 && hint < MAX_CS_SLOTS &&
        atomic_load_explicit(&g_cs_table[hint].guest_va, memory_order_relaxed) == va) {
        idx = (int)hint;
    } else {
        for (int i = 1; i < MAX_CS_SLOTS; i++) {
            if (atomic_load_explicit(&g_cs_table[i].guest_va, memory_order_relaxed) == va) {
                idx = i;
                break;
            }
        }
    }
    if (idx > 0) {
        atomic_store_explicit(&g_cs_table[idx].guest_va, 0, memory_order_release);
        wr32(va + 0x20, 0);
    }
    ps_fast_unlock(&g_cs_lock);
}

// ---------------- Dynamic export stubs (registered via GetProcAddress) ----------------

void ps_stub_FlsAlloc(CPU *c) {
    ps_fast_lock(&g_tls_lock);
    for (int i = 1; i < 256; i++) {
        if (!g_fls_used[i]) {
            g_fls_used[i] = 1;
            PSRecompThread(c)->fls[i] = 0;
            ps_fast_unlock(&g_tls_lock);
            c->rax = (uint64_t)i;
            return;
        }
    }
    ps_fast_unlock(&g_tls_lock);
    c->rax = 0xffffffffULL;
}

void ps_stub_FlsGetValue(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    c->rax = (idx < 256 && g_fls_used[idx]) ? PSRecompThread(c)->fls[idx] : 0;
}

void ps_stub_FlsSetValue(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    if (idx < 256 && g_fls_used[idx]) { PSRecompThread(c)->fls[idx] = c->rdx; c->rax = 1; }
    else c->rax = 0;
}

void ps_stub_FlsFree(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    ps_fast_lock(&g_tls_lock);
    if (idx < 256 && g_fls_used[idx]) { g_fls_used[idx] = 0; PSRecompThread(c)->fls[idx] = 0; c->rax = 1; }
    else c->rax = 0;
    ps_fast_unlock(&g_tls_lock);
}

void ps_stub_InitializeCriticalSectionEx(CPU *c) {
    cs_init_va(c->rcx);
    c->rax = 1;
}

void ps_stub_CreateEventExW(CPU *c) {
    uint32_t flags = (uint32_t)c->r8;
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_EVENT);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (gh) ps_event_init_locked(gh, (flags & 1) != 0, (flags & 2) != 0);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}

void ps_stub_CreateSemaphoreExW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_SEMA);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (gh) { gh->sema_count = (int)c->rdx; gh->sema_max = (int)c->r8; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}

// ---------------- Sleep ----------------

#ifndef _WIN32
static inline void ps_coop_yield(PSRecompThreadState *ts) {
    if (!ts) {
        sched_yield();
        return;
    }
#ifdef __APPLE__
    ++ts->cpu_usage.yields;
#endif
    uint16_t s = ++ts->yield_streak;
    if (s < 4u) {
        sched_yield();
    } else if (s < 12u) {
        usleep(100);
    } else if (s < 24u) {
        usleep(250);
    } else {
        // Cap spin-poll backoff at 500 us (~2 kHz max) so idle workers let CPU
        // clusters reach deep C-states instead of waking 20,000x/sec.
        usleep(500);
    }
}
#endif

void I_kernel32_dll_Sleep(CPU *c) {
    ps_exit_if_cancelled(c);
    PSRecompThreadState *ts = PSRecompThread(c);
    ps_sync_thread_qos(ts);
    uint32_t ms = (uint32_t)c->rcx;
    if (ms == 0) {
#ifdef _WIN32
        Sleep(0);
#else
        ps_coop_yield(ts);
#endif
        return;
    }
    if (ts) ts->yield_streak = 0;
#ifdef __APPLE__
    if (ts) ++ts->cpu_usage.sleeps;
#endif
    uint32_t tid = cur_tid(c);
    int is_focus = (tid == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed));
    uint64_t t0 = 0;
#ifdef _WIN32
    if (is_focus) t0 = host_monotonic_ns();
    Sleep(ms);
#else
    uint64_t now = host_monotonic_ns();
    if (is_focus) t0 = now;
    if (g_sync_locks_inited) {
        uint64_t deadline = now + (uint64_t)ms * 1000000ULL;
        ps_mutex_lock(&g_sleep_lock);
        for (;;) {
            if (PSAOTCancelled() || now >= deadline) break;
            ps_cond_wait_ns(&g_sleep_cond, &g_sleep_lock, deadline - now);
            now = host_monotonic_ns();
        }
        ps_mutex_unlock(&g_sleep_lock);
    } else {
        usleep(ms * 1000u);
        if (is_focus) now = host_monotonic_ns();
    }
#endif
    if (t0) {
#ifdef _WIN32
        uint64_t end = host_monotonic_ns();
#else
        uint64_t end = now;
#endif
        atomic_fetch_add_explicit(&g_perf_main_wait_ns, end - t0, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_main_wait_calls, 1u, memory_order_relaxed);
    }
    ps_exit_if_cancelled(c);
}

// ---------------- Critical sections / TLS ----------------

void I_kernel32_dll_InitializeCriticalSection(CPU *c) {
    cs_init_va(c->rcx);
}

void I_kernel32_dll_InitializeCriticalSectionAndSpinCount(CPU *c) {
    cs_init_va(c->rcx);
    c->rax = 1;
}

void I_kernel32_dll_DeleteCriticalSection(CPU *c) {
    cs_delete_va(c->rcx);
}

static inline void cs_track_push(CPU *c, uint64_t va, PSGuestCS *m) {
    PSRecompThreadState *ts = PSRecompThread(c);
    if (ts && ts->held_cs_count < 32u) {
        uint32_t idx = ts->held_cs_count++;
        ts->held_cs[idx] = m;
        ts->held_cs_va[idx] = va;
    }
}

static inline PSGuestCS *cs_track_pop_va(CPU *c, uint64_t va) {
    PSRecompThreadState *ts = PSRecompThread(c);
    if (!ts || !ts->held_cs_count) return NULL;
    // LIFO fast path: 99.9% of LeaveCriticalSection calls release the top lock.
    uint32_t top = ts->held_cs_count - 1u;
    if (__builtin_expect(ts->held_cs_va[top] == va, 1)) {
        PSGuestCS *m = (PSGuestCS *)ts->held_cs[top];
        ts->held_cs_count = top;
        return m;
    }
    for (uint32_t i = top; i > 0; --i) {
        if (ts->held_cs_va[i - 1] == va) {
            PSGuestCS *m = (PSGuestCS *)ts->held_cs[i - 1];
            ts->held_cs[i - 1] = ts->held_cs[top];
            ts->held_cs_va[i - 1] = ts->held_cs_va[top];
            ts->held_cs_count = top;
            return m;
        }
    }
    return NULL;
}

void PSRecompReleaseHeldCS(PSRecompThreadState *ts) {
    if (!ts) return;
    while (ts->held_cs_count > 0) {
        PSGuestCS *m = (PSGuestCS *)ts->held_cs[--ts->held_cs_count];
        ts->held_cs[ts->held_cs_count] = NULL;
        ts->held_cs_va[ts->held_cs_count] = 0;
        if (m) ps_guest_cs_unlock(m);
    }
}

void PSRecompThreadCleanup(PSRecompThreadState *ts) {
    if (!ts) return;
    if (ts->wait_cond) {
        PSCond *cv = (PSCond *)ts->wait_cond;
        ts->wait_cond = NULL;
        ps_cond_destroy(cv);
        free(cv);
    }
}

void I_kernel32_dll_EnterCriticalSection(CPU *c) {
    PSGuestCS *m = cs_get_or_create(c->rcx);
    if (!m) return;
    uint32_t tid = cur_tid(c);
    int is_focus = (tid == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed));
    ps_guest_cs_lock(m, c, tid, is_focus, c->fn);
    cs_track_push(c, c->rcx, m);
}

void I_kernel32_dll_LeaveCriticalSection(CPU *c) {
    PSGuestCS *m = cs_track_pop_va(c, c->rcx);
    if (!m) m = cs_get_or_create(c->rcx);
    if (m) ps_guest_cs_unlock(m);
}

void I_kernel32_dll_TryEnterCriticalSection(CPU *c) {
    PSGuestCS *m = cs_get_or_create(c->rcx);
    int ok = (m && ps_guest_cs_trylock(m, cur_tid(c))) ? 1 : 0;
    if (ok) cs_track_push(c, c->rcx, m);
    c->rax = ok;
}

void I_kernel32_dll_TlsAlloc(CPU *c) {
    ps_fast_lock(&g_tls_lock);
    for (int i = 1; i < 1024; i++) {
        if (!g_tls_used[i]) {
            g_tls_used[i] = 1;
            PSRecompThread(c)->tls[i] = 0;
            ps_fast_unlock(&g_tls_lock);
            c->rax = (uint64_t)i;
            return;
        }
    }
    ps_fast_unlock(&g_tls_lock);
    c->rax = 0xffffffffULL;
}

void I_kernel32_dll_TlsGetValue(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    *cur_last_error(c) = 0;
    c->rax = (idx < 1024 && g_tls_used[idx]) ? PSRecompThread(c)->tls[idx] : 0;
}

void I_kernel32_dll_TlsSetValue(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    if (idx < 1024 && g_tls_used[idx]) { PSRecompThread(c)->tls[idx] = c->rdx; c->rax = 1; }
    else c->rax = 0;
}

void I_kernel32_dll_TlsFree(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    ps_fast_lock(&g_tls_lock);
    if (idx < 1024 && g_tls_used[idx]) { g_tls_used[idx] = 0; c->rax = 1; }
    else c->rax = 0;
    ps_fast_unlock(&g_tls_lock);
}

// ---------------- Events, Mutexes, Semaphores, Waits ----------------

static int handle_is_ready_locked(GuestHandle *gh, uint32_t tid) {
    if (!gh) return 0;
    switch (gh->kind) {
    case H_EVENT:
        return ps_event_is_signaled(gh);
    case H_THREAD:
        return gh->signaled != 0;
    case H_SEMA:
        return gh->sema_count > 0;
    case H_MUTEX:
        return gh->mutex_count == 0 || gh->mutex_owner == tid;
    default:
        return 1;
    }
}

static void handle_acquire_locked(GuestHandle *gh, uint32_t tid) {
    if (!gh) return;
    switch (gh->kind) {
    case H_EVENT:
        if (!gh->manual_reset) ps_event_reset_locked(gh);
        break;
    case H_SEMA:
        if (gh->sema_count > 0) gh->sema_count--;
        break;
    case H_MUTEX:
        gh->mutex_owner = tid;
        gh->mutex_count++;
        break;
    default:
        break;
    }
}

// Each blocked call has one result, even when it waits on multiple handles.
// Link it into each handle's FIFO under g_sync_lock for the duration of the wait.
typedef struct PendingWait {
    const uint64_t *handles;
    uint32_t count, tid, result;
    int all;
    PSCond *ready;
} PendingWait;

typedef struct WaitLink {
    struct WaitLink *prev, *next;
    PendingWait *wait;
} WaitLink;
typedef struct { WaitLink *head, *tail; } WaitQueue;
static WaitQueue wait_queues[MAX_HANDLES];
static _Atomic uint32_t g_wait_all_count;

static void signal_all_waiters_locked(void) {
    // Shutdown is the only broadcast. Signal each multi-handle wait once.
    for (unsigned i = 1; i < MAX_HANDLES; ++i) {
        for (WaitLink *p = wait_queues[i].head; p; p = p->next) {
            if (handle_index(p->wait->handles[0]) == i) ps_cond_signal(p->wait->ready);
        }
    }
}

static void block_on_handles_locked(PendingWait *w, uint64_t deadline, uint64_t now) {
    // The caller validated all handles and bounded count to 1..64. Allocate
    // links only for blocking waits, with no allocation on the signal path.
    WaitLink links[w->count];
    for (unsigned i = 0; i < w->count; ++i) {
        WaitQueue *q = &wait_queues[handle_index(w->handles[i])];
        WaitLink *p = &links[i];
        *p = (WaitLink){.prev = q->tail, .wait = w};
        if (q->tail) q->tail->next = p;
        else q->head = p;
        q->tail = p;
    }
    while (!PSAOTCancelled() && (!deadline || now < deadline)) {
        ps_cond_wait_ns(w->ready, &g_sync_lock, deadline ? deadline - now : UINT64_MAX);
        if (w->result != 0x102u) break;
        if (deadline) now = host_monotonic_ns();
    }
    // Remove every link on completion, timeout or cancellation before the
    // stack storage goes out of scope.
    for (unsigned i = 0; i < w->count; ++i) {
        WaitQueue *q = &wait_queues[handle_index(w->handles[i])];
        WaitLink *p = &links[i];
        if (p->prev) p->prev->next = p->next;
        else q->head = p->next;
        if (p->next) p->next->prev = p->prev;
        else q->tail = p->prev;
    }
}

static int try_wait_locked(PendingWait *w) {
    for (uint32_t i = 0; i < w->count; ++i) {
        GuestHandle *gh = ps_get_handle_locked(w->handles[i]);
        if (!w->all) {
            if (gh && gh->kind == H_EVENT) {
                if (ps_event_try_acquire(gh)) {
                    w->result = i;
                    return 1;
                }
            } else if (handle_is_ready_locked(gh, w->tid)) {
                handle_acquire_locked(gh, w->tid);
                w->result = i;
                return 1;
            }
        } else if (!handle_is_ready_locked(gh, w->tid)) {
            return 0;
        }
    }
    if (!w->all) return 0;
    for (uint32_t i = 0; i < w->count; ++i)
        handle_acquire_locked(ps_get_handle_locked(w->handles[i]), w->tid);
    w->result = 0;
    return 1;
}

// Reserve the signaled resource under the same lock as the wait list, collecting
// woken condition variables so callers signal them AFTER releasing g_sync_lock
// (eliminating wait-morph lock bounce across worker wakeups).
unsigned ps_notify_handle_collect_locked(uint64_t handle, PSCond *out[PS_WAKE_BATCH_MAX]) {
    unsigned n = 0;
    for (WaitLink *p = wait_queues[handle_index(handle)].head; p; p = p->next) {
        PendingWait *w = p->wait;
        if (w->result != 0x102u || !try_wait_locked(w)) continue;
        if (out && n < PS_WAKE_BATCH_MAX) out[n++] = w->ready;
        else ps_cond_signal(w->ready);
    }
    return n;
}

static uint32_t wait_handles_impl(uint32_t count, const uint64_t *hs, int wait_all, uint32_t timeout_ms,
                                  PSRecompThreadState *ts, uint32_t tid, uint64_t fn, uint64_t ret_pc) {
    if (count == 0 || count > 64) return 0xffffffffu;
#ifdef __APPLE__
    if (ts) {
        if (timeout_ms) ++ts->cpu_usage.waits;
        else ++ts->cpu_usage.polls;
    }
#endif
    // Lock-free fast path for signaled single-event waits (covers both manual-reset
    // and uncontended auto-reset events without touching the global g_sync_lock).
    if (count == 1 && !atomic_load_explicit(&g_wait_all_count, memory_order_acquire)) {
        unsigned idx = handle_index(hs[0]);
        if (idx && ps_event_try_acquire(&g_handles[idx])) {
#ifdef __APPLE__
            if (ts && timeout_ms) {
                ++ts->cpu_usage.imm_waits;
                ts->cpu_usage.wait_fn = fn;
                ts->cpu_usage.wait_ret = ret_pc;
                ts->cpu_usage.wait_h = (uint32_t)hs[0];
                ts->cpu_usage.wait_kind = (uint32_t)H_EVENT;
            }
#else
            (void)ret_pc;
#endif
            return 0u;
        }
    }
    PendingWait w = {.handles=hs, .count=count, .tid=tid, .result=0x102u, .all=wait_all};
    uint64_t wait_t0 = 0;
    uint64_t last_now = 0;
    if (wait_all) atomic_fetch_add_explicit(&g_wait_all_count, 1u, memory_order_acq_rel);
    ps_mutex_lock(&g_sync_lock);
    for (uint32_t i = 0; i < count; ++i) {
        if (!ps_get_handle_locked(hs[i])) {
            ps_mutex_unlock(&g_sync_lock);
            if (wait_all) atomic_fetch_sub_explicit(&g_wait_all_count, 1u, memory_order_release);
            if (ts) ts->last_error = 6u; // ERROR_INVALID_HANDLE
            return 0xffffffffu;
        }
    }
    int ready_now = try_wait_locked(&w);
#ifdef __APPLE__
    if (ready_now && ts && timeout_ms) {
        ++ts->cpu_usage.imm_waits;
        ts->cpu_usage.wait_fn = fn;
        ts->cpu_usage.wait_ret = ret_pc;
        uint64_t wh = hs[w.result < count ? w.result : 0];
        ts->cpu_usage.wait_h = (uint32_t)wh;
        GuestHandle *wgh = ps_get_handle_locked(wh);
        ts->cpu_usage.wait_kind = wgh ? (uint32_t)wgh->kind : 0xffffffffu;
    }
#else
    (void)ret_pc;
#endif
    if (!ready_now && timeout_ms) {
        ps_sync_thread_qos(ts);
        if (ts) ts->yield_streak = 0;
        int timed = (timeout_ms != 0xffffffffu);
        int is_focus = (tid == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed));
        if (timed || is_focus) last_now = host_monotonic_ns();
        uint64_t deadline = timed ? (last_now + (uint64_t)timeout_ms * 1000000ULL) : 0;
        if (is_focus) {
            wait_t0 = last_now;
            ps_focus_blocked(wait_t0, fn, WAIT_HANDLES);
        }
        PSCond stack_cv;
        int own_cv = 0;
        if (ts) {
            if (!ts->wait_cond) {
                PSCond *cv = (PSCond *)malloc(sizeof(PSCond));
                if (cv) {
                    ps_cond_init(cv);
                    ts->wait_cond = cv;
                }
            }
            w.ready = (PSCond *)ts->wait_cond;
        }
        if (!w.ready) {
            ps_cond_init(&stack_cv);
            w.ready = &stack_cv;
            own_cv = 1;
        }
        block_on_handles_locked(&w, deadline, last_now);
        if (own_cv) ps_cond_destroy(&stack_cv);
    }
    ps_mutex_unlock(&g_sync_lock);
    if (wait_all) atomic_fetch_sub_explicit(&g_wait_all_count, 1u, memory_order_release);
    if (wait_t0) {
        ps_focus_resumed(wait_t0);
        uint64_t end = host_monotonic_ns();
        atomic_fetch_add_explicit(&g_perf_main_wait_ns, end - wait_t0, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_main_wait_calls, 1u, memory_order_relaxed);
    }
    return w.result;
}

void I_kernel32_dll_CreateEventW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_EVENT);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (gh) ps_event_init_locked(gh, c->rdx != 0, c->r8 != 0);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}

void I_kernel32_dll_SetEvent(CPU *c) {
    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) {
        ps_event_set_locked(gh);
        nwoken = ps_notify_handle_collect_locked(c->rcx, woken);
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
    ps_signal_collected(woken, nwoken);
}

void I_kernel32_dll_ResetEvent(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) { ps_event_reset_locked(gh); c->rax = 1; }
    else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
}

void I_kernel32_dll_PulseEvent(CPU *c) {
    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) {
        ps_event_set_locked(gh);
        nwoken = ps_notify_handle_collect_locked(c->rcx, woken);
        ps_event_reset_locked(gh);
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
    ps_signal_collected(woken, nwoken);
}

void I_kernel32_dll_CreateMutexW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_MUTEX);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (gh && c->rdx) {
        gh->mutex_owner = cur_tid(c);
        gh->mutex_count = 1;
    }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}

void I_kernel32_dll_ReleaseMutex(CPU *c) {
    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_MUTEX && gh->mutex_count > 0) {
        gh->mutex_count--;
        if (gh->mutex_count == 0) {
            gh->mutex_owner = 0;
            nwoken = ps_notify_handle_collect_locked(c->rcx, woken);
        }
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
    ps_signal_collected(woken, nwoken);
}

void I_kernel32_dll_CreateSemaphoreW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_SEMA);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (gh) { gh->sema_count = (int)c->rdx; gh->sema_max = (int)c->r8; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}

void I_kernel32_dll_ReleaseSemaphore(CPU *c) {
    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_SEMA) {
        if (c->r8) wr32(c->r8, (uint32_t)gh->sema_count);
        gh->sema_count += (int)c->rdx;
        if (gh->sema_max > 0 && gh->sema_count > gh->sema_max) gh->sema_count = gh->sema_max;
        nwoken = ps_notify_handle_collect_locked(c->rcx, woken);
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
    ps_signal_collected(woken, nwoken);
}

void I_kernel32_dll_WaitForSingleObject(CPU *c) {
    ps_exit_if_cancelled(c);
    uint64_t h = c->rcx;
    uint64_t ret_pc = c->rsp ? rds64(c->rsp) : 0;
    c->rax = wait_handles_impl(1, &h, 0, (uint32_t)c->rdx, PSRecompThread(c), cur_tid(c), c->fn, ret_pc);
    ps_exit_if_cancelled(c);
}

// Native override for DS2 Win32Event::Wait (0x140889960).
// Fixes an offline spin bug in RPCSystemImpl::run (0x1406c4cb5..0x1406c4cdb):
// when both server connections are null, it waits on the manual-reset fallback
// event here and then skips ResetEvent at 0x1406c4cc6 because transport2
// (rbx+0x18) is non-null, pegging RPCSystemThread at ~45k waits/s forever.
void ps_native_win32_event_wait(CPU *c) {
    uint64_t ev_obj = c->rcx;
    uint32_t us = (uint32_t)c->rdx;
    uint64_t ret_pc = rd64(c->rsp);
    uint64_t h = ev_obj ? rd64(ev_obj + 8ull) : 0ull;
    if (!h) { c->rax = 0xfffffffcu; return; }
    uint32_t ms = (us == 0xffffffffu) ? 0xffffffffu : (uint32_t)((int32_t)us / 1000);
    c->rcx = h;
    c->rdx = ms;
    I_kernel32_dll_WaitForSingleObject(c);
    uint32_t wr = (uint32_t)c->rax;
    if (wr == 0u && ret_pc == 0x1406c4cc6ull) {
        c->rcx = h;
        I_kernel32_dll_ResetEvent(c);
    }
    if (wr == 0u) c->rax = 0u;
    else if (wr == 0x102u) c->rax = 0xfffffffdu;
    else c->rax = 0xfffffffcu;
}

void I_kernel32_dll_WaitForMultipleObjects(CPU *c) {
    ps_exit_if_cancelled(c);
    uint32_t count = (uint32_t)c->rcx;
    uint64_t arr = c->rdx;
    int wait_all = c->r8 != 0;
    uint32_t timeout = (uint32_t)c->r9;
    if (count == 0 || count > 64 || !arr) { c->rax = 0xffffffffULL; return; }
    uint64_t hs[64];
    for (uint32_t i = 0; i < count; i++) hs[i] = rd64(arr + (uint64_t)i * 8ULL);
    uint64_t ret_pc = c->rsp ? rds64(c->rsp) : 0;
    c->rax = wait_handles_impl(count, hs, wait_all, timeout, PSRecompThread(c), cur_tid(c), c->fn, ret_pc);
    ps_exit_if_cancelled(c);
}

void I_kernel32_dll_CloseHandle(CPU *c) {
    PSFileResources res = { .fd = -1 };
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (!gh) { ps_mutex_unlock(&g_sync_lock); c->rax = 1; return; }
    if (gh->kind == H_FIND) { ps_mutex_unlock(&g_sync_lock); c->rax = 0; return; }
    if (gh->kind == H_FILE) {
        if (gh->io_active > 0) {
            gh->close_pending = 1;
            ps_mutex_unlock(&g_sync_lock);
            c->rax = 1;
            return;
        }
        res = ps_detach_file_resources_locked(gh);
    }
    if (gh->kind == H_THREAD && !gh->signaled) {
        // Still running; defer slot reclamation until thread finishes
        gh->thread_closed = 1;
        ps_mutex_unlock(&g_sync_lock);
        c->rax = 1;
        return;
    }
    ps_event_close_locked(gh);
    gh->kind = H_FREE;
    ps_mutex_unlock(&g_sync_lock);
    ps_destroy_file_resources(res);
    c->rax = 1;
}

// ---------------- Win32 Threads & Worker Lifecycle ----------------

typedef struct WorkerBoot {
    uint64_t handle;
} WorkerBoot;

static _Atomic unsigned g_active_workers;

static void run_guest_worker(uint64_t handle) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(handle);
    while (gh && gh->thread_suspended) {
        if (PSAOTCancelled()) break;
        ps_cond_wait_ns(&g_sync_cond, &g_sync_lock, UINT64_MAX);
        gh = ps_get_handle_locked(handle);
    }
    if (!gh) {
        ps_mutex_unlock(&g_sync_lock);
        atomic_fetch_sub(&g_active_workers, 1u);
        return;
    }
    CPU *cpu = gh->thread_cpu;
    uint64_t start = gh->thread_start;
    uint64_t param = gh->thread_param;
    uint32_t tid = gh->thread_tid;
    int prio = gh->thread_priority;
    ps_mutex_unlock(&g_sync_lock);
    PSRecompThreadState *ts = PSRecompThread(cpu);
    __atomic_store_n(&ts->desired_prio, prio, __ATOMIC_RELAXED);
    ts->applied_prio = prio;
    ps_apply_win32_priority(prio);
    ts->has_exit_jb = 1;
    uint32_t exit_code = 0;
#ifdef __APPLE__
    ts->cpu_usage.start_fn = start;
    uint64_t startCPU = PSCPUTimeNS(CLOCK_THREAD_CPUTIME_ID);
    if (!PSAOTCancelled()) {
        if (PS_SETJMP(ts->exit_jb) == 0) {
            exit_code = (uint32_t)PSRecompGuestCall(cpu, start, 1, &param);
        } else {
            exit_code = ts->exit_code;
        }
    }
    PSAOTFinishThread(ts, startCPU);
#else
    if (!PSAOTCancelled()) {
        if (PS_SETJMP(ts->exit_jb) == 0) {
            exit_code = (uint32_t)PSRecompGuestCall(cpu, start, 1, &param);
        } else {
            exit_code = ts->exit_code;
        }
    }
#endif
    ts->has_exit_jb = 0;
    PSRecompClearCurrentCPU();
    PSRecompReleaseHeldCS(ts);

    PSRecompLog("[recomp/thread] tid=%u exited with code %u\n", tid, exit_code);
    PSRecompDestroyCPU(cpu);

    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    gh = ps_get_handle_locked(handle);
    if (gh) {
        gh->thread_cpu = NULL;
        gh->thread_exit_code = exit_code;
        gh->signaled = 1;
        nwoken = ps_notify_handle_collect_locked(handle, woken);
        if (gh->thread_closed) gh->kind = H_FREE;
    }
    if (PSAOTCancelled()) {
        signal_all_waiters_locked();
        ps_cond_broadcast(&g_sync_cond);
    }
    ps_mutex_unlock(&g_sync_lock);
    ps_signal_collected(woken, nwoken);
    atomic_fetch_sub(&g_active_workers, 1u);
}

#ifdef _WIN32
static DWORD WINAPI host_worker_trampoline(LPVOID arg) {
    WorkerBoot *b = (WorkerBoot *)arg;
    uint64_t h = b->handle;
    free(b);
    run_guest_worker(h);
    return 0;
}
#else
static void *host_worker_trampoline(void *arg) {
    WorkerBoot *b = (WorkerBoot *)arg;
    uint64_t h = b->handle;
    free(b);
    run_guest_worker(h);
    return NULL;
}
#endif

void I_kernel32_dll_CreateThread(CPU *c) {
    uint64_t stack_sz = c->rdx;
    uint64_t start = c->r8, param = c->r9;
    uint32_t flags = (uint32_t)arg5(c);
    uint64_t tid_ptr = arg6(c);

    size_t gstack = (size_t)(stack_sz >= (4u << 20) ? stack_sz : (4u << 20));
    CPU *child = PSRecompCreateCPU(gstack);
    if (!child) { *cur_last_error(c) = 8; c->rax = 0; return; }
    uint32_t tid = cur_tid(child);

    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_THREAD);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (!gh) {
        ps_mutex_unlock(&g_sync_lock);
        PSRecompDestroyCPU(child);
        c->rax = 0;
        return;
    }
    gh->thread_cpu = child;
    gh->thread_tid = tid;
    gh->thread_start = start;
    gh->thread_param = param;
    gh->thread_suspended = (flags & 4u) != 0; // CREATE_SUSPENDED
    gh->signaled = 0;
    ps_mutex_unlock(&g_sync_lock);

    PSRecompLog("[recomp/thread] CreateThread(start=0x%llx, param=0x%llx, susp=%d) -> h=0x%llx tid=%u\n",
                (unsigned long long)start, (unsigned long long)param, (flags & 4u) != 0,
                (unsigned long long)h, tid);

    WorkerBoot *boot = (WorkerBoot *)malloc(sizeof(WorkerBoot));
    if (!boot) goto failed;
    boot->handle = h;
    atomic_fetch_add(&g_active_workers, 1u);
#ifdef _WIN32
    HANDLE ht = CreateThread(NULL, 0, host_worker_trampoline, boot, 0, NULL);
    if (!ht) { atomic_fetch_sub(&g_active_workers, 1u); goto failed; }
    CloseHandle(ht);
#else
    pthread_t pt;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) { atomic_fetch_sub(&g_active_workers, 1u); goto failed; }
    int error = pthread_attr_setstacksize(&attr, 8u << 20) ||
                pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) ||
                pthread_create(&pt, &attr, host_worker_trampoline, boot);
    pthread_attr_destroy(&attr);
    if (error) { atomic_fetch_sub(&g_active_workers, 1u); goto failed; }
#endif
    if (tid_ptr) wr32(tid_ptr, tid);
    c->rax = h;
    return;
failed:
    free(boot);
    ps_mutex_lock(&g_sync_lock);
    memset(gh, 0, sizeof *gh);
    ps_mutex_unlock(&g_sync_lock);
    PSRecompDestroyCPU(child);
    *cur_last_error(c) = 8;
    c->rax = 0;
}

void I_kernel32_dll_ResumeThread(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    uint32_t prev = 0;
    if (gh && gh->kind == H_THREAD) {
        prev = gh->thread_suspended ? 1u : 0u;
        gh->thread_suspended = 0;
        ps_cond_broadcast(&g_sync_cond);
    }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = prev;
}

void I_kernel32_dll_SetThreadPriority(CPU *c) {
    int prio = (int)(int32_t)c->rdx;
    int is_self = (c->rcx == (uint64_t)-2ULL);
    if (!is_self) {
        ps_mutex_lock(&g_sync_lock);
        GuestHandle *gh = ps_get_handle_locked(c->rcx);
        if (gh && gh->kind == H_THREAD) {
            gh->thread_priority = prio;
            if (gh->thread_cpu) {
                __atomic_store_n(&PSRecompThread(gh->thread_cpu)->desired_prio, prio, __ATOMIC_RELAXED);
            }
            if (gh->thread_tid == cur_tid(c)) is_self = 1;
        }
        ps_mutex_unlock(&g_sync_lock);
    }
    if (is_self) {
        PSRecompThreadState *ts = PSRecompThread(c);
        if (ts) {
            __atomic_store_n(&ts->desired_prio, prio, __ATOMIC_RELAXED);
            ps_sync_thread_qos(ts);
        }
    }
    c->rax = 1;
}

void I_kernel32_dll_GetThreadPriority(CPU *c) {
    int prio = 0;
    if (c->rcx != (uint64_t)-2ULL) {
        ps_mutex_lock(&g_sync_lock);
        GuestHandle *gh = ps_get_handle_locked(c->rcx);
        if (gh && gh->kind == H_THREAD) prio = gh->thread_priority;
        ps_mutex_unlock(&g_sync_lock);
    }
    c->rax = (uint64_t)(int64_t)prio;
}

void I_kernel32_dll_SetThreadAffinityMask(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_SetThreadIdealProcessor(CPU *c) { (void)c; c->rax = 0; }

void I_kernel32_dll_GetExitCodeThread(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_THREAD) {
        if (c->rdx) wr32(c->rdx, gh->signaled ? gh->thread_exit_code : 259u); // STILL_ACTIVE = 259
        c->rax = 1;
    } else {
        if (c->rdx) wr32(c->rdx, 0);
        c->rax = 1;
    }
    ps_mutex_unlock(&g_sync_lock);
}

void I_kernel32_dll_OpenThread(CPU *c) {
    uint32_t tid = (uint32_t)c->r8;
    ps_mutex_lock(&g_sync_lock);
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (g_handles[i].kind == H_THREAD && g_handles[i].thread_tid == tid) {
            ps_mutex_unlock(&g_sync_lock);
            c->rax = HANDLE_BASE + (uint64_t)i * 4ULL;
            return;
        }
    }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = ~1ULL;
}

void I_kernel32_dll_ExitThread(CPU *c) {
    PSRecompThreadState *ts = PSRecompThread(c);
    PSRecompLog("[recomp/thread] ExitThread(%llu) tid=%u\n", (unsigned long long)c->rcx, ts->tid);
    if (ts->has_exit_jb) {
        ts->has_exit_jb = 0;
        ts->exit_code = (uint32_t)c->rcx;
        PS_LONGJMP(ts->exit_jb, 1);
    }
}

void ps_set_guest_thread_name(CPU *c, uint32_t target_tid, const char *name) {
#ifdef __APPLE__
    if (!name) return;
    PSRecompThreadState *ts = PSRecompThread(c);
    if (target_tid == 0xffffffffu || (ts && ts->tid == target_tid)) {
        if (ts) {
            size_t i = 0;
            for (; i + 1 < sizeof(ts->cpu_usage.name) && name[i]; ++i)
                ts->cpu_usage.name[i] = name[i];
            ts->cpu_usage.name[i] = '\0';
        }
        return;
    }
    ps_mutex_lock(&g_sync_lock);
    for (uint32_t k = 1; k < MAX_HANDLES; ++k) {
        if (g_handles[k].kind == H_THREAD && g_handles[k].thread_tid == target_tid &&
            g_handles[k].thread_cpu) {
            PSRecompThreadState *tts = PSRecompThread(g_handles[k].thread_cpu);
            if (tts) {
                size_t i = 0;
                for (; i + 1 < sizeof(tts->cpu_usage.name) && name[i]; ++i)
                    tts->cpu_usage.name[i] = name[i];
                tts->cpu_usage.name[i] = '\0';
            }
            break;
        }
    }
    ps_mutex_unlock(&g_sync_lock);
#else
    (void)c; (void)target_tid; (void)name;
#endif
}

int PSRecompActiveWorkers(void) {
    return (int)atomic_load(&g_active_workers);
}

int PSRecompStopWorkers(unsigned timeout_ms) {
    if (!g_sync_locks_inited) return 1;
    uint64_t deadline = host_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        if (atomic_load(&g_active_workers) == 0) return 1;
        ps_mutex_lock(&g_sync_lock);
        signal_all_waiters_locked();
        ps_cond_broadcast(&g_sync_cond);
        ps_mutex_unlock(&g_sync_lock);
        ps_mutex_lock(&g_sleep_lock);
        ps_cond_broadcast(&g_sleep_cond);
        ps_mutex_unlock(&g_sleep_lock);
        if (host_monotonic_ns() >= deadline) break;
#ifdef _WIN32
        Sleep(5);
#else
        usleep(5000);
#endif
    }
    return atomic_load(&g_active_workers) == 0;
}

// ---------------- Sync Subsystem Init & Reset ----------------

void ps_recomp_sync_init(void) {
    if (!g_sync_locks_inited) {
        ps_mutex_init(&g_sync_lock);
        ps_cond_init(&g_sync_cond);
        ps_mutex_init(&g_sleep_lock);
        ps_cond_init(&g_sleep_cond);
        ps_fast_init(&g_cs_lock);
        ps_fast_init(&g_tls_lock);
        ps_fast_init(&g_d3d_lock);
        g_sync_locks_inited = 1;
    }
}

void ps_recomp_sync_reset(void) {
    if (g_sync_locks_inited) {
        ps_mutex_lock(&g_sync_lock);
        for (int i = 1; i < MAX_HANDLES; ++i) {
            if (g_handles[i].kind == H_FILE) {
                ps_destroy_file_resources(ps_detach_file_resources_locked(&g_handles[i]));
            } else if (g_handles[i].kind == H_FIND && g_handles[i].find) {
                ps_search_close(g_handles[i].find);
            }
        }
        memset(g_handles, 0, sizeof g_handles);
        memset(wait_queues, 0, sizeof wait_queues);
        ps_mutex_unlock(&g_sync_lock);

        ps_fast_lock(&g_cs_lock);
        for (int i = 1; i < MAX_CS_SLOTS; ++i) {
            if (g_cs_table[i].cs) {
                ps_guest_cs_destroy(g_cs_table[i].cs);
                free(g_cs_table[i].cs);
            }
        }
        memset(g_cs_table, 0, sizeof g_cs_table);
        ps_fast_unlock(&g_cs_lock);

        ps_fast_lock(&g_tls_lock);
        memset(g_tls_used, 0, sizeof g_tls_used);
        memset(g_fls_used, 0, sizeof g_fls_used);
        ps_fast_unlock(&g_tls_lock);
    }

    atomic_store(&g_perf_main_wait_ns, 0);
    atomic_store(&g_perf_main_wait_calls, 0);
    atomic_store(&g_perf_main_cs_ns, 0);
    atomic_store(&g_perf_main_cs_contended, 0);
    atomic_store(&g_perf_focus_tid, 0);
    atomic_store(&focus_wait_start, 0);
    atomic_store(&focus_wait_fn, 0);
    atomic_store(&focus_wait_kind, 0);
}
