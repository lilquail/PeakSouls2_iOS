// Guest Steamworks API64 shims, CCallback registry, and GamepadTextInput bridge.
#include "recomp_internal.h"

// ---------------- STEAM_API64.DLL ----------------

enum {
    ST_USER = 0, ST_APPS, ST_UTILS, ST_FRIENDS, ST_STUB_VTBL, ST_VTBL_COUNT
};
enum {
    ST_STATS = 4, ST_MATCH, ST_NET, ST_CLIENT, ST_OBJ_COUNT
};
static uint64_t g_steam_vtbls[ST_VTBL_COUNT][64];
static uint64_t g_steam_objs[ST_OBJ_COUNT];
static const char g_steam_lang[] = "english";
static const char g_steam_country[] = "US";
static const char g_steam_name[] = "Player";

static void steam_ret0(CPU *c) { c->rax = 0; }
static void steam_session_ready(CPU *c) {
    const PSNativeSteamSession *s=PSRecompSteam();
    c->rax=s && s->steamId && s->appId==PS_SCHOLAR_APP_ID;
#ifdef __APPLE__
    if (!s || s->ticketLength<50 || s->ticketLength>sizeof s->ticket) c->rax=0;
#endif
}
static void steam_subscribed_app(CPU *c) {
    steam_session_ready(c);
    if ((uint32_t)c->rdx!=PS_SCHOLAR_APP_ID) c->rax=0;
}
static void steam_user_get_id(CPU *c) {
    const PSNativeSteamSession *s = PSRecompSteam();
    uint64_t id = s ? s->steamId : 0;
    // MSVC x64 returns 8-byte CSteamID struct by value in RAX (or via hidden RDX ptr if >8B; CSteamID is 8B)
    // Wait: CSteamID is a non-trivial C++ struct (has constructors), so MSVC passes hidden out-ptr in RDX!
    if (c->rdx >= 0x10000ULL) { wr64(c->rdx, id); c->rax = c->rdx; }
    else c->rax = id;
}
static void steam_utils_get_appid(CPU *c) {
    const PSNativeSteamSession *s = PSRecompSteam();
    c->rax = s ? s->appId : 0;
}
static void steam_utils_get_country(CPU *c) { c->rax = (uint64_t)(uintptr_t)g_steam_country; }
static void steam_apps_get_lang(CPU *c) { c->rax = (uint64_t)(uintptr_t)g_steam_lang; }
static void steam_friends_get_name(CPU *c) { c->rax = (uint64_t)(uintptr_t)g_steam_name; }

// ---- Steamworks CCallback registry & GamepadTextInput (Callback ID 714) ----

enum { PS_STEAM_MAX_CBS = 64, PS_STEAM_CB_GAMEPAD_TEXT = 714 };
typedef struct {
    uint64_t obj;
    int32_t id;
} SteamCBEntry;

static SteamCBEntry g_steam_cbs[PS_STEAM_MAX_CBS];
static PSRecompKeyboardFn g_kb_handler = NULL;
static char g_kb_text[256];
static int g_kb_submitted = 0;
static _Atomic int g_kb_pending = 0;

void PSRecompSetKeyboardHandler(PSRecompKeyboardFn fn) {
    ps_mutex_lock(&g_sync_lock);
    g_kb_handler = fn;
    atomic_store_explicit(&g_kb_pending, 0, memory_order_release);
    ps_mutex_unlock(&g_sync_lock);
}

void PSRecompSubmitKeyboard(int submitted, const char *utf8_text) {
    ps_mutex_lock(&g_sync_lock);
    g_kb_submitted = submitted ? 1 : 0;
    if (submitted && utf8_text) {
        snprintf(g_kb_text, sizeof g_kb_text, "%s", utf8_text);
    } else if (!submitted) {
        g_kb_text[0] = '\0';
    }
    atomic_store_explicit(&g_kb_pending, 1, memory_order_release);
    ps_mutex_unlock(&g_sync_lock);
}

static void steam_utils_in_big_picture(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    int avail = g_kb_handler != NULL;
    ps_mutex_unlock(&g_sync_lock);
    c->rax = avail ? 1 : 0;
}

