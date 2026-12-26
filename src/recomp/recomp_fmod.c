// FMOD Ex 4.44 host core: loose-file/FSB5/FEV loading, low-level FMOD Ex
// System/Sound/Channel/ChannelGroup/DSP API, and lifecycle/reset/report.
#include "recomp_fmod_internal.h"

typedef struct {
    char name[48];
    uint16_t file_idx;
    uint16_t sample_idx;
} FMLooseEntry;

typedef struct {
    char bank_key[64];
    uint64_t last_use;
    Fsb5Bank *bank;
} FMStreamLru;

uint64_t fm_vtbl_generic[32];
uint64_t fm_vtbl_project[32];
uint64_t fm_vtbl_group[32];
uint64_t fm_vtbl_category[32];
uint64_t fm_dummy_obj[16];
static int g_fmod_inited;

FMProject fm_projects[FM_PROJECTS];
FMGroup fm_project_groups[FM_PROJECTS];
FMKey fm_keys[FM_KEYS];
FMVoice fm_voices[FM_VOICES];
uint16_t fm_active_voices[FM_VOICES];
uint32_t fm_active_voice_count;
FMSound fm_sounds[FM_SOUNDS];
FMPreload fm_preloads[FM_PRELOADS];
FMCategory fm_categories[FM_CATEGORIES];
FMChGroup fm_chgroups[FM_CHGROUPS];
FMRecentEffect fm_recent_effects[FM_RECENT];
uint64_t fm_voice_start_seq;
unsigned fm_project_count, fm_key_count, fm_next_voice;

char fm_media_path[512];
float fm_listener_pos[3] = {0.0f, 0.0f, 0.0f};
float fm_listener_vel[3] = {0.0f, 0.0f, 0.0f};
float fm_listener_fwd[3] = {0.0f, 0.0f, 1.0f};
float fm_listener_up[3]  = {0.0f, 1.0f, 0.0f};

PSFastLock g_fm_lock = PS_FAST_LOCK_INIT;
_Atomic uint64_t fm_perf_ns, fm_perf_calls;
_Atomic unsigned fm_starts, fm_started, fm_audible, fm_steals, fm_bank_unloads;
const float fm_pitch_units_per_raw[4] = { 1.0f, 4.0f, 48.0f, 24.0f };

static char g_loose_bank_keys[FM_LOOSE_FILES_MAX][64];
static uint32_t g_loose_file_count;
static uint32_t g_fmod_rng = 0x9e3779b9u;
static FMLooseEntry *g_loose_entries;
static uint32_t g_loose_entry_count;
static uint32_t g_loose_entry_cap;
static int g_loose_indexed;
static PSFastLock g_loose_lock = PS_FAST_LOCK_INIT;
static inline void loose_lock(void) { ps_fast_lock(&g_loose_lock); }
static inline void loose_unlock(void) { ps_fast_unlock(&g_loose_lock); }

static FMStreamLru g_stream_lru[FM_STREAM_LRU];
static uint64_t g_stream_lru_clock;

// ---------------- Diagnostics & Perf Reporting ----------------

// Safe to call from the UI even if a guest thread is stuck inside FMOD.
void PSRecompFmodReport(char *out, unsigned capacity) {
    int n = snprintf(out, capacity, "FMOD starts %u, returned %u, mixed %u, replaced %u, bank unloads %u",
             atomic_load(&fm_starts), atomic_load(&fm_started), atomic_load(&fm_audible),
             atomic_load(&fm_steals), atomic_load(&fm_bank_unloads));
    if (n < 0 || (unsigned)n >= capacity || !fm_try_lock()) return;
    FMRecentEffect snapshot[FM_RECENT];
    memcpy(snapshot, fm_recent_effects, sizeof snapshot);
    uint64_t last = fm_voice_start_seq;
    fm_unlock();
    int first = 1;
    for (unsigned i = 1; i <= FM_RECENT && (unsigned)n < capacity; ++i) {
        const FMRecentEffect *e = &snapshot[(last + i) % FM_RECENT];
        if (!e->name[0]) continue;
        int written = snprintf(out + n, capacity - n, "%s%s/%s%s",
            first ? "\nRecent effects (* position updated) " : " ", e->name,
            e->spatial ? "3D" : "2D", e->position_update ? "*" : "");
        if (written < 0) break;
        n += written;
        first = 0;
    }
}

void PSRecompFmodPerfStats(uint64_t *ns, uint64_t *calls) {
    if (ns) *ns = atomic_load_explicit(&fm_perf_ns, memory_order_relaxed);
    if (calls) *calls = atomic_load_explicit(&fm_perf_calls, memory_order_relaxed);
}

int fm_trace_enabled(void) {
#ifdef _WIN32
    static int cached = -1;
    if (cached < 0) cached = getenv("PEAKSOULS_AUDIO_TRACE") != NULL;
    return cached;
#else
    return 0;
#endif
}

// ---------------- Path Resolution & Category/Sound Tables ----------------

void fm_normalize_bank_key(const char *path, char out[128]) {
    out[0] = '\0';
    if (!path || !path[0]) return;
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    size_t n = 0;
    while (base[n] && n + 1 < 128) {
        out[n] = (char)tolower((unsigned char)base[n]);
        ++n;
    }
    out[n] = '\0';
    if (n > 4 && strcmp(out + n - 4, ".fsb") == 0) {
        out[n - 4] = '\0';
    }
}

