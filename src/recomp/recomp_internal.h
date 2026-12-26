// Shared internal helpers, synchronization primitives, handle table, and
// cross-module hooks for src/recomp/recomp_*.c.
#ifndef PEAKSOULS_RECOMP_INTERNAL_H
#define PEAKSOULS_RECOMP_INTERNAL_H

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <direct.h>
#ifndef strncasecmp
#define strncasecmp _strnicmp
#endif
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
#include "d3d11_com_bridge.h"
#include "scholar_ui.h"
#include "scholar_camera.h"
#include "scholar_input.h"
#include "metal_temporal.h"
#include "../graphics/ps_lock.h"
#include "../graphics/ps_mem.h"
#ifdef __APPLE__
#include "recomp_ios.h"
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);
extern uint64_t mach_continuous_time(void);
extern int pthread_set_qos_class_self_np(unsigned int qos_class, int relative_priority);
#else
static inline int PSAOTCancelled(void) { return 0; }
#endif

#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// ---------------- Win64 stack argument helpers ----------------
static inline uint64_t arg5(const CPU *c)  { return rds64(c->rsp + 0x28); }
static inline uint64_t arg6(const CPU *c)  { return rds64(c->rsp + 0x30); }
static inline uint64_t arg7(const CPU *c)  { return rds64(c->rsp + 0x38); }
static inline uint64_t arg8(const CPU *c)  { return rds64(c->rsp + 0x40); }

static inline uint32_t *cur_last_error(const CPU *c) { return &PSRecompThread(c)->last_error; }
static inline uint32_t  cur_tid(const CPU *c)        { return PSRecompThread(c)->tid; }
static inline uint64_t  host_monotonic_ns(void)      { return PSRecompMonotonicNs(); }

