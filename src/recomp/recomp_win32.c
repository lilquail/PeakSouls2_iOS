// Portable Win32, Steamworks, and D3D11/DXGI import shims for statically
// recompiled DarkSoulsII.exe (compiles cleanly on both Windows x64 and iOS ARM64).
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <direct.h>
#define strncasecmp _strnicmp
#else
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#endif
#include "recomp_rt.h"
#ifdef __APPLE__
#include "recomp_ios.h"
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);
extern uint64_t mach_continuous_time(void);
typedef struct { uint32_t numer, denom; } PSMachTimebase;
extern int mach_timebase_info(PSMachTimebase *info);
extern int pthread_set_qos_class_self_np(unsigned int qos_class, int relative_priority);
typedef struct { uint32_t _os_unfair_lock_opaque; } ps_unfair_lock_t;
extern void os_unfair_lock_lock(ps_unfair_lock_t *lock);
extern void os_unfair_lock_unlock(ps_unfair_lock_t *lock);
extern _Bool os_unfair_lock_trylock(ps_unfair_lock_t *lock);

static void ps_apply_win32_priority(int prio) {
    unsigned int qos = 0x15u; // QOS_CLASS_DEFAULT (lets XNU place light workers on E-cores)
    if (prio >= 2) qos = 0x21u;       // QOS_CLASS_USER_INTERACTIVE
    else if (prio == 1) qos = 0x19u;  // QOS_CLASS_USER_INITIATED
    else if (prio == 0) qos = 0x15u;  // QOS_CLASS_DEFAULT
    else if (prio >= -2) qos = 0x11u; // QOS_CLASS_UTILITY
    else qos = 0x09u;                 // QOS_CLASS_BACKGROUND
    pthread_set_qos_class_self_np(qos, 0);
}

static inline void ps_sync_thread_qos(PSRecompThreadState *ts) {
    if (!ts || ts->qos_promoted) return;
    int want = __atomic_load_n(&ts->desired_prio, __ATOMIC_RELAXED);
    if (want != ts->applied_prio) {
        ts->applied_prio = want;
        ps_apply_win32_priority(want);
    }
}
#else
static inline void ps_sync_thread_qos(PSRecompThreadState *ts) { (void)ts; }
#endif
#include "d3d11_com_bridge.h"
#include "scholar_ui.h"
#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// ---------------- Win64 stack argument helper ----------------
// On entry to I_<dll>_dll_<func>(CPU *c), [c->rsp] holds the guest return address,
// [c->rsp+8..0x20] is the 32-byte shadow space, and stack arg 5 is at [c->rsp+0x28].
static inline uint64_t arg5(const CPU *c) { return rds64(c->rsp + 0x28); }
static inline uint64_t arg6(const CPU *c) { return rds64(c->rsp + 0x30); }
static inline uint64_t arg7(const CPU *c) { return rds64(c->rsp + 0x38); }
static inline uint64_t arg8(const CPU *c) { return rds64(c->rsp + 0x40); }
static inline uint64_t arg9(const CPU *c) { return rds64(c->rsp + 0x48); }
static inline uint64_t arg10(const CPU *c) { return rds64(c->rsp + 0x50); }

// ---------------- UTF-16 <-> UTF-8 helpers ----------------

static size_t w16_to_utf8(uint64_t src_va, char *dst, size_t cap) {
    if (!src_va || !cap) { if (cap) dst[0] = 0; return 0; }
    size_t out = 0;
    for (size_t i = 0;; i++) {
        uint16_t ch = rd16(src_va + i * 2);
        if (!ch) break;
        if (ch < 0x80) {
            if (out + 1 >= cap) break;
            dst[out++] = (char)ch;
        } else if (ch < 0x800) {
            if (out + 2 >= cap) break;
            dst[out++] = (char)(0xc0 | (ch >> 6));
            dst[out++] = (char)(0x80 | (ch & 0x3f));
        } else {
            if (out + 3 >= cap) break;
            dst[out++] = (char)(0xe0 | (ch >> 12));
            dst[out++] = (char)(0x80 | ((ch >> 6) & 0x3f));
            dst[out++] = (char)(0x80 | (ch & 0x3f));
        }
    }
    dst[out] = 0;
    return out;
}

static size_t utf8_to_w16(const char *src, uint64_t dst_va, size_t max_units) {
    if (!src) return 0;
    size_t n = 0;
    const unsigned char *s = (const unsigned char *)src;
    while (*s) {
        uint32_t cp = *s++;
        if (cp >= 0xc0 && cp < 0xe0 && s[0]) {
            cp = ((cp & 0x1f) << 6) | (*s++ & 0x3f);
        } else if (cp >= 0xe0 && cp < 0xf0 && s[0] && s[1]) {
            cp = ((cp & 0x0f) << 12) | ((s[0] & 0x3f) << 6) | (s[1] & 0x3f);
            s += 2;
        }
        if (dst_va && n + 1 < max_units) wr16(dst_va + n * 2, (uint16_t)cp);
        n++;
    }
    if (dst_va && max_units) wr16(dst_va + (n < max_units ? n : max_units - 1) * 2, 0);
    return n;
}

static void cstr_lower(const char *src, char *dst, size_t cap) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; i++) {
        unsigned char ch = (unsigned char)src[i];
        dst[i] = (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
    }
    dst[i] = 0;
}

// ---------------- Portable Host Synchronization Primitives ----------------

#ifdef _WIN32
typedef CRITICAL_SECTION PSMutex;
typedef CONDITION_VARIABLE PSCond;
static inline void ps_mutex_init(PSMutex *m) { InitializeCriticalSection(m); }
static inline void ps_mutex_destroy(PSMutex *m) { DeleteCriticalSection(m); }
static inline void ps_mutex_lock(PSMutex *m) { EnterCriticalSection(m); }
static inline int  ps_mutex_trylock(PSMutex *m) { return TryEnterCriticalSection(m) != 0; }
static inline void ps_mutex_unlock(PSMutex *m) { LeaveCriticalSection(m); }
static inline void ps_cond_init(PSCond *cv) { InitializeConditionVariable(cv); }
static inline void ps_cond_destroy(PSCond *cv) { (void)cv; }
static inline void ps_cond_signal(PSCond *cv) { WakeConditionVariable(cv); }
static inline void ps_cond_broadcast(PSCond *cv) { WakeAllConditionVariable(cv); }
static inline int ps_cond_wait_ms(PSCond *cv, PSMutex *m, uint32_t ms) {
    return SleepConditionVariableCS(cv, m, ms == 0xffffffffu ? INFINITE : ms) != 0;
}
#else
typedef pthread_mutex_t PSMutex;
typedef pthread_cond_t PSCond;
static inline void ps_mutex_init(PSMutex *m) {
    pthread_mutex_init(m, NULL);
}
static inline void ps_mutex_destroy(PSMutex *m) { pthread_mutex_destroy(m); }
static inline void ps_mutex_lock(PSMutex *m) { pthread_mutex_lock(m); }
static inline int  ps_mutex_trylock(PSMutex *m) { return pthread_mutex_trylock(m) == 0; }
static inline void ps_mutex_unlock(PSMutex *m) { pthread_mutex_unlock(m); }
static inline void ps_cond_init(PSCond *cv) { pthread_cond_init(cv, NULL); }
static inline void ps_cond_destroy(PSCond *cv) { pthread_cond_destroy(cv); }
static inline void ps_cond_signal(PSCond *cv) { pthread_cond_signal(cv); }
static inline void ps_cond_broadcast(PSCond *cv) { pthread_cond_broadcast(cv); }
static inline int ps_cond_wait_ms(PSCond *cv, PSMutex *m, uint32_t ms) {
    if (ms == 0xffffffffu) {
        pthread_cond_wait(cv, m);
        return 1;
    }
#ifdef __APPLE__
    struct timespec rel;
    rel.tv_sec = (time_t)(ms / 1000u);
    rel.tv_nsec = (long)((ms % 1000u) * 1000000u);
    return pthread_cond_timedwait_relative_np(cv, m, &rel) == 0;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint64_t ns = (uint64_t)tv.tv_sec * 1000000000ULL + (uint64_t)tv.tv_usec * 1000ULL + (uint64_t)ms * 1000000ULL;
    struct timespec ts;
    ts.tv_sec = (time_t)(ns / 1000000000ULL);
    ts.tv_nsec = (long)(ns % 1000000000ULL);
    return pthread_cond_timedwait(cv, m, &ts) == 0;
#endif
}
#endif

#ifdef __APPLE__
typedef ps_unfair_lock_t PSFastLock;
static inline void ps_fast_init(PSFastLock *l) { l->_os_unfair_lock_opaque = 0; }
static inline void ps_fast_lock(PSFastLock *l) { os_unfair_lock_lock(l); }
static inline int  ps_fast_trylock(PSFastLock *l) { return os_unfair_lock_trylock(l) != 0; }
static inline void ps_fast_unlock(PSFastLock *l) { os_unfair_lock_unlock(l); }
#else
typedef PSMutex PSFastLock;
static inline void ps_fast_init(PSFastLock *l) { ps_mutex_init(l); }
static inline void ps_fast_lock(PSFastLock *l) { ps_mutex_lock(l); }
static inline int  ps_fast_trylock(PSFastLock *l) { return ps_mutex_trylock(l); }
static inline void ps_fast_unlock(PSFastLock *l) { ps_mutex_unlock(l); }
#endif

static PSMutex g_sync_lock;
static PSCond  g_sync_cond;
static PSMutex g_sleep_lock;
static PSCond  g_sleep_cond;
static PSFastLock g_cs_lock;
static PSFastLock g_tls_lock;
static PSFastLock g_d3d_lock;
static int g_win32_locks_inited;

static _Atomic uint32_t g_perf_focus_tid = 1001u;
static _Atomic uint64_t g_perf_main_wait_ns, g_perf_main_wait_calls;
static _Atomic uint64_t g_perf_main_cs_ns, g_perf_main_cs_contended;
static _Atomic uint64_t g_perf_io_ns, g_perf_io_reads, g_perf_io_writes;
static _Atomic uint64_t g_perf_read_bytes, g_perf_archive_bytes, g_perf_archive_ns;
static _Atomic uint64_t g_perf_archive_hints, g_perf_main_d3d_wait_ns, g_perf_main_io_ns;
static _Atomic uint64_t g_perf_vm_ns, g_perf_vm_calls;
static uint64_t host_monotonic_ns(void);

// Completed timings omit the one wait that never returned. Sample the
// presenting thread without acquiring a guest lock from the iOS UI.
static _Atomic uint64_t focus_wait_start, focus_wait_fn;
static _Atomic unsigned focus_wait_kind;
enum { WAIT_HANDLES = 1, WAIT_CS, WAIT_D3D };
static void focus_blocked(uint64_t start, uint64_t fn, unsigned kind) {
    atomic_store_explicit(&focus_wait_fn, fn, memory_order_relaxed);
    atomic_store_explicit(&focus_wait_kind, kind, memory_order_relaxed);
    atomic_store_explicit(&focus_wait_start, start, memory_order_release);
}
static void focus_resumed(uint64_t start) {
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

void PSRecompWin32PerfStats(PSRecompPerfStats *out) {
    out->main_wait_ns = atomic_load_explicit(&g_perf_main_wait_ns, memory_order_relaxed);
    out->main_wait_calls = atomic_load_explicit(&g_perf_main_wait_calls, memory_order_relaxed);
    out->main_cs_ns = atomic_load_explicit(&g_perf_main_cs_ns, memory_order_relaxed);
    out->main_cs_contended = atomic_load_explicit(&g_perf_main_cs_contended, memory_order_relaxed);
    out->io_ns = atomic_load_explicit(&g_perf_io_ns, memory_order_relaxed);
    out->io_reads = atomic_load_explicit(&g_perf_io_reads, memory_order_relaxed);
    out->io_writes = atomic_load_explicit(&g_perf_io_writes, memory_order_relaxed);
    out->read_bytes = atomic_load_explicit(&g_perf_read_bytes, memory_order_relaxed);
    out->archive_bytes = atomic_load_explicit(&g_perf_archive_bytes, memory_order_relaxed);
    out->archive_ns = atomic_load_explicit(&g_perf_archive_ns, memory_order_relaxed);
    out->archive_hints = atomic_load_explicit(&g_perf_archive_hints, memory_order_relaxed);
    out->main_d3d_wait_ns = atomic_load_explicit(&g_perf_main_d3d_wait_ns, memory_order_relaxed);
    out->main_io_ns = atomic_load_explicit(&g_perf_main_io_ns, memory_order_relaxed);
    out->focus_tid = atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed);
    out->vm_ns = atomic_load_explicit(&g_perf_vm_ns, memory_order_relaxed);
    out->vm_calls = atomic_load_explicit(&g_perf_vm_calls, memory_order_relaxed);
}

// ---------------- Last error, TLS, FLS (per-thread via PSRecompThread(c)) ----------------

static uint8_t  g_tls_used[1024];
static uint64_t g_fls_cb[256];
static uint8_t  g_fls_used[256];

static inline uint32_t *cur_last_error(const CPU *c) { return &PSRecompThread(c)->last_error; }
static inline uint32_t  cur_tid(const CPU *c) { return PSRecompThread(c)->tid; }

// ---------------- Path resolution (Windows guest path -> host path) ----------------

// ---------------- Handle table (Files, Events, Mutexes, Semaphores, Threads, Finds) ----------------

enum {
    H_FREE = 0,
    H_FILE = 1,
    H_EVENT = 2,
    H_MUTEX = 3,
    H_SEMA = 4,
    H_THREAD = 5,
    H_HEAP = 6,
    H_FIND = 7,
    H_DIRECTORY = 8,
};

typedef struct GuestHandle {
    int kind;
    FILE *fp;
    int fd;
    PSMutex *file_lock;
    int io_active;
    int close_pending;
    void *find;
    int writable;
    int overlapped;
    int signaled;
    int manual_reset;
    int sema_count;
    int sema_max;
    uint32_t mutex_owner;
    int mutex_count;
    int thread_suspended;
    int thread_closed;
    int thread_priority;
    uint32_t thread_tid;
    uint32_t thread_exit_code;
    uint64_t thread_start;
    uint64_t thread_param;
    CPU *thread_cpu;
    uint64_t size;
    // Only immutable game archives use a logical cursor. Ordinary guest seeks
    // and reads hold file_lock. Explicit-offset reads leave the cursor alone.
    int archive, advice_disabled;
    uint64_t cursor, last_end, advised_end;
    uint8_t *ra_buf;
    uint64_t ra_off;
    uint32_t ra_len;
    char path[1024];
} GuestHandle;

#define MAX_HANDLES 4096
static GuestHandle g_handles[MAX_HANDLES];
static const uint64_t HANDLE_BASE = 0x10000ULL;

static int64_t file_seek64(FILE *fp, int64_t off, int whence) {
#ifdef _WIN32
    if (_fseeki64(fp, off, whence) != 0) return -1;
    return _ftelli64(fp);
#else
    if (fseeko(fp, (off_t)off, whence) != 0) return -1;
    return (int64_t)ftello(fp);
#endif
}

