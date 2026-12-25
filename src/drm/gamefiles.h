#pragma once
#include "steam_session.h"

// Read-only layout constants & BDT archive sample check for Scholar build 9527516.
#define PS_SCHOLAR_DEPOT 335301
#define PS_SCHOLAR_MANIFEST 2962083928887153929ULL
#define PS_SCHOLAR_BYTES 19302833578ULL
#define PS_GAME_ARCHIVE_BYTES 13136248552ULL
enum { PS_GAME_PAGE=4096, PS_GAME_RELOCS=200672, PS_GAME_IAT=3392, PS_CLIENT_MAX_BYTES=64*1024*1024 };
uint64_t PSGameOffset(unsigned index, uint64_t length);
int PSGameSample(unsigned index, const uint8_t *, unsigned);
