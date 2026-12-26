// Scholar analog stick radial deadzone hooks. Mirrors scholar_ui.h and
// scholar_camera.h: staged AOT specialization on code_0217.c, keeping the
// guest image untouched and stock axial behavior bit-identical when selected.
#ifndef PEAKSOULS_SCHOLAR_INPUT_H
#define PEAKSOULS_SCHOLAR_INPUT_H

#include <stdint.h>

enum {
    PS_DEADZONE_TIGHT   = 0, // 12% radial deadzone
    PS_DEADZONE_CLASSIC = 1, // 20% radial deadzone (default, DS1/DS3 feel)
    PS_DEADZONE_MOD     = 2, // 36% radial deadzone (Center Deadzone Mod)
    PS_DEADZONE_STOCK   = 3, // Vanilla DS2 axial deadzone
    PS_DEADZONE_COUNT   = 4,
};

static inline float PSStickDeadzoneRadius(unsigned mode) {
    switch (mode) {
        case PS_DEADZONE_TIGHT:   return 0.12f;
        case PS_DEADZONE_CLASSIC: return 0.20f;
        case PS_DEADZONE_MOD:     return 0.36f;
        default:                  return 0.0f;
    }
}

void PSRecompSetStickDeadzone(unsigned mode);
unsigned PSRecompGetStickDeadzone(void);

// Returns 1 if handled radially, 0 to fall through to the stock Scholar loop.
int PSRecompFilterRawAxes(int slot, uint64_t pad_va, uint64_t table_va, int32_t count);
int PSRecompFilterMappedAxes(int slot, uint64_t buf_va, uint64_t table_va, int32_t count);

#endif
