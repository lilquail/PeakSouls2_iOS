#import "DS2UI.h"

static void ds2FillRGB(CGContextRef c, unsigned rgb, double alpha) {
    CGContextSetRGBFillColor(c, ((rgb >> 16) & 255) / 255.0,
                             ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

static void ds2StrokeRGB(CGContextRef c, unsigned rgb, double alpha) {
    CGContextSetRGBStrokeColor(c, ((rgb >> 16) & 255) / 255.0,
                               ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

static CGColorSpaceRef ds2ColorSpace(void) {
    static CGColorSpaceRef space = 0;
    if (!space) space = CGColorSpaceCreateDeviceRGB();
    return space;
}

static void ds2LinearGradient(CGContextRef c, CGPoint a, CGPoint b,
                              const CGFloat *rgba, const CGFloat *stops, unsigned count) {
    CGGradientRef g = CGGradientCreateWithColorComponents(ds2ColorSpace(), rgba, stops, count);
    if (g) {
        CGContextDrawLinearGradient(c, g, a, b, 0);
        CGGradientRelease(g);
    }
}

static void ds2RadialGradient(CGContextRef c, CGPoint center, double radius,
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
    ds2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){0, h}, base, baseStops, 4);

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
    ds2RadialGradient(c, (CGPoint){fogX, fogY}, unit * (wide ? 1.15 : 0.98), mainFog, fogStops, 4);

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
        ds2RadialGradient(c, (CGPoint){px, py}, rad, puff, pStops, 3);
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
    ds2RadialGradient(c, (CGPoint){embX, embY}, unit * 0.54, ember, embStops, 4);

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
    ds2LinearGradient(c, (CGPoint){0, lowY}, (CGPoint){0, h}, lowShadow, lowStops, 3);

    const CGFloat sideShade[] = {
        0.018, 0.018, 0.016, 0.62,
        0.018, 0.018, 0.016, 0.0,
        0.018, 0.018, 0.016, 0.68,
    };
    const CGFloat sideStops[] = {0.0, 0.5, 1.0};
    ds2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){w, 0}, sideShade, sideStops, 3);
}

UILabel *PSDS2MakeLabel(UIView *parent, UIFont *font, unsigned rgb) {
    UILabel *v = [UILabel new];
    v.font = font;
    v.textColor = PSInk(rgb);
    v.adjustsFontSizeToFitWidth = 1;
    v.minimumScaleFactor = 0.72;
    PSApplyTextShadow(v, 0.92);
    if (parent) [parent addSubview:v];
    return v;
}

