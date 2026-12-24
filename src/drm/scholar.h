#pragma once
#include "gamefiles.h"

enum { PS_IMAGE_BYTES=30892032, PS_IMAGE_SECTIONS=9, PS_IMAGE_HEADERS=1024 };
enum { PS_UI_SECTIONS=16, PS_UI_MAX_BYTES=256*1024*1024 };
typedef struct {
    uint32_t file, address, bytes, size, flags;
} PSImageRegion;
typedef struct {
    PSImageRegion region[PS_UI_SECTIONS];
    uint32_t reloc, iat, imports, tail, records;
    uint32_t count, imageBytes, headers, relocBytes, iatBytes, descriptors, entry;
    uint64_t base;
} PSImagePlan;

// Non-owning view of one private, mapped PE. Valid only while its plan and
// storage are alive. The selected Scholar image is never attached to a thread.
typedef struct PSImageMemory {
    const PSImagePlan *plan;
    uint8_t *data;
    uint64_t base;
    unsigned capacity;
} PSImageMemory;
enum { PS_IMAGE_READ, PS_IMAGE_WRITE };
uint8_t *PSImageAccess(const PSImageMemory *, uint64_t address, unsigned bytes, unsigned access);
typedef struct {
    uint32_t sections, fixed, imports, matched, windows, steam, audio, ordinals;
    // Interpreter bindings, separate from the ahead-of-time handler counts.
    uint32_t moduleSlot, ansiSlot, procSlot, librarySlot;
} PSImageResult;

// The shared path only accepts bounded PE32+ layouts with ordered sections.
// Slot addresses are RVAs. Handler IDs are 1-based indexes, never host pointers.
typedef struct { uint32_t slot, handler; } PSImageBinding;
typedef int (*PSImageRead)(int fd, uint64_t position, void *target, unsigned bytes);
int PSImageDescribe(PSImagePlan *, const uint8_t *, unsigned bytes, uint64_t fileSize);
int PSImageRebase(const PSImagePlan *, uint8_t *image, PSImageResult *, uint64_t guestBase);
int PSImageScan(const PSImagePlan *, const uint8_t *image, PSImageResult *, PSImageBinding *, unsigned capacity);
int PSGamePlan(PSImagePlan *, const uint8_t *header, unsigned bytes, uint64_t fileSize);
int PSGameMap(const PSImagePlan *, uint8_t *zeroed, unsigned capacity, PSImageResult *, int fd, PSImageRead);
int PSGameRelocate(const PSImagePlan *, uint8_t *image, PSImageResult *, PSGameLayout *);
int PSGameImports(const PSImagePlan *, const uint8_t *image, PSImageResult *);

// One zero-filled workspace per folder pass. Only the two FMOD views
// participate in the export probe. No DLL entry points are called.
enum { PS_GROUP_IMAGES=4, PS_GROUP_LOCAL=238, PS_GROUP_SYSTEM=640 };
typedef struct {
    unsigned mapped, fixed, imports, system, shared, layouts, bound, restored;
    unsigned steam, event, audio, viaEvent, file, step;
    unsigned crossings, locks, returns, reads, undone, instructions, call, stop;
} PSGroupStats;

unsigned PSGroupSize(void);
int PSGroupRead(void *workspace, unsigned index, int fd, uint64_t size, PSImageRead readAt);
