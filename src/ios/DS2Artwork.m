#import "DS2UIPrivate.h"

static CGColorSpaceRef ds2ColorSpace(void) {
    static CGColorSpaceRef space = 0;
    if (!space) space = CGColorSpaceCreateDeviceRGB();
    return space;
}

void PSDS2LinearGradient(CGContextRef c, CGPoint a, CGPoint b,
                         const CGFloat *rgba, const CGFloat *stops, unsigned count) {
    CGGradientRef g = CGGradientCreateWithColorComponents(ds2ColorSpace(), rgba, stops, count);
    if (g) {
        CGContextDrawLinearGradient(c, g, a, b, 0);
        CGGradientRelease(g);
    }
}

void PSDS2RadialGradient(CGContextRef c, CGPoint center, double radius,
                         const CGFloat *rgba, const CGFloat *stops, unsigned count) {
    CGGradientRef g = CGGradientCreateWithColorComponents(ds2ColorSpace(), rgba, stops, count);
    if (g) {
        CGContextDrawRadialGradient(c, g, center, 0.0, center, radius, 0);
        CGGradientRelease(g);
    }
}

static unsigned ds2VistaRand(unsigned *state) {
    *state = 1664525u * *state + 1013904223u;
    return *state >> 16;
}

void PSDrawDS2Vista(CGContextRef c, double w, double h) {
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
    PSDS2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){0, h}, base, baseStops, 4);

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
    PSDS2RadialGradient(c, (CGPoint){fogX, fogY}, unit * (wide ? 1.15 : 0.98), mainFog, fogStops, 4);

    unsigned seed = 201404;
    for (int i = 0; i < 9; ++i) {
        double px = w * (0.12 + 0.76 * (ds2VistaRand(&seed) / 65536.0));
        double py = h * (0.08 + 0.62 * (ds2VistaRand(&seed) / 65536.0));
        double rad = unit * (0.28 + 0.34 * (ds2VistaRand(&seed) / 65536.0));
        double a = 0.06 + (ds2VistaRand(&seed) % 10) * 0.011;
        const CGFloat puff[] = {
            0.34, 0.33, 0.27, a,
            0.20, 0.19, 0.16, a * 0.40,
            0.05, 0.05, 0.04, 0.0,
        };
        const CGFloat pStops[] = {0.0, 0.48, 1.0};
        PSDS2RadialGradient(c, (CGPoint){px, py}, rad, puff, pStops, 3);
    }

    // 3. Faint weathered Drangleic gothic vault arches in the distant mist.
    CGContextSetShouldAntialias(c, 1);
    double archCx = wide ? w * 0.28 : w * 0.50;
    double archBase = h * (wide ? 0.88 : 0.72);
    double archSpan = unit * (wide ? 0.52 : 0.44);
    for (int k = 0; k < 3; ++k) {
        double scale = 1.0 + k * 0.28;
        double span = archSpan * scale;
        double topY = fogY - unit * (0.04 + k * 0.07);
        ds2StrokeRGB(c, 0x9e9784, 0.075 - k * 0.018);
        CGContextSetLineWidth(c, 1.2 - k * 0.25);
        CGContextMoveToPoint(c, archCx - span, archBase);
        CGContextAddQuadCurveToPoint(c, archCx - span * 0.96, topY + span * 0.35, archCx, topY);
        CGContextAddQuadCurveToPoint(c, archCx + span * 0.96, topY + span * 0.35, archCx + span, archBase);
        CGContextStrokePath(c);
    }

    // 4. Subtle distant torchlight ember & delicate eclipse ring.
    double embX = wide ? w * 0.27 : w * 0.50;
    double embY = wide ? h * 0.44 : h * 0.32;
    const CGFloat ember[] = {
        0.86, 0.52, 0.22, 0.22,
        0.60, 0.32, 0.13, 0.10,
        0.24, 0.12, 0.06, 0.03,
        0.04, 0.03, 0.03, 0.0,
    };
    const CGFloat embStops[] = {0.0, 0.34, 0.68, 1.0};
    PSDS2RadialGradient(c, (CGPoint){embX, embY}, unit * 0.54, ember, embStops, 4);

    double ringR = unit * (wide ? 0.18 : 0.16);
    ds2StrokeRGB(c, 0xd9a15a, 0.20);
    CGContextSetLineWidth(c, 1.0);
    CGContextAddArc(c, embX, embY, ringR, 0, 6.2831853, 0);
    CGContextStrokePath(c);
    ds2StrokeRGB(c, 0x8f8a7c, 0.11);
    CGContextSetLineWidth(c, 0.75);
    CGContextAddArc(c, embX, embY, ringR * 1.38, 0, 6.2831853, 0);
    CGContextStrokePath(c);

    // 5. Fine drifting ash & ember motes.
    for (int i = 0; i < 68; ++i) {
        double px = w * ds2VistaRand(&seed) / 65536.0;
        double py = h * ds2VistaRand(&seed) / 65536.0;
        double dx = (px - embX) / (unit * 0.70);
        double dy = (py - embY) / (unit * 0.70);
        double d2 = dx * dx + dy * dy;
        double prox = d2 < 1.3 ? (1.3 - d2) / 1.3 : 0.0;
        double r = 0.45 + (ds2VistaRand(&seed) % 12) * 0.10;
        unsigned col = (i % 5 == 0) ? 0xf2c57c : (i % 3 == 0) ? 0xcf7c3c : 0xa39f90;
        double a = 0.06 + prox * 0.28 + (ds2VistaRand(&seed) % 16) * 0.007;
        ds2FillRGB(c, col, a);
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
    PSDS2LinearGradient(c, (CGPoint){0, lowY}, (CGPoint){0, h}, lowShadow, lowStops, 3);

    const CGFloat sideShade[] = {
        0.018, 0.018, 0.016, 0.62,
        0.018, 0.018, 0.016, 0.0,
        0.018, 0.018, 0.016, 0.68,
    };
    const CGFloat sideStops[] = {0.0, 0.5, 1.0};
    PSDS2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){w, 0}, sideShade, sideStops, 3);
}

