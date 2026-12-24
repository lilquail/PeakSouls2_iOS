#pragma once
#include <stdint.h>

// Monotonic totals sampled by the host at each successful Present.
typedef struct PSRecompPerfStats {
    uint64_t main_wait_ns, main_wait_calls;
    uint64_t main_cs_ns, main_cs_contended;
    uint64_t io_ns, io_reads, io_writes, read_bytes;
    uint64_t archive_bytes, archive_ns, archive_hints;
    uint64_t vm_ns, vm_calls;
    uint64_t fmod_ns, fmod_calls;
    uint64_t main_d3d_wait_ns, main_io_ns;
    uint32_t focus_tid;
} PSRecompPerfStats;
