#pragma once
#include "scholar.h"

// Private x64 register file, architectural flags and bounded guest stack.
// The caller supplies a fresh zeroed state. No guest address is a host pointer.
typedef struct { unsigned offset, size; } PSHeapBlock;
enum { PS_ENTRY_STACK=32768, PS_ENTRY_DATA=262144, PS_ENTRY_BUDGET=80000000 };
enum { PS_CLOCK_SAMPLES=256 };
typedef struct {
    uint64_t value[PS_CLOCK_SAMPLES];
    uint8_t kind[PS_CLOCK_SAMPLES];
    unsigned count, next, replay;
    uint64_t pausedNS;
} PSClockTrace;
typedef struct {
    uint64_t regs[16], ip, flags;
    uint8_t stack[PS_ENTRY_STACK];
    uint8_t heap[PS_ENTRY_DATA], pages[PS_ENTRY_DATA];
    uint8_t debuggerAttached; // Windows guest debug session state
    // Host-only inputs, outside all guest address ranges. The device takes
    // live samples. CPU comparisons supply the same pair to both emulators.
    uint64_t fileTime, counter;
    uint64_t (*sample)(unsigned wall);
    uint8_t permission[PS_ENTRY_DATA/4096];
    uint8_t processHeap[16384];
    uint8_t command[128], wideCommand[256];
    uint64_t xmm[16][2];
    // Four independent read-only UTF-16 snapshots. Retire each address on free.
    uint8_t environment[4][256];
    unsigned envLength[4];
    // Single-thread startup bookkeeping, never addressable by the guest.
    uint64_t lockAddress[128], fls[16], cleanup[16];
    PSHeapBlock blocks[16];
    PSClockTrace *clockTrace;
    uint8_t randomBytes[512];
    uint8_t apiEnvironment[256];
    unsigned apiEnvLength;
} PSGuestState;

enum {
    PS_ENTRY_IMPORT=2, PS_ENTRY_ARGUMENT, PS_ENTRY_LIMIT,
    PS_ENTRY_OPCODE, PS_ENTRY_READ, PS_ENTRY_WRITE, PS_ENTRY_FETCH,
    PS_ENTRY_DIVIDE, PS_ENTRY_LAYOUT, PS_ENTRY_LIBRARY, PS_ENTRY_EXPORT, PS_ENTRY_ABI,
    PS_ENTRY_PROTECT, PS_ENTRY_HEAP, PS_ENTRY_ALLOC, PS_ENTRY_SERVICE, PS_ENTRY_CONTEXT,
    PS_ENTRY_COMMAND, PS_ENTRY_LOCK, PS_ENTRY_FIBER, PS_ENTRY_CLOCK,
    PS_ENTRY_ENVIRONMENT, PS_ENTRY_LOCALE, PS_ENTRY_THREAD_INFO, PS_ENTRY_ENV_BLOCK,
    PS_ENTRY_STEAM_KEY, PS_ENTRY_REGISTRY, PS_ENTRY_DIRECTORY, PS_ENTRY_DIAGNOSTIC,
    PS_ENTRY_MANIFEST, PS_ENTRY_TERMINATE, PS_ENTRY_RELAUNCH, PS_ENTRY_POINTER, PS_ENTRY_ONCE,
    PS_ENTRY_GDI, PS_ENTRY_FACTORY, PS_ENTRY_WINSOCK, PS_ENTRY_API, PS_ENTRY_CREATE_KEY,
    PS_ENTRY_WINDOW, PS_ENTRY_TIMER, PS_ENTRY_PROVIDER, PS_ENTRY_CANCELLED=80,
    PS_ENTRY_GAME_PIPE=81, PS_ENTRY_GAME_CLIENT=82
};
typedef struct {
    unsigned steps, calls, stackUsed, stop;
    unsigned firstStep, moduleCalls, lookups, foundAnsi;
    unsigned loads, crtLookups, heapBytes, reserved, committed, commits, probes;
    unsigned threadReads, processReads, protectBytes, protection, opcode;
    unsigned changes, decommits, pageSteps, clocks, cpuIds, locks, enters, leaves;
    unsigned slots, sets, gets, blocks, processBytes, standard, apiCalls, extended;
    unsigned commandA, commandW, fileNames, cpInfo, decode, encode, types, cases, lists, converted;
    unsigned envCopies, envEntries, envBytes, envFrees, heapFrees, heapFreedBytes, crtFrees, threadHandles;
    unsigned threadUnsupported, ticks, utf8Calls, utf16Units, steamKey;
    unsigned steamModuleMiss, steamModuleStep, idleRejected, steamMessages, utf8Bytes, directoryUnits;
    unsigned directoryLength, manifestRequests;
    unsigned installKeyMiss, relaunchStep, relaunchError, exitCode;
} PSEntryReport;