// Resolve a game-relative audio path (case-insensitively on POSIX/iOS).
int fm_resolve_audio_file(const char *rel_in, char *out, size_t cap) {
    if (!rel_in || !rel_in[0] || !out || cap < 16) return 0;
    const char *game_dir = PSRecompGameDir();
    if (!game_dir || !game_dir[0]) return 0;

    // Candidate relative paths: exact, media_path + rel, "sound/" + rel, "sound/" + basename.
    char cand[4][1024];
    int ncand = 0;

    char clean[512];
    size_t j = 0;
    for (size_t i = 0; rel_in[i] && j + 1 < sizeof(clean); ++i) {
        clean[j++] = (rel_in[i] == '\\') ? '/' : rel_in[i];
    }
    clean[j] = '\0';
    const char *p = clean;
    if ((p[0] == 'c' || p[0] == 'C') && p[1] == ':' && p[2] == '/') p += 3;
    while (*p == '/') ++p;
    if (ps_ascii_ncasecmp(p, "game/", 5) == 0) {
        p += 5;
    }

    char media_path[512];
    fm_lock();
    snprintf(media_path, sizeof(media_path), "%s", fm_media_path);
    fm_unlock();
    snprintf(cand[ncand++], sizeof(cand[0]), "%s", p);
    if (media_path[0]) {
        snprintf(cand[ncand++], sizeof(cand[0]), "%s/%s", media_path, p);
    }
    snprintf(cand[ncand++], sizeof(cand[0]), "sound/%s", p);
    const char *slash = strrchr(p, '/');
    if (slash && slash[1]) {
        snprintf(cand[ncand++], sizeof(cand[0]), "sound/%s", slash + 1);
    }

    for (int c = 0; c < ncand; ++c) {
        char path[2048];
        size_t n = strlen(game_dir);
        if (n >= sizeof(path) || n >= cap) continue;
        memcpy(path, game_dir, n + 1);

        char tmp[1024];
        snprintf(tmp, sizeof(tmp), "%s", cand[c]);
        int ok = 1;
        char *seg = tmp;
        while (*seg) {
            while (*seg == '/') ++seg;
            if (!*seg) break;
            char *end = strchr(seg, '/');
            if (end) *end = '\0';
            size_t len = strlen(seg);
            if (!strcmp(seg, ".")) {
                if (!end) break;
                seg = end + 1;
                continue;
            }
            if (!strcmp(seg, "..") || n + 1 + len >= sizeof(path) || n + 1 + len >= cap) {
                ok = 0;
                break;
            }
            size_t slash_pos = n;
            path[n++] = '/';
            memcpy(path + n, seg, len + 1);
            n += len;
#ifndef _WIN32
            struct stat st_ci;
            if (stat(path, &st_ci) != 0) {
                path[slash_pos] = '\0';
                DIR *dir = opendir(path);
                path[slash_pos] = '/';
                if (dir) {
                    struct dirent *de;
                    while ((de = readdir(dir))) {
                        size_t dlen = strlen(de->d_name);
                        if (dlen == len && strncasecmp(de->d_name, seg, len) == 0) {
                            memcpy(path + slash_pos + 1, de->d_name, dlen + 1);
                            n = slash_pos + 1 + dlen;
                            break;
                        }
                    }
                    closedir(dir);
                }
            }
#else
            (void)slash_pos;
#endif
            if (!end) break;
            seg = end + 1;
        }
        if (!ok) continue;
        struct stat st;
        if (stat(path, &st) == 0 && !(st.st_mode & S_IFDIR)) {
            snprintf(out, cap, "%s", path);
            return 1;
        }
    }
    return 0;
}

uint8_t fm_infer_category_for_name(const char *name) {
    if (!name || !name[0]) return 0;
    char ch = (char)tolower((unsigned char)name[0]);
    if (ch == 'm') return 1; // music
    if (ch == 'v') return 3; // Voice
    return 2;                // SE / ambient / UI / object
}

FMCategory *fm_get_or_create_category_locked(const char *name) {
    if (!name || !name[0]) name = "master";
    const char *slash = strrchr(name, '/');
    if (slash && slash[1]) name = slash + 1;
    for (unsigned i = 0; i < FM_CATEGORIES; ++i) {
        if (fm_categories[i].in_use && ps_ascii_casecmp(fm_categories[i].name, name) == 0) {
            return &fm_categories[i];
        }
    }
    for (unsigned i = 0; i < FM_CATEGORIES; ++i) {
        if (!fm_categories[i].in_use) {
            FMCategory *cat = &fm_categories[i];
            memset(cat, 0, sizeof(*cat));
            cat->vtable = (uintptr_t)fm_vtbl_category;
            snprintf(cat->name, sizeof(cat->name), "%s", name);
            cat->volume = 1.0f;
            cat->in_use = 1;
            cat->index = (uint8_t)i;
            return cat;
        }
    }
    return &fm_categories[0];
}

static void init_default_categories_locked(void) {
    static const char *defaults[5] = {"master", "music", "SE", "Voice", "Ghost"};
    for (int i = 0; i < 5; ++i) {
        FMCategory *cat = &fm_categories[i];
        if (!cat->in_use) {
            memset(cat, 0, sizeof(*cat));
            cat->vtable = (uintptr_t)fm_vtbl_category;
            snprintf(cat->name, sizeof(cat->name), "%s", defaults[i]);
            cat->volume = 1.0f;
            cat->in_use = 1;
            cat->index = (uint8_t)i;
        }
    }
    if (!fm_chgroups[0].in_use) {
        memset(&fm_chgroups[0], 0, sizeof(fm_chgroups[0]));
        fm_chgroups[0].vtable = (uintptr_t)fm_vtbl_generic;
        snprintf(fm_chgroups[0].name, sizeof(fm_chgroups[0].name), "master");
        fm_chgroups[0].volume = 1.0f;
        fm_chgroups[0].is_master = 1;
        fm_chgroups[0].in_use = 1;
    }
}

static FMSound *alloc_sound_locked(Fsb5Bank *bank, int32_t subsound, const char *bank_key) {
    for (unsigned i = 0; i < FM_SOUNDS; ++i) {
        if (!fm_sounds[i].in_use) {
            FMSound *s = &fm_sounds[i];
            memset(s, 0, sizeof(*s));
            s->vtable = (uintptr_t)fm_vtbl_generic;
            s->bank = bank;
            s->subsound = subsound;
            s->in_use = 1;
            if (bank_key) snprintf(s->bank_key, sizeof(s->bank_key), "%s", bank_key);
            return s;
        }
    }
    return NULL;
}

