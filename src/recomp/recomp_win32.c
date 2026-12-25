// Core Win32 kernel32 shims (handles, sync, critical sections, threads, heap, VM, locale).
#include "recomp_internal.h"

PSMutex g_sync_lock;
PSCond  g_sync_cond;
static PSMutex g_sleep_lock;
static PSCond  g_sleep_cond;
static PSFastLock g_cs_lock;
static PSFastLock g_tls_lock;
PSFastLock g_d3d_lock;
static int g_win32_locks_inited;

_Atomic uint32_t g_perf_focus_tid = 1001u;
static _Atomic uint64_t g_perf_main_wait_ns, g_perf_main_wait_calls;
static _Atomic uint64_t g_perf_main_cs_ns, g_perf_main_cs_contended;
_Atomic uint64_t g_perf_io_ns, g_perf_io_reads, g_perf_io_writes;
_Atomic uint64_t g_perf_read_bytes, g_perf_archive_bytes, g_perf_archive_ns;
_Atomic uint64_t g_perf_archive_hints, g_perf_main_d3d_wait_ns, g_perf_main_io_ns;
static _Atomic uint64_t g_perf_vm_ns, g_perf_vm_calls;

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
static uint8_t  g_fls_used[256];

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

GuestHandle *ps_get_handle_locked(uint64_t h) {
    if (h < HANDLE_BASE || ((h - HANDLE_BASE) & 3ULL)) return NULL;
    uint64_t idx = (h - HANDLE_BASE) / 4ULL;
    if (idx == 0 || idx >= MAX_HANDLES || g_handles[idx].kind == H_FREE) return NULL;
    return &g_handles[idx];
}

// ---------------- Heap tracking (exact HeapSize + clean session reset) ----------------

static const uint64_t HEAP_MAGIC = 0x50534850414c4c4fULL;

#ifdef __APPLE__
// Back guest HeapAlloc with a dedicated Darwin malloc_zone_t: zero global lock,
// zero global linked-list cache-line bouncing, 16-byte aligned header (half of
// 32B), native per-CPU magazine caching, and O(1) malloc_destroy_zone teardown.
typedef struct _malloc_zone_t ps_malloc_zone_t;
extern ps_malloc_zone_t *malloc_create_zone(size_t start_size, unsigned flags);
extern void malloc_destroy_zone(ps_malloc_zone_t *zone);
extern void *malloc_zone_malloc(ps_malloc_zone_t *zone, size_t size);
extern void *malloc_zone_calloc(ps_malloc_zone_t *zone, size_t num_items, size_t size);
extern void *malloc_zone_realloc(ps_malloc_zone_t *zone, void *ptr, size_t size);
extern void malloc_zone_free(ps_malloc_zone_t *zone, void *ptr);

typedef struct {
    uint64_t magic;
    uint64_t size;
} HeapHdr;
_Static_assert(sizeof(HeapHdr) == 16, "HeapHdr must preserve 16-byte alignment");

static _Atomic(ps_malloc_zone_t *) g_guest_zone;
static ps_unfair_lock_t g_zone_init_lock = {0};

static inline ps_malloc_zone_t *guest_zone(void) {
    ps_malloc_zone_t *z = atomic_load_explicit(&g_guest_zone, memory_order_acquire);
    if (__builtin_expect(z != NULL, 1)) return z;
    os_unfair_lock_lock(&g_zone_init_lock);
    z = atomic_load_explicit(&g_guest_zone, memory_order_relaxed);
    if (!z) {
        z = malloc_create_zone(0, 0);
        atomic_store_explicit(&g_guest_zone, z, memory_order_release);
    }
    os_unfair_lock_unlock(&g_zone_init_lock);
    return z;
}

uint64_t ps_heap_alloc(size_t sz, int zero) {
    ps_malloc_zone_t *z = guest_zone();
    if (!z) return 0;
    size_t total = sizeof(HeapHdr) + (sz ? sz : 16);
    HeapHdr *h = (HeapHdr *)(zero ? malloc_zone_calloc(z, 1, total) : malloc_zone_malloc(z, total));
    if (!h) return 0;
    h->magic = HEAP_MAGIC;
    h->size = sz;
    return (uint64_t)(uintptr_t)(h + 1);
}

int ps_heap_free(uint64_t ptr) {
    if (!ptr) return 1;
    ps_malloc_zone_t *z = atomic_load_explicit(&g_guest_zone, memory_order_acquire);
    if (!z) return 1;
    HeapHdr *h = ((HeapHdr *)(uintptr_t)ptr) - 1;
    if (h->magic == HEAP_MAGIC) {
        h->magic = 0;
        malloc_zone_free(z, h);
    }
    return 1;
}

