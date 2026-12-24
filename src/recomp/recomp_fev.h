// parser for FMOD Designer FEV1 (0x00450000) RIFF containers.
// Supports both lightweight STRR-only synthetic FEVs (unit tests) and the full
// LGCY event/category/wavebank/sounddef graph used by Dark Souls II SotFS.
// Retains parsed metadata only; the caller may free the raw FEV buffer immediately.
#ifndef PS_RECOMP_FEV_H
#define PS_RECOMP_FEV_H

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../audio/audio_mixer.h"

typedef struct {
    char name[256];
    const uint8_t *offsets, *strings;
    uint32_t count, bytes;
    const uint8_t *lgcy;
    uint32_t lgcy_size;
    const uint8_t *eprp;
    uint32_t eprp_size;
} PSFev;

enum {
    PS_FEV_MAX_LAYERS = 4,
};

typedef struct {
    char name[32];
    float volume;
    float pitch;
} PSFevCategory;

typedef struct {
    uint16_t wb_idx;
    uint16_t subsound_idx;
    uint32_t weight;
    uint32_t length_ms;
} PSFevSdefEntry;

typedef struct {
    uint32_t first_entry;
    uint16_t entry_count;
    float volume;
    float vol_rand;
    float pitch;
    float pitch_rand;
} PSFevSdef;

typedef struct {
    char name[32];
    char category[32];
    float volume;
    float pitch;
    float pitch_rand;
    float vol_rand;
    float min_dist;
    float max_dist;
    float curve_min, curve_max; // range of the primary (distance) parameter
    float play_dist;
    float stop_dist;
    uint32_t priority;
    uint32_t max_playbacks;
    uint32_t max_behavior, rolloff;
    uint32_t fade_in_ms, fade_out_ms;
    int32_t return_type;
    int32_t no_hdr;
    uint16_t mode; // 0x08 = FMOD_2D, 0x10 = FMOD_3D
    uint16_t sdef_idx[PS_FEV_MAX_LAYERS];
    uint32_t curve_id[PS_FEV_MAX_LAYERS]; // one-based, 0 = no volume envelope
    uint8_t sdef_loop[PS_FEV_MAX_LAYERS]; // 0 = loop, 1 = oneshot, 2 = loop to end
    uint8_t layer_count;
    uint8_t oneshot;
    uint8_t has_play_dist;
    uint8_t has_stop_dist;
    uint8_t has_return_type;
    uint8_t has_no_hdr;
} PSFevEvent;

typedef struct {
    char name[256];
    char (*wavebanks)[64];
    uint8_t *wb_types; // 0 = stream (0x80), 1 = load into memory (0x200)
    uint32_t wb_count;
    PSFevCategory *cats;
    uint32_t cat_count, cat_cap;
    PSFevEvent *events;
    uint32_t event_count, event_cap;
    PsAudioDistanceCurve *curves;
    uint32_t curve_count, curve_cap;
    PSFevSdef *sdefs;
    uint32_t sdef_count;
    PSFevSdefEntry *entries;
    uint32_t entry_count, entry_cap;
} PSFevGraph;

static uint16_t fev_u16(const uint8_t *p) {
    uint16_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

static uint32_t fev_u32(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, sizeof value); // Both hosts are little-endian, FEV fields may be unaligned.
    return value;
}

static float fev_f32(const uint8_t *p) {
    float value;
    memcpy(&value, p, sizeof value);
    return value;
}

