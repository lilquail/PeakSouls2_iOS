// Core static-recompilation runtime: image mapping, fast indirect dispatch,
// CPU/x87/SSE helpers, setjmp/EH support, and guest TEB setup.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif
#include "recomp_rt.h"
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------- core mutex & logging ----------------

#ifdef _WIN32
static CRITICAL_SECTION g_core_lock;
static INIT_ONCE g_core_lock_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_core_lock_cb(PINIT_ONCE o, PVOID p, PVOID *ctx) {
    (void)o; (void)p; (void)ctx;
    InitializeCriticalSection(&g_core_lock);
    return TRUE;
}
static inline void core_lock(void) {
    InitOnceExecuteOnce(&g_core_lock_once, init_core_lock_cb, NULL, NULL);
    EnterCriticalSection(&g_core_lock);
}
static inline void core_unlock(void) { LeaveCriticalSection(&g_core_lock); }
#else
static pthread_mutex_t g_core_lock = PTHREAD_MUTEX_INITIALIZER;
static inline void core_lock(void) { pthread_mutex_lock(&g_core_lock); }
static inline void core_unlock(void) { pthread_mutex_unlock(&g_core_lock); }
#endif

void PSRecompLog(const char *fmt, ...) {
    core_lock();
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
    core_unlock();
}

// ---------------- global state ----------------

static char g_game_dir[1024];
static PSRecompSteamInfo g_steam;
static int g_has_steam;

const char *PSRecompGameDir(void) { return g_game_dir; }
const PSRecompSteamInfo *PSRecompSteam(void) { return g_has_steam ? &g_steam : NULL; }

// ---------------- host function table ----------------

static struct {
    gfn fn;
    const char *name;
} g_host_fns[PS_RECOMP_MAX_HOSTFN];
static int g_host_fn_count;

uint64_t PSRecompHostFn(gfn fn, const char *name) {
    core_lock();
    for (int i = 0; i < g_host_fn_count; i++) {
        if (g_host_fns[i].fn == fn) {
            core_unlock();
            return PS_RECOMP_HOSTFN_BASE + 16ULL * (uint64_t)i;
        }
    }
    if (g_host_fn_count >= PS_RECOMP_MAX_HOSTFN) {
        core_unlock();
        PSRecompLog("[recomp] host function table full!\n");
        abort();
    }
    int idx = g_host_fn_count++;
    g_host_fns[idx].fn = fn;
    g_host_fns[idx].name = name;
    core_unlock();
    return PS_RECOMP_HOSTFN_BASE + 16ULL * (uint64_t)idx;
}

const char *PSRecompHostName(uint64_t addr) {
    if (addr >= PS_RECOMP_HOSTFN_BASE && addr < PS_RECOMP_HOSTFN_BASE + 16ULL * (uint64_t)g_host_fn_count) {
        return g_host_fns[(addr - PS_RECOMP_HOSTFN_BASE) / 16].name;
    }
    return NULL;
}

// ---------------- translated DLL modules ----------------

#define MAX_MODULES 32
static const GModule *g_modules[MAX_MODULES];
static int g_module_count;

void rt_register_module(const GModule *m) {
    if (g_module_count < MAX_MODULES) g_modules[g_module_count++] = m;
}

// ---------------- fast indirect dispatch ----------------

gfn *rt_fast_tab;
uint64_t rt_fast_lo;
uint64_t rt_fast_n;
int (*PSRecompUnknownCall)(CPU *c, uint64_t target);

// 1-bit-per-byte exact existence bitmap for every compiled entry in gfuncs[]
// (~3.7 MiB for 29.5 MiB image). Answers negative lookups (e.g. 230M+ Arxan
// return addresses) in 1 instruction with zero atomics and zero binary searches!
static uint8_t *g_func_bitmap;
static uint64_t g_func_bitmap_len;

// Immutable open-addressed hash table prebuilt once at init for all 116k+
// compiled entries (aligned, unaligned, and .text #2 Arxan). Pure read-only
// loads during gameplay: zero atomics, zero locks, ~1.2 probes average.
typedef struct {
    uint64_t addr;
    gfn fn;
} FuncHTSlot;
static FuncHTSlot *g_func_ht;
static uint32_t g_func_ht_mask;

// Small lock-free cache strictly for resolved multi-hop Arxan trampolines
// (never touched on normal returns or direct compiled function entries).
#define TRAMP_CACHE_BITS 12
#define TRAMP_CACHE_SIZE (1u << TRAMP_CACHE_BITS)
typedef struct {
    _Atomic uint64_t seq;
    uint64_t addr;
    gfn fn;
} TrampCacheSlot;
static TrampCacheSlot g_tramp_cache[TRAMP_CACHE_SIZE];

extern void PSRecompWin32PerfStats(PSRecompPerfStats *out);
extern void PSRecompFmodPerfStats(uint64_t *ns, uint64_t *calls);
void PSRecompGetPerfStats(PSRecompPerfStats *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    PSRecompWin32PerfStats(out);
    PSRecompFmodPerfStats(&out->fmod_ns, &out->fmod_calls);
}

static inline uint32_t hash_addr(uint64_t addr, uint32_t mask) {
    return (uint32_t)((addr * 11400714819323198485ULL) >> 32) & mask;
}

static inline int has_guest_func(uint64_t addr) {
    uint64_t off = addr - gimage_base;
    if (__builtin_expect(off < g_func_bitmap_len, 1)) {
        return (g_func_bitmap[off >> 3] >> (off & 7u)) & 1;
    }
    return 0;
}