void PSDS2Diamond(CGContextRef c, double cx, double cy, double r) {
    CGContextMoveToPoint(c, cx, cy - r);
    CGContextAddLineToPoint(c, cx + r, cy);
    CGContextAddLineToPoint(c, cx, cy + r);
    CGContextAddLineToPoint(c, cx - r, cy);
    CGContextClosePath(c);
}

// Trace DS2's signature notched-corner rectangle (seen on Status panels & HUD slots).
static void ds2NotchedPath(CGContextRef c, double x, double y, double w, double h, double n) {
    CGContextMoveToPoint(c, x + n, y);
    CGContextAddLineToPoint(c, x + w - n, y);
    CGContextAddLineToPoint(c, x + w - n, y + n);
    CGContextAddLineToPoint(c, x + w, y + n);
    CGContextAddLineToPoint(c, x + w, y + h - n);
    CGContextAddLineToPoint(c, x + w - n, y + h - n);
    CGContextAddLineToPoint(c, x + w - n, y + h);
    CGContextAddLineToPoint(c, x + n, y + h);
    CGContextAddLineToPoint(c, x + n, y + h - n);
    CGContextAddLineToPoint(c, x, y + h - n);
    CGContextAddLineToPoint(c, x, y + n);
    CGContextAddLineToPoint(c, x + n, y + n);
    CGContextClosePath(c);
}

// Trace DS2's octagonal hammered-iron medallion (top menu tabs & HUD crest).
void PSDS2OctagonPath(CGContextRef c, double x, double y, double w, double h, double cut) {
    CGContextMoveToPoint(c, x + cut, y);
    CGContextAddLineToPoint(c, x + w - cut, y);
    CGContextAddLineToPoint(c, x + w, y + cut);
    CGContextAddLineToPoint(c, x + w, y + h - cut);
    CGContextAddLineToPoint(c, x + w - cut, y + h);
    CGContextAddLineToPoint(c, x + cut, y + h);
    CGContextAddLineToPoint(c, x, y + h - cut);
    CGContextAddLineToPoint(c, x, y + cut);
    CGContextClosePath(c);
}

