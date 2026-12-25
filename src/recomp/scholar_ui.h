// Scholar FE layout. The game applies these flags to the whole layer,
// including its child transforms, text and clipping rectangles.
#ifndef PEAKSOULS_SCHOLAR_UI_H
#define PEAKSOULS_SCHOLAR_UI_H
#include <stdint.h>

enum {
    PS_UI_LEFT = 1, PS_UI_RIGHT = 2, PS_UI_CENTER = 4, PS_UI_ABSOLUTE = 8,
    PS_UI_TOP = 16, PS_UI_BOTTOM = 32,
    // These are mutually exclusive in the stock horizontal selector.
    // Carry a stretch request through the layer and consume it at layout.
    PS_UI_BLEED = PS_UI_CENTER | PS_UI_ABSOLUTE
};

static inline int PSUIWide(uint32_t w, uint32_t h) {
    // Fit/Fill first rounds one native axis, then a custom percentage
    // rounds both axes. Bound all three half-pixel errors in 9w - 16h.
    return h && w * 9u > h * 16u + (16u + 9u + 16u) / 2u;
}

typedef struct {
    uint32_t centered, left, right, bleed;
} PSUILayoutStats;
extern uint8_t g_ps_ui_wide;
extern uint32_t g_ps_ui_stats[4];
PSUILayoutStats PSRecompUILayoutStats(void);
uint32_t PSRecompUIPlacement(uint32_t flags, uint64_t caller);

// Return PCs identify the layer constructors in this exact translation.
// Layout research: https://github.com/FartmanAndBurps/UltrawideFixes
// (Dark Souls II SotFS, MIT, copyright 2026 FartmanAndBurps).
// The guest image stays untouched. Only the recompiled local argument changes.
static inline uint32_t PSUILayerFlags(uint64_t caller, uint32_t flags) {
    switch (caller) {
        case 0x1405089fcULL: return PS_UI_LEFT | PS_UI_TOP;
        case 0x1405080a2ULL: return PS_UI_RIGHT | PS_UI_BOTTOM;
        // Only full-screen effects stretch. The title layer also owns the
        // logo, prompt and artwork, so it follows ordinary menu centering.
        case 0x140052e9fULL:
        case 0x140508607ULL: return PS_UI_BLEED;
        case 0x1400a4284ULL: return PS_UI_CENTER;
        default: return flags;
    }
}

static inline uint32_t PSUIResolveFlags(uint32_t flags) {
    // Default horizontal scaling expands the 1280-unit canvas. Ask the
    // original layout code to fit and center it instead. Keep the vertical
    // rule, explicit edges, and pixel-space coordinates intact.
    switch (flags & 15u) {
        case 0: return flags | PS_UI_CENTER;
        case PS_UI_BLEED: return flags & ~15u;
        default: return flags;
    }
}

static inline uint32_t PSUIResolveInline(uint32_t flags) {
    if (!__builtin_expect(g_ps_ui_wide, 0)) return flags;
    uint32_t layout = PSUIResolveFlags(flags);
    switch (layout & 15u) {
        case PS_UI_CENTER: ++g_ps_ui_stats[0]; break;
        case PS_UI_LEFT:   ++g_ps_ui_stats[1]; break;
        case PS_UI_RIGHT:  ++g_ps_ui_stats[2]; break;
        case 0:            ++g_ps_ui_stats[3]; break;
    }
    return layout;
}
#endif
