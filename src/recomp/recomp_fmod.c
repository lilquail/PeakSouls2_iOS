// FMOD Ex / FMOD Designer 4.44 host for PeakSouls.
// Parses in-memory FEV metadata, loads FSB5 banks (FMOD_OPENMEMORY copies and
// disk-backed FMOD_CREATESTREAM banks), and mixes decoded Vorbis/MP3/PCM audio
// through src/audio/audio_mixer.c while preserving silent-cue fallback timing
// for events whose bank or sample is unavailable.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sys/stat.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
#endif

#include "recomp_rt.h"
#include "recomp_fev.h"
#include "../audio/fsb5.h"
#include "../audio/audio_mixer.h"

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FMOD_OBJ_EVSYS = 0,
    FMOD_OBJ_SYS = 1,
    FMOD_OBJ_PROJECT = 2,
    FMOD_OBJ_GROUP = 3,
    FMOD_OBJ_EVENT = 4,
    FMOD_OBJ_CATEGORY = 5,
    FMOD_OBJ_CHGROUP = 6,
    FMOD_OBJ_PARAM = 7,
    FMOD_OBJ_DSP = 8,
    FMOD_OBJ_SOUND = 9,
    FMOD_OBJ_DSPCONN = 10,
    FMOD_OBJ_CHANNEL = 11,
};

static uint64_t g_fmod_vtbl_generic[32];
static uint64_t g_fmod_vtbl_project[32];
static uint64_t g_fmod_vtbl_group[32];
static uint64_t g_fmod_vtbl_category[32];
static uint64_t g_fmod_dummy_obj[16];
static int g_fmod_inited;
static const char g_fmod_empty_name[] = "default";

enum {
    FM_INFOONLY = 4,
    FM_STATE_READY = 1,
    FM_STATE_PLAYING = 8,
    FM_STATE_INFOONLY = 32,
    FM_FINISHED = 4,
    FM_INVALID = 36,
    FM_EVENT_FAILED = 83,
    FM_STEAL_OLDEST = 1,
    FM_STEAL_NEWEST = 2,
    FM_STEAL_QUIETEST = 3,
    FM_REJECT_NEW = 4,
    // Fallback silent-cue duration (in EventSystem::update ticks) when an event
    // has no decoded sample available, so menus/cutscenes never stall.
    FM_CUE_UPDATES = 8,

    FM_PROJECTS = 128,
    FM_KEYS = 16384,
    FM_VOICES = 1024,
    FM_SOUNDS = 512,
    FM_PRELOADS = 256,
    FM_CATEGORIES = 32,
    FM_CHGROUPS = 32,
    FM_STREAM_LRU = 24,
    FM_LOOSE_FILES_MAX = 256,

    // FMOD_MODE flags
    FMOD_MODE_LOOP_NORMAL = 0x00000002u,
    FMOD_MODE_CREATESTREAM = 0x00000080u,
    FMOD_MODE_OPENMEMORY = 0x00000800u,
    FMOD_MODE_OPENMEMORY_POINT = 0x10000000u,
};

typedef struct {
    uint64_t vtable;
    uint16_t proj_idx;
} FMGroup;

typedef struct {
    uint64_t vtable;
    uint32_t first, count;
    char name[256];
    PSFevGraph graph;
    int has_graph;
} FMProject;

typedef struct {
    uint64_t vtable;
    uint32_t local_id;
    uint16_t proj_idx;
    uint32_t ev_idx; // index into projects[proj_idx].graph.events, or ~0u
    char name[32];
} FMKey;

typedef struct {
    uint64_t vtable;
    const FMKey *key;
    char raw_name[64];
    uint64_t callback, userdata;
    uint32_t mix_handles[PS_FEV_MAX_LAYERS];
    uint8_t mix_count;
    unsigned remaining;
    float volume;
    float pitch;
    float base_vol;
    float base_pitch;
    float layer_vol[PS_FEV_MAX_LAYERS];
    float layer_pitch[PS_FEV_MAX_LAYERS];
    float pos[3];
    uint64_t start_seq;
    uint32_t length_ms;
    uint8_t category;
    uint8_t is_3d;
    uint8_t is_2d_locked;
    uint8_t muted;
    uint8_t has_audio;
    uint8_t stolen; // mixer detached, one FM_FINISHED still due
    uint16_t active_pos_plus1; // 1-based index in active_voices[] while remaining > 0
    int paused, finishing;
} FMVoice;

typedef struct {
    uint64_t vtable;
    Fsb5Bank *bank;
    int32_t subsound; // -1 = whole bank, >= 0 = specific subsound
    uint8_t in_use;
    char bank_key[128];
} FMSound;

typedef struct {
    char bank_key[128];
    int stream_instance;
    Fsb5Bank *bank;
} FMPreload;

typedef struct {
    uint64_t vtable;
    char name[64];
    float volume;
    float pitch_raw;
    uint8_t muted;
    uint8_t paused;
    uint8_t vol_overridden;
    uint8_t pitch_overridden;
    uint8_t in_use;
    uint8_t index;
} FMCategory;

typedef struct {
    uint64_t vtable;
    char name[64];
    float volume;
    uint8_t is_master;
    uint8_t in_use;
} FMChGroup;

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

static FMProject projects[FM_PROJECTS];
static FMGroup project_groups[FM_PROJECTS];
static FMKey keys[FM_KEYS];
static FMVoice voices[FM_VOICES];
static uint16_t active_voices[FM_VOICES];
static uint32_t active_voice_count;
static FMSound sounds[FM_SOUNDS];
static FMPreload preloads[FM_PRELOADS];
static FMCategory categories[FM_CATEGORIES];
static FMChGroup chgroups[FM_CHGROUPS];
static char g_loose_files[FM_LOOSE_FILES_MAX][512];
static char g_loose_bank_keys[FM_LOOSE_FILES_MAX][64];
static uint32_t g_loose_file_count;
static uint32_t g_fmod_rng = 0x9e3779b9u;
static FMLooseEntry *g_loose_entries;
static uint32_t g_loose_entry_count;
static uint32_t g_loose_entry_cap;
static int g_loose_indexed;
#ifdef _WIN32
static CRITICAL_SECTION g_loose_cs, g_fm_cs;
static INIT_ONCE g_fm_lock_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK fm_lock_init_cb(PINIT_ONCE o, PVOID p, PVOID *ctx) {
    (void)o; (void)p; (void)ctx;
    InitializeCriticalSection(&g_loose_cs);
    InitializeCriticalSection(&g_fm_cs);
    return TRUE;
}
static void fm_locks_ensure(void) { InitOnceExecuteOnce(&g_fm_lock_once, fm_lock_init_cb, NULL, NULL); }
static void loose_lock(void) { fm_locks_ensure(); EnterCriticalSection(&g_loose_cs); }
static void loose_unlock(void) { LeaveCriticalSection(&g_loose_cs); }
static void fm_lock(void) { fm_locks_ensure(); EnterCriticalSection(&g_fm_cs); }
static int fm_try_lock(void) { fm_locks_ensure(); return TryEnterCriticalSection(&g_fm_cs); }
static void fm_unlock(void) { LeaveCriticalSection(&g_fm_cs); }
#elif defined(__APPLE__)
typedef struct { uint32_t _os_unfair_lock_opaque; } ps_fm_unfair_lock_t;
extern void os_unfair_lock_lock(ps_fm_unfair_lock_t *lock);
extern void os_unfair_lock_unlock(ps_fm_unfair_lock_t *lock);
extern _Bool os_unfair_lock_trylock(ps_fm_unfair_lock_t *lock);
static ps_fm_unfair_lock_t g_loose_mu;
static ps_fm_unfair_lock_t g_fm_mu;
static void loose_lock(void) { os_unfair_lock_lock(&g_loose_mu); }
static void loose_unlock(void) { os_unfair_lock_unlock(&g_loose_mu); }
static void fm_lock(void) { os_unfair_lock_lock(&g_fm_mu); }
static int fm_try_lock(void) { return os_unfair_lock_trylock(&g_fm_mu) ? 1 : 0; }
static void fm_unlock(void) { os_unfair_lock_unlock(&g_fm_mu); }
#else
#include <pthread.h>
static pthread_mutex_t g_loose_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_fm_mu = PTHREAD_MUTEX_INITIALIZER;
static void loose_lock(void) { pthread_mutex_lock(&g_loose_mu); }
static void loose_unlock(void) { pthread_mutex_unlock(&g_loose_mu); }
static void fm_lock(void) { pthread_mutex_lock(&g_fm_mu); }
static int fm_try_lock(void) { return !pthread_mutex_trylock(&g_fm_mu); }
static void fm_unlock(void) { pthread_mutex_unlock(&g_fm_mu); }
#endif

static inline void fm_voice_activate_locked(FMVoice *v) {
    if (v->active_pos_plus1) return;
    uint32_t pos = active_voice_count++;
    active_voices[pos] = (uint16_t)(v - voices);
    v->active_pos_plus1 = (uint16_t)(pos + 1u);
}

static inline void fm_voice_deactivate_locked(FMVoice *v) {
    uint32_t p1 = v->active_pos_plus1;
    if (!p1) return;
    uint32_t pos = p1 - 1u;
    uint32_t last = --active_voice_count;
    if (pos != last) {
        uint16_t moved = active_voices[last];
        active_voices[pos] = moved;
        voices[moved].active_pos_plus1 = (uint16_t)(pos + 1u);
    }
    v->active_pos_plus1 = 0;
}
static FMStreamLru g_stream_lru[FM_STREAM_LRU];
static uint64_t g_stream_lru_clock;
static _Atomic uint64_t g_fmod_perf_ns, g_fmod_perf_calls;
static _Atomic unsigned g_starts, g_started, g_audible, g_steals, g_bank_unloads;
static uint64_t g_voice_start_seq;
enum { FM_RECENT = 16 };
typedef struct {
    char name[11];
    uint8_t spatial, position_update;
} FMRecentEffect;
static FMRecentEffect recent_effects[FM_RECENT];