void PSDrawDS2TaperedRule(CGContextRef c, double x, double y, double w,
                          unsigned rgb, double alpha, BOOL diamond) {
    if (!c || w <= 2.0) return;
    PSDS2RGB k = ds2UnpackRGB(rgb);
    CGContextSaveGState(c);
    CGContextClipToRect(c, PSBox(x, y, w, 1.0));
    const CGFloat cols[] = {
        k.r, k.g, k.b, 0.0,
        k.r, k.g, k.b, alpha * 0.58,
        k.r, k.g, k.b, alpha,
        k.r, k.g, k.b, alpha * 0.58,
        k.r, k.g, k.b, 0.0,
    };
    const CGFloat stops[] = {0.0, 0.14, 0.5, 0.86, 1.0};
    PSDS2LinearGradient(c, (CGPoint){x, y}, (CGPoint){x + w, y}, cols, stops, 5);
    CGContextRestoreGState(c);
    if (diamond) {
        ds2FillRGB(c, rgb, alpha);
        PSDS2Diamond(c, x + w * 0.5, y + 0.5, 2.5);
        CGContextFillPath(c);
    }
}

void PSDrawDS2NotchedPanel(CGContextRef c, CGRect b, double fillAlpha,
                           double headerH, unsigned borderRGB, double borderAlpha, BOOL pressed) {
    double w = b.size.width, h = b.size.height;
    if (w < 10.0 || h < 10.0) return;
    double notch = (w < 64.0 || h < 54.0) ? 3.5 : 5.0;

    // 1. Smoked dark stone body clipped to the outer silhouette.
    CGContextSaveGState(c);
    CGContextClipToRect(c, PSBox(1.0, 1.0, w - 2.0, h - 2.0));
    const CGFloat topTone = pressed ? 0.13 : 0.088;
    const CGFloat botTone = pressed ? 0.085 : 0.056;
    const CGFloat bgCols[] = {
        topTone, topTone * 0.97, topTone * 0.92, fillAlpha,
        botTone, botTone * 0.97, botTone * 0.92, fillAlpha,
    };
    const CGFloat stops2[] = {0.0, 1.0};
    PSDS2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){0, h}, bgCols, stops2, 2);

    // Subtle dark edge shading for weathered parchment/stone depth.
    const CGFloat edgeShade[] = {0, 0, 0, 0.28, 0, 0, 0, 0.0, 0, 0, 0, 0.28};
    const CGFloat stops3[] = {0.0, 0.5, 1.0};
    PSDS2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){w, 0}, edgeShade, stops3, 3);

    // 2. Signature DS2 steel-blue menu header band (as in Player Status).
    if (headerH > 4.0 && headerH < h - 4.0) {
        CGContextSaveGState(c);
        CGContextClipToRect(c, PSBox(4.0, 4.0, w - 8.0, headerH - 4.0));
        const CGFloat steelV[] = {
            0.22, 0.31, 0.39, 0.58,
            0.15, 0.21, 0.27, 0.42,
            0.09, 0.12, 0.15, 0.28,
        };
        const CGFloat svStops[] = {0.0, 0.52, 1.0};
        PSDS2LinearGradient(c, (CGPoint){0, 4.0}, (CGPoint){0, headerH}, steelV, svStops, 3);
        const CGFloat steelH[] = {
            0.34, 0.48, 0.60, 0.28,
            0.22, 0.32, 0.42, 0.12,
            0.08, 0.10, 0.12, 0.0,
        };
        const CGFloat shStops[] = {0.0, 0.48, 1.0};
        PSDS2LinearGradient(c, (CGPoint){4.0, 0}, (CGPoint){w - 4.0, 0}, steelH, shStops, 3);
        CGContextRestoreGState(c);

        // Crisp hammered-silver rule sealing the bottom of the steel header band.
        ds2StrokeRGB(c, PS_COLOR_IRON_HI, 0.44);
        CGContextSetLineWidth(c, 0.75);
        CGContextMoveToPoint(c, 5.0, headerH + 0.5);
        CGContextAddLineToPoint(c, w - 5.0, headerH + 0.5);
        CGContextStrokePath(c);
        ds2StrokeRGB(c, 0x000000, 0.65);
        CGContextMoveToPoint(c, 5.0, headerH + 1.5);
        CGContextAddLineToPoint(c, w - 5.0, headerH + 1.5);
        CGContextStrokePath(c);
    }

    if (pressed) {
        PSDS2RGB k = ds2UnpackRGB(borderRGB);
        const CGFloat wash[] = {k.r, k.g, k.b, 0.22, k.r, k.g, k.b, 0.0};
        PSDS2RadialGradient(c, (CGPoint){w * 0.5, h * 0.5}, w * 0.65, wash, stops2, 2);
    }
    CGContextRestoreGState(c);

    // 3. Outer hammered-iron border with DS2's stepped notched corners.
    CGContextSetLineJoin(c, 0); // crisp miter
    ds2StrokeRGB(c, 0x000000, 0.85);
    CGContextSetLineWidth(c, 2.2);
    ds2NotchedPath(c, 1.0, 1.0, w - 2.0, h - 2.0, notch);
    CGContextStrokePath(c);

    ds2StrokeRGB(c, borderRGB, borderAlpha);
    CGContextSetLineWidth(c, 1.0);
    ds2NotchedPath(c, 1.0, 1.0, w - 2.0, h - 2.0, notch);
    CGContextStrokePath(c);

    // Inner recessed iron hairline.
    if (w >= 28.0 && h >= 28.0) {
        ds2StrokeRGB(c, borderRGB, borderAlpha * 0.36);
        CGContextSetLineWidth(c, 0.75);
        CGContextStrokeRect(c, PSBox(4.0, 4.0, w - 8.0, h - 8.0));
    }

    // Tiny burnished silver rivets at each stepped corner.
    ds2FillRGB(c, PS_COLOR_IRON_HI, borderAlpha * 0.80);
    double r = 1.15;
    CGContextFillRect(c, PSBox(notch - r, notch - r, 2 * r, 2 * r));
    CGContextFillRect(c, PSBox(w - notch - r, notch - r, 2 * r, 2 * r));
    CGContextFillRect(c, PSBox(notch - r, h - notch - r, 2 * r, 2 * r));
    CGContextFillRect(c, PSBox(w - notch - r, h - notch - r, 2 * r, 2 * r));
}

