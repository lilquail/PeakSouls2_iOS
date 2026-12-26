// Core Win32 kernel32 shims (heap, VM, DLL/GetProcAddress, time, perf, sysinfo, env, locale).
#include "recomp_internal.h"

_Atomic uint64_t g_perf_io_ns, g_perf_io_reads, g_perf_io_writes;
_Atomic uint64_t g_perf_read_bytes, g_perf_archive_bytes, g_perf_archive_ns;
_Atomic uint64_t g_perf_archive_hints, g_perf_main_d3d_wait_ns, g_perf_main_io_ns;
static _Atomic uint64_t g_perf_vm_ns, g_perf_vm_calls;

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
static PSFastLock g_zone_init_lock = PS_FAST_LOCK_INIT;

static inline ps_malloc_zone_t *guest_zone(void) {
    ps_malloc_zone_t *z = atomic_load_explicit(&g_guest_zone, memory_order_acquire);
    if (__builtin_expect(z != NULL, 1)) return z;
    ps_fast_lock(&g_zone_init_lock);
    z = atomic_load_explicit(&g_guest_zone, memory_order_relaxed);
    if (!z) {
        z = malloc_create_zone(0, 0);
        atomic_store_explicit(&g_guest_zone, z, memory_order_release);
    }
    ps_fast_unlock(&g_zone_init_lock);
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
static PSFastLock g_heap_guard = PS_FAST_LOCK_INIT;
static inline void heap_lock(void) { ps_fast_lock(&g_heap_guard); }
static inline void heap_unlock(void) { ps_fast_unlock(&g_heap_guard); }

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

// ---------------- Dynamic export helpers for GetProcAddress ----------------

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
    if (c->rcx) wr64(c->rcx, PSRecompQpcFreq());
    c->rax = 1;
}

void I_kernel32_dll_QueryPerformanceCounter(CPU *c) {
    if (c->rcx) wr64(c->rcx, PSRecompQpcNow());
    c->rax = 1;
}

void I_kernel32_dll_GetTickCount(CPU *c) { c->rax = (uint32_t)(host_monotonic_ns() / 1000000ULL); }
static void stub_GetTickCount64(CPU *c) { c->rax = host_monotonic_ns() / 1000000ULL; }

// Keep guest local time in UTC, including directory and save-file timestamps.
static uint64_t host_file_time(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
#else
    struct timeval t;
    gettimeofday(&t, NULL);
    return FILETIME_EPOCH + (uint64_t)t.tv_sec * 10000000 + (uint64_t)t.tv_usec * 10;
#endif
}

void I_kernel32_dll_GetSystemTimeAsFileTime(CPU *c) {
    if (c->rcx) wr64(c->rcx, host_file_time());
}

static int system_time(uint64_t ft, uint64_t out) {
    if (!out) return 0;
#ifdef _WIN32
    FILETIME file = { (DWORD)ft, (DWORD)(ft >> 32) };
    return FileTimeToSystemTime(&file, (SYSTEMTIME *)(uintptr_t)out);
#else
    time_t seconds = (time_t)(ft / 10000000ULL) - 11644473600LL;
    struct tm tm;
    if (!gmtime_r(&seconds, &tm) || tm.tm_year > 28927) return 0;
    wr16(out, tm.tm_year + 1900); wr16(out + 2, tm.tm_mon + 1); wr16(out + 4, tm.tm_wday);
    wr16(out + 6, tm.tm_mday); wr16(out + 8, tm.tm_hour); wr16(out + 10, tm.tm_min);
    wr16(out + 12, tm.tm_sec); wr16(out + 14, (ft / 10000) % 1000);
    return 1;
#endif
}

void I_kernel32_dll_GetLocalTime(CPU *c) { system_time(host_file_time(), c->rcx); }

void I_kernel32_dll_FileTimeToLocalFileTime(CPU *c) {
    c->rax = c->rcx && c->rdx;
    if (c->rax) wr64(c->rdx, rd64(c->rcx));
}