static void ds2Diamond(CGContextRef c, double cx, double cy, double r) {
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
static void ds2OctagonPath(CGContextRef c, double x, double y, double w, double h, double cut) {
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
    double r = ((rgb >> 16) & 255) / 255.0;
    double g = ((rgb >> 8) & 255) / 255.0;
    double b = (rgb & 255) / 255.0;
    CGContextSaveGState(c);
    CGContextClipToRect(c, PSBox(x, y, w, 1.0));
    const CGFloat cols[] = {
        r, g, b, 0.0,
        r, g, b, alpha * 0.58,
        r, g, b, alpha,
        r, g, b, alpha * 0.58,
        r, g, b, 0.0,
    };
    const CGFloat stops[] = {0.0, 0.14, 0.5, 0.86, 1.0};
    ds2LinearGradient(c, (CGPoint){x, y}, (CGPoint){x + w, y}, cols, stops, 5);
    CGContextRestoreGState(c);
    if (diamond) {
        ds2FillRGB(c, rgb, alpha);
        ds2Diamond(c, x + w * 0.5, y + 0.5, 2.5);
        CGContextFillPath(c);
    }
}

static void ds2DrawNotchedPanel(CGContextRef c, CGRect b, double fillAlpha,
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
    ds2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){0, h}, bgCols, stops2, 2);

    // Subtle dark edge shading for weathered parchment/stone depth.
    const CGFloat edgeShade[] = {0, 0, 0, 0.28, 0, 0, 0, 0.0, 0, 0, 0, 0.28};
    const CGFloat stops3[] = {0.0, 0.5, 1.0};
    ds2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){w, 0}, edgeShade, stops3, 3);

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
        ds2LinearGradient(c, (CGPoint){0, 4.0}, (CGPoint){0, headerH}, steelV, svStops, 3);
        const CGFloat steelH[] = {
            0.34, 0.48, 0.60, 0.28,
            0.22, 0.32, 0.42, 0.12,
            0.08, 0.10, 0.12, 0.0,
        };
        const CGFloat shStops[] = {0.0, 0.48, 1.0};
        ds2LinearGradient(c, (CGPoint){4.0, 0}, (CGPoint){w - 4.0, 0}, steelH, shStops, 3);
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
        double br = ((borderRGB >> 16) & 255) / 255.0;
        double bg = ((borderRGB >> 8) & 255) / 255.0;
        double bb = (borderRGB & 255) / 255.0;
        const CGFloat wash[] = {br, bg, bb, 0.22, br, bg, bb, 0.0};
        ds2RadialGradient(c, (CGPoint){w * 0.5, h * 0.5}, w * 0.65, wash, stops2, 2);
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
        ds2Diamond(c, cx, cy, s * 0.84);
        CGContextStrokePath(c);
        ds2StrokeRGB(c, rgb, alpha);
        CGContextMoveToPoint(c, cx - s * 0.36, cy + s * 0.02);
        CGContextAddLineToPoint(c, cx - s * 0.08, cy + s * 0.32);
        CGContextAddLineToPoint(c, cx + s * 0.40, cy - s * 0.26);
        CGContextStrokePath(c);
        break;
    }
    case PSDS2IconWarning: {
        ds2Diamond(c, cx, cy, s * 0.84);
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

void PSStyleDS2NavigationBar(UINavigationController *nav) {
    if (!nav) return;
    UINavigationBar *bar = nav.navigationBar;
    if (!bar) return;
    UINavigationBarAppearance *app = [UINavigationBarAppearance new];
    [app configureWithOpaqueBackground];
    app.backgroundColor = PSInk(0x13161a); // subtle DS2 steel-slate header tone
    app.shadowColor = PSInkAlpha(PS_COLOR_IRON, 0.62);
    id keys[3] = {NSFontAttributeName, NSForegroundColorAttributeName, NSKernAttributeName};
    id vals[3] = {PSFontTitle(16.5), PSInk(PS_COLOR_BRIGHT), [NSNumber numberWithDouble:1.8]};
    app.titleTextAttributes = [NSDictionary dictionaryWithObjects:vals forKeys:keys count:3];
    bar.standardAppearance = app;
    bar.scrollEdgeAppearance = app;
    bar.compactAppearance = app;
    bar.tintColor = PSInk(PS_COLOR_GOLD);
}

@implementation PSDS2GlyphView {
    PSDS2IconKind _kind;
    unsigned _colorRGB;
    double _glyphAlpha;
}
+ (instancetype)glyph:(PSDS2IconKind)kind color:(unsigned)rgb {
    PSDS2GlyphView *v = [PSDS2GlyphView new];
    v.opaque = 0;
    v.backgroundColor = [UIColor clearColor];
    v.userInteractionEnabled = 0;
    v.contentMode = 3;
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
    v.opaque = 0;
    v.backgroundColor = [UIColor clearColor];
    v.userInteractionEnabled = 0;
    v.contentMode = 3;
    v->_colorRGB = rgb;
    v->_ruleAlpha = alpha;
    v->_showDiamond = diamond;
    return v;
}
- (unsigned)colorRGB { return _colorRGB; }
- (void)setColorRGB:(unsigned)rgb { _colorRGB = rgb; [self setNeedsDisplay]; }
- (double)ruleAlpha { return _ruleAlpha; }
- (void)setRuleAlpha:(double)a { _ruleAlpha = a; [self setNeedsDisplay]; }
- (BOOL)showDiamond { return _showDiamond; }
- (void)setShowDiamond:(BOOL)d { _showDiamond = d; [self setNeedsDisplay]; }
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
    if (self) {
        self.opaque = 0;
        self.backgroundColor = [UIColor clearColor];
        self.userInteractionEnabled = 0;
        self.contentMode = 3;
    }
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
    ds2RadialGradient(c, (CGPoint){_centered ? w * 0.5 : w * 0.42, cy / 0.34}, w * 0.48, aura, stops, 3);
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

@implementation PSDS2Panel {
    double _fillAlpha;
    double _headerHeight;
}
+ (instancetype)panelWithFillAlpha:(double)alpha headerHeight:(double)headerHeight {
    PSDS2Panel *v = [PSDS2Panel new];
    v.opaque = 0;
    v.backgroundColor = [UIColor clearColor];
    v.contentMode = 3;
    v->_fillAlpha = alpha;
    v->_headerHeight = headerHeight;
    return v;
}
- (double)fillAlpha { return _fillAlpha; }
- (void)setFillAlpha:(double)a { _fillAlpha = a; [self setNeedsDisplay]; }
- (double)headerHeight { return _headerHeight; }
- (void)setHeaderHeight:(double)h { _headerHeight = h; [self setNeedsDisplay]; }
- (void)drawRect:(CGRect)area {
    (void)area;
    ds2DrawNotchedPanel(UIGraphicsGetCurrentContext(), self.bounds, _fillAlpha,
                        _headerHeight, PS_COLOR_IRON, 0.78, 0);
}
@end

@implementation PSDS2Button {
    PSDS2ButtonStyle _style;
    PSDS2IconKind _icon;
    unsigned _accentRGB, _titleRGB;
    NSString *_title;
    double _titleSize;
    UILabel *_label;
    PSDS2GlyphView *_glyph;
}
+ (instancetype)buttonWithStyle:(PSDS2ButtonStyle)style title:(NSString *)title
                           icon:(PSDS2IconKind)icon target:(id)target action:(SEL)action {
    PSDS2Button *b = [PSDS2Button new];
    b.opaque = 0;
    b.backgroundColor = [UIColor clearColor];
    b.contentMode = 3;
    b->_style = style;
    b->_icon = icon;
    b->_accentRGB = style == PSDS2ButtonPrimary ? PS_COLOR_CRIMSON : PS_COLOR_IRON;
    b->_titleRGB = style == PSDS2ButtonPrimary ? PS_COLOR_BRIGHT : PS_COLOR_BRIGHT;
    b->_titleSize = style == PSDS2ButtonPrimary ? 16.0 : 15.5;
    b->_label = [UILabel new];
    b->_label.userInteractionEnabled = 0;
    b->_label.textAlignment = NSTextAlignmentCenter;
    b->_label.adjustsFontSizeToFitWidth = 1;
    b->_label.minimumScaleFactor = 0.76;
    PSApplyTextShadow(b->_label, 0.92);
    [b addSubview:b->_label];
    b->_glyph = [PSDS2GlyphView glyph:icon color:b->_titleRGB];
    [b addSubview:b->_glyph];
    [b setTitle:title icon:icon style:style accentRGB:b->_accentRGB titleRGB:b->_titleRGB];
    if (target && action) [b addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
    return b;
}
- (PSDS2ButtonStyle)style { return _style; }
- (void)setStyle:(PSDS2ButtonStyle)s { _style = s; [self syncText]; [self setNeedsLayout]; [self setNeedsDisplay]; }
- (PSDS2IconKind)icon { return _icon; }
- (void)setIcon:(PSDS2IconKind)i { _icon = i; _glyph.kind = i; [self setNeedsLayout]; [self setNeedsDisplay]; }
- (unsigned)accentRGB { return _accentRGB; }
- (void)setAccentRGB:(unsigned)c { _accentRGB = c; [self setNeedsDisplay]; }
- (unsigned)titleRGB { return _titleRGB; }
- (void)setTitleRGB:(unsigned)c { _titleRGB = c; [self syncText]; [self setNeedsDisplay]; }
- (NSString *)title { return _title; }
- (void)setTitle:(NSString *)t { _title = [t copy]; [self syncText]; [self setNeedsLayout]; }
- (double)titleSize { return _titleSize; }
- (void)setTitleSize:(double)sz { _titleSize = sz; [self syncText]; }
- (void)setTitle:(NSString *)title icon:(PSDS2IconKind)icon style:(PSDS2ButtonStyle)style
       accentRGB:(unsigned)accent titleRGB:(unsigned)inkRGB {
    _style = style;
    _icon = icon;
    _accentRGB = accent;
    _titleRGB = inkRGB;
    _title = [title copy];
    _glyph.kind = icon;
    _glyph.colorRGB = inkRGB;
    [self syncText];
    [self setNeedsLayout];
    [self setNeedsDisplay];
}
- (void)syncText {
    BOOL hasTitle = _title.length > 0 && _style != PSDS2ButtonIcon;
    _label.hidden = !hasTitle;
    _glyph.hidden = _icon == PSDS2IconNone;
    _glyph.colorRGB = self.enabled ? _titleRGB : PS_COLOR_QUIET;
    _glyph.glyphAlpha = self.enabled ? 1.0 : 0.45;
    if (!hasTitle) return;
    UIFont *font = _style == PSDS2ButtonPrimary ? PSFontTitle(_titleSize) : PSFontBodyBold(_titleSize);
    double kern = _style == PSDS2ButtonPrimary ? 2.4 : 0.4;
    PSSetTrackedText(_label, _title, font, self.enabled ? _titleRGB : PS_COLOR_QUIET, kern);
    _label.alpha = self.enabled ? 1.0 : 0.55;
}
- (void)setEnabled:(BOOL)enabled {
    [super setEnabled:enabled];
    [self syncText];
    [self setNeedsDisplay];
}
- (void)setHighlighted:(BOOL)highlighted {
    [super setHighlighted:highlighted];
    [self setNeedsDisplay];
}
- (BOOL)beginTrackingWithTouch:(UITouch *)touch withEvent:(id)event {
    (void)touch; (void)event;
    [self setNeedsDisplay];
    return 1;
}
- (void)endTrackingWithTouch:(UITouch *)touch withEvent:(id)event {
    (void)event;
    if (touch && PSPointInRect([touch locationInView:self], self.bounds))
        PSHapticImpact(_style == PSDS2ButtonPrimary ? PSImpactMedium : PSImpactLight);
    [self setNeedsDisplay];
}
- (void)cancelTrackingWithEvent:(id)event {
    (void)event;
    [self setNeedsDisplay];
}
- (void)layoutSubviews {
    [super layoutSubviews];
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (w <= 0 || h <= 0) return;
    if (_style == PSDS2ButtonIcon || !_title.length) {
        double g = (w < h ? w : h) * 0.46;
        if (g > 21.0) g = 21.0;
        _glyph.frame = PSBox((w - g) * 0.5, (h - g) * 0.5, g, g);
        return;
    }
    if (_icon != PSDS2IconNone) {
        double g = _style == PSDS2ButtonPrimary ? 15.0 : 16.5;
        double pad = _style == PSDS2ButtonPrimary ? 20.0 : 14.0;
        _glyph.frame = PSBox(pad, (h - g) * 0.5, g, g);
        double left = pad + g + 8.0;
        if (_style == PSDS2ButtonPrimary) {
            _label.textAlignment = NSTextAlignmentCenter;
            _label.frame = PSBox(left, 0, w - left * 2.0 > 70.0 ? w - left * 2.0 : w - left - 12.0, h);
        } else {
            _label.textAlignment = 0;
            _label.frame = PSBox(left, 0, w - left - 14.0, h);
        }
    } else {
        _label.textAlignment = NSTextAlignmentCenter;
        double inset = _style == PSDS2ButtonPrimary ? 20.0 : 10.0;
        _label.frame = PSBox(inset, 0, w - inset * 2.0, h);
    }
}
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    if (!c) return;
    CGRect b = self.bounds;
    double w = b.size.width, h = b.size.height;
    if (w < 6.0 || h < 6.0) return;
    BOOL pressed = self.highlighted && self.enabled;
    BOOL enabled = self.enabled;

    if (_style == PSDS2ButtonIcon) {
        // DS2 octagonal hammered-iron medallion (matching top menu tabs & HUD crest).
        double cut = (w < h ? w : h) * 0.24;
        CGContextSaveGState(c);
        ds2OctagonPath(c, 1.5, 1.5, w - 3.0, h - 3.0, cut);
        if (pressed) {
            ds2FillRGB(c, PS_COLOR_CRIMSON, 0.78);
        } else {
            ds2FillRGB(c, 0x171614, 0.90);
        }
        CGContextFillPath(c);

        // Subtle inner vertical stone/steel sheen
        if (!pressed) {
            const CGFloat sCols[] = {0.26, 0.34, 0.42, 0.24, 0.08, 0.08, 0.08, 0.0};
            const CGFloat stops[] = {0.0, 1.0};
            CGContextClipToRect(c, PSBox(3.0, 3.0, w - 6.0, h * 0.52));
            ds2LinearGradient(c, (CGPoint){0, 3.0}, (CGPoint){0, h * 0.55}, sCols, stops, 2);
        }
        CGContextRestoreGState(c);

        // Outer shadow + hammered-iron octagonal rim + inner octagon
        ds2StrokeRGB(c, 0x000000, 0.85);
        CGContextSetLineWidth(c, 2.0);
        ds2OctagonPath(c, 1.5, 1.5, w - 3.0, h - 3.0, cut);
        CGContextStrokePath(c);

        ds2StrokeRGB(c, pressed ? PS_COLOR_GOLD_HI : _accentRGB, enabled ? (pressed ? 0.95 : 0.80) : 0.35);
        CGContextSetLineWidth(c, 1.15);
        ds2OctagonPath(c, 1.5, 1.5, w - 3.0, h - 3.0, cut);
        CGContextStrokePath(c);

        ds2StrokeRGB(c, PS_COLOR_IRON_HI, enabled ? 0.34 : 0.14);
        CGContextSetLineWidth(c, 0.7);
        ds2OctagonPath(c, 4.0, 4.0, w - 8.0, h - 8.0, cut * 0.78);
        CGContextStrokePath(c);
        return;
    }

    if (_style == PSDS2ButtonPrimary) {
        // DS2 signature ember-crimson / warm copper selection bar with silver-gold rules.
        double r = ((_accentRGB >> 16) & 255) / 255.0;
        double g = ((_accentRGB >> 8) & 255) / 255.0;
        double bl = (_accentRGB & 255) / 255.0;
        double peak = !enabled ? 0.10 : pressed ? 0.62 : 0.38;

        CGContextSaveGState(c);
        CGContextClipToRect(c, b);
        const CGFloat wash[] = {
            r, g, bl, 0.0,
            r, g, bl, peak * 0.62,
            r, g, bl, peak,
            r, g, bl, peak * 0.62,
            r, g, bl, 0.0,
        };
        const CGFloat stops[] = {0.0, 0.18, 0.50, 0.82, 1.0};
        ds2LinearGradient(c, (CGPoint){0, h * 0.5}, (CGPoint){w, h * 0.5}, wash, stops, 5);
        // Subtle warm ember core glow
        if (enabled) {
            const CGFloat core[] = {0.88, 0.56, 0.28, pressed ? 0.24 : 0.12, 0.88, 0.56, 0.28, 0.0};
            const CGFloat cStops[] = {0.0, 1.0};
            ds2RadialGradient(c, (CGPoint){w * 0.5, h * 0.5}, w * 0.42, core, cStops, 2);
        }
        const CGFloat vFade[] = {0, 0, 0, 0.40, 0, 0, 0, 0.0, 0, 0, 0, 0.40};
        const CGFloat vStops[] = {0.0, 0.5, 1.0};
        ds2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){0, h}, vFade, vStops, 3);
        CGContextRestoreGState(c);

        unsigned ruleCol = pressed ? PS_COLOR_GOLD_HI : PS_COLOR_GOLD;
        double la = !enabled ? 0.28 : pressed ? 1.0 : 0.82;
        PSDrawDS2TaperedRule(c, 4.0, 1.0, w - 8.0, ruleCol, la, 0);
        PSDrawDS2TaperedRule(c, 4.0, h - 2.0, w - 8.0, ruleCol, la, 0);
        PSDrawDS2TaperedRule(c, 24.0, 3.5, w - 48.0, PS_COLOR_IRON_HI, la * 0.32, 0);
        PSDrawDS2TaperedRule(c, 24.0, h - 4.5, w - 48.0, PS_COLOR_IRON_HI, la * 0.32, 0);

        ds2FillRGB(c, ruleCol, la * 0.85);
        ds2Diamond(c, 11.0, h * 0.5, 2.4);
        CGContextFillPath(c);
        ds2Diamond(c, w - 11.0, h * 0.5, 2.4);
        CGContextFillPath(c);
        return;
    }

    ds2DrawNotchedPanel(c, b, 0.90, 0.0, _accentRGB, enabled ? (pressed ? 0.96 : 0.70) : 0.32, pressed);
}
@end