// Safe to call from the UI even if a guest thread is stuck inside FMOD.
void PSRecompFmodReport(char *out, unsigned capacity) {
    int n = snprintf(out, capacity, "FMOD starts %u, returned %u, mixed %u, replaced %u, bank unloads %u",
             atomic_load(&g_starts), atomic_load(&g_started), atomic_load(&g_audible),
             atomic_load(&g_steals), atomic_load(&g_bank_unloads));
    if (n < 0 || (unsigned)n >= capacity || !fm_try_lock()) return;
    FMRecentEffect snapshot[FM_RECENT];
    memcpy(snapshot, recent_effects, sizeof snapshot);
    uint64_t last = g_voice_start_seq;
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

static inline uint64_t fmod_now_ns(void) {
    return PSRecompMonotonicNs();
}

void PSRecompFmodPerfStats(uint64_t *ns, uint64_t *calls) {
    if (ns) *ns = atomic_load_explicit(&g_fmod_perf_ns, memory_order_relaxed);
    if (calls) *calls = atomic_load_explicit(&g_fmod_perf_calls, memory_order_relaxed);
}
static char g_media_path[512];
static float g_listener_pos[3] = {0.0f, 0.0f, 0.0f};
static float g_listener_vel[3] = {0.0f, 0.0f, 0.0f};
static float g_listener_fwd[3] = {0.0f, 0.0f, 1.0f};
static float g_listener_up[3]  = {0.0f, 1.0f, 0.0f};

static unsigned project_count, key_count, next_voice;

// All guest-facing handles start with a vtable. Validate the whole handle
// before treating it as a particular type, including on the error paths.
#define FM_HANDLE(array, count, ptr) \
    (((ptr) - (uintptr_t)(array)) < sizeof *(array) * (count) && \
     ((ptr) - (uintptr_t)(array)) % sizeof *(array) == 0 ? (void *)(uintptr_t)(ptr) : NULL)

static int fm_trace_enabled(void) {
#ifdef _WIN32
    static int cached = -1;
    if (cached < 0) cached = getenv("PEAKSOULS_AUDIO_TRACE") != NULL;
    return cached;
#else
    return 0;
#endif
}

static int fm_strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static void normalize_bank_key(const char *path, char out[128]) {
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
static int resolve_audio_file(const char *rel_in, char *out, size_t cap) {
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
    if (strlen(p) > 5 && tolower((unsigned char)p[0]) == 'g' &&
        tolower((unsigned char)p[1]) == 'a' && tolower((unsigned char)p[2]) == 'm' &&
        tolower((unsigned char)p[3]) == 'e' && p[4] == '/') {
        p += 5;
    }

    char media_path[512];
    fm_lock();
    snprintf(media_path, sizeof(media_path), "%s", g_media_path);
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

// FMOD Designer stores signed, logarithmic pitch offsets in FEV records.
// One raw unit spans four octaves. The mixer takes a linear frequency ratio.
enum { FM_PITCH_RAW, FM_PITCH_OCTAVES, FM_PITCH_SEMITONES, FM_PITCH_TONES };
static const float pitch_units_per_raw[] = { 1.0f, 4.0f, 48.0f, 24.0f };

static float pitch_to_raw(float pitch, uint32_t units) {
    if (units > FM_PITCH_TONES || !isfinite(pitch)) return 0.0f;
    return pitch / pitch_units_per_raw[units];
}

static float pitch_units_to_mult(float pitch, uint32_t units) {
    return powf(2.0f, pitch_to_raw(pitch, units) * pitch_units_per_raw[FM_PITCH_OCTAVES]);
}

static uint8_t infer_category_for_name(const char *name) {
    if (!name || !name[0]) return 0;
    char ch = (char)tolower((unsigned char)name[0]);
    if (ch == 'm') return 1; // music
    if (ch == 'v') return 3; // Voice
    return 2;                // SE / ambient / UI / object
}

static FMCategory *get_or_create_category_locked(const char *name) {
    if (!name || !name[0]) name = "master";
    const char *slash = strrchr(name, '/');
    if (slash && slash[1]) name = slash + 1;
    for (unsigned i = 0; i < FM_CATEGORIES; ++i) {
        if (categories[i].in_use && fm_strcasecmp(categories[i].name, name) == 0) {
            return &categories[i];
        }
    }
    for (unsigned i = 0; i < FM_CATEGORIES; ++i) {
        if (!categories[i].in_use) {
            FMCategory *cat = &categories[i];
            memset(cat, 0, sizeof(*cat));
            cat->vtable = (uintptr_t)g_fmod_vtbl_category;
            snprintf(cat->name, sizeof(cat->name), "%s", name);
            cat->volume = 1.0f;
            cat->in_use = 1;
            cat->index = (uint8_t)i;
            return cat;
        }
    }
    return &categories[0];
}

static void init_default_categories_locked(void) {
    static const char *defaults[5] = {"master", "music", "SE", "Voice", "Ghost"};
    for (int i = 0; i < 5; ++i) {
        FMCategory *cat = &categories[i];
        if (!cat->in_use) {
            memset(cat, 0, sizeof(*cat));
            cat->vtable = (uintptr_t)g_fmod_vtbl_category;
            snprintf(cat->name, sizeof(cat->name), "%s", defaults[i]);
            cat->volume = 1.0f;
            cat->in_use = 1;
            cat->index = (uint8_t)i;
        }
    }
    if (!chgroups[0].in_use) {
        memset(&chgroups[0], 0, sizeof(chgroups[0]));
        chgroups[0].vtable = (uintptr_t)g_fmod_vtbl_generic;
        snprintf(chgroups[0].name, sizeof(chgroups[0].name), "master");
        chgroups[0].volume = 1.0f;
        chgroups[0].is_master = 1;
        chgroups[0].in_use = 1;
    }
}

static FMSound *alloc_sound_locked(Fsb5Bank *bank, int32_t subsound, const char *bank_key) {
    for (unsigned i = 0; i < FM_SOUNDS; ++i) {
        if (!sounds[i].in_use) {
            FMSound *s = &sounds[i];
            memset(s, 0, sizeof(*s));
            s->vtable = (uintptr_t)g_fmod_vtbl_generic;
            s->bank = bank;
            s->subsound = subsound;
            s->in_use = 1;
            if (bank_key) snprintf(s->bank_key, sizeof(s->bank_key), "%s", bank_key);
            return s;
        }
    }
    return NULL;
}

static int loose_entry_cmp(const void *a, const void *b) {
    return fm_strcasecmp(((const FMLooseEntry *)a)->name, ((const FMLooseEntry *)b)->name);
}

static int fm_strncasecmp10(const char *a, const char *b) {
    for (int i = 0; i < 10; ++i) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
        if (!ca) return 0;
    }
    return 0;
}

static void loose_index_file(const char *full_path) {
    if (g_loose_file_count >= FM_LOOSE_FILES_MAX) return;
    Fsb5Bank *b = fsb5_open_file(full_path);
    if (!b) return;
    uint32_t fi = g_loose_file_count++;
    snprintf(g_loose_files[fi], sizeof(g_loose_files[fi]), "%s", full_path);
    char bkey[128];
    normalize_bank_key(full_path, bkey);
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
    return n > 4 && tolower((unsigned char)name[n - 4]) == '.' &&
           tolower((unsigned char)name[n - 3]) == 'f' &&
           tolower((unsigned char)name[n - 2]) == 's' &&
           tolower((unsigned char)name[n - 1]) == 'b';
}

// Build a compact name->(file, sample_idx) index of loose Game/sound/*.fsb
// banks once per session. Keeps 0 file handles open; banks are opened lazily
// through the 8-slot streaming LRU cache when actually played.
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
                if (fm_strcasecmp(de->d_name, "sound") == 0) {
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

static Fsb5Bank *open_loose_bank_by_key_unlocked(const char *bank_key) {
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
    if (!resolve_audio_file(rel, full, sizeof(full))) return NULL;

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
    return open_loose_bank_by_key_unlocked(g_loose_bank_keys[file_idx]);
}

static Fsb5Bank *find_loaded_bank_by_key_locked(const char *bank_key) {
    if (!bank_key || !bank_key[0]) return NULL;
    for (int i = FM_PRELOADS - 1; i >= 0; --i) {
        if (preloads[i].bank && strcmp(preloads[i].bank_key, bank_key) == 0) {
            return fsb5_retain(preloads[i].bank);
        }
    }
    for (int i = FM_SOUNDS - 1; i >= 0; --i) {
        if (sounds[i].in_use && sounds[i].bank && sounds[i].subsound < 0 &&
            strcmp(sounds[i].bank_key, bank_key) == 0) {
            return fsb5_retain(sounds[i].bank);
        }
    }
    return NULL;
}

static const PSFevEvent *key_fev_event_locked(const FMKey *key, const PSFevGraph **out_graph) {
    if (!key || key->proj_idx >= project_count) return NULL;
    const FMProject *p = &projects[key->proj_idx];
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

static const PSFevSdefEntry *pick_weighted_entry(const PSFevGraph *g, uint16_t sdef_idx) {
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

static float fmod_rand01(void) {
    return (float)(fmod_rand_u32() >> 8) * (1.0f / 16777216.0f);
}

static int find_loose_sample_unlocked(const char *ev_name, Fsb5Bank **out_bank, uint32_t *out_idx) {
    if (!ev_name || !ev_name[0]) return 0;
    ensure_loose_index_unlocked();
    if (!g_loose_entries || g_loose_entry_count == 0) return 0;

    // O(log N) binary search for exact match in sorted loose sample table.
    uint32_t lo = 0, hi = g_loose_entry_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        int cmp = fm_strcasecmp(g_loose_entries[mid].name, ev_name);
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
        fm_strncasecmp10(g_loose_entries[lo].name, ev_name) == 0) {
        Fsb5Bank *b = open_loose_bank_lru(g_loose_entries[lo].file_idx);
        if (b) {
            *out_bank = b;
            *out_idx = g_loose_entries[lo].sample_idx;
            return 1;
        }
    }
    return 0;
}

static int find_sample_across_banks_locked(const char *ev_name, Fsb5Bank **out_bank, uint32_t *out_idx) {
    if (!ev_name || !ev_name[0]) return 0;
    size_t nlen = strlen(ev_name);

    // 1) Exact match in preloaded banks (most recently loaded first).
    for (int i = FM_PRELOADS - 1; i >= 0; --i) {
        if (!preloads[i].bank) continue;
        int idx = fsb5_find_sample(preloads[i].bank, ev_name);
        if (idx >= 0) {
            *out_bank = fsb5_retain(preloads[i].bank);
            *out_idx = (uint32_t)idx;
            return 1;
        }
    }
    // 2) Exact match in open FMSound banks (covers banks opened via createSound/createStream
    //    before preloadFSB or direct streams).
    for (int i = FM_SOUNDS - 1; i >= 0; --i) {
        if (!sounds[i].in_use || !sounds[i].bank || sounds[i].subsound >= 0) continue;
        int idx = fsb5_find_sample(sounds[i].bank, ev_name);
        if (idx >= 0) {
            *out_bank = fsb5_retain(sounds[i].bank);
            *out_idx = (uint32_t)idx;
            return 1;
        }
    }
    // 3) Prefix match for 10-char event keys with variant suffixes (e.g. m202100004_andeal, v100270500000).
    if (nlen == 10) {
        for (int i = FM_PRELOADS - 1; i >= 0; --i) {
            Fsb5Bank *b = preloads[i].bank;
            if (!b) continue;
            uint32_t sc = fsb5_sample_count(b);
            for (uint32_t k = 0; k < sc; ++k) {
                const Fsb5Sample *s = fsb5_get_sample(b, k);
                if (s && strlen(s->name) > 10) {
                    int match = 1;
                    for (size_t c = 0; c < 10; ++c) {
                        if (tolower((unsigned char)s->name[c]) != tolower((unsigned char)ev_name[c])) {
                            match = 0;
                            break;
                        }
                    }
                    if (match) {
                        *out_bank = fsb5_retain(b);
                        *out_idx = k;
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

static FMProject *project_named(const char *name) {
    if (name) for (unsigned i = 0; i < project_count; ++i)
        if (!strcmp(projects[i].name, name)) return &projects[i];
    return NULL;
}

static FMProject *register_project(const PSFev *fev) {
    FMProject *p = project_named(fev->name);
    if (p || project_count == FM_PROJECTS) return p;
    unsigned pidx = project_count;
    p = &projects[pidx];
    memset(p, 0, sizeof *p);
    p->vtable = (uintptr_t)g_fmod_vtbl_project;
    p->first = key_count;
    p->count = 0;
    memcpy(p->name, fev->name, sizeof p->name);
    project_groups[pidx].vtable = (uintptr_t)g_fmod_vtbl_group;
    project_groups[pidx].proj_idx = (uint16_t)pidx;

    PSFevGraph g;
    if (!fev->lgcy || !fev_parse_lgcy(&g, fev)) return NULL;
    p->graph = g;
    p->has_graph = 1;
    for (uint32_t i = 0; i < g.cat_count; ++i) {
        if (!g.cats[i].name[0]) continue;
        FMCategory *cat = get_or_create_category_locked(g.cats[i].name);
        if (cat && !cat->vol_overridden && g.cats[i].volume >= 0.0f && g.cats[i].volume <= 2.0f) {
            cat->volume = g.cats[i].volume;
        }
        if (cat && !cat->pitch_overridden) cat->pitch_raw = g.cats[i].pitch;
    }
    for (uint32_t i = 0; i < g.event_count; ++i) {
        const char *name = g.events[i].name;
        if (!name[0]) continue;
        if (p->first + p->count == FM_KEYS) break;
        FMKey *key = &keys[p->first + p->count];
        key->vtable = (uintptr_t)g_fmod_vtbl_generic;
        key->local_id = p->count++;
        key->proj_idx = (uint16_t)pidx;
        key->ev_idx = i;
        snprintf(key->name, sizeof key->name, "%s", name);
    }
    key_count += p->count;
    ++project_count;
    return p;
}

static void fm_result(CPU *c, uint64_t out, const void *value) {
    if (out) wr64(out, (uintptr_t)value);
    c->rax = out && value ? 0 : FM_INVALID;
}

static void project_info(CPU *c) {
    fm_lock();
    FMProject *p = FM_HANDLE(projects, project_count, c->rcx);
    c->rax = FM_INVALID;
    if (p && c->rdx) {
        wr32(c->rdx, (uint32_t)(p - projects));
        memcpy((void *)(uintptr_t)(c->rdx + 4), p->name, sizeof p->name);
        wr32(c->rdx + 260, p->count);
        wr32(c->rdx + 264, 0);
        wr32(c->rdx + 268, 0);
        wr32(c->rdx + 280, 0);
        c->rax = 0;
    }
    fm_unlock();
}
static void project_events(CPU *c) {
    fm_lock();
    FMProject *p = FM_HANDLE(projects, project_count, c->rcx);
    if (c->rdx) wr32(c->rdx, p ? p->count : 0);
    c->rax = p && c->rdx ? 0 : FM_INVALID;
    fm_unlock();
}

static float event_gain_squared(const FMVoice *v) {
    float gain = 0.0f;
    for (uint8_t i = 0; i < v->mix_count; ++i)
        gain += ps_audio_voice_gain_squared(v->mix_handles[i]);
    return gain;
}

// Return the instance selected by the event's limit, or NULL if there's room.
// Evicted voices still awaiting a callback no longer occupy a playback slot.
static FMVoice *limited_instance_locked(const FMKey *key, const PSFevEvent *ev, const FMVoice *exclude) {
    if (!ev || !ev->max_playbacks) return NULL;
    FMVoice *candidate = NULL;
    uint32_t active = 0;
    float quietest = 0;
    for (uint32_t k = 0; k < active_voice_count; ++k) {
        FMVoice *o = &voices[active_voices[k]];
        if (o == exclude || !o->remaining || o->stolen || o->key != key) continue;
        ++active;
        if (ev->max_behavior == FM_STEAL_QUIETEST) {
            float gain = event_gain_squared(o);
            if (!candidate || gain < quietest || (gain == quietest && o->start_seq < candidate->start_seq)) {
                candidate = o;
                quietest = gain;
            }
        } else if (!candidate || (ev->max_behavior == FM_STEAL_NEWEST ?
                   o->start_seq > candidate->start_seq : o->start_seq < candidate->start_seq)) {
            candidate = o;
        }
    }
    return active >= ev->max_playbacks ? candidate : NULL;
}

// Info-only lookups return stable metadata. Only playable requests need a
// voice. Keep a finished voice around until the pool wraps for late polls.
static void event_result(CPU *c, const FMKey *key, const char *raw_name) {
    if (c->r8 & FM_INFOONLY) {
        fm_result(c, c->r9, key);
        return;
    }
    const PSFevEvent *ev = key_fev_event_locked(key, NULL);
    if (ev && ev->max_behavior == FM_REJECT_NEW && limited_instance_locked(key, ev, NULL)) {
        if (c->r9) wr64(c->r9, 0);
        c->rax = FM_EVENT_FAILED;
        return;
    }
    for (unsigned n = 0; n < FM_VOICES; ++n) {
        FMVoice *v = &voices[next_voice++ % FM_VOICES];
        if (v->remaining || v->paused || v->finishing) continue;
        uint8_t cat_idx = infer_category_for_name(key ? key->name : raw_name);
        if (ev && ev->category[0]) {
            FMCategory *cobj = get_or_create_category_locked(ev->category);
            if (cobj) cat_idx = cobj->index;
        }
        *v = (FMVoice){
            .vtable = (uintptr_t)g_fmod_vtbl_generic,
            .key = key,
            .volume = 1.0f,
            .pitch = 1.0f,
            .base_vol = (ev && ev->volume >= 0.0f) ? ev->volume : 1.0f,
            .base_pitch = ev ? pitch_units_to_mult(ev->pitch, FM_PITCH_RAW) : 1.0f,
            .is_3d = (ev && ev->mode == 0x10u) ? 1 : 0,
            .is_2d_locked = (ev && ev->mode == 0x08u) ? 1 : 0,
            .category = cat_idx,
        };
        if (raw_name) snprintf(v->raw_name, sizeof(v->raw_name), "%s", raw_name);
        fm_result(c, c->r9, v);
        return;
    }
    fm_result(c, c->r9, NULL);
}
static void event_by_name(CPU *c) {
    const char *path = (const char *)(uintptr_t)c->rdx;
    const char *slash = path ? strrchr(path, '/') : NULL;
    const char *name = slash ? slash + 1 : path;
    fm_lock();
    FMProject *p = FM_HANDLE(projects, project_count, c->rcx);
    if (!p) {
        FMGroup *grp = FM_HANDLE(project_groups, project_count, c->rcx);
        if (grp && grp->proj_idx < project_count) p = &projects[grp->proj_idx];
    }
    unsigned first = p ? p->first : 0, end = p ? first + p->count : key_count;
    const FMKey *key = NULL;
    if (name) for (unsigned i = first; i < end; ++i)
        if (!strcmp(keys[i].name, name)) { key = &keys[i]; break; }
    // Non-numeric mixer effects / named cues still get a voice handle.
    if (name) event_result(c, key, name);
    else fm_result(c, c->r9, NULL);
    fm_unlock();
}
static void event_by_id(CPU *c) {
    fm_lock();
    FMProject *p = FM_HANDLE(projects, project_count, c->rcx);
    if (!p) {
        FMGroup *grp = FM_HANDLE(project_groups, project_count, c->rcx);
        if (grp && grp->proj_idx < project_count) p = &projects[grp->proj_idx];
    }
    uint32_t id = (uint32_t)c->rdx;
    const FMKey *k = (id < (p ? p->count : key_count)) ? &keys[(p ? p->first : 0) + id] : NULL;
    if (k) {
        event_result(c, k, k->name);
    } else {
        fm_result(c, c->r9, NULL);
    }
    fm_unlock();
}

// Enter and leave with fm_guard held. The guest callback may call FMOD again.
static void finish_voice(CPU *c, FMVoice *v) {
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    uint8_t mc = v->mix_count;
    if (mc > PS_FEV_MAX_LAYERS) mc = PS_FEV_MAX_LAYERS;
    for (uint8_t i = 0; i < mc; ++i) {
        mhs[i] = v->mix_handles[i];
        v->mix_handles[i] = 0;
    }
    v->mix_count = 0;
    v->has_audio = 0;
    v->paused = 0;
    v->stolen = 0;
    uint64_t seq = v->start_seq;
    if (mc) {
        fm_unlock();
        for (uint8_t i = 0; i < mc; ++i) {
            if (mhs[i]) ps_audio_stop(mhs[i]);
        }
        fm_lock();
    }
    if (!v->remaining || v->start_seq != seq) return;
    v->remaining = 0;
    fm_voice_deactivate_locked(v);
    if (!v->callback) return;
    v->finishing = 1;
    uint64_t target = v->callback;
    uint64_t args[] = {(uintptr_t)v, FM_FINISHED, 0, 0, v->userdata};
    CPU nested = *c;
    fm_unlock();
    PSRecompGuestCall(&nested, target, 5, args);
    fm_lock();
    v->finishing = 0;
}

// ---- Category vtable handlers ----

static void wr_f32_guest(uint64_t dst, float f) {
    uint32_t bits;
    memcpy(&bits, &f, 4);
    wr32(dst, bits);
}

static void cat_get_info(CPU *c) {
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    if (c->rdx) wr32(c->rdx, cat ? cat->index : 0);
    if (c->r8) wr64(c->r8, (uintptr_t)(cat ? cat->name : g_fmod_empty_name));
    fm_unlock();
    c->rax = 0;
}
static void cat_get_category(CPU *c) {
    const char *name = (const char *)(uintptr_t)c->rdx;
    fm_lock();
    FMCategory *cat = get_or_create_category_locked(name);
    if (c->r8) wr64(c->r8, (uintptr_t)cat);
    fm_unlock();
    c->rax = 0;
}
static void cat_set_volume(CPU *c) {
    float vol = c->xmm[1].f[0];
    if (!isfinite(vol) || vol < 0.0f) vol = 0.0f;
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    if (cat) {
        cat->volume = vol;
        cat->vol_overridden = 1;
        uint8_t idx = cat->index;
        int is_master = fm_strcasecmp(cat->name, "master") == 0;
        fm_unlock();
        if (is_master) ps_audio_set_master_volume(vol);
        else ps_audio_set_category_volume(idx, vol);
    } else {
        fm_unlock();
    }
    c->rax = 0;
}
static void cat_get_volume(CPU *c) {
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    float vol = cat ? cat->volume : 1.0f;
    fm_unlock();
    if (c->rdx) wr_f32_guest(c->rdx, vol);
    c->rax = 0;
}
static void cat_set_pitch(CPU *c) {
    float raw = pitch_to_raw(c->xmm[1].f[0], (uint32_t)c->r8);
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    uint8_t idx = 0;
    if (cat) {
        cat->pitch_raw = raw;
        cat->pitch_overridden = 1;
        idx = cat->index;
    }
    fm_unlock();
    if (cat) ps_audio_set_category_pitch(idx, pitch_units_to_mult(raw, FM_PITCH_RAW));
    c->rax = 0;
}
static void cat_get_pitch(CPU *c) {
    uint32_t units = (uint32_t)c->r8;
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    float value = cat && units <= FM_PITCH_TONES ? cat->pitch_raw * pitch_units_per_raw[units] : 0.0f;
    fm_unlock();
    if (c->rdx) wr_f32_guest(c->rdx, value);
    c->rax = 0;
}
static void cat_set_paused(CPU *c) {
    int p = (uint8_t)c->rdx != 0;
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    if (cat) {
        cat->paused = (uint8_t)p;
        uint8_t idx = cat->index;
        fm_unlock();
        ps_audio_set_category_paused(idx, p);
    } else {
        fm_unlock();
    }
    c->rax = 0;
}
static void cat_get_paused(CPU *c) {
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    if (c->rdx) wr8(c->rdx, cat ? cat->paused : 0);
    fm_unlock();
    c->rax = 0;
}
static void cat_set_mute(CPU *c) {
    int m = (uint8_t)c->rdx != 0;
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    if (cat) {
        cat->muted = (uint8_t)m;
        uint8_t idx = cat->index;
        fm_unlock();
        ps_audio_set_category_mute(idx, m);
    } else {
        fm_unlock();
    }
    c->rax = 0;
}
static void cat_get_mute(CPU *c) {
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    if (c->rdx) wr8(c->rdx, cat ? cat->muted : 0);
    fm_unlock();
    c->rax = 0;
}
static void cat_stop_all(CPU *c) {
    fm_lock();
    FMCategory *cat = FM_HANDLE(categories, FM_CATEGORIES, c->rcx);
    if (cat && active_voice_count) {
        int is_master = fm_strcasecmp(cat->name, "master") == 0;
        uint8_t idx = cat->index;
        uint16_t snap[FM_VOICES];
        uint32_t n = active_voice_count;
        memcpy(snap, active_voices, n * sizeof(snap[0]));
        for (uint32_t k = 0; k < n; ++k) {
            FMVoice *v = &voices[snap[k]];
            if (v->remaining && !v->finishing && (is_master || v->category == idx)) {
                finish_voice(c, v);
            }
        }
    }
    fm_unlock();
    c->rax = 0;
}

static void fmod_vcall_ok(CPU *c) { c->rax = 0; } // FMOD_OK
static void fmod_vcall_getinfo(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    if (c->r8) wr64(c->r8, (uint64_t)(uintptr_t)g_fmod_empty_name);
    c->rax = 0;
}
static void fmod_vcall_rdx_zero32(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    c->rax = 0;
}
static void fmod_vcall_rdx_one32(CPU *c) {
    if (c->rdx) wr32(c->rdx, 1);
    c->rax = 0;
}
static void fmod_vcall_rdx_zero64(CPU *c) {
    if (c->rdx) wr64(c->rdx, 0);
    c->rax = 0;
}
static void fmod_vcall_rdx_proj(CPU *c) {
    if (c->rdx) wr64(c->rdx, (uint64_t)(uintptr_t)&g_fmod_dummy_obj[FMOD_OBJ_PROJECT]);
    c->rax = 0;
}
static void fmod_vcall_rdx_chgroup(CPU *c) {
    if (c->rdx) wr64(c->rdx, (uint64_t)(uintptr_t)&chgroups[0]);
    c->rax = 0;
}
static void project_get_group(CPU *c) {
    fm_lock();
    FMProject *p = FM_HANDLE(projects, project_count, c->rcx);
    uint64_t grp = p ? (uint64_t)(uintptr_t)&project_groups[p - projects]
                     : (uint64_t)(uintptr_t)&g_fmod_dummy_obj[FMOD_OBJ_GROUP];
    fm_unlock();
    if (c->r9) wr64(c->r9, grp);
    c->rax = 0;
}
static void fmod_vcall_r9_group(CPU *c) {
    if (c->r9) wr64(c->r9, (uint64_t)(uintptr_t)&g_fmod_dummy_obj[FMOD_OBJ_GROUP]);
    c->rax = 0;
}
static uint64_t fmod_obj(int kind) {
    fm_lock();
    if (!g_fmod_inited) {
        g_fmod_inited = 1;
        ps_audio_init();
        uint64_t ok = PSRecompHostFn(fmod_vcall_ok, "fmod!ok");
        uint64_t info = PSRecompHostFn(fmod_vcall_getinfo, "fmod!getInfo");
        uint64_t z32 = PSRecompHostFn(fmod_vcall_rdx_zero32, "fmod!rdx_zero32");
        uint64_t o32 = PSRecompHostFn(fmod_vcall_rdx_one32, "fmod!rdx_one32");
        uint64_t z64 = PSRecompHostFn(fmod_vcall_rdx_zero64, "fmod!rdx_zero64");
        uint64_t r9_grp = PSRecompHostFn(fmod_vcall_r9_group, "fmod!r9_group");
        uint64_t by_name = PSRecompHostFn(event_by_name, "fmod!getEvent");
        uint64_t by_id = PSRecompHostFn(event_by_id, "fmod!getEventByIndex");
        uint64_t rdx_proj = PSRecompHostFn(fmod_vcall_rdx_proj, "fmod!rdx_proj");
        uint64_t rdx_cg = PSRecompHostFn(fmod_vcall_rdx_chgroup, "fmod!rdx_chgroup");

        for (int i = 0; i < 32; i++) {
            g_fmod_vtbl_generic[i] = ok;
            g_fmod_vtbl_project[i] = ok;
            g_fmod_vtbl_group[i] = ok;
            g_fmod_vtbl_category[i] = ok;
        }
        // FMOD::EventProject
        g_fmod_vtbl_project[1] = PSRecompHostFn(project_info, "fmod!projectInfo");
        uint64_t p_grp = PSRecompHostFn(project_get_group, "fmod!projGroup");
        g_fmod_vtbl_project[2] = p_grp;   // getGroup
        g_fmod_vtbl_project[3] = p_grp;   // getGroupByIndex
        g_fmod_vtbl_project[4] = z32;     // getNumGroups -> 0
        g_fmod_vtbl_project[5] = by_name;
        g_fmod_vtbl_project[6] = by_id;
        g_fmod_vtbl_project[7] = PSRecompHostFn(project_events, "fmod!getNumEvents");
        g_fmod_vtbl_project[12] = z64;    // getUserData

        // FMOD::EventGroup
        g_fmod_vtbl_group[0] = info;      // getInfo
        g_fmod_vtbl_group[3] = r9_grp;    // getGroup
        g_fmod_vtbl_group[4] = r9_grp;    // getGroupByIndex
        g_fmod_vtbl_group[5] = z64;       // getParentGroup
        g_fmod_vtbl_group[6] = rdx_proj;  // getParentProject
        g_fmod_vtbl_group[7] = z32;       // getNumGroups -> 0
        g_fmod_vtbl_group[8] = by_name;
        g_fmod_vtbl_group[9] = by_id;
        g_fmod_vtbl_group[10] = z32;      // getNumEvents -> 0
        g_fmod_vtbl_group[13] = z32;      // getNumProperties -> 0
        g_fmod_vtbl_group[14] = o32;      // getState -> READY
        g_fmod_vtbl_group[16] = z64;      // getUserData

        // FMOD::EventCategory
        g_fmod_vtbl_category[0] = PSRecompHostFn(cat_get_info, "fmod!catGetInfo");
        g_fmod_vtbl_category[1] = PSRecompHostFn(cat_get_category, "fmod!catGetCat");
        g_fmod_vtbl_category[2] = PSRecompHostFn(cat_get_category, "fmod!catGetCatIdx");
        g_fmod_vtbl_category[3] = z32;    // getNumCategories -> 0
        g_fmod_vtbl_category[4] = by_id;
        g_fmod_vtbl_category[5] = z32;    // getNumEvents -> 0
        g_fmod_vtbl_category[6] = z64;    // getParentCategory
        g_fmod_vtbl_category[7] = PSRecompHostFn(cat_stop_all, "fmod!catStopAll");
        g_fmod_vtbl_category[8] = PSRecompHostFn(cat_set_volume, "fmod!catSetVol");
        g_fmod_vtbl_category[9] = PSRecompHostFn(cat_get_volume, "fmod!catGetVol");
        g_fmod_vtbl_category[10] = PSRecompHostFn(cat_set_pitch, "fmod!catSetPitch");
        g_fmod_vtbl_category[11] = PSRecompHostFn(cat_get_pitch, "fmod!catGetPitch");
        g_fmod_vtbl_category[12] = PSRecompHostFn(cat_set_paused, "fmod!catSetPaused");
        g_fmod_vtbl_category[13] = PSRecompHostFn(cat_get_paused, "fmod!catGetPaused");
        g_fmod_vtbl_category[14] = PSRecompHostFn(cat_set_mute, "fmod!catSetMute");
        g_fmod_vtbl_category[15] = PSRecompHostFn(cat_get_mute, "fmod!catGetMute");
        g_fmod_vtbl_category[16] = rdx_cg;// getChannelGroup

        for (int i = 0; i < 16; i++) g_fmod_dummy_obj[i] = (uint64_t)(uintptr_t)g_fmod_vtbl_generic;
        g_fmod_dummy_obj[FMOD_OBJ_PROJECT] = (uint64_t)(uintptr_t)g_fmod_vtbl_project;
        g_fmod_dummy_obj[FMOD_OBJ_GROUP] = (uint64_t)(uintptr_t)g_fmod_vtbl_group;
        g_fmod_dummy_obj[FMOD_OBJ_CATEGORY] = (uint64_t)(uintptr_t)g_fmod_vtbl_category;
        init_default_categories_locked();
    }
    fm_unlock();
    return (uint64_t)(uintptr_t)&g_fmod_dummy_obj[kind & 15];
}

static inline uint64_t fmod_arg5(const CPU *c) { return rds64(c->rsp + 0x28); }
static inline uint64_t fmod_arg6(const CPU *c) { return rds64(c->rsp + 0x30); }
static inline uint64_t fmod_arg7(const CPU *c) { return rds64(c->rsp + 0x38); }

#define FMOD_OK_STUB(name) void name(CPU *c) { (void)c; c->rax = 0; }

// ---- fmod_event64.dll ----

void I_fmod_event64_dll_FMOD_EventSystem_Create(CPU *c) {
    if (c->rcx) wr64(c->rcx, fmod_obj(0));
    c->rax = 0;
}
void I_fmod_event64_dll__getSystemObject_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVSystem_2__Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, fmod_obj(1));
    c->rax = 0;
}
void I_fmod_event64_dll__load_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAUFMOD_EVENT_LOADINFO__PEAPEAVEventProject_2__Z(CPU *c) {
    fmod_obj(FMOD_OBJ_EVSYS);
    PSFev fev;
    uint32_t size = c->r8 && rd32(c->r8) >= 24 ? rd32(c->r8 + 20) : 0;
    if (!fev_parse(&fev, (const uint8_t *)(uintptr_t)c->rdx, size)) {
        fm_result(c, c->r9, NULL);
        return;
    }
    fm_lock();
    FMProject *p = register_project(&fev);
    float cat_vols[FM_CATEGORIES], cat_pitch[FM_CATEGORIES];
    uint8_t cat_valid[FM_CATEGORIES];
    for (int i = 0; i < FM_CATEGORIES; ++i) {
        cat_valid[i] = (p && categories[i].in_use) ? 1u : 0u;
        cat_vols[i] = categories[i].volume;
        cat_pitch[i] = categories[i].pitch_raw;
    }
    if (fm_trace_enabled()) {
        fprintf(stderr, "[fmod] load fev='%s' size=%u keys=%u\n", fev.name, size, p ? p->count : 0);
    }
    if (c->r9) wr64(c->r9, (uintptr_t)p);
    c->rax = p ? 0 : FM_INVALID;
    fm_unlock();
    for (int i = 0; i < FM_CATEGORIES; ++i) {
        if (!cat_valid[i]) continue;
        if (i == 0) ps_audio_set_master_volume(cat_vols[i]);
        else ps_audio_set_category_volume((uint8_t)i, cat_vols[i]);
        ps_audio_set_category_pitch((uint8_t)i, pitch_units_to_mult(cat_pitch[i], FM_PITCH_RAW));
    }
}
void I_fmod_event64_dll__getProject_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVEventProject_2__Z(CPU *c) {
    fm_lock();
    fm_result(c, c->r8, project_named((const char *)(uintptr_t)c->rdx));
    fm_unlock();
}
void I_fmod_event64_dll__getProjectByIndex_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVEventProject_2__Z(CPU *c) {
    fm_lock();
    uint32_t id = (uint32_t)c->rdx;
    fm_result(c, c->r8, id < project_count ? &projects[id] : NULL);
    fm_unlock();
}
void I_fmod_event64_dll__getNumProjects_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    fm_lock();
    if (c->rdx) wr32(c->rdx, project_count);
    fm_unlock();
    c->rax = 0;
}
void I_fmod_event64_dll__getGroup_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBD_NPEAPEAVEventGroup_2__Z(CPU *c) {
    if (c->r9) wr64(c->r9, fmod_obj(3));
    c->rax = 0;
}
void I_fmod_event64_dll__getParentGroup_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVEventGroup_2__Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(keys, key_count, c->rcx);
    uint64_t grp = (key && key->proj_idx < project_count)
        ? (uint64_t)(uintptr_t)&project_groups[key->proj_idx]
        : (uint64_t)(uintptr_t)&g_fmod_dummy_obj[FMOD_OBJ_GROUP];
    fm_unlock();
    if (c->rdx) wr64(c->rdx, grp);
    c->rax = 0;
}
void I_fmod_event64_dll__getEvent_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAPEAVEvent_2__Z(CPU *c) {
    const char *path = (const char *)(uintptr_t)c->rdx;
    const char *slash1 = path ? strchr(path, '/') : NULL;
    if (!slash1) {
        if (c->r9) wr64(c->r9, 0);
        c->rax = 44; // FMOD_ERR_EVENT_NOTFOUND
        return;
    }
    char proj_prefix[128];
    size_t plen = (size_t)(slash1 - path);
    if (plen >= sizeof proj_prefix) plen = sizeof proj_prefix - 1;
    memcpy(proj_prefix, path, plen);
    proj_prefix[plen] = '\0';
    const char *last_slash = strrchr(path, '/');
    const char *name = last_slash ? last_slash + 1 : path;

    fm_lock();
    FMProject *p = project_named(proj_prefix);
    const FMKey *key = NULL;
    if (p && name && name[0]) {
        for (unsigned i = p->first; i < p->first + p->count; ++i) {
            if (!strcmp(keys[i].name, name)) { key = &keys[i]; break; }
        }
    }
    if (key) {
        event_result(c, key, key->name);
    } else if (p && !(c->r8 & FM_INFOONLY) && name && name[0]) {
        event_result(c, NULL, name);
    } else {
        if (c->r9) wr64(c->r9, 0);
        c->rax = 44; // FMOD_ERR_EVENT_NOTFOUND
    }
    fm_unlock();
}
void I_fmod_event64_dll__getEventBySystemID_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__IIPEAPEAVEvent_2__Z(CPU *c) {
    event_by_id(c);
}
void I_fmod_event64_dll__getCategory_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVEventCategory_2__Z(CPU *c) {
    fmod_obj(FMOD_OBJ_EVSYS);
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    uint8_t idx = (v && v->category < FM_CATEGORIES && categories[v->category].in_use) ? v->category : 0;
    if (c->rdx) wr64(c->rdx, (uintptr_t)&categories[idx]);
    fm_unlock();
    c->rax = 0;
}
void I_fmod_event64_dll__getCategory_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVEventCategory_2__Z(CPU *c) {
    fmod_obj(FMOD_OBJ_EVSYS);
    const char *name = (const char *)(uintptr_t)c->rdx;
    fm_lock();
    FMCategory *cat = get_or_create_category_locked(name);
    if (c->r8) wr64(c->r8, (uintptr_t)cat);
    fm_unlock();
    c->rax = 0;
}
void I_fmod_event64_dll__getCategoryByIndex_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVEventCategory_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    c->rax = 36; // FMOD_ERR_INVALID_PARAM
}
void I_fmod_event64_dll__getChannelGroup_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVChannelGroup_2__Z(CPU *c) {
    fmod_obj(FMOD_OBJ_EVSYS);
    if (c->rdx) wr64(c->rdx, (uintptr_t)&chgroups[0]);
    c->rax = 0;
}
void I_fmod_event64_dll__getParameter_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVEventParameter_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fmod_obj(7));
    c->rax = 0;
}
void I_fmod_event64_dll__getParameterByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVEventParameter_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    c->rax = 36;
}
void I_fmod_event64_dll__getNumParameters_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    c->rax = 0;
}
void I_fmod_event64_dll__getInfo_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAHPEAPEADPEAUFMOD_EVENT_INFO___Z(CPU *c) {
    char wb_names[PS_FEV_MAX_LAYERS][64];
    uint8_t wb_types[PS_FEV_MAX_LAYERS];
    uint32_t wb_used = 0;

    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(keys, key_count, c->rcx);
    const char *label = key ? key->name : (v && v->raw_name[0] ? v->raw_name : g_fmod_empty_name);
    uint32_t mh0 = (v && v->mix_count > 0) ? v->mix_handles[0] : 0;
    uint32_t len_ms = v ? v->length_ms : 0;
    if (key) {
        const PSFevGraph *g = NULL;
        const PSFevEvent *ev = key_fev_event_locked(key, &g);
        if (ev && g) {
            for (uint8_t li = 0; li < ev->layer_count; ++li) {
                uint16_t sidx = ev->sdef_idx[li];
                if (sidx >= g->sdef_count) continue;
                const PSFevSdef *sd = &g->sdefs[sidx];
                for (uint16_t ei = 0; ei < sd->entry_count && sd->first_entry + ei < g->entry_count; ++ei) {
                    const PSFevSdefEntry *ent = &g->entries[sd->first_entry + ei];
                    if (!len_ms && ent->length_ms) len_ms = ent->length_ms;
                    if (ent->wb_idx >= g->wb_count) continue;
                    const char *wn = g->wavebanks[ent->wb_idx];
                    int dup = 0;
                    for (uint32_t k = 0; k < wb_used; ++k) {
                        if (strcmp(wb_names[k], wn) == 0) { dup = 1; break; }
                    }
                    if (!dup && wb_used < PS_FEV_MAX_LAYERS) {
                        snprintf(wb_names[wb_used], sizeof wb_names[0], "%s", wn);
                        wb_types[wb_used] = g->wb_types ? g->wb_types[ent->wb_idx] : 1u;
                        ++wb_used;
                    }
                }
            }
        }
    }
    int active = (v && v->remaining) ? 1 : 0;
    uint32_t local_id = key ? key->local_id : 0;
    uint32_t sys_id = key ? (uint32_t)(key - keys) : 0;
    int ok = (key || v) ? 1 : 0;
    fm_unlock();

    uint32_t pos_ms = mh0 ? ps_audio_voice_position_ms(mh0) : 0;
    if (c->rdx) wr32(c->rdx, local_id);
    if (c->r8) wr64(c->r8, (uintptr_t)label);
    if (c->r9) {
        // FMOD_EVENT_INFO. Fill wavebankinfo if caller provided an array.
        uint32_t max_wb = rd32(c->r9 + 20);
        uint64_t wb_arr = rd64(c->r9 + 24);
        uint32_t out_wb = 0;
        if (wb_arr && max_wb > 0 && wb_used > 0) {
            out_wb = wb_used < max_wb ? wb_used : max_wb;
            for (uint32_t k = 0; k < out_wb; ++k) {
                uint64_t dst = wb_arr + (uint64_t)k * 0x120ULL;
                memset((void *)(uintptr_t)dst, 0, 0x120);
                snprintf((char *)(uintptr_t)dst, 256, "%s", wb_names[k]);
                wr32(dst + 0x11c, (uint32_t)wb_types[k]); // 0=stream, 1=load into memory
            }
        }
        wr32(c->r9 + 4, pos_ms);
        wr32(c->r9 + 8, len_ms);
        wr32(c->r9 + 12, active);
        wr32(c->r9 + 16, active);
        wr32(c->r9 + 20, out_wb);
        wr32(c->r9 + 32, local_id);
        wr32(c->r9 + 36, sys_id);
        wr32(c->r9 + 44, 0); // no instance list
    }
    c->rax = ok ? 0 : FM_INVALID;
}
void I_fmod_event64_dll__getInfo_EventParameter_FMOD__QEAA_AW4FMOD_RESULT__PEAHPEAPEAD_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    if (c->r8) wr64(c->r8, (uint64_t)(uintptr_t)g_fmod_empty_name);
    c->rax = 0;
}
void I_fmod_event64_dll__getPaused_Event_FMOD__QEAA_AW4FMOD_RESULT__PEA_N_Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    if (c->rdx) wr8(c->rdx, v && v->paused);
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
}
void I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    FMKey *key = FM_HANDLE(keys, key_count, c->rcx);
    uint32_t state = key ? FM_STATE_INFOONLY : v ? FM_STATE_READY : 0;
    if (v && v->remaining) state |= FM_STATE_PLAYING;
    if (c->rdx) wr32(c->rdx, state);
    c->rax = state ? 0 : FM_INVALID;
    fm_unlock();
}
void I_fmod_event64_dll__getValue_EventParameter_FMOD__QEAA_AW4FMOD_RESULT__PEAM_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 0);
    c->rax = 0;
}
void I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(CPU *c) {
    const char *prop = (const char *)(uintptr_t)c->rdx;
    uint64_t out = c->r8;
    if (!prop || !out) { c->rax = FM_INVALID; return; }
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(keys, key_count, c->rcx);
    const PSFevEvent *ev = key_fev_event_locked(key, NULL);
    uint32_t res = 44; // FMOD_ERR_EVENT_NOTFOUND
    if (ev) {
        if (fm_strcasecmp(prop, "playDistance") == 0 && ev->has_play_dist) {
            wr_f32_guest(out, ev->play_dist);
            res = 0;
        } else if (fm_strcasecmp(prop, "stopDistance") == 0 && ev->has_stop_dist) {
            wr_f32_guest(out, ev->stop_dist);
            res = 0;
        } else if (fm_strcasecmp(prop, "returnType") == 0 && ev->has_return_type) {
            wr32(out, (uint32_t)ev->return_type);
            res = 0;
        } else if (fm_strcasecmp(prop, "NoHDR") == 0 && ev->has_no_hdr) {
            wr32(out, (uint32_t)ev->no_hdr);
            res = 0;
        }
    }
    fm_unlock();
    c->rax = res;
}

