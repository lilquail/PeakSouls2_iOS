// Portable static-recompilation runtime for Dark Souls II: Scholar of the First Sin.
// Compiles cleanly on both Windows x64 (local bring-up & testing) and iOS ARM64.
#ifndef PEAKSOULS_RECOMP_RT_H
#define PEAKSOULS_RECOMP_RT_H

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include "cpu.h"
#include "tables.h"
#include "recomp_perf.h"
#ifdef __APPLE__
#include "../graphics/cpu_timing.h"
#endif
#include "../drm/steam_session.h"

#ifdef __cplusplus
extern "C" {
#endif

// Synthetic guest address range for native host callbacks / IAT pointers.
#define PS_RECOMP_HOSTFN_BASE 0x700000000000ULL
#define PS_RECOMP_MAX_HOSTFN  8192

#ifdef _WIN32
#define PS_JMP_BUF jmp_buf
#define PS_SETJMP(jb) setjmp(jb)
#define PS_LONGJMP(jb, v) longjmp((jb), (v))
#else
#define PS_JMP_BUF sigjmp_buf
#define PS_SETJMP(jb) sigsetjmp((jb), 1)
#define PS_LONGJMP(jb, v) siglongjmp((jb), (v))
#endif

#define PS_RET_CACHE_SIZE 1024u

typedef struct PSRecompThreadState {
    uint8_t    teb[0x2000];
    uint8_t    peb[0x1000];
    uint64_t   ret_ok_cache[PS_RET_CACHE_SIZE];
    uint32_t   tid;
    uint32_t   last_error, wsa_error;
    char       ipv4[16];
    uint64_t   tls[1024];
    uint64_t   fls[256];
    jmp_buf    dummy_jb;
    PS_JMP_BUF exit_jb;
    int        has_exit_jb;
    uint32_t   exit_code;
    void      *held_cs[32];
    uint64_t   held_cs_va[32];
    uint32_t   held_cs_count;
    void      *wait_cond;
    int32_t    desired_prio;
    int32_t    applied_prio;
    uint16_t   yield_streak;
    uint8_t    qos_promoted;
#ifdef __APPLE__
    PSGuestCPU cpu_usage;
#endif
} PSRecompThreadState;

static inline PSRecompThreadState *PSRecompThread(const CPU *c) {
    return (PSRecompThreadState *)c->thread;
}

// Initialize fast dispatch table, host function registry, and Win32 subsystem.
void PSRecompInit(const char *game_dir, const PSNativeSteamSession *steam);

// Map DarkSoulsII.exe at its preferred base (0x140000000), load sections, and
// patch all .idata + .rdata IAT slots with synthetic host function pointers.
// Returns 1 on success, 0 on failure.
int PSRecompLoadImage(const char *exe_path);

// Register a native C handler and return its synthetic guest function pointer.
uint64_t PSRecompHostFn(gfn fn, const char *name);

// Allocate a guest CPU + 8 MiB guest stack + TEB (gsbase).
CPU *PSRecompCreateCPU(size_t stack_bytes);
void PSRecompDestroyCPU(CPU *c);
CPU *PSRecompCurrentCPU(void);
void PSRecompClearCurrentCPU(void);

// Call a guest function with Win64 integer/pointer arguments in registers and on the stack.
uint64_t PSRecompGuestCall(CPU *c, uint64_t addr, int nargs, const uint64_t *args);

// Hook for unknown indirect call targets (e.g. COM vtable thunks). Return 1 if handled.
extern int (*PSRecompUnknownCall)(CPU *c, uint64_t target);

// Active game directory & Steam session (read by Win32/Steam import handlers).
const char *PSRecompGameDir(void);
int PSRecompSetSaveRoot(const char *root);
int PSRecompSetStorageRoots(const char *saves,const char *work);
const PSNativeSteamSession *PSRecompSteam(void);

// Logging helper (prints to stderr).
void PSRecompLog(const char *fmt, ...);

uint32_t PSRecompHostCpuCount(void);
uint64_t PSRecompMonotonicNs(void);
uint64_t PSRecompQpcFreq(void);
uint64_t PSRecompQpcNow(void);

void PSRecompGetPerfStats(PSRecompPerfStats *out);
void PSRecompWin32PerfStats(PSRecompPerfStats *out);
void PSRecompFmodPerfStats(uint64_t *ns, uint64_t *calls);
void PSRecompFmodReport(char *out, unsigned capacity);
void PSRecompWaitReport(char *out, unsigned capacity);
#ifdef __APPLE__
int PSRecompReserveImage(void);
#endif

// Native software keyboard bridge for SteamUtils GamepadTextInput (callback 714).
typedef void (*PSRecompKeyboardFn)(const char *desc, const char *existing,
                                   uint32_t max_chars, int is_password);
void PSRecompSetKeyboardHandler(PSRecompKeyboardFn fn);
void PSRecompSubmitKeyboard(int submitted, const char *utf8_text);

typedef struct PSRecompGamepadState {
    uint8_t  connected;
    uint8_t  left_trigger;
    uint8_t  right_trigger;
    uint8_t  _pad;
    uint16_t buttons;      // Standard XINPUT_GAMEPAD_* bitmask
    int16_t  thumb_lx;
    int16_t  thumb_ly;
    int16_t  thumb_rx;
    int16_t  thumb_ry;
} PSRecompGamepadState;

// Win32 / Steam / D3D11 runtime init called by PSRecompInit.
void PSRecompWin32Init(void);
int PSRecompInstallDisplay(void);
void PSRecompSetD3D11Runtime(void *ps_d3d11_runtime);
int PSRecompStopWorkers(unsigned timeout_ms);
int PSRecompActiveWorkers(void);
void PSRecompReleaseHeldCS(PSRecompThreadState *ts);
void PSRecompThreadCleanup(PSRecompThreadState *ts);
void PSRecompWin32Reset(void);
void PSRecompFmodReset(void);
void PSRecompResetImage(void);
void PSRecompSetGamepad(const PSRecompGamepadState *state);

#ifdef __cplusplus
}
#endif

#endif