static uint64_t alloc_handle_locked(int kind) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (g_handles[i].kind == H_FREE) {
            memset(&g_handles[i], 0, sizeof g_handles[i]);
            g_handles[i].kind = kind;
            return HANDLE_BASE + (uint64_t)i * 4ULL;
        }
    }
    return ~0ULL;
}

static uint64_t alloc_handle(int kind) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = alloc_handle_locked(kind);
    ps_mutex_unlock(&g_sync_lock);
    return h;
}

static GuestHandle *get_handle_locked(uint64_t h) {
    if (h < HANDLE_BASE || ((h - HANDLE_BASE) & 3ULL)) return NULL;
    uint64_t idx = (h - HANDLE_BASE) / 4ULL;
    if (idx == 0 || idx >= MAX_HANDLES || g_handles[idx].kind == H_FREE) return NULL;
    return &g_handles[idx];
}

static GuestHandle *get_handle(uint64_t h) {
    return get_handle_locked(h);
}

// ---------------- Heap tracking (exact HeapSize + clean session reset) ----------------

typedef struct HeapHdr {
    uint64_t magic;
    uint64_t size;
    struct HeapHdr *prev;
    struct HeapHdr *next;
} HeapHdr;
static const uint64_t HEAP_MAGIC = 0x50534850414c4c4fULL;
static HeapHdr *g_heap_head;
#ifdef __APPLE__
static ps_unfair_lock_t g_heap_guard = {0};
static inline void heap_lock(void) { os_unfair_lock_lock(&g_heap_guard); }
static inline void heap_unlock(void) { os_unfair_lock_unlock(&g_heap_guard); }
#elif defined(_WIN32)
static SRWLOCK g_heap_guard = SRWLOCK_INIT;
static inline void heap_lock(void) { AcquireSRWLockExclusive(&g_heap_guard); }
static inline void heap_unlock(void) { ReleaseSRWLockExclusive(&g_heap_guard); }
#else
static pthread_mutex_t g_heap_guard = PTHREAD_MUTEX_INITIALIZER;
static inline void heap_lock(void) { pthread_mutex_lock(&g_heap_guard); }
static inline void heap_unlock(void) { pthread_mutex_unlock(&g_heap_guard); }
#endif

static uint64_t heap_alloc_impl(size_t sz, int zero) {
    size_t total = sizeof(HeapHdr) + (sz ? sz : 16);
    HeapHdr *h = (HeapHdr *)(zero ? calloc(1, total) : malloc(total));
    if (!h) return 0;
    h->magic = HEAP_MAGIC;
    h->size = sz;
    heap_lock();
    h->prev = NULL;
    h->next = g_heap_head;
    if (g_heap_head) g_heap_head->prev = h;
    g_heap_head = h;
    heap_unlock();
    return (uint64_t)(uintptr_t)(h + 1);
}

static int heap_free_impl(uint64_t ptr) {
    if (!ptr) return 1;
    HeapHdr *h = ((HeapHdr *)(uintptr_t)ptr) - 1;
    heap_lock();
    if (h->magic == HEAP_MAGIC) {
        h->magic = 0;
        if (h->prev) h->prev->next = h->next;
        else if (g_heap_head == h) g_heap_head = h->next;
        if (h->next) h->next->prev = h->prev;
        h->prev = h->next = NULL;
        heap_unlock();
        free(h);
        return 1;
    }
    heap_unlock();
    return 1;
}

static uint64_t heap_realloc_impl(uint64_t ptr, size_t sz, int zero) {
    if (!ptr) return heap_alloc_impl(sz, zero);
    HeapHdr *old = ((HeapHdr *)(uintptr_t)ptr) - 1;
    size_t total = sizeof(HeapHdr) + (sz ? sz : 16);
    heap_lock();
    if (old->magic != HEAP_MAGIC) {
        heap_unlock();
        return heap_alloc_impl(sz, zero);
    }
    size_t old_sz = (size_t)old->size;
    if (old->prev) old->prev->next = old->next;
    else if (g_heap_head == old) g_heap_head = old->next;
    if (old->next) old->next->prev = old->prev;
    old->prev = old->next = NULL;
    heap_unlock();

    HeapHdr *nh = (HeapHdr *)realloc(old, total);
    if (!nh) {
        heap_lock();
        old->prev = NULL;
        old->next = g_heap_head;
        if (g_heap_head) g_heap_head->prev = old;
        g_heap_head = old;
        heap_unlock();
        return 0;
    }
    nh->size = sz;
    if (zero && sz > old_sz) memset((uint8_t *)(nh + 1) + old_sz, 0, sz - old_sz);
    heap_lock();
    nh->prev = NULL;
    nh->next = g_heap_head;
    if (g_heap_head) g_heap_head->prev = nh;
    g_heap_head = nh;
    heap_unlock();
    return (uint64_t)(uintptr_t)(nh + 1);
}

static size_t heap_size_impl(uint64_t ptr) {
    if (!ptr) return 0;
    HeapHdr *h = ((HeapHdr *)(uintptr_t)ptr) - 1;
    return (h->magic == HEAP_MAGIC) ? (size_t)h->size : 0;
}

// ---------------- D3D11 / DXGI COM bridge integration ----------------

// Fallback headless runtime is allocated lazily only when no external renderer
// (e.g. PSMetalD3D11 on iOS) is installed, keeping iOS BSS lean.
static PSD3D11Runtime *g_d3d_rt_owned;
static PSD3D11Runtime *g_d3d_rt_ptr;
static PSD3D11ComBridge g_d3d_bridge;
static uint8_t *g_d3d_obj_mem;
static uint8_t *g_d3d_vtbl_mem;
static int g_d3d_com_mapped;

static _Atomic uint32_t uiCenter, uiLeft, uiRight, uiBleed;

PSUILayoutStats PSRecompUILayoutStats(void) {
    return (PSUILayoutStats){atomic_load(&uiCenter), atomic_load(&uiLeft),
                             atomic_load(&uiRight), atomic_load(&uiBleed)};
}

uint32_t PSRecompUIPlacement(uint32_t flags, uint64_t caller) {
    const PSD3D11Runtime *rt = g_d3d_rt_ptr;
    if (!rt || !PSUIWide(rt->display_width, rt->display_height)) return flags;
    if (caller) return PSUILayerFlags(caller, flags);
    uint32_t layout = PSUIResolveFlags(flags);
    switch (layout & 15u) {
        case PS_UI_LEFT:   atomic_fetch_add_explicit(&uiLeft,1,memory_order_relaxed); break;
        case PS_UI_RIGHT:  atomic_fetch_add_explicit(&uiRight,1,memory_order_relaxed); break;
        case PS_UI_CENTER: atomic_fetch_add_explicit(&uiCenter,1,memory_order_relaxed); break;
        case 0:            atomic_fetch_add_explicit(&uiBleed,1,memory_order_relaxed); break;
    }
    return layout;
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
}

static int d3d_read_mem(void *u, uint64_t va, void *dst, size_t size) {
    (void)u;
    if (!va) return 0;
    memcpy(dst, (const void *)(uintptr_t)va, size);
    return 1;
}