static int fev_strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static int fev_parse(PSFev *out, const uint8_t *data, size_t size) {
    memset(out, 0, sizeof *out);
    if (!data || size < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "FEV ", 4)) return 0;
    uint32_t riff = fev_u32(data + 4);
    if (riff < 4 || riff > size - 8) return 0;
    size_t end = 8ULL + riff;
    size_t pos = 12;
    while (pos < end) {
        if (end - pos < 8) return 0;
        const uint8_t *chunk = data + pos;
        uint32_t n = fev_u32(chunk + 4);
        pos += 8;
        if (n > end - pos) return 0;
        if (n >= 4 && !memcmp(chunk, "LIST", 4) && !memcmp(data + pos, "PROJ", 4)) {
            end = pos + n;
            pos += 4;
            break;
        }
        pos += (size_t)n + (n & 1);
    }
    while (pos < end) {
        if (end - pos < 8) return 0;
        const uint8_t *chunk = data + pos;
        uint32_t n = fev_u32(chunk + 4);
        pos += 8;
        if (n > end - pos) return 0;
        const uint8_t *p = data + pos;
        if (!memcmp(chunk, "PROP", 4)) {
            if (n < 5) return 0;
            uint32_t len = fev_u32(p);
            if (!len || len > n - 4 || len > sizeof out->name || p[3 + len]) return 0;
            memcpy(out->name, p + 4, len);
        } else if (!memcmp(chunk, "STRR", 4)) {
            if (n < 4) return 0;
            out->count = fev_u32(p);
            if (out->count > (n - 4) / 4) return 0;
            out->offsets = p + 4;
            out->strings = out->offsets + 4 * out->count;
            out->bytes = n - 4 - 4 * out->count;
        } else if (!memcmp(chunk, "LGCY", 4)) {
            out->lgcy = p;
            out->lgcy_size = n;
        } else if (!memcmp(chunk, "EPRP", 4)) {
            out->eprp = p;
            out->eprp_size = n;
        }
        pos += (size_t)n + (n & 1);
    }
    return out->name[0] != 0;
}

static const char *fev_strr(const PSFev *fev, uint32_t i) {
    if (!fev || i >= fev->count) return NULL;
    uint32_t offset = fev_u32(fev->offsets + i * 4);
    if (offset >= fev->bytes) return NULL;
    const char *s = (const char *)fev->strings + offset;
    size_t max_len = fev->bytes - offset;
    for (size_t k = 0; k < max_len; ++k) {
        if (s[k] == '\0') return s;
    }
    return NULL;
}

// Scholar's legacy STRR-only event filter (kept for unit tests without LGCY).
static const char *fev_event_key(const PSFev *fev, uint32_t i) {
    if (i >= fev->count) return NULL;
    uint32_t offset = fev_u32(fev->offsets + i * 4);
    if (offset > fev->bytes || fev->bytes - offset < 11) return NULL;
    const char *name = (const char *)fev->strings + offset;
    if (name[0] < 'a' || name[0] > 'z' || name[10]) return NULL;
    for (int j = 1; j < 10; ++j) if (name[j] < '0' || name[j] > '9') return NULL;
    return name;
}

// ---- Full FEV1 LGCY graph parser ----

typedef struct {
    const uint8_t *b;
    size_t p, n;
} FevReader;

static int fevr_u16(FevReader *r, uint16_t *out) {
    if (r->n - r->p < 2) return 0;
    *out = fev_u16(r->b + r->p);
    r->p += 2;
    return 1;
}

static int fevr_u32(FevReader *r, uint32_t *out) {
    if (r->n - r->p < 4) return 0;
    *out = fev_u32(r->b + r->p);
    r->p += 4;
    return 1;
}

static int fevr_f32(FevReader *r, float *out) {
    if (r->n - r->p < 4) return 0;
    *out = fev_f32(r->b + r->p);
    r->p += 4;
    return 1;
}

static int fevr_skip(FevReader *r, size_t n) {
    if (r->n - r->p < n) return 0;
    r->p += n;
    return 1;
}

static int fevr_lstr(FevReader *r, char *dst, size_t cap) {
    uint32_t len = 0;
    if (!fevr_u32(r, &len) || len > r->n - r->p) return 0;
    if (dst && cap) {
        size_t copy = len < cap - 1 ? len : cap - 1;
        memcpy(dst, r->b + r->p, copy);
        dst[copy] = '\0';
    }
    r->p += len;
    return 1;
}

static void fev_graph_free(PSFevGraph *g) {
    if (!g) return;
    free(g->wavebanks);
    free(g->wb_types);
    free(g->cats);
    free(g->events);
    free(g->curves);
    free(g->sdefs);
    free(g->entries);
    memset(g, 0, sizeof *g);
}

static int fev_push_cat(PSFevGraph *g, const PSFevCategory *c) {
    if (g->cat_count == g->cat_cap) {
        uint32_t ncap = g->cat_cap ? g->cat_cap * 2u : 16u;
        PSFevCategory *nc = (PSFevCategory *)realloc(g->cats, (size_t)ncap * sizeof(*nc));
        if (!nc) return 0;
        g->cats = nc;
        g->cat_cap = ncap;
    }
    g->cats[g->cat_count++] = *c;
    return 1;
}

