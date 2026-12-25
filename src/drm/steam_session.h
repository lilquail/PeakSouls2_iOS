#pragma once
#include <stdint.h>

// Canonical Steam session identity and private-memory wipe helper shared across
// the DRM launcher, iOS login layer, and AOT recompilation runtime.
#define PS_SCHOLAR_APP_ID 335300
#define PS_SCHOLAR_APP_TEXT "335300"

typedef struct PSNativeSteamSession {
    uint64_t steamId;
    uint32_t appId;
    uint32_t ticketLength;
    uint8_t  ticket[1024];
} PSNativeSteamSession;

static inline void PSClearPrivate(void *memory, unsigned bytes) {
    volatile uint8_t *p = (volatile uint8_t *)memory;
    while (bytes--) *p++ = 0;
}