static int d3d_write_mem(void *u, uint64_t va, const void *src, size_t size) {
    (void)u;
    if (!va) return 0;
    memcpy((void *)(uintptr_t)va, src, size);
    return 1;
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

#ifdef __APPLE__
extern int PSAOTCancelled(void);
static void ps_exit_if_cancelled(CPU *c) {
    if (PSAOTCancelled() && c && c->thread && PSRecompThread(c)->has_exit_jb) {
        PSRecompThreadState *ts = PSRecompThread(c);
        ts->has_exit_jb = 0;
        ts->exit_code = 0;
        PS_LONGJMP(ts->exit_jb, 1);
    }
}
#else
static inline void ps_exit_if_cancelled(CPU *c) { (void)c; }
#endif

_Static_assert(offsetof(CPU, rax) == PS_X64_RAX * 8 &&
               offsetof(CPU, rcx) == PS_X64_RCX * 8 &&
               offsetof(CPU, rdx) == PS_X64_RDX * 8 &&
               offsetof(CPU, rsp) == PS_X64_RSP * 8 &&
               offsetof(CPU, r8)  == PS_X64_R8  * 8 &&
               offsetof(CPU, r9)  == PS_X64_R9  * 8,
               "CPU GPR layout must match PS_X64_* register array");

static int unknown_call_dispatch(CPU *c, uint64_t target) {
    if (PSD3D11ComIsThunk(target)) {
        if (!g_d3d_com_mapped) return 0;
        if (target == PS_D3D11_THUNK_BASE + (4ULL << 12) + 8ULL * 8ULL) {
            ps_exit_if_cancelled(c);
            atomic_store_explicit(&g_perf_focus_tid, cur_tid(c), memory_order_relaxed);
#ifdef __APPLE__
            PSRecompThreadState *ts = PSRecompThread(c);
            if (ts && !ts->qos_promoted) {
                ts->qos_promoted = 1;
                pthread_set_qos_class_self_np(0x21u, 0); // QOS_CLASS_USER_INTERACTIVE
            }
#endif
        }
        uint64_t *regs = &c->rax;
        if (!ps_fast_trylock(&g_d3d_lock)) {
            int presenting = cur_tid(c) == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed);
            uint64_t start = presenting ? host_monotonic_ns() : 0;
            if (presenting) focus_blocked(start, c->fn, WAIT_D3D);
            ps_fast_lock(&g_d3d_lock);
            if (presenting) focus_resumed(start);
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

// ---------------- Real Critical Section Table ----------------

#define MAX_CS_SLOTS 8192
#ifdef __APPLE__
// Recursive wrapper around os_unfair_lock padded to a 128-byte Apple Silicon
// cache line so unrelated guest CRITICAL_SECTIONs never false-share across P/E clusters.
typedef struct PSGuestCS {
    _Atomic uint32_t owner;
    uint32_t count;
    ps_unfair_lock_t lock;
    uint8_t _pad[128 - 12];
} PSGuestCS;

static inline void ps_guest_cs_init(PSGuestCS *cs, uint32_t spin_count) {
    (void)spin_count;
    atomic_store_explicit(&cs->owner, 0, memory_order_relaxed);
    cs->count = 0;
    cs->lock._os_unfair_lock_opaque = 0;
}

static inline void ps_guest_cs_destroy(PSGuestCS *cs) { (void)cs; }

static inline int ps_guest_cs_trylock(PSGuestCS *cs, uint32_t tid) {
    uint32_t id = tid ? tid : 0xffffffffu;
    if (atomic_load_explicit(&cs->owner, memory_order_relaxed) == id) {
        ++cs->count;
        return 1;
    }
    if (os_unfair_lock_trylock(&cs->lock)) {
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
    if (os_unfair_lock_trylock(&cs->lock)) {
        atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
        cs->count = 1;
        return;
    }
    ps_exit_if_cancelled(c);
    ps_sync_thread_qos(PSRecompThread(c));
    uint64_t t0 = 0;
    if (is_focus) {
        t0 = host_monotonic_ns();
        focus_blocked(t0, fn, WAIT_CS);
    }
    os_unfair_lock_lock(&cs->lock);
    atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
    cs->count = 1;
    if (t0) {
        focus_resumed(t0);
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
    os_unfair_lock_unlock(&cs->lock);
}
#else
typedef struct PSGuestCS {
    _Atomic uint32_t owner;
    uint32_t count;
    PSMutex lock;
} PSGuestCS;

static inline void ps_guest_cs_init(PSGuestCS *cs, uint32_t spin_count) {
    (void)spin_count;
    atomic_store_explicit(&cs->owner, 0, memory_order_relaxed);
    cs->count = 0;
    ps_mutex_init(&cs->lock);
}

static inline void ps_guest_cs_destroy(PSGuestCS *cs) {
    ps_mutex_destroy(&cs->lock);
}

static inline int ps_guest_cs_trylock(PSGuestCS *cs, uint32_t tid) {
    uint32_t id = tid ? tid : 0xffffffffu;
    uint32_t cur = atomic_load_explicit(&cs->owner, memory_order_relaxed);
    if (cur == id) {
        ++cs->count;
        return 1;
    }
    if (cur != 0) return 0;
    if (ps_mutex_trylock(&cs->lock)) {
        atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
        cs->count = 1;
        return 1;
    }
    return 0;
}

static inline void ps_guest_cs_lock(PSGuestCS *cs, CPU *c, uint32_t tid, int is_focus, uint64_t fn) {
    (void)c;
    uint32_t id = tid ? tid : 0xffffffffu;
    if (atomic_load_explicit(&cs->owner, memory_order_relaxed) == id) {
        ++cs->count;
        return;
    }
    if (ps_mutex_trylock(&cs->lock)) {
        atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
        cs->count = 1;
        return;
    }
    uint64_t t0 = 0;
    if (is_focus) {
        t0 = host_monotonic_ns();
        focus_blocked(t0, fn, WAIT_CS);
    }
    ps_mutex_lock(&cs->lock);
    atomic_store_explicit(&cs->owner, id, memory_order_relaxed);
    cs->count = 1;
    if (t0) {
        focus_resumed(t0);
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
    ps_mutex_unlock(&cs->lock);
}
#endif

typedef struct GuestCS {
    uint64_t guest_va;
    PSGuestCS *cs;
} GuestCS;
static GuestCS g_cs_table[MAX_CS_SLOTS];

static PSGuestCS *cs_get_or_create(uint64_t va, uint32_t spin_count) {
    if (!va) return NULL;
    uint32_t hint = rd32(va + 0x20);
    if (hint > 0 && hint < MAX_CS_SLOTS && g_cs_table[hint].guest_va == va && g_cs_table[hint].cs) {
        return g_cs_table[hint].cs;
    }
    ps_fast_lock(&g_cs_lock);
    if (hint > 0 && hint < MAX_CS_SLOTS && g_cs_table[hint].guest_va == va && g_cs_table[hint].cs) {
        PSGuestCS *m = g_cs_table[hint].cs;
        ps_fast_unlock(&g_cs_lock);
        return m;
    }
    int free_idx = -1;
    for (int i = 1; i < MAX_CS_SLOTS; i++) {
        if (g_cs_table[i].guest_va == va && g_cs_table[i].cs) {
            PSGuestCS *m = g_cs_table[i].cs;
            wr32(va + 0x20, (uint32_t)i);
            ps_fast_unlock(&g_cs_lock);
            return m;
        }
        if (free_idx < 0 && g_cs_table[i].guest_va == 0) free_idx = i;
    }
    if (free_idx < 0) {
        ps_fast_unlock(&g_cs_lock);
        PSRecompLog("[recomp] FATAL: CRITICAL_SECTION table full!\n");
        abort();
    }
    PSGuestCS *m = NULL;
#ifdef __APPLE__
    if (posix_memalign((void **)&m, 128, sizeof(PSGuestCS)) != 0) m = NULL;
    if (m) memset(m, 0, sizeof(PSGuestCS));
#else
    m = (PSGuestCS *)calloc(1, sizeof(PSGuestCS));
#endif
    if (!m) { ps_fast_unlock(&g_cs_lock); abort(); }
    ps_guest_cs_init(m, spin_count);
    g_cs_table[free_idx].guest_va = va;
    g_cs_table[free_idx].cs = m;
    wr32(va + 0x20, (uint32_t)free_idx);
    ps_fast_unlock(&g_cs_lock);
    return m;
}

static void cs_init_va(uint64_t va, uint32_t spin_count) {
    if (!va) return;
    memset((void *)(uintptr_t)va, 0, 40);
    (void)cs_get_or_create(va, spin_count);
}

static void cs_delete_va(uint64_t va) {
    if (!va) return;
    ps_fast_lock(&g_cs_lock);
    uint32_t hint = rd32(va + 0x20);
    int idx = -1;
    if (hint > 0 && hint < MAX_CS_SLOTS && g_cs_table[hint].guest_va == va) {
        idx = (int)hint;
    } else {
        for (int i = 1; i < MAX_CS_SLOTS; i++) {
            if (g_cs_table[i].guest_va == va) { idx = i; break; }
        }
    }
    if (idx > 0) {
        PSGuestCS *m = g_cs_table[idx].cs;
        g_cs_table[idx].guest_va = 0;
        g_cs_table[idx].cs = NULL;
        wr32(va + 0x20, 0);
        if (m) {
            ps_guest_cs_destroy(m);
            free(m);
        }
    }
    ps_fast_unlock(&g_cs_lock);
}

// ---------------- Dynamic export table for GetProcAddress ----------------

static void stub_FlsAlloc(CPU *c) {
    ps_fast_lock(&g_tls_lock);
    for (int i = 1; i < 256; i++) {
        if (!g_fls_used[i]) {
            g_fls_used[i] = 1;
            g_fls_cb[i] = c->rcx;
            PSRecompThread(c)->fls[i] = 0;
            ps_fast_unlock(&g_tls_lock);
            c->rax = (uint64_t)i;
            return;
        }
    }
    ps_fast_unlock(&g_tls_lock);
    c->rax = 0xffffffffULL;
}
static void stub_FlsGetValue(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    c->rax = (idx < 256 && g_fls_used[idx]) ? PSRecompThread(c)->fls[idx] : 0;
}
static void stub_FlsSetValue(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    if (idx < 256 && g_fls_used[idx]) { PSRecompThread(c)->fls[idx] = c->rdx; c->rax = 1; }
    else c->rax = 0;
}
static void stub_FlsFree(CPU *c) {
    uint32_t idx = (uint32_t)c->rcx;
    ps_fast_lock(&g_tls_lock);
    if (idx < 256 && g_fls_used[idx]) { g_fls_used[idx] = 0; PSRecompThread(c)->fls[idx] = 0; c->rax = 1; }
    else c->rax = 0;
    ps_fast_unlock(&g_tls_lock);
}
static void stub_InitializeCriticalSectionEx(CPU *c) {
    cs_init_va(c->rcx, (uint32_t)(c->rdx & 0x00ffffffu));
    c->rax = 1;
}
static void locale_info_common(CPU *c, uint32_t lctype, uint64_t dst, int cch) {
    if (lctype & 0x20000000u) { // LOCALE_RETURN_NUMBER
        uint32_t val = 1252;
        uint32_t base = lctype & 0xffffu;
        if (base == 0x000b) val = 437; // OEM CP
        else if (base == 0x1004) val = 1252; // ANSI CP
        else val = 1252;
        if (dst && cch >= 2) wr32(dst, val);
        c->rax = 2;
        return;
    }
    const char *s = "en-US";
    uint32_t base = lctype & 0xffffu;
    if (base == 0x1004) s = "1252";
    else if (base == 0x000b) s = "437";
    else if (base == 0x0059) s = "en";
    else if (base == 0x005a) s = "US";
    else if (base == 0x0001) s = "0409";
    size_t need = strlen(s) + 1;
    if (!dst || cch == 0) { c->rax = need; return; }
    utf8_to_w16(s, dst, (size_t)cch);
    c->rax = need <= (size_t)cch ? need : (size_t)cch;
}
static void stub_GetLocaleInfoEx(CPU *c) {
    locale_info_common(c, (uint32_t)c->rdx, c->r8, (int)c->r9);
}
static void stub_IsValidLocaleName(CPU *c) { (void)c; c->rax = 1; }
static void stub_GetUserDefaultLocaleName(CPU *c) {
    if (c->rcx && c->rdx >= 6) {
        utf8_to_w16("en-US", c->rcx, (size_t)c->rdx);
        c->rax = 6;
    } else c->rax = 0;
}
static void stub_CreateEventExW(CPU *c) {
    uint32_t flags = (uint32_t)c->r8;
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = alloc_handle_locked(H_EVENT);
    GuestHandle *gh = get_handle_locked(h);
    if (gh) { gh->manual_reset = (flags & 1) != 0; gh->signaled = (flags & 2) != 0; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}
static void stub_CreateSemaphoreExW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = alloc_handle_locked(H_SEMA);
    GuestHandle *gh = get_handle_locked(h);
    if (gh) { gh->sema_count = (int)c->rdx; gh->sema_max = (int)c->r8; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}
static void stub_GetTickCount64(CPU *c);

// ---------------- KERNEL32.DLL ----------------

void I_kernel32_dll_GetCurrentProcess(CPU *c) { c->rax = ~0ULL; }
void I_kernel32_dll_GetCurrentThread(CPU *c) { c->rax = ~1ULL; }
void I_kernel32_dll_GetCurrentProcessId(CPU *c) { c->rax = 1000; }
void I_kernel32_dll_GetCurrentThreadId(CPU *c) { c->rax = cur_tid(c); }
void I_kernel32_dll_GetLastError(CPU *c) { c->rax = *cur_last_error(c); }
void I_kernel32_dll_SetLastError(CPU *c) { *cur_last_error(c) = (uint32_t)c->rcx; }
void I_kernel32_dll_EncodePointer(CPU *c) { c->rax = c->rcx ^ 0x5a5a5a5a5a5a5a5aULL; }
void I_kernel32_dll_DecodePointer(CPU *c) { c->rax = c->rcx ^ 0x5a5a5a5a5a5a5a5aULL; }
void I_kernel32_dll_IsDebuggerPresent(CPU *c) { c->rax = 0; }
void I_kernel32_dll_IsProcessorFeaturePresent(CPU *c) {
    uint32_t f = (uint32_t)c->rcx;
    // PF_COMPARE_EXCHANGE_DOUBLE(2), MMX(3), XMMI(6), XMMI64(10), SSE3(13), CMPXCHG128(14), FASTFAIL(23)
    c->rax = (f == 2 || f == 3 || f == 6 || f == 10 || f == 13 || f == 14 || f == 23) ? 1 : 0;
}

void I_kernel32_dll_GetVersion(CPU *c) { c->rax = 0x23f00206ULL; } // Win 6.2 build 9200
void I_kernel32_dll_GetVersionExW(CPU *c) {
    if (!c->rcx) { c->rax = 0; return; }
    wr32(c->rcx + 4, 6);
    wr32(c->rcx + 8, 2);
    wr32(c->rcx + 12, 9200);
    wr32(c->rcx + 16, 2); // VER_PLATFORM_WIN32_NT
    wr16(c->rcx + 20, 0);
    c->rax = 1;
}
void I_kernel32_dll_VerifyVersionInfoW(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_VerSetConditionMask(CPU *c) { c->rax = c->rcx; }

void I_kernel32_dll_GetSystemInfo(CPU *c) {
    if (!c->rcx) return;
    uint32_t ncpu = PSRecompHostCpuCount();
    memset((void *)(uintptr_t)c->rcx, 0, 48);
    wr16(c->rcx + 0, 9);                        // PROCESSOR_ARCHITECTURE_AMD64
    wr32(c->rcx + 4, 4096);                     // dwPageSize
    wr64(c->rcx + 8, 0x10000ULL);               // lpMinimumApplicationAddress
    wr64(c->rcx + 16, 0x7ffffffeffffULL);
    wr64(c->rcx + 24, (1ULL << ncpu) - 1ULL);   // dwActiveProcessorMask
    wr32(c->rcx + 32, ncpu);                    // dwNumberOfProcessors
    wr32(c->rcx + 36, 8664);                    // dwProcessorType
    wr32(c->rcx + 40, 65536);                   // dwAllocationGranularity
    wr16(c->rcx + 44, 6);                       // wProcessorLevel
}

void I_kernel32_dll_GlobalMemoryStatus(CPU *c) {
    if (!c->rcx) return;
    wr32(c->rcx + 0, 56);
    wr32(c->rcx + 4, 25);
    wr64(c->rcx + 8, 4ULL << 30);
    wr64(c->rcx + 16, 3ULL << 30);
    wr64(c->rcx + 24, 4ULL << 30);
    wr64(c->rcx + 32, 3ULL << 30);
    wr64(c->rcx + 40, 4ULL << 30);
    wr64(c->rcx + 48, 3ULL << 30);
}

void I_kernel32_dll_QueryPerformanceFrequency(CPU *c) {
    if (c->rcx) wr64(c->rcx, 10000000ULL);
    c->rax = 1;
}

static inline uint64_t host_monotonic_ns(void) {
    return PSRecompMonotonicNs();
}

void I_kernel32_dll_QueryPerformanceCounter(CPU *c) {
    if (c->rcx) wr64(c->rcx, host_monotonic_ns() / 100ULL);
    c->rax = 1;
}
void I_kernel32_dll_GetTickCount(CPU *c) { c->rax = (uint32_t)(host_monotonic_ns() / 1000000ULL); }
static void stub_GetTickCount64(CPU *c) { c->rax = host_monotonic_ns() / 1000000ULL; }

// Keep guest local time in UTC, including directory and save-file timestamps.
#define FILETIME_EPOCH 116444736000000000ULL
static uint64_t host_file_time(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((uint64_t)ft.dwHighDateTime<<32)|ft.dwLowDateTime;
#else
    struct timeval t;
    gettimeofday(&t,NULL);
    return FILETIME_EPOCH+(uint64_t)t.tv_sec*10000000+(uint64_t)t.tv_usec*10;
#endif
}
void I_kernel32_dll_GetSystemTimeAsFileTime(CPU *c) {
    if (c->rcx) wr64(c->rcx,host_file_time());
}
static int system_time(uint64_t ft,uint64_t out) {
    if (!out) return 0;
#ifdef _WIN32
    FILETIME file={(DWORD)ft,(DWORD)(ft>>32)};
    return FileTimeToSystemTime(&file,(SYSTEMTIME *)(uintptr_t)out);
#else
    time_t seconds=(time_t)(ft/10000000ULL)-11644473600LL;
    struct tm tm;
    if (!gmtime_r(&seconds,&tm) || tm.tm_year>28927) return 0;
    wr16(out,tm.tm_year+1900); wr16(out+2,tm.tm_mon+1); wr16(out+4,tm.tm_wday);
    wr16(out+6,tm.tm_mday); wr16(out+8,tm.tm_hour); wr16(out+10,tm.tm_min);
    wr16(out+12,tm.tm_sec); wr16(out+14,(ft/10000)%1000);
    return 1;
#endif
}
void I_kernel32_dll_GetLocalTime(CPU *c) { system_time(host_file_time(),c->rcx); }
void I_kernel32_dll_FileTimeToLocalFileTime(CPU *c) {
    c->rax=c->rcx && c->rdx;
    if (c->rax) wr64(c->rdx,rd64(c->rcx));
}
void I_kernel32_dll_LocalFileTimeToFileTime(CPU *c) { I_kernel32_dll_FileTimeToLocalFileTime(c); }
void I_kernel32_dll_SystemTimeToFileTime(CPU *c) {
    c->rax=0;
    if (!c->rcx || !c->rdx) return;
#ifdef _WIN32
    c->rax=SystemTimeToFileTime((SYSTEMTIME *)(uintptr_t)c->rcx,(FILETIME *)(uintptr_t)c->rdx);
#else
    uint64_t src=c->rcx;
    int y=rd16(src),m=rd16(src+2),day=rd16(src+6),hour=rd16(src+8);
    int minute=rd16(src+10),sec=rd16(src+12),ms=rd16(src+14);
    if (y<1601 || y>30827 || !m || m>12 || !day || day>31 || hour>23 || minute>59 || sec>59 || ms>999) return;
    struct tm tm={.tm_year=y-1900,.tm_mon=m-1,.tm_mday=day,.tm_hour=hour,.tm_min=minute,.tm_sec=sec};
    time_t seconds=timegm(&tm);
    if (tm.tm_mday!=day || tm.tm_mon!=m-1) return;
    wr64(c->rdx,(uint64_t)(seconds+11644473600LL)*10000000ULL+ms*10000ULL);
    c->rax=1;
#endif
}
void I_kernel32_dll_FileTimeToSystemTime(CPU *c) {
    c->rax=c->rcx && system_time(rd64(c->rcx),c->rdx);
}

void I_kernel32_dll_Sleep(CPU *c) {
    ps_exit_if_cancelled(c);
    ps_sync_thread_qos(PSRecompThread(c));
    uint32_t ms = (uint32_t)c->rcx;
    if (ms == 0) {
#ifdef _WIN32
        Sleep(0);
#else
        sched_yield();
#endif
        return;
    }
    uint32_t tid = cur_tid(c);
    uint64_t t0 = (tid == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed)) ? host_monotonic_ns() : 0;
#ifdef _WIN32
    Sleep(ms);
#else
    if (g_win32_locks_inited) {
        uint64_t deadline = host_monotonic_ns() + (uint64_t)ms * 1000000ULL;
        ps_mutex_lock(&g_sleep_lock);
        for (;;) {
#ifdef __APPLE__
            if (PSAOTCancelled()) break;
#endif
            uint64_t now = host_monotonic_ns();
            if (now >= deadline) break;
            uint32_t rem_ms = (uint32_t)((deadline - now + 999999ULL) / 1000000ULL);
            ps_cond_wait_ms(&g_sleep_cond, &g_sleep_lock, rem_ms);
        }
        ps_mutex_unlock(&g_sleep_lock);
    } else {
        usleep(ms * 1000u);
    }
#endif
    if (t0) {
        atomic_fetch_add_explicit(&g_perf_main_wait_ns, host_monotonic_ns() - t0, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_main_wait_calls, 1u, memory_order_relaxed);
    }
    ps_exit_if_cancelled(c);
}

void I_kernel32_dll_SleepEx(CPU *c) {
    I_kernel32_dll_Sleep(c);
    c->rax = 0;
}

void I_kernel32_dll_SwitchToThread(CPU *c) {
    ps_exit_if_cancelled(c);
#ifdef _WIN32
    c->rax = SwitchToThread() ? 1 : 0;
#else
    sched_yield();
    c->rax = 1;
#endif
}

// ---- Heap & Virtual Memory ----

void I_kernel32_dll_GetProcessHeap(CPU *c) { c->rax = 0x1000ULL; }
void I_kernel32_dll_HeapCreate(CPU *c) { (void)c; c->rax = 0x1000ULL; }
void I_kernel32_dll_HeapDestroy(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapAlloc(CPU *c) { c->rax = heap_alloc_impl((size_t)c->r8, (c->rdx & 8) != 0); }
void I_kernel32_dll_HeapReAlloc(CPU *c) { c->rax = heap_realloc_impl(c->r8, (size_t)c->r9, (c->rdx & 8) != 0); }
void I_kernel32_dll_HeapFree(CPU *c) { c->rax = (uint64_t)heap_free_impl(c->r8); }
void I_kernel32_dll_HeapSize(CPU *c) { c->rax = (uint64_t)heap_size_impl(c->r8); }
void I_kernel32_dll_HeapSetInformation(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapQueryInformation(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_HeapLock(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapUnlock(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapWalk(CPU *c) { *cur_last_error(c) = 259; c->rax = 0; }

void I_kernel32_dll_GlobalAlloc(CPU *c) { c->rax = heap_alloc_impl((size_t)c->rdx, (c->rcx & 0x40) != 0); }
void I_kernel32_dll_GlobalLock(CPU *c) { c->rax = c->rcx; }
void I_kernel32_dll_GlobalUnlock(CPU *c) { (void)c; c->rax = 1; }

#ifndef _WIN32
// Track only guest-owned mappings. A commit inside an existing reservation
// must preserve its address, even on a host with 16 KiB pages.
typedef struct VMBlock { struct VMBlock *next; uintptr_t start; size_t length; } VMBlock;
static VMBlock *vmBlocks;
static pthread_mutex_t vmLock=PTHREAD_MUTEX_INITIALIZER;
static VMBlock **vmLookup(uintptr_t start, size_t size) {
    VMBlock **it=&vmBlocks;
    while (*it) {
        if (start>=(*it)->start && size<=(*it)->length && start-(*it)->start<=(*it)->length-size) break;
        it=&(*it)->next;
    }
    return it;
}
#endif
void I_kernel32_dll_VirtualAlloc(CPU *c) {
    uint64_t vt0 = host_monotonic_ns();
    uint64_t req = c->rcx;
    size_t sz = (size_t)c->rdx;
    if (!sz || sz>SIZE_MAX-65535) { c->rax = 0; return; }
    size_t aligned = (sz + 0xffffULL) & ~0xffffULL;
#ifdef _WIN32
    void *p = VirtualAlloc((void *)(uintptr_t)req, aligned,
                           (DWORD)(c->r8 ? c->r8 : (MEM_RESERVE | MEM_COMMIT)), PAGE_READWRITE);
    if (!p && req) p = VirtualAlloc(NULL, aligned, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    c->rax = (uint64_t)(uintptr_t)p;
#else
    c->rax=0;
    pthread_mutex_lock(&vmLock);
    if (req && (c->r8&0x1000) && !(c->r8&0x2000)) {
        if (*vmLookup(req,sz)) c->rax=req;
    } else {
        VMBlock *block=malloc(sizeof *block);
        if (block) {
            void *p=mmap((void *)(uintptr_t)req,aligned,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
            if (p!=MAP_FAILED && (!req || (uintptr_t)p==req)) {
                *block=(VMBlock){vmBlocks,(uintptr_t)p,aligned};
                vmBlocks=block;
                c->rax=(uintptr_t)p;
            } else {
                if (p!=MAP_FAILED) munmap(p,aligned);
                free(block);
            }
        }
    }
    pthread_mutex_unlock(&vmLock);
    if (!c->rax) *cur_last_error(c)=req?487:8;
#endif
    atomic_fetch_add_explicit(&g_perf_vm_ns, host_monotonic_ns() - vt0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_perf_vm_calls, 1u, memory_order_relaxed);
}

void I_kernel32_dll_VirtualFree(CPU *c) {
    uint64_t vt0 = host_monotonic_ns();
#ifdef _WIN32
    c->rax=VirtualFree((void *)(uintptr_t)c->rcx,(size_t)c->rdx,(DWORD)c->r8);
    if (!c->rax) *cur_last_error(c)=GetLastError();
#else
    pthread_mutex_lock(&vmLock);
    VMBlock **link=vmLookup(c->rcx,c->rdx), *b=*link;
    c->rax=0;
    if (b && c->r8==0x8000 && !c->rdx && c->rcx==b->start && !munmap((void *)b->start,b->length)) {
        *link=b->next;
        free(b);
        c->rax=1;
    } else if (b && c->r8==0x4000 && (c->rdx || c->rcx==b->start)) {
        // Release physical pages for whole host pages inside our owned VMBlock via
        // fresh anonymous zero-fill-on-demand mappings; only memset partial edge bytes.
        uintptr_t lo = (uintptr_t)c->rcx;
        size_t len = c->rdx ? (size_t)c->rdx : b->length;
        uintptr_t hi = lo + len;
#ifdef __APPLE__
        const size_t page = 16384u;
#else
        const size_t page = 4096u;
#endif
        uintptr_t alo = (lo + page - 1u) & ~(uintptr_t)(page - 1u);
        uintptr_t ahi = hi & ~(uintptr_t)(page - 1u);
        if (ahi > alo) {
            if (lo < alo) memset((void *)lo, 0, alo - lo);
            void *p = mmap((void *)alo, ahi - alo, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
            if (p == MAP_FAILED) memset((void *)alo, 0, ahi - alo);
            if (ahi < hi) memset((void *)ahi, 0, hi - ahi);
        } else {
            memset((void *)lo, 0, len);
        }
        c->rax=1;
    }
    pthread_mutex_unlock(&vmLock);
    if (!c->rax) *cur_last_error(c)=487;
#endif
    atomic_fetch_add_explicit(&g_perf_vm_ns, host_monotonic_ns() - vt0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_perf_vm_calls, 1u, memory_order_relaxed);
}

void I_kernel32_dll_VirtualProtect(CPU *c) {
    if (c->r9) wr32(c->r9, 0x40);
    c->rax = 1;
}

void I_kernel32_dll_VirtualQuery(CPU *c) {
    if (c->r8 < 48 || !c->rdx) { c->rax = 0; return; }
    uint64_t base = c->rcx & ~4095ULL;
    wr64(c->rdx + 0, base);
    wr64(c->rdx + 8, (base >= gimage_base && base < gimage_base + gimage_size) ? gimage_base : base);
    wr32(c->rdx + 16, 0x40);
    wr64(c->rdx + 24, 0x10000);
    wr32(c->rdx + 32, 0x1000); // MEM_COMMIT
    wr32(c->rdx + 36, 0x40);   // PAGE_EXECUTE_READWRITE
    wr32(c->rdx + 40, (base >= gimage_base && base < gimage_base + gimage_size) ? 0x1000000 : 0x20000);
    c->rax = 48;
}

// ---- Critical sections / TLS / Events / Threads ----

void I_kernel32_dll_InitializeCriticalSection(CPU *c) {
    cs_init_va(c->rcx, 0);
}
void I_kernel32_dll_InitializeCriticalSectionAndSpinCount(CPU *c) {
    cs_init_va(c->rcx, (uint32_t)(c->rdx & 0x00ffffffu));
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
    PSGuestCS *m = cs_get_or_create(c->rcx, 0);
    if (!m) return;
    uint32_t tid = cur_tid(c);
    int is_focus = (tid == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed));
    ps_guest_cs_lock(m, c, tid, is_focus, c->fn);
    cs_track_push(c, c->rcx, m);
}
void I_kernel32_dll_LeaveCriticalSection(CPU *c) {
    PSGuestCS *m = cs_track_pop_va(c, c->rcx);
    if (!m) m = cs_get_or_create(c->rcx, 0);
    if (m) ps_guest_cs_unlock(m);
}
void I_kernel32_dll_TryEnterCriticalSection(CPU *c) {
    PSGuestCS *m = cs_get_or_create(c->rcx, 0);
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

static int handle_is_ready_locked(GuestHandle *gh, uint32_t tid) {
    if (!gh) return 1;
    switch (gh->kind) {
    case H_EVENT:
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
        if (!gh->manual_reset) gh->signaled = 0;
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

// Entries live on waiting threads' stacks and are linked only under g_sync_lock.
// A pulse must complete eligible waits before the event is reset.
typedef struct PendingWait {
    struct PendingWait *next;
    const uint64_t *handles;
    uint32_t count, tid, result;
    int all;
    PSCond *ready;
} PendingWait;
static PendingWait *pending_waits;
static PendingWait **wait_tail = &pending_waits;

static int try_wait_locked(PendingWait *w) {
    for (uint32_t i = 0; i < w->count; ++i) {
        GuestHandle *gh = get_handle_locked(w->handles[i]);
        if (!handle_is_ready_locked(gh, w->tid)) {
            if (w->all) return 0;
        } else if (!w->all) {
            handle_acquire_locked(gh, w->tid);
            w->result = i;
            return 1;
        }
    }
    if (!w->all) return 0;
    for (uint32_t i = 0; i < w->count; ++i)
        handle_acquire_locked(get_handle_locked(w->handles[i]), w->tid);
    w->result = 0;
    return 1;
}

// Reserve the signaled resource under the same lock as the wait list. This
// also handles a SetEvent followed immediately by ResetEvent. A wait-all
// consumes nothing until every handle is ready. Walk in arrival order.
static void notify_handle_locked(uint64_t handle) {
    for (PendingWait *w = pending_waits; w; w = w->next) {
        if (w->result != 0x102u) continue;
        for (uint32_t i = 0; i < w->count; ++i) {
            if (w->handles[i] != handle) continue;
            if (try_wait_locked(w)) ps_cond_signal(w->ready);
            break;
        }
    }
}

static uint32_t wait_handles_impl(uint32_t count, const uint64_t *hs, int wait_all, uint32_t timeout_ms,
                                  PSRecompThreadState *ts, uint32_t tid, uint64_t fn) {
    ps_sync_thread_qos(ts);
    if (count == 0 || count > 64) return 0xffffffffu;
    uint64_t deadline = timeout_ms && timeout_ms != 0xffffffffu
        ? host_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL : 0;
    PendingWait w = {.handles=hs, .count=count, .tid=tid, .result=0x102u, .all=wait_all};
    uint64_t wait_t0 = 0;
    ps_mutex_lock(&g_sync_lock);
    if (!try_wait_locked(&w) && timeout_ms) {
        if (tid == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed)) {
            wait_t0 = host_monotonic_ns();
            focus_blocked(wait_t0, fn, WAIT_HANDLES);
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
        *wait_tail = &w;
        wait_tail = &w.next;
        for (;;) {
#ifdef __APPLE__
            if (PSAOTCancelled()) break;
#endif
            uint32_t rem_ms = 0xffffffffu;
            if (deadline) {
                uint64_t now = host_monotonic_ns();
                if (now >= deadline) break;
                rem_ms = (uint32_t)((deadline - now + 999999ULL) / 1000000ULL);
            }
            ps_cond_wait_ms(w.ready, &g_sync_lock, rem_ms);
            if (w.result != 0x102u) break;
        }
        PendingWait **link = &pending_waits;
        while (*link != &w) link = &(*link)->next;
        *link = w.next;
        if (!w.next) wait_tail = link;
        if (own_cv) ps_cond_destroy(&stack_cv);
    }
    ps_mutex_unlock(&g_sync_lock);
    if (wait_t0) {
        focus_resumed(wait_t0);
        atomic_fetch_add_explicit(&g_perf_main_wait_ns, host_monotonic_ns() - wait_t0, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_main_wait_calls, 1u, memory_order_relaxed);
    }
    return w.result;
}

void I_kernel32_dll_CreateEventW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = alloc_handle_locked(H_EVENT);
    GuestHandle *gh = get_handle_locked(h);
    if (gh) { gh->manual_reset = c->rdx != 0; gh->signaled = c->r8 != 0; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}
void I_kernel32_dll_SetEvent(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) {
        gh->signaled = 1;
        notify_handle_locked(c->rcx);
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_ResetEvent(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) { gh->signaled = 0; c->rax = 1; }
    else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_PulseEvent(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) {
        gh->signaled = 1;
        notify_handle_locked(c->rcx);
        gh->signaled = 0;
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_CreateMutexW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = alloc_handle_locked(H_MUTEX);
    GuestHandle *gh = get_handle_locked(h);
    if (gh && c->rdx) {
        gh->mutex_owner = cur_tid(c);
        gh->mutex_count = 1;
    }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}
void I_kernel32_dll_ReleaseMutex(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
    if (gh && gh->kind == H_MUTEX && gh->mutex_count > 0) {
        gh->mutex_count--;
        if (gh->mutex_count == 0) {
            gh->mutex_owner = 0;
            notify_handle_locked(c->rcx);
        }
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_CreateSemaphoreW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = alloc_handle_locked(H_SEMA);
    GuestHandle *gh = get_handle_locked(h);
    if (gh) { gh->sema_count = (int)c->rdx; gh->sema_max = (int)c->r8; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}
void I_kernel32_dll_ReleaseSemaphore(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
    if (gh && gh->kind == H_SEMA) {
        if (c->r8) wr32(c->r8, (uint32_t)gh->sema_count);
        gh->sema_count += (int)c->rdx;
        if (gh->sema_max > 0 && gh->sema_count > gh->sema_max) gh->sema_count = gh->sema_max;
        notify_handle_locked(c->rcx);
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_WaitForSingleObject(CPU *c) {
    ps_exit_if_cancelled(c);
    uint64_t h = c->rcx;
    c->rax = wait_handles_impl(1, &h, 0, (uint32_t)c->rdx, PSRecompThread(c), cur_tid(c), c->fn);
    ps_exit_if_cancelled(c);
}
void I_kernel32_dll_WaitForSingleObjectEx(CPU *c) {
    ps_exit_if_cancelled(c);
    uint64_t h = c->rcx;
    c->rax = wait_handles_impl(1, &h, 0, (uint32_t)c->rdx, PSRecompThread(c), cur_tid(c), c->fn);
    ps_exit_if_cancelled(c);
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
    c->rax = wait_handles_impl(count, hs, wait_all, timeout, PSRecompThread(c), cur_tid(c), c->fn);
    ps_exit_if_cancelled(c);
}
static void complete_io_locked(uint64_t ovl, uint32_t count, uint32_t error);

static void destroy_file_resources(FILE *fp, int fd, PSMutex *fl, uint8_t *ra_buf) {
    if (fp) fclose(fp);
#ifndef _WIN32
    else if (fd >= 0) close(fd);
#else
    (void)fd;
#endif
    free(ra_buf);
    if (fl) {
        ps_mutex_destroy(fl);
        free(fl);
    }
}

static GuestHandle *pin_file_handle(uint64_t handle, FILE **out_fp, int *out_fd,
                                    PSMutex **out_fl, int *out_writable, int *out_overlapped) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(handle);
    if (!gh || gh->kind != H_FILE || (!gh->fp && gh->fd < 0) || gh->close_pending) {
        ps_mutex_unlock(&g_sync_lock);
        return NULL;
    }
    gh->io_active++;
    if (out_fp) *out_fp = gh->fp;
    if (out_fd) *out_fd = gh->fd;
    if (out_fl) *out_fl = gh->file_lock;
    if (out_writable) *out_writable = gh->writable;
    if (out_overlapped) *out_overlapped = gh->overlapped;
    ps_mutex_unlock(&g_sync_lock);
    return gh;
}

static void unpin_file_handle(GuestHandle *gh, uint64_t ovl, uint32_t io_count,
                              uint32_t io_error, uint64_t new_size) {
    FILE *fp_close = NULL;
    int fd_close = -1;
    PSMutex *fl_close = NULL;
    uint8_t *ra_close = NULL;
    ps_mutex_lock(&g_sync_lock);
    if (new_size > gh->size) gh->size = new_size;
    if (ovl) complete_io_locked(ovl, io_count, io_error);
    if (gh->io_active > 0) gh->io_active--;
    if (gh->close_pending && gh->io_active == 0) {
        fp_close = gh->fp;
        fd_close = gh->fd;
        fl_close = gh->file_lock;
        ra_close = gh->ra_buf;
        gh->fp = NULL;
        gh->file_lock = NULL;
        gh->ra_buf = NULL;
        gh->ra_len = 0;
        gh->fd = -1;
        gh->close_pending = 0;
        gh->kind = H_FREE;
    }
    ps_mutex_unlock(&g_sync_lock);
    destroy_file_resources(fp_close, fd_close, fl_close, ra_close);
}

void I_kernel32_dll_CloseHandle(CPU *c) {
    FILE *fp_close = NULL;
    int fd_close = -1;
    PSMutex *fl_close = NULL;
    uint8_t *ra_close = NULL;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
    if (!gh) { ps_mutex_unlock(&g_sync_lock); c->rax = 1; return; }
    if (gh->kind == H_FIND) { ps_mutex_unlock(&g_sync_lock); c->rax=0; return; }
    if (gh->kind == H_FILE) {
        if (gh->io_active > 0) {
            gh->close_pending = 1;
            ps_mutex_unlock(&g_sync_lock);
            c->rax = 1;
            return;
        }
        fp_close = gh->fp;
        fd_close = gh->fd;
        fl_close = gh->file_lock;
        ra_close = gh->ra_buf;
        gh->fp = NULL;
        gh->file_lock = NULL;
        gh->ra_buf = NULL;
        gh->ra_len = 0;
        gh->fd = -1;
    }
    if (gh->kind == H_THREAD && !gh->signaled) {
        // Still running; defer slot reclamation until thread finishes
        gh->thread_closed = 1;
        ps_mutex_unlock(&g_sync_lock);
        c->rax = 1;
        return;
    }
    gh->kind = H_FREE;
    ps_mutex_unlock(&g_sync_lock);
    destroy_file_resources(fp_close, fd_close, fl_close, ra_close);
    c->rax = 1;
}

typedef struct WorkerBoot {
    uint64_t handle;
} WorkerBoot;

static _Atomic unsigned g_active_workers;

static void run_guest_worker(uint64_t handle) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(handle);
    while (gh && gh->thread_suspended) {
#ifdef __APPLE__
        if (PSAOTCancelled()) break;
#endif
        ps_cond_wait_ms(&g_sync_cond, &g_sync_lock, 0xffffffffu);
        gh = get_handle_locked(handle);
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
#ifdef __APPLE__
    ps_apply_win32_priority(prio);
#else
    (void)prio;
#endif
    ts->has_exit_jb = 1;
    uint32_t exit_code = 0;
#ifdef __APPLE__
    if (!PSAOTCancelled()) {
        if (PS_SETJMP(ts->exit_jb) == 0) {
            exit_code = (uint32_t)PSRecompGuestCall(cpu, start, 1, &param);
        } else {
            exit_code = ts->exit_code;
        }
    }
#else
    if (PS_SETJMP(ts->exit_jb) == 0) {
        exit_code = (uint32_t)PSRecompGuestCall(cpu, start, 1, &param);
    } else {
        exit_code = ts->exit_code;
    }
#endif
    ts->has_exit_jb = 0;
    PSRecompClearCurrentCPU();
    PSRecompReleaseHeldCS(ts);

    PSRecompLog("[recomp/thread] tid=%u exited with code %u\n", tid, exit_code);
    PSRecompDestroyCPU(cpu);

    ps_mutex_lock(&g_sync_lock);
    gh = get_handle_locked(handle);
    if (gh) {
        gh->thread_cpu = NULL;
        gh->thread_exit_code = exit_code;
        gh->signaled = 1;
        notify_handle_locked(handle);
        if (gh->thread_closed) gh->kind = H_FREE;
    }
#ifdef __APPLE__
    if (PSAOTCancelled()) {
        for (PendingWait *w = pending_waits; w; w = w->next) {
            ps_cond_signal(w->ready);
        }
        ps_cond_broadcast(&g_sync_cond);
    }
#endif
    ps_mutex_unlock(&g_sync_lock);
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
    if (!child) { *cur_last_error(c)=8; c->rax=0; return; }
    uint32_t tid = cur_tid(child);

    ps_mutex_lock(&g_sync_lock);
    uint64_t h = alloc_handle_locked(H_THREAD);
    GuestHandle *gh = get_handle_locked(h);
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
    memset(gh,0,sizeof *gh);
    ps_mutex_unlock(&g_sync_lock);
    PSRecompDestroyCPU(child);
    *cur_last_error(c)=8;
    c->rax=0;
}
void I_kernel32_dll_ResumeThread(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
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
        GuestHandle *gh = get_handle_locked(c->rcx);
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
        GuestHandle *gh = get_handle_locked(c->rcx);
        if (gh && gh->kind == H_THREAD) prio = gh->thread_priority;
        ps_mutex_unlock(&g_sync_lock);
    }
    c->rax = (uint64_t)(int64_t)prio;
}
void I_kernel32_dll_SetThreadAffinityMask(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_SetThreadIdealProcessor(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_GetExitCodeThread(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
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

// ---- Modules, Command Line, Environment, Console, Locale ----

static uint16_t g_cmdline_w[256];
static uint16_t g_env_w[512];

void I_kernel32_dll_GetCommandLineW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    if (!g_cmdline_w[0]) {
        utf8_to_w16("\"C:\\Game\\DarkSoulsII.exe\"", (uint64_t)(uintptr_t)g_cmdline_w, 256);
    }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = (uint64_t)(uintptr_t)g_cmdline_w;
}

void I_kernel32_dll_GetStartupInfoW(CPU *c) {
    if (!c->rcx) return;
    memset((void *)(uintptr_t)c->rcx, 0, 104);
    wr32(c->rcx, 104);
}

void I_kernel32_dll_GetEnvironmentStringsW(CPU *c) {
    const char *vars[] = { "SteamAppId=335300", "SystemRoot=C:\\Windows", "TEMP=C:\\Temp", "USERPROFILE=C:\\Users\\Player", "APPDATA=C:\\Users\\Player\\AppData\\Roaming", NULL };
    size_t pos = 0;
    for (int i = 0; vars[i]; i++) {
        for (const char *p = vars[i]; *p && pos + 2 < 512; p++) g_env_w[pos++] = (uint16_t)(unsigned char)*p;
        g_env_w[pos++] = 0;
    }
    g_env_w[pos++] = 0;
    c->rax = (uint64_t)(uintptr_t)g_env_w;
}
void I_kernel32_dll_FreeEnvironmentStringsW(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_SetEnvironmentVariableA(CPU *c) { (void)c; c->rax = 1; }

void I_kernel32_dll_GetModuleHandleW(CPU *c) {
    if (!c->rcx) { c->rax = gimage_base; return; }
    char name[256], low[256];
    w16_to_utf8(c->rcx, name, sizeof name);
    cstr_lower(name, low, sizeof low);
    if (strstr(low, "kernel32")) c->rax = 0x7ff900010000ULL;
    else if (strstr(low, "ntdll")) c->rax = 0x7ff900020000ULL;
    else if (strstr(low, "user32")) c->rax = 0x7ff900030000ULL;
    else if (strstr(low, "darksoulsii")) c->rax = gimage_base;
    else c->rax = 0;
}

void I_kernel32_dll_GetModuleHandleExW(CPU *c) {
    uint64_t out = c->r8;
    if (out) wr64(out, gimage_base);
    c->rax = 1;
}

void I_kernel32_dll_LoadLibraryA(CPU *c) {
    char name[256] = {0}, low[256] = {0};
    if (c->rcx) strncpy(name, (const char *)(uintptr_t)c->rcx, sizeof name - 1);
    cstr_lower(name, low, sizeof low);
    PSRecompLog("[recomp] LoadLibraryA(\"%s\")\n", name);
    if (strstr(low, "kernel32")) c->rax = 0x7ff900010000ULL;
    else if (strstr(low, "ntdll")) c->rax = 0x7ff900020000ULL;
    else if (strstr(low, "user32")) c->rax = 0x7ff900030000ULL;
    else if (strstr(low, "d3d11")) c->rax = 0x7ff900040000ULL;
    else if (strstr(low, "dxgi")) c->rax = 0x7ff900050000ULL;
    else if (strstr(low, "xinput")) c->rax = 0x7ff900060000ULL;
    else c->rax = 0;
}

void I_kernel32_dll_LoadLibraryW(CPU *c) {
    char name[256] = {0}, low[256] = {0};
    if (c->rcx) w16_to_utf8(c->rcx, name, sizeof name);
    cstr_lower(name, low, sizeof low);
    PSRecompLog("[recomp] LoadLibraryW(\"%s\")\n", name);
    if (strstr(low, "kernel32")) c->rax = 0x7ff900010000ULL;
    else if (strstr(low, "ntdll")) c->rax = 0x7ff900020000ULL;
    else if (strstr(low, "user32")) c->rax = 0x7ff900030000ULL;
    else if (strstr(low, "d3d11")) c->rax = 0x7ff900040000ULL;
    else if (strstr(low, "dxgi")) c->rax = 0x7ff900050000ULL;
    else if (strstr(low, "xinput")) c->rax = 0x7ff900060000ULL;
    else c->rax = 0;
}

void I_kernel32_dll_FreeLibrary(CPU *c) { (void)c; c->rax = 1; }

void I_kernel32_dll_GetModuleFileNameW(CPU *c) {
    if (!c->rdx || !c->r8) { c->rax = 0; return; }
    c->rax = utf8_to_w16("C:\\Game\\DarkSoulsII.exe", c->rdx, (size_t)c->r8);
}

void I_kernel32_dll_GetModuleFileNameA(CPU *c) {
    const char *p = "C:\\Game\\DarkSoulsII.exe";
    size_t len = strlen(p);
    if (!c->rdx || !c->r8) { c->rax = 0; return; }
    size_t n = len < (size_t)c->r8 - 1 ? len : (size_t)c->r8 - 1;
    memcpy((void *)(uintptr_t)c->rdx, p, n);
    wr8(c->rdx + n, 0);
    c->rax = n;
}

void I_kernel32_dll_GetSystemDirectoryA(CPU *c) {
    const char *p = "C:\\Windows\\System32";
    size_t len = strlen(p);
    if (c->rcx && c->rdx > len) memcpy((void *)(uintptr_t)c->rcx, p, len + 1);
    c->rax = len;
}

void I_kernel32_dll_GetProcAddress(CPU *c) {
    uint64_t hmod = c->rcx;
    uint64_t pname = c->rdx;
    if (pname < 0x10000ULL) { c->rax = 0; return; }
    const char *name = (const char *)(uintptr_t)pname;
    if (hmod == 0x7ff900010000ULL) {
        if (!strcmp(name, "FlsAlloc")) { c->rax = PSRecompHostFn(stub_FlsAlloc, "kernel32!FlsAlloc"); return; }
        if (!strcmp(name, "FlsGetValue")) { c->rax = PSRecompHostFn(stub_FlsGetValue, "kernel32!FlsGetValue"); return; }
        if (!strcmp(name, "FlsSetValue")) { c->rax = PSRecompHostFn(stub_FlsSetValue, "kernel32!FlsSetValue"); return; }
        if (!strcmp(name, "FlsFree")) { c->rax = PSRecompHostFn(stub_FlsFree, "kernel32!FlsFree"); return; }
        if (!strcmp(name, "InitializeCriticalSectionEx")) { c->rax = PSRecompHostFn(stub_InitializeCriticalSectionEx, "kernel32!InitializeCriticalSectionEx"); return; }
        if (!strcmp(name, "GetTickCount64")) { c->rax = PSRecompHostFn(stub_GetTickCount64, "kernel32!GetTickCount64"); return; }
        if (!strcmp(name, "GetLocaleInfoEx")) { c->rax = PSRecompHostFn(stub_GetLocaleInfoEx, "kernel32!GetLocaleInfoEx"); return; }
        if (!strcmp(name, "IsValidLocaleName")) { c->rax = PSRecompHostFn(stub_IsValidLocaleName, "kernel32!IsValidLocaleName"); return; }
        if (!strcmp(name, "GetUserDefaultLocaleName")) { c->rax = PSRecompHostFn(stub_GetUserDefaultLocaleName, "kernel32!GetUserDefaultLocaleName"); return; }
        if (!strcmp(name, "CreateEventExW")) { c->rax = PSRecompHostFn(stub_CreateEventExW, "kernel32!CreateEventExW"); return; }
        if (!strcmp(name, "CreateSemaphoreExW")) { c->rax = PSRecompHostFn(stub_CreateSemaphoreExW, "kernel32!CreateSemaphoreExW"); return; }
    }
    // Check statically imported functions matching name
    for (int i = 0; i < ngimports; i++) {
        const char *bang = strchr(gimports[i].name, '!');
        if (bang && strcmp(bang + 1, name) == 0) {
            c->rax = PSRecompHostFn(gimports[i].fn, gimports[i].name);
            return;
        }
    }
    PSRecompLog("[recomp] GetProcAddress(0x%llx, \"%s\") -> NULL\n", (unsigned long long)hmod, name);
    c->rax = 0;
}

void I_kernel32_dll_GetStdHandle(CPU *c) {
    uint32_t kind = (uint32_t)c->rcx;
    if (kind == (uint32_t)-10) c->rax = 0x10;
    else if (kind == (uint32_t)-11) c->rax = 0x11;
    else if (kind == (uint32_t)-12) c->rax = 0x12;
    else c->rax = ~0ULL;
}
void I_kernel32_dll_GetFileType(CPU *c) {
    if (c->rcx == 0x10 || c->rcx == 0x11 || c->rcx == 0x12) c->rax = 2; // FILE_TYPE_CHAR
    else c->rax = 1; // FILE_TYPE_DISK
}
void I_kernel32_dll_GetConsoleCP(CPU *c) { c->rax = 65001; }
void I_kernel32_dll_GetConsoleMode(CPU *c) { if (c->rdx) wr32(c->rdx, 0); c->rax = 0; }
void I_kernel32_dll_SetConsoleMode(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_GetACP(CPU *c) { c->rax = 1252; }
void I_kernel32_dll_GetOEMCP(CPU *c) { c->rax = 437; }
void I_kernel32_dll_AreFileApisANSI(CPU *c) { c->rax = 1; }
void I_kernel32_dll_IsValidCodePage(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_GetCPInfo(CPU *c) {
    if (c->rdx) {
        memset((void *)(uintptr_t)c->rdx, 0, 20);
        wr32(c->rdx, 1);
        wr8(c->rdx + 4, '?');
    }
    c->rax = 1;
}
void I_kernel32_dll_GetSystemDefaultLCID(CPU *c) { c->rax = 0x0409; }
void I_kernel32_dll_GetUserDefaultLCID(CPU *c) { c->rax = 0x0409; }
void I_kernel32_dll_GetSystemDefaultLangID(CPU *c) { c->rax = 0x0409; }
void I_kernel32_dll_GetUserDefaultLangID(CPU *c) { c->rax = 0x0409; }
void I_kernel32_dll_EnumSystemLocalesW(CPU *c) {
    uint32_t flags = (uint32_t)c->rdx;
    c->rax = 0;
    if (!c->rcx) { *cur_last_error(c) = 87; return; }
    if ((flags & ~7u) || (flags & 3u) == 3u) { *cur_last_error(c) = 1004; return; }
    // The guest exposes one installed locale (en-US) and no alternate sorts.
    // A nested guest call needs its own register frame, sharing the current TEB.
    if (flags != 4u) {
        uint16_t locale[] = {'0','0','0','0','0','4','0','9',0};
        uint64_t arg = (uintptr_t)locale;
        CPU callback = *c;
        PSRecompGuestCall(&callback, c->rcx, 1, &arg);
    }
    c->rax = 1;
}
void I_kernel32_dll_IsValidLocale(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_GetLocaleInfoW(CPU *c) {
    locale_info_common(c, (uint32_t)c->rdx, c->r8, (int)c->r9);
}
void I_kernel32_dll_GetSystemDefaultLocaleName(CPU *c) {
    if (c->rcx && c->rdx >= 6) { utf8_to_w16("en-US", c->rcx, (size_t)c->rdx); c->rax = 6; }
    else c->rax = 0;
}
void I_kernel32_dll_GetStringTypeW(CPU *c) {
    uint64_t src = c->rdx;
    int len = (int)c->r8;
    uint64_t dst = c->r9;
    if (len < 0) { len = 0; while (rd16(src + (size_t)len * 2)) len++; len++; }
    for (int i = 0; i < len; i++) {
        uint16_t ch = rd16(src + (size_t)i * 2);
        uint16_t t = 0;
        if (ch >= 'A' && ch <= 'Z') t |= 0x0001 | 0x0100;
        else if (ch >= 'a' && ch <= 'z') t |= 0x0002 | 0x0100;
        else if (ch >= '0' && ch <= '9') t |= 0x0004 | 0x0080;
        else if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') t |= 0x0008;
        else if (ch < 0x20 || ch == 0x7f) t |= 0x0020;
        else if (ch < 0x80) t |= 0x0010;
        if ((ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f')) t |= 0x0080;
        wr16(dst + (size_t)i * 2, t);
    }
    c->rax = 1;
}
void I_kernel32_dll_LCMapStringW(CPU *c) {
    uint32_t flags = (uint32_t)c->rdx;
    uint64_t src = c->r8;
    int srclen = (int)c->r9;
    uint64_t dst = arg5(c);
    int dstlen = (int)arg6(c);
    if (srclen < 0) { srclen = 0; while (rd16(src + (size_t)srclen * 2)) srclen++; srclen++; }
    if (!dst || !dstlen) { c->rax = (uint64_t)srclen; return; }
    int n = srclen < dstlen ? srclen : dstlen;
    for (int i = 0; i < n; i++) {
        uint16_t ch = rd16(src + (size_t)i * 2);
        if ((flags & 0x0100) && ch >= 'A' && ch <= 'Z') ch += 32;
        else if ((flags & 0x0200) && ch >= 'a' && ch <= 'z') ch -= 32;
        wr16(dst + (size_t)i * 2, ch);
    }
    c->rax = (uint64_t)n;
}
void I_kernel32_dll_MultiByteToWideChar(CPU *c) {
    uint64_t src = c->r8;
    int srclen = (int)c->r9;
    uint64_t dst = arg5(c);
    int dstlen = (int)arg6(c);
    if (!src) { c->rax = 0; return; }
    if (srclen < 0) srclen = (int)strlen((const char *)(uintptr_t)src) + 1;
    if (!dst || !dstlen) { c->rax = (uint64_t)srclen; return; }
    int n = srclen < dstlen ? srclen : dstlen;
    for (int i = 0; i < n; i++) wr16(dst + (size_t)i * 2, (uint16_t)rd8(src + (size_t)i));
    c->rax = (uint64_t)n;
}
void I_kernel32_dll_WideCharToMultiByte(CPU *c) {
    uint64_t src = c->r8;
    int srclen = (int)c->r9;
    uint64_t dst = arg5(c);
    int dstlen = (int)arg6(c);
    if (!src) { c->rax = 0; return; }
    if (srclen < 0) { srclen = 0; while (rd16(src + (size_t)srclen * 2)) srclen++; srclen++; }
    if (!dst || !dstlen) { c->rax = (uint64_t)srclen; return; }
    int n = srclen < dstlen ? srclen : dstlen;
    for (int i = 0; i < n; i++) {
        uint16_t ch = rd16(src + (size_t)i * 2);
        wr8(dst + (size_t)i, ch < 0x80 ? (uint8_t)ch : '?');
    }
    c->rax = (uint64_t)n;
}
void I_kernel32_dll_CompareStringW(CPU *c) {
    uint64_t s1 = c->r8, s2 = arg5(c);
    int l1 = (int)c->r9, l2 = (int)arg6(c);
    if (l1 < 0) { l1 = 0; while (rd16(s1 + (size_t)l1 * 2)) l1++; }
    if (l2 < 0) { l2 = 0; while (rd16(s2 + (size_t)l2 * 2)) l2++; }
    int n = l1 < l2 ? l1 : l2;
    for (int i = 0; i < n; i++) {
        uint16_t a = rd16(s1 + (size_t)i * 2), b = rd16(s2 + (size_t)i * 2);
        if (a != b) { c->rax = a < b ? 1 : 3; return; }
    }
    c->rax = l1 == l2 ? 2 : (l1 < l2 ? 1 : 3);
}
void I_kernel32_dll_lstrcmpW(CPU *c) {
    uint64_t s1 = c->rcx, s2 = c->rdx;
    for (size_t i = 0;; i++) {
        uint16_t a = rd16(s1 + i * 2), b = rd16(s2 + i * 2);
        if (a != b || !a) { c->rax = (uint64_t)(int64_t)((int)a - (int)b); return; }
    }
}
void I_kernel32_dll_MulDiv(CPU *c) {
    int32_t a = (int32_t)c->rcx, b = (int32_t)c->rdx, d = (int32_t)c->r8;
    if (!d) { c->rax = (uint64_t)-1; return; }
    c->rax = (uint64_t)(int64_t)(((int64_t)a * (int64_t)b) / (int64_t)d);
}
void I_kernel32_dll_OutputDebugStringA(CPU *c) {
    if (c->rcx) PSRecompLog("[DebugA] %s", (const char *)(uintptr_t)c->rcx);
}
void I_kernel32_dll_OutputDebugStringW(CPU *c) {
    char buf[512];
    w16_to_utf8(c->rcx, buf, sizeof buf);
    PSRecompLog("[DebugW] %s", buf);
}
void I_kernel32_dll_RaiseException(CPU *c) {
    uint32_t code = (uint32_t)c->rcx;
    if (code == 0x406d1388u) return; // MSVC SetThreadName debugger hint
    PSRecompLog("[recomp] RaiseException(code=0x%x, flags=0x%x) from fn=0x%llx\n",
                code, (unsigned)c->rdx, (unsigned long long)c->fn);
}

void I_kernel32_dll_SetUnhandledExceptionFilter(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_UnhandledExceptionFilter(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_AddVectoredExceptionHandler(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_RemoveVectoredExceptionHandler(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_RtlCaptureContext(CPU *c) { (void)c; }
void I_kernel32_dll_RtlLookupFunctionEntry(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_RtlVirtualUnwind(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_RtlUnwindEx(CPU *c) { (void)c; }
void I_kernel32_dll_ExitProcess(CPU *c) {
    PSRecompLog("[recomp] ExitProcess(%llu) called from fn 0x%llx\n",
                (unsigned long long)c->rcx, (unsigned long long)c->fn);
#ifdef __APPLE__
    PSAOTExit((uint32_t)c->rcx);
    I_kernel32_dll_ExitThread(c);
#else
    exit((int)c->rcx);
#endif
}
void I_kernel32_dll_TerminateProcess(CPU *c) {
    PSRecompLog("[recomp] TerminateProcess(exit=%llu) from fn 0x%llx\n",
                (unsigned long long)c->rdx, (unsigned long long)c->fn);
#ifdef __APPLE__
    PSAOTExit((uint32_t)c->rdx);
    c->rcx=c->rdx;
    I_kernel32_dll_ExitThread(c);
#else
    exit((int)c->rdx);
#endif
}

// ---- File I/O ----

#include "recomp_files.h"

// All file transfers finish inline. Publish the completion before waking a waiter.
static void complete_io_locked(uint64_t ovl, uint32_t count, uint32_t error) {
    wr64(ovl + 8, count);
    wr64(ovl, error ? 0xc0000001u : 0u);
    uint64_t handle = rd64(ovl + 24) & ~1ULL;
    GuestHandle *ev = get_handle_locked(handle);
    if (ev && ev->kind == H_EVENT) {
        ev->signaled = 1;
        notify_handle_locked(handle);
    }
}

static uint64_t record_io(CPU *c, uint64_t start) {
    uint64_t elapsed = host_monotonic_ns() - start;
    atomic_fetch_add_explicit(&g_perf_io_ns, elapsed, memory_order_relaxed);
    if (cur_tid(c) == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed))
        atomic_fetch_add_explicit(&g_perf_main_io_ns, elapsed, memory_order_relaxed);
    return elapsed;
}

void I_kernel32_dll_ReadFile(CPU *c) {
    uint64_t io_t0 = host_monotonic_ns();
    FILE *fp = NULL;
    int fd = -1, writable = 0;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, &fd, &fl, &writable, NULL);
    if (!gh) { c->rax = 0; return; }

    uint64_t ovl = arg5(c);
    size_t req = (uint32_t)c->r8;
    uint8_t *dst = (uint8_t *)(uintptr_t)c->rdx;
    size_t got = 0;
    uint32_t error = 0;
    int archive = gh->archive;

    if (!dst && req) error = 87;
    else if (archive && !ovl) {
        ps_mutex_lock(fl);
        error = read_archive(gh, dst, req, &got);
        ps_mutex_unlock(fl);
    }
#ifndef _WIN32
    else if (ovl && !writable && fd >= 0) {
        // Lock-free kernel pread(): allows parallel streaming reads across all
        // worker threads without ever blocking g_sync_lock (events/waits).
        error = read_at_offset(fd, dst, req, rd64(ovl + 16), &got);
    }
#endif
    else if (req) {
        if (fl) ps_mutex_lock(fl);
        int64_t saved_pos = -1;
        if (ovl) {
            saved_pos = file_seek64(fp, 0, SEEK_CUR);
            uint64_t off = (uint64_t)rd32(ovl + 16) | ((uint64_t)rd32(ovl + 20) << 32);
            file_seek64(fp, (int64_t)off, SEEK_SET);
        }
        got = fread(dst, 1, req, fp);
        if (ovl && saved_pos >= 0) file_seek64(fp, saved_pos, SEEK_SET);
        if (fl) ps_mutex_unlock(fl);
    }

#ifdef _WIN32
    static _Atomic uint64_t total_reads = 0, total_bytes = 0;
    uint64_t rnum = atomic_fetch_add(&total_reads, 1) + 1;
    uint64_t btot = atomic_fetch_add(&total_bytes, got) + got;
    if ((rnum % 250) == 0) {
        PSRecompLog("[recomp/io] %llu reads, %.1f MB total (last=%s)\n",
                    (unsigned long long)rnum, (double)btot / (1024.0 * 1024.0), gh->path);
    }
#endif
    if (c->r9) wr32(c->r9, (uint32_t)got);
    unpin_file_handle(gh, ovl, (uint32_t)got, error, 0);
    uint64_t elapsed = record_io(c, io_t0);
    atomic_fetch_add_explicit(&g_perf_io_reads, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_perf_read_bytes, got, memory_order_relaxed);
    if (archive) {
        atomic_fetch_add_explicit(&g_perf_archive_bytes, got, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_archive_ns, elapsed, memory_order_relaxed);
    }
    c->rax = !error;
    if (error) *cur_last_error(c) = error;
}

void I_kernel32_dll_WriteFile(CPU *c) {
    uint64_t io_t0 = host_monotonic_ns();
    uint32_t length = (uint32_t)c->r8;
    if (c->rcx == 0x11 || c->rcx == 0x12) {
        size_t put = fwrite((const void *)(uintptr_t)c->rdx, 1, length, stderr);
        if (c->r9) wr32(c->r9, (uint32_t)put);
        c->rax = put == length;
        return;
    }
    uint64_t ovl = arg5(c);
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    int writable = 0, overlapped = 0;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, &writable, &overlapped);
    if (!gh) {
        if (c->r9) wr32(c->r9, 0);
        *cur_last_error(c) = 6;
        c->rax = 0;
        return;
    }

    uint32_t error = 0, put = 0;
    uint64_t new_size = 0;
    int64_t saved = -1;
    if (!writable) error = 5;
    else if ((!c->rdx && length) || (overlapped && !ovl)) error = 87;
    else {
        if (fl) ps_mutex_lock(fl);
        if (ovl) {
            uint64_t offset = rd64(ovl + 16);
            if (overlapped) {
                saved = file_seek64(fp, 0, SEEK_CUR);
                if (saved < 0) error = guest_fs_error();
            }
            if (!error && offset != UINT64_MAX && offset > INT64_MAX) error = 87;
            if (!error && (offset == UINT64_MAX ? file_seek64(fp, 0, SEEK_END)
                           : file_seek64(fp, (int64_t)offset, SEEK_SET)) < 0)
                error = guest_fs_error();
        }
        if (!error && length) {
            put = (uint32_t)fwrite((const void *)(uintptr_t)c->rdx, 1, length, fp);
            if (put != length) error = guest_fs_error();
            int64_t end = file_seek64(fp, 0, SEEK_CUR);
            if (end < 0 && !error) error = guest_fs_error();
            if (end > 0) new_size = (uint64_t)end;
        }
        if (saved >= 0 && file_seek64(fp, saved, SEEK_SET) < 0 && !error)
            error = guest_fs_error();
        if (fl) ps_mutex_unlock(fl);
    }
    if (c->r9) wr32(c->r9, put);
    unpin_file_handle(gh, (ovl && writable) ? ovl : 0, put, error, new_size);
    record_io(c, io_t0);
    atomic_fetch_add_explicit(&g_perf_io_writes, 1u, memory_order_relaxed);
    c->rax = !error;
    if (error) *cur_last_error(c) = error;
}

void I_kernel32_dll_FlushFileBuffers(CPU *c) {
    uint64_t io_t0 = host_monotonic_ns();
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, NULL, NULL);
    if (!gh) { c->rax = 0; return; }
    if (fl) ps_mutex_lock(fl);
    int ok = (fflush(fp) == 0);
    if (fl) ps_mutex_unlock(fl);
    unpin_file_handle(gh, 0, 0, 0, 0);
    record_io(c, io_t0);
    atomic_fetch_add_explicit(&g_perf_io_writes, 1u, memory_order_relaxed);
    c->rax = ok;
}

void I_kernel32_dll_SetFilePointer(CPU *c) {
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, NULL, NULL);
    if (!gh) { c->rax = 0xffffffffULL; return; }
    int32_t lo = (int32_t)c->rdx;
    int64_t dist = lo;
    if (c->r8) {
        int32_t hi = (int32_t)rd32(c->r8);
        dist = (int64_t)(((uint64_t)(uint32_t)hi << 32) | (uint32_t)lo);
    }
    int whence = (c->r9 == 1) ? SEEK_CUR : (c->r9 == 2 ? SEEK_END : SEEK_SET);
    if (fl) ps_mutex_lock(fl);
    int64_t pos = seek_guest_file(gh, dist, whence);
    if (fl) ps_mutex_unlock(fl);
    unpin_file_handle(gh, 0, 0, 0, 0);
    if (pos < 0) { c->rax = 0xffffffffULL; return; }
    if (c->r8) wr32(c->r8, (uint32_t)((uint64_t)pos >> 32));
    c->rax = (uint32_t)pos;
}

void I_kernel32_dll_SetFilePointerEx(CPU *c) {
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, NULL, NULL);
    if (!gh) { c->rax = 0; return; }
    int64_t dist = (int64_t)c->rdx;
    int whence = (c->r9 == 1) ? SEEK_CUR : (c->r9 == 2 ? SEEK_END : SEEK_SET);
    if (fl) ps_mutex_lock(fl);
    int64_t pos = seek_guest_file(gh, dist, whence);
    if (fl) ps_mutex_unlock(fl);
    unpin_file_handle(gh, 0, 0, 0, 0);
    if (pos < 0) { c->rax = 0; return; }
    if (c->r8) wr64(c->r8, (uint64_t)pos);
    c->rax = 1;
}

void I_kernel32_dll_GetFileAttributesW(CPU *c) {
    char wpath[1024], hpath[1024];
    w16_to_utf8(c->rcx, wpath, sizeof wpath);
    resolve_guest_path(wpath, hpath, sizeof hpath);
    struct stat st;
    if (stat(hpath, &st) != 0) { *cur_last_error(c) = 2; c->rax = 0xffffffffULL; return; }
    c->rax = (st.st_mode & S_IFDIR) ? 0x10 : 0x80;
    if (!(st.st_mode&0200)) c->rax=1;
}

void I_kernel32_dll_GetFileAttributesExW(CPU *c) {
    char wpath[1024], hpath[1024];
    w16_to_utf8(c->rcx, wpath, sizeof wpath);
    resolve_guest_path(wpath, hpath, sizeof hpath);
    struct stat st;
    if (stat(hpath, &st) != 0 || !c->r8) { *cur_last_error(c) = 2; c->rax = 0; return; }
    memset((void *)(uintptr_t)c->r8, 0, 36);
    wr32(c->r8,(st.st_mode&S_IFDIR)?16:((st.st_mode&0200)?128:1));
    wr64(c->r8+4,FILETIME_EPOCH+(uint64_t)st.st_ctime*10000000ULL);
    wr64(c->r8+12,FILETIME_EPOCH+(uint64_t)st.st_atime*10000000ULL);
    wr64(c->r8+20,FILETIME_EPOCH+(uint64_t)st.st_mtime*10000000ULL);
    wr32(c->r8 + 28, (uint32_t)((uint64_t)st.st_size >> 32));
    wr32(c->r8 + 32, (uint32_t)st.st_size);
    c->rax = 1;
}

void I_kernel32_dll_GetFileInformationByHandle(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = get_handle_locked(c->rcx);
    if (!gh || (gh->kind != H_FILE && gh->kind != H_DIRECTORY) || !c->rdx) {
        ps_mutex_unlock(&g_sync_lock);
        *cur_last_error(c) = c->rdx ? 6 : 87;
        c->rax = 0;
        return;
    }
    memset((void *)(uintptr_t)c->rdx, 0, 52);
    wr32(c->rdx, gh->kind == H_DIRECTORY ? 0x10 : 0x80);
    wr32(c->rdx + 32, (uint32_t)(gh->size >> 32));
    wr32(c->rdx + 36, (uint32_t)gh->size);
    wr32(c->rdx + 40, 1);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = 1;
}

void I_kernel32_dll_GetFullPathNameW(CPU *c) {
    char wpath[1024];
    w16_to_utf8(c->rcx, wpath, sizeof wpath);
    c->rax = utf8_to_w16(wpath, c->r8, (size_t)c->rdx);
}
void I_kernel32_dll_GetTempPathW(CPU *c) { c->rax = utf8_to_w16("C:\\Temp\\", c->rdx, (size_t)c->rcx); }
void I_kernel32_dll_GetTempFileNameW(CPU *c) {
    static uint32_t next_id;
    uint16_t name[260];
    uint32_t unique = (uint32_t)c->r8;
    size_t n = 0;
    c->rax = 0;
    if (!c->rcx || !c->rdx || !c->r9) { *cur_last_error(c)=87; return; }
    while (n < 247 && (name[n] = rd16(c->rcx + n*2))) ++n;
    if (!n || n >= 247) { *cur_last_error(c)=n ? 206 : 3; return; }
    if (name[n-1] != '\\' && name[n-1] != '/') name[n++] = '\\';
    for (unsigned i=0; i<3; ++i) {
        uint16_t ch = rd16(c->rdx + i*2);
        if (!ch) break;
        if (ch=='/' || ch=='\\' || ch==':') { *cur_last_error(c)=123; return; }
        name[n++] = ch;
    }
    // A caller-supplied ID only formats a name. Otherwise reserve it exclusively.
    for (unsigned tries=0; tries<65535; ++tries) {
        uint32_t id = unique;
        if (!id) {
            ps_mutex_lock(&g_sync_lock);
            next_id = next_id % 65535 + 1;
            id = next_id;
            ps_mutex_unlock(&g_sync_lock);
        }
        char suffix[9], path[1024];
        snprintf(suffix,sizeof suffix,"%04X.tmp",id & 0xffffu);
        for (size_t j=0; j<sizeof suffix; ++j) name[n+j]=(uint16_t)suffix[j];
        if (!writable_path((uintptr_t)name,path)) { *cur_last_error(c)=5; return; }
        if (!unique) {
            FILE *fp=fopen(path,"wbx");
            if (!fp) {
                if (errno==EEXIST) continue;
                *cur_last_error(c)=guest_fs_error();
                return;
            }
            if (fclose(fp)) { *cur_last_error(c)=guest_fs_error(); return; }
        }
        memcpy((void *)(uintptr_t)c->r9,name,(n+sizeof suffix)*sizeof *name);
        c->rax=id;
        return;
    }
    *cur_last_error(c)=80;
}
void I_kernel32_dll_GetDriveTypeW(CPU *c) { (void)c; c->rax = 3; } // DRIVE_FIXED
static int guest_disk_space(uint64_t *available,uint64_t *total,uint64_t *free_bytes) {
#ifdef _WIN32
    ULARGE_INTEGER a,t,f;
    if (!GetDiskFreeSpaceExA(save_root,&a,&t,&f)) return 0;
    *available=a.QuadPart; *total=t.QuadPart; *free_bytes=f.QuadPart;
#else
    struct statvfs v;
    if (statvfs(save_root,&v)) return 0;
    uint64_t unit=v.f_frsize?v.f_frsize:v.f_bsize;
    *available=unit*v.f_bavail; *total=unit*v.f_blocks; *free_bytes=unit*v.f_bfree;
#endif
    return 1;
}
void I_kernel32_dll_GetDiskFreeSpaceExW(CPU *c) {
    uint64_t available,total,unused;
    c->rax=guest_disk_space(&available,&total,&unused);
    if (!c->rax) { *cur_last_error(c)=3; return; }
    if (c->rdx) wr64(c->rdx,available);
    if (c->r8) wr64(c->r8,total);
    if (c->r9) wr64(c->r9,unused);
}
void I_kernel32_dll_GetDiskFreeSpaceW(CPU *c) {
    uint64_t available,total,unused;
    c->rax=guest_disk_space(&available,&total,&unused);
    if (!c->rax) { *cur_last_error(c)=3; return; }
    if (c->rdx) wr32(c->rdx,8);
    if (c->r8) wr32(c->r8,512);
    if (c->r9) wr32(c->r9,available/4096>UINT32_MAX?UINT32_MAX:(uint32_t)(available/4096));
    if (arg5(c)) wr32(arg5(c),total/4096>UINT32_MAX?UINT32_MAX:(uint32_t)(total/4096));
}
void I_kernel32_dll_GetOverlappedResult(CPU *c) {
    // All guest file I/O completes inline. OVERLAPPED.InternalHigh holds the transfer count.
    c->rax=0;
    if (!c->rdx || !c->r8) { *cur_last_error(c)=87; return; }
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *h=get_handle_locked(c->rcx);
    if (!h || h->kind!=H_FILE) *cur_last_error(c)=6;
    else if (rd64(c->rdx)) *cur_last_error(c)=rd64(c->rdx)==259?996:1117;
    else { wr32(c->r8,(uint32_t)rd64(c->rdx+8)); c->rax=1; }
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_SetHandleInformation(CPU *c) { (void)c; c->rax = 1; }

// ---------------- USER32.DLL ----------------

static const uint64_t MAIN_HWND = 0x00010001ULL;
static const uint64_t DESKTOP_HWND = 0x00010000ULL;
// Store both coordinates in one word so input and render threads agree.
static uint64_t g_cursor_pos;
static void center_cursor(void) {
    g_cursor_pos = ((uint64_t)(g_d3d_rt_ptr->display_height / 2) << 32) | (g_d3d_rt_ptr->display_width / 2);
}

void I_user32_dll_RegisterClassExW(CPU *c) {
    uint64_t wndproc = c->rcx ? rd64(c->rcx + 8) : 0;
    PSRecompLog("[recomp/user32] RegisterClassExW(wndproc=0x%llx)\n", (unsigned long long)wndproc);
    c->rax = 0xc001;
}
void I_user32_dll_CreateWindowExW(CPU *c) {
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
        wr32(c->rdx+8, g_d3d_rt_ptr->display_width); wr32(c->rdx+12, g_d3d_rt_ptr->display_height);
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
    if (idx == 0 || idx == 16 || idx == 78) c->rax = g_d3d_rt_ptr->display_width;
    else if (idx == 1 || idx == 17 || idx == 79) c->rax = g_d3d_rt_ptr->display_height;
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
    int32_t w = (int32_t)g_d3d_rt_ptr->display_width, h = (int32_t)g_d3d_rt_ptr->display_height;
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
void I_ole32_dll_CoTaskMemAlloc(CPU *c) { c->rax = heap_alloc_impl((size_t)c->rcx, 1); }
void I_ole32_dll_CoTaskMemFree(CPU *c) { heap_free_impl(c->rcx); }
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
    uint64_t arr = heap_alloc_impl(16 + 128, 1);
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
    uint64_t h = alloc_handle_locked(H_EVENT);
    GuestHandle *gh = get_handle_locked(h);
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
        GuestHandle *h=get_handle_locked(rd64(c->rdx+i*8));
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

static void init_dinput8(void) {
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

// ---------------- STEAM_API64.DLL ----------------

enum {
    ST_USER = 0, ST_APPS, ST_UTILS, ST_FRIENDS, ST_STATS, ST_MATCH, ST_NET, ST_CLIENT, ST_COUNT
};
static uint64_t g_steam_vtbls[ST_COUNT][64];
static uint64_t g_steam_objs[ST_COUNT];
static const char g_steam_lang[] = "english";
static const char g_steam_country[] = "US";
static const char g_steam_name[] = "Player";

static void steam_ret0(CPU *c) { c->rax = 0; }
static void steam_session_ready(CPU *c) {
    const PSRecompSteamInfo *s=PSRecompSteam();
    c->rax=s && s->steam_id && s->app_id==335300;
#ifdef __APPLE__
    if (!s || s->ticket_len<50 || s->ticket_len>sizeof s->ticket) c->rax=0;
#endif
}
static void steam_subscribed_app(CPU *c) {
    steam_session_ready(c);
    if ((uint32_t)c->rdx!=335300) c->rax=0;
}
static void steam_user_get_id(CPU *c) {
    const PSRecompSteamInfo *s = PSRecompSteam();
    uint64_t id = s ? s->steam_id : 0;
    // MSVC x64 returns 8-byte CSteamID struct by value in RAX (or via hidden RDX ptr if >8B; CSteamID is 8B)
    // Wait: CSteamID is a non-trivial C++ struct (has constructors), so MSVC passes hidden out-ptr in RDX!
    if (c->rdx >= 0x10000ULL) { wr64(c->rdx, id); c->rax = c->rdx; }
    else c->rax = id;
}
static void steam_utils_get_appid(CPU *c) {
    const PSRecompSteamInfo *s = PSRecompSteam();
    c->rax = s ? s->app_id : 0;
}
static void steam_utils_get_country(CPU *c) { c->rax = (uint64_t)(uintptr_t)g_steam_country; }
static void steam_apps_get_lang(CPU *c) { c->rax = (uint64_t)(uintptr_t)g_steam_lang; }
static void steam_friends_get_name(CPU *c) { c->rax = (uint64_t)(uintptr_t)g_steam_name; }

// ---- Steamworks CCallback registry & GamepadTextInput (Callback ID 714) ----

enum { PS_STEAM_MAX_CBS = 64, PS_STEAM_CB_GAMEPAD_TEXT = 714 };
typedef struct {
    uint64_t obj;
    int32_t id;
} SteamCBEntry;

static SteamCBEntry g_steam_cbs[PS_STEAM_MAX_CBS];
static PSRecompKeyboardFn g_kb_handler = NULL;
static char g_kb_text[256];
static int g_kb_submitted = 0;
static _Atomic int g_kb_pending = 0;

void PSRecompSetKeyboardHandler(PSRecompKeyboardFn fn) {
    ps_mutex_lock(&g_sync_lock);
    g_kb_handler = fn;
    atomic_store_explicit(&g_kb_pending, 0, memory_order_release);
    ps_mutex_unlock(&g_sync_lock);
}

void PSRecompSubmitKeyboard(int submitted, const char *utf8_text) {
    ps_mutex_lock(&g_sync_lock);
    g_kb_submitted = submitted ? 1 : 0;
    if (submitted && utf8_text) {
        snprintf(g_kb_text, sizeof g_kb_text, "%s", utf8_text);
    } else if (!submitted) {
        g_kb_text[0] = '\0';
    }
    atomic_store_explicit(&g_kb_pending, 1, memory_order_release);
    ps_mutex_unlock(&g_sync_lock);
}

static void steam_utils_in_big_picture(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    int avail = g_kb_handler != NULL;
    ps_mutex_unlock(&g_sync_lock);
    c->rax = avail ? 1 : 0;
}

static void steam_utils_show_gamepad_text(CPU *c) {
    int is_password = ((uint32_t)c->rdx) == 1u;
    const char *desc = c->r9 ? (const char *)(uintptr_t)c->r9 : "";
    uint32_t max_chars = (uint32_t)arg5(c);
    uint64_t existing_va = arg6(c);
    const char *existing = existing_va ? (const char *)(uintptr_t)existing_va : "";
    if (!max_chars || max_chars > 128) max_chars = 32;

    char desc_copy[128], exist_copy[128];
    snprintf(desc_copy, sizeof desc_copy, "%s", desc);
    snprintf(exist_copy, sizeof exist_copy, "%s", existing);

    ps_mutex_lock(&g_sync_lock);
    PSRecompKeyboardFn fn = g_kb_handler;
    if (!fn) {
        ps_mutex_unlock(&g_sync_lock);
        c->rax = 0;
        return;
    }
    atomic_store_explicit(&g_kb_pending, 0, memory_order_release);
    ps_mutex_unlock(&g_sync_lock);

    fn(desc_copy, exist_copy, max_chars, is_password);
    c->rax = 1;
}

static void steam_utils_get_text_len(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint32_t len = (uint32_t)strlen(g_kb_text);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = len;
}

static void steam_utils_get_text_input(CPU *c) {
    uint64_t dst_va = c->rdx;
    uint32_t cap = (uint32_t)c->r8;
    if (!dst_va || cap == 0) {
        c->rax = 0;
        return;
    }
    ps_mutex_lock(&g_sync_lock);
    size_t len = strlen(g_kb_text);
    if (len >= cap) len = cap - 1;
    memcpy((void *)(uintptr_t)dst_va, g_kb_text, len);
    wr8(dst_va + len, 0);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = 1;
}

static void init_steam_ifaces(void) {
    uint64_t fn0 = PSRecompHostFn(steam_ret0, "steam!ret0");
    uint64_t fn1 = PSRecompHostFn(steam_session_ready, "steam!session");
    for (int i = 0; i < ST_COUNT; i++) {
        for (int s = 0; s < 64; s++) g_steam_vtbls[i][s] = fn0;
        g_steam_objs[i] = (uint64_t)(uintptr_t)g_steam_vtbls[i];
    }
    // ISteamUser: slot 1 = BLoggedOn, slot 2 = GetSteamID
    g_steam_vtbls[ST_USER][1] = fn1;
    g_steam_vtbls[ST_USER][2] = PSRecompHostFn(steam_user_get_id, "ISteamUser::GetSteamID");
    // ISteamApps006: 0=BIsSubscribed, 4=GetCurrentGameLanguage, 5=GetAvailableGameLanguages, 6=BIsSubscribedApp, 7=BIsDlcInstalled
    g_steam_vtbls[ST_APPS][0] = fn1;
    g_steam_vtbls[ST_APPS][4] = PSRecompHostFn(steam_apps_get_lang, "ISteamApps::GetCurrentGameLanguage");
    g_steam_vtbls[ST_APPS][5] = PSRecompHostFn(steam_apps_get_lang, "ISteamApps::GetAvailableGameLanguages");
    g_steam_vtbls[ST_APPS][6] = PSRecompHostFn(steam_subscribed_app, "ISteamApps::BIsSubscribedApp");
    g_steam_vtbls[ST_APPS][7] = fn0; // No individual DLC licenses in this session.
    // ISteamUtils: slot 2 = GetIPCountry, slot 9 = GetAppID, 17/20/21/22 = GamepadTextInput
    g_steam_vtbls[ST_UTILS][2]  = PSRecompHostFn(steam_utils_get_country, "ISteamUtils::GetIPCountry");
    g_steam_vtbls[ST_UTILS][9]  = PSRecompHostFn(steam_utils_get_appid, "ISteamUtils::GetAppID");
    g_steam_vtbls[ST_UTILS][17] = PSRecompHostFn(steam_utils_in_big_picture, "ISteamUtils::IsSteamInBigPictureMode");
    g_steam_vtbls[ST_UTILS][20] = PSRecompHostFn(steam_utils_show_gamepad_text, "ISteamUtils::ShowGamepadTextInput");
    g_steam_vtbls[ST_UTILS][21] = PSRecompHostFn(steam_utils_get_text_len, "ISteamUtils::GetEnteredGamepadTextLength");
    g_steam_vtbls[ST_UTILS][22] = PSRecompHostFn(steam_utils_get_text_input, "ISteamUtils::GetEnteredGamepadTextInput");
    // ISteamFriends: slot 0 = GetPersonaName
    g_steam_vtbls[ST_FRIENDS][0] = PSRecompHostFn(steam_friends_get_name, "ISteamFriends::GetPersonaName");
}

void I_steam_api64_dll_SteamAPI_RestartAppIfNecessary(CPU *c) {
    PSRecompLog("[recomp/steam] SteamAPI_RestartAppIfNecessary(%u) -> 0\n", (uint32_t)c->rcx);
    c->rax = 0;
}
void I_steam_api64_dll_SteamAPI_Init(CPU *c) {
    steam_session_ready(c);
    PSRecompLog("[recomp/steam] SteamAPI_Init() -> %u\n",(unsigned)c->rax);
}
void I_steam_api64_dll_SteamAPI_Shutdown(CPU *c) { (void)c; }

void I_steam_api64_dll_SteamAPI_RegisterCallback(CPU *c) {
    uint64_t obj = c->rcx;
    int32_t id = (int32_t)c->rdx;
    if (!obj) return;
    ps_mutex_lock(&g_sync_lock);
    int free_idx = -1;
    for (int i = 0; i < PS_STEAM_MAX_CBS; ++i) {
        if (g_steam_cbs[i].obj == obj) { free_idx = i; break; }
        if (!g_steam_cbs[i].obj && free_idx < 0) free_idx = i;
    }
    if (free_idx >= 0) {
        g_steam_cbs[free_idx].obj = obj;
        g_steam_cbs[free_idx].id = id;
        wr8(obj + 0x08, (uint8_t)(rd8(obj + 0x08) | 0x01u));
        wr32(obj + 0x0C, (uint32_t)id);
    }
    ps_mutex_unlock(&g_sync_lock);
}

void I_steam_api64_dll_SteamAPI_UnregisterCallback(CPU *c) {
    uint64_t obj = c->rcx;
    if (!obj) return;
    ps_mutex_lock(&g_sync_lock);
    for (int i = 0; i < PS_STEAM_MAX_CBS; ++i) {
        if (g_steam_cbs[i].obj == obj) {
            g_steam_cbs[i].obj = 0;
            g_steam_cbs[i].id = 0;
            break;
        }
    }
    wr8(obj + 0x08, (uint8_t)(rd8(obj + 0x08) & ~0x01u));
    ps_mutex_unlock(&g_sync_lock);
}

void I_steam_api64_dll_SteamAPI_RunCallbacks(CPU *c) {
    if (__builtin_expect(!atomic_load_explicit(&g_kb_pending, memory_order_acquire), 1)) return;
    uint64_t targets[PS_STEAM_MAX_CBS];
    int ntargets = 0;
    uint8_t payload[8] = {0};

    ps_mutex_lock(&g_sync_lock);
    if (atomic_load_explicit(&g_kb_pending, memory_order_relaxed)) {
        atomic_store_explicit(&g_kb_pending, 0, memory_order_relaxed);
        payload[0] = g_kb_submitted ? 1u : 0u;
        uint32_t tlen = g_kb_submitted ? (uint32_t)strlen(g_kb_text) : 0u;
        memcpy(payload + 4, &tlen, 4);
        for (int i = 0; i < PS_STEAM_MAX_CBS; ++i) {
            if (g_steam_cbs[i].obj && g_steam_cbs[i].id == PS_STEAM_CB_GAMEPAD_TEXT) {
                targets[ntargets++] = g_steam_cbs[i].obj;
            }
        }
    }
    ps_mutex_unlock(&g_sync_lock);

    for (int i = 0; i < ntargets; ++i) {
        uint64_t obj = targets[i];
        uint64_t vtbl = rd64(obj);
        uint64_t run_fn = vtbl ? rd64(vtbl) : 0;
        if (!run_fn) continue;
        CPU nested = *c;
        uint64_t args[2] = { obj, (uint64_t)(uintptr_t)payload };
        PSRecompGuestCall(&nested, run_fn, 2, args);
    }
}
void I_steam_api64_dll_SteamAPI_RegisterCallResult(CPU *c) { (void)c; }
void I_steam_api64_dll_SteamAPI_UnregisterCallResult(CPU *c) { (void)c; }
void I_steam_api64_dll_SteamUser(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_USER]; }
void I_steam_api64_dll_SteamApps(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_APPS]; }
void I_steam_api64_dll_SteamUtils(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_UTILS]; }
void I_steam_api64_dll_SteamFriends(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_FRIENDS]; }
void I_steam_api64_dll_SteamUserStats(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_STATS]; }
void I_steam_api64_dll_SteamMatchmaking(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_MATCH]; }
void I_steam_api64_dll_SteamNetworking(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_NET]; }
void I_steam_api64_dll_SteamClient(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_CLIENT]; }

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

// ---------------- Init & Session Reset ----------------

int PSRecompActiveWorkers(void) {
    return (int)atomic_load(&g_active_workers);
}

int PSRecompStopWorkers(unsigned timeout_ms) {
    if (!g_win32_locks_inited) return 1;
    uint64_t deadline = host_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        if (atomic_load(&g_active_workers) == 0) return 1;
        ps_mutex_lock(&g_sync_lock);
        for (PendingWait *w = pending_waits; w; w = w->next) {
            ps_cond_signal(w->ready);
        }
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

void PSRecompWin32Reset(void) {
    PSRecompSetGamepad(NULL);
    // Only safe when zero guest worker threads remain.
    if (atomic_load(&g_active_workers) != 0) return;

    // 1. Free all tracked guest HeapAlloc blocks.
    heap_lock();
    HeapHdr *h = g_heap_head;
    g_heap_head = NULL;
    heap_unlock();
    while (h) {
        HeapHdr *next = h->next;
        h->magic = 0;
        free(h);
        h = next;
    }

    // 2. Release all VirtualAlloc mappings.
#ifndef _WIN32
    pthread_mutex_lock(&vmLock);
    VMBlock *b = vmBlocks;
    vmBlocks = NULL;
    pthread_mutex_unlock(&vmLock);
    while (b) {
        VMBlock *next = b->next;
        munmap((void *)b->start, b->length);
        free(b);
        b = next;
    }
#endif

    // 3. Close any open guest handles and clear handle table.
    if (g_win32_locks_inited) {
        ps_mutex_lock(&g_sync_lock);
        for (int i = 1; i < MAX_HANDLES; ++i) {
            if (g_handles[i].kind == H_FILE) {
                destroy_file_resources(g_handles[i].fp, g_handles[i].fd, g_handles[i].file_lock, g_handles[i].ra_buf);
            }
        }
        memset(g_handles, 0, sizeof g_handles);
        pending_waits = NULL;
        wait_tail = &pending_waits;
        ps_mutex_unlock(&g_sync_lock);

        // 4. Destroy guest critical section mutexes.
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
        memset(g_fls_cb, 0, sizeof g_fls_cb);
        ps_fast_unlock(&g_tls_lock);
    }

    // 5. Clear Steam callback/keyboard/perf/D3D bridge pointers.
    memset(g_steam_cbs, 0, sizeof g_steam_cbs);
    atomic_store_explicit(&g_kb_pending, 0, memory_order_release);
    g_kb_submitted = 0;
    g_kb_text[0] = '\0';
    atomic_store(&g_perf_main_wait_ns, 0);
    atomic_store(&g_perf_main_wait_calls, 0);
    atomic_store(&g_perf_main_cs_ns, 0);
    atomic_store(&g_perf_main_cs_contended, 0);
    atomic_store(&g_perf_io_ns, 0);
    atomic_store(&g_perf_io_reads, 0);
    atomic_store(&g_perf_io_writes, 0);
    atomic_store(&g_perf_read_bytes, 0);
    atomic_store(&g_perf_archive_bytes, 0);
    atomic_store(&g_perf_archive_ns, 0);
    atomic_store(&g_perf_archive_hints, 0);
    atomic_store(&g_perf_main_d3d_wait_ns, 0);
    atomic_store(&g_perf_main_io_ns, 0);
    atomic_store(&g_perf_focus_tid, 0);
    atomic_store(&g_perf_vm_ns, 0);
    atomic_store(&g_perf_vm_calls, 0);
    atomic_store(&focus_wait_start, 0);
    atomic_store(&focus_wait_fn, 0);
    atomic_store(&focus_wait_kind, 0);
    // d3d_map_com_tables allocates these outside the guest heap on each launch.
    g_d3d_com_mapped = 0;
    memset(&g_d3d_bridge, 0, sizeof g_d3d_bridge);
    free(g_d3d_obj_mem);
    free(g_d3d_vtbl_mem);
    g_d3d_obj_mem = NULL;
    g_d3d_vtbl_mem = NULL;
    g_d3d_rt_ptr = NULL;
}

void PSRecompWin32Init(void) {
    atomic_store(&uiCenter,0);
    atomic_store(&uiLeft,0);
    atomic_store(&uiRight,0);
    atomic_store(&uiBleed,0);
    if (!g_win32_locks_inited) {
        ps_mutex_init(&g_sync_lock);
        ps_cond_init(&g_sync_cond);
        ps_mutex_init(&g_sleep_lock);
        ps_cond_init(&g_sleep_cond);
        ps_fast_init(&g_cs_lock);
        ps_fast_init(&g_tls_lock);
        ps_fast_init(&g_d3d_lock);
        g_win32_locks_inited = 1;
    }
    init_dinput8();
    init_steam_ifaces();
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
    if (g_d3d_rt_ptr) center_cursor();
    PSGuestMemOps mem = { NULL, d3d_read_mem, d3d_write_mem };
    PSD3D11ComInit(&g_d3d_bridge, g_d3d_rt_ptr, &mem);
    g_d3d_bridge.clock_ns = host_monotonic_ns;
    g_d3d_bridge.direct_host_mem = 1;
    d3d_map_com_tables();
    PSRecompUnknownCall = unknown_call_dispatch;
}
