#pragma once
#include "scholar.h"

// Private x64 register file, architectural flags and bounded guest stack.
// The caller supplies a fresh zeroed state. No guest address is a host pointer.
typedef struct { unsigned offset, size; } PSHeapBlock;
enum { PS_ENTRY_STACK=32768, PS_ENTRY_DATA=262144, PS_ENTRY_BUDGET=80000000 };
typedef struct {
    uint64_t regs[16], ip, flags;
    uint8_t stack[PS_ENTRY_STACK];
    uint8_t heap[PS_ENTRY_DATA], pages[PS_ENTRY_DATA];
    // Host-only monotonic/wall clock source, outside all guest address ranges.
    uint64_t (*sample)(unsigned wall);
    uint8_t permission[PS_ENTRY_DATA/4096];
    uint8_t command[128], wideCommand[256];
    uint64_t xmm[16][2];
    // Four independent read-only UTF-16 snapshots. Retire each address on free.
    uint8_t environment[4][256];
    unsigned envLength[4];
    // Single-thread startup bookkeeping, never addressable by the guest.
    uint64_t lockAddress[128], fls[16];
} PSGuestState;

enum {
    PS_ENTRY_IMPORT=2, PS_ENTRY_ARGUMENT, PS_ENTRY_LIMIT,
    PS_ENTRY_OPCODE, PS_ENTRY_READ, PS_ENTRY_WRITE, PS_ENTRY_FETCH,
    PS_ENTRY_DIVIDE, PS_ENTRY_LAYOUT, PS_ENTRY_LIBRARY, PS_ENTRY_EXPORT, PS_ENTRY_ABI,
    PS_ENTRY_PROTECT, PS_ENTRY_HEAP, PS_ENTRY_ALLOC, PS_ENTRY_SERVICE, PS_ENTRY_CONTEXT,
    PS_ENTRY_LOCK, PS_ENTRY_FIBER, PS_ENTRY_CLOCK,
    PS_ENTRY_LOCALE, PS_ENTRY_THREAD_INFO, PS_ENTRY_ENV_BLOCK,
    PS_ENTRY_REGISTRY, PS_ENTRY_DIAGNOSTIC,
    PS_ENTRY_TERMINATE, PS_ENTRY_RELAUNCH,
    PS_ENTRY_FACTORY, PS_ENTRY_WINDOW,
    PS_ENTRY_CANCELLED=80, PS_ENTRY_GAME_CLIENT=82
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

// Slim direct-launch Scholar workspace (~66 MiB; steamclient64.dll streams via clientFd).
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
#ifdef PS_AOT
    unsigned compiledEntry, reachedEntry;
#endif
    // First 4 KiB PE header of steamclient64.dll + streaming read callback for SteamStub's hash check.
    unsigned clientLength;
    int clientFd;
    PSImageRead readClient;
    uint8_t clientHeader[4096];
} PSLaunchImage;

typedef struct {
    PSEntryReport entry;
    unsigned ready, started, keys, reads, closed, pid, path, opened, alive, released;
    unsigned library, address, attached, exports, factory;
    unsigned files, bytes, filesClosed;
    unsigned pipeCalls, pipeReturns, pipeHandle;
    unsigned connectCalls, connectReturns, localUser, methodCalls, methodReturns, methodSlot, methodKind, interfaces;
    unsigned universe, appQueries, appID, userReleased, pipeReleased;
    unsigned userInterface, appsInterface, identityQueries, loginQueries, loggedOn, licenseQueries, subscribed;
    unsigned ticketInterface, ticketQueries, ticketReturned;
    unsigned loadGroup, loadCode;
    uint64_t instructions;
} PSLaunchResult;

int PSLaunchScholarDirect(PSLaunchImage *, PSLaunchResult *, const PSNativeSteamSession *);
