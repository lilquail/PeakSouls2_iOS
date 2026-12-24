// Freestanding memory and format helpers shared across src/graphics and MetalD3D11.
#ifndef PEAKSOULS_PS_MEM_H
#define PEAKSOULS_PS_MEM_H

#include <stddef.h>
#include <stdint.h>

static inline void ps_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; ++i) p[i] = 0;
}

static inline void ps_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

// True for DXGI BC1/BC2/BC3 (typeless, unorm, unorm_srgb): formats 70..78.
static inline int ps_is_bc_format(uint32_t dxgi_fmt) {
    return dxgi_fmt >= 70u && dxgi_fmt <= 78u;
}

#endif
