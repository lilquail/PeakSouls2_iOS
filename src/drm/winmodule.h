#pragma once
#include <stdint.h>

// Fixed guest range of the original PE32+ module built by winmodule.py.
// Addresses in this range never identify host code or host memory.
#define PS_KERNEL_BASE 0x7ff900000000ULL
#define PS_MODULE_STRIDE 0x10000000ULL
enum { PS_K32, PS_CRT, PS_ADVAPI, PS_SHELL, PS_KERNELBASE, PS_NTDLL, PS_PSAPI, PS_WS2, PS_USER32, PS_MODULE_COUNT };
static inline uint64_t PSModuleBase(unsigned i) {
    return PS_KERNEL_BASE+i*PS_MODULE_STRIDE;
}
enum { PS_KERNEL_BYTES=0x3000, PS_MODULE_NAME=64 };
extern const uint8_t PSKernelImage[PS_MODULE_COUNT*PS_KERNEL_BYTES];
uint64_t PSModuleExport(unsigned id,const char *name);

uint64_t PSKernelExport(const char *name);