static inline gfn ht_lookup(uint64_t addr) {
    if (__builtin_expect(!g_func_ht, 0)) return NULL;
    uint32_t idx = hash_addr(addr, g_func_ht_mask);
    for (;;) {
        uint64_t a = g_func_ht[idx].addr;
        if (a == addr) return g_func_ht[idx].fn;
        if (a == 0) return NULL;
        idx = (idx + 1u) & g_func_ht_mask;
    }
}

static inline gfn tramp_cache_get(uint64_t addr) {
    TrampCacheSlot *s = &g_tramp_cache[hash_addr(addr, TRAMP_CACHE_SIZE - 1u)];
    uint64_t s1 = atomic_load_explicit(&s->seq, memory_order_acquire);
    if (s1 & 1u) return NULL;
    uint64_t a = s->addr;
    gfn fn = s->fn;
    uint64_t s2 = atomic_load_explicit(&s->seq, memory_order_acquire);
    return (s1 == s2 && a == addr) ? fn : NULL;
}

static inline void tramp_cache_put(uint64_t addr, gfn fn) {
    if (!addr || !fn) return;
    TrampCacheSlot *s = &g_tramp_cache[hash_addr(addr, TRAMP_CACHE_SIZE - 1u)];
    uint64_t cur = atomic_load_explicit(&s->seq, memory_order_relaxed);
    if (cur & 1u) return;
    if (!atomic_compare_exchange_strong_explicit(
            &s->seq, &cur, cur + 1u, memory_order_acquire, memory_order_relaxed)) {
        return;
    }
    s->addr = addr;
    s->fn = fn;
    atomic_store_explicit(&s->seq, cur + 2u, memory_order_release);
}

