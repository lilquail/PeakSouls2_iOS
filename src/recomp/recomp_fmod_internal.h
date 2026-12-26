// Shared internal types, state, locks, and bank/FEV/voice helpers for
// src/recomp/recomp_fmod.c and src/recomp/recomp_fmod_event.c.
#ifndef PEAKSOULS_RECOMP_FMOD_INTERNAL_H
#define PEAKSOULS_RECOMP_FMOD_INTERNAL_H

#include "recomp_internal.h"
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "recomp_fev.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#include "../audio/fsb5.h"
#include "../audio/audio_mixer.h"

#include <math.h>

enum {
    FMOD_OBJ_EVSYS = 0,
    FMOD_OBJ_SYS = 1,
    FMOD_OBJ_PROJECT = 2,
    FMOD_OBJ_GROUP = 3,
    FMOD_OBJ_PARAM = 7,
    FMOD_OBJ_DSP = 8,
    FMOD_OBJ_SOUND = 9,
    FMOD_OBJ_DSPCONN = 10,
    FMOD_OBJ_CHANNEL = 11,
};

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
    FM_STREAM_LRU = 64,
    FM_LOOSE_FILES_MAX = 256,
    FM_RECENT = 16,

    // FMOD_MODE flags
    FMOD_MODE_OPENMEMORY = 0x00000800u,
    FMOD_MODE_OPENMEMORY_POINT = 0x10000000u,
};

// FMOD Designer stores signed, logarithmic pitch offsets in FEV records.
// One raw unit spans four octaves. The mixer takes a linear frequency ratio.
enum { FM_PITCH_RAW, FM_PITCH_OCTAVES, FM_PITCH_SEMITONES, FM_PITCH_TONES };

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
    uint32_t ev_idx; // index into fm_projects[proj_idx].graph.events, or ~0u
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
    uint16_t active_pos_plus1; // 1-based index in fm_active_voices[] while remaining > 0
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
    char name[11];
    uint8_t spatial, position_update;
} FMRecentEffect;

// All guest-facing handles start with a vtable. Validate the whole handle
// before treating it as a particular type, including on the error paths.
#define FM_HANDLE(array, count, ptr) \
    (((ptr) - (uintptr_t)(array)) < sizeof *(array) * (count) && \
     ((ptr) - (uintptr_t)(array)) % sizeof *(array) == 0 ? (void *)(uintptr_t)(ptr) : NULL)

#define FMOD_OK_STUB(name) void name(CPU *c) { (void)c; c->rax = 0; }

// ---------------- Shared FMOD state (defined in recomp_fmod.c) ----------------

extern uint64_t fm_vtbl_generic[32];
extern uint64_t fm_vtbl_project[32];
extern uint64_t fm_vtbl_group[32];
extern uint64_t fm_vtbl_category[32];
extern uint64_t fm_dummy_obj[16];

extern FMProject fm_projects[FM_PROJECTS];
extern FMGroup fm_project_groups[FM_PROJECTS];
extern FMKey fm_keys[FM_KEYS];
extern FMVoice fm_voices[FM_VOICES];
extern uint16_t fm_active_voices[FM_VOICES];
extern uint32_t fm_active_voice_count;
extern FMSound fm_sounds[FM_SOUNDS];
extern FMPreload fm_preloads[FM_PRELOADS];
extern FMCategory fm_categories[FM_CATEGORIES];
extern FMChGroup fm_chgroups[FM_CHGROUPS];
extern FMRecentEffect fm_recent_effects[FM_RECENT];
extern uint64_t fm_voice_start_seq;
extern unsigned fm_project_count, fm_key_count, fm_next_voice;

extern char fm_media_path[512];
extern float fm_listener_pos[3];
extern float fm_listener_vel[3];
extern float fm_listener_fwd[3];
extern float fm_listener_up[3];

extern PSFastLock g_fm_lock;
extern _Atomic uint64_t fm_perf_ns, fm_perf_calls;
extern _Atomic unsigned fm_starts, fm_started, fm_audible, fm_steals, fm_bank_unloads;
extern const float fm_pitch_units_per_raw[4];

// ---------------- Shared inline helpers ----------------

static inline void fm_lock(void) { ps_fast_lock(&g_fm_lock); }
static inline int  fm_try_lock(void) { return ps_fast_trylock(&g_fm_lock); }
static inline void fm_unlock(void) { ps_fast_unlock(&g_fm_lock); }

static inline uint64_t fm_now_ns(void) { return PSRecompMonotonicNs(); }

static inline void fm_voice_activate_locked(FMVoice *v) {
    if (v->active_pos_plus1) return;
    uint32_t pos = fm_active_voice_count++;
    fm_active_voices[pos] = (uint16_t)(v - fm_voices);
    v->active_pos_plus1 = (uint16_t)(pos + 1u);
}

static inline void fm_voice_deactivate_locked(FMVoice *v) {
    uint32_t p1 = v->active_pos_plus1;
    if (!p1) return;
    uint32_t pos = p1 - 1u;
    uint32_t last = --fm_active_voice_count;
    if (pos != last) {
        uint16_t moved = fm_active_voices[last];
        fm_active_voices[pos] = moved;
        fm_voices[moved].active_pos_plus1 = (uint16_t)(pos + 1u);
    }
    v->active_pos_plus1 = 0;
}

static inline float fm_pitch_to_raw(float pitch, uint32_t units) {
    if (units > FM_PITCH_TONES || !isfinite(pitch)) return 0.0f;
    return pitch / fm_pitch_units_per_raw[units];
}

static inline float fm_pitch_units_to_mult(float pitch, uint32_t units) {
    return powf(2.0f, fm_pitch_to_raw(pitch, units) * fm_pitch_units_per_raw[FM_PITCH_OCTAVES]);
}

static inline void fm_result(CPU *c, uint64_t out, const void *value) {
    if (out) wr64(out, (uintptr_t)value);
    c->rax = out && value ? 0 : FM_INVALID;
}

static inline void fm_wr_f32_guest(uint64_t dst, float f) {
    uint32_t bits;
    memcpy(&bits, &f, 4);
    wr32(dst, bits);
}

// ---------------- Cross-TU helpers ----------------

// Defined in recomp_fmod.c
int fm_trace_enabled(void);
void fm_normalize_bank_key(const char *path, char out[128]);
int fm_resolve_audio_file(const char *rel_in, char *out, size_t cap);
uint8_t fm_infer_category_for_name(const char *name);
FMCategory *fm_get_or_create_category_locked(const char *name);
Fsb5Bank *fm_open_loose_bank_by_key_unlocked(const char *bank_key);
Fsb5Bank *fm_find_loaded_bank_by_key_locked(const char *bank_key);
int fm_find_loose_sample_unlocked(const char *ev_name, Fsb5Bank **out_bank, uint32_t *out_idx);
int fm_find_sample_across_banks_locked(const char *ev_name, Fsb5Bank **out_bank, uint32_t *out_idx);
const PSFevEvent *fm_key_fev_event_locked(const FMKey *key, const PSFevGraph **out_graph);
const PSFevSdefEntry *fm_pick_weighted_entry(const PSFevGraph *g, uint16_t sdef_idx);
float fm_rand01(void);
FMProject *fm_project_named(const char *name);
FMProject *fm_load_fev_memory(const uint8_t *data, uint32_t size);
void fm_reset_projects_and_voices_locked(void);
uint64_t fm_obj(int kind);

// Defined in recomp_fmod_event.c
void fm_event_init_vtables_locked(void);

#endif
