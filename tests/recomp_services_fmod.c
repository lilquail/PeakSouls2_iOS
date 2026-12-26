// FMOD Ex / Designer Event API, FEV LGCY parsing, bank transitions, and voice stealing tests.
#include "../src/recomp/recomp_fmod_event.c"
#include "fsb5_test_helper.h"
#include "recomp_test_common.h"

static unsigned finished;
static uint64_t expected_voice;
static void check_finished(CPU *callback) {
    assert(callback->rcx == expected_voice && callback->rdx == 4);
    assert(!callback->r8 && !callback->r9 && arg5(callback) == 0x123456789ULL);
    // Re-enter FMOD while finishing, using the same guest thread.
    uint32_t flags = 0;
    callback->rdx = PTR(&flags);
    I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(callback);
    assert(flags == FM_STATE_READY);
    ++finished;
}

static void test_bank_transition(void) {
    // Guest frees its old map buffer after unload. A retained stream can still
    // be finishing on the feeder thread when the new map reuses the address.
    uint8_t bytes[72] = {0};
    ps_fsb5_init_minimal_pcm16(bytes, 2);
    uint32_t info[2] = { sizeof info, sizeof bytes };
    uint64_t stack[8] = {0}, sound = 0;
    CPU c = {0};
    c.rsp = PTR(stack);
    for (unsigned i = 1; i <= 32; ++i) {
        wr32(PTR(bytes + 68), i);
        c.rdx = PTR(bytes); c.r8 = FMOD_MODE_OPENMEMORY_POINT;
        c.r9 = PTR(info); stack[5] = PTR(&sound);
        I_fmodex64_dll__createSound_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(&c);
        assert(!c.rax && sound);
        c.rdx = PTR("area.fsb"); c.r8 = 0; c.r9 = sound; stack[5] = 0;
        for (int repeat = 0; repeat < 2; ++repeat)
            I_fmod_event64_dll__preloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDHPEAVSound_2__N_Z(&c);
        Fsb5Bank *stream = fm_find_loaded_bank_by_key_locked("area");
        assert(stream);
        I_fmod_event64_dll__unloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDH_Z(&c);
        c.rcx = sound;
        I_fmodex64_dll__release_Sound_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
        wr32(PTR(bytes + 68), 0);
        uint32_t data = 0;
        assert(fsb5_read_bytes(stream, 68, &data, sizeof data) == sizeof data && data == i);
        fsb5_release(stream);
    }

    // unloadFSB with stream_inst < 0 must release ALL matching stream instances, not just the first.
    uint64_t s0 = 0, s1 = 0;
    c.rdx = PTR(bytes); c.r8 = FMOD_MODE_OPENMEMORY_POINT;
    c.r9 = PTR(info); stack[5] = PTR(&s0);
    I_fmodex64_dll__createSound_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(&c);
    assert(!c.rax && s0);
    stack[5] = PTR(&s1);
    I_fmodex64_dll__createSound_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(&c);
    assert(!c.rax && s1);
    c.rdx = PTR("multi.fsb"); c.r8 = 0; c.r9 = s0; stack[5] = 0;
    I_fmod_event64_dll__preloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDHPEAVSound_2__N_Z(&c);
    c.rdx = PTR("multi.fsb"); c.r8 = 1; c.r9 = s1; stack[5] = 0;
    I_fmod_event64_dll__preloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDHPEAVSound_2__N_Z(&c);
    c.rdx = PTR("multi.fsb"); c.r8 = (uint64_t)(int64_t)-1;
    I_fmod_event64_dll__unloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDH_Z(&c);
    assert(fm_find_loaded_bank_by_key_locked("multi") == NULL);
    c.rcx = s0; I_fmodex64_dll__release_Sound_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    c.rcx = s1; I_fmodex64_dll__release_Sound_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
}