static gfn find_in(const GFunc *funcs, int count, uint64_t addr) {
    int lo = 0, hi = count - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (funcs[mid].addr == addr) return funcs[mid].fn;
        if (funcs[mid].addr < addr) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static void init_fast_table(void) {
    if (g_func_bitmap) return;
    // Build exact 1-bit-per-byte existence bitmap over the full guest image.
    if (gimage_size > 0 && gimage_size <= (64ULL << 20)) {
        size_t bm_bytes = (size_t)((gimage_size + 7ULL) >> 3);
        g_func_bitmap = (uint8_t *)calloc(bm_bytes, 1);
        if (g_func_bitmap) {
            g_func_bitmap_len = gimage_size;
            for (int i = 0; i < ngfuncs; i++) {
                uint64_t off = gfuncs[i].addr - gimage_base;
                if (off < g_func_bitmap_len) {
                    g_func_bitmap[off >> 3] |= (uint8_t)(1u << (off & 7u));
                }
            }
        }
    }
    // Build read-only open-addressed hash table (~50% load factor) for all gfuncs[].
    if (ngfuncs > 0) {
        uint32_t cap = 1024u;
        while (cap < (uint32_t)ngfuncs * 2u) cap <<= 1;
        g_func_ht = (FuncHTSlot *)calloc(cap, sizeof(FuncHTSlot));
        if (g_func_ht) {
            g_func_ht_mask = cap - 1u;
            for (int i = 0; i < ngfuncs; i++) {
                uint32_t idx = hash_addr(gfuncs[i].addr, g_func_ht_mask);
                while (g_func_ht[idx].addr != 0) idx = (idx + 1u) & g_func_ht_mask;
                g_func_ht[idx].addr = gfuncs[i].addr;
                g_func_ht[idx].fn = gfuncs[i].fn;
            }
        }
    }
    // IMPORTANT: DarkSoulsII.exe has TWO .text sections (.text #1 = real code, .text #2 = Arxan).
    // Pick the FIRST (largest) .text section and break!
    for (int i = 0; i < ngsections; i++) {
        if (strcmp(gsections[i].name, ".text") == 0) {
            rt_fast_lo = gsections[i].va;
            rt_fast_n = (gsections[i].vsize + 15ULL) / 16ULL;
            break;
        }
    }
    if (!rt_fast_n) return;
    rt_fast_tab = (gfn *)calloc((size_t)rt_fast_n, sizeof(gfn));
    if (!rt_fast_tab) return;
    for (int i = 0; i < ngfuncs; i++) {
        uint64_t off = gfuncs[i].addr - rt_fast_lo;
        if (gfuncs[i].addr >= rt_fast_lo && !(off & 15ULL) && (off >> 4) < rt_fast_n) {
            rt_fast_tab[off >> 4] = gfuncs[i].fn;
        }
    }
}

static inline gfn find_guest_func(uint64_t addr) {
    if (__builtin_expect(addr >= gimage_base && addr < gimage_base + gimage_size, 1)) {
        if (g_func_bitmap && !has_guest_func(addr)) return NULL;
        uint64_t off = addr - rt_fast_lo;
        if (rt_fast_tab && !(off & 15ULL) && (off >> 4) < rt_fast_n) {
            gfn fn = rt_fast_tab[off >> 4];
            if (fn) return fn;
        }
        return g_func_bitmap ? ht_lookup(addr) : find_in(gfuncs, ngfuncs, addr);
    }
    for (int i = 0; i < g_module_count; i++) {
        const GModule *m = g_modules[i];
        if (addr >= m->base && addr < m->base + m->size)
            return find_in(m->funcs, m->nfuncs, addr);
    }
    return NULL;
}

void rt_module_call(CPU *c, const GModule *m, uint64_t addr) {
    gfn fn = find_in(m->funcs, m->nfuncs, addr);
    if (!fn) {
        PSRecompLog("[recomp] missing export in module %s at 0x%llx\n", m->name, (unsigned long long)addr);
        abort();
    }
    fn(c);
}

static uint64_t follow_arxan_trampoline(uint64_t addr) {
    for (int hop = 0; hop < 32; hop++) {
        // Max matched sequence: 10 (Pattern A) + 10 (movabs) + 13 (xchg/lea/jmp) = 33 bytes.
        if (addr < gimage_base || addr + 33 > gimage_base + gimage_size) break;
        const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
        // 1. Direct jmp rel32 (e9 xx xx xx xx) or short jmp rel8 (eb xx)
        if (p[0] == 0xe9) {
            int32_t disp;
            memcpy(&disp, p + 1, 4);
            addr = addr + 5 + (int64_t)disp;
            if (find_guest_func(addr)) return addr;
            continue;
        }
        if (p[0] == 0xeb) {
            addr = addr + 2 + (int64_t)(int8_t)p[1];
            if (find_guest_func(addr)) return addr;
            continue;
        }
        // 2. Arxan push-lea/movabs-xchg-pop-jmp trampoline (starts with 10-byte save of reg to [rsp-8]):
        //    Pattern A: 48 89 xx 24 f8  48 8d 64 24 f8  (mov [rsp-8], r; lea rsp, [rsp-8])
        //    Pattern B: 48 8d 64 24 f8  48 89 xx 24     (lea rsp, [rsp-8]; mov [rsp], r) -> 9 bytes
        size_t off = 0;
        if (p[0] == 0x48 && p[1] == 0x89 && p[3] == 0x24 && p[4] == 0xf8 &&
            p[5] == 0x48 && p[6] == 0x8d && p[7] == 0x64 && p[8] == 0x24 && p[9] == 0xf8) {
            off = 10;
        } else if (p[0] == 0x48 && p[1] == 0x8d && p[2] == 0x64 && p[3] == 0x24 && p[4] == 0xf8 &&
                   p[5] == 0x48 && p[6] == 0x89 && p[8] == 0x24) {
            off = 9;
        } else {
            break;
        }
        uint64_t next = 0;
        // lea reg, [rip + disp32]: 48/4c 8d modrm disp32 (7 bytes)
        if ((p[off] == 0x48 || p[off] == 0x4c) && p[off + 1] == 0x8d && (p[off + 2] & 0xc7) == 0x05) {
            int32_t disp;
            memcpy(&disp, p + off + 3, 4);
            next = addr + off + 7 + (int64_t)disp;
            off += 7;
        } else if ((p[off] == 0x48 || p[off] == 0x49) && (p[off + 1] >= 0xb8 && p[off + 1] <= 0xbf)) {
            // movabs reg, imm64 (10 bytes)
            memcpy(&next, p + off + 2, 8);
            off += 10;
        } else {
            break;
        }
        // xchg [rsp], reg (4 bytes: 48/4c 87 xx 24) + lea rsp, [rsp+8] (5 bytes: 48 8d 64 24 08) + jmp [rsp-8] (4 bytes: ff 64 24 f8)
        if ((p[off] == 0x48 || p[off] == 0x4c) && p[off + 1] == 0x87 && p[off + 3] == 0x24 &&
            p[off + 4] == 0x48 && p[off + 5] == 0x8d && p[off + 6] == 0x64 && p[off + 7] == 0x24 && p[off + 8] == 0x08 &&
            p[off + 9] == 0xff && p[off + 10] == 0x64 && p[off + 11] == 0x24 && p[off + 12] == 0xf8) {
            addr = next;
            if (find_guest_func(addr)) return addr;
            continue;
        }
        break;
    }
    return 0;
}

static int is_call_return_site(uint64_t addr) {
    if (addr == 0xdead0001ULL) return 1;
    if (addr < gimage_base + 0x1008 || addr >= gimage_base + gimage_size) return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
    // Direct call rel32: e8 xx xx xx xx (5 bytes before return address)
    if (p[-5] == 0xe8) return 1;
    // Indirect call [rip+disp32]: ff 15 xx xx xx xx (6 bytes)
    if (p[-6] == 0xff && p[-5] == 0x15) return 1;
    // Indirect call reg: ff d0..d7 (2 bytes) or 41 ff d0..d7 (3 bytes)
    if (p[-2] == 0xff && (p[-1] & 0xf8) == 0xd0) return 1;
    // Indirect call [reg+disp8]: ff 50..57 xx (3 bytes) or [reg+disp32] (6 bytes)
    if (p[-3] == 0xff && (p[-2] & 0xf8) == 0x50) return 1;
    if (p[-4] == 0xff && (p[-3] & 0xf8) == 0x54) return 1;
    if (p[-6] == 0xff && (p[-5] & 0xf8) == 0x90) return 1;
    if (p[-7] == 0xff && (p[-6] & 0xf8) == 0x94) return 1;
    // Indirect call [reg]: ff 10..17 (2 bytes) or [sib]: ff 14 xx (3 bytes)
    if (p[-2] == 0xff && (p[-1] & 0xf8) == 0x10) return 1;
    if (p[-3] == 0xff && p[-2] == 0x14) return 1;
    return 0;
}

// A PC can be both an indirect branch destination and the instruction
// after a call. At the matching stack depth the native caller will run
// that instruction itself. A branch to the same PC elsewhere still jumps.
static inline int resumes_native_caller(const CPU *c, uint64_t target) {
    return c->resume_rsp == c->rsp && c->resume_at == target && target != 0;
}

// A compiled entry following a call can also be the destination of a
// conditional branch. Only the active caller at its saved depth consumes
// that return. Use the instruction heuristic solely for inline continuations
// that have no entry of their own.
static inline int inline_return_site(uint64_t target) {
    return is_call_return_site(target) && !(g_func_bitmap ? has_guest_func(target) : (find_guest_func(target) != NULL));
}

void rt_arxan_ret(CPU *c, uint64_t target) {
    for (;;) {
        if (resumes_native_caller(c, target)) return;
        gfn fn = find_guest_func(target);
        if (!fn) {
            if (is_call_return_site(target)) return;
            fn = tramp_cache_get(target);
            if (!fn) {
                uint64_t resolved = follow_arxan_trampoline(target);
                if (resolved) {
                    fn = find_guest_func(resolved);
                    if (fn) tramp_cache_put(target, fn);
                }
            }
        }
        if (!fn) {
            if (target >= gimage_base && target < gimage_base + gimage_size) {
                static int miss_n = 0;
                if (miss_n++ < 15) {
                    PSRecompLog("[recomp/arxan] MISSING target=0x%llx from fn=0x%llx rsp=0x%llx\n",
                                (unsigned long long)target, (unsigned long long)c->fn, (unsigned long long)c->rsp);
                }
            }
            return;
        }
        uint64_t rsp_before = c->rsp;
        uint64_t next_on_stack = rds64(rsp_before);
        fn(c);
        if (c->rsp == rsp_before + 8 && next_on_stack >= gimage_base &&
            next_on_stack < gimage_base + gimage_size && !inline_return_site(next_on_stack)) {
            target = next_on_stack;
            continue;
        }
        return;
    }
}

void rt_arxan_ret_tail(CPU *c) {
    uint64_t target = c->ret_target;
    if (resumes_native_caller(c, target)) return;
    // Fast path for normal Arxan returns (~230M+ calls): 1-bit bitmap check +
    // call-site check returns immediately with zero hash/binary-search probes.
    if (g_func_bitmap && __builtin_expect(!has_guest_func(target), 1)) {
        if (__builtin_expect(is_call_return_site(target), 1)) return;
        gfn tfn = tramp_cache_get(target);
        if (!tfn) {
            uint64_t resolved = follow_arxan_trampoline(target);
            if (resolved) {
                tfn = find_guest_func(resolved);
                if (tfn) tramp_cache_put(target, tfn);
            }
        }
        if (!tfn) return;
        uint64_t next_on_stack = rds64(c->rsp);
        if (next_on_stack < gimage_base || next_on_stack >= gimage_base + gimage_size ||
            (next_on_stack == c->resume_at && c->rsp + 8 == c->resume_rsp) || inline_return_site(next_on_stack)) {
            __attribute__((musttail)) return tfn(c);
        }
        rt_arxan_ret(c, target);
        return;
    }
    gfn fn = find_guest_func(target);
    if (!fn) {
        if (is_call_return_site(target)) return;
        fn = tramp_cache_get(target);
        if (!fn) {
            uint64_t resolved = follow_arxan_trampoline(target);
            if (resolved) {
                fn = find_guest_func(resolved);
                if (fn) tramp_cache_put(target, fn);
            }
        }
    }
    if (!fn) return;
    // Pure tail-call if this is a jump-chain (no continuation waiting to be popped),
    // otherwise run continuation loop.
    uint64_t next_on_stack = rds64(c->rsp);
    if (next_on_stack < gimage_base || next_on_stack >= gimage_base + gimage_size ||
        (next_on_stack == c->resume_at && c->rsp + 8 == c->resume_rsp) || inline_return_site(next_on_stack)) {
        __attribute__((musttail)) return fn(c);
    }
    rt_arxan_ret(c, target);
}

void call_ind_tail(CPU *c) {
    uint64_t target = c->ret_target;
    if (resumes_native_caller(c, target)) return;
    uint64_t offset = target - rt_fast_lo;
    if (__builtin_expect(!(offset & 15) && (offset >> 4) < rt_fast_n, 1)) {
        gfn fn = rt_fast_tab[offset >> 4];
        if (__builtin_expect(fn != 0, 1)) {
            __attribute__((musttail)) return fn(c);
        }
    }
    if (target >= 0x600000000000ULL) {
        call_ind_slow(c, target);
        return;
    }
    gfn fn = find_guest_func(target);
    if (fn) {
        __attribute__((musttail)) return fn(c);
    }
    fn = tramp_cache_get(target);
    if (fn) {
        __attribute__((musttail)) return fn(c);
    }
    uint64_t resolved = follow_arxan_trampoline(target);
    if (resolved) {
        fn = find_guest_func(resolved);
        if (fn) {
            tramp_cache_put(target, fn);
            __attribute__((musttail)) return fn(c);
        }
    }
    call_ind_slow(c, target);
}

static char g_aot_fatal[256];
#ifdef __APPLE__
extern void PSAOTExit(unsigned code);
extern void PSAOTLogLine(const char *tag, const char *msg);
unsigned PSAOTLastFatal(char *out, unsigned capacity) {
    if (!capacity) return 0;
    out[0] = 0;
    core_lock();
    unsigned n = (unsigned)snprintf(out, capacity, "%s", g_aot_fatal);
    core_unlock();
    return n < capacity ? n : capacity - 1u;
}
#endif

static void aot_fatal(CPU *c, const char *msg) {
    core_lock();
    if (!g_aot_fatal[0]) snprintf(g_aot_fatal, sizeof g_aot_fatal, "%s", msg);
    core_unlock();
    PSRecompLog("[recomp] FATAL %s\n", msg);
#ifdef __APPLE__
    PSAOTLogLine("aot-fatal", msg);
    PSAOTExit(0xFA7A1u);
    if (c) {
        PSRecompThreadState *ts = PSRecompThread(c);
        if (ts && ts->has_exit_jb) {
            ts->has_exit_jb = 0;
            ts->exit_code = 0xFA7A1u;
            PS_LONGJMP(ts->exit_jb, 1);
        }
    }
#endif
    abort();
}

void call_ind_slow(CPU *c, uint64_t target) {
    if (resumes_native_caller(c, target)) return;
    // Fast-path synthetic host function & D3D11 COM thunk ranges before probing
    // guest function tables or the 96 KiB Arxan trampoline cache (avoids 2x LDAR).
    if (__builtin_expect(target >= 0x600000000000ULL, 1)) {
        if (target >= PS_RECOMP_HOSTFN_BASE &&
            target < PS_RECOMP_HOSTFN_BASE + 16ULL * (uint64_t)g_host_fn_count) {
            uint64_t idx = (target - PS_RECOMP_HOSTFN_BASE) / 16ULL;
            g_host_fns[idx].fn(c);
            c->rsp += 8;
            return;
        }
        if (PSRecompUnknownCall && PSRecompUnknownCall(c, target)) {
            return;
        }
    }
    gfn fn = find_guest_func(target);
    if (fn) {
        fn(c);
        return;
    }
    fn = tramp_cache_get(target);
    if (fn) {
        fn(c);
        return;
    }
    uint64_t resolved = follow_arxan_trampoline(target);
    if (resolved) {
        fn = find_guest_func(resolved);
        if (fn) {
            tramp_cache_put(target, fn);
            fn(c);
            return;
        }
    }
    if (PSRecompUnknownCall && PSRecompUnknownCall(c, target)) {
        return;
    }
    // Arxan obfuscated return: `lea rsp, [rsp+8]; jmp [rsp-8]` jumps to the
    // caller's mid-function return address instead of executing `ret`.
    if (is_call_return_site(target)) {
        return;
    }
    uint64_t ret0 = (c->rsp >= 0x10000ULL) ? rd64(c->rsp) : 0ULL;
    char msg[256];
    snprintf(msg, sizeof msg, "indirect call target 0x%llx (fn 0x%llx, ret 0x%llx, rcx 0x%llx, rsp 0x%llx)",
             (unsigned long long)target, (unsigned long long)c->fn,
             (unsigned long long)ret0, (unsigned long long)c->rcx,
             (unsigned long long)c->rsp);
    aot_fatal(c, msg);
}

void bad_insn(CPU *c, uint64_t addr, const char *what) {
    char msg[256];
    snprintf(msg, sizeof msg, "unsupported insn at 0x%llx: %s (fn 0x%llx)",
             (unsigned long long)addr, what, (unsigned long long)c->fn);
    aot_fatal(c, msg);
}

void bad_jump(CPU *c, uint64_t target, uint64_t from) {
    char msg[256];
    snprintf(msg, sizeof msg, "jump table miss 0x%llx -> 0x%llx (fn 0x%llx)",
             (unsigned long long)from, (unsigned long long)target, (unsigned long long)c->fn);
    aot_fatal(c, msg);
}

void missing_func(CPU *c, uint64_t target, uint64_t from) {
    gfn fn = find_guest_func(target);
    if (!fn) {
        uint64_t resolved = follow_arxan_trampoline(target);
        if (resolved) fn = find_guest_func(resolved);
    }
    if (fn) {
        fn(c);
        return;
    }
    char msg[256];
    snprintf(msg, sizeof msg, "call to untranslated 0x%llx from 0x%llx (fn 0x%llx)",
             (unsigned long long)target, (unsigned long long)from, (unsigned long long)c->fn);
    aot_fatal(c, msg);
}

void cpu_syscall_trap(CPU *c, uint64_t addr) {
    char msg[256];
    snprintf(msg, sizeof msg, "syscall/int at 0x%llx (fn 0x%llx)",
             (unsigned long long)addr, (unsigned long long)c->fn);
    aot_fatal(c, msg);
}

static const char *seen[1024];
static int seen_count;
#ifdef __APPLE__
unsigned PSAOTMissingImports(char *out,unsigned capacity) {
    unsigned used=0;
    if (capacity) out[0]=0;
    core_lock();
    for (int i=0;i<seen_count && used<capacity;i++) {
        int n=snprintf(out+used,capacity-used,"%s%s",i?", ":"",seen[i]);
        if (n<0 || (unsigned)n>=capacity-used) break;
        used+=(unsigned)n;
    }
    unsigned count=(unsigned)seen_count;
    core_unlock();
    return count;
}
#endif
void unimpl_import(CPU *c, const char *name) {
    core_lock();
    int found = 0;
    for (int i = 0; i < seen_count; i++) {
        if (seen[i] == name) { found = 1; break; }
    }
    if (!found && seen_count < 1024) seen[seen_count++] = name;
    core_unlock();
    if (!found) {
        PSRecompLog("[recomp] UNIMPL import %s (from fn 0x%llx)\n",name,(unsigned long long)c->fn);
    }
    c->rax = 0;
}

// ---------------- CPUID / x87 / SSE helpers ----------------

uint32_t PSRecompHostCpuCount(void) {
    static uint32_t cached = 0;
    if (cached) return cached;
    uint32_t n = 6u;
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    if (si.dwNumberOfProcessors > 0) n = (uint32_t)si.dwNumberOfProcessors;
#else
    long r = sysconf(_SC_NPROCESSORS_ONLN);
    if (r > 0) n = (uint32_t)r;
#endif
    if (n < 2u) n = 2u;
    if (n > 8u) n = 8u;
    cached = n;
    return n;
}

void cpu_cpuid(CPU *c) {
    uint32_t leaf = (uint32_t)c->rax;
    uint32_t sub = (uint32_t)c->rcx;
    (void)sub;
    if (leaf == 0) {
        c->rax = 0x0d;
        c->rbx = 0x756e6547u; // "Genu"
        c->rdx = 0x49656e69u; // "ineI"
        c->rcx = 0x6c65746eu; // "ntel"
    } else if (leaf == 1) {
        uint32_t ncpu = PSRecompHostCpuCount();
        c->rax = 0x000306c3u;
        c->rbx = (ncpu << 16) | 0x00000800u; // live logical CPUs, 64B cache line
        // SSE3, SSSE3, SSE4.1, SSE4.2, POPCNT, CMPXCHG16B
        c->rcx = (1u << 0) | (1u << 9) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 23);
        // FPU, TSC, MSR, PAE, CX8, CMOV, FXSR, SSE, SSE2
        c->rdx = (1u << 0) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 15) |
                 (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
    } else if (leaf == 0x80000000u) {
        c->rax = 0x80000004u;
        c->rbx = c->rcx = c->rdx = 0;
    } else if (leaf == 0x80000001u) {
        c->rax = c->rbx = c->rcx = 0;
        c->rdx = (1u << 29) | (1u << 20) | (1u << 11); // LM, NX, SYSCALL
    } else {
        c->rax = c->rbx = c->rcx = c->rdx = 0;
    }
}

