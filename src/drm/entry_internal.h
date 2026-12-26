#pragma once
#include "entry.h"
#include "winmodule.h"
#include "steam_wire.h"

typedef uint64_t U64;
enum { AX=0, CX=1, DX=2, SP=4, CF=1, PF=4, AF=16, ZF=64, SF=128, OF=2048 };
#define STACK_BASE (0x70010000ULL-PS_ENTRY_STACK)
#define TEB_BASE 0x71000000ULL
#define PEB_BASE 0x71010000ULL
#define HEAP_BASE 0x72000000ULL
#define IMPORT_BASE 0x600000000000ULL
#define INITIAL_SP (STACK_BASE+PS_ENTRY_STACK-136)

enum { GAME_CLIENT, GAME_UTILS, GAME_USER, GAME_APPS, GAME_TICKET, GAME_INTERFACES };
#define DIRECT_CLIENT_BASE 0x7d0f0000ULL
#define DIRECT_FACTORY     (DIRECT_CLIENT_BASE+0x1000ULL)
#define DIRECT_OBJ_BASE    (DIRECT_CLIENT_BASE+0x2000ULL)
#define DIRECT_VTBL_BASE   (DIRECT_CLIENT_BASE+0x3000ULL)
#define DIRECT_THUNK_BASE  (DIRECT_CLIENT_BASE+0x4000ULL)
typedef struct PeerRuntime {
    const PSNativeSteamSession *direct;
    U64 clockEpoch;
    U64 client, method, objects[GAME_INTERFACES];
    uint8_t activeValues[5][96];
    unsigned started, exports, factory, localUser;
} PeerRuntime;

typedef struct {
    const PSImagePlan *plan;
    const uint8_t *image;
    PSGuestState *cpu;
    PSEntryReport *out;
    U64 base, wide, ansi, lookup, library;
    U64 area;
    unsigned steps, reserved, locks, slots, blocks, envCopies, manifestRequests, steamMessages;
    unsigned heapNext, lastError, mxcsr, x87, callocUsed;
    unsigned refs[PS_MODULE_COUNT], heapSize;
    const PSImageResult *imports;
    PSLaunchImage *game;
    PeerRuntime *peer;
    PSLaunchResult *launch;
    U64 activeKey, steamProcess, clientFile;
    unsigned filePosition;
    unsigned fastGen;
} Machine;

typedef struct {
    const uint8_t *code;
    unsigned length, pos, rex;
} Decoder;

typedef struct {
    int reg;
    unsigned relative;
    U64 address;
} Operand;

static inline U64 mask(unsigned n) {
    return UINT64_MAX >> (64-8*n);
}

static inline U64 extend(U64 x,unsigned n) {
    U64 sign=1ULL<<(8*n-1);
    return (x^sign)-sign;
}

static inline U64 little(const uint8_t *p,unsigned n) {
    if (n==4) return ps_le32(p);
    if (n==8) return ps_le64(p);
    if (n==1) return p[0];
    if (n==2) return ps_le16(p);
    U64 v=0;
    for (unsigned i=0;i<n;++i) v|=(U64)p[i]<<(8*i);
    return v;
}

static inline int range(U64 at,U64 base,unsigned size,unsigned n) {
    return at>=base && n<=size && at-base<=size-n;
}

static inline int stop(Machine *m,unsigned why) {
    m->out->stop=why;
    return 0;
}

// Permissions are guest metadata only. The underlying allocation is always
// ordinary data. A whole operand must be accessible before a write begins.
enum { NO_ACCESS=1, READ_ONLY=2, READ_WRITE=4, EXEC_READ=32 };
enum { GUEST_PID=4, GAME_PID=8, GUEST_TID=1 };
#define PROCESS_HEAP 0x60000000ULL
#define PROCESS_DATA (PROCESS_HEAP+4096)
#define CMD_A 0x73010000ULL
#define CMD_W 0x73011000ULL
#define ENV_BASE 0x73020000ULL

// Shared memory / interpreter / Win32-emulation hooks across x64_interp.c and steamstub.c.
int ps_pages_allow(Machine *m, U64 at, unsigned n, unsigned access);
unsigned ps_block_index(Machine *m, U64 at);
uint8_t *ps_writable(Machine *m, U64 at, unsigned n);
int ps_module_range(Machine *m, U64 at, unsigned n);
int ps_readable(Machine *m, U64 at, unsigned n);
int ps_load(Machine *m, U64 at, unsigned n, U64 *value);
int ps_store(Machine *m, U64 at, unsigned n, U64 value);
int ps_x64_fast_run(Machine *m, unsigned maxSteps);
int ps_x64_step(Machine *m);

enum { CALL_NONE, CALL_MODULE, CALL_FACTORY, CALL_PIPE, CALL_CLIENT };

static inline unsigned ps_call_kind(Machine *m, U64 target) {
    if (m->peer->method && target == m->peer->method) return CALL_PIPE;
    if (m->peer->exports && target == DIRECT_FACTORY) return CALL_FACTORY;
    if (m->launch->pipeHandle && range(target, DIRECT_CLIENT_BASE, 0x10000, 1)) return CALL_CLIENT;
    if (ps_module_range(m, target, 1) >= 0) return CALL_MODULE;
    return CALL_NONE;
}

unsigned ps_library_id(const char *name);
int ps_module_call(Machine *m, U64 target, U64 next, int tail);
void ps_guest_command(PSGuestState *cpu);