typedef struct { uint8_t *buf; size_t pos, cap; } BufWr;
static void bw_u16(BufWr *w, uint16_t v) { assert(w->pos + 2 <= w->cap); memcpy(w->buf + w->pos, &v, 2); w->pos += 2; }
static void bw_u32(BufWr *w, uint32_t v) { assert(w->pos + 4 <= w->cap); memcpy(w->buf + w->pos, &v, 4); w->pos += 4; }
static void bw_f32(BufWr *w, float v)    { assert(w->pos + 4 <= w->cap); memcpy(w->buf + w->pos, &v, 4); w->pos += 4; }
static void bw_zero(BufWr *w, size_t n)  { assert(w->pos + n <= w->cap); memset(w->buf + w->pos, 0, n); w->pos += n; }
static void bw_lstr(BufWr *w, const char *s) {
    uint32_t len = (uint32_t)strlen(s) + 1;
    bw_u32(w, len);
    assert(w->pos + len <= w->cap);
    memcpy(w->buf + w->pos, s, len);
    w->pos += len;
}

static void test_silent_events(void) {
    uint64_t stack[128], project = 0, info = 0, voice = 0, other = 0, name = 0;
    CPU c = {0};
    c.rsp = PTR(stack + 128);
    // Minimal synthetic LGCY FEV with one silent 2D event ("m123456789") and no wavebanks.
    uint8_t lgcy[512];
    BufWr lw = {lgcy, 0, sizeof lgcy};
    bw_u32(&lw, 0x00450000); bw_u32(&lw, 0);
    bw_lstr(&lw, "test");
    bw_u32(&lw, 0); bw_u32(&lw, 0); // 0 wavebanks + wb_ver
    bw_lstr(&lw, "master"); bw_f32(&lw, 1.0f); bw_f32(&lw, 0.0f); bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 0);
    bw_u32(&lw, 1); // 1 top group -> 0 subgroups, 1 event ("m123456789")
    bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 1);
    bw_u32(&lw, 8); bw_u32(&lw, 1); // ev_type=8, name_idx=1 ("m123456789")
    size_t hdr_pos = lw.pos;
    bw_zero(&lw, 160);
    uint32_t mode2d = 0x08;
    memcpy(lgcy + hdr_pos + 44, &mode2d, 4);
    bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 0); // 0 layers, 0 params, 0 uprops
    bw_u32(&lw, 1); bw_lstr(&lw, "master");         // 1 category
    bw_u32(&lw, 0); bw_u32(&lw, 0);                 // 0 sdef_props, 0 sdefs
    bw_u32(&lw, 0); bw_u32(&lw, 8); memcpy(lgcy + lw.pos, "comp", 4); lw.pos += 4;

    uint8_t data[1024] = {0};
    BufWr f = {data, 0, sizeof data};
    memcpy(data + f.pos, "RIFF", 4); f.pos += 4;
    size_t riff_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(data + f.pos, "FEV LIST", 8); f.pos += 8;
    size_t list_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(data + f.pos, "PROJPROP", 8); f.pos += 8;
    bw_u32(&f, 9); bw_lstr(&f, "test");
    if (f.pos & 1) data[f.pos++] = 0;
    memcpy(data + f.pos, "STRR", 4); f.pos += 4;
    const char strs[] = "group\0m123456789\0/filter";
    bw_u32(&f, 4 + 12 + (uint32_t)sizeof strs);
    bw_u32(&f, 3); bw_u32(&f, 0); bw_u32(&f, 6); bw_u32(&f, 17);
    memcpy(data + f.pos, strs, sizeof strs); f.pos += sizeof strs;
    if (f.pos & 1) data[f.pos++] = 0;
    memcpy(data + f.pos, "LGCY", 4); f.pos += 4;
    bw_u32(&f, (uint32_t)lw.pos);
    memcpy(data + f.pos, lgcy, lw.pos); f.pos += lw.pos;
    if (f.pos & 1) data[f.pos++] = 0;
    wr32(PTR(data + riff_sz_pos), (uint32_t)(f.pos - 8));
    wr32(PTR(data + list_sz_pos), (uint32_t)(f.pos - list_sz_pos - 4));

    PSFev parsed;
    assert(!fev_parse(&parsed, data, f.pos - 1));
    assert(fev_parse(&parsed, data, f.pos));
    assert(fev_strr(&parsed, 1) && !strcmp(fev_strr(&parsed, 1), "m123456789"));
    assert(!fev_strr(&parsed, 99));
    uint32_t load[8] = {32, 0, 0, 0, 0, (uint32_t)f.pos};
    c.rdx = PTR(data); c.r8 = PTR(load); c.r9 = PTR(&project);
    I_fmod_event64_dll__load_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAUFMOD_EVENT_LOADINFO__PEAPEAVEventProject_2__Z(&c);
    assert(!c.rax && project);
    memset(data, 0, sizeof data);
    uint32_t n = 0;
    CPU nested = c;
    uint64_t args[] = {project, PTR(&n)};
    assert(!PSRecompGuestCall(&nested, rd64(rd64(project) + 7 * 8), 2, args) && n == 1);
    uint64_t lookup[] = {project, 0, FM_INFOONLY, PTR(&info)};
    assert(!PSRecompGuestCall(&nested, rd64(rd64(project) + 6 * 8), 4, lookup) && info);
    uint32_t fields[16] = {0};
    fields[5] = 32;
    c.rcx = info; c.rdx = 0; c.r8 = PTR(&name); c.r9 = PTR(fields);
    I_fmod_event64_dll__getInfo_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAHPEAPEADPEAUFMOD_EVENT_INFO___Z(&c);
    assert(!c.rax && !strcmp((char *)(uintptr_t)name, "m123456789") && fields[5] == 0);
    c.rdx = PTR(&n);
    I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(&c);
    assert(n & FM_STATE_INFOONLY);
    c.rcx = fm_obj(FMOD_OBJ_GROUP); c.rdx = name; c.r8 = 9; c.r9 = PTR(&voice);
    event_by_name(&c);
    assert(voice && voice != info);
    c.r9 = PTR(&other); event_by_name(&c);
    assert(other && other != voice);
    c.rcx = voice; c.rdx = PSRecompHostFn(check_finished, "finished"); c.r8 = 0x123456789ULL;
    I_fmod_event64_dll__setCallback_Event_FMOD__QEAA_AW4FMOD_RESULT__P6A_AW43_PEAUFMOD_EVENT__W4FMOD_EVENT_CALLBACKTYPE__PEAX22_Z2_Z(&c);
    expected_voice = voice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    c.rdx = PTR(&n);
    for (int i = 0; i < 20; i++) {
        I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(&c);
        assert(n & FM_STATE_PLAYING);
    }
    c.rcx = other;
    I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(&c);
    assert(n == FM_STATE_READY);
    c.rcx = voice; c.rdx = 1;
    I_fmod_event64_dll__setPaused_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    for (int i = 0; i < 20; i++) I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!finished);
    c.rdx = 0;
    I_fmod_event64_dll__setPaused_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    for (int i = 0; i < 20; i++) I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(finished == 1 && c.rsp == PTR(stack + 128) && c.rcx == voice);
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    assert(finished == 2);
}

