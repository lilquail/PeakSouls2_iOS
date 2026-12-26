#pragma once
#include <stdint.h>

// Shared little-endian, hex, string, and bounded protobuf wire helpers for src/drm/*.
// Schema: SteamDatabase/Protobufs, steam/steammessages_auth.steamclient.proto.
// Never retain response bodies, account names, codes or session credentials.
typedef struct { const uint8_t *p; unsigned n; } Input;
typedef struct { unsigned key, wire; uint64_t value; Input bytes; } Field;
typedef struct { uint8_t *p; unsigned n, cap; } WireOut;

static inline uint16_t ps_le16(const uint8_t *p) {
    uint16_t v; __builtin_memcpy(&v, p, 2); return v;
}
static inline uint32_t ps_le32(const uint8_t *p) {
    uint32_t v; __builtin_memcpy(&v, p, 4); return v;
}
static inline uint64_t ps_le64(const uint8_t *p) {
    uint64_t v; __builtin_memcpy(&v, p, 8); return v;
}
static inline void ps_put32(uint8_t *p, uint32_t v) {
    __builtin_memcpy(p, &v, 4);
}
static inline void ps_put64(uint8_t *p, uint64_t v) {
    __builtin_memcpy(p, &v, 8);
}

static inline int ps_hex_nibble(unsigned c, int allow_upper) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (allow_upper && c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static inline int ps_streq(const char *a, const char *b) {
    return !__builtin_strcmp(a, b);
}
static inline int ps_streq_ci(const uint8_t *a, const char *b) {
    for (unsigned i = 0;; i++) {
        unsigned x = a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static inline int ps_streq_n(const uint8_t *buf, unsigned max, const char *s) {
    for (unsigned i = 0; i < max; i++) {
        if (buf[i] != (unsigned char)s[i]) return 0;
        if (!s[i]) return 1;
    }
    return 0;
}
static inline int ps_bytes_eq(Input b, const char *s) {
    return b.n == __builtin_strlen(s) && !__builtin_memcmp(b.p, s, b.n);
}

static inline int varint(Input *in, uint64_t *v) {
    *v = 0;
    for (unsigned shift = 0; shift < 64 && in->n; shift += 7) {
        unsigned b = *in->p++;
        --in->n;
        if (shift == 63 && b > 1) return 0;
        *v |= (uint64_t)(b & 127) << shift;
        if (!(b & 128)) return 1;
    }
    return 0;
}

static inline int field(Input *in, Field *f) {
    uint64_t tag, n;
    *f = (Field){0};
    if (!varint(in, &tag) || tag < 8 || tag > UINT32_MAX) return 0;
    f->key = (unsigned)(tag >> 3);
    f->wire = tag & 7;
    if (!f->wire) return varint(in, &f->value);
    if (f->wire == 2) {
        if (!varint(in, &n)) return 0;
    } else if (f->wire == 1 || f->wire == 5) n = f->wire == 1 ? 8 : 4;
    else return 0;
    if (n > in->n) return 0;
    f->bytes = (Input){in->p, (unsigned)n};
    in->p += n;
    in->n -= (unsigned)n;
    return 1;
}

static inline int wire_raw(WireOut *w, const void *p, unsigned n) {
    if (!p || n > w->cap - w->n) return 0;
    __builtin_memcpy(w->p + w->n, p, n);
    w->n += n;
    return 1;
}
static inline int wire_varint(WireOut *w, uint64_t v) {
    do {
        uint8_t c = (uint8_t)((v & 127) | (v >= 128 ? 128 : 0));
        if (!wire_raw(w, &c, 1)) return 0;
        v >>= 7;
    } while (v);
    return 1;
}
static inline int wire_u64(WireOut *w, unsigned k, uint64_t v) {
    return wire_varint(w, (uint64_t)k * 8) && wire_varint(w, v);
}
static inline int wire_fixed64(WireOut *w, unsigned k, uint64_t v) {
    return wire_varint(w, (uint64_t)k * 8 + 1) && wire_raw(w, &v, 8);
}
static inline int wire_bytes(WireOut *w, unsigned k, const void *p, unsigned n) {
    return wire_varint(w, (uint64_t)k * 8 + 2) && wire_varint(w, n) && wire_raw(w, p, n);
}
static inline int wire_str(WireOut *w, unsigned k, const char *s) {
    return wire_bytes(w, k, s, (unsigned)__builtin_strlen(s));
}