void I_kernel32_dll_LocalFileTimeToFileTime(CPU *c) { I_kernel32_dll_FileTimeToLocalFileTime(c); }

void I_kernel32_dll_SystemTimeToFileTime(CPU *c) {
    c->rax = 0;
    if (!c->rcx || !c->rdx) return;
#ifdef _WIN32
    c->rax = SystemTimeToFileTime((SYSTEMTIME *)(uintptr_t)c->rcx, (FILETIME *)(uintptr_t)c->rdx);
#else
    uint64_t src = c->rcx;
    int y = rd16(src), m = rd16(src + 2), day = rd16(src + 6), hour = rd16(src + 8);
    int minute = rd16(src + 10), sec = rd16(src + 12), ms = rd16(src + 14);
    if (y < 1601 || y > 30827 || !m || m > 12 || !day || day > 31 || hour > 23 || minute > 59 || sec > 59 || ms > 999) return;
    struct tm tm = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = day, .tm_hour = hour, .tm_min = minute, .tm_sec = sec };
    time_t seconds = timegm(&tm);
    if (tm.tm_mday != day || tm.tm_mon != m - 1) return;
    wr64(c->rdx, (uint64_t)(seconds + 11644473600LL) * 10000000ULL + ms * 10000ULL);
    c->rax = 1;
#endif
}

void I_kernel32_dll_FileTimeToSystemTime(CPU *c) {
    c->rax = c->rcx && system_time(rd64(c->rcx), c->rdx);
}

// ---- Heap & Virtual Memory ----

void I_kernel32_dll_GetProcessHeap(CPU *c) { c->rax = 0x1000ULL; }
void I_kernel32_dll_HeapAlloc(CPU *c) { c->rax = ps_heap_alloc((size_t)c->r8, (c->rdx & 8) != 0); }
void I_kernel32_dll_HeapReAlloc(CPU *c) { c->rax = heap_realloc_impl(c->r8, (size_t)c->r9, (c->rdx & 8) != 0); }
void I_kernel32_dll_HeapFree(CPU *c) { c->rax = (uint64_t)ps_heap_free(c->r8); }
void I_kernel32_dll_HeapSize(CPU *c) { c->rax = (uint64_t)heap_size_impl(c->r8); }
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
static pthread_mutex_t vmLock = PTHREAD_MUTEX_INITIALIZER;
static VMBlock **vmLookup(uintptr_t start, size_t size) {
    VMBlock **it = &vmBlocks;
    while (*it) {
        if (start >= (*it)->start && size <= (*it)->length && start - (*it)->start <= (*it)->length - size) break;
        it = &(*it)->next;
    }
    return it;
}
#endif