void I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(CPU *c) {
    int idx = (int)c->rdx;
    uint64_t out = c->r8;
    if (!out) { c->rax = FM_INVALID; return; }
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(keys, key_count, c->rcx);
    const PSFevEvent *ev = key_fev_event_locked(key, NULL);
    switch (idx) {
        case 1:  wr_f32_guest(out, ev ? ev->volume : 1.0f); break; // VOLUME
        case 2:  wr_f32_guest(out, ev ? ev->vol_rand : 0.0f); break;
        case 3: case 4: case 5: case 6: // Pitch in raw units, octaves, semitones, tones
            wr_f32_guest(out, ev ? ev->pitch * pitch_units_per_raw[idx - 3] : 0.0f);
            break;
        case 7: case 8: case 9: case 10: // Pitch randomization, same unit order
            wr_f32_guest(out, ev ? ev->pitch_rand * pitch_units_per_raw[idx - 7] : 0.0f);
            break;
        case 11: wr32(out, ev ? ev->priority : 128u); break;       // PRIORITY
        case 12: wr32(out, (ev && ev->max_playbacks) ? ev->max_playbacks : 5u); break; // MAX_PLAYBACKS
        case 13: wr32(out, ev && ev->max_behavior ? ev->max_behavior : FM_STEAL_OLDEST); break;
        case 14: wr32(out, (ev && ev->mode) ? (uint32_t)ev->mode : 0x08u); break;      // MODE (2D/3D)
        case 16: wr32(out, ev ? ev->rolloff : 0u); break;
        case 17: wr_f32_guest(out, ev ? ev->min_dist : 1.0f); break;                   // 3D_MINDISTANCE
        case 18: wr_f32_guest(out, (ev && ev->max_dist > 0.0f) ? ev->max_dist : 100.0f); break; // 3D_MAXDISTANCE
        case 35: wr32(out, ev ? (uint32_t)ev->oneshot : 1u); break;// ONESHOT
        case 36: wr32(out, ev ? ev->fade_in_ms : 0u); break;
        case 37: wr32(out, ev ? ev->fade_out_ms : 0u); break;
        default: wr32(out, 0u); break;
    }
    fm_unlock();
    c->rax = 0;
}
void I_fmod_event64_dll__getReverbPreset_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAUFMOD_REVERB_PROPERTIES__PEAH_Z(CPU *c) {
    if (c->r9) wr32(c->r9, 0);
    c->rax = 0;
}
void I_fmod_event64_dll__getReverbPresetByIndex_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEAUFMOD_REVERB_PROPERTIES__PEAPEAD_Z(CPU *c) {
    if (c->r9) wr64(c->r9, 0);
    c->rax = 36;
}
void I_fmod_event64_dll__get3DListenerAttributes_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEAUFMOD_VECTOR__000_Z(CPU *c) {
    fm_lock();
    if (c->r8) memcpy((void *)(uintptr_t)c->r8, g_listener_pos, 12);
    if (c->r9) memcpy((void *)(uintptr_t)c->r9, g_listener_vel, 12);
    if (fmod_arg5(c)) memcpy((void *)(uintptr_t)fmod_arg5(c), g_listener_fwd, 12);
    if (fmod_arg6(c)) memcpy((void *)(uintptr_t)fmod_arg6(c), g_listener_up, 12);
    fm_unlock();
    c->rax = 0;
}

