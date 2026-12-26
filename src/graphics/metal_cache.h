#ifndef PEAKSOULS_METAL_CACHE_H
#define PEAKSOULS_METAL_CACHE_H
#include "d3d11_runtime.h"
#include "ps_mem.h"

// CPU-written constant buffers (up to D3D11's 64 KiB max) are snapshotted into
// the current command buffer's 4 MiB shared staging slab instead of hitting the
// buffer pool lock on every skinning/scene update.
static inline int PSInlineConstants(const PSD3D11BufferDesc *d) {
    return d->BindFlags == PS_D3D_BIND_CB && d->ByteWidth && d->ByteWidth <= 65536 &&
           (d->ByteWidth & 15u) == 0 && !d->MiscFlags &&
           (d->Usage == PS_D3D_USAGE_DEFAULT || d->Usage == PS_D3D_USAGE_DYNAMIC);
}

enum { PS_STAGE_SLAB_BYTES = 4u << 20 };

// Texture uploads and constant snapshots can share a slab. Keep the next
// offset vector-aligned even when an upload ends on an odd byte.
static inline int PSStageReserve(uint32_t *used, uint32_t bytes, uint32_t *offset) {
    if (!bytes || bytes > PS_STAGE_SLAB_BYTES - *used) return 0;
    *offset = *used;
    *used += (bytes + 15u) & ~15u;
    return 1;
}

// Metal objects live in parallel ARC arrays. All links are one-based, so
// zero-initialized tables are empty and slot zero is never a cache hit.
// PSPsoKey uses canonical session-lifetime content IDs for vs, ps, layout, and
// blend rather than ephemeral D3D handles, so area reloads never evict or rebuild PSOs.
enum {
    PS_PSO_CACHE_MAX = 2048,
    PS_PSO_BUCKETS = 4096,
    PS_CANON_LAYOUT_MAX = 256,
    PS_CANON_BLEND_MAX = 256,
};
typedef struct {
    PSHandleId vs, ps, layout, blend;
    uint32_t strides[15], rtv_fmt[PS_D3D11_MAX_RTV], dsv_fmt, stencil_fmt;
} PSPsoKey;

static inline int PSSemanticEq(const char *a, const char *b) {
    for (unsigned i = 0; i < 32; ++i) {
        char x = a[i], y = b[i];
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
    return 0;
}

static inline int PSVelocityMeshSign(const PSDxbcShaderInfo *vs) {
    for (unsigned i = 0; i < vs->vs_input_count; ++i)
        if (PSSemanticEq(vs->vs_inputs[i].name, "BLENDWEIGHT")) return -1;
    return 1;
}

typedef struct {
    PSD3D11InputLayoutDesc items[PS_CANON_LAYOUT_MAX];
    unsigned count;
} PSLayoutCache;

// Each immutable vertex shader remembers its last canonical layout. Consecutive
// draws can change strides and buffers without repeating semantic matching.
typedef struct {
    uint32_t layout, mask;
} PSVertexStreams;

static inline unsigned PSPsoActiveInputMask(PSVertexStreams *streams, const PSLayoutCache *layouts,
                                            uint32_t layoutId,
                                            const PSDxbcShaderInfo *vs) {
    if (!layoutId || layoutId > layouts->count || !vs->vs_input_count) return 0;
    if (streams->layout == layoutId) return streams->mask;
    const PSD3D11InputLayoutDesc *layout = &layouts->items[layoutId - 1u];
    unsigned mask = 0;
    for (unsigned i = 0; i < layout->Count; ++i) {
        const PSD3D11InputElement *e = &layout->Elements[i];
        if (e->InputSlot >= 15) continue;
        for (unsigned j = 0; j < vs->vs_input_count; ++j) {
            const PSDxbcInputAttr *attr = &vs->vs_inputs[j];
            if (e->SemanticIndex == attr->semantic_index &&
                PSSemanticEq(e->SemanticName, attr->name)) {
                mask |= (1u << e->InputSlot);
                break;
            }
        }
    }
    *streams = (PSVertexStreams){layoutId, mask};
    return mask;
}

static inline void PSPsoSetInputs(PSPsoKey *key, PSHandleId layout, unsigned mask,
                                  const uint32_t *strides) {
    key->layout = layout;
    __builtin_memset(key->strides, 0, sizeof key->strides);
    for (mask &= 0x7fffu; mask; mask &= mask - 1u) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        key->strides[i] = strides[i];
    }
}

static inline uint32_t PSLayoutIntern(PSLayoutCache *c, const PSD3D11InputLayoutDesc *d) {
    if (!d || !d->Count) return 0;
    size_t elemBytes = (size_t)(d->Count <= 16 ? d->Count : 16) * sizeof(PSD3D11InputElement);
    for (unsigned i = 0; i < c->count; ++i) {
        if (c->items[i].Count == d->Count &&
            __builtin_memcmp(c->items[i].Elements, d->Elements, elemBytes) == 0)
            return i + 1u;
    }
    if (c->count >= PS_CANON_LAYOUT_MAX) return 0;
    PSD3D11InputLayoutDesc *dst = &c->items[c->count];
    __builtin_memset(dst, 0, sizeof(*dst));
    dst->Count = d->Count <= 16 ? d->Count : 16;
    __builtin_memcpy(dst->Elements, d->Elements, elemBytes);
    return ++c->count;
}