@implementation PSDS2ProgressBar {
    unsigned _steps, _completed, _fillRGB;
    BOOL _continuous;
    double _fraction;
}
- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.opaque = 0;
        self.backgroundColor = [UIColor clearColor];
        self.userInteractionEnabled = 0;
        self.contentMode = 3;
        _fillRGB = PS_COLOR_CRIMSON;
    }
    return self;
}
- (unsigned)fillRGB { return _fillRGB; }
- (void)setFillRGB:(unsigned)c { _fillRGB = c; [self setNeedsDisplay]; }
- (void)setSteps:(unsigned)count completed:(unsigned)completed {
    _continuous = 0;
    _steps = count;
    _completed = completed;
    [self setNeedsDisplay];
}
- (void)setFraction:(double)fraction {
    _continuous = 1;
    _fraction = fraction;
    [self setNeedsDisplay];
}
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (!c || w < 8.0 || h < 4.0) return;
    double barH = h < 9.0 ? h : 8.0;
    double y = (h - barH) * 0.5;

    // Dark recessed iron trough (matching DS2 HP/Stamina HUD bar).
    ds2FillRGB(c, 0x090908, 0.96);
    CGContextFillRect(c, PSBox(0, y, w, barH));

    double frac = 0.0;
    if (_continuous) {
        frac = _fraction < 0.0 ? 0.16 : _fraction > 1.0 ? 1.0 : _fraction;
    } else if (_steps > 0) {
        frac = (double)(_completed > _steps ? _steps : _completed) / (double)_steps;
    }
    double fillW = (w - 2.0) * frac;
    if (fillW > 1.0) {
        double r = ((_fillRGB >> 16) & 255) / 255.0;
        double g = ((_fillRGB >> 8) & 255) / 255.0;
        double bl = (_fillRGB & 255) / 255.0;
        CGContextSaveGState(c);
        CGContextClipToRect(c, PSBox(1.0, y + 1.0, fillW, barH - 2.0));
        // DS2 vertical glossy sheen on HP/Stamina bars (brighter top half, deeper bottom half).
        const CGFloat sheen[] = {
            r * 1.18 > 1 ? 1 : r * 1.18, g * 1.18 > 1 ? 1 : g * 1.18, bl * 1.18 > 1 ? 1 : bl * 1.18, 1.0,
            r, g, bl, 1.0,
            r * 0.55, g * 0.55, bl * 0.55, 1.0,
        };
        const CGFloat stops[] = {0.0, 0.45, 1.0};
        ds2LinearGradient(c, (CGPoint){0, y + 1.0}, (CGPoint){0, y + barH - 1.0}, sheen, stops, 3);
        // Subtle bright tip highlight
        ds2FillRGB(c, PS_COLOR_GOLD_HI, 0.55);
        CGContextFillRect(c, PSBox(fillW - 0.5, y + 1.0, 1.5, barH - 2.0));
        CGContextRestoreGState(c);
    }

    // Beveled hammered-iron frame
    ds2StrokeRGB(c, PS_COLOR_IRON, 0.85);
    CGContextSetLineWidth(c, 1.0);
    CGContextStrokeRect(c, PSBox(0.5, y + 0.5, w - 1.0, barH - 1.0));
    ds2StrokeRGB(c, PS_COLOR_IRON_HI, 0.35);
    CGContextMoveToPoint(c, 1.0, y + 0.5);
    CGContextAddLineToPoint(c, w - 1.0, y + 0.5);
    CGContextStrokePath(c);

    if (!_continuous && _steps > 1) {
        ds2StrokeRGB(c, 0x090908, 0.92);
        CGContextSetLineWidth(c, 1.5);
        for (unsigned i = 1; i < _steps; ++i) {
            double tx = w * (double)i / (double)_steps;
            CGContextMoveToPoint(c, tx, y);
            CGContextAddLineToPoint(c, tx, y + barH);
            CGContextStrokePath(c);
        }
    }
}
@end