FMOD_OK_STUB(I_fmod_event64_dll__init_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HIPEAXI_Z)

void I_fmod_event64_dll__preloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDHPEAVSound_2__N_Z(CPU *c) {
    fmod_obj(FMOD_OBJ_EVSYS);
    const char *filename = (const char *)(uintptr_t)c->rdx;
    int stream_inst = (int)c->r8;
    uint64_t sound_ptr = c->r9;
    int unload_prev = (uint8_t)fmod_arg5(c) != 0;

    char key[128];
    normalize_bank_key(filename, key);
    if (!key[0]) {
        c->rax = 0;
        return;
    }

    Fsb5Bank *bank = NULL;
    fm_lock();
    FMSound *snd = FM_HANDLE(sounds, FM_SOUNDS, sound_ptr);
    if (snd && snd->in_use && snd->bank) {
        bank = fsb5_retain(snd->bank);
    }
    fm_unlock();

    if (!bank && filename && filename[0]) {
        char resolved[2048];
        if (resolve_audio_file(filename, resolved, sizeof(resolved))) {
            bank = fsb5_open_file(resolved);
        }
    }
    if (fm_trace_enabled()) {
        fprintf(stderr, "[fmod] preloadFSB name='%s' key='%s' inst=%d bank=%p samples=%u\n",
                filename ? filename : "(null)", key, stream_inst, (void *)bank,
                bank ? fsb5_sample_count(bank) : 0);
    }

    if (bank) {
        Fsb5Bank *old_bank = NULL;
        fm_lock();
        int free_slot = -1;
        for (int i = 0; i < FM_PRELOADS; ++i) {
            if (preloads[i].bank && strcmp(preloads[i].bank_key, key) == 0 &&
                preloads[i].stream_instance == stream_inst) {
                if (unload_prev || preloads[i].bank != bank) {
                    old_bank = preloads[i].bank;
                    preloads[i].bank = bank;
                    bank = NULL;
                }
                // Already registered. A repeat with the same bank and no
                // replacement must drop the extra retain after unlocking.
                free_slot = -1;
                break;
            }
            if (!preloads[i].bank && free_slot < 0) free_slot = i;
        }
        if (bank && free_slot >= 0) {
            snprintf(preloads[free_slot].bank_key, sizeof(preloads[free_slot].bank_key), "%s", key);
            preloads[free_slot].stream_instance = stream_inst;
            preloads[free_slot].bank = bank;
            bank = NULL;
        }
        fm_unlock();
        if (old_bank) fsb5_release(old_bank);
        if (bank) fsb5_release(bank);
    }
    c->rax = 0;
}

