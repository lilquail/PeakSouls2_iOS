// Freestanding memory and format helpers shared across src/graphics and MetalD3D11.
#ifndef PEAKSOULS_PS_MEM_H
#define PEAKSOULS_PS_MEM_H

#include <stddef.h>
#include <stdint.h>

static inline void ps_zero(void *dst, size_t n) {
    if (n) __builtin_memset(dst, 0, n);
}

static inline void ps_copy(void *dst, const void *src, size_t n) {
    if (n) __builtin_memcpy(dst, src, n);
}

// Single-pass compare-and-copy for hot constant buffer updates: scans 8 bytes
// at a time and copies only from the first differing word, avoiding a second
// read pass over the matching prefix. Returns 1 if dst changed, 0 if identical.
static inline int ps_update_bytes(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i = 0;
    for (; i + 8u <= n; i += 8u) {
        uint64_t a, b;
        __builtin_memcpy(&a, d + i, 8u);
        __builtin_memcpy(&b, s + i, 8u);
        if (a != b) {
            __builtin_memcpy(d + i, s + i, n - i);
            return 1;
        }
    }
    for (; i < n; ++i) {
        if (d[i] != s[i]) {
            __builtin_memcpy(d + i, s + i, n - i);
            return 1;
        }
    }
    return 0;
}

// True for DXGI BC1/BC2/BC3 (typeless, unorm, unorm_srgb): formats 70..78.
static inline int ps_is_bc_format(uint32_t dxgi_fmt) {
    return dxgi_fmt >= 70u && dxgi_fmt <= 78u;
}

static inline unsigned char ps_ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static inline int ps_ascii_casecmp(const char *a, const char *b) {
    for (;;) {
        unsigned char ca = ps_ascii_lower((unsigned char)*a++);
        unsigned char cb = ps_ascii_lower((unsigned char)*b++);
        if (ca != cb || !ca) return (int)ca - (int)cb;
    }
}

static inline int ps_ascii_ncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = ps_ascii_lower((unsigned char)a[i]);
        unsigned char cb = ps_ascii_lower((unsigned char)b[i]);
        if (ca != cb || !ca) return (int)ca - (int)cb;
    }
    return 0;
}

#endif