void I_kernel32_dll_VirtualAlloc(CPU *c) {
    uint64_t vt0 = host_monotonic_ns();
    uint64_t req = c->rcx;
    size_t sz = (size_t)c->rdx;
    if (!sz || sz > SIZE_MAX - 65535) { c->rax = 0; return; }
    size_t aligned = (sz + 0xffffULL) & ~0xffffULL;
#ifdef _WIN32
    void *p = VirtualAlloc((void *)(uintptr_t)req, aligned,
                           (DWORD)(c->r8 ? c->r8 : (MEM_RESERVE | MEM_COMMIT)), PAGE_READWRITE);
    if (!p && req) p = VirtualAlloc(NULL, aligned, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    c->rax = (uint64_t)(uintptr_t)p;
#else
    c->rax = 0;
    pthread_mutex_lock(&vmLock);
    if (req && (c->r8 & 0x1000) && !(c->r8 & 0x2000)) {
        if (*vmLookup(req, sz)) c->rax = req;
    } else {
        VMBlock *block = malloc(sizeof *block);
        if (block) {
            void *p = mmap((void *)(uintptr_t)req, aligned, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (p != MAP_FAILED && (!req || (uintptr_t)p == req)) {
                *block = (VMBlock){ vmBlocks, (uintptr_t)p, aligned };
                vmBlocks = block;
                c->rax = (uintptr_t)p;
            } else {
                if (p != MAP_FAILED) munmap(p, aligned);
                free(block);
            }
        }
    }
    pthread_mutex_unlock(&vmLock);
    if (!c->rax) *cur_last_error(c) = req ? 487 : 8;
#endif
    atomic_fetch_add_explicit(&g_perf_vm_ns, host_monotonic_ns() - vt0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_perf_vm_calls, 1u, memory_order_relaxed);
}

void I_kernel32_dll_VirtualFree(CPU *c) {
    uint64_t vt0 = host_monotonic_ns();
#ifdef _WIN32
    c->rax = VirtualFree((void *)(uintptr_t)c->rcx, (size_t)c->rdx, (DWORD)c->r8);
    if (!c->rax) *cur_last_error(c) = GetLastError();
#else
    pthread_mutex_lock(&vmLock);
    VMBlock **link = vmLookup(c->rcx, c->rdx), *b = *link;
    c->rax = 0;
    if (b && c->r8 == 0x8000 && !c->rdx && c->rcx == b->start && !munmap((void *)b->start, b->length)) {
        *link = b->next;
        free(b);
        c->rax = 1;
    } else if (b && c->r8 == 0x4000 && (c->rdx || c->rcx == b->start)) {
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
        c->rax = 1;
    }
    pthread_mutex_unlock(&vmLock);
    if (!c->rax) *cur_last_error(c) = 487;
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

static uint64_t lookup_fake_module(const char *name, int for_load) {
    char low[256];
    cstr_lower(name, low, sizeof low);
    if (!for_load && strstr(low, "darksoulsii")) return gimage_base;
    static const struct { const char *name; uint64_t hmod; int load_only; } mods[] = {
        { "kernel32", 0x7ff900010000ULL, 0 },
        { "ntdll",    0x7ff900020000ULL, 0 },
        { "user32",   0x7ff900030000ULL, 0 },
        { "d3d11",    0x7ff900040000ULL, 1 },
        { "dxgi",     0x7ff900050000ULL, 1 },
        { "xinput",   0x7ff900060000ULL, 1 },
    };
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); ++i) {
        if ((!mods[i].load_only || for_load) && strstr(low, mods[i].name))
            return mods[i].hmod;
    }
    return 0;
}

void I_kernel32_dll_GetModuleHandleW(CPU *c) {
    if (!c->rcx) { c->rax = gimage_base; return; }
    char name[256];
    w16_to_utf8(c->rcx, name, sizeof name);
    c->rax = lookup_fake_module(name, 0);
}

void I_kernel32_dll_GetModuleHandleExW(CPU *c) {
    uint64_t out = c->r8;
    if (out) wr64(out, gimage_base);
    c->rax = 1;
}

void I_kernel32_dll_LoadLibraryA(CPU *c) {
    char name[256] = {0};
    if (c->rcx) strncpy(name, (const char *)(uintptr_t)c->rcx, sizeof name - 1);
    PSRecompLog("[recomp] LoadLibraryA(\"%s\")\n", name);
    c->rax = lookup_fake_module(name, 1);
}

void I_kernel32_dll_LoadLibraryW(CPU *c) {
    char name[256] = {0};
    if (c->rcx) w16_to_utf8(c->rcx, name, sizeof name);
    PSRecompLog("[recomp] LoadLibraryW(\"%s\")\n", name);
    c->rax = lookup_fake_module(name, 1);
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
        static const struct { const char *name; gfn fn; const char *label; } k32_exports[] = {
            { "FlsAlloc",                    ps_stub_FlsAlloc,                    "kernel32!FlsAlloc" },
            { "FlsGetValue",                 ps_stub_FlsGetValue,                 "kernel32!FlsGetValue" },
            { "FlsSetValue",                 ps_stub_FlsSetValue,                 "kernel32!FlsSetValue" },
            { "FlsFree",                     ps_stub_FlsFree,                     "kernel32!FlsFree" },
            { "InitializeCriticalSectionEx", ps_stub_InitializeCriticalSectionEx, "kernel32!InitializeCriticalSectionEx" },
            { "GetTickCount64",              stub_GetTickCount64,                 "kernel32!GetTickCount64" },
            { "GetLocaleInfoEx",             stub_GetLocaleInfoEx,                "kernel32!GetLocaleInfoEx" },
            { "IsValidLocaleName",           stub_IsValidLocaleName,              "kernel32!IsValidLocaleName" },
            { "GetUserDefaultLocaleName",    stub_GetUserDefaultLocaleName,       "kernel32!GetUserDefaultLocaleName" },
            { "CreateEventExW",              ps_stub_CreateEventExW,              "kernel32!CreateEventExW" },
            { "CreateSemaphoreExW",          ps_stub_CreateSemaphoreExW,          "kernel32!CreateSemaphoreExW" },
        };
        for (size_t i = 0; i < sizeof(k32_exports) / sizeof(k32_exports[0]); ++i) {
            if (!strcmp(name, k32_exports[i].name)) {
                c->rax = PSRecompHostFn(k32_exports[i].fn, k32_exports[i].label);
                return;
            }
        }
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
    if (code == 0x406d1388u) {
        // MSVC SetThreadName: THREADNAME_INFO { uint32_t dwType; pad; LPCSTR szName; uint32_t dwThreadID; }
        if (c->r8 >= 3 && c->r9) {
            uint64_t name_va = rd64(c->r9 + 8);
            uint32_t target_tid = rd32(c->r9 + 16);
            if (name_va) ps_set_guest_thread_name(c, target_tid, (const char *)(uintptr_t)name_va);
        }
        return;
    }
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
    c->rcx = c->rdx;
    I_kernel32_dll_ExitThread(c);
#else
    exit((int)c->rdx);
#endif
}

// ---------------- Init & Session Reset ----------------

void PSRecompWin32Reset(void) {
    PSRecompSetGamepad(NULL);
    // Only safe when zero guest worker threads remain.
    if (PSRecompActiveWorkers() != 0) return;

    // 1. Free all tracked guest HeapAlloc blocks.
#ifdef __APPLE__
    ps_fast_lock(&g_zone_init_lock);
    ps_malloc_zone_t *z = atomic_exchange_explicit(&g_guest_zone, NULL, memory_order_acq_rel);
    ps_fast_unlock(&g_zone_init_lock);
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

    // 3. Clear handles, critical sections, TLS/FLS, and sync perf counters.
    ps_recomp_sync_reset();

    // 4. Clear Steam callback/keyboard/perf/D3D bridge state.
    ps_recomp_steam_reset();
    atomic_store(&g_perf_io_ns, 0);
    atomic_store(&g_perf_io_reads, 0);
    atomic_store(&g_perf_io_writes, 0);
    atomic_store(&g_perf_read_bytes, 0);
    atomic_store(&g_perf_archive_bytes, 0);
    atomic_store(&g_perf_archive_ns, 0);
    atomic_store(&g_perf_archive_hints, 0);
    atomic_store(&g_perf_main_d3d_wait_ns, 0);
    atomic_store(&g_perf_main_io_ns, 0);
    atomic_store(&g_perf_vm_ns, 0);
    atomic_store(&g_perf_vm_calls, 0);
    ps_recomp_d3d_reset();
}

void PSRecompWin32Init(void) {
    ps_recomp_sync_init();
#ifdef __APPLE__
    (void)guest_zone();
#endif
    ps_recomp_input_init();
    ps_recomp_steam_init();
    ps_recomp_d3d_init();
    if (g_d3d_rt_ptr) ps_recomp_init_window();
    PSRecompUnknownCall = ps_recomp_d3d_unknown_call;
}