void PSRecompFmodReset(void) {
    ps_audio_stop_all();
    Fsb5Bank *to_release[FM_PRELOADS + FM_STREAM_LRU + FM_SOUNDS];
    int n = 0;
    fm_lock();
    for (int i = 0; i < FM_PRELOADS; ++i) {
        if (preloads[i].bank) {
            to_release[n++] = preloads[i].bank;
            preloads[i].bank = NULL;
            preloads[i].bank_key[0] = '\0';
            preloads[i].stream_instance = 0;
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
        if (sounds[i].bank) {
            to_release[n++] = sounds[i].bank;
            sounds[i].bank = NULL;
        }
        sounds[i].in_use = 0;
        sounds[i].subsound = 0;
        sounds[i].bank_key[0] = '\0';
    }
    for (unsigned i = 0; i < project_count; ++i) {
        if (projects[i].has_graph) {
            fev_graph_free(&projects[i].graph);
            projects[i].has_graph = 0;
        }
    }
    memset(voices, 0, sizeof voices);
    active_voice_count = 0;
    memset(recent_effects, 0, sizeof recent_effects);
    memset(categories, 0, sizeof categories);
    memset(chgroups, 0, sizeof chgroups);
    init_default_categories_locked();
    g_media_path[0] = '\0';
    memset(g_listener_pos, 0, sizeof g_listener_pos);
    memset(g_listener_vel, 0, sizeof g_listener_vel);
    g_listener_fwd[0] = 0.0f; g_listener_fwd[1] = 0.0f; g_listener_fwd[2] = 1.0f;
    g_listener_up[0]  = 0.0f; g_listener_up[1]  = 1.0f; g_listener_up[2]  = 0.0f;
    g_voice_start_seq = 0;
    project_count = key_count = next_voice = 0;
    atomic_store_explicit(&g_starts, 0, memory_order_relaxed);
    atomic_store_explicit(&g_started, 0, memory_order_relaxed);
    atomic_store_explicit(&g_audible, 0, memory_order_relaxed);
    atomic_store_explicit(&g_steals, 0, memory_order_relaxed);
    atomic_store_explicit(&g_bank_unloads, 0, memory_order_relaxed);
    atomic_store_explicit(&g_fmod_perf_ns, 0, memory_order_relaxed);
    atomic_store_explicit(&g_fmod_perf_calls, 0, memory_order_relaxed);
    fm_unlock();
    loose_lock();
    free(g_loose_entries);
    g_loose_entries = NULL;
    g_loose_entry_count = g_loose_entry_cap = g_loose_file_count = 0;
    g_loose_indexed = 0;
    loose_unlock();
    for (int i = 0; i < n; ++i) fsb5_release(to_release[i]);
}

void I_fmod_event64_dll__release_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    PSRecompFmodReset();
    c->rax = 0;
}

