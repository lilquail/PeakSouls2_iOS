#pragma once
#include <stdint.h>

// Fractions apply to each dimension of the selected viewport in physical
// pixels. Keep exact odd sizes: Scholar pads its own intermediate targets.
enum { PS_FIT, PS_FILL, PS_WIDE };
enum { PS_720P, PS_HALF, PS_TWO_THIRDS, PS_THREE_QUARTERS, PS_NATIVE, PS_SCALE_COUNT };
typedef struct {
    uint32_t width, height;
    unsigned mode;
} PSRenderSize;

static inline uint32_t PSScalePixels(uint32_t pixels, unsigned num, unsigned den) {
    return (pixels * num + den / 2) / den;
}

static inline PSRenderSize PSChooseRenderSize(uint32_t a, uint32_t b, int landscape,
                                              unsigned mode, unsigned preset) {
    uint32_t shorter = a < b ? a : b, longer = a < b ? b : a;
    if (!shorter || longer > 8192) return (PSRenderSize){1280,720,PS_FIT};
    if (!landscape || mode > PS_WIDE || (mode == PS_WIDE && longer * 9 <= shorter * 16))
        mode = PS_FIT;
    if (preset >= PS_SCALE_COUNT) preset = PS_720P;
    uint32_t w = landscape ? longer : shorter, h = landscape ? shorter : longer;
    if (mode != PS_WIDE) {
        if ((w * 9 > h * 16) == (mode == PS_FIT)) w = PSScalePixels(h, 16, 9);
        else h = PSScalePixels(w, 9, 16);
    }
    if (preset == PS_720P) {
        w = mode == PS_WIDE ? PSScalePixels(720, longer, shorter) : 1280;
        h = 720;
    } else {
        static const uint32_t numerator[] = {0, 1, 2, 3, 1};
        static const uint32_t denominator[] = {1, 2, 3, 4, 1};
        w = PSScalePixels(w, numerator[preset], denominator[preset]);
        h = PSScalePixels(h, numerator[preset], denominator[preset]);
        // Lowest window mode shipped with Scholar. This also covers small
        // portrait viewports for which two presets may have the same size.
        if (h < 450 || w < 800) {
            w = mode == PS_WIDE ? PSScalePixels(450, longer, shorter) : 800;
            h = 450;
        }
    }
    return (PSRenderSize){w,h,mode};
}