// ---------------- Loose FSB5 Index & Streaming LRU ----------------

static int loose_entry_cmp(const void *a, const void *b) {
    return ps_ascii_casecmp(((const FMLooseEntry *)a)->name, ((const FMLooseEntry *)b)->name);
}

static void loose_index_file(const char *full_path) {
    if (g_loose_file_count >= FM_LOOSE_FILES_MAX) return;
    Fsb5Bank *b = fsb5_open_file(full_path);
    if (!b) return;
    uint32_t fi = g_loose_file_count++;
    char bkey[128];
    fm_normalize_bank_key(full_path, bkey);
    snprintf(g_loose_bank_keys[fi], sizeof(g_loose_bank_keys[fi]), "%s", bkey);
    uint32_t sc = fsb5_sample_count(b);
    if (g_loose_entry_count + sc > g_loose_entry_cap) {
        uint32_t ncap = g_loose_entry_cap ? g_loose_entry_cap * 2 : 1024;
        while (ncap < g_loose_entry_count + sc) ncap *= 2;
        FMLooseEntry *ne = (FMLooseEntry *)realloc(g_loose_entries, ncap * sizeof(FMLooseEntry));
        if (ne) {
            g_loose_entries = ne;
            g_loose_entry_cap = ncap;
        }
    }
    if (g_loose_entries && g_loose_entry_count + sc <= g_loose_entry_cap) {
        for (uint32_t i = 0; i < sc; ++i) {
            const Fsb5Sample *s = fsb5_get_sample(b, i);
            if (!s || !s->name[0]) continue;
            FMLooseEntry *e = &g_loose_entries[g_loose_entry_count++];
            snprintf(e->name, sizeof(e->name), "%s", s->name);
            e->file_idx = (uint16_t)fi;
            e->sample_idx = (uint16_t)i;
        }
    }
    fsb5_release(b);
}

static int ends_with_fsb(const char *name) {
    size_t n = strlen(name);
    return n > 4 && ps_ascii_casecmp(name + n - 4, ".fsb") == 0;
}

// Build a compact name->(bank_key, sample_idx) index of loose Game/sound/*.fsb
// banks once per session. Keeps 0 file handles open; banks are opened lazily
// through the FM_STREAM_LRU streaming cache when actually played.
static void ensure_loose_index_unlocked(void) {
    loose_lock();
    if (g_loose_indexed) {
        loose_unlock();
        return;
    }
    g_loose_indexed = 1;
    const char *game_dir = PSRecompGameDir();
    if (!game_dir || !game_dir[0]) {
        loose_unlock();
        return;
    }

    char sound_dir[1024];
    snprintf(sound_dir, sizeof(sound_dir), "%s/sound", game_dir);
#ifndef _WIN32
    struct stat st;
    if (stat(sound_dir, &st) != 0) {
        DIR *root = opendir(game_dir);
        if (root) {
            struct dirent *de;
            while ((de = readdir(root))) {
                if (ps_ascii_casecmp(de->d_name, "sound") == 0) {
                    snprintf(sound_dir, sizeof(sound_dir), "%s/%s", game_dir, de->d_name);
                    break;
                }
            }
            closedir(root);
        }
    }
    DIR *dir = opendir(sound_dir);
    if (!dir) { loose_unlock(); return; }
    struct dirent *de;
    while ((de = readdir(dir))) {
        if (!ends_with_fsb(de->d_name)) continue;
        char full[1536];
        snprintf(full, sizeof(full), "%s/%s", sound_dir, de->d_name);
        loose_index_file(full);
    }
    closedir(dir);
#else
    char pattern[1100];
    snprintf(pattern, sizeof(pattern), "%s\\*.fsb", sound_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) { loose_unlock(); return; }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !ends_with_fsb(fd.cFileName)) continue;
        char full[1536];
        snprintf(full, sizeof(full), "%s\\%s", sound_dir, fd.cFileName);
        loose_index_file(full);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#endif
    if (g_loose_entries && g_loose_entry_count > 1) {
        qsort(g_loose_entries, g_loose_entry_count, sizeof(FMLooseEntry), loose_entry_cmp);
    }
    if (fm_trace_enabled()) {
        fprintf(stderr, "[fmod] indexed %u loose FSB5 banks (%u named samples)\n",
                g_loose_file_count, g_loose_entry_count);
    }
    loose_unlock();
}

Fsb5Bank *fm_open_loose_bank_by_key_unlocked(const char *bank_key) {
    if (!bank_key || !bank_key[0]) return NULL;
    Fsb5Bank *hit = NULL;
    fm_lock();
    for (int i = 0; i < FM_STREAM_LRU; ++i) {
        if (g_stream_lru[i].bank && strcmp(g_stream_lru[i].bank_key, bank_key) == 0) {
            g_stream_lru[i].last_use = ++g_stream_lru_clock;
            hit = fsb5_retain(g_stream_lru[i].bank);
            break;
        }
    }
    fm_unlock();
    if (hit) return hit;

    char rel[128], full[2048];
    snprintf(rel, sizeof(rel), "%s.fsb", bank_key);
    if (!fm_resolve_audio_file(rel, full, sizeof(full))) return NULL;

    Fsb5Bank *opened = fsb5_open_file(full);
    if (!opened) return NULL;

    Fsb5Bank *evicted = NULL;
    fm_lock();
    // Deduplicate if another thread concurrently inserted the same bank_key.
    for (int i = 0; i < FM_STREAM_LRU; ++i) {
        if (g_stream_lru[i].bank && strcmp(g_stream_lru[i].bank_key, bank_key) == 0) {
            g_stream_lru[i].last_use = ++g_stream_lru_clock;
            hit = fsb5_retain(g_stream_lru[i].bank);
            break;
        }
    }
    if (!hit) {
        int slot = -1;
        uint64_t oldest = ~0ULL;
        for (int i = 0; i < FM_STREAM_LRU; ++i) {
            if (!g_stream_lru[i].bank) { slot = i; break; }
            if (g_stream_lru[i].last_use < oldest) {
                oldest = g_stream_lru[i].last_use;
                slot = i;
            }
        }
        if (slot >= 0) {
            evicted = g_stream_lru[slot].bank;
            snprintf(g_stream_lru[slot].bank_key, sizeof(g_stream_lru[slot].bank_key), "%s", bank_key);
            g_stream_lru[slot].last_use = ++g_stream_lru_clock;
            g_stream_lru[slot].bank = fsb5_retain(opened);
        }
    }
    fm_unlock();
    if (evicted) fsb5_release(evicted);
    if (hit) {
        fsb5_release(opened);
        return hit;
    }
    return opened;
}

