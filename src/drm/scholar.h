#pragma once
#include "gamefiles.h"

enum { PS_IMAGE_BYTES=30892032, PS_IMAGE_SECTIONS=9, PS_IMAGE_HEADERS=1024 };
typedef struct {
    uint32_t file, address, bytes, size, flags;
} PSImageRegion;
typedef struct {
    PSImageRegion region[PS_IMAGE_SECTIONS];
    uint32_t reloc, iat, imports, tail, records;
    uint32_t count, imageBytes, headers, relocBytes, iatBytes, descriptors, entry;
    uint64_t base;
} PSImagePlan;

typedef struct {
    uint32_t sections, fixed, imports;
    uint32_t moduleSlot, ansiSlot, procSlot, librarySlot;
} PSImageResult;

typedef int (*PSImageRead)(int fd, uint64_t position, void *target, unsigned bytes);
int PSGamePlan(PSImagePlan *, const uint8_t *header, unsigned bytes, uint64_t fileSize);
int PSGameMap(const PSImagePlan *, uint8_t *zeroed, unsigned capacity, PSImageResult *, int fd, PSImageRead);
int PSGameRelocate(const PSImagePlan *, uint8_t *image, PSImageResult *);
int PSGameImports(const PSImagePlan *, const uint8_t *image, PSImageResult *);
