#ifndef PEAKSOULS_METAL_CACHE_H
#define PEAKSOULS_METAL_CACHE_H
#include "d3d11_runtime.h"

// For small, CPU-written uniform data (up to Metal's 4 KiB inline limit),
// let Metal snapshot the bytes at encode time. Never use this for vertex/index buffers.
static inline int PSInlineConstants(const PSD3D11BufferDesc *d) {
    return d->BindFlags == PS_D3D_BIND_CB && d->ByteWidth && d->ByteWidth <= 4096 &&
           (d->ByteWidth & 15u) == 0 && !d->MiscFlags &&
           (d->Usage == PS_D3D_USAGE_DEFAULT || d->Usage == PS_D3D_USAGE_DYNAMIC);
}

// Metal objects live in parallel ARC arrays. All links are one-based, so
// zero-initialized tables are empty and slot zero is never a cache hit.
enum { PS_PSO_CACHE_MAX = 2048, PS_PSO_BUCKETS = 4096 };
typedef struct {
    PSHandleId vs, ps, layout, blend;
    uint32_t strides[15], rtv_fmt[PS_D3D11_MAX_RTV], dsv_fmt;
} PSPsoKey;

static inline void PSPsoSetInputs(PSPsoKey *key, PSHandleId layout, unsigned mask,
                                  const uint32_t *strides) {
    key->layout = layout;
    for (unsigned i = 0; i < 15; ++i)
        key->strides[i] = mask & (1u << i) ? strides[i] : 0;
}

typedef struct {
    PSPsoKey key;
    unsigned bucketNext, newer, older;
} PSPsoSlot;

typedef struct {
    PSPsoSlot slots[PS_PSO_CACHE_MAX + 1];
    unsigned heads[PS_PSO_BUCKETS], used, freeHead, newest, oldest;
    unsigned count, hits, builds, evictions;
} PSPsoCache;

static inline unsigned PSPsoBucket(const PSPsoKey *k) {
    uint32_t h = (k->vs * 16777619u ^ k->ps) * 16777619u ^ k->layout;
    h = (h * 16777619u ^ k->blend) * 16777619u ^ k->dsv_fmt;
    for (unsigned i = 0; i < 15; ++i)
        if (k->strides[i]) h = (h * 16777619u) ^ (k->strides[i] + (i << 16));
    for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i)
        if (k->rtv_fmt[i]) h = (h * 16777619u) ^ (k->rtv_fmt[i] + (i << 20));
    return (h ^ (h >> 16)) % PS_PSO_BUCKETS;
}

static inline void PSPsoUnlink(PSPsoCache *c, unsigned i) {
    PSPsoSlot *s = &c->slots[i];
    if (s->newer) c->slots[s->newer].older = s->older;
    else c->newest = s->older;
    if (s->older) c->slots[s->older].newer = s->newer;
    else c->oldest = s->newer;
}

static inline void PSPsoPromote(PSPsoCache *c, unsigned i) {
    c->slots[i].newer = 0;
    c->slots[i].older = c->newest;
    if (c->newest) c->slots[c->newest].newer = i;
    else c->oldest = i;
    c->newest = i;
}

static inline unsigned PSPsoFind(PSPsoCache *c, const PSPsoKey *key) {
    for (unsigned i = c->heads[PSPsoBucket(key)]; i; i = c->slots[i].bucketNext) {
        if (__builtin_memcmp(&c->slots[i].key, key, sizeof(*key))) continue;
        // Skip LRU promotion until the cache is full and evictions become possible.
        if (c->count == PS_PSO_CACHE_MAX && i != c->newest) {
            PSPsoUnlink(c, i);
            PSPsoPromote(c, i);
        }
        ++c->hits;
        return i;
    }
    return 0;
}

static inline void PSPsoRemove(PSPsoCache *c, unsigned i) {
    PSPsoSlot *s = &c->slots[i];
    unsigned *link = &c->heads[PSPsoBucket(&s->key)];
    while (*link != i) link = &c->slots[*link].bucketNext;
    *link = s->bucketNext;
    PSPsoUnlink(c, i);
    s->key.vs = 0;
    s->bucketNext = c->freeHead;
    c->freeHead = i;
    --c->count;
}

