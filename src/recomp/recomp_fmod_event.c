// FMOD Designer 4.44 Event API (fmod_event64.dll): EventSystem, EventProject,
// EventGroup, Event, EventCategory, EventParameter, and voice playback/stealing.
#include "recomp_fmod_internal.h"

static const char g_fmod_empty_name[] = "default";

// ---------------- EventProject / EventGroup / Voice Helpers ----------------

static void project_info(CPU *c) {
    fm_lock();
    FMProject *p = FM_HANDLE(fm_projects, fm_project_count, c->rcx);
    c->rax = FM_INVALID;
    if (p && c->rdx) {
        wr32(c->rdx, (uint32_t)(p - fm_projects));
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
    FMProject *p = FM_HANDLE(fm_projects, fm_project_count, c->rcx);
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
    for (uint32_t k = 0; k < fm_active_voice_count; ++k) {
        FMVoice *o = &fm_voices[fm_active_voices[k]];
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
    const PSFevEvent *ev = fm_key_fev_event_locked(key, NULL);
    if (ev && ev->max_behavior == FM_REJECT_NEW && limited_instance_locked(key, ev, NULL)) {
        if (c->r9) wr64(c->r9, 0);
        c->rax = FM_EVENT_FAILED;
        return;
    }
    for (unsigned n = 0; n < FM_VOICES; ++n) {
        FMVoice *v = &fm_voices[fm_next_voice++ % FM_VOICES];
        if (v->remaining || v->paused || v->finishing) continue;
        uint8_t cat_idx = fm_infer_category_for_name(key ? key->name : raw_name);
        if (ev && ev->category[0]) {
            FMCategory *cobj = fm_get_or_create_category_locked(ev->category);
            if (cobj) cat_idx = cobj->index;
        }
        *v = (FMVoice){
            .vtable = (uintptr_t)fm_vtbl_generic,
            .key = key,
            .volume = 1.0f,
            .pitch = 1.0f,
            .base_vol = (ev && ev->volume >= 0.0f) ? ev->volume : 1.0f,
            .base_pitch = ev ? fm_pitch_units_to_mult(ev->pitch, FM_PITCH_RAW) : 1.0f,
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

static FMProject *project_from_handle_locked(uint64_t handle) {
    FMProject *p = FM_HANDLE(fm_projects, fm_project_count, handle);
    if (!p) {
        FMGroup *grp = FM_HANDLE(fm_project_groups, fm_project_count, handle);
        if (grp && grp->proj_idx < fm_project_count) p = &fm_projects[grp->proj_idx];
    }
    return p;
}

static const FMKey *find_event_key_locked(const FMProject *p, const char *name) {
    if (!name || !name[0]) return NULL;
    unsigned first = p ? p->first : 0, end = p ? first + p->count : fm_key_count;
    for (unsigned i = first; i < end; ++i) {
        if (!strcmp(fm_keys[i].name, name)) return &fm_keys[i];
    }
    return NULL;
}

static void event_by_name(CPU *c) {
    const char *path = (const char *)(uintptr_t)c->rdx;
    const char *slash = path ? strrchr(path, '/') : NULL;
    const char *name = slash ? slash + 1 : path;
    fm_lock();
    FMProject *p = project_from_handle_locked(c->rcx);
    const FMKey *key = find_event_key_locked(p, name);
    // Non-numeric mixer effects / named cues still get a voice handle.
    if (name) event_result(c, key, name);
    else fm_result(c, c->r9, NULL);
    fm_unlock();
}

static void event_by_id(CPU *c) {
    fm_lock();
    FMProject *p = project_from_handle_locked(c->rcx);
    uint32_t id = (uint32_t)c->rdx;
    const FMKey *k = (id < (p ? p->count : fm_key_count)) ? &fm_keys[(p ? p->first : 0) + id] : NULL;
    if (k) {
        event_result(c, k, k->name);
    } else {
        fm_result(c, c->r9, NULL);
    }
    fm_unlock();
}

// Enter and leave with g_fm_lock held. The guest callback may call FMOD again.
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

// ---------------- EventCategory Vtable Handlers ----------------

static void cat_get_info(CPU *c) {
    fm_lock();
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    if (c->rdx) wr32(c->rdx, cat ? cat->index : 0);
    if (c->r8) wr64(c->r8, (uintptr_t)(cat ? cat->name : g_fmod_empty_name));
    fm_unlock();
    c->rax = 0;
}

static void cat_get_category(CPU *c) {
    const char *name = (const char *)(uintptr_t)c->rdx;
    fm_lock();
    FMCategory *cat = fm_get_or_create_category_locked(name);
    if (c->r8) wr64(c->r8, (uintptr_t)cat);
    fm_unlock();
    c->rax = 0;
}

static void cat_set_volume(CPU *c) {
    float vol = c->xmm[1].f[0];
    if (!isfinite(vol) || vol < 0.0f) vol = 0.0f;
    fm_lock();
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    if (cat) {
        cat->volume = vol;
        cat->vol_overridden = 1;
        uint8_t idx = cat->index;
        int is_master = ps_ascii_casecmp(cat->name, "master") == 0;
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
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    float vol = cat ? cat->volume : 1.0f;
    fm_unlock();
    if (c->rdx) fm_wr_f32_guest(c->rdx, vol);
    c->rax = 0;
}

static void cat_set_pitch(CPU *c) {
    float raw = fm_pitch_to_raw(c->xmm[1].f[0], (uint32_t)c->r8);
    fm_lock();
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    uint8_t idx = 0;
    if (cat) {
        cat->pitch_raw = raw;
        cat->pitch_overridden = 1;
        idx = cat->index;
    }
    fm_unlock();
    if (cat) ps_audio_set_category_pitch(idx, fm_pitch_units_to_mult(raw, FM_PITCH_RAW));
    c->rax = 0;
}

static void cat_get_pitch(CPU *c) {
    uint32_t units = (uint32_t)c->r8;
    fm_lock();
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    float value = cat && units <= FM_PITCH_TONES ? cat->pitch_raw * fm_pitch_units_per_raw[units] : 0.0f;
    fm_unlock();
    if (c->rdx) fm_wr_f32_guest(c->rdx, value);
    c->rax = 0;
}

static void cat_set_paused(CPU *c) {
    int p = (uint8_t)c->rdx != 0;
    fm_lock();
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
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
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    if (c->rdx) wr8(c->rdx, cat ? cat->paused : 0);
    fm_unlock();
    c->rax = 0;
}

static void cat_set_mute(CPU *c) {
    int m = (uint8_t)c->rdx != 0;
    fm_lock();
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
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
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    if (c->rdx) wr8(c->rdx, cat ? cat->muted : 0);
    fm_unlock();
    c->rax = 0;
}

static void cat_stop_all(CPU *c) {
    fm_lock();
    FMCategory *cat = FM_HANDLE(fm_categories, FM_CATEGORIES, c->rcx);
    if (cat && fm_active_voice_count) {
        int is_master = ps_ascii_casecmp(cat->name, "master") == 0;
        uint8_t idx = cat->index;
        uint16_t snap[FM_VOICES];
        uint32_t n = fm_active_voice_count;
        memcpy(snap, fm_active_voices, n * sizeof(snap[0]));
        for (uint32_t k = 0; k < n; ++k) {
            FMVoice *v = &fm_voices[snap[k]];
            if (v->remaining && !v->finishing && (is_master || v->category == idx)) {
                finish_voice(c, v);
            }
        }
    }
    fm_unlock();
    c->rax = 0;
}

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
    if (c->rdx) wr64(c->rdx, (uint64_t)(uintptr_t)&fm_dummy_obj[FMOD_OBJ_PROJECT]);
    c->rax = 0;
}

static void fmod_vcall_rdx_chgroup(CPU *c) {
    if (c->rdx) wr64(c->rdx, (uint64_t)(uintptr_t)&fm_chgroups[0]);
    c->rax = 0;
}

static void project_get_group(CPU *c) {
    fm_lock();
    FMProject *p = FM_HANDLE(fm_projects, fm_project_count, c->rcx);
    uint64_t grp = p ? (uint64_t)(uintptr_t)&fm_project_groups[p - fm_projects]
                     : (uint64_t)(uintptr_t)&fm_dummy_obj[FMOD_OBJ_GROUP];
    fm_unlock();
    if (c->r9) wr64(c->r9, grp);
    c->rax = 0;
}

static void fmod_vcall_r9_group(CPU *c) {
    if (c->r9) wr64(c->r9, (uint64_t)(uintptr_t)&fm_dummy_obj[FMOD_OBJ_GROUP]);
    c->rax = 0;
}

void fm_event_init_vtables_locked(void) {
    uint64_t info = PSRecompHostFn(fmod_vcall_getinfo, "fmod!getInfo");
    uint64_t z32 = PSRecompHostFn(fmod_vcall_rdx_zero32, "fmod!rdx_zero32");
    uint64_t o32 = PSRecompHostFn(fmod_vcall_rdx_one32, "fmod!rdx_one32");
    uint64_t z64 = PSRecompHostFn(fmod_vcall_rdx_zero64, "fmod!rdx_zero64");
    uint64_t r9_grp = PSRecompHostFn(fmod_vcall_r9_group, "fmod!r9_group");
    uint64_t by_name = PSRecompHostFn(event_by_name, "fmod!getEvent");
    uint64_t by_id = PSRecompHostFn(event_by_id, "fmod!getEventByIndex");
    uint64_t rdx_proj = PSRecompHostFn(fmod_vcall_rdx_proj, "fmod!rdx_proj");
    uint64_t rdx_cg = PSRecompHostFn(fmod_vcall_rdx_chgroup, "fmod!rdx_chgroup");

    // FMOD::EventProject
    fm_vtbl_project[1] = PSRecompHostFn(project_info, "fmod!projectInfo");
    uint64_t p_grp = PSRecompHostFn(project_get_group, "fmod!projGroup");
    fm_vtbl_project[2] = p_grp;   // getGroup
    fm_vtbl_project[3] = p_grp;   // getGroupByIndex
    fm_vtbl_project[4] = z32;     // getNumGroups -> 0
    fm_vtbl_project[5] = by_name;
    fm_vtbl_project[6] = by_id;
    fm_vtbl_project[7] = PSRecompHostFn(project_events, "fmod!getNumEvents");
    fm_vtbl_project[12] = z64;    // getUserData

    // FMOD::EventGroup
    fm_vtbl_group[0] = info;      // getInfo
    fm_vtbl_group[3] = r9_grp;    // getGroup
    fm_vtbl_group[4] = r9_grp;    // getGroupByIndex
    fm_vtbl_group[5] = z64;       // getParentGroup
    fm_vtbl_group[6] = rdx_proj;  // getParentProject
    fm_vtbl_group[7] = z32;       // getNumGroups -> 0
    fm_vtbl_group[8] = by_name;
    fm_vtbl_group[9] = by_id;
    fm_vtbl_group[10] = z32;      // getNumEvents -> 0
    fm_vtbl_group[13] = z32;      // getNumProperties -> 0
    fm_vtbl_group[14] = o32;      // getState -> READY
    fm_vtbl_group[16] = z64;      // getUserData

    // FMOD::EventCategory
    fm_vtbl_category[0] = PSRecompHostFn(cat_get_info, "fmod!catGetInfo");
    fm_vtbl_category[1] = PSRecompHostFn(cat_get_category, "fmod!catGetCat");
    fm_vtbl_category[2] = PSRecompHostFn(cat_get_category, "fmod!catGetCatIdx");
    fm_vtbl_category[3] = z32;    // getNumCategories -> 0
    fm_vtbl_category[4] = by_id;
    fm_vtbl_category[5] = z32;    // getNumEvents -> 0
    fm_vtbl_category[6] = z64;    // getParentCategory
    fm_vtbl_category[7] = PSRecompHostFn(cat_stop_all, "fmod!catStopAll");
    fm_vtbl_category[8] = PSRecompHostFn(cat_set_volume, "fmod!catSetVol");
    fm_vtbl_category[9] = PSRecompHostFn(cat_get_volume, "fmod!catGetVol");
    fm_vtbl_category[10] = PSRecompHostFn(cat_set_pitch, "fmod!catSetPitch");
    fm_vtbl_category[11] = PSRecompHostFn(cat_get_pitch, "fmod!catGetPitch");
    fm_vtbl_category[12] = PSRecompHostFn(cat_set_paused, "fmod!catSetPaused");
    fm_vtbl_category[13] = PSRecompHostFn(cat_get_paused, "fmod!catGetPaused");
    fm_vtbl_category[14] = PSRecompHostFn(cat_set_mute, "fmod!catSetMute");
    fm_vtbl_category[15] = PSRecompHostFn(cat_get_mute, "fmod!catGetMute");
    fm_vtbl_category[16] = rdx_cg;// getChannelGroup
}

// ---------------- fmod_event64.dll ----------------

void I_fmod_event64_dll_FMOD_EventSystem_Create(CPU *c) {
    if (c->rcx) wr64(c->rcx, fm_obj(FMOD_OBJ_EVSYS));
    c->rax = 0;
}

void I_fmod_event64_dll__getSystemObject_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVSystem_2__Z(CPU *c) {
    if (c->rdx) wr64(c->rdx, fm_obj(FMOD_OBJ_SYS));
    c->rax = 0;
}

void I_fmod_event64_dll__load_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAUFMOD_EVENT_LOADINFO__PEAPEAVEventProject_2__Z(CPU *c) {
    fm_obj(FMOD_OBJ_EVSYS);
    uint32_t size = c->r8 && rd32(c->r8) >= 24 ? rd32(c->r8 + 20) : 0;
    FMProject *p = fm_load_fev_memory((const uint8_t *)(uintptr_t)c->rdx, size);
    if (c->r9) wr64(c->r9, (uintptr_t)p);
    c->rax = p ? 0 : FM_INVALID;
}

void I_fmod_event64_dll__getProject_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVEventProject_2__Z(CPU *c) {
    fm_lock();
    fm_result(c, c->r8, fm_project_named((const char *)(uintptr_t)c->rdx));
    fm_unlock();
}

void I_fmod_event64_dll__getProjectByIndex_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVEventProject_2__Z(CPU *c) {
    fm_lock();
    uint32_t id = (uint32_t)c->rdx;
    fm_result(c, c->r8, id < fm_project_count ? &fm_projects[id] : NULL);
    fm_unlock();
}

void I_fmod_event64_dll__getNumProjects_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEAH_Z(CPU *c) {
    fm_lock();
    if (c->rdx) wr32(c->rdx, fm_project_count);
    fm_unlock();
    c->rax = 0;
}

void I_fmod_event64_dll__getGroup_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBD_NPEAPEAVEventGroup_2__Z(CPU *c) {
    if (c->r9) wr64(c->r9, fm_obj(FMOD_OBJ_GROUP));
    c->rax = 0;
}

void I_fmod_event64_dll__getParentGroup_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVEventGroup_2__Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(fm_keys, fm_key_count, c->rcx);
    uint64_t grp = (key && key->proj_idx < fm_project_count)
        ? (uint64_t)(uintptr_t)&fm_project_groups[key->proj_idx]
        : (uint64_t)(uintptr_t)&fm_dummy_obj[FMOD_OBJ_GROUP];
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
    FMProject *p = fm_project_named(proj_prefix);
    const FMKey *key = p ? find_event_key_locked(p, name) : NULL;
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
    fm_obj(FMOD_OBJ_EVSYS);
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    uint8_t idx = (v && v->category < FM_CATEGORIES && fm_categories[v->category].in_use) ? v->category : 0;
    if (c->rdx) wr64(c->rdx, (uintptr_t)&fm_categories[idx]);
    fm_unlock();
    c->rax = 0;
}

void I_fmod_event64_dll__getCategory_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVEventCategory_2__Z(CPU *c) {
    fm_obj(FMOD_OBJ_EVSYS);
    cat_get_category(c);
}

void I_fmod_event64_dll__getCategoryByIndex_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVEventCategory_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    c->rax = FM_INVALID;
}

void I_fmod_event64_dll__getChannelGroup_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVChannelGroup_2__Z(CPU *c) {
    fm_obj(FMOD_OBJ_EVSYS);
    if (c->rdx) wr64(c->rdx, (uintptr_t)&fm_chgroups[0]);
    c->rax = 0;
}

void I_fmod_event64_dll__getParameter_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAPEAVEventParameter_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, fm_obj(FMOD_OBJ_PARAM));
    c->rax = 0;
}

void I_fmod_event64_dll__getParameterByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAPEAVEventParameter_2__Z(CPU *c) {
    if (c->r8) wr64(c->r8, 0);
    c->rax = FM_INVALID;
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
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(fm_keys, fm_key_count, c->rcx);
    const char *label = key ? key->name : (v && v->raw_name[0] ? v->raw_name : g_fmod_empty_name);
    uint32_t mh0 = (v && v->mix_count > 0) ? v->mix_handles[0] : 0;
    uint32_t len_ms = v ? v->length_ms : 0;
    if (key) {
        const PSFevGraph *g = NULL;
        const PSFevEvent *ev = fm_key_fev_event_locked(key, &g);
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
    uint32_t sys_id = key ? (uint32_t)(key - fm_keys) : 0;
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
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    if (c->rdx) wr8(c->rdx, v && v->paused);
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
}

void I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    FMKey *key = FM_HANDLE(fm_keys, fm_key_count, c->rcx);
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
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(fm_keys, fm_key_count, c->rcx);
    const PSFevEvent *ev = fm_key_fev_event_locked(key, NULL);
    uint32_t res = 44; // FMOD_ERR_EVENT_NOTFOUND
    if (ev) {
        if (ps_ascii_casecmp(prop, "playDistance") == 0 && ev->has_play_dist) {
            fm_wr_f32_guest(out, ev->play_dist);
            res = 0;
        } else if (ps_ascii_casecmp(prop, "stopDistance") == 0 && ev->has_stop_dist) {
            fm_wr_f32_guest(out, ev->stop_dist);
            res = 0;
        } else if (ps_ascii_casecmp(prop, "returnType") == 0 && ev->has_return_type) {
            wr32(out, (uint32_t)ev->return_type);
            res = 0;
        } else if (ps_ascii_casecmp(prop, "NoHDR") == 0 && ev->has_no_hdr) {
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
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    const FMKey *key = v ? v->key : FM_HANDLE(fm_keys, fm_key_count, c->rcx);
    const PSFevEvent *ev = fm_key_fev_event_locked(key, NULL);
    switch (idx) {
        case 1:  fm_wr_f32_guest(out, ev ? ev->volume : 1.0f); break; // VOLUME
        case 2:  fm_wr_f32_guest(out, ev ? ev->vol_rand : 0.0f); break;
        case 3: case 4: case 5: case 6: // Pitch in raw units, octaves, semitones, tones
            fm_wr_f32_guest(out, ev ? ev->pitch * fm_pitch_units_per_raw[idx - 3] : 0.0f);
            break;
        case 7: case 8: case 9: case 10: // Pitch randomization, same unit order
            fm_wr_f32_guest(out, ev ? ev->pitch_rand * fm_pitch_units_per_raw[idx - 7] : 0.0f);
            break;
        case 11: wr32(out, ev ? ev->priority : 128u); break;       // PRIORITY
        case 12: wr32(out, (ev && ev->max_playbacks) ? ev->max_playbacks : 5u); break; // MAX_PLAYBACKS
        case 13: wr32(out, ev && ev->max_behavior ? ev->max_behavior : FM_STEAL_OLDEST); break;
        case 14: wr32(out, (ev && ev->mode) ? (uint32_t)ev->mode : 0x08u); break;      // MODE (2D/3D)
        case 16: wr32(out, ev ? ev->rolloff : 0u); break;
        case 17: fm_wr_f32_guest(out, ev ? ev->min_dist : 1.0f); break;                // 3D_MINDISTANCE
        case 18: fm_wr_f32_guest(out, (ev && ev->max_dist > 0.0f) ? ev->max_dist : 100.0f); break; // 3D_MAXDISTANCE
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
    c->rax = FM_INVALID;
}

void I_fmod_event64_dll__get3DListenerAttributes_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HPEAUFMOD_VECTOR__000_Z(CPU *c) {
    fm_lock();
    if (c->r8) memcpy((void *)(uintptr_t)c->r8, fm_listener_pos, 12);
    if (c->r9) memcpy((void *)(uintptr_t)c->r9, fm_listener_vel, 12);
    if (arg5(c)) memcpy((void *)(uintptr_t)arg5(c), fm_listener_fwd, 12);
    if (arg6(c)) memcpy((void *)(uintptr_t)arg6(c), fm_listener_up, 12);
    fm_unlock();
    c->rax = 0;
}

FMOD_OK_STUB(I_fmod_event64_dll__init_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__HIPEAXI_Z)

void I_fmod_event64_dll__preloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDHPEAVSound_2__N_Z(CPU *c) {
    fm_obj(FMOD_OBJ_EVSYS);
    const char *filename = (const char *)(uintptr_t)c->rdx;
    int stream_inst = (int)c->r8;
    uint64_t sound_ptr = c->r9;
    int unload_prev = (uint8_t)arg5(c) != 0;

    char key[128];
    fm_normalize_bank_key(filename, key);
    if (!key[0]) {
        c->rax = 0;
        return;
    }

    Fsb5Bank *bank = NULL;
    fm_lock();
    FMSound *snd = FM_HANDLE(fm_sounds, FM_SOUNDS, sound_ptr);
    if (snd && snd->in_use && snd->bank) {
        bank = fsb5_retain(snd->bank);
    }
    fm_unlock();

    if (!bank && filename && filename[0]) {
        char resolved[2048];
        if (fm_resolve_audio_file(filename, resolved, sizeof(resolved))) {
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
            if (fm_preloads[i].bank && strcmp(fm_preloads[i].bank_key, key) == 0 &&
                fm_preloads[i].stream_instance == stream_inst) {
                if (unload_prev || fm_preloads[i].bank != bank) {
                    old_bank = fm_preloads[i].bank;
                    fm_preloads[i].bank = bank;
                    bank = NULL;
                }
                // Already registered. A repeat with the same bank and no
                // replacement must drop the extra retain after unlocking.
                free_slot = -1;
                break;
            }
            if (!fm_preloads[i].bank && free_slot < 0) free_slot = i;
        }
        if (bank && free_slot >= 0) {
            snprintf(fm_preloads[free_slot].bank_key, sizeof(fm_preloads[free_slot].bank_key), "%s", key);
            fm_preloads[free_slot].stream_instance = stream_inst;
            fm_preloads[free_slot].bank = bank;
            bank = NULL;
        }
        fm_unlock();
        if (old_bank) fsb5_release(old_bank);
        if (bank) fsb5_release(bank);
    }
    c->rax = 0;
}

void I_fmod_event64_dll__release_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    PSRecompFmodReset();
    c->rax = 0;
}

static uint8_t voice_copy_handles_locked(const FMVoice *v, uint32_t mhs[PS_FEV_MAX_LAYERS]) {
    uint8_t mc = v->mix_count;
    if (mc) memcpy(mhs, v->mix_handles, mc * sizeof(*mhs));
    return mc;
}

void I_fmod_event64_dll__set3DAttributes_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_VECTOR__00_Z(CPU *c) {
    c->rax = 0;
    if (!c->rdx) return;
    float pos[3];
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    // Position can drive a distance envelope even on a 2D event. Preserve
    // its stereo mix instead of enabling 3D panning or inverse rolloff.
    int spatial = 0;
    if (v) {
        if (v->mix_count && fm_voice_start_seq - v->start_seq < FM_RECENT)
            fm_recent_effects[v->start_seq % FM_RECENT].position_update = 1;
        memcpy(pos, (const void *)(uintptr_t)c->rdx, sizeof pos);
        memcpy(v->pos, pos, sizeof pos);
        if (!v->is_2d_locked) v->is_3d = 1;
        spatial = v->is_3d;
        mc = voice_copy_handles_locked(v, mhs);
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
        memcpy(fm_listener_pos, (const void *)(uintptr_t)c->r8, 12);
        memcpy(pos, fm_listener_pos, 12);
        p_pos = pos;
    }
    if (c->r9) memcpy(fm_listener_vel, (const void *)(uintptr_t)c->r9, 12);
    if (arg5(c)) {
        memcpy(fm_listener_fwd, (const void *)(uintptr_t)arg5(c), 12);
        memcpy(fwd, fm_listener_fwd, 12);
        p_fwd = fwd;
    }
    if (arg6(c)) {
        memcpy(fm_listener_up, (const void *)(uintptr_t)arg6(c), 12);
        memcpy(up, fm_listener_up, 12);
        p_up = up;
    }
    fm_unlock();
    ps_audio_set_listener(p_pos, p_fwd, p_up);
    c->rax = 0;
}

FMOD_OK_STUB(I_fmod_event64_dll__set3DNumListeners_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__H_Z)

void I_fmod_event64_dll__setCallback_Event_FMOD__QEAA_AW4FMOD_RESULT__P6A_AW43_PEAUFMOD_EVENT__W4FMOD_EVENT_CALLBACKTYPE__PEAX22_Z2_Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    if (v) { v->callback = c->rdx; v->userdata = c->r8; }
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
}

FMOD_OK_STUB(I_fmod_event64_dll__setLanguage_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBD_Z)

void I_fmod_event64_dll__setMediaPath_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBD_Z(CPU *c) {
    const char *path = (const char *)(uintptr_t)c->rdx;
    fm_lock();
    fm_media_path[0] = '\0';
    if (path && path[0]) {
        size_t j = 0;
        for (size_t i = 0; path[i] && j + 1 < sizeof(fm_media_path); ++i) {
            fm_media_path[j++] = (path[i] == '\\') ? '/' : path[i];
        }
        while (j > 0 && fm_media_path[j - 1] == '/') --j;
        fm_media_path[j] = '\0';
    }
    fm_unlock();
    c->rax = 0;
}

static void voice_set_flag(CPU *c, int is_paused) {
    int flag = (uint8_t)c->rdx != 0;
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    if (v) {
        if (is_paused) v->paused = flag;
        else v->muted = (uint8_t)flag;
        mc = voice_copy_handles_locked(v, mhs);
    }
    c->rax = v ? 0 : FM_INVALID;
    fm_unlock();
    for (uint8_t i = 0; i < mc; ++i) {
        if (!mhs[i]) continue;
        if (is_paused) ps_audio_voice_set_paused(mhs[i], flag);
        else ps_audio_voice_set_mute(mhs[i], flag);
    }
}

static void voice_set_scalar(CPU *c, float val, int is_pitch) {
    uint32_t mhs[PS_FEV_MAX_LAYERS];
    float lvals[PS_FEV_MAX_LAYERS];
    uint8_t mc = 0;
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    if (v) {
        float eff;
        const float *mults;
        if (is_pitch) {
            v->pitch = val;
            eff = val * v->base_pitch;
            mults = v->layer_pitch;
        } else {
            v->volume = val;
            eff = val * v->base_vol;
            mults = v->layer_vol;
        }
        mc = voice_copy_handles_locked(v, mhs);
        for (uint8_t i = 0; i < mc; ++i) lvals[i] = eff * mults[i];
    }
    fm_unlock();
    for (uint8_t i = 0; i < mc; ++i) {
        if (!mhs[i]) continue;
        if (is_pitch) ps_audio_voice_set_pitch(mhs[i], lvals[i]);
        else ps_audio_voice_set_volume(mhs[i], lvals[i]);
    }
    c->rax = 0;
}

void I_fmod_event64_dll__setMute_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(CPU *c) {
    voice_set_flag(c, 0);
}

void I_fmod_event64_dll__setPaused_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(CPU *c) {
    voice_set_flag(c, 1);
}

void I_fmod_event64_dll__setPitch_Event_FMOD__QEAA_AW4FMOD_RESULT__MW4FMOD_EVENT_PITCHUNITS___Z(CPU *c) {
    voice_set_scalar(c, fm_pitch_units_to_mult(c->xmm[1].f[0], (uint32_t)c->r8), 1);
}

FMOD_OK_STUB(I_fmod_event64_dll__setPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z)
FMOD_OK_STUB(I_fmod_event64_dll__setReverbProperties_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_REVERB_PROPERTIES___Z)
FMOD_OK_STUB(I_fmod_event64_dll__setValue_EventParameter_FMOD__QEAA_AW4FMOD_RESULT__M_Z)

void I_fmod_event64_dll__setVolume_Event_FMOD__QEAA_AW4FMOD_RESULT__M_Z(CPU *c) {
    float vol = c->xmm[1].f[0];
    if (!isfinite(vol) || vol < 0.0f) vol = 0.0f;
    voice_set_scalar(c, vol, 0);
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
    uint64_t ft0 = fm_now_ns();
    atomic_fetch_add(&fm_starts, 1);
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
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    if (!v) {
        fm_unlock();
        c->rax = FM_INVALID;
        atomic_fetch_add(&fm_started, 1);
        return;
    }
    const PSFevGraph *g = NULL;
    const PSFevEvent *ev = fm_key_fev_event_locked(v->key, &g);
    // Two handles may have been acquired before either started.
    FMVoice *victim = limited_instance_locked(v->key, ev, v);
    if (victim && ev->max_behavior == FM_REJECT_NEW) {
        fm_unlock();
        c->rax = FM_EVENT_FAILED;
        atomic_fetch_add(&fm_started, 1);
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
        atomic_fetch_add(&fm_steals, 1);
        victim->remaining = 1; // deliver FM_FINISHED on next EventSystem::update
    }
    v->stolen = 0;
    uint64_t start_seq = v->start_seq = ++fm_voice_start_seq;
    FMRecentEffect *recent = &fm_recent_effects[start_seq % FM_RECENT];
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
            ? (1.0f - fm_rand01() * ev->vol_rand) : 1.0f;
        float event_pitch_offset = (ev->pitch_rand > 0.0f)
            ? ((fm_rand01() * 2.0f - 1.0f) * ev->pitch_rand) : 0.0f;
        for (uint8_t li = 0; li < ev->layer_count && plan_count < PS_FEV_MAX_LAYERS; ++li) {
            const PSFevSdefEntry *ent = fm_pick_weighted_entry(g, ev->sdef_idx[li]);
            if (!ent || ent->wb_idx >= g->wb_count) continue;
            const PSFevSdef *sd = &g->sdefs[ev->sdef_idx[li]];
            float sd_vol = sd->volume;
            if (sd->vol_rand > 0.0f && sd->vol_rand < 1.0f) {
                sd_vol *= sd->vol_rand + fm_rand01() * (1.0f - sd->vol_rand);
            }
            float layer_pitch_raw = event_pitch_offset + sd->pitch;
            if (sd->pitch_rand > 0.0f) {
                layer_pitch_raw += (fm_rand01() * 2.0f - 1.0f) * sd->pitch_rand;
            }
            float lpit = fm_pitch_units_to_mult(layer_pitch_raw, FM_PITCH_RAW);
            const char *wb_key = g->wavebanks[ent->wb_idx];
            FMLayerPlan *pl = &plans[plan_count++];
            pl->bank = fm_find_loaded_bank_by_key_locked(wb_key);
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
        if (fm_find_sample_across_banks_locked(ev_copy, &b, &sidx)) {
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

    // Resolve any loose disk-backed wavebanks outside g_fm_lock.
    for (uint8_t i = 0; i < plan_count; ++i) {
        if (!plans[i].bank && plans[i].loose_key[0]) {
            plans[i].bank = fm_open_loose_bank_by_key_unlocked(plans[i].loose_key);
        }
    }
    // Name-based loose fallback only if the event had no LGCY graph mapping.
    if (plan_count == 0 && !used_graph && ev_copy[0]) {
        Fsb5Bank *b = NULL;
        uint32_t sidx = 0;
        if (fm_find_loose_sample_unlocked(ev_copy, &b, &sidx)) {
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
            atomic_fetch_add(&fm_audible, 1);
            v->remaining = FM_CUE_UPDATES;
            new_mc = 0;
        }
        fm_unlock();
        for (uint8_t i = 0; i < new_mc; ++i) ps_audio_stop(new_mhs[i]);
    }
    c->rax = 0;
    atomic_fetch_add(&fm_started, 1);
    atomic_fetch_add_explicit(&fm_perf_ns, fm_now_ns() - ft0, memory_order_relaxed);
    atomic_fetch_add_explicit(&fm_perf_calls, 1u, memory_order_relaxed);
}

void I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(CPU *c) {
    fm_lock();
    FMVoice *v = FM_HANDLE(fm_voices, FM_VOICES, c->rcx);
    const PSFevEvent *ev = v ? fm_key_fev_event_locked(v->key, NULL) : NULL;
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
    fm_reset_projects_and_voices_locked();
    fm_unlock();
    c->rax = 0;
}

void I_fmod_event64_dll__unloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDH_Z(CPU *c) {
    const char *filename = (const char *)(uintptr_t)c->rdx;
    int stream_inst = (int)c->r8;
    char key[128];
    fm_normalize_bank_key(filename, key);
    Fsb5Bank *old[FM_PRELOADS];
    int old_count = 0;
    if (key[0]) {
        fm_lock();
        for (int i = 0; i < FM_PRELOADS; ++i) {
            if (fm_preloads[i].bank && strcmp(fm_preloads[i].bank_key, key) == 0 &&
                (stream_inst < 0 || fm_preloads[i].stream_instance == stream_inst)) {
                old[old_count++] = fm_preloads[i].bank;
                fm_preloads[i].bank = NULL;
                fm_preloads[i].bank_key[0] = '\0';
                if (stream_inst >= 0) break;
            }
        }
        fm_unlock();
    }
    for (int i = 0; i < old_count; ++i) {
        atomic_fetch_add(&fm_bank_unloads, 1);
        fsb5_release(old[i]);
    }
    c->rax = 0;
}

void I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c) {
    uint64_t ft0 = fm_now_ns();
    int mixer_live = ps_audio_mixed_frames() > 0;
    fm_lock();
    uint32_t n = fm_active_voice_count;
    if (n) {
        uint16_t snap[FM_VOICES];
        memcpy(snap, fm_active_voices, n * sizeof(snap[0]));
        for (uint32_t k = 0; k < n; ++k) {
            FMVoice *v = &fm_voices[snap[k]];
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
    atomic_fetch_add_explicit(&fm_perf_ns, fm_now_ns() - ft0, memory_order_relaxed);
    atomic_fetch_add_explicit(&fm_perf_calls, 1u, memory_order_relaxed);
    c->rax = 0;
}