double rd80(uint64_t a) {
    uint64_t mant = rd64(a);
    uint16_t exp_sign = rd16(a + 8);
    int sign = (exp_sign >> 15) & 1;
    int exp = (exp_sign & 0x7fff) - 16383;
    if ((exp_sign & 0x7fff) == 0) return sign ? -0.0 : 0.0;
    if ((exp_sign & 0x7fff) == 0x7fff) return (mant & 0x7fffffffffffffffULL) ? NAN : (sign ? -INFINITY : INFINITY);
    double val = ldexp((double)mant, exp - 63);
    return sign ? -val : val;
}

void wr80(uint64_t a, double v) {
    uint64_t bits;
    memcpy(&bits, &v, 8);
    uint16_t sign = (uint16_t)((bits >> 48) & 0x8000u);
    int exp = (int)((bits >> 52) & 0x7ffu);
    uint64_t frac = bits & 0x000fffffffffffffULL;
    if (exp == 0 && frac == 0) {
        wr64(a, 0);
        wr16(a + 8, sign);
    } else if (exp == 0x7ff) {
        wr64(a, frac ? 0xc000000000000000ULL : 0x8000000000000000ULL);
        wr16(a + 8, (uint16_t)(sign | 0x7fffu));
    } else {
        uint64_t mant = (1ULL << 63) | (frac << 11);
        uint16_t exp80 = (uint16_t)(sign | (uint16_t)(exp - 1023 + 16383));
        wr64(a, mant);
        wr16(a + 8, exp80);
    }
}