static inline int PSPsoUses(const PSPsoSlot *s, PSHandleId id) {
    const PSPsoKey *k = &s->key;
    return k->vs && (k->vs == id || k->ps == id || k->layout == id || k->blend == id);
}

// Called only after a miss and successful pipeline creation.
static inline unsigned PSPsoInsert(PSPsoCache *c, const PSPsoKey *key) {
    if (c->count == PS_PSO_CACHE_MAX) {
        PSPsoRemove(c, c->oldest);
        ++c->evictions;
    }
    unsigned i = c->freeHead;
    if (i) c->freeHead = c->slots[i].bucketNext;
    else i = ++c->used;
    unsigned b = PSPsoBucket(key);
    c->slots[i].key = *key;
    c->slots[i].bucketNext = c->heads[b];
    c->heads[b] = i;
    PSPsoPromote(c, i);
    ++c->count;
    ++c->builds;
    return i;
}

// Exact sizes preserve buffer copy bounds. Only completed command buffers
// may return storage. Bound both the number of objects and their byte sizes.
enum { PS_BUF_POOL_MAX = 12288, PS_BUF_BUCKETS = 1024,
       PS_BUF_POOL_BYTES = 64u << 20, PS_BUF_SINGLE_MAX = 2u << 20 };
typedef struct {
    unsigned heads[PS_BUF_BUCKETS], next[PS_BUF_POOL_MAX + 1], size[PS_BUF_POOL_MAX + 1];
    unsigned used, freeHead, bytes;
} PSBufferPool;

static inline unsigned PSBufferBucket(uint32_t size) {
    return (size * 2654435761u) >> 22;
}

static inline unsigned PSBufferReturn(PSBufferPool *p, unsigned size) {
    if (!size || size > PS_BUF_SINGLE_MAX || p->bytes + size > PS_BUF_POOL_BYTES) return 0;
    unsigned i = p->freeHead;
    if (i) p->freeHead = p->next[i];
    else if (p->used < PS_BUF_POOL_MAX) i = ++p->used;
    else return 0;
    unsigned b = PSBufferBucket(size);
    p->size[i] = size;
    p->bytes += size;
    p->next[i] = p->heads[b];
    p->heads[b] = i;
    return i;
}

static inline unsigned PSBufferTake(PSBufferPool *p, unsigned size) {
    unsigned *link = &p->heads[PSBufferBucket(size)];
    while (*link) {
        unsigned i = *link;
        if (p->size[i] == size) {
            *link = p->next[i];
            p->bytes -= size;
            p->next[i] = p->freeHead;
            p->freeHead = i;
            return i;
        }
        link = &p->next[i];
    }
    return 0;
}

// Separate slots for each stage and argument kind. A zero stamp means this
// encoder hasn't bound the argument. One means the D3D default or NULL.
typedef struct {
    uint64_t cb[2][PS_D3D11_MAX_CB], textures[2][PS_D3D11_MAX_SRV];
    uint64_t samplers[2][PS_D3D11_MAX_SAMPLER], vb[15];
    uint32_t offsets[15];
    uintptr_t pso, depth;
    uint64_t rsStamp;
    uint32_t stencilRef;
    float blendFactor[4];
    double vp[6];
    uint64_t scissor[4];
    uint8_t hasStencil, hasBlend, hasVp, hasScissor;
    unsigned skipped;
} PSEncoderBindings;

static inline int PSBindChanged(PSEncoderBindings *b, uint64_t *slot, uint64_t stamp) {
    if (*slot == stamp) {
        ++b->skipped;
        return 0;
    }
    *slot = stamp;
    return 1;
}

static inline int PSVertexBindChanged(PSEncoderBindings *b, unsigned i, uint64_t stamp, uint32_t offset) {
    if (b->offsets[i] != offset) {
        b->offsets[i] = offset;
        b->vb[i] = stamp;
        return 1;
    }
    return PSBindChanged(b, &b->vb[i], stamp);
}
#endif