@implementation PSDS2SectionHeader {
    UILabel *_label;
}
+ (instancetype)headerWithTitle:(NSString *)title {
    PSDS2SectionHeader *h = [PSDS2SectionHeader new];
    h.opaque = 0;
    h.backgroundColor = [UIColor clearColor];
    h.userInteractionEnabled = 0;
    h.contentMode = 3;
    h->_label = [UILabel new];
    h->_label.textAlignment = 0; // left-aligned like DS2 "Attributes" / "Performance"
    PSSetTrackedText(h->_label, title, PSFontTitle(12.0), PS_COLOR_BRIGHT, 2.0);
    PSApplyTextShadow(h->_label, 0.9);
    [h addSubview:h->_label];
    return h;
}
- (void)layoutSubviews {
    [super layoutSubviews];
    double w = self.bounds.size.width, h = self.bounds.size.height;
    _label.frame = PSBox(4.0, 0, w - 8.0, h - 5.0);
}
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (!c || w < 40.0) return;
    // DS2 subtle steel-slate glint under the section heading + full-width iron hairline.
    CGContextSaveGState(c);
    CGContextClipToRect(c, PSBox(0, h - 4.0, w, 3.0));
    const CGFloat steel[] = {0.28, 0.40, 0.52, 0.42, 0.20, 0.28, 0.36, 0.14, 0.10, 0.12, 0.14, 0.0};
    const CGFloat stops[] = {0.0, 0.45, 1.0};
    ds2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){w, 0}, steel, stops, 3);
    CGContextRestoreGState(c);

    ds2StrokeRGB(c, PS_COLOR_IRON_HI, 0.58);
    CGContextSetLineWidth(c, 0.85);
    CGContextMoveToPoint(c, 0.0, h - 3.5);
    CGContextAddLineToPoint(c, w, h - 3.5);
    CGContextStrokePath(c);
}
@end