static void steam_utils_show_gamepad_text(CPU *c) {
    int is_password = ((uint32_t)c->rdx) == 1u;
    const char *desc = c->r9 ? (const char *)(uintptr_t)c->r9 : "";
    uint32_t max_chars = (uint32_t)arg5(c);
    uint64_t existing_va = arg6(c);
    const char *existing = existing_va ? (const char *)(uintptr_t)existing_va : "";
    if (!max_chars || max_chars > 128) max_chars = 32;

    char desc_copy[128], exist_copy[128];
    snprintf(desc_copy, sizeof desc_copy, "%s", desc);
    snprintf(exist_copy, sizeof exist_copy, "%s", existing);

    ps_mutex_lock(&g_sync_lock);
    PSRecompKeyboardFn fn = g_kb_handler;
    if (!fn) {
        ps_mutex_unlock(&g_sync_lock);
        c->rax = 0;
        return;
    }
    atomic_store_explicit(&g_kb_pending, 0, memory_order_release);
    ps_mutex_unlock(&g_sync_lock);

    fn(desc_copy, exist_copy, max_chars, is_password);
    c->rax = 1;
}

static void steam_utils_get_text_len(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    uint32_t len = (uint32_t)strlen(g_kb_text);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = len;
}

static void steam_utils_get_text_input(CPU *c) {
    uint64_t dst_va = c->rdx;
    uint32_t cap = (uint32_t)c->r8;
    if (!dst_va || cap == 0) {
        c->rax = 0;
        return;
    }
    ps_mutex_lock(&g_sync_lock);
    size_t len = strlen(g_kb_text);
    if (len >= cap) len = cap - 1;
    memcpy((void *)(uintptr_t)dst_va, g_kb_text, len);
    wr8(dst_va + len, 0);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = 1;
}

void ps_recomp_steam_init(void) {
    uint64_t fn0 = PSRecompHostFn(steam_ret0, "steam!ret0");
    uint64_t fn1 = PSRecompHostFn(steam_session_ready, "steam!session");
    for (int i = 0; i < ST_VTBL_COUNT; i++) {
        for (int s = 0; s < 64; s++) g_steam_vtbls[i][s] = fn0;
    }
    for (int i = 0; i < ST_OBJ_COUNT; i++) {
        g_steam_objs[i] = (uint64_t)(uintptr_t)g_steam_vtbls[i < ST_STUB_VTBL ? i : ST_STUB_VTBL];
    }
    // ISteamUser: slot 1 = BLoggedOn, slot 2 = GetSteamID
    g_steam_vtbls[ST_USER][1] = fn1;
    g_steam_vtbls[ST_USER][2] = PSRecompHostFn(steam_user_get_id, "ISteamUser::GetSteamID");
    // ISteamApps006: 0=BIsSubscribed, 4=GetCurrentGameLanguage, 5=GetAvailableGameLanguages, 6=BIsSubscribedApp, 7=BIsDlcInstalled
    g_steam_vtbls[ST_APPS][0] = fn1;
    g_steam_vtbls[ST_APPS][4] = PSRecompHostFn(steam_apps_get_lang, "ISteamApps::GetCurrentGameLanguage");
    g_steam_vtbls[ST_APPS][5] = PSRecompHostFn(steam_apps_get_lang, "ISteamApps::GetAvailableGameLanguages");
    g_steam_vtbls[ST_APPS][6] = PSRecompHostFn(steam_subscribed_app, "ISteamApps::BIsSubscribedApp");
    g_steam_vtbls[ST_APPS][7] = fn0; // No individual DLC licenses in this session.
    // ISteamUtils: slot 2 = GetIPCountry, slot 9 = GetAppID, 17/20/21/22 = GamepadTextInput
    g_steam_vtbls[ST_UTILS][2]  = PSRecompHostFn(steam_utils_get_country, "ISteamUtils::GetIPCountry");
    g_steam_vtbls[ST_UTILS][9]  = PSRecompHostFn(steam_utils_get_appid, "ISteamUtils::GetAppID");
    g_steam_vtbls[ST_UTILS][17] = PSRecompHostFn(steam_utils_in_big_picture, "ISteamUtils::IsSteamInBigPictureMode");
    g_steam_vtbls[ST_UTILS][20] = PSRecompHostFn(steam_utils_show_gamepad_text, "ISteamUtils::ShowGamepadTextInput");
    g_steam_vtbls[ST_UTILS][21] = PSRecompHostFn(steam_utils_get_text_len, "ISteamUtils::GetEnteredGamepadTextLength");
    g_steam_vtbls[ST_UTILS][22] = PSRecompHostFn(steam_utils_get_text_input, "ISteamUtils::GetEnteredGamepadTextInput");
    // ISteamFriends: slot 0 = GetPersonaName
    g_steam_vtbls[ST_FRIENDS][0] = PSRecompHostFn(steam_friends_get_name, "ISteamFriends::GetPersonaName");
}