// ---------------- UTF-16 <-> UTF-8 helpers ----------------
static inline size_t w16_to_utf8(uint64_t src_va, char *dst, size_t cap) {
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

static inline size_t utf8_to_w16(const char *src, uint64_t dst_va, size_t max_units) {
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

static inline void cstr_lower(const char *src, char *dst, size_t cap) {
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
static inline int ps_cond_wait_ns(PSCond *cv, PSMutex *m, uint64_t ns) {
    DWORD ms = (ns == UINT64_MAX) ? INFINITE : (DWORD)((ns + 999999ULL) / 1000000ULL);
    return SleepConditionVariableCS(cv, m, ms) != 0;
}
#else
typedef pthread_mutex_t PSMutex;
typedef pthread_cond_t PSCond;
static inline void ps_mutex_init(PSMutex *m) { pthread_mutex_init(m, NULL); }
static inline void ps_mutex_destroy(PSMutex *m) { pthread_mutex_destroy(m); }
static inline void ps_mutex_lock(PSMutex *m) { pthread_mutex_lock(m); }
static inline int  ps_mutex_trylock(PSMutex *m) { return pthread_mutex_trylock(m) == 0; }
static inline void ps_mutex_unlock(PSMutex *m) { pthread_mutex_unlock(m); }
static inline void ps_cond_init(PSCond *cv) { pthread_cond_init(cv, NULL); }
static inline void ps_cond_destroy(PSCond *cv) { pthread_cond_destroy(cv); }
static inline void ps_cond_signal(PSCond *cv) { pthread_cond_signal(cv); }
static inline void ps_cond_broadcast(PSCond *cv) { pthread_cond_broadcast(cv); }
static inline int ps_cond_wait_ns(PSCond *cv, PSMutex *m, uint64_t ns) {
    if (ns == UINT64_MAX) {
        pthread_cond_wait(cv, m);
        return 1;
    }
#ifdef __APPLE__
    struct timespec rel;
    rel.tv_sec = (time_t)(ns / 1000000000ULL);
    rel.tv_nsec = (long)(ns % 1000000000ULL);
    return pthread_cond_timedwait_relative_np(cv, m, &rel) == 0;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint64_t abs_ns = (uint64_t)tv.tv_sec * 1000000000ULL + (uint64_t)tv.tv_usec * 1000ULL + ns;
    struct timespec ts;
    ts.tv_sec = (time_t)(abs_ns / 1000000000ULL);
    ts.tv_nsec = (long)(abs_ns % 1000000000ULL);
    return pthread_cond_timedwait(cv, m, &ts) == 0;
#endif
}
#endif

#ifdef __APPLE__
static inline void ps_apply_win32_priority(int prio) {
    // Cap guest threads at USER_INITIATED (0x19) so XNU schedules on P-cores
    // without forcing max-voltage CLPC UI-animation turbo boost, and keep
    // BELOW_NORMAL (-1) workers at DEFAULT so asset decompression isn't exiled
    // to E-cores while the main thread blocks on their events.
    unsigned int qos = 0x15u;
    if (prio >= 1) qos = 0x19u;
    else if (prio >= -1) qos = 0x15u;
    else if (prio == -2) qos = 0x11u;
    else qos = 0x09u;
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

static inline void ps_exit_if_cancelled(CPU *c) {
    if (PSAOTCancelled() && c && c->thread && PSRecompThread(c)->has_exit_jb) {
        PSRecompThreadState *ts = PSRecompThread(c);
        ts->has_exit_jb = 0;
        ts->exit_code = 0;
        PS_LONGJMP(ts->exit_jb, 1);
    }
}
#else
static inline void ps_apply_win32_priority(int prio) { (void)prio; }
static inline void ps_sync_thread_qos(PSRecompThreadState *ts) { (void)ts; }
static inline void ps_exit_if_cancelled(CPU *c) { (void)c; }
#endif

// ---------------- Handle table ----------------
enum {
    H_FREE = 0,
    H_FILE = 1,
    H_EVENT = 2,
    H_MUTEX = 3,
    H_SEMA = 4,
    H_THREAD = 5,
    H_FIND = 7,
    H_DIRECTORY = 8,
};

enum {
    PS_EV_MANUAL   = 0x10u,
    PS_EV_SIGNALED = 0x20u,
};

typedef struct GuestHandle {
    int kind;
    _Atomic uint32_t fast_state; // Single source of truth for H_EVENT: H_EVENT | PS_EV_MANUAL | PS_EV_SIGNALED
    FILE *fp;
    int fd;
    PSMutex *file_lock;
    int io_active;
    int close_pending;
    void *find;
    int writable;
    int overlapped;
    int signaled;     // Used by H_THREAD exit signaling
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
#define HANDLE_BASE 0x10000ULL

static inline int64_t file_seek64(FILE *fp, int64_t off, int whence) {
#ifdef _WIN32
    if (_fseeki64(fp, off, whence) != 0) return -1;
    return _ftelli64(fp);
#else
    if (fseeko(fp, (off_t)off, whence) != 0) return -1;
    return (int64_t)ftello(fp);
#endif
}

// ---------------- Shared runtime state across recomp_*.c ----------------
enum { WAIT_HANDLES = 1, WAIT_CS, WAIT_D3D };

extern PSMutex g_sync_lock;
extern PSCond  g_sync_cond;
extern PSFastLock g_d3d_lock;

extern _Atomic uint32_t g_perf_focus_tid;
extern _Atomic uint64_t g_perf_main_wait_ns, g_perf_main_wait_calls;
extern _Atomic uint64_t g_perf_main_cs_ns, g_perf_main_cs_contended;
extern _Atomic uint64_t g_perf_io_ns, g_perf_io_reads, g_perf_io_writes;
extern _Atomic uint64_t g_perf_read_bytes, g_perf_archive_bytes, g_perf_archive_ns;
extern _Atomic uint64_t g_perf_archive_hints, g_perf_main_d3d_wait_ns, g_perf_main_io_ns;

void ps_focus_blocked(uint64_t start, uint64_t fn, unsigned kind);
void ps_focus_resumed(uint64_t start);

// Sync, handle table, CS, TLS/FLS, and thread helpers (recomp_sync.c)
void ps_recomp_sync_init(void);
void ps_recomp_sync_reset(void);
void ps_stub_FlsAlloc(CPU *c);
void ps_stub_FlsGetValue(CPU *c);
void ps_stub_FlsSetValue(CPU *c);
void ps_stub_FlsFree(CPU *c);
void ps_stub_InitializeCriticalSectionEx(CPU *c);
void ps_stub_CreateEventExW(CPU *c);
void ps_stub_CreateSemaphoreExW(CPU *c);

uint64_t ps_alloc_handle_locked(int kind);
GuestHandle *ps_get_handle_locked(uint64_t h);
static inline void ps_event_init_locked(GuestHandle *gh, int manual, int signaled) {
    gh->manual_reset = manual != 0;
    uint32_t v = (uint32_t)H_EVENT | (manual ? PS_EV_MANUAL : 0u) | (signaled ? PS_EV_SIGNALED : 0u);
    atomic_store_explicit(&gh->fast_state, v, memory_order_release);
}
static inline void ps_event_set_locked(GuestHandle *gh) {
    atomic_fetch_or_explicit(&gh->fast_state, PS_EV_SIGNALED, memory_order_release);
}
static inline void ps_event_reset_locked(GuestHandle *gh) {
    atomic_fetch_and_explicit(&gh->fast_state, ~PS_EV_SIGNALED, memory_order_acq_rel);
}
static inline void ps_event_close_locked(GuestHandle *gh) {
    atomic_store_explicit(&gh->fast_state, 0u, memory_order_release);
}
static inline int ps_event_is_signaled(const GuestHandle *gh) {
    return (atomic_load_explicit(&gh->fast_state, memory_order_acquire) & PS_EV_SIGNALED) != 0u;
}
static inline int ps_event_try_acquire(GuestHandle *gh) {
    uint32_t st = atomic_load_explicit(&gh->fast_state, memory_order_acquire);
    if (!(st & PS_EV_SIGNALED)) return 0;
    if (st & PS_EV_MANUAL) return 1;
    return atomic_compare_exchange_strong_explicit(
        &gh->fast_state, &st, st & ~PS_EV_SIGNALED,
        memory_order_acq_rel, memory_order_acquire);
}
void ps_set_guest_thread_name(CPU *c, uint32_t target_tid, const char *name);
enum { PS_WAKE_BATCH_MAX = 16 };
unsigned ps_notify_handle_collect_locked(uint64_t handle, PSCond *out[PS_WAKE_BATCH_MAX]);
static inline void ps_signal_collected(PSCond *const *list, unsigned n) {
    for (unsigned i = 0; i < n; ++i) ps_cond_signal(list[i]);
}

#define FILETIME_EPOCH 116444736000000000ULL

void I_kernel32_dll_ResetEvent(CPU *c);
void I_kernel32_dll_SetEvent(CPU *c);
void I_kernel32_dll_CloseHandle(CPU *c);
void I_kernel32_dll_WaitForSingleObject(CPU *c);
void I_kernel32_dll_WaitForMultipleObjects(CPU *c);
void I_kernel32_dll_ExitThread(CPU *c);
void ps_native_win32_event_wait(CPU *c);

uint64_t ps_heap_alloc(size_t sz, int zero);
int ps_heap_free(uint64_t ptr);

// File services (recomp_files.c)
typedef struct PSFileResources {
    FILE *fp;
    int fd;
    PSMutex *file_lock;
    uint8_t *ra_buf;
} PSFileResources;

static inline PSFileResources ps_detach_file_resources_locked(GuestHandle *gh) {
    PSFileResources res = { gh->fp, gh->fd, gh->file_lock, gh->ra_buf };
    gh->fp = NULL;
    gh->file_lock = NULL;
    gh->ra_buf = NULL;
    gh->ra_len = 0;
    gh->fd = -1;
    gh->close_pending = 0;
    return res;
}

void ps_destroy_file_resources(PSFileResources res);
void ps_search_close(void *find);
int ps_resolve_guest_path(const char *guest, char *out, size_t cap);
int64_t ps_seek_guest_file(GuestHandle *gh, int64_t delta, int whence);
unsigned ps_archive_hint(GuestHandle *gh, size_t got, uint64_t *offset);

// Input & Windowing (recomp_input.c)
void ps_recomp_input_init(void);
void ps_recomp_init_window(void);

// Steamworks (recomp_steam.c)
void ps_recomp_steam_init(void);
void ps_recomp_steam_reset(void);

// D3D11 / DXGI COM bridge (recomp_d3d_bridge.c)
extern PSD3D11Runtime *g_d3d_rt_ptr;
extern PSD3D11ComBridge g_d3d_bridge;
extern uint8_t *g_d3d_obj_mem;
extern uint8_t *g_d3d_vtbl_mem;
extern int g_d3d_com_mapped;
void ps_recomp_d3d_init(void);
void ps_recomp_d3d_reset(void);
int ps_recomp_d3d_unknown_call(CPU *c, uint64_t target);

#endif