void PSDrawDS2Glyph(CGContextRef c, PSDS2IconKind kind, CGRect r, unsigned rgb, double alpha) {
    if (!c || kind == PSDS2IconNone) return;
    double cx = r.origin.x + r.size.width * 0.5;
    double cy = r.origin.y + r.size.height * 0.5;
    double s = (r.size.width < r.size.height ? r.size.width : r.size.height) * 0.5;
    if (s <= 1.0) return;

    CGContextSaveGState(c);
    CGContextSetShouldAntialias(c, 1);
    CGContextSetLineCap(c, 1);
    CGContextSetLineJoin(c, 1);
    ds2StrokeRGB(c, rgb, alpha);
    ds2FillRGB(c, rgb, alpha);
    double lw = s * 0.145;
    if (lw < 1.25) lw = 1.25;
    CGContextSetLineWidth(c, lw);

    switch (kind) {
    case PSDS2IconNone:
        break;
    case PSDS2IconBonfire: {
        ds2FillRGB(c, rgb, alpha * 0.26);
        CGContextMoveToPoint(c, cx, cy - s * 0.88);
        CGContextAddQuadCurveToPoint(c, cx + s * 0.70, cy - s * 0.04, cx + s * 0.46, cy + s * 0.62);
        CGContextAddLineToPoint(c, cx - s * 0.46, cy + s * 0.62);
        CGContextAddQuadCurveToPoint(c, cx - s * 0.70, cy - s * 0.04, cx, cy - s * 0.88);
        CGContextFillPath(c);
        ds2StrokeRGB(c, rgb, alpha);
        CGContextSetLineWidth(c, lw * 1.12);
        CGContextMoveToPoint(c, cx + s * 0.15, cy - s * 0.84);
        CGContextAddQuadCurveToPoint(c, cx - s * 0.12, cy - s * 0.18, cx + s * 0.08, cy + s * 0.18);
        CGContextAddLineToPoint(c, cx - s * 0.08, cy + s * 0.62);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.24, cy - s * 0.44);
        CGContextAddLineToPoint(c, cx + s * 0.42, cy - s * 0.34);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.60, cy + s * 0.74);
        CGContextAddLineToPoint(c, cx + s * 0.60, cy + s * 0.74);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconPlay: {
        CGContextMoveToPoint(c, cx - s * 0.48, cy - s * 0.62);
        CGContextAddLineToPoint(c, cx + s * 0.68, cy);
        CGContextAddLineToPoint(c, cx - s * 0.48, cy + s * 0.62);
        CGContextAddLineToPoint(c, cx - s * 0.24, cy);
        CGContextClosePath(c);
        CGContextFillPath(c);
        break;
    }
    case PSDS2IconGear: {
        // Matches DS2's engraved gear tab icon (8-tooth iron cog with inner ring).
        double rIn = s * 0.32, rMid = s * 0.62, rOut = s * 0.88;
        CGContextAddArc(c, cx, cy, rIn, 0, 6.2831853, 0);
        CGContextStrokePath(c);
        CGContextAddArc(c, cx, cy, rMid, 0, 6.2831853, 0);
        CGContextStrokePath(c);
        for (int i = 0; i < 8; ++i) {
            double ang = i * 0.78539816;
            double ca = __builtin_cos(ang), sa = __builtin_sin(ang);
            CGContextMoveToPoint(c, cx + ca * rMid, cy + sa * rMid);
            CGContextAddLineToPoint(c, cx + ca * rOut, cy + sa * rOut);
            CGContextStrokePath(c);
        }
        break;
    }
    case PSDS2IconDiagnostics: {
        // Engraved crest shield with status pulse line.
        CGContextMoveToPoint(c, cx, cy - s * 0.84);
        CGContextAddLineToPoint(c, cx + s * 0.66, cy - s * 0.54);
        CGContextAddLineToPoint(c, cx + s * 0.56, cy + s * 0.22);
        CGContextAddLineToPoint(c, cx, cy + s * 0.86);
        CGContextAddLineToPoint(c, cx - s * 0.56, cy + s * 0.22);
        CGContextAddLineToPoint(c, cx - s * 0.66, cy - s * 0.54);
        CGContextClosePath(c);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.38, cy + s * 0.02);
        CGContextAddLineToPoint(c, cx - s * 0.14, cy + s * 0.02);
        CGContextAddLineToPoint(c, cx - s * 0.03, cy - s * 0.30);
        CGContextAddLineToPoint(c, cx + s * 0.10, cy + s * 0.26);
        CGContextAddLineToPoint(c, cx + s * 0.21, cy + s * 0.02);
        CGContextAddLineToPoint(c, cx + s * 0.38, cy + s * 0.02);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconBack: {
        CGContextMoveToPoint(c, cx + s * 0.28, cy - s * 0.60);
        CGContextAddLineToPoint(c, cx - s * 0.38, cy);
        CGContextAddLineToPoint(c, cx + s * 0.28, cy + s * 0.60);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconCheck: {
        ds2StrokeRGB(c, rgb, alpha * 0.55);
        PSDS2Diamond(c, cx, cy, s * 0.84);
        CGContextStrokePath(c);
        ds2StrokeRGB(c, rgb, alpha);
        CGContextMoveToPoint(c, cx - s * 0.36, cy + s * 0.02);
        CGContextAddLineToPoint(c, cx - s * 0.08, cy + s * 0.32);
        CGContextAddLineToPoint(c, cx + s * 0.40, cy - s * 0.26);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconWarning: {
        PSDS2Diamond(c, cx, cy, s * 0.84);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx, cy - s * 0.36);
        CGContextAddLineToPoint(c, cx, cy + s * 0.12);
        CGContextStrokePath(c);
        CGContextFillEllipseInRect(c, PSBox(cx - lw * 0.65, cy + s * 0.28, lw * 1.3, lw * 1.3));
        break;
    }
    case PSDS2IconFolder: {
        CGContextMoveToPoint(c, cx - s * 0.74, cy - s * 0.46);
        CGContextAddLineToPoint(c, cx - s * 0.16, cy - s * 0.46);
        CGContextAddLineToPoint(c, cx + s * 0.04, cy - s * 0.24);
        CGContextAddLineToPoint(c, cx + s * 0.74, cy - s * 0.24);
        CGContextAddLineToPoint(c, cx + s * 0.74, cy + s * 0.56);
        CGContextAddLineToPoint(c, cx - s * 0.74, cy + s * 0.56);
        CGContextClosePath(c);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconSteam: {
        CGContextAddArc(c, cx + s * 0.24, cy - s * 0.22, s * 0.38, 0, 6.2831853, 0);
        CGContextStrokePath(c);
        CGContextAddArc(c, cx - s * 0.34, cy + s * 0.34, s * 0.24, 0, 6.2831853, 0);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.14, cy + s * 0.16);
        CGContextAddLineToPoint(c, cx + s * 0.14, cy - s * 0.12);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconKey: {
        CGContextAddArc(c, cx - s * 0.34, cy - s * 0.16, s * 0.34, 0, 6.2831853, 0);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.06, cy + s * 0.06);
        CGContextAddLineToPoint(c, cx + s * 0.66, cy + s * 0.62);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx + s * 0.32, cy + s * 0.36);
        CGContextAddLineToPoint(c, cx + s * 0.16, cy + s * 0.56);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx + s * 0.52, cy + s * 0.50);
        CGContextAddLineToPoint(c, cx + s * 0.36, cy + s * 0.70);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconDownload: {
        CGContextMoveToPoint(c, cx, cy - s * 0.72);
        CGContextAddLineToPoint(c, cx, cy + s * 0.36);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.38, cy - s * 0.02);
        CGContextAddLineToPoint(c, cx, cy + s * 0.40);
        CGContextAddLineToPoint(c, cx + s * 0.38, cy - s * 0.02);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.64, cy + s * 0.68);
        CGContextAddLineToPoint(c, cx + s * 0.64, cy + s * 0.68);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconPause: {
        CGContextFillRect(c, PSBox(cx - s * 0.42, cy - s * 0.54, s * 0.26, s * 1.08));
        CGContextFillRect(c, PSBox(cx + s * 0.16, cy - s * 0.54, s * 0.26, s * 1.08));
        break;
    }
    case PSDS2IconCancel: {
        CGContextMoveToPoint(c, cx - s * 0.50, cy - s * 0.50);
        CGContextAddLineToPoint(c, cx + s * 0.50, cy + s * 0.50);
        CGContextMoveToPoint(c, cx + s * 0.50, cy - s * 0.50);
        CGContextAddLineToPoint(c, cx - s * 0.50, cy + s * 0.50);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconCopy: {
        CGContextStrokeRect(c, PSBox(cx - s * 0.54, cy - s * 0.62, s * 0.80, s * 0.96));
        CGContextStrokeRect(c, PSBox(cx - s * 0.24, cy - s * 0.32, s * 0.80, s * 0.96));
        break;
    }
    case PSDS2IconShare: {
        CGContextMoveToPoint(c, cx, cy + s * 0.24);
        CGContextAddLineToPoint(c, cx, cy - s * 0.68);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.34, cy - s * 0.34);
        CGContextAddLineToPoint(c, cx, cy - s * 0.70);
        CGContextAddLineToPoint(c, cx + s * 0.34, cy - s * 0.34);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.60, cy + s * 0.12);
        CGContextAddLineToPoint(c, cx - s * 0.60, cy + s * 0.66);
        CGContextAddLineToPoint(c, cx + s * 0.60, cy + s * 0.66);
        CGContextAddLineToPoint(c, cx + s * 0.60, cy + s * 0.12);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconRefresh: {
        CGContextAddArc(c, cx, cy, s * 0.60, -1.2, 4.1, 0);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx + s * 0.12, cy - s * 0.76);
        CGContextAddLineToPoint(c, cx + s * 0.54, cy - s * 0.54);
        CGContextAddLineToPoint(c, cx + s * 0.20, cy - s * 0.22);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconTrash: {
        CGContextMoveToPoint(c, cx - s * 0.64, cy - s * 0.44);
        CGContextAddLineToPoint(c, cx + s * 0.64, cy - s * 0.44);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.26, cy - s * 0.44);
        CGContextAddLineToPoint(c, cx - s * 0.22, cy - s * 0.70);
        CGContextAddLineToPoint(c, cx + s * 0.22, cy - s * 0.70);
        CGContextAddLineToPoint(c, cx + s * 0.26, cy - s * 0.44);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - s * 0.46, cy - s * 0.44);
        CGContextAddLineToPoint(c, cx - s * 0.36, cy + s * 0.66);
        CGContextAddLineToPoint(c, cx + s * 0.36, cy + s * 0.66);
        CGContextAddLineToPoint(c, cx + s * 0.46, cy - s * 0.44);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconScroll: {
        CGContextStrokeRect(c, PSBox(cx - s * 0.52, cy - s * 0.70, s * 1.04, s * 1.40));
        CGContextMoveToPoint(c, cx - s * 0.26, cy - s * 0.30);
        CGContextAddLineToPoint(c, cx + s * 0.26, cy - s * 0.30);
        CGContextMoveToPoint(c, cx - s * 0.26, cy + s * 0.02);
        CGContextAddLineToPoint(c, cx + s * 0.26, cy + s * 0.02);
        CGContextMoveToPoint(c, cx - s * 0.26, cy + s * 0.34);
        CGContextAddLineToPoint(c, cx + s * 0.14, cy + s * 0.34);
        CGContextStrokePath(c);
        break;
    }
    }
    CGContextRestoreGState(c);
}