@implementation PSDS2SegmentedControl {
    NSArray *_items;
    UILabel *_labels[6];
    BOOL _disabled[6];
    NSInteger _selected;
    NSUInteger _count;
}
- (instancetype)initWithItems:(NSArray *)items {
    self = [super initWithFrame:PSBox(0, 0, 0, 0)];
    if (!self) return nil;
    self.opaque = 0;
    self.backgroundColor = [UIColor clearColor];
    self.contentMode = 3;
    _items = items;
    _count = items.count > 6 ? 6 : items.count;
    _selected = 0;
    for (NSUInteger i = 0; i < _count; ++i) {
        UILabel *l = [UILabel new];
        l.userInteractionEnabled = 0;
        l.textAlignment = NSTextAlignmentCenter;
        l.adjustsFontSizeToFitWidth = 1;
        l.minimumScaleFactor = 0.72;
        PSApplyTextShadow(l, 0.88);
        [self addSubview:l];
        _labels[i] = l;
    }
    [self syncLabels];
    return self;
}
- (NSInteger)selectedSegmentIndex { return _selected; }
- (void)setSelectedSegmentIndex:(NSInteger)idx {
    if (idx < 0 || (NSUInteger)idx >= _count) return;
    _selected = idx;
    [self syncLabels];
    [self setNeedsDisplay];
}
- (void)setEnabled:(BOOL)enabled {
    [super setEnabled:enabled];
    [self syncLabels];
    [self setNeedsDisplay];
}
- (void)setEnabled:(BOOL)enabled forSegmentAtIndex:(NSUInteger)index {
    if (index >= _count) return;
    _disabled[index] = !enabled;
    [self syncLabels];
    [self setNeedsDisplay];
}
- (void)syncLabels {
    for (NSUInteger i = 0; i < _count; ++i) {
        BOOL active = (NSInteger)i == _selected;
        BOOL ok = self.enabled && !_disabled[i];
        UIFont *f = active ? PSFontBodyBold(14.0) : PSFontBodyMedium(14.0);
        unsigned col = !ok ? PS_COLOR_IRON_LO : active ? PS_COLOR_BRIGHT : PS_COLOR_QUIET;
        PSSetTrackedText(_labels[i], _items[i], f, col, active ? 0.3 : 0.1);
        _labels[i].alpha = ok ? 1.0 : 0.50;
    }
}
- (void)layoutSubviews {
    [super layoutSubviews];
    if (!_count) return;
    double w = self.bounds.size.width / (double)_count;
    double h = self.bounds.size.height;
    for (NSUInteger i = 0; i < _count; ++i)
        _labels[i].frame = PSBox(i * w + 3.0, 0, w - 6.0, h);
}
- (BOOL)beginTrackingWithTouch:(UITouch *)touch withEvent:(id)event {
    (void)touch; (void)event;
    return self.enabled;
}
- (void)endTrackingWithTouch:(UITouch *)touch withEvent:(id)event {
    (void)event;
    if (!touch || !_count || !self.enabled) return;
    CGPoint p = [touch locationInView:self];
    if (!PSPointInRect(p, self.bounds)) return;
    NSInteger idx = (NSInteger)(p.x / (self.bounds.size.width / (double)_count));
    if (idx < 0) idx = 0;
    if ((NSUInteger)idx >= _count) idx = (NSInteger)_count - 1;
    if (_disabled[idx] || idx == _selected) return;
    _selected = idx;
    PSHapticImpact(PSImpactLight);
    [self syncLabels];
    [self setNeedsDisplay];
    [self sendActionsForControlEvents:UIControlEventValueChanged];
}
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (!c || !_count || w < 8.0 || h < 8.0) return;

    ds2FillRGB(c, 0x0c0c0b, 0.96);
    CGContextFillRect(c, self.bounds);

    double sw = w / (double)_count;
    if (_selected >= 0 && (NSUInteger)_selected < _count) {
        CGRect sr = PSBox(_selected * sw + 1.0, 1.0, sw - 2.0, h - 2.0);
        CGContextSaveGState(c);
        CGContextClipToRect(c, sr);
        // DS2 crimson-ember active selection sheen (echoes active red tab medallion).
        double a = self.enabled ? 0.56 : 0.22;
        const CGFloat glow[] = {
            0.60, 0.24, 0.20, a * 0.35,
            0.66, 0.28, 0.22, a,
            0.60, 0.24, 0.20, a * 0.35,
        };
        const CGFloat stops[] = {0.0, 0.5, 1.0};
        ds2LinearGradient(c, (CGPoint){sr.origin.x, 0}, (CGPoint){sr.origin.x + sr.size.width, 0}, glow, stops, 3);
        CGContextRestoreGState(c);
        double la = self.enabled ? 0.88 : 0.35;
        PSDrawDS2TaperedRule(c, sr.origin.x + 1.0, 1.0, sr.size.width - 2.0, PS_COLOR_GOLD, la, 0);
        PSDrawDS2TaperedRule(c, sr.origin.x + 1.0, h - 2.0, sr.size.width - 2.0, PS_COLOR_GOLD, la, 0);
    }

    ds2StrokeRGB(c, PS_COLOR_IRON, 0.44);
    CGContextSetLineWidth(c, 1.0);
    for (NSUInteger i = 1; i < _count; ++i) {
        double x = i * sw;
        CGContextMoveToPoint(c, x, 4.0);
        CGContextAddLineToPoint(c, x, h - 4.0);
        CGContextStrokePath(c);
    }

    ds2StrokeRGB(c, PS_COLOR_IRON, self.enabled ? 0.72 : 0.35);
    CGContextStrokeRect(c, PSBox(0.5, 0.5, w - 1.0, h - 1.0));
}
@end

