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

// Small, fixed-size comparisons. Freestanding Clang emits a call for memcmp,
// but can combine these unaligned loads into paired or vector loads.
static inline int ps_bytes_equal(const void *lhs, const void *rhs, size_t n) {
    const uint8_t *a = (const uint8_t *)lhs, *b = (const uint8_t *)rhs;
    uint64_t diff = 0;
    size_t i = 0;
    for (; n - i >= 8; i += 8) {
        uint64_t x, y;
        __builtin_memcpy(&x, a + i, sizeof x);
        __builtin_memcpy(&y, b + i, sizeof y);
        diff |= x ^ y;
    }
    for (; i < n; ++i) diff |= a[i] ^ b[i];
    return diff == 0;
}

// Compare two 16-byte constant registers at a time. Copy from the first
// differing block and leave identical buffers untouched, including partial updates.
static inline int ps_update_bytes(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n >= 32) {
        if (!ps_bytes_equal(d, s, 32)) goto copy;
        d += 32;
        s += 32;
        n -= 32;
    }
    if (n >= 16) {
        if (!ps_bytes_equal(d, s, 16)) goto copy;
        d += 16;
        s += 16;
        n -= 16;
    }
    while (n && *d == *s) {
        ++d;
        ++s;
        --n;
    }
    if (!n) return 0;
copy:
    __builtin_memcpy(d, s, n);
    return 1;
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