void I_fmod_event64_dll__set3DAttributes_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_VECTOR__00_Z(CPU *c) {
    c->rax = 0;
    if (!c->rdx) return;
    float pos[3];
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    // Position can drive a distance envelope even on a 2D event. Preserve
    // its stereo mix instead of enabling 3D panning or inverse rolloff.
    int spatial = 0;
    if (v) {
        if (v->mix_count && g_voice_start_seq - v->start_seq < FM_RECENT)
            recent_effects[v->start_seq % FM_RECENT].position_update = 1;
        memcpy(pos, (const void *)(uintptr_t)c->rdx, sizeof pos);
        memcpy(v->pos, pos, sizeof pos);
        if (!v->is_2d_locked) v->is_3d = 1;
        spatial = v->is_3d;
        mc = v->mix_count;
        memcpy(mhs, v->mix_handles, mc * sizeof(*mhs));
    }
    fm_unlock();
    for (uint8_t i = 0; i < mc; ++i) {
        if (mhs[i]) ps_audio_voice_set_position(mhs[i], pos, spatial);
    }
}

void I_fmod_event64_dll__set3DListenerAttributes_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEBUFMOD_VECTOR__000_Z(CPU *c) {
    float pos[3], fwd[3], up[3];
    const float *p_pos = NULL, *p_fwd = NULL, *p_up = NULL;
    fm_lock();
    if (c->r8) {
        memcpy(g_listener_pos, (const void *)(uintptr_t)c->r8, 12);
        memcpy(pos, g_listener_pos, 12);
        p_pos = pos;
    }
    if (c->r9) memcpy(g_listener_vel, (const void *)(uintptr_t)c->r9, 12);
    if (fmod_arg5(c)) {
        memcpy(g_listener_fwd, (const void *)(uintptr_t)fmod_arg5(c), 12);
        memcpy(fwd, g_listener_fwd, 12);
        p_fwd = fwd;
    }
    if (fmod_arg6(c)) {
        memcpy(g_listener_up, (const void *)(uintptr_t)fmod_arg6(c), 12);
        memcpy(up, g_listener_up, 12);
        p_up = up;
    }
    fm_unlock();
    ps_audio_set_listener(p_pos, p_fwd, p_up);
    c->rax = 0;
}

FMOD_OK_STUB(I_fmod_event64_dll__set3DNumListeners_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__H_Z)

void I_fmod_event64_dll__setCallback_Event_FMOD__QEAA_AW4FMOD_RESULT__P6A_AW43_PEAUFMOD_EVENT__W4FMOD_EVENT_CALLBACKTYPE__PEAX22_Z2_Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    if (v) { v->callback = c->rdx; v->userdata = c->r8; }
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
}

FMOD_OK_STUB(I_fmod_event64_dll__setLanguage_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBD_Z)

void I_fmod_event64_dll__setMediaPath_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBD_Z(CPU *c) {
    const char *path = (const char *)(uintptr_t)c->rdx;
    fm_lock();
    g_media_path[0] = '\0';
    if (path && path[0]) {
        size_t j = 0;
        for (size_t i = 0; path[i] && j + 1 < sizeof(g_media_path); ++i) {
            g_media_path[j++] = (path[i] == '\\') ? '/' : path[i];
        }
        while (j > 0 && g_media_path[j - 1] == '/') --j;
        g_media_path[j] = '\0';
    }
    fm_unlock();
    c->rax = 0;
}

void I_fmod_event64_dll__setMute_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(CPU *c) {
    int muted = (uint8_t)c->rdx != 0;
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    if (v) {
        v->muted = (uint8_t)muted;
        mc = v->mix_count;
        for (uint8_t i = 0; i < mc; ++i) mhs[i] = v->mix_handles[i];
    }
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
    for (uint8_t i = 0; i < mc; ++i) {
        if (mhs[i]) ps_audio_voice_set_mute(mhs[i], muted);
    }
}