static int fev_push_event(PSFevGraph *g, const PSFevEvent *e) {
    if (g->event_count == g->event_cap) {
        uint32_t ncap = g->event_cap ? g->event_cap * 2u : 64u;
        PSFevEvent *ne = (PSFevEvent *)realloc(g->events, (size_t)ncap * sizeof(*ne));
        if (!ne) return 0;
        g->events = ne;
        g->event_cap = ncap;
    }
    g->events[g->event_count++] = *e;
    return 1;
}

static int fev_push_entry(PSFevGraph *g, const PSFevSdefEntry *e) {
    if (g->entry_count == g->entry_cap) {
        uint32_t ncap = g->entry_cap ? g->entry_cap * 2u : 128u;
        PSFevSdefEntry *ne = (PSFevSdefEntry *)realloc(g->entries, (size_t)ncap * sizeof(*ne));
        if (!ne) return 0;
        g->entries = ne;
        g->entry_cap = ncap;
    }
    g->entries[g->entry_count++] = *e;
    return 1;
}

static int fev_read_cat_tree(FevReader *r, PSFevGraph *g, int depth) {
    if (depth > 32) return 0;
    PSFevCategory cat;
    memset(&cat, 0, sizeof cat);
    uint32_t max_pb = 0, beh = 0, nchild = 0;
    if (!fevr_lstr(r, cat.name, sizeof cat.name) ||
        !fevr_f32(r, &cat.volume) || !fevr_f32(r, &cat.pitch) ||
        !fevr_u32(r, &max_pb) || !fevr_u32(r, &beh) || !fevr_u32(r, &nchild))
        return 0;
    if (!fev_push_cat(g, &cat)) return 0;
    for (uint32_t i = 0; i < nchild; ++i) {
        if (!fev_read_cat_tree(r, g, depth + 1)) return 0;
    }
    return 1;
}

static int fev_read_uprops(FevReader *r, PSFevEvent *ev) {
    uint32_t n = 0;
    if (!fevr_u32(r, &n)) return 0;
    for (uint32_t i = 0; i < n; ++i) {
        char pname[64];
        uint32_t ptype = 0;
        if (!fevr_lstr(r, pname, sizeof pname) || !fevr_u32(r, &ptype)) return 0;
        if (ptype == 0) {
            uint32_t iv = 0;
            if (!fevr_u32(r, &iv)) return 0;
            if (ev) {
                if (fev_strcasecmp(pname, "returnType") == 0) { ev->return_type = (int32_t)iv; ev->has_return_type = 1; }
                else if (fev_strcasecmp(pname, "NoHDR") == 0) { ev->no_hdr = (int32_t)iv; ev->has_no_hdr = 1; }
            }
        } else if (ptype == 1) {
            float fv = 0.0f;
            if (!fevr_f32(r, &fv)) return 0;
            if (ev) {
                if (fev_strcasecmp(pname, "playDistance") == 0) { ev->play_dist = fv; ev->has_play_dist = 1; }
                else if (fev_strcasecmp(pname, "stopDistance") == 0) { ev->stop_dist = fv; ev->has_stop_dist = 1; }
            }
        } else if (ptype == 2) {
            if (!fevr_lstr(r, NULL, 0)) return 0;
        } else {
            return 0;
        }
    }
    return 1;
}

static int fev_read_sdef_inst(FevReader *r, PSFevEvent *ev) {
    if (r->n - r->p < 58) return 0;
    uint16_t sidx = fev_u16(r->b + r->p);
    uint32_t lmode = fev_u32(r->b + r->p + 14);
    r->p += 58;
    if (ev && ev->layer_count < PS_FEV_MAX_LAYERS) {
        uint8_t idx = ev->layer_count++;
        ev->sdef_idx[idx] = sidx;
        ev->sdef_loop[idx] = (uint8_t)(lmode <= 2 ? lmode : 1);
    }
    return 1;
}