@implementation PSDS2GlyphView {
    PSDS2IconKind _kind;
    unsigned _colorRGB;
    double _glyphAlpha;
}
+ (instancetype)glyph:(PSDS2IconKind)kind color:(unsigned)rgb {
    PSDS2GlyphView *v = [PSDS2GlyphView new];
    ds2InitCanvas(v, 0);
    v->_kind = kind;
    v->_colorRGB = rgb;
    v->_glyphAlpha = 1.0;
    return v;
}
- (PSDS2IconKind)kind { return _kind; }
- (void)setKind:(PSDS2IconKind)kind { _kind = kind; [self setNeedsDisplay]; }
- (unsigned)colorRGB { return _colorRGB; }
- (void)setColorRGB:(unsigned)rgb { _colorRGB = rgb; [self setNeedsDisplay]; }
- (double)glyphAlpha { return _glyphAlpha; }
- (void)setGlyphAlpha:(double)a { _glyphAlpha = a; [self setNeedsDisplay]; }
- (void)drawRect:(CGRect)area {
    (void)area;
    PSDrawDS2Glyph(UIGraphicsGetCurrentContext(), _kind, self.bounds, _colorRGB, _glyphAlpha);
}
@end

@implementation PSDS2Rule {
    unsigned _colorRGB;
    double _ruleAlpha;
    BOOL _showDiamond;
}
+ (instancetype)ruleWithColor:(unsigned)rgb alpha:(double)alpha diamond:(BOOL)diamond {
    PSDS2Rule *v = [PSDS2Rule new];
    ds2InitCanvas(v, 0);
    v->_colorRGB = rgb;
    v->_ruleAlpha = alpha;
    v->_showDiamond = diamond;
    return v;
}
- (void)drawRect:(CGRect)area {
    (void)area;
    double mid = self.bounds.size.height * 0.5 - 0.5;
    PSDrawDS2TaperedRule(UIGraphicsGetCurrentContext(), 0.0, mid,
                         self.bounds.size.width, _colorRGB, _ruleAlpha, _showDiamond);
}
@end

