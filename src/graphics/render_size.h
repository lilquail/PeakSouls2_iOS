#pragma once
#include <stdint.h>

// Fractions apply to each dimension of the selected viewport in physical
// pixels. Keep exact odd sizes: Scholar pads its own intermediate targets.
enum { PS_FIT, PS_FILL, PS_WIDE };
enum { PS_720P, PS_HALF, PS_TWO_THIRDS, PS_THREE_QUARTERS, PS_NATIVE, PS_CUSTOM, PS_SCALE_COUNT };
typedef struct {
    uint32_t width, height;
    unsigned mode;
} PSRenderSize;

static inline uint32_t PSScalePixels(uint32_t pixels, unsigned num, unsigned den) {
    return (pixels * num + den / 2) / den;
}

static inline PSRenderSize PSNativeRenderSize(uint32_t a, uint32_t b, int landscape, unsigned mode) {
    uint32_t shorter = a < b ? a : b, longer = a < b ? b : a;
    if (!shorter || longer > 8192) return (PSRenderSize){1280,720,PS_FIT};
    if (!landscape || mode > PS_WIDE || (mode == PS_WIDE && longer * 9 <= shorter * 16))
        mode = PS_FIT;
    uint32_t w = landscape ? longer : shorter, h = landscape ? shorter : longer;
    if (mode != PS_WIDE) {
        if ((w * 9 > h * 16) == (mode == PS_FIT)) w = PSScalePixels(h, 16, 9);
        else h = PSScalePixels(w, 9, 16);
    }
    if (w < 800 || h < 450) {
        w = mode == PS_WIDE ? PSScalePixels(450, longer, shorter) : 800;
        h = 450;
    }
    return (PSRenderSize){w,h,mode};
}

// Smallest integer percentage that fits Scholar's 800 × 450 minimum.
static inline unsigned PSMinimumRenderPercent(PSRenderSize native) {
    if (native.width < 800 || native.height < 450) return 100;
    unsigned x = (800u * 100u - 50u + native.width - 1u) / native.width;
    unsigned y = (450u * 100u - 50u + native.height - 1u) / native.height;
    return x > y ? x : y;
}

static inline unsigned PSRenderPercent(PSRenderSize native, unsigned percent) {
    unsigned min = PSMinimumRenderPercent(native);
    return percent < min ? min : percent > 100 ? 100 : percent;
}

static inline PSRenderSize PSChooseRenderSize(PSRenderSize native, unsigned preset, unsigned percent) {
    if (preset == PS_720P || preset >= PS_SCALE_COUNT) {
        uint32_t w = native.mode == PS_WIDE ? PSScalePixels(720, native.width, native.height) : 1280;
        return (PSRenderSize){w, 720, native.mode};
    }
    const uint32_t num[] = {0, 1, 2, 3, 1, PSRenderPercent(native, percent)};
    static const uint32_t den[] = {1, 2, 3, 4, 1, 100};
    uint32_t w = PSScalePixels(native.width, num[preset], den[preset]);
    uint32_t h = PSScalePixels(native.height, num[preset], den[preset]);
    if (h < 450 || w < 800) {
        w = native.mode == PS_WIDE ? PSScalePixels(450, native.width, native.height) : 800;
        h = 450;
    }
    return (PSRenderSize){w, h, native.mode};
}

static inline int PSSameRenderSize(PSRenderSize a, PSRenderSize b) {
    return a.width == b.width && a.height == b.height;
}