void I_fmod_event64_dll__setPaused_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(CPU *c) {
    int paused = (uint8_t)c->rdx != 0;
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    if (v) {
        v->paused = paused;
        mc = v->mix_count;
        for (uint8_t i = 0; i < mc; ++i) mhs[i] = v->mix_handles[i];
    }
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
    for (uint8_t i = 0; i < mc; ++i) {
        if (mhs[i]) ps_audio_voice_set_paused(mhs[i], paused);
    }
}

void I_fmod_event64_dll__setPitch_Event_FMOD__QEAA_AW4FMOD_RESULT__MW4FMOD_EVENT_PITCHUNITS___Z(CPU *c) {
    float pitch = pitch_units_to_mult(c->xmm[1].f[0], (uint32_t)c->r8);
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    float lpitches[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    if (v) {
        v->pitch = pitch;
        float eff_pitch = pitch * v->base_pitch;
        mc = v->mix_count;
        for (uint8_t i = 0; i < mc; ++i) {
            mhs[i] = v->mix_handles[i];
            lpitches[i] = eff_pitch * v->layer_pitch[i];
        }
    }
    fm_unlock();
    for (uint8_t i = 0; i < mc; ++i) {
        if (mhs[i]) ps_audio_voice_set_pitch(mhs[i], lpitches[i]);
    }
    c->rax = 0;
}

FMOD_OK_STUB(I_fmod_event64_dll__setPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z)
FMOD_OK_STUB(I_fmod_event64_dll__setReverbProperties_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_REVERB_PROPERTIES___Z)
FMOD_OK_STUB(I_fmod_event64_dll__setValue_EventParameter_FMOD__QEAA_AW4FMOD_RESULT__M_Z)

void I_fmod_event64_dll__setVolume_Event_FMOD__QEAA_AW4FMOD_RESULT__M_Z(CPU *c) {
    float vol = c->xmm[1].f[0];
    if (!isfinite(vol) || vol < 0.0f) vol = 0.0f;
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    float lvols[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    if (v) {
        v->volume = vol;
        float eff_vol = vol * v->base_vol;
        mc = v->mix_count;
        for (uint8_t i = 0; i < mc; ++i) {
            mhs[i] = v->mix_handles[i];
            lvols[i] = eff_vol * v->layer_vol[i];
        }
    }
    fm_unlock();
    for (uint8_t i = 0; i < mc; ++i) {
        if (mhs[i]) ps_audio_voice_set_volume(mhs[i], lvols[i]);
    }
    c->rax = 0;
}

typedef struct {
    Fsb5Bank *bank;
    char loose_key[64];
    uint32_t sample_idx;
    uint32_t length_ms;
    float vol_mult;
    float pitch_mult;
    PsAudioDistanceCurve distance_curve;
    int looping;
} FMLayerPlan;

void I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    uint64_t ft0 = fmod_now_ns();
    atomic_fetch_add(&g_starts, 1);
    FMLayerPlan plans[PS_FEV_MAX_LAYERS];
    memset(plans, 0, sizeof plans);
    uint8_t plan_count = 0;
    uint32_t old_mhs[PS_FEV_MAX_LAYERS * 2]; // previous playback and optional victim
    uint8_t old_mc = 0;
    PsAudioPlayParams base_params;
    memset(&base_params, 0, sizeof base_params);
    int start_paused = 0, start_muted = 0;
    int used_graph = 0;
    char ev_copy[64] = {0};

    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    if (!v) {
        fm_unlock();
        c->rax = FM_INVALID;
        atomic_fetch_add(&g_started, 1);
        return;
    }
    const PSFevGraph *g = NULL;
    const PSFevEvent *ev = key_fev_event_locked(v->key, &g);
    // Two handles may have been acquired before either started.
    FMVoice *victim = limited_instance_locked(v->key, ev, v);
    if (victim && ev->max_behavior == FM_REJECT_NEW) {
        fm_unlock();
        c->rax = FM_EVENT_FAILED;
        atomic_fetch_add(&g_started, 1);
        return;
    }
    for (uint8_t i = 0; i < v->mix_count && old_mc < sizeof(old_mhs) / sizeof(old_mhs[0]); ++i) {
        if (v->mix_handles[i]) old_mhs[old_mc++] = v->mix_handles[i];
        v->mix_handles[i] = 0;
    }
    v->mix_count = 0;
    v->has_audio = 0;

    const char *ev_name = v->key ? v->key->name : v->raw_name;
    if (ev_name) snprintf(ev_copy, sizeof ev_copy, "%s", ev_name);

    if (victim) {
        for (uint8_t k = 0; k < victim->mix_count; ++k) {
            if (victim->mix_handles[k]) old_mhs[old_mc++] = victim->mix_handles[k];
            victim->mix_handles[k] = 0;
        }
        victim->mix_count = 0;
        victim->has_audio = 0;
        victim->paused = 0;
        victim->stolen = 1;
        atomic_fetch_add(&g_steals, 1);
        victim->remaining = 1; // deliver FM_FINISHED on next EventSystem::update
    }
    v->stolen = 0;
    uint64_t start_seq = v->start_seq = ++g_voice_start_seq;
    FMRecentEffect *recent = &recent_effects[start_seq % FM_RECENT];
    *recent = (FMRecentEffect){ .spatial = v->is_3d };
    if (ev && !strcmp(ev->category, "SE") && strlen(ev->name) == 10)
        memcpy(recent->name, ev->name, sizeof recent->name);

    base_params.volume = v->volume * v->base_vol;
    base_params.fade_in_ms = ev ? ev->fade_in_ms : 0;
    base_params.pitch = v->pitch * v->base_pitch;
    base_params.is_3d = v->is_3d;
    if (ev) {
        float max_d = ev->max_dist > 0.5f ? ev->max_dist : (ev->has_stop_dist && ev->stop_dist > 0.5f ? ev->stop_dist : 40.0f);
        base_params.min_dist = ev->min_dist;
        base_params.max_dist = max_d;
    } else {
        base_params.min_dist = 2.0f;
        base_params.max_dist = 80.0f;
    }
    memcpy(base_params.pos, v->pos, sizeof base_params.pos);
    base_params.category = v->category;
    start_paused = v->paused;
    start_muted = v->muted;

    if (ev && g && ev->layer_count > 0) {
        used_graph = 1;
        float ev_vr = (ev->vol_rand > 0.0f && ev->vol_rand < 1.0f)
            ? (1.0f - fmod_rand01() * ev->vol_rand) : 1.0f;
        float event_pitch_offset = (ev->pitch_rand > 0.0f)
            ? ((fmod_rand01() * 2.0f - 1.0f) * ev->pitch_rand) : 0.0f;
        for (uint8_t li = 0; li < ev->layer_count && plan_count < PS_FEV_MAX_LAYERS; ++li) {
            const PSFevSdefEntry *ent = pick_weighted_entry(g, ev->sdef_idx[li]);
            if (!ent || ent->wb_idx >= g->wb_count) continue;
            const PSFevSdef *sd = &g->sdefs[ev->sdef_idx[li]];
            float sd_vol = sd->volume;
            if (sd->vol_rand > 0.0f && sd->vol_rand < 1.0f) {
                sd_vol *= sd->vol_rand + fmod_rand01() * (1.0f - sd->vol_rand);
            }
            float layer_pitch_raw = event_pitch_offset + sd->pitch;
            if (sd->pitch_rand > 0.0f) {
                layer_pitch_raw += (fmod_rand01() * 2.0f - 1.0f) * sd->pitch_rand;
            }
            float lpit = pitch_units_to_mult(layer_pitch_raw, FM_PITCH_RAW);
            const char *wb_key = g->wavebanks[ent->wb_idx];
            FMLayerPlan *pl = &plans[plan_count++];
            pl->bank = find_loaded_bank_by_key_locked(wb_key);
            if (!pl->bank) snprintf(pl->loose_key, sizeof pl->loose_key, "%s", wb_key);
            pl->sample_idx = ent->subsound_idx;
            pl->length_ms = ent->length_ms;
            pl->vol_mult = ev_vr * sd_vol;
            if (ev->curve_id[li]) {
                const PsAudioDistanceCurve *curve = &g->curves[ev->curve_id[li] - 1];
                if (ev->curve_max > ev->curve_min) {
                    pl->distance_curve = *curve;
                    base_params.min_dist = ev->curve_min;
                    base_params.max_dist = ev->curve_max;
                } else {
                    pl->vol_mult *= curve->points[0].gain;
                }
            }
            pl->pitch_mult = lpit;
            pl->looping = (ev->sdef_loop[li] != 1) ? 1 : 0;
        }
    }
    if (!used_graph) {
        Fsb5Bank *b = NULL;
        uint32_t sidx = 0;
        if (find_sample_across_banks_locked(ev_copy, &b, &sidx)) {
            FMLayerPlan *pl = &plans[plan_count++];
            pl->bank = b;
            pl->sample_idx = sidx;
            pl->vol_mult = 1.0f;
            pl->pitch_mult = 1.0f;
            pl->looping = (ev_copy[0] == 'm' || ev_copy[0] == 'M' || ev_copy[0] == 'a' || ev_copy[0] == 'A') ? 1 : 0;
        }
    }
    v->remaining = FM_CUE_UPDATES;
    fm_voice_activate_locked(v);
    fm_unlock();

    for (uint8_t i = 0; i < old_mc; ++i) {
        if (old_mhs[i]) ps_audio_stop(old_mhs[i]);
    }

    // Resolve any loose disk-backed wavebanks outside fm_lock.
    for (uint8_t i = 0; i < plan_count; ++i) {
        if (!plans[i].bank && plans[i].loose_key[0]) {
            plans[i].bank = open_loose_bank_by_key_unlocked(plans[i].loose_key);
        }
    }
    // Name-based loose fallback only if the event had no LGCY graph mapping.
    if (plan_count == 0 && !used_graph && ev_copy[0]) {
        Fsb5Bank *b = NULL;
        uint32_t sidx = 0;
        if (find_loose_sample_unlocked(ev_copy, &b, &sidx)) {
            FMLayerPlan *pl = &plans[plan_count++];
            pl->bank = b;
            pl->sample_idx = sidx;
            pl->vol_mult = 1.0f;
            pl->pitch_mult = 1.0f;
            pl->looping = (ev_copy[0] == 'm' || ev_copy[0] == 'M' || ev_copy[0] == 'a' || ev_copy[0] == 'A') ? 1 : 0;
        }
    }

    uint32_t new_mhs[PS_FEV_MAX_LAYERS] = {0};
    float new_lvols[PS_FEV_MAX_LAYERS];
    float new_lpits[PS_FEV_MAX_LAYERS];
    uint8_t new_mc = 0;
    uint32_t max_len_ms = 0;
    for (uint8_t i = 0; i < plan_count; ++i) {
        Fsb5Bank *b = plans[i].bank;
        if (!b) continue;
        const Fsb5Sample *samp = fsb5_get_sample(b, plans[i].sample_idx);
        float lv = plans[i].vol_mult;
        float lp_mul = plans[i].pitch_mult;
        if (fm_trace_enabled()) {
            fprintf(stderr, "[fmod] start ev='%s' layer=%u/%u found=%d samp='%s' idx=%u mode=%u rate=%u ch=%u vol=%.3f pit=%.3f 3d=%d loop=%d\n",
                    ev_copy, i + 1, plan_count, samp != NULL, samp ? samp->name : "-",
                    plans[i].sample_idx, fsb5_mode(b), samp ? samp->sample_rate : 0,
                    samp ? samp->channels : 0, base_params.volume * lv, base_params.pitch * lp_mul,
                    base_params.is_3d, plans[i].looping);
        }
        if (samp) {
            PsAudioPlayParams lp = base_params;
            lp.volume = base_params.volume * lv;
            lp.pitch = base_params.pitch * lp_mul;
            lp.looping = plans[i].looping;
            lp.distance_curve = plans[i].distance_curve;
            uint32_t mh = ps_audio_play(b, plans[i].sample_idx, &lp);
            if (mh) {
                if (start_paused) ps_audio_voice_set_paused(mh, 1);
                if (start_muted) ps_audio_voice_set_mute(mh, 1);
                new_lvols[new_mc] = lv;
                new_lpits[new_mc] = lp_mul;
                new_mhs[new_mc++] = mh;
                uint32_t lms = plans[i].length_ms;
                if (!lms && samp->sample_rate > 0) {
                    lms = (uint32_t)(((uint64_t)samp->num_samples * 1000ULL) / samp->sample_rate);
                }
                if (lms > max_len_ms) max_len_ms = lms;
            }
        }
        fsb5_release(b);
    }
    if (plan_count == 0 && fm_trace_enabled()) {
        fprintf(stderr, "[fmod] start ev='%s' found=0 (graph=%d)\n", ev_copy, used_graph);
    }

    if (new_mc > 0) {
        fm_lock();
        // A bank open can overlap a stop, a map unload or a new start
        // on this slot. Drop the old decoder in all three cases.
        if (v->remaining && !v->stolen && v->start_seq == start_seq) {
            for (uint8_t i = 0; i < new_mc; ++i) {
                v->mix_handles[i] = new_mhs[i];
                v->layer_vol[i] = new_lvols[i];
                v->layer_pitch[i] = new_lpits[i];
            }
            v->mix_count = new_mc;
            v->length_ms = max_len_ms;
            v->has_audio = 1;
            atomic_fetch_add(&g_audible, 1);
            v->remaining = FM_CUE_UPDATES;
            new_mc = 0;
        }
        fm_unlock();
        for (uint8_t i = 0; i < new_mc; ++i) ps_audio_stop(new_mhs[i]);
    }
    c->rax = 0;
    atomic_fetch_add(&g_started, 1);
    atomic_fetch_add_explicit(&g_fmod_perf_ns, fmod_now_ns() - ft0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_fmod_perf_calls, 1u, memory_order_relaxed);
}

void I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(voices, FM_VOICES, c->rcx);
    const PSFevEvent *ev = v ? key_fev_event_locked(v->key, NULL) : NULL;
    if (ev && ev->fade_out_ms && !(uint8_t)c->rdx && v->mix_count && !v->paused && ps_audio_mixed_frames()) {
        // Keep the event live until update() observes EOF on all layers.
        uint32_t handles[PS_FEV_MAX_LAYERS], ms = ev->fade_out_ms;
        uint8_t count = v->mix_count;
        memcpy(handles, v->mix_handles, count * sizeof(*handles));
        fm_unlock();
        for (uint8_t i = 0; i < count; ++i) ps_audio_fade_out(handles[i], ms);
        c->rax = 0;
        return;
    }
    if (v) finish_voice(c, v);
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
}