static uint64_t heap_realloc_impl(uint64_t ptr, size_t sz, int zero) {
    if (!ptr) return ps_heap_alloc(sz, zero);
    ps_malloc_zone_t *z = guest_zone();
    if (!z) return 0;
    HeapHdr *old = ((HeapHdr *)(uintptr_t)ptr) - 1;
    if (old->magic != HEAP_MAGIC) return ps_heap_alloc(sz, zero);
    size_t old_sz = (size_t)old->size;
    size_t total = sizeof(HeapHdr) + (sz ? sz : 16);
    HeapHdr *nh = (HeapHdr *)malloc_zone_realloc(z, old, total);
    if (!nh) return 0;
    nh->size = sz;
    if (zero && sz > old_sz) memset((uint8_t *)(nh + 1) + old_sz, 0, sz - old_sz);
    return (uint64_t)(uintptr_t)(nh + 1);
}

static size_t heap_size_impl(uint64_t ptr) {
    if (!ptr) return 0;
    HeapHdr *h = ((HeapHdr *)(uintptr_t)ptr) - 1;
    return (h->magic == HEAP_MAGIC) ? (size_t)h->size : 0;
}
#else
typedef struct HeapHdr {
    uint64_t magic;
    uint64_t size;
    struct HeapHdr *prev;
    struct HeapHdr *next;
} HeapHdr;
static HeapHdr *g_heap_head;
#if defined(_WIN32)
static SRWLOCK g_heap_guard = SRWLOCK_INIT;
static inline void heap_lock(void) { AcquireSRWLockExclusive(&g_heap_guard); }
static inline void heap_unlock(void) { ReleaseSRWLockExclusive(&g_heap_guard); }
#else
static pthread_mutex_t g_heap_guard = PTHREAD_MUTEX_INITIALIZER;
static inline void heap_lock(void) { pthread_mutex_lock(&g_heap_guard); }
static inline void heap_unlock(void) { pthread_mutex_unlock(&g_heap_guard); }
#endif

uint64_t ps_heap_alloc(size_t sz, int zero) {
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

int ps_heap_free(uint64_t ptr) {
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
    if (!ptr) return ps_heap_alloc(sz, zero);
    HeapHdr *old = ((HeapHdr *)(uintptr_t)ptr) - 1;
    size_t total = sizeof(HeapHdr) + (sz ? sz : 16);
    heap_lock();
    if (old->magic != HEAP_MAGIC) {
        heap_unlock();
        return ps_heap_alloc(sz, zero);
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
#endif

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
        ps_focus_blocked(t0, fn, WAIT_CS);
    }
    os_unfair_lock_lock(&cs->lock);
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
        ps_focus_blocked(t0, fn, WAIT_CS);
    }
    ps_mutex_lock(&cs->lock);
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
    ps_mutex_unlock(&cs->lock);
}
#endif

typedef struct GuestCS {
    _Atomic uint64_t guest_va;
    PSGuestCS *cs; // allocated once per slot and kept alive until PSRecompWin32Reset (zero UAF)
} GuestCS;
static GuestCS g_cs_table[MAX_CS_SLOTS];