static Fsb5Bank *open_loose_bank_lru(uint16_t file_idx) {
    if (file_idx >= g_loose_file_count) return NULL;
    return fm_open_loose_bank_by_key_unlocked(g_loose_bank_keys[file_idx]);
}

Fsb5Bank *fm_find_loaded_bank_by_key_locked(const char *bank_key) {
    if (!bank_key || !bank_key[0]) return NULL;
    for (int i = FM_PRELOADS - 1; i >= 0; --i) {
        if (fm_preloads[i].bank && strcmp(fm_preloads[i].bank_key, bank_key) == 0) {
            return fsb5_retain(fm_preloads[i].bank);
        }
    }
    for (int i = FM_SOUNDS - 1; i >= 0; --i) {
        if (fm_sounds[i].in_use && fm_sounds[i].bank && fm_sounds[i].subsound < 0 &&
            strcmp(fm_sounds[i].bank_key, bank_key) == 0) {
            return fsb5_retain(fm_sounds[i].bank);
        }
    }
    return NULL;
}

const PSFevEvent *fm_key_fev_event_locked(const FMKey *key, const PSFevGraph **out_graph) {
    if (!key || key->proj_idx >= fm_project_count) return NULL;
    const FMProject *p = &fm_projects[key->proj_idx];
    if (!p->has_graph || key->ev_idx >= p->graph.event_count) return NULL;
    if (out_graph) *out_graph = &p->graph;
    return &p->graph.events[key->ev_idx];
}

static uint32_t fmod_rand_u32(void) {
    uint32_t x = g_fmod_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_fmod_rng = x ? x : 0x9e3779b9u;
    return g_fmod_rng;
}

const PSFevSdefEntry *fm_pick_weighted_entry(const PSFevGraph *g, uint16_t sdef_idx) {
    if (!g || sdef_idx >= g->sdef_count) return NULL;
    const PSFevSdef *sd = &g->sdefs[sdef_idx];
    if (!sd->entry_count || sd->first_entry + sd->entry_count > g->entry_count) return NULL;
    if (sd->entry_count == 1) return &g->entries[sd->first_entry];
    uint64_t total_w = 0;
    for (uint16_t i = 0; i < sd->entry_count; ++i) {
        uint32_t w = g->entries[sd->first_entry + i].weight;
        total_w += w ? w : 1u;
    }
    if (!total_w) return &g->entries[sd->first_entry];
    uint64_t r = (uint64_t)fmod_rand_u32() % total_w;
    uint64_t acc = 0;
    for (uint16_t i = 0; i < sd->entry_count; ++i) {
        uint32_t w = g->entries[sd->first_entry + i].weight;
        acc += w ? w : 1u;
        if (r < acc) return &g->entries[sd->first_entry + i];
    }
    return &g->entries[sd->first_entry];
}

float fm_rand01(void) {
    return (float)(fmod_rand_u32() >> 8) * (1.0f / 16777216.0f);
}

int fm_find_loose_sample_unlocked(const char *ev_name, Fsb5Bank **out_bank, uint32_t *out_idx) {
    if (!ev_name || !ev_name[0]) return 0;
    ensure_loose_index_unlocked();
    if (!g_loose_entries || g_loose_entry_count == 0) return 0;

    // O(log N) binary search for exact match in sorted loose sample table.
    uint32_t lo = 0, hi = g_loose_entry_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        int cmp = ps_ascii_casecmp(g_loose_entries[mid].name, ev_name);
        if (cmp == 0) {
            Fsb5Bank *b = open_loose_bank_lru(g_loose_entries[mid].file_idx);
            if (b) {
                *out_bank = b;
                *out_idx = g_loose_entries[mid].sample_idx;
                return 1;
            }
            break;
        }
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    // Check sorted lower bound for 10-char prefix variants (e.g. m202100004_andeal).
    if (strlen(ev_name) == 10 && lo < g_loose_entry_count &&
        strlen(g_loose_entries[lo].name) > 10 &&
        ps_ascii_ncasecmp(g_loose_entries[lo].name, ev_name, 10) == 0) {
        Fsb5Bank *b = open_loose_bank_lru(g_loose_entries[lo].file_idx);
        if (b) {
            *out_bank = b;
            *out_idx = g_loose_entries[lo].sample_idx;
            return 1;
        }
    }
    return 0;
}