void I_fmod_event64_dll__unload_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    ps_audio_stop_all();
    fm_lock();
    for (unsigned i = 0; i < project_count; ++i) {
        if (projects[i].has_graph) {
            fev_graph_free(&projects[i].graph);
            projects[i].has_graph = 0;
        }
    }
    memset(voices, 0, sizeof voices);
    active_voice_count = 0;
    project_count = key_count = next_voice = 0;
    fm_unlock();
    c->rax = 0;
}

void I_fmod_event64_dll__unloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDH_Z(CPU *c) {
    const char *filename = (const char *)(uintptr_t)c->rdx;
    int stream_inst = (int)c->r8;
    char key[128];
    normalize_bank_key(filename, key);
    Fsb5Bank *old = NULL;
    if (key[0]) {
        fm_lock();
        for (int i = 0; i < FM_PRELOADS; ++i) {
            if (preloads[i].bank && strcmp(preloads[i].bank_key, key) == 0 &&
                (stream_inst < 0 || preloads[i].stream_instance == stream_inst)) {
                old = preloads[i].bank;
                preloads[i].bank = NULL;
                preloads[i].bank_key[0] = '\0';
                break;
            }
        }
        fm_unlock();
    }
    if (old) {
        atomic_fetch_add(&g_bank_unloads, 1);
        fsb5_release(old);
    }
    c->rax = 0;
}

void I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    uint64_t ft0 = fmod_now_ns();
    int mixer_live = ps_audio_mixed_frames() > 0;
    fm_lock();
    uint32_t n = active_voice_count;
    if (n) {
        uint16_t snap[FM_VOICES];
        memcpy(snap, active_voices, n * sizeof(snap[0]));
        for (uint32_t k = 0; k < n; ++k) {
            FMVoice *v = &voices[snap[k]];
            if (!v->remaining || v->finishing) continue;
            if (v->stolen) { finish_voice(c, v); continue; }
            if (v->paused) continue;
            if (v->has_audio && mixer_live) {
                int all_done = 1;
                for (uint8_t j = 0; j < v->mix_count; ++j) {
                    uint32_t mh = v->mix_handles[j];
                    if (mh && !ps_audio_voice_is_finished(mh)) {
                        all_done = 0;
                        break;
                    }
                }
                if (all_done) finish_voice(c, v);
            } else {
                if (v->remaining == 1) finish_voice(c, v);
                else --v->remaining;
            }
        }
    }
    fm_unlock();
    atomic_fetch_add_explicit(&g_fmod_perf_ns, fmod_now_ns() - ft0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_fmod_perf_calls, 1u, memory_order_relaxed);
    c->rax = 0;
}

// ---- fmodex64.dll ----

static void fmod_create_sound_impl(CPU *c) {
    fmod_obj(FMOD_OBJ_EVSYS);
    uint64_t name_or_data = c->rdx;
    uint32_t mode = (uint32_t)c->r8;
    uint64_t exinfo = c->r9;
    uint64_t out_ptr = fmod_arg5(c);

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
        normalize_bank_key(filename, bank_key);
        char resolved[2048];
        if (resolve_audio_file(filename, resolved, sizeof(resolved))) {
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

    if (out_ptr) wr64(out_ptr, fmod_obj(FMOD_OBJ_SOUND));
    c->rax = 0;
}

void I_fmodex64_dll__getNumDrivers_System_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    if (c->rdx) wr32(c->rdx, 1);
    c->rax = 0;
}
void I_fmodex64_dll__getDriverCaps_System_FMOD__QEAA_AW4FMOD_RESULT__HPEAIPEAHPEAW4FMOD_SPEAKERMODE___Z(CPU *c) {
    if (c->r8) wr32(c->r8, 0);
    if (c->r9) wr32(c->r9, 48000);
    if (fmod_arg5(c)) wr32(fmod_arg5(c), 2); // FMOD_SPEAKERMODE_STEREO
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
    if (fmod_arg5(c)) wr32(fmod_arg5(c), 0);
    if (fmod_arg6(c)) wr32(fmod_arg6(c), 1); // LINEAR
    if (fmod_arg7(c)) wr32(fmod_arg7(c), 16);
    c->rax = 0;
}
void I_fmodex64_dll__createChannelGroup_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVChannelGroup_2__Z(CPU *c) {
    fmod_obj(FMOD_OBJ_EVSYS);
    const char *name = (const char *)(uintptr_t)c->rdx;
    fm_lock();
    FMChGroup *cg = &chgroups[0];
    for (unsigned i = 1; i < FM_CHGROUPS; ++i) {
        if (!chgroups[i].in_use) {
            cg = &chgroups[i];
            memset(cg, 0, sizeof(*cg));
            cg->vtable = (uintptr_t)g_fmod_vtbl_generic;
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
    fmod_obj(FMOD_OBJ_EVSYS);
    if (c->rdx) wr64(c->rdx, (uintptr_t)&chgroups[0]);
    c->rax = 0;
}
void I_fmodex64_dll__createDSP_System_FMOD__QEAA_AW4FMOD_RESULT__PEAUFMOD_DSP_DESCRIPTION__PEAPEAVDSP_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fmod_obj(8));
    c->rax = 0;
}
void I_fmodex64_dll__createSound_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(CPU *c) {
    fmod_create_sound_impl(c);
}
void I_fmodex64_dll__createStream_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(CPU *c) {
    fmod_create_sound_impl(c);
}
void I_fmodex64_dll__addInput_DSP_FMOD__QEAA_AW4FMOD_RESULT__PEAV12_PEAPEAVDSPConnection_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fmod_obj(10));
    c->rax = 0;
}
void I_fmodex64_dll__getChannel_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVChannel_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fmod_obj(11));
    c->rax = 0;
}
void I_fmodex64_dll__getCurrentSound_Channel_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVSound_2__Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, fmod_obj(9));
    c->rax = 0;
}
void I_fmodex64_dll__getDSPHead_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVDSP_2__Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, fmod_obj(8));
    c->rax = 0;
}
void I_fmodex64_dll__getInput_DSP_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAV12_PEAPEAVDSPConnection_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    if (c->r9) wr64(c->r9, 0);
    c->rax = 36;
}
void I_fmodex64_dll__getOutput_DSP_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAV12_PEAPEAVDSPConnection_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    if (c->r9) wr64(c->r9, 0);
    c->rax = 36;
}
void I_fmodex64_dll__getSubSound_Sound_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAV12__Z(CPU *c) {
    int idx = (int)c->rdx;
    uint64_t out_ptr = c->r8;
    fm_lock();
    FMSound *parent = FM_HANDLE(sounds, FM_SOUNDS, c->rcx);
    FMSound *sub = NULL;
    if (parent && parent->in_use && parent->bank && idx >= 0 &&
        (uint32_t)idx < fsb5_sample_count(parent->bank)) {
        sub = alloc_sound_locked(fsb5_retain(parent->bank), idx, parent->bank_key);
        if (!sub) fsb5_release(parent->bank);
    }
    fm_unlock();
    if (out_ptr) wr64(out_ptr, sub ? (uintptr_t)sub : fmod_obj(FMOD_OBJ_SOUND));
    c->rax = 0;
}
void I_fmodex64_dll__playDSP_System_FMOD__QEAA_AW4FMOD_RESULT__W4FMOD_CHANNELINDEX__PEAVDSP_2__NPEAPEAVChannel_2__Z(CPU *c) {
    if (fmod_arg5(c)) wr64(fmod_arg5(c), fmod_obj(11));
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
    if (fmod_arg5(c)) wr8(fmod_arg5(c), 0);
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
    if (fmod_arg5(c)) wr32(fmod_arg5(c), 0);
    if (fmod_arg6(c)) wr32(fmod_arg6(c), 0);
    c->rax = 0;
}

void I_fmodex64_dll__release_ChannelGroup_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    fm_lock();
    FMChGroup *cg = FM_HANDLE(chgroups, FM_CHGROUPS, c->rcx);
    if (cg && !cg->is_master) cg->in_use = 0;
    fm_unlock();
    c->rax = 0;
}
void I_fmodex64_dll__release_Sound_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    Fsb5Bank *bank = NULL;
    fm_lock();
    FMSound *snd = FM_HANDLE(sounds, FM_SOUNDS, c->rcx);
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
    FMChGroup *cg = FM_HANDLE(chgroups, FM_CHGROUPS, c->rcx);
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