static PSGuestCS *cs_get_or_create(uint64_t va, uint32_t spin_count) {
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
        ps_guest_cs_init(m, spin_count);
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

// ---------------- Dynamic export table for GetProcAddress ----------------

static void stub_FlsAlloc(CPU *c) {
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
    uint64_t h = ps_alloc_handle_locked(H_EVENT);
    GuestHandle *gh = ps_get_handle_locked(h);
    if (gh) { gh->manual_reset = (flags & 1) != 0; gh->signaled = (flags & 2) != 0; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}
static void stub_CreateSemaphoreExW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint64_t h = ps_alloc_handle_locked(H_SEMA);
    GuestHandle *gh = ps_get_handle_locked(h);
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

void I_kernel32_dll_QueryPerformanceCounter(CPU *c) {
    if (c->rcx) wr64(c->rcx, host_monotonic_ns() / 100ULL);
    c->rax = 1;
}
void I_kernel32_dll_GetTickCount(CPU *c) { c->rax = (uint32_t)(host_monotonic_ns() / 1000000ULL); }
static void stub_GetTickCount64(CPU *c) { c->rax = host_monotonic_ns() / 1000000ULL; }

// Keep guest local time in UTC, including directory and save-file timestamps.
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

#ifndef _WIN32
static inline void ps_coop_yield(PSRecompThreadState *ts) {
    if (!ts) {
        sched_yield();
        return;
    }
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
    uint32_t tid = cur_tid(c);
    int is_focus = (tid == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed));
    uint64_t t0 = 0;
#ifdef _WIN32
    if (is_focus) t0 = host_monotonic_ns();
    Sleep(ms);
#else
    uint64_t now = host_monotonic_ns();
    if (is_focus) t0 = now;
    if (g_win32_locks_inited) {
        uint64_t deadline = now + (uint64_t)ms * 1000000ULL;
        ps_mutex_lock(&g_sleep_lock);
        for (;;) {
#ifdef __APPLE__
            if (PSAOTCancelled()) break;
#endif
            if (now >= deadline) break;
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

void I_kernel32_dll_SleepEx(CPU *c) {
    I_kernel32_dll_Sleep(c);
    c->rax = 0;
}

void I_kernel32_dll_SwitchToThread(CPU *c) {
    ps_exit_if_cancelled(c);
#ifdef _WIN32
    c->rax = SwitchToThread() ? 1 : 0;
#else
    ps_coop_yield(PSRecompThread(c));
    c->rax = 1;
#endif
}

// ---- Heap & Virtual Memory ----

void I_kernel32_dll_GetProcessHeap(CPU *c) { c->rax = 0x1000ULL; }
void I_kernel32_dll_HeapCreate(CPU *c) { (void)c; c->rax = 0x1000ULL; }
void I_kernel32_dll_HeapDestroy(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapAlloc(CPU *c) { c->rax = ps_heap_alloc((size_t)c->r8, (c->rdx & 8) != 0); }
void I_kernel32_dll_HeapReAlloc(CPU *c) { c->rax = heap_realloc_impl(c->r8, (size_t)c->r9, (c->rdx & 8) != 0); }
void I_kernel32_dll_HeapFree(CPU *c) { c->rax = (uint64_t)ps_heap_free(c->r8); }
void I_kernel32_dll_HeapSize(CPU *c) { c->rax = (uint64_t)heap_size_impl(c->r8); }
void I_kernel32_dll_HeapSetInformation(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapQueryInformation(CPU *c) { (void)c; c->rax = 0; }
void I_kernel32_dll_HeapLock(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapUnlock(CPU *c) { (void)c; c->rax = 1; }
void I_kernel32_dll_HeapWalk(CPU *c) { *cur_last_error(c) = 259; c->rax = 0; }

void I_kernel32_dll_GlobalAlloc(CPU *c) { c->rax = ps_heap_alloc((size_t)c->rdx, (c->rcx & 0x40) != 0); }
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
    struct PendingWait **prev;
    const uint64_t *handles;
    uint32_t count, tid, result;
    int all;
    PSCond *ready;
} PendingWait;
static PendingWait *pending_waits;
static PendingWait **wait_tail = &pending_waits;

static int try_wait_locked(PendingWait *w) {
    for (uint32_t i = 0; i < w->count; ++i) {
        GuestHandle *gh = ps_get_handle_locked(w->handles[i]);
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
        handle_acquire_locked(ps_get_handle_locked(w->handles[i]), w->tid);
    w->result = 0;
    return 1;
}

// Reserve the signaled resource under the same lock as the wait list, collecting
// woken condition variables so callers signal them AFTER releasing g_sync_lock
// (eliminating wait-morph lock bounce across worker wakeups).
unsigned ps_notify_handle_collect_locked(uint64_t handle, PSCond *out[PS_WAKE_BATCH_MAX]) {
    unsigned n = 0;
    for (PendingWait *w = pending_waits; w; w = w->next) {
        if (w->result != 0x102u) continue;
        for (uint32_t i = 0; i < w->count; ++i) {
            if (w->handles[i] != handle) continue;
            if (try_wait_locked(w)) {
                if (out && n < PS_WAKE_BATCH_MAX) out[n++] = w->ready;
                else ps_cond_signal(w->ready);
            }
            break;
        }
    }
    return n;
}

void ps_notify_handle_locked(uint64_t handle) {
    (void)ps_notify_handle_collect_locked(handle, NULL);
}

static uint32_t wait_handles_impl(uint32_t count, const uint64_t *hs, int wait_all, uint32_t timeout_ms,
                                  PSRecompThreadState *ts, uint32_t tid, uint64_t fn) {
    if (count == 0 || count > 64) return 0xffffffffu;
    PendingWait w = {.handles=hs, .count=count, .tid=tid, .result=0x102u, .all=wait_all};
    uint64_t wait_t0 = 0;
    uint64_t last_now = 0;
    ps_mutex_lock(&g_sync_lock);
    if (!try_wait_locked(&w) && timeout_ms) {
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
        w.prev = wait_tail;
        *wait_tail = &w;
        wait_tail = &w.next;
        for (;;) {
#ifdef __APPLE__
            if (PSAOTCancelled()) break;
#endif
            uint64_t rem_ns = UINT64_MAX;
            if (deadline) {
                if (last_now >= deadline) break;
                rem_ns = deadline - last_now;
            }
            ps_cond_wait_ns(w.ready, &g_sync_lock, rem_ns);
            if (w.result != 0x102u) break;
            if (deadline) last_now = host_monotonic_ns();
        }
        *w.prev = w.next;
        if (w.next) w.next->prev = w.prev;
        else wait_tail = w.prev;
        if (own_cv) ps_cond_destroy(&stack_cv);
    }
    ps_mutex_unlock(&g_sync_lock);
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
    if (gh) { gh->manual_reset = c->rdx != 0; gh->signaled = c->r8 != 0; }
    ps_mutex_unlock(&g_sync_lock);
    c->rax = h;
}
void I_kernel32_dll_SetEvent(CPU *c) {
    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) {
        gh->signaled = 1;
        nwoken = ps_notify_handle_collect_locked(c->rcx, woken);
        c->rax = 1;
    } else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
    ps_signal_collected(woken, nwoken);
}
void I_kernel32_dll_ResetEvent(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) { gh->signaled = 0; c->rax = 1; }
    else c->rax = 0;
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_PulseEvent(CPU *c) {
    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (gh && gh->kind == H_EVENT) {
        gh->signaled = 1;
        nwoken = ps_notify_handle_collect_locked(c->rcx, woken);
        gh->signaled = 0;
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
void I_kernel32_dll_CloseHandle(CPU *c) {
    FILE *fp_close = NULL;
    int fd_close = -1;
    PSMutex *fl_close = NULL;
    uint8_t *ra_close = NULL;
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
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
    ps_destroy_file_resources(fp_close, fd_close, fl_close, ra_close);
    c->rax = 1;
}

typedef struct WorkerBoot {
    uint64_t handle;
} WorkerBoot;

static _Atomic unsigned g_active_workers;

static void run_guest_worker(uint64_t handle) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(handle);
    while (gh && gh->thread_suspended) {
#ifdef __APPLE__
        if (PSAOTCancelled()) break;
#endif
        ps_cond_wait_ms(&g_sync_cond, &g_sync_lock, 0xffffffffu);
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
    gh = ps_get_handle_locked(handle);
    if (gh) {
        gh->thread_cpu = NULL;
        gh->thread_exit_code = exit_code;
        gh->signaled = 1;
        ps_notify_handle_locked(handle);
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
    memset(gh,0,sizeof *gh);
    ps_mutex_unlock(&g_sync_lock);
    PSRecompDestroyCPU(child);
    *cur_last_error(c)=8;
    c->rax=0;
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
    ps_mutex_lock(&g_sync_lock);
    if (!g_env_w[0]) {
        const char *vars[] = { "SteamAppId=335300", "SystemRoot=C:\\Windows", "TEMP=C:\\Temp", "USERPROFILE=C:\\Users\\Player", "APPDATA=C:\\Users\\Player\\AppData\\Roaming", NULL };
        size_t pos = 0;
        for (int i = 0; vars[i]; i++) {
            for (const char *p = vars[i]; *p && pos + 2 < 512; p++) g_env_w[pos++] = (uint16_t)(unsigned char)*p;
            g_env_w[pos++] = 0;
        }
        g_env_w[pos++] = 0;
    }
    ps_mutex_unlock(&g_sync_lock);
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
#ifdef __APPLE__
    os_unfair_lock_lock(&g_zone_init_lock);
    ps_malloc_zone_t *z = atomic_exchange_explicit(&g_guest_zone, NULL, memory_order_acq_rel);
    os_unfair_lock_unlock(&g_zone_init_lock);
    if (z) malloc_destroy_zone(z);
#else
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
#endif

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
                ps_destroy_file_resources(g_handles[i].fp, g_handles[i].fd, g_handles[i].file_lock, g_handles[i].ra_buf);
            } else if (g_handles[i].kind == H_FIND && g_handles[i].find) {
                ps_search_close(g_handles[i].find);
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
        ps_fast_unlock(&g_tls_lock);
    }

    // 5. Clear Steam callback/keyboard/perf/D3D bridge state.
    ps_recomp_steam_reset();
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
    ps_recomp_d3d_reset();
}

void PSRecompWin32Init(void) {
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
#ifdef __APPLE__
    (void)guest_zone();
#endif
    ps_recomp_input_init();
    ps_recomp_steam_init();
    ps_recomp_d3d_init();
    if (g_d3d_rt_ptr) ps_recomp_center_cursor();
    PSRecompUnknownCall = ps_recomp_d3d_unknown_call;
}