int fm_find_sample_across_banks_locked(const char *ev_name, Fsb5Bank **out_bank, uint32_t *out_idx) {
    if (!ev_name || !ev_name[0]) return 0;
    size_t nlen = strlen(ev_name);

    // 1) Exact match in preloaded banks (most recently loaded first).
    for (int i = FM_PRELOADS - 1; i >= 0; --i) {
        if (!fm_preloads[i].bank) continue;
        int idx = fsb5_find_sample(fm_preloads[i].bank, ev_name);
        if (idx >= 0) {
            *out_bank = fsb5_retain(fm_preloads[i].bank);
            *out_idx = (uint32_t)idx;
            return 1;
        }
    }
    // 2) Exact match in open FMSound banks (covers banks opened via createSound/createStream
    //    before preloadFSB or direct streams).
    for (int i = FM_SOUNDS - 1; i >= 0; --i) {
        if (!fm_sounds[i].in_use || !fm_sounds[i].bank || fm_sounds[i].subsound >= 0) continue;
        int idx = fsb5_find_sample(fm_sounds[i].bank, ev_name);
        if (idx >= 0) {
            *out_bank = fsb5_retain(fm_sounds[i].bank);
            *out_idx = (uint32_t)idx;
            return 1;
        }
    }
    // 3) Prefix match for 10-char event keys with variant suffixes (e.g. m202100004_andeal, v100270500000).
    if (nlen == 10) {
        for (int i = FM_PRELOADS - 1; i >= 0; --i) {
            Fsb5Bank *b = fm_preloads[i].bank;
            if (!b) continue;
            uint32_t sc = fsb5_sample_count(b);
            for (uint32_t k = 0; k < sc; ++k) {
                const Fsb5Sample *s = fsb5_get_sample(b, k);
                if (s && strlen(s->name) > 10 && ps_ascii_ncasecmp(s->name, ev_name, 10) == 0) {
                    *out_bank = fsb5_retain(b);
                    *out_idx = k;
                    return 1;
                }
            }
        }
    }
    return 0;
}

// ---------------- FEV Project Registration & Lifecycle ----------------

FMProject *fm_project_named(const char *name) {
    if (name) for (unsigned i = 0; i < fm_project_count; ++i)
        if (!strcmp(fm_projects[i].name, name)) return &fm_projects[i];
    return NULL;
}

static FMProject *register_project_locked(const PSFev *fev) {
    FMProject *p = fm_project_named(fev->name);
    if (p || fm_project_count == FM_PROJECTS) return p;
    unsigned pidx = fm_project_count;
    p = &fm_projects[pidx];
    memset(p, 0, sizeof *p);
    p->vtable = (uintptr_t)fm_vtbl_project;
    p->first = fm_key_count;
    p->count = 0;
    memcpy(p->name, fev->name, sizeof p->name);
    fm_project_groups[pidx].vtable = (uintptr_t)fm_vtbl_group;
    fm_project_groups[pidx].proj_idx = (uint16_t)pidx;

    PSFevGraph g;
    if (!fev->lgcy || !fev_parse_lgcy(&g, fev)) return NULL;
    p->graph = g;
    p->has_graph = 1;
    for (uint32_t i = 0; i < g.cat_count; ++i) {
        if (!g.cats[i].name[0]) continue;
        FMCategory *cat = fm_get_or_create_category_locked(g.cats[i].name);
        if (cat && !cat->vol_overridden && g.cats[i].volume >= 0.0f && g.cats[i].volume <= 2.0f) {
            cat->volume = g.cats[i].volume;
        }
        if (cat && !cat->pitch_overridden) cat->pitch_raw = g.cats[i].pitch;
    }
    for (uint32_t i = 0; i < g.event_count; ++i) {
        const char *name = g.events[i].name;
        if (!name[0]) continue;
        if (p->first + p->count == FM_KEYS) break;
        FMKey *key = &fm_keys[p->first + p->count];
        key->vtable = (uintptr_t)fm_vtbl_generic;
        key->local_id = p->count++;
        key->proj_idx = (uint16_t)pidx;
        key->ev_idx = i;
        snprintf(key->name, sizeof key->name, "%s", name);
    }
    fm_key_count += p->count;
    ++fm_project_count;
    return p;
}

FMProject *fm_load_fev_memory(const uint8_t *data, uint32_t size) {
    PSFev fev;
    if (!fev_parse(&fev, data, size)) return NULL;
    fm_lock();
    FMProject *p = register_project_locked(&fev);
    float cat_vols[FM_CATEGORIES], cat_pitch[FM_CATEGORIES];
    uint8_t cat_valid[FM_CATEGORIES];
    for (int i = 0; i < FM_CATEGORIES; ++i) {
        cat_valid[i] = (p && fm_categories[i].in_use) ? 1u : 0u;
        cat_vols[i] = fm_categories[i].volume;
        cat_pitch[i] = fm_categories[i].pitch_raw;
    }
    if (fm_trace_enabled()) {
        fprintf(stderr, "[fmod] load fev='%s' size=%u keys=%u\n", fev.name, size, p ? p->count : 0);
    }
    fm_unlock();
    for (int i = 0; i < FM_CATEGORIES; ++i) {
        if (!cat_valid[i]) continue;
        if (i == 0) ps_audio_set_master_volume(cat_vols[i]);
        else ps_audio_set_category_volume((uint8_t)i, cat_vols[i]);
        ps_audio_set_category_pitch((uint8_t)i, fm_pitch_units_to_mult(cat_pitch[i], FM_PITCH_RAW));
    }
    return p;
}

void fm_reset_projects_and_voices_locked(void) {
    for (unsigned i = 0; i < fm_project_count; ++i) {
        if (fm_projects[i].has_graph) {
            fev_graph_free(&fm_projects[i].graph);
            fm_projects[i].has_graph = 0;
        }
    }
    memset(fm_voices, 0, sizeof fm_voices);
    fm_active_voice_count = 0;
    fm_project_count = fm_key_count = fm_next_voice = 0;
}

static void fmod_vcall_ok(CPU *c) { c->rax = 0; } // FMOD_OK

uint64_t fm_obj(int kind) {
    fm_lock();
    if (!g_fmod_inited) {
        g_fmod_inited = 1;
        ps_audio_init();
        uint64_t ok = PSRecompHostFn(fmod_vcall_ok, "fmod!ok");
        for (int i = 0; i < 32; i++) {
            fm_vtbl_generic[i] = ok;
            fm_vtbl_project[i] = ok;
            fm_vtbl_group[i] = ok;
            fm_vtbl_category[i] = ok;
        }
        fm_event_init_vtables_locked();
        for (int i = 0; i < 16; i++) fm_dummy_obj[i] = (uint64_t)(uintptr_t)fm_vtbl_generic;
        fm_dummy_obj[FMOD_OBJ_PROJECT] = (uint64_t)(uintptr_t)fm_vtbl_project;
        fm_dummy_obj[FMOD_OBJ_GROUP] = (uint64_t)(uintptr_t)fm_vtbl_group;
        init_default_categories_locked();
    }
    fm_unlock();
    return (uint64_t)(uintptr_t)&fm_dummy_obj[kind & 15];
}