static int fev_add_volume_curve(PSFevGraph *g, const PSFev *fev, const uint8_t *indices,
                                uint32_t npts, uint32_t *id) {
    if (!fev->eprp || fev->eprp_size < 4 || !npts || npts > PS_AUDIO_MAX_CURVE_POINTS) return 1;
    uint32_t count = fev_u32(fev->eprp);
    if (count > (fev->eprp_size - 4) / 12u) return 1;
    PsAudioDistanceCurve curve = { .count = npts };
    for (uint32_t i = 0; i < npts; ++i) {
        uint32_t index = fev_u32(indices + 4u * i);
        if (index >= count) return 1;
        const uint8_t *p = fev->eprp + 4u + index * 12u;
        float x = fev_f32(p), y = fev_f32(p + 4);
        if (!(x >= 0 && x <= 1 && y >= 0 && y <= 1) ||
            (i && x < curve.points[i - 1].distance)) return 1;
        curve.points[i] = (PsAudioCurvePoint){x, y, fev_u32(p + 8)};
    }
    if (g->curve_count == g->curve_cap) {
        uint32_t cap = g->curve_cap ? g->curve_cap * 2u : 64u;
        PsAudioDistanceCurve *curves = realloc(g->curves, (size_t)cap * sizeof(*curves));
        if (!curves) return 0;
        g->curves = curves;
        g->curve_cap = cap;
    }
    g->curves[g->curve_count++] = curve;
    *id = g->curve_count;
    return 1;
}

static int fev_read_event(FevReader *r, const PSFev *fev, PSFevGraph *g) {
    uint32_t ev_type = 0, name_idx = 0;
    if (!fevr_u32(r, &ev_type) || !fevr_u32(r, &name_idx)) return 0;
    if (r->n - r->p < 160) return 0;

    PSFevEvent ev;
    memset(&ev, 0, sizeof ev);
    const char *nm = fev_strr(fev, name_idx);
    if (nm) {
        size_t len = strlen(nm);
        if (len >= sizeof ev.name) len = sizeof ev.name - 1;
        memcpy(ev.name, nm, len);
        ev.name[len] = '\0';
    }
    const uint8_t *hdr = r->b + r->p;
    // Offsets relative to after ev_type + name_idx (GUID is +0..+15):
    ev.volume        = fev_f32(hdr + 16);
    ev.pitch         = fev_f32(hdr + 20);
    ev.pitch_rand    = fev_f32(hdr + 24);
    ev.vol_rand      = fev_f32(hdr + 28);
    ev.priority      = fev_u32(hdr + 32);
    ev.max_playbacks = fev_u32(hdr + 36);
    ev.mode          = fev_u16(hdr + 44); // 0x08 = 2D, 0x10 = 3D
    ev.rolloff       = fev_u32(hdr + 44) & 0x04700000u;
    ev.min_dist      = fev_f32(hdr + 48);
    ev.max_dist      = fev_f32(hdr + 52);
    ev.max_behavior  = fev_u32(hdr + 112);
    ev.fade_in_ms    = fev_u32(hdr + 132);
    ev.fade_out_ms   = fev_u32(hdr + 136);
    r->p += 160;

    if (ev_type == 8) {
        uint32_t nlayers = 0;
        if (!fevr_u32(r, &nlayers)) return 0;
        for (uint32_t li = 0; li < nlayers; ++li) {
            uint16_t prio = 0, ctrl = 0, flags = 0, nsdefs = 0, nenv = 0;
            if (!fevr_u16(r, &prio) || !fevr_u16(r, &ctrl) || !fevr_u16(r, &flags) ||
                !fevr_u16(r, &nsdefs) || !fevr_u16(r, &nenv))
                return 0;
            uint8_t first_slot = ev.layer_count;
            for (uint16_t si = 0; si < nsdefs; ++si) {
                if (!fev_read_sdef_inst(r, &ev)) return 0;
            }
            uint32_t curve_id = 0;
            for (uint16_t ei = 0; ei < nenv; ++ei) {
                uint32_t parent = 0, u1 = 0, u2 = 0, u3 = 0, npts = 0;
                char dsp_name[32];
                if (!fevr_u32(r, &parent) || !fevr_lstr(r, dsp_name, sizeof dsp_name) ||
                    !fevr_u32(r, &u1) || !fevr_u32(r, &u2) || !fevr_u32(r, &u3) ||
                    !fevr_u32(r, &npts))
                    return 0;
                const uint8_t *indices = r->b + r->p;
                if (!fevr_skip(r, (size_t)npts * 4u)) return 0;
                uint32_t t1 = 0, t2 = 0;
                if (!fevr_u32(r, &t1) || !fevr_u32(r, &t2)) return 0;
                // Only the primary, unnamed volume envelope drives distance.
                if (!dsp_name[0] && u2 == 12u && t1 == 0u && first_slot < ev.layer_count &&
                    !fev_add_volume_curve(g, fev, indices, npts, &curve_id)) return 0;
            }
            for (uint8_t k = first_slot; k < ev.layer_count; ++k) ev.curve_id[k] = curve_id;
        }
        uint32_t nparams = 0;
        if (!fevr_u32(r, &nparams)) return 0;
        const uint8_t *params = r->b + r->p;
        if (!fevr_skip(r, (size_t)nparams * 32u)) return 0;
        if (nparams) {
            const char *name = fev_strr(fev, fev_u32(params));
            if (name && !strcmp(name, "(distance)")) {
                ev.curve_min = fev_f32(params + 8);
                ev.curve_max = fev_f32(params + 12);
            }
        }
        if (!fev_read_uprops(r, &ev)) return 0;
    } else if (ev_type == 16) {
        uint32_t nsdefs = 0;
        if (!fevr_u32(r, &nsdefs)) return 0;
        for (uint32_t si = 0; si < nsdefs; ++si) {
            if (!fev_read_sdef_inst(r, &ev)) return 0;
        }
    } else {
        return 0;
    }

    uint32_t ncats = 0;
    if (!fevr_u32(r, &ncats)) return 0;
    for (uint32_t ci = 0; ci < ncats; ++ci) {
        char cname[32];
        if (!fevr_lstr(r, cname, sizeof cname)) return 0;
        if (ci == 0) memcpy(ev.category, cname, sizeof ev.category);
    }

    // Derive oneshot: looping (0) if any layer has loop_mode != 1, else oneshot (1).
    ev.oneshot = 1;
    for (uint8_t li = 0; li < ev.layer_count; ++li) {
        if (ev.sdef_loop[li] != 1) {
            ev.oneshot = 0;
            break;
        }
    }
    return fev_push_event(g, &ev);
}