@implementation PSDS2TitleLine {
    BOOL _centered;
}
- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) ds2InitCanvas(self, 0);
    return self;
}
- (BOOL)centered { return _centered; }
- (void)setCentered:(BOOL)c { _centered = c; [self setNeedsDisplay]; }
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (!c || w < 40.0 || h < 12.0) return;
    double cy = h * 0.5;
    double focusX = _centered ? w * 0.46 : w * 0.34;

    // Warm SotFS copper-ember aura behind "DARK SOULS II".
    const CGFloat aura[] = {
        0.86, 0.50, 0.24, 0.26,
        0.72, 0.38, 0.16, 0.10,
        0.40, 0.20, 0.08, 0.0,
    };
    const CGFloat stops[] = {0.0, 0.45, 1.0};
    CGContextSaveGState(c);
    CGContextScaleCTM(c, 1.0, 0.34);
    PSDS2RadialGradient(c, (CGPoint){_centered ? w * 0.5 : w * 0.42, cy / 0.34}, w * 0.48, aura, stops, 3);
    CGContextRestoreGState(c);

    // Signature razor-thin luminous silver line slicing through the logo midline.
    PSDrawDS2TaperedRule(c, 0.0, cy - 0.5, w, 0xf2ede0, 0.72, 0);

    // Faint delicate eclipse circle along the hairline (as between DARK and SOULS in SotFS logo).
    CGContextSetShouldAntialias(c, 1);
    ds2StrokeRGB(c, 0xf0e7d6, 0.36);
    CGContextSetLineWidth(c, 0.85);
    double r = h * 0.28;
    if (r > 13.0) r = 13.0;
    CGContextAddArc(c, focusX, cy, r, 0, 6.2831853, 0);
    CGContextStrokePath(c);
}
@end