static void test_fev_lgcy(void) {
    // Build a synthetic FEV1 LGCY container matching DS2 SotFS's binary layout.
    uint8_t lgcy[1024];
    BufWr w = {lgcy, 0, sizeof lgcy};
    bw_u32(&w, 0x00450000); bw_u32(&w, 0);
    bw_lstr(&w, "testproj");
    bw_u32(&w, 1); bw_u32(&w, 0);                 // 1 wavebank + wb_ver
    bw_u32(&w, 0x200); bw_zero(&w, 16);           // load-into-memory wavebank
    bw_lstr(&w, "Bank0.FSB");
    // Category tree: master -> SE
    bw_lstr(&w, "master"); bw_f32(&w, 1.0f); bw_f32(&w, 0.0f); bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 1);
    bw_lstr(&w, "SE");     bw_f32(&w, 1.0f); bw_f32(&w, 0.0f); bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 0);
    // 1 top group -> 0 subgroups, 1 complex 3D event ("f000000001")
    bw_u32(&w, 1);
    bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 1);
    bw_u32(&w, 8); bw_u32(&w, 1);                 // ev_type=8 (complex), name_idx=1 ("f000000001")
    size_t hdr_pos = w.pos;
    bw_zero(&w, 160);
    float vol = 0.0f, pitch = -5.0f / 48, mind = 2.0f, maxd = 40.0f;
    float pitch_rand = 2.0f / 48, vol_rand = 0.25f;
    uint32_t prio = 5, maxpb = 4;
    uint32_t mode3d = 0x04000010, behavior = 2, fade_in = 150, fade_out = 750;
    memcpy(lgcy + hdr_pos + 16, &vol, 4);
    memcpy(lgcy + hdr_pos + 20, &pitch, 4);
    memcpy(lgcy + hdr_pos + 24, &pitch_rand, 4);
    memcpy(lgcy + hdr_pos + 28, &vol_rand, 4);
    memcpy(lgcy + hdr_pos + 32, &prio, 4);
    memcpy(lgcy + hdr_pos + 36, &maxpb, 4);
    memcpy(lgcy + hdr_pos + 44, &mode3d, 4);
    memcpy(lgcy + hdr_pos + 48, &mind, 4);
    memcpy(lgcy + hdr_pos + 52, &maxd, 4);
    memcpy(lgcy + hdr_pos + 112, &behavior, 4);
    memcpy(lgcy + hdr_pos + 132, &fade_in, 4);
    memcpy(lgcy + hdr_pos + 136, &fade_out, 4);
    // 1 layer with 1 sounddef instance (sdef_idx=0, loop_mode=1 oneshot)
    bw_u32(&w, 1);
    bw_u16(&w, 2); bw_u16(&w, 65535); bw_u16(&w, 0); bw_u16(&w, 1); bw_u16(&w, 1);
    size_t si_pos = w.pos;
    bw_zero(&w, 58);
    uint16_t sidx = 0; uint32_t lmode = 1;
    memcpy(lgcy + si_pos + 0, &sidx, 2);
    memcpy(lgcy + si_pos + 14, &lmode, 4);
    // Primary volume envelope, referring to EPRP points in reverse storage order.
    bw_u32(&w, ~0u); bw_lstr(&w, "");
    bw_u32(&w, 0); bw_u32(&w, 12); bw_u32(&w, 0);
    bw_u32(&w, 2); bw_u32(&w, 1); bw_u32(&w, 0);
    bw_u32(&w, 0); bw_u32(&w, 0);
    // The volume curve's distance range is independent of 3D min/max.
    bw_u32(&w, 1);
    bw_u32(&w, 2); bw_u32(&w, 0);
    bw_f32(&w, 0.0f); bw_f32(&w, 20.0f); bw_zero(&w, 16);
    // 3 user properties: playDistance, stopDistance, returnType
    bw_u32(&w, 3);
    bw_lstr(&w, "playDistance"); bw_u32(&w, 1); bw_f32(&w, 25.0f);
    bw_lstr(&w, "stopDistance"); bw_u32(&w, 1); bw_f32(&w, 30.0f);
    bw_lstr(&w, "returnType");   bw_u32(&w, 0); bw_u32(&w, 2);
    // 1 category: "SE"
    bw_u32(&w, 1); bw_lstr(&w, "SE");
    // 1 sdef_prop (74 bytes: vol=0.25, vol_rand=0.5, pitch=-0.05, pitch_rand=0.04) + 1 sdef
    bw_u32(&w, 1);
    size_t sp_pos = w.pos;
    bw_zero(&w, 74);
    float sp_vol = 0.25f, sp_vr = 0.5f, sp_pit = -0.05f, sp_pr = 0.04f;
    memcpy(lgcy + sp_pos + 16, &sp_vol, 4);
    memcpy(lgcy + sp_pos + 32, &sp_vr, 4);
    memcpy(lgcy + sp_pos + 36, &sp_pit, 4);
    memcpy(lgcy + sp_pos + 52, &sp_pr, 4);
    bw_u32(&w, 1);
    bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 2);
    bw_u32(&w, 0); bw_u32(&w, 100); bw_lstr(&w, "click0.wav"); bw_u32(&w, 0); bw_u32(&w, 7); bw_u32(&w, 500);
    bw_u32(&w, 0); bw_u32(&w, 50);  bw_lstr(&w, "click1.wav"); bw_u32(&w, 0); bw_u32(&w, 8); bw_u32(&w, 600);
    // 12-byte comp trailer
    bw_u32(&w, 0); bw_u32(&w, 8); memcpy(lgcy + w.pos, "comp", 4); w.pos += 4;
    size_t lgcy_len = w.pos;

    // Wrap into RIFF/FEV /LIST/PROJ { PROP, STRR, LGCY }
    uint8_t fev_buf[2048] = {0};
    BufWr f = {fev_buf, 0, sizeof fev_buf};
    memcpy(fev_buf + f.pos, "RIFF", 4); f.pos += 4;
    size_t riff_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(fev_buf + f.pos, "FEV LIST", 8); f.pos += 8;
    size_t list_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(fev_buf + f.pos, "PROJPROP", 8); f.pos += 8;
    bw_u32(&f, 4 + 9); bw_lstr(&f, "testproj");
    if (f.pos & 1) fev_buf[f.pos++] = 0;
    // STRR group, event and primary parameter
    memcpy(fev_buf + f.pos, "STRR", 4); f.pos += 4;
    const char strs[] = "grp\0f000000001\0(distance)";
    uint32_t strr_sz = 4 + 12 + (uint32_t)sizeof strs;
    bw_u32(&f, strr_sz);
    bw_u32(&f, 3); bw_u32(&f, 0); bw_u32(&f, 4); bw_u32(&f, 15);
    memcpy(fev_buf + f.pos, strs, sizeof strs); f.pos += sizeof strs;
    if (f.pos & 1) fev_buf[f.pos++] = 0;
    memcpy(fev_buf + f.pos, "EPRP", 4); f.pos += 4;
    bw_u32(&f, 28); bw_u32(&f, 2);
    bw_f32(&f, 1); bw_f32(&f, 0); bw_u32(&f, 2);
    bw_f32(&f, 0); bw_f32(&f, 1); bw_u32(&f, 1);
    // LGCY chunk
    memcpy(fev_buf + f.pos, "LGCY", 4); f.pos += 4;
    bw_u32(&f, (uint32_t)lgcy_len);
    memcpy(fev_buf + f.pos, lgcy, lgcy_len); f.pos += lgcy_len;
    if (f.pos & 1) fev_buf[f.pos++] = 0;
    wr32(PTR(fev_buf + riff_sz_pos), (uint32_t)(f.pos - 8));
    wr32(PTR(fev_buf + list_sz_pos), (uint32_t)(f.pos - list_sz_pos - 4));

    // Direct parser verification
    PSFev parsed;
    assert(fev_parse(&parsed, fev_buf, f.pos) && parsed.lgcy && parsed.lgcy_size == lgcy_len);
    PSFevGraph graph;
    assert(fev_parse_lgcy(&graph, &parsed));
    assert(graph.wb_count == 1 && !strcmp(graph.wavebanks[0], "bank0") && graph.wb_types[0] == 1);
    assert(graph.cat_count == 2 && !strcmp(graph.cats[1].name, "SE"));
    assert(graph.event_count == 1 && !strcmp(graph.events[0].name, "f000000001"));
    assert(graph.events[0].mode == 0x10 && graph.events[0].oneshot == 1);
    assert(graph.curve_count == 1 && graph.events[0].curve_id[0] == 1);
    assert(graph.events[0].curve_min == 0.0f && graph.events[0].curve_max == 20.0f);
    assert(graph.curves[0].count == 2 && graph.curves[0].points[0].gain == 1.0f);
    assert(graph.curves[0].points[1].gain == 0.0f && graph.curves[0].points[1].shape == 2);
    assert(graph.events[0].has_play_dist && graph.events[0].play_dist == 25.0f);
    assert(graph.events[0].has_stop_dist && graph.events[0].stop_dist == 30.0f);
    assert(graph.events[0].has_return_type && graph.events[0].return_type == 2);
    assert(graph.sdef_count == 1 && graph.sdefs[0].entry_count == 2 && graph.entries[0].subsound_idx == 7);
    assert(graph.sdefs[0].volume == 0.25f && graph.sdefs[0].vol_rand == 0.5f);
    assert(graph.sdefs[0].pitch == -0.05f && graph.sdefs[0].pitch_rand == 0.04f);
    fev_graph_free(&graph);

    // Full FMOD EventSystem integration check
    uint64_t stack[128] = {0}, project = 0, voice = 0, grp = 0, gvoice = 0;
    CPU c = {0};
    c.rsp = PTR(stack + 128);
    uint32_t load[8] = {32, 0, 0, 0, 0, (uint32_t)f.pos};
    c.rdx = PTR(fev_buf); c.r8 = PTR(load); c.r9 = PTR(&project);
    I_fmod_event64_dll__load_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAUFMOD_EVENT_LOADINFO__PEAPEAVEventProject_2__Z(&c);
    assert(!c.rax && project);

    // Strict project/ prefix required on EventSystem::getEvent
    c.rcx = fm_obj(FMOD_OBJ_EVSYS); c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&voice);
    I_fmod_event64_dll__getEvent_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAPEAVEvent_2__Z(&c);
    assert(c.rax == 44 && !voice);

    c.rdx = PTR("testproj/grp/f000000001"); c.r9 = PTR(&voice);
    I_fmod_event64_dll__getEvent_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAPEAVEvent_2__Z(&c);
    assert(!c.rax && voice);

    // User properties (case-insensitive) + missing property -> 44
    float fval = 0.0f; int32_t ival = 0;
    c.rcx = voice; c.rdx = PTR("PlayDistance"); c.r8 = PTR(&fval);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(!c.rax && fval == 25.0f);
    c.rdx = PTR("StopDistance"); c.r8 = PTR(&fval);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(!c.rax && fval == 30.0f);
    c.rdx = PTR("returnType"); c.r8 = PTR(&ival);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(!c.rax && ival == 2);
    c.rdx = PTR("NoSuchProp"); c.r8 = PTR(&fval);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(c.rax == 44);

    // Built-in properties by index (MODE, ONESHOT, MAX_PLAYBACKS, 3D distances)
    uint32_t uval = 0;
    const float expected[] = {vol, vol_rand, pitch, -5.0f / 12, -5, -2.5f, pitch_rand, 2.0f / 12, 2, 1};
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        c.rdx = i + 1; c.r8 = PTR(&fval);
        I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
        assert(!c.rax && fabsf(fval - expected[i]) < 0.00001f);
    }
    const unsigned properties[][2] = {{13, behavior}, {16, 0x04000000}, {36, fade_in}, {37, fade_out}};
    for (unsigned i = 0; i < sizeof properties / sizeof *properties; ++i) {
        c.rdx = properties[i][0]; c.r8 = PTR(&uval);
        I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
        assert(!c.rax && uval == properties[i][1]);
    }
    c.rdx = 14; c.r8 = PTR(&uval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && uval == 0x10);
    c.rdx = 35; c.r8 = PTR(&uval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && uval == 1);
    c.rdx = 12; c.r8 = PTR(&uval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && uval == 4);
    c.rdx = 17; c.r8 = PTR(&fval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && fval == 2.0f);
    c.rdx = 18; c.r8 = PTR(&fval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && fval == 40.0f);

    // Event::getInfo fills wavebankinfo (stride 288, +0x11c type=1) and lengthms
    uint8_t wbinfo[288] = {0};
    uint8_t evinfo[64] = {0};
    wr32(PTR(evinfo + 20), 1);          // maxwavebanks = 1
    wr64(PTR(evinfo + 24), PTR(wbinfo));
    uint64_t evname = 0;
    c.rcx = voice; c.rdx = 0; c.r8 = PTR(&evname); c.r9 = PTR(evinfo);
    I_fmod_event64_dll__getInfo_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAHPEAPEADPEAUFMOD_EVENT_INFO___Z(&c);
    assert(!c.rax && rd32(PTR(evinfo + 8)) == 500 && rd32(PTR(evinfo + 20)) == 1);
    assert(!strcmp((char *)wbinfo, "bank0") && rd32(PTR(wbinfo + 0x11c)) == 1);

    // Event::getParentGroup -> per-project FMGroup -> EventGroup::getEvent("f000000001")
    c.rcx = voice; c.rdx = PTR(&grp);
    I_fmod_event64_dll__getParentGroup_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVEventGroup_2__Z(&c);
    assert(!c.rax && grp);
    c.rcx = grp; c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&gvoice);
    event_by_name(&c);
    assert(!c.rax && gvoice && gvoice != voice);

    // Two instances of a limited event before the next update. An evicted
    // voice still owes one callback but must no longer occupy a playback slot.
    FMVoice *first = (FMVoice *)(uintptr_t)voice, *second = (FMVoice *)(uintptr_t)gvoice;
    assert(first->key && first->key == second->key);
    assert(first->base_vol == 0.0f && fabsf(first->base_pitch - 0.7491535f) < 0.00001f);
    assert(fabsf(fm_pitch_units_to_mult(-0.1f, FM_PITCH_RAW) * 44100 - 33421.6f) < 0.1f);
    const float offsets[] = {-0.25f, -1.0f, -12.0f, -6.0f};
    c.rcx = voice;
    for (unsigned units = 0; units < 4; ++units) {
        c.xmm[1].f[0] = offsets[units]; c.r8 = units;
        I_fmod_event64_dll__setPitch_Event_FMOD__QEAA_AW4FMOD_RESULT__MW4FMOD_EVENT_PITCHUNITS___Z(&c);
        assert(!c.rax && first->pitch == 0.5f);
    }
    c.xmm[1].f[0] = 0; c.r8 = FM_PITCH_RAW;
    I_fmod_event64_dll__setPitch_Event_FMOD__QEAA_AW4FMOD_RESULT__MW4FMOD_EVENT_PITCHUNITS___Z(&c);
    assert(!c.rax && first->pitch == 1.0f);
    c.rcx = PTR(&fm_categories[first->category]);
    c.xmm[1].f[0] = -6.0f; c.r8 = FM_PITCH_SEMITONES;
    cat_set_pitch(&c);
    c.rdx = PTR(&fval); c.r8 = FM_PITCH_OCTAVES;
    cat_get_pitch(&c);
    assert(!c.rax && fval == -0.5f);
    c.xmm[1].f[0] = 0;
    cat_set_pitch(&c);
    PSFevEvent *event = &((FMProject *)(uintptr_t)project)->graph.events[first->key->ev_idx];
    event->max_playbacks = 1;
    event->max_behavior = FM_STEAL_OLDEST;
    expected_voice = voice;
    first->callback = PSRecompHostFn(check_finished, "finished");
    first->userdata = 0x123456789ULL;
    unsigned before = finished;
    c.rcx = voice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!c.rax && first->remaining);
    c.rcx = gvoice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!c.rax && second->remaining && finished == before);
    for (unsigned i = 0; i < 2; ++i)
        I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(finished == before + 1 && !first->remaining && second->remaining);

    // Reject playback when at the limit, including pre-acquired handles.
    event->max_behavior = FM_REJECT_NEW;
    uint64_t rejected = 1;
    c.rcx = grp; c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&rejected);
    event_by_name(&c);
    assert(c.rax == 83 && !rejected);
    c.r8 = FM_INFOONLY;
    event_by_name(&c);
    assert(!c.rax && rejected == PTR(first->key));
    c.rcx = voice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(c.rax == 83 && !first->remaining && !second->stolen);

    // With two live instances, make the older one louder. Choosing the
    // quietest must account for the actual mixer output, including fades.
    event->max_playbacks = 2;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!c.rax && first->remaining && first->start_seq > second->start_seq);
    uint8_t pcm[68 + 2048] = {0};
    ps_fsb5_init_minimal_pcm16(pcm, 1024);
    Fsb5Bank *bank = fsb5_open_memory(pcm, sizeof pcm, 1);
    PsAudioPlayParams params = { .volume = 1, .pitch = 1, .looping = 1 };
    second->mix_handles[0] = ps_audio_play(bank, 0, &params);
    params.volume = 0.25f;
    first->mix_handles[0] = ps_audio_play(bank, 0, &params);
    assert(first->mix_handles[0] && second->mix_handles[0]);
    first->has_audio = second->has_audio = first->mix_count = second->mix_count = 1;
    event->max_behavior = FM_STEAL_OLDEST;
    assert(limited_instance_locked(first->key, event, NULL) == second);
    event->max_behavior = FM_STEAL_NEWEST;
    assert(limited_instance_locked(first->key, event, NULL) == first);
    event->max_behavior = FM_STEAL_QUIETEST;
    assert(limited_instance_locked(first->key, event, NULL) == first);
    ps_audio_voice_set_mute(second->mix_handles[0], 1);
    assert(limited_instance_locked(first->key, event, NULL) == second);
    ps_audio_voice_set_mute(second->mix_handles[0], 0);

    // A normal stop finishes once after the release. Immediate stop
    // interrupts the release and the next update must not finish it twice.
    float out[960] = {0};
    ps_audio_mix(out, 480);
    event->fade_out_ms = 20;
    c.rcx = gvoice; c.rdx = 0;
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    ps_audio_mix(out, 480);
    I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(second->remaining);
    ps_audio_mix(out, 480);
    I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!second->remaining && first->remaining);
    c.rcx = voice; c.rdx = 0;
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    assert(first->remaining);
    c.rdx = 1;
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!first->remaining && finished == before + 2);

    // Position updates can arrive both before and after a menu effect starts.
    // Only spatial events should lose volume as the camera moves away.
    for (unsigned mode = 8; mode <= 16; mode *= 2) {
        event->mode = (uint16_t)mode;
        uint64_t handle = 0;
        c.rcx = grp; c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&handle);
        event_by_name(&c);
        assert(!c.rax && handle);
        FMVoice *effect = (FMVoice *)(uintptr_t)handle;
        float point[3] = {0, 0, 0};
        c.rcx = handle; c.rdx = PTR(point);
        I_fmod_event64_dll__set3DAttributes_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_VECTOR__00_Z(&c);
        assert(!c.rax && effect->is_3d == (mode == 16));
        I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
        assert(!c.rax && effect->remaining);
        params.is_3d = effect->is_3d;
        effect->mix_handles[0] = ps_audio_play(bank, 0, &params);
        effect->mix_count = 1;
        float near_gain = event_gain_squared(effect);
        point[2] = 10.0f;
        I_fmod_event64_dll__set3DAttributes_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_VECTOR__00_Z(&c);
        float far_gain = event_gain_squared(effect);
        assert(!c.rax && near_gain > 0);
        if (mode == 8) assert(far_gain == near_gain);
        else assert(far_gain < near_gain * 0.02f);
        c.rdx = 1;
        I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    }
    char report[640];
    PSRecompFmodReport(report, sizeof report);
    assert(strstr(report, "f000000001/2D* f000000001/3D*"));
    fsb5_release(bank);

    // Clean release
    CPU nested = c;
    uint64_t rel_args[1] = {project};
    assert(!PSRecompGuestCall(&nested, rd64(rd64(project) + 0), 1, rel_args));
}

void test_recomp_fmod(void) {
    test_silent_events();
    test_bank_transition();
    test_fev_lgcy();
}