static int fev_read_group(FevReader *r, const PSFev *fev, PSFevGraph *g, int depth) {
    if (depth > 32) return 0;
    uint32_t name_idx = 0, ng = 0, ne = 0;
    if (!fevr_u32(r, &name_idx) || !fev_read_uprops(r, NULL) ||
        !fevr_u32(r, &ng) || !fevr_u32(r, &ne))
        return 0;
    for (uint32_t i = 0; i < ng; ++i) {
        if (!fev_read_group(r, fev, g, depth + 1)) return 0;
    }
    for (uint32_t i = 0; i < ne; ++i) {
        if (!fev_read_event(r, fev, g)) return 0;
    }
    return 1;
}

static int fev_parse_lgcy(PSFevGraph *g, const PSFev *fev) {
    memset(g, 0, sizeof *g);
    if (!fev || !fev->lgcy || fev->lgcy_size < 16) return 0;
    memcpy(g->name, fev->name, sizeof g->name);

    FevReader r = { fev->lgcy, 0, fev->lgcy_size };
    uint32_t u0 = 0, u1 = 0, num_wb = 0, wb_ver = 0;
    if (!fevr_u32(&r, &u0) || !fevr_u32(&r, &u1) || !fevr_lstr(&r, NULL, 0) ||
        !fevr_u32(&r, &num_wb) || !fevr_u32(&r, &wb_ver)) {
        fev_graph_free(g);
        return 0;
    }
    if (num_wb > 4096) { fev_graph_free(g); return 0; }
    if (num_wb) {
        g->wavebanks = (char (*)[64])calloc(num_wb, 64);
        g->wb_types = (uint8_t *)calloc(num_wb, 1);
        if (!g->wavebanks || !g->wb_types) { fev_graph_free(g); return 0; }
        g->wb_count = num_wb;
        for (uint32_t i = 0; i < num_wb; ++i) {
            uint32_t wflags = 0;
            if (!fevr_u32(&r, &wflags) || !fevr_skip(&r, 16) || !fevr_lstr(&r, g->wavebanks[i], 64)) {
                fev_graph_free(g);
                return 0;
            }
            g->wb_types[i] = (wflags & 0x80u) ? 0u : 1u;
            for (char *p = g->wavebanks[i]; *p; ++p) *p = (char)tolower((unsigned char)*p);
            size_t n = strlen(g->wavebanks[i]);
            if (n > 4 && strcmp(g->wavebanks[i] + n - 4, ".fsb") == 0) g->wavebanks[i][n - 4] = '\0';
        }
    }

    if (!fev_read_cat_tree(&r, g, 0)) { fev_graph_free(g); return 0; }

    uint32_t top_groups = 0;
    if (!fevr_u32(&r, &top_groups)) { fev_graph_free(g); return 0; }
    for (uint32_t i = 0; i < top_groups; ++i) {
        if (!fev_read_group(&r, fev, g, 0)) { fev_graph_free(g); return 0; }
    }

    typedef struct { float vol, vol_rand, pitch, pitch_rand; } FevSdefPropTmp;
    uint32_t nsdef_props = 0, nsdefs = 0;
    if (!fevr_u32(&r, &nsdef_props) || nsdef_props > 65536u ||
        r.n - r.p < (size_t)nsdef_props * 74u) {
        fev_graph_free(g);
        return 0;
    }
    FevSdefPropTmp *sprops = NULL;
    if (nsdef_props) {
        sprops = (FevSdefPropTmp *)malloc((size_t)nsdef_props * sizeof(*sprops));
        if (!sprops) { fev_graph_free(g); return 0; }
        for (uint32_t i = 0; i < nsdef_props; ++i) {
            const uint8_t *sp = r.b + r.p;
            float v  = fev_f32(sp + 16);
            float vr = fev_f32(sp + 32);
            float pi = fev_f32(sp + 36);
            float pr = fev_f32(sp + 52);
            sprops[i].vol        = (v >= 0.0f && v <= 4.0f) ? v : 1.0f;
            sprops[i].vol_rand   = (vr > 0.0f && vr <= 1.0f) ? vr : 1.0f;
            sprops[i].pitch      = (pi >= -4.0f && pi <= 4.0f) ? pi : 0.0f;
            sprops[i].pitch_rand = (pr >= 0.0f && pr <= 4.0f) ? pr : 0.0f;
            r.p += 74u;
        }
    }
    if (!fevr_u32(&r, &nsdefs) || nsdefs > 65536u) {
        free(sprops);
        fev_graph_free(g);
        return 0;
    }
    if (nsdefs) {
        g->sdefs = (PSFevSdef *)calloc(nsdefs, sizeof(*g->sdefs));
        if (!g->sdefs) { free(sprops); fev_graph_free(g); return 0; }
        g->sdef_count = nsdefs;
        for (uint32_t i = 0; i < nsdefs; ++i) {
            uint32_t sni = 0, spi = 0, nent = 0;
            if (!fevr_u32(&r, &sni) || !fevr_u32(&r, &spi) || !fevr_u32(&r, &nent)) {
                free(sprops);
                fev_graph_free(g);
                return 0;
            }
            if (sprops && spi < nsdef_props) {
                g->sdefs[i].volume     = sprops[spi].vol;
                g->sdefs[i].vol_rand   = sprops[spi].vol_rand;
                g->sdefs[i].pitch      = sprops[spi].pitch;
                g->sdefs[i].pitch_rand = sprops[spi].pitch_rand;
            } else {
                g->sdefs[i].volume     = 1.0f;
                g->sdefs[i].vol_rand   = 1.0f;
                g->sdefs[i].pitch      = 0.0f;
                g->sdefs[i].pitch_rand = 0.0f;
            }
            g->sdefs[i].first_entry = g->entry_count;
            uint16_t added = 0;
            for (uint32_t j = 0; j < nent; ++j) {
                uint32_t etype = 0, weight = 0;
                if (!fevr_u32(&r, &etype) || !fevr_u32(&r, &weight)) {
                    free(sprops);
                    fev_graph_free(g);
                    return 0;
                }
                if (etype == 0) {
                    uint32_t wbi = 0, sub = 0, len_ms = 0;
                    if (!fevr_lstr(&r, NULL, 0) || !fevr_u32(&r, &wbi) ||
                        !fevr_u32(&r, &sub) || !fevr_u32(&r, &len_ms)) {
                        free(sprops);
                        fev_graph_free(g);
                        return 0;
                    }
                    PSFevSdefEntry ent = {
                        .wb_idx = (uint16_t)wbi,
                        .subsound_idx = (uint16_t)sub,
                        .weight = weight ? weight : 100u,
                        .length_ms = len_ms,
                    };
                    if (!fev_push_entry(g, &ent)) { free(sprops); fev_graph_free(g); return 0; }
                    ++added;
                } else if (etype == 1 || etype == 2) {
                    if (!fevr_skip(&r, 8)) { free(sprops); fev_graph_free(g); return 0; }
                } else {
                    free(sprops);
                    fev_graph_free(g);
                    return 0;
                }
            }
            g->sdefs[i].entry_count = added;
        }
    }
    free(sprops);
    return 1;
}

#endif
