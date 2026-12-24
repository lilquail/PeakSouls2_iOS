#pragma once

// Atmospheric Dark Souls II: Scholar of the First Sin mist & ash backdrop.
// Captures the muted olive-ash fog, deep pitch-black shadows, faint distant
// torchlight ember, and drifting ash particles without external textures.
static void vistaFill(CGContextRef c, unsigned rgb, double alpha) {
    CGContextSetRGBFillColor(c, ((rgb >> 16) & 255) / 255.0,
                             ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

static void vistaStroke(CGContextRef c, unsigned rgb, double alpha) {
    CGContextSetRGBStrokeColor(c, ((rgb >> 16) & 255) / 255.0,
                               ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

static void vistaLinear(CGContextRef c, CGPoint a, CGPoint b,
                        const CGFloat *rgba, const CGFloat *positions, unsigned count) {
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGGradientRef gradient = CGGradientCreateWithColorComponents(space, rgba, positions, count);
    if (gradient) {
        CGContextDrawLinearGradient(c, gradient, a, b, 0);
        CGGradientRelease(gradient);
    }
    CGColorSpaceRelease(space);
}

static void vistaRadial(CGContextRef c, CGPoint center, double r0, double r1,
                        const CGFloat *rgba, const CGFloat *positions, unsigned count) {
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGGradientRef gradient = CGGradientCreateWithColorComponents(space, rgba, positions, count);
    if (gradient) {
        CGContextDrawRadialGradient(c, gradient, center, r0, center, r1, 0);
        CGGradientRelease(gradient);
    }
    CGColorSpaceRelease(space);
}

static unsigned vistaRand(unsigned *state) {
    *state = 1664525u * *state + 1013904223u;
    return *state >> 16;
}

static void drawVista(CGContextRef c, double w, double h) {
    int wide = w > h;
    double unit = wide ? h : w;

    // 1. Deep SotFS obsidian-charcoal base fading into dark fog.
    const CGFloat base[] = {
        0.105, 0.102, 0.088, 1.0,
        0.070, 0.068, 0.059, 1.0,
        0.042, 0.040, 0.036, 1.0,
        0.025, 0.024, 0.022, 1.0,
    };
    const CGFloat baseStops[] = {0.0, 0.34, 0.72, 1.0};
    vistaLinear(c, (CGPoint){0, 0}, (CGPoint){0, h}, base, baseStops, 4);

    // 2. Layered Scholar of the First Sin muted olive-gray / warm-ash fog plumes.
    double fogX = wide ? w * 0.30 : w * 0.46;
    double fogY = wide ? h * 0.38 : h * 0.29;
    const CGFloat mainFog[] = {
        0.37, 0.36, 0.30, 0.52,
        0.24, 0.23, 0.19, 0.32,
        0.11, 0.10, 0.09, 0.10,
        0.03, 0.03, 0.03, 0.0,
    };
    const CGFloat fogStops[] = {0.0, 0.34, 0.68, 1.0};
    vistaRadial(c, (CGPoint){fogX, fogY}, 0.0, unit * (wide ? 1.15 : 0.98), mainFog, fogStops, 4);

    // Secondary drifting smoke wisps for painterly SotFS cover atmosphere.
    unsigned seed = 201404;
    for (int i = 0; i < 9; ++i) {
        double px = w * (0.12 + 0.76 * (vistaRand(&seed) / 65536.0));
        double py = h * (0.08 + 0.62 * (vistaRand(&seed) / 65536.0));
        double rad = unit * (0.28 + 0.34 * (vistaRand(&seed) / 65536.0));
        double a = 0.06 + (vistaRand(&seed) % 10) * 0.011;
        const CGFloat puff[] = {
            0.34, 0.33, 0.27, a,
            0.20, 0.19, 0.16, a * 0.40,
            0.05, 0.05, 0.04, 0.0,
        };
        const CGFloat pStops[] = {0.0, 0.48, 1.0};
        vistaRadial(c, (CGPoint){px, py}, 0.0, rad, puff, pStops, 3);
    }

    // 3. Faint weathered Drangleic architectural / gothic vault arches in the distant mist.
    CGContextSetShouldAntialias(c, 1);
    double archCx = wide ? w * 0.28 : w * 0.50;
    double archBase = h * (wide ? 0.88 : 0.72);
    double archSpan = unit * (wide ? 0.52 : 0.44);
    for (int k = 0; k < 3; ++k) {
        double scale = 1.0 + k * 0.28;
        double span = archSpan * scale;
        double topY = fogY - unit * (0.04 + k * 0.07);
        vistaStroke(c, 0x9e9784, 0.075 - k * 0.018);
        CGContextSetLineWidth(c, 1.2 - k * 0.25);
        // Pointed gothic stone arch silhouette
        CGContextMoveToPoint(c, archCx - span, archBase);
        CGContextAddQuadCurveToPoint(c, archCx - span * 0.96, topY + span * 0.35, archCx, topY);
        CGContextAddQuadCurveToPoint(c, archCx + span * 0.96, topY + span * 0.35, archCx + span, archBase);
        CGContextStrokePath(c);
    }

    // 4. Subtle distant torchlight / ember warmth peeking through the ash fog.
    double embX = wide ? w * 0.27 : w * 0.50;
    double embY = wide ? h * 0.44 : h * 0.32;
    const CGFloat ember[] = {
        0.86, 0.52, 0.22, 0.22,
        0.60, 0.32, 0.13, 0.10,
        0.24, 0.12, 0.06, 0.03,
        0.04, 0.03, 0.03, 0.0,
    };
    const CGFloat embStops[] = {0.0, 0.34, 0.68, 1.0};
    vistaRadial(c, (CGPoint){embX, embY}, 0.0, unit * 0.54, ember, embStops, 4);

    // Subtle delicate eclipse ring quietly nestled in the fog.
    double ringR = unit * (wide ? 0.18 : 0.16);
    vistaStroke(c, 0xd9a15a, 0.20);
    CGContextSetLineWidth(c, 1.0);
    CGContextAddArc(c, embX, embY, ringR, 0, 6.2831853, 0);
    CGContextStrokePath(c);
    vistaStroke(c, 0x8f8a7c, 0.11);
    CGContextSetLineWidth(c, 0.75);
    CGContextAddArc(c, embX, embY, ringR * 1.38, 0, 6.2831853, 0);
    CGContextStrokePath(c);

    // 5. Fine drifting ash & ember motes.
    for (int i = 0; i < 68; ++i) {
        double px = w * vistaRand(&seed) / 65536.0;
        double py = h * vistaRand(&seed) / 65536.0;
        double dx = (px - embX) / (unit * 0.70);
        double dy = (py - embY) / (unit * 0.70);
        double d2 = dx * dx + dy * dy;
        double prox = d2 < 1.3 ? (1.3 - d2) / 1.3 : 0.0;
        double r = 0.45 + (vistaRand(&seed) % 12) * 0.10;
        unsigned col = (i % 5 == 0) ? 0xf2c57c : (i % 3 == 0) ? 0xcf7c3c : 0xa39f90;
        double a = 0.06 + prox * 0.28 + (vistaRand(&seed) % 16) * 0.007;
        vistaFill(c, col, a);
        CGContextFillEllipseInRect(c, (CGRect){{px - r, py - r}, {2.0 * r, 2.0 * r}});
    }

    // 6. Deep pitch-black vignette framing the edges & grounding the bottom menu plate.
    const CGFloat lowShadow[] = {
        0.025, 0.025, 0.023, 0.0,
        0.025, 0.025, 0.023, 0.70,
        0.018, 0.018, 0.017, 0.96,
    };
    const CGFloat lowStops[] = {0.0, 0.50, 1.0};
    double lowY = h * (wide ? 0.54 : 0.46);
    vistaLinear(c, (CGPoint){0, lowY}, (CGPoint){0, h}, lowShadow, lowStops, 3);

    // Heavy left/right dark vignette like the SotFS cover art.
    const CGFloat sideShade[] = {
        0.018, 0.018, 0.016, 0.62,
        0.018, 0.018, 0.016, 0.0,
        0.018, 0.018, 0.016, 0.68,
    };
    const CGFloat sideStops[] = {0.0, 0.5, 1.0};
    vistaLinear(c, (CGPoint){0, 0}, (CGPoint){w, 0}, sideShade, sideStops, 3);
}
