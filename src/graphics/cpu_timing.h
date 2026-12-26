#pragma once
#include <stdint.h>

#if defined(__APPLE__) && __has_include(<time.h>)
#include <time.h>
static inline uint64_t PSCPUTimeNS(clockid_t clock) {
    struct timespec t;
    if (clock_gettime(clock, &t)) return 0;
    return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}
#endif

static inline uint64_t PSCPUDelta(uint64_t start, uint64_t end) {
    return start && end > start ? end - start : 0;
}

// Each guest thread owns its counters until exit. Merge only once per thread.
typedef struct {
    uint64_t ns, yields, polls, waits, sleeps, imm_waits;
    uint64_t start_fn, wait_fn, wait_ret;
    uint32_t tid, wait_kind, wait_h;
    char     name[24];
} PSGuestCPU;

enum { PS_CPU_TOP = 3 };
typedef struct {
    uint64_t ns;
    unsigned finished;
    PSGuestCPU top[PS_CPU_TOP];
} PSGuestCPUTotals;

static inline void PSAccumulateGuestCPU(PSGuestCPUTotals *total, PSGuestCPU sample) {
    ++total->finished;
    total->ns += sample.ns;
    for (unsigned i = 0; i < PS_CPU_TOP; ++i) {
        if (sample.ns > total->top[i].ns) {
            PSGuestCPU old = total->top[i];
            total->top[i] = sample;
            sample = old;
        }
    }
}