static inline void PSClearPrivate(void *memory, unsigned bytes) {
    volatile uint8_t *p = (volatile uint8_t *)memory;
    while (bytes--) *p++ = 0;
}

// Start only from the PE header after the relocation/import checks.
// Model an absent Steam client and stop before the guest's self-termination.
int PSGameStart(const PSImagePlan *, const uint8_t *, const PSImageResult *,
                PSGuestState *, PSEntryReport *, unsigned budget);

int PSCheckGroup(void *workspace, const PSImagePlan *, uint8_t *exe, PSGroupStats *, PSGuestState *);
typedef struct {
    uint64_t create, debug, globals, globalsSlot, lockSlot, get[2], set[2];
} PSFmodTargets;
int PSCheckFmod(const PSImageMemory images[2], const PSFmodTargets *, PSGuestState *, PSGroupStats *);

typedef struct { unsigned steps, calls, running, stop; } PSPresence;
typedef struct { uint32_t key, process; } PSPresenceSlots;
int PSGroupPresence(void *workspace, PSGuestState *, PSPresence *);
int PSCheckPresence(const PSImageMemory *, unsigned entry, const PSPresenceSlots *, PSGuestState *, PSPresence *);

// Slim direct-launch Scholar workspace (~67 MiB vs ~180 MiB previously).
typedef struct {
    uint32_t tag;
    uint8_t kind, sub, dst, src;
    uint8_t base, idx, scale_w, len;
    int32_t disp;
} PSFastOp;

typedef struct {
    int (*progress)(void *, uint64_t);
    void *observer;
    PSImagePlan plan;
    PSImageResult image;
    PSGuestState cpu;
    PSHeapBlock blocks[512];
    uint8_t heap[36*1024*1024];
    uint8_t bytes[PS_IMAGE_BYTES];
    uint8_t imgProt[PS_IMAGE_BYTES/4096];
    PSFastOp fastCache[4096];
    // Original on-disk steamclient64.dll bytes for SteamStub's read-only hash check.
#ifdef PS_AOT
    unsigned compiledEntry, reachedEntry;
#endif
    unsigned clientLength;
    uint8_t clientFile[32*1024*1024];
} PSLaunchImage;

typedef struct {
    PSEntryReport entry;
    unsigned ready, started, keys, reads, closed, pid, path, opened, alive, released;
    unsigned library, address, attached, exports, factory;
    unsigned files, bytes, filesClosed;
    unsigned pipeCalls, pipeReturns, pipeHandle;
    unsigned connectCalls, connectReturns, localUser, methodCalls, methodReturns, methodSlot, methodKind, interfaces;
    unsigned universe, appQueries, appID, userReleased, pipeReleased;
    unsigned appEnvReads;
    unsigned userInterface, appsInterface, identityQueries, loginQueries, loggedOn, licenseQueries, subscribed;
    unsigned ticketInterface, ticketQueries, ticketReturned;
    unsigned loadGroup, loadCode;
    uint64_t instructions;
} PSLaunchResult;

typedef struct {
    uint64_t steamId;
    uint32_t appId;
    uint32_t ticketLength;
    uint8_t ticket[1024];
} PSNativeSteamSession;

int PSLaunchScholarDirect(PSLaunchImage *, PSLaunchResult *, const PSNativeSteamSession *);