typedef struct {
    PSD3D11BlendDesc items[PS_CANON_BLEND_MAX];
    unsigned count;
} PSBlendCache;

static inline uint32_t PSBlendIntern(PSBlendCache *c, const PSD3D11BlendDesc *d) {
    if (!d) return 0;
    PSD3D11BlendDesc norm = {0};
    norm.AlphaToCoverageEnable = d->AlphaToCoverageEnable ? 1u : 0u;
    norm.IndependentBlendEnable = d->IndependentBlendEnable ? 1u : 0u;
    unsigned n = norm.IndependentBlendEnable ? PS_D3D11_MAX_RTV : 1u;
    for (unsigned i = 0; i < n; ++i) norm.RenderTarget[i] = d->RenderTarget[i];
    for (unsigned i = 0; i < c->count; ++i) {
        if (__builtin_memcmp(&c->items[i], &norm, sizeof(norm)) == 0)
            return i + 1u;
    }
    if (c->count >= PS_CANON_BLEND_MAX) return 0;
    c->items[c->count] = norm;
    return ++c->count;
}

typedef struct {
    PSPsoKey key;
    unsigned bucketNext, newer, older;
} PSPsoSlot;

typedef struct {
    PSPsoSlot slots[PS_PSO_CACHE_MAX + 1];
    unsigned heads[PS_PSO_BUCKETS], used, freeHead, newest, oldest, last;
    unsigned count, hits, builds, evictions;
} PSPsoCache;

static inline unsigned PSPsoBucket(const PSPsoKey *k) {
    uint32_t h = (k->vs * 16777619u ^ k->ps) * 16777619u ^ k->layout;
    h = (h * 16777619u ^ k->blend) * 16777619u ^ k->dsv_fmt;
    h = (h * 16777619u) ^ k->stencil_fmt;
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
    // Consecutive draws frequently use the same pipeline.
    unsigned last = c->last;
    if (last && !__builtin_memcmp(&c->slots[last].key, key, sizeof(*key))) {
        ++c->hits;
        return last;
    }
    for (unsigned i = c->heads[PSPsoBucket(key)]; i; i = c->slots[i].bucketNext) {
        if (__builtin_memcmp(&c->slots[i].key, key, sizeof(*key))) continue;
        // Skip LRU promotion until the cache is full and evictions become possible.
        if (c->count == PS_PSO_CACHE_MAX && i != c->newest) {
            PSPsoUnlink(c, i);
            PSPsoPromote(c, i);
        }
        c->last = i;
        ++c->hits;
        return i;
    }
    return 0;
}

static inline void PSPsoRemove(PSPsoCache *c, unsigned i) {
    if (c->last == i) c->last = 0;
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
    c->last = i;
    ++c->count;
    ++c->builds;
    return i;
}

// Exact sizes preserve buffer copy bounds. Only completed command buffers
// may return storage. Bound both the number of objects and their byte sizes.
enum { PS_BUF_POOL_MAX = 12288, PS_BUF_BUCKETS = 1024,
       PS_BUF_POOL_BYTES = 24u << 20, PS_BUF_SINGLE_MAX = 2u << 20 };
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
    uintptr_t cbBuf[2][PS_D3D11_MAX_CB];
    uint32_t offsets[15];
    uintptr_t pso, depth;
    uint64_t rsStamp;
    uint32_t stencilRef;
    float blendFactor[4];
    double vp[6];
    uint64_t scissor[4];
    float mipBias;
    uint8_t hasStencil, hasBlend, hasVp, hasScissor, hasMipBias;
    int8_t meshSign;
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

// A new encoder needs the first bind even when every bit is zero.
static inline int PSBindBytesChanged(PSEncoderBindings *b, uint8_t *valid, void *slot,
                                     const void *value, size_t bytes) {
    if (*valid && ps_bytes_equal(slot, value, bytes)) {
        ++b->skipped;
        return 0;
    }
    *valid = 1;
    ps_copy(slot, value, bytes);
    return 1;
}

enum { PS_BIND_UNCHANGED, PS_BIND_OFFSET, PS_BIND_BUFFER };

// Each write or rename issues a new stamp. Within one encoder a given
// stamp always refers to the same buffer and offset. Check it before
// looking up the backing storage or staging inline bytes.
static inline int PSCbNeedsBind(PSEncoderBindings *b, unsigned stage, unsigned i, uint64_t stamp) {
    if (b->cb[stage][i] != stamp) return 1;
    ++b->skipped;
    return 0;
}

static inline int PSCbRecordBind(PSEncoderBindings *b, unsigned stage, unsigned i,
                                 uint64_t stamp, uintptr_t bufPtr) {
    b->cb[stage][i] = stamp;
    if (bufPtr && b->cbBuf[stage][i] == bufPtr) {
        return PS_BIND_OFFSET;
    }
    b->cbBuf[stage][i] = bufPtr;
    return PS_BIND_BUFFER;
}

static inline int PSVertexBindChanged(PSEncoderBindings *b, unsigned i, uint64_t stamp, uint32_t offset) {
    if (b->vb[i] != stamp) {
        b->vb[i] = stamp;
        b->offsets[i] = offset;
        return PS_BIND_BUFFER;
    }
    if (b->offsets[i] != offset) {
        b->offsets[i] = offset;
        return PS_BIND_OFFSET;
    }
    ++b->skipped;
    return PS_BIND_UNCHANGED;
}
#endif