void PSRecompFmodReset(void) {
    ps_audio_stop_all();
    Fsb5Bank *to_release[FM_PRELOADS + FM_STREAM_LRU + FM_SOUNDS];
    int n = 0;
    fm_lock();
    for (int i = 0; i < FM_PRELOADS; ++i) {
        if (fm_preloads[i].bank) {
            to_release[n++] = fm_preloads[i].bank;
            fm_preloads[i].bank = NULL;
            fm_preloads[i].bank_key[0] = '\0';
            fm_preloads[i].stream_instance = 0;
        }
    }
    for (int i = 0; i < FM_STREAM_LRU; ++i) {
        if (g_stream_lru[i].bank) {
            to_release[n++] = g_stream_lru[i].bank;
            g_stream_lru[i].bank = NULL;
            g_stream_lru[i].bank_key[0] = '\0';
            g_stream_lru[i].last_use = 0;
        }
    }
    for (int i = 0; i < FM_SOUNDS; ++i) {
        if (fm_sounds[i].bank) {
            to_release[n++] = fm_sounds[i].bank;
            fm_sounds[i].bank = NULL;
        }
        fm_sounds[i].in_use = 0;
        fm_sounds[i].subsound = 0;
        fm_sounds[i].bank_key[0] = '\0';
    }
    fm_reset_projects_and_voices_locked();
    memset(fm_recent_effects, 0, sizeof fm_recent_effects);
    memset(fm_categories, 0, sizeof fm_categories);
    memset(fm_chgroups, 0, sizeof fm_chgroups);
    init_default_categories_locked();
    fm_media_path[0] = '\0';
    memset(fm_listener_pos, 0, sizeof fm_listener_pos);
    memset(fm_listener_vel, 0, sizeof fm_listener_vel);
    fm_listener_fwd[0] = 0.0f; fm_listener_fwd[1] = 0.0f; fm_listener_fwd[2] = 1.0f;
    fm_listener_up[0]  = 0.0f; fm_listener_up[1]  = 1.0f; fm_listener_up[2]  = 0.0f;
    fm_voice_start_seq = 0;
    atomic_store_explicit(&fm_starts, 0, memory_order_relaxed);
    atomic_store_explicit(&fm_started, 0, memory_order_relaxed);
    atomic_store_explicit(&fm_audible, 0, memory_order_relaxed);
    atomic_store_explicit(&fm_steals, 0, memory_order_relaxed);
    atomic_store_explicit(&fm_bank_unloads, 0, memory_order_relaxed);
    atomic_store_explicit(&fm_perf_ns, 0, memory_order_relaxed);
    atomic_store_explicit(&fm_perf_calls, 0, memory_order_relaxed);
    fm_unlock();
    loose_lock();
    free(g_loose_entries);
    g_loose_entries = NULL;
    g_loose_entry_count = g_loose_entry_cap = g_loose_file_count = 0;
    g_loose_indexed = 0;
    loose_unlock();
    for (int i = 0; i < n; ++i) fsb5_release(to_release[i]);
}

// ---------------- fmodex64.dll ----------------

static void fmod_create_sound_impl(CPU *c) {
    fm_obj(FMOD_OBJ_EVSYS);
    uint64_t name_or_data = c->rdx;
    uint32_t mode = (uint32_t)c->r8;
    uint64_t exinfo = c->r9;
    uint64_t out_ptr = arg5(c);

    Fsb5Bank *bank = NULL;
    char bank_key[128] = {0};

    if (mode & (FMOD_MODE_OPENMEMORY | FMOD_MODE_OPENMEMORY_POINT)) {
        uint32_t cbsize = exinfo ? rd32(exinfo) : 0;
        uint32_t length = (exinfo && cbsize >= 8) ? rd32(exinfo + 4) : 0;
        if (name_or_data && length >= 60) {
            // A stream may still be decoding after unloadFSB + Sound::release.
            // Even OPENMEMORY_POINT guest storage can be reused by the next map
            // immediately. Our independent feeder must own the compressed bytes.
            bank = fsb5_open_memory((const uint8_t *)(uintptr_t)name_or_data, length, 1);
        }
    } else if (name_or_data) {
        const char *filename = (const char *)(uintptr_t)name_or_data;
        fm_normalize_bank_key(filename, bank_key);
        char resolved[2048];
        if (fm_resolve_audio_file(filename, resolved, sizeof(resolved))) {
            bank = fsb5_open_file(resolved);
        }
    }

    if (fm_trace_enabled()) {
        const char *label = (mode & (FMOD_MODE_OPENMEMORY | FMOD_MODE_OPENMEMORY_POINT))
            ? "<mem>" : (name_or_data ? (const char *)(uintptr_t)name_or_data : "<null>");
        const Fsb5Sample *s0 = bank ? fsb5_get_sample(bank, 0) : NULL;
        fprintf(stderr, "[fmod] createSound '%s' mode=0x%x bank=%p n=%u fmode=%u s0='%s' crc0=0x%08x\n",
                label, mode, (void *)bank, bank ? fsb5_sample_count(bank) : 0,
                bank ? fsb5_mode(bank) : 0, s0 ? s0->name : "-", s0 ? s0->vorbis_crc32 : 0);
    }
    if (bank) {
        fm_lock();
        FMSound *snd = alloc_sound_locked(bank, -1, bank_key);
        fm_unlock();
        if (snd) {
            if (out_ptr) wr64(out_ptr, (uintptr_t)snd);
            c->rax = 0;
            return;
        }
        fsb5_release(bank);
    }

    if (out_ptr) wr64(out_ptr, fm_obj(FMOD_OBJ_SOUND));
    c->rax = 0;
}

