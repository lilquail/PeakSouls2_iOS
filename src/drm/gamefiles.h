#pragma once
#include <stdint.h>

// Read-only layout probe for the Windows Scholar 9527516 reference.
#define PS_SCHOLAR_APP_ID 335300
#define PS_SCHOLAR_DEPOT 335301
#define PS_SCHOLAR_MANIFEST 2962083928887153929ULL
#define PS_SCHOLAR_BYTES 19302833578ULL
#define PS_GAME_STRING_INNER(value) #value
#define PS_GAME_STRING(value) PS_GAME_STRING_INNER(value)
#define PS_SCHOLAR_APP_TEXT PS_GAME_STRING(PS_SCHOLAR_APP_ID)
#define PS_GAME_ARCHIVE_BYTES 13136248552ULL
enum { PS_GAME_PAGE=4096, PS_GAME_RELOCS=200672, PS_GAME_IAT=3392 };
typedef struct {
    uint32_t records, relocOffset, iatOffset, pointers, imports;
} PSGameLayout;
int PSGameHeader(PSGameLayout *, const uint8_t *, unsigned, uint64_t);
int PSGameTables(PSGameLayout *, const uint8_t *, unsigned, const uint8_t *, unsigned);
uint64_t PSGameOffset(unsigned index, uint64_t length);
int PSGameSample(unsigned index, const uint8_t *, unsigned);