@implementation PSDS2Switch {
    BOOL _on;
}
- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.opaque = 0;
        self.backgroundColor = [UIColor clearColor];
        self.contentMode = 3;
    }
    return self;
}
- (BOOL)isOn { return _on; }
- (void)setOn:(BOOL)on { _on = on; [self setNeedsDisplay]; }
- (BOOL)beginTrackingWithTouch:(UITouch *)touch withEvent:(id)event {
    (void)touch; (void)event;
    return self.enabled;
}
- (void)endTrackingWithTouch:(UITouch *)touch withEvent:(id)event {
    (void)event;
    if (!touch || !self.enabled) return;
    if (!PSPointInRect([touch locationInView:self], self.bounds)) return;
    _on = !_on;
    [self setNeedsDisplay];
    [self sendActionsForControlEvents:UIControlEventValueChanged];
}
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (!c || w < 24.0 || h < 14.0) return;

    ds2FillRGB(c, 0x0b0b0a, 0.96);
    CGContextFillRect(c, self.bounds);
    if (_on) {
        CGContextSaveGState(c);
        CGContextClipToRect(c, PSBox(1.0, 1.0, w - 2.0, h - 2.0));
        const CGFloat glow[] = {0.42, 0.16, 0.13, 0.55, 0.68, 0.28, 0.22, 0.85};
        const CGFloat stops[] = {0.0, 1.0};
        ds2LinearGradient(c, (CGPoint){0, h * 0.5}, (CGPoint){w, h * 0.5}, glow, stops, 2);
        CGContextRestoreGState(c);
    }
    ds2StrokeRGB(c, _on ? PS_COLOR_GOLD : PS_COLOR_IRON, _on ? 0.85 : 0.65);
    CGContextSetLineWidth(c, 1.0);
    CGContextStrokeRect(c, PSBox(0.5, 0.5, w - 1.0, h - 1.0));

    double thumb = h - 6.0;
    double tx = _on ? (w - thumb - 3.0) : 3.0;
    CGRect tr = PSBox(tx, 3.0, thumb, thumb);
    ds2FillRGB(c, _on ? 0x26221e : 0x1a1917, 1.0);
    CGContextFillRect(c, tr);
    ds2StrokeRGB(c, _on ? PS_COLOR_GOLD_HI : PS_COLOR_IRON_HI, _on ? 0.92 : 0.68);
    CGContextStrokeRect(c, PSBox(tx + 0.5, 3.5, thumb - 1.0, thumb - 1.0));
    ds2FillRGB(c, _on ? PS_COLOR_GOLD_HI : PS_COLOR_IRON, _on ? 0.96 : 0.68);
    ds2Diamond(c, tx + thumb * 0.5, 3.0 + thumb * 0.5, thumb * 0.24);
    CGContextFillPath(c);
}
@end