void I_fmodex64_dll__getNumDrivers_System_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 1);
    c->rax = 0;
}

void I_fmodex64_dll__getDriverCaps_System_FMOD__QEAA_AW4FMOD_RESULT__HPEAIPEAHPEAW4FMOD_SPEAKERMODE___Z(CPU *c) {
    if (c->r8) wr32(c->r8, 0);
    if (c->r9) wr32(c->r9, 48000);
    if (arg5(c)) wr32(arg5(c), 2); // FMOD_SPEAKERMODE_STEREO
    c->rax = 0;
}

void I_fmodex64_dll__getSpeakerMode_System_FMOD__QEAA_AW4FMOD_RESULT__PEAW4FMOD_SPEAKERMODE___Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 2); // FMOD_SPEAKERMODE_STEREO
    c->rax = 0;
}

void I_fmodex64_dll__getSoftwareFormat_System_FMOD__QEAA_AW4FMOD_RESULT__PEAHPEAW4FMOD_SOUND_FORMAT__00PEAW4FMOD_DSP_RESAMPLER__0_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 48000);
    if (c->r8) wr32(c->r8, 2); // FMOD_SOUND_FORMAT_PCM16
    if (c->r9) wr32(c->r9, 2); // 2 channels
    if (arg5(c)) wr32(arg5(c), 0);
    if (arg6(c)) wr32(arg6(c), 1); // LINEAR
    if (arg7(c)) wr32(arg7(c), 16);
    c->rax = 0;
}

void I_fmodex64_dll__createChannelGroup_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVChannelGroup_2__Z(CPU *c) {
    fm_obj(FMOD_OBJ_EVSYS);
    const char *name = (const char *)(uintptr_t)c->rdx;
    fm_lock();
    FMChGroup *cg = &fm_chgroups[0];
    for (unsigned i = 1; i < FM_CHGROUPS; ++i) {
        if (!fm_chgroups[i].in_use) {
            cg = &fm_chgroups[i];
            memset(cg, 0, sizeof(*cg));
            cg->vtable = (uintptr_t)fm_vtbl_generic;
            if (name) snprintf(cg->name, sizeof(cg->name), "%s", name);
            cg->volume = 1.0f;
            cg->in_use = 1;
            break;
        }
    }
    fm_unlock();
    if (c->r8) wr64(c->r8, (uintptr_t)cg);
    c->rax = 0;
}

void I_fmodex64_dll__getMasterChannelGroup_System_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVChannelGroup_2__Z(CPU *c) {
    fm_obj(FMOD_OBJ_EVSYS);
    if (c->rdx) wr64(c->rdx, (uintptr_t)&fm_chgroups[0]);
    c->rax = 0;
}

void I_fmodex64_dll__createDSP_System_FMOD__QEAA_AW4FMOD_RESULT__PEAUFMOD_DSP_DESCRIPTION__PEAPEAVDSP_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fm_obj(FMOD_OBJ_DSP));
    c->rax = 0;
}

void I_fmodex64_dll__createSound_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(CPU *c) {
    fmod_create_sound_impl(c);
}

void I_fmodex64_dll__createStream_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(CPU *c) {
    fmod_create_sound_impl(c);
}

void I_fmodex64_dll__addInput_DSP_FMOD__QEAA_AW4FMOD_RESULT__PEAV12_PEAPEAVDSPConnection_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fm_obj(FMOD_OBJ_DSPCONN));
    c->rax = 0;
}

void I_fmodex64_dll__getChannel_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVChannel_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fm_obj(FMOD_OBJ_CHANNEL));
    c->rax = 0;
}

void I_fmodex64_dll__getCurrentSound_Channel_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVSound_2__Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, fm_obj(FMOD_OBJ_SOUND));
    c->rax = 0;
}

void I_fmodex64_dll__getDSPHead_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVDSP_2__Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, fm_obj(FMOD_OBJ_DSP));
    c->rax = 0;
}

void I_fmodex64_dll__getInput_DSP_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAV12_PEAPEAVDSPConnection_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    if (c->r9) wr64(c->r9, 0);
    c->rax = FM_INVALID;
}

void I_fmodex64_dll__getOutput_DSP_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAV12_PEAPEAVDSPConnection_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    if (c->r9) wr64(c->r9, 0);
    c->rax = FM_INVALID;
}

void I_fmodex64_dll__getSubSound_Sound_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAV12__Z(CPU *c) {
    int idx = (int)c->rdx;
    uint64_t out_ptr = c->r8;
    fm_lock();
    FMSound *parent = FM_HANDLE(fm_sounds, FM_SOUNDS, c->rcx);
    FMSound *sub = NULL;
    if (parent && parent->in_use && parent->bank && idx >= 0 &&
        (uint32_t)idx < fsb5_sample_count(parent->bank)) {
        sub = alloc_sound_locked(fsb5_retain(parent->bank), idx, parent->bank_key);
        if (!sub) fsb5_release(parent->bank);
    }
    fm_unlock();
    if (out_ptr) wr64(out_ptr, sub ? (uintptr_t)sub : fm_obj(FMOD_OBJ_SOUND));
    c->rax = 0;
}

void I_fmodex64_dll__playDSP_System_FMOD__QEAA_AW4FMOD_RESULT__W4FMOD_CHANNELINDEX__PEAVDSP_2__NPEAPEAVChannel_2__Z(CPU *c) {
    if (arg5(c)) wr64(arg5(c), fm_obj(FMOD_OBJ_CHANNEL));
    c->rax = 0;
}

void I_fmodex64_dll__getNumChannels_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    c->rax = 0;
}

void I_fmodex64_dll__getNumGroups_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    c->rax = 0;
}

void I_fmodex64_dll__getNumInputs_DSP_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    c->rax = 0;
}