static double round_mode(double v, int rc) {
    switch (rc & 3) {
    case 0: return rint(v);
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}

double fpu_round(CPU *c, double v) { return round_mode(v, (c->fcw >> 10) & 3); }
double sse_round(CPU *c, double v) { return round_mode(v, (c->mxcsr >> 13) & 3); }

uint64_t PSRecompMonotonicNs(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t f = (uint64_t)freq.QuadPart;
    uint64_t t = (uint64_t)now.QuadPart;
    return (t / f) * 1000000000ULL + ((t % f) * 1000000000ULL) / f;
#elif defined(__APPLE__)
    typedef struct { uint32_t numer, denom; } PSMachTimebase;
    extern uint64_t mach_continuous_time(void);
    extern int mach_timebase_info(PSMachTimebase *info);
    static uint32_t numer = 0, denom = 0;
    if (__builtin_expect(!denom, 0)) {
        PSMachTimebase tb = {0, 0};
        if (mach_timebase_info(&tb) == 0 && tb.denom) {
            numer = tb.numer;
            denom = tb.denom;
        } else {
            numer = 125u;
            denom = 3u;
        }
    }
    uint64_t t = mach_continuous_time();
    if (__builtin_expect(numer == 125u && denom == 3u, 1)) {
        // Apple Silicon 24 MHz clock: native 64-bit UMULH (~4 cycles, zero __udivti3).
        return (t / 3ULL) * 125ULL + ((t % 3ULL) * 125ULL) / 3ULL;
    }
    if (numer == denom) return t;
    return (t / denom) * numer + ((t % denom) * numer) / denom;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

// ---------------- 128-bit div/mod helpers (for MSVC CRT & freestanding iOS) ----------------

static unsigned __int128 udivmod128(unsigned __int128 n, unsigned __int128 d, unsigned __int128 *rem) {
    if (d == 0) { if (rem) *rem = 0; return 0; }
    if (d > n) { if (rem) *rem = n; return 0; }
    uint64_t nhi = (uint64_t)(n >> 64);
    uint64_t dhi = (uint64_t)(d >> 64);
    if (nhi == 0 && dhi == 0) {
        uint64_t n64 = (uint64_t)n, d64 = (uint64_t)d;
        uint64_t q64 = n64 / d64;
        if (rem) *rem = n64 - q64 * d64;
        return q64;
    }
    int top = nhi ? (127 - __builtin_clzll(nhi)) : (63 - __builtin_clzll((uint64_t)n));
    unsigned __int128 q = 0, r = 0;
    for (int i = top; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= ((unsigned __int128)1u << i);
        }
    }
    if (rem) *rem = r;
    return q;
}

unsigned __int128 __udivti3(unsigned __int128 a, unsigned __int128 b) { return udivmod128(a, b, NULL); }
unsigned __int128 __umodti3(unsigned __int128 a, unsigned __int128 b) {
    unsigned __int128 r = 0;
    udivmod128(a, b, &r);
    return r;
}
__int128 __divti3(__int128 a, __int128 b) {
    int neg = (a < 0) ^ (b < 0);
    unsigned __int128 ua = a < 0 ? -(unsigned __int128)a : (unsigned __int128)a;
    unsigned __int128 ub = b < 0 ? -(unsigned __int128)b : (unsigned __int128)b;
    unsigned __int128 q = udivmod128(ua, ub, NULL);
    return neg ? -(__int128)q : (__int128)q;
}
__int128 __modti3(__int128 a, __int128 b) {
    int neg = a < 0;
    unsigned __int128 ua = a < 0 ? -(unsigned __int128)a : (unsigned __int128)a;
    unsigned __int128 ub = b < 0 ? -(unsigned __int128)b : (unsigned __int128)b;
    unsigned __int128 r = 0;
    udivmod128(ua, ub, &r);
    return neg ? -(__int128)r : (__int128)r;
}

// ---------------- Native CRT overrides (src/recomp/native.txt) ----------------

void ps_native_security_check_cookie(CPU *c) {
    (void)c;
}

void ps_native_memmove(CPU *c) {
    if (c->r8) memmove((void *)(uintptr_t)c->rcx, (const void *)(uintptr_t)c->rdx, (size_t)c->r8);
    c->rax = c->rcx;
}

void ps_native_memset(CPU *c) {
    if (c->r8) memset((void *)(uintptr_t)c->rcx, (int)(c->rdx & 0xffu), (size_t)c->r8);
    c->rax = c->rcx;
}

// ---------------- setjmp / C++ EH stubs ----------------

jmp_buf *rt_sj_prepare(CPU *c) { return &PSRecompThread(c)->dummy_jb; }
void rt_sj_resumed(CPU *c) { (void)c; }
jmp_buf *rt_eh_prepare(CPU *c) { return &PSRecompThread(c)->dummy_jb; }
void rt_eh_resumed(CPU *c) { (void)c; }

// ---------------- image mapping & CPU setup ----------------

#ifndef _WIN32
// Match the iOS host framework. A hint can fail or land elsewhere under
// ASLR. Never use MAP_FIXED against unowned memory.
static void *reserved_image;
static size_t reserved_size;
__attribute__((constructor)) static void reserve_guest_image(void) {
    void *want=(void *)(uintptr_t)gimage_base;
    reserved_size=(gimage_size+65535ull)&~65535ull;
    void *p=mmap(want,reserved_size,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0);
    if (p==want) reserved_image=p;
    else if (p!=MAP_FAILED) munmap(p,reserved_size);
}
#endif

#ifdef __APPLE__
// CommonCrypto SHA-256 ABI, with storage aligned and sized for CC_SHA256_CTX.
extern int CC_SHA256_Init(void *);
extern int CC_SHA256_Update(void *, const void *, unsigned);
extern int CC_SHA256_Final(unsigned char *, void *);
static int matches_generated_image(const void *headers) {
    uint64_t ctx[32];
    unsigned char hash[32];
    const char digits[]="0123456789abcdef";
    if (!CC_SHA256_Init(ctx) || !CC_SHA256_Update(ctx,headers,4096)) return 0;
    for (int i=0;i<ngsections;i++) {
        const GSection *sec=&gsections[i];
        if (!CC_SHA256_Update(ctx,(const void *)(uintptr_t)sec->va,
                sec->fsize < sec->vsize ? sec->fsize : sec->vsize)) return 0;
    }
    if (!CC_SHA256_Final(hash,ctx)) return 0;
    for (unsigned i=0;i<32;i++)
        if (gimage_sha256[2*i]!=digits[hash[i]>>4] || gimage_sha256[2*i+1]!=digits[hash[i]&15]) return 0;
    return 1;
}
#endif

#ifdef __APPLE__
int PSRecompReserveImage(void) {
    if (!reserved_image) reserve_guest_image();
    return reserved_image!=NULL;
}
#endif
void PSRecompResetImage(void) {
    core_lock();
    g_aot_fatal[0] = '\0';
    seen_count = 0;
    g_has_steam = 0;
    memset(&g_steam, 0, sizeof g_steam);
    core_unlock();
#ifdef __APPLE__
    if (reserved_image && reserved_size) {
        // Re-map anonymous PROT_NONE in place: returns all dirty EXE pages to iOS
        // while preserving the exact 0x140000000 VA reservation for the next launch.
        void *p = mmap(reserved_image, reserved_size, PROT_NONE,
                       MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        if (p == MAP_FAILED) mprotect(reserved_image, reserved_size, PROT_NONE);
    }
#endif
}
int PSRecompLoadImage(const char *exe_path) {
    FILE *f = fopen(exe_path, "rb");
    if (!f) {
        PSRecompLog("[recomp] cannot open %s\n", exe_path);
        return 0;
    }
    size_t map_size = (size_t)((gimage_size + 0xffffULL) & ~0xffffULL);
    void *base = NULL;
#ifdef _WIN32
    base = VirtualAlloc((void *)(uintptr_t)gimage_base, map_size,
                        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!base) {
        PSRecompLog("[recomp] VirtualAlloc(0x%llx, 0x%zx) failed (err=%lu)\n",
                    (unsigned long long)gimage_base, map_size, (unsigned long)GetLastError());
        fclose(f);
        return 0;
    }
#else
    if (!reserved_image) reserve_guest_image();
    base=reserved_image;
    if (!base || map_size!=reserved_size || mprotect(base,map_size,PROT_READ|PROT_WRITE)!=0) {
        PSRecompLog("[recomp] mmap(0x%llx, 0x%zx) failed\n",
                    (unsigned long long)gimage_base, map_size);
        fclose(f);
        return 0;
    }
#endif
    // Fresh anonymous mappings and MEM_COMMIT are zero-filled on demand.
    // Avoid dirtying each unused guest page before reading the executable.
    // Load PE headers (first 0x1000 bytes).
    if (fread(base, 1, 0x1000, f) != 0x1000) {
        PSRecompLog("[recomp] short read on PE headers\n");
        fclose(f);
        return 0;
    }

    // Load all PE sections into their exact virtual addresses.
    for (int i = 0; i < ngsections; i++) {
        const GSection *s = &gsections[i];
        if (!s->fsize) continue;
        if (fseek(f, (long)s->fo, SEEK_SET) != 0) {
            PSRecompLog("[recomp] fseek failed for section %s\n", s->name);
            fclose(f);
            return 0;
        }
        uint8_t *dst = (uint8_t *)(uintptr_t)s->va;
        size_t got = fread(dst, 1, s->fsize, f);
        if (got != s->fsize) {
            PSRecompLog("[recomp] short read for section %s (%zu/%u)\n", s->name, got, s->fsize);
            fclose(f);
            return 0;
        }
    }
    fclose(f);

#ifdef __APPLE__
    if (!matches_generated_image(base)) return 0;
#endif
    // Populate ALL IAT slots (.idata AND .rdata mirror!) with synthetic host function pointers.
    for (int i = 0; i < ngimports; i++) {
        uint64_t addr = PSRecompHostFn(gimports[i].fn, gimports[i].name);
        wr64(gimports[i].slot, addr);
    }

    if (!PSRecompInstallDisplay()) return 0;
    PSRecompLog("[recomp] mapped %s at 0x%llx (%u sections, %d IAT slots, %d funcs, entry 0x%llx)\n",
                exe_path, (unsigned long long)gimage_base, (unsigned)ngsections,
                ngimports, ngfuncs, (unsigned long long)gentry);
    return 1;
}

static _Atomic uint32_t g_next_tid = 1001;
static _Thread_local CPU *g_tls_cpu = NULL;

CPU *PSRecompCurrentCPU(void) {
    return g_tls_cpu;
}

void PSRecompClearCurrentCPU(void) {
    g_tls_cpu = NULL;
}

CPU *PSRecompCreateCPU(size_t stack_bytes) {
    if (stack_bytes < (1u << 20)) stack_bytes = (8u << 20);
    CPU *c = (CPU *)calloc(1, sizeof(CPU));
    uint8_t *stack = (uint8_t *)calloc(1, stack_bytes);
    PSRecompThreadState *ts = (PSRecompThreadState *)calloc(1, sizeof(PSRecompThreadState));
    if (!c || !stack || !ts) {
        free(c); free(stack); free(ts);
        return NULL;
    }

    ts->tid = atomic_fetch_add(&g_next_tid, 1u);
    c->stack_lo = (uint64_t)(uintptr_t)stack;
    c->stack_hi = c->stack_lo + stack_bytes;
    c->rsp = (c->stack_hi - 0x100) & ~15ULL;
    c->mxcsr = 0x1f80;
    c->fcw = 0x037f;

    // Minimal Win64 TEB layout at gs:[offset]:
    //   0x00: ExceptionList (-1)
    //   0x08: StackBase (high)
    //   0x10: StackLimit (low)
    //   0x30: Self (TEB*)
    //   0x40: ProcessId
    //   0x48: ThreadId
    //   0x58: ThreadLocalStoragePointer
    //   0x60: ProcessEnvironmentBlock (PEB*)
    uint64_t teb_va = (uint64_t)(uintptr_t)ts->teb;
    uint64_t peb_va = (uint64_t)(uintptr_t)ts->peb;
    wr64(teb_va + 0x00, ~0ULL);
    wr64(teb_va + 0x08, c->stack_hi);
    wr64(teb_va + 0x10, c->stack_lo);
    wr64(teb_va + 0x30, teb_va);
    wr64(teb_va + 0x40, 1000);
    wr64(teb_va + 0x48, ts->tid);
    wr64(teb_va + 0x60, peb_va);
    // PEB: ImageBaseAddress at +0x10, ProcessHeap at +0x30, OSMajorVersion at +0x118
    wr64(peb_va + 0x10, gimage_base);
    wr64(peb_va + 0x30, 0x00001000ULL);
    wr32(peb_va + 0x118, 10); // Windows 10
    wr32(peb_va + 0x11c, 0);

    c->gsbase = teb_va;
    c->thread = ts;
    return c;
}

void PSRecompDestroyCPU(CPU *c) {
    if (!c) return;
    if (g_tls_cpu == c) g_tls_cpu = NULL;
    PSRecompThreadCleanup((PSRecompThreadState *)c->thread);
    free((void *)(uintptr_t)c->stack_lo);
    free(c->thread);
    free(c);
}

uint64_t PSRecompGuestCall(CPU *c, uint64_t addr, int nargs, const uint64_t *args) {
    CPU *prev_cpu = g_tls_cpu;
    g_tls_cpu = c;
    if (nargs > 0) c->rcx = args[0];
    if (nargs > 1) c->rdx = args[1];
    if (nargs > 2) c->r8 = args[2];
    if (nargs > 3) c->r9 = args[3];
    // Win64 shadow space, then argument five and up. Preserve the existing
    // minimum frame size and align before pushing the return sentinel.
    uint64_t frame = nargs > 5 ? (uint64_t)nargs * 8 : 0x28;
    c->rsp = (c->rsp - frame) & ~15ULL;
    for (int i = 4; i < nargs; ++i) wr64(c->rsp + 8ULL * i, args[i]);
    PUSH(c, 0xdead0001ULL);
    call_ind(c, addr);
    g_tls_cpu = prev_cpu;
    return c->rax;
}

void PSRecompInit(const char *game_dir, const PSRecompSteamInfo *steam) {
    if (game_dir) {
        snprintf(g_game_dir, sizeof g_game_dir, "%s", game_dir);
    }
    if (steam) {
        g_steam = *steam;
        g_has_steam = 1;
    } else {
        g_has_steam = 0;
    }
    (void)PSRecompMonotonicNs();
    init_fast_table();
    PSRecompWin32Init();
}