void I_steam_api64_dll_SteamAPI_RestartAppIfNecessary(CPU *c) {
    PSRecompLog("[recomp/steam] SteamAPI_RestartAppIfNecessary(%u) -> 0\n", (uint32_t)c->rcx);
    c->rax = 0;
}
void I_steam_api64_dll_SteamAPI_Init(CPU *c) {
    steam_session_ready(c);
    PSRecompLog("[recomp/steam] SteamAPI_Init() -> %u\n",(unsigned)c->rax);
}
void I_steam_api64_dll_SteamAPI_Shutdown(CPU *c) { (void)c; }

void I_steam_api64_dll_SteamAPI_RegisterCallback(CPU *c) {
    uint64_t obj = c->rcx;
    int32_t id = (int32_t)c->rdx;
    if (!obj) return;
    ps_mutex_lock(&g_sync_lock);
    int free_idx = -1;
    for (int i = 0; i < PS_STEAM_MAX_CBS; ++i) {
        if (g_steam_cbs[i].obj == obj) { free_idx = i; break; }
        if (!g_steam_cbs[i].obj && free_idx < 0) free_idx = i;
    }
    if (free_idx >= 0) {
        g_steam_cbs[free_idx].obj = obj;
        g_steam_cbs[free_idx].id = id;
        wr8(obj + 0x08, (uint8_t)(rd8(obj + 0x08) | 0x01u));
        wr32(obj + 0x0C, (uint32_t)id);
    }
    ps_mutex_unlock(&g_sync_lock);
}

void I_steam_api64_dll_SteamAPI_UnregisterCallback(CPU *c) {
    uint64_t obj = c->rcx;
    if (!obj) return;
    ps_mutex_lock(&g_sync_lock);
    for (int i = 0; i < PS_STEAM_MAX_CBS; ++i) {
        if (g_steam_cbs[i].obj == obj) {
            g_steam_cbs[i].obj = 0;
            g_steam_cbs[i].id = 0;
            break;
        }
    }
    wr8(obj + 0x08, (uint8_t)(rd8(obj + 0x08) & ~0x01u));
    ps_mutex_unlock(&g_sync_lock);
}

void I_steam_api64_dll_SteamAPI_RunCallbacks(CPU *c) {
    if (__builtin_expect(!atomic_load_explicit(&g_kb_pending, memory_order_acquire), 1)) return;
    uint64_t targets[PS_STEAM_MAX_CBS];
    int ntargets = 0;
    uint8_t payload[8] = {0};

    ps_mutex_lock(&g_sync_lock);
    if (atomic_load_explicit(&g_kb_pending, memory_order_relaxed)) {
        atomic_store_explicit(&g_kb_pending, 0, memory_order_relaxed);
        payload[0] = g_kb_submitted ? 1u : 0u;
        uint32_t tlen = g_kb_submitted ? (uint32_t)strlen(g_kb_text) : 0u;
        memcpy(payload + 4, &tlen, 4);
        for (int i = 0; i < PS_STEAM_MAX_CBS; ++i) {
            if (g_steam_cbs[i].obj && g_steam_cbs[i].id == PS_STEAM_CB_GAMEPAD_TEXT) {
                targets[ntargets++] = g_steam_cbs[i].obj;
            }
        }
    }
    ps_mutex_unlock(&g_sync_lock);

    for (int i = 0; i < ntargets; ++i) {
        uint64_t obj = targets[i];
        uint64_t vtbl = rd64(obj);
        uint64_t run_fn = vtbl ? rd64(vtbl) : 0;
        if (!run_fn) continue;
        CPU nested = *c;
        uint64_t args[2] = { obj, (uint64_t)(uintptr_t)payload };
        PSRecompGuestCall(&nested, run_fn, 2, args);
    }
}
void I_steam_api64_dll_SteamAPI_RegisterCallResult(CPU *c) { (void)c; }
void I_steam_api64_dll_SteamAPI_UnregisterCallResult(CPU *c) { (void)c; }
void I_steam_api64_dll_SteamUser(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_USER]; }
void I_steam_api64_dll_SteamApps(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_APPS]; }
void I_steam_api64_dll_SteamUtils(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_UTILS]; }
void I_steam_api64_dll_SteamFriends(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_FRIENDS]; }
void I_steam_api64_dll_SteamUserStats(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_STATS]; }
void I_steam_api64_dll_SteamMatchmaking(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_MATCH]; }
void I_steam_api64_dll_SteamNetworking(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_NET]; }
void I_steam_api64_dll_SteamClient(CPU *c) { c->rax = (uint64_t)(uintptr_t)&g_steam_objs[ST_CLIENT]; }


void ps_recomp_steam_reset(void) {
    memset(g_steam_cbs, 0, sizeof g_steam_cbs);
    atomic_store_explicit(&g_kb_pending, 0, memory_order_release);
    g_kb_submitted = 0;
    g_kb_text[0] = '\0';
}