void I_fmodex64_dll__getOpenState_Sound_FMOD__QEAA_AW4FMOD_RESULT__PEAW4FMOD_OPENSTATE__PEAIPEA_N2_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0); // FMOD_OPENSTATE_READY
    if (c->r8) wr32(c->r8, 100);
    if (c->r9) wr8(c->r9, 0);
    if (arg5(c)) wr8(arg5(c), 0);
    c->rax = 0;
}

void I_fmodex64_dll__getOutputHandle_System_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAX_Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, 0);
    c->rax = 0;
}

void I_fmodex64_dll__getUserData_DSP_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAX_Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, 0);
    c->rax = 0;
}

void I_fmodex64_dll__getInfo_DSP_FMOD__QEAA_AW4FMOD_RESULT__PEADPEAIPEAH22_Z(CPU *c) {
    if (c->rdx) wr8(c->rdx, 0);
    if (c->r8) wr32(c->r8, 1);
    if (c->r9) wr32(c->r9, 2);
    if (arg5(c)) wr32(arg5(c), 0);
    if (arg6(c)) wr32(arg6(c), 0);
    c->rax = 0;
}

void I_fmodex64_dll__release_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    fm_lock();
    FMChGroup *cg = FM_HANDLE(fm_chgroups, FM_CHGROUPS, c->rcx);
    if (cg && !cg->is_master) cg->in_use = 0;
    fm_unlock();
    c->rax = 0;
}

void I_fmodex64_dll__release_Sound_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    Fsb5Bank *bank = NULL;
    fm_lock();
    FMSound *snd = FM_HANDLE(fm_sounds, FM_SOUNDS, c->rcx);
    if (snd && snd->in_use) {
        bank = snd->bank;
        snd->bank = NULL;
        snd->in_use = 0;
    }
    fm_unlock();
    if (bank) fsb5_release(bank);
    c->rax = 0;
}

void I_fmodex64_dll__setVolume_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__M_Z(CPU *c) {
    float vol = c->xmm[1].f[0];
    if (!isfinite(vol) || vol < 0.0f) vol = 0.0f;
    fm_lock();
    FMChGroup *cg = FM_HANDLE(fm_chgroups, FM_CHGROUPS, c->rcx);
    int is_master = cg && cg->is_master;
    if (cg) cg->volume = vol;
    fm_unlock();
    if (is_master) ps_audio_set_master_volume(vol);
    c->rax = 0;
}

FMOD_OK_STUB(I_fmodex64_dll__FS_convertMultiChannelLevelToSpeakerLevel_System_FMOD__QEAA_AW4FMOD_RESULT__QEAY07MQEAY07__CBMH_Z)
FMOD_OK_STUB(I_fmodex64_dll__addGroup_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__PEAV12__Z)
FMOD_OK_STUB(I_fmodex64_dll__disconnectAll_DSP_FMOD__QEAA_AW4FMOD_RESULT___N0_Z)
FMOD_OK_STUB(I_fmodex64_dll__disconnectFrom_DSP_FMOD__QEAA_AW4FMOD_RESULT__PEAV12__Z)
FMOD_OK_STUB(I_fmodex64_dll__release_DSP_FMOD__QEAA_AW4FMOD_RESULT__XZ)
FMOD_OK_STUB(I_fmodex64_dll__setAdvancedSettings_System_FMOD__QEAA_AW4FMOD_RESULT__PEAUFMOD_ADVANCEDSETTINGS___Z)
FMOD_OK_STUB(I_fmodex64_dll__setDSPBufferSize_System_FMOD__QEAA_AW4FMOD_RESULT__IH_Z)
FMOD_OK_STUB(I_fmodex64_dll__setFileSystem_System_FMOD__QEAA_AW4FMOD_RESULT__P6A_AW43_PEBDHPEAIPEAPEAX2_ZP6A_AW43_PEAX4_ZP6A_AW43_44I14_ZP6A_AW43_4I4_ZP6A_AW43_PEAUFMOD_ASYNCREADINFO__4_Z5H_Z)
FMOD_OK_STUB(I_fmodex64_dll__setFrequency_Channel_FMOD__QEAA_AW4FMOD_RESULT__M_Z)
FMOD_OK_STUB(I_fmodex64_dll__setLevels_DSPConnection_FMOD__QEAA_AW4FMOD_RESULT__W4FMOD_SPEAKER__PEAMH_Z)
FMOD_OK_STUB(I_fmodex64_dll__setMix_DSPConnection_FMOD__QEAA_AW4FMOD_RESULT__M_Z)
FMOD_OK_STUB(I_fmodex64_dll__setOutput_System_FMOD__QEAA_AW4FMOD_RESULT__W4FMOD_OUTPUTTYPE___Z)
FMOD_OK_STUB(I_fmodex64_dll__setPosition_Channel_FMOD__QEAA_AW4FMOD_RESULT__II_Z)
FMOD_OK_STUB(I_fmodex64_dll__setSoftwareFormat_System_FMOD__QEAA_AW4FMOD_RESULT__HW4FMOD_SOUND_FORMAT__HHW4FMOD_DSP_RESAMPLER___Z)
FMOD_OK_STUB(I_fmodex64_dll__setSpeakerLevels_Channel_FMOD__QEAA_AW4FMOD_RESULT__W4FMOD_SPEAKER__PEAMH_Z)
FMOD_OK_STUB(I_fmodex64_dll__setSpeakerMode_System_FMOD__QEAA_AW4FMOD_RESULT__W4FMOD_SPEAKERMODE___Z)
FMOD_OK_STUB(I_fmodex64_dll__setStreamBufferSize_System_FMOD__QEAA_AW4FMOD_RESULT__II_Z)
FMOD_OK_STUB(I_fmodex64_dll__setVolume_Channel_FMOD__QEAA_AW4FMOD_RESULT__M_Z)
FMOD_OK_STUB(I_fmodex64_dll_FMOD_Debug_SetLevel)
FMOD_OK_STUB(I_fmodex64_dll_FMOD_Memory_Initialize)
