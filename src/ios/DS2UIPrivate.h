#pragma once
#import "DS2UI.h"

// Internal CoreGraphics drawing helpers shared between DS2Artwork.m and DS2UI.m.
typedef struct { double r, g, b; } PSDS2RGB;

static inline PSDS2RGB ds2UnpackRGB(unsigned rgb) {
    return (PSDS2RGB){((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0};
}

static inline void ds2FillRGB(CGContextRef c, unsigned rgb, double alpha) {
    PSDS2RGB k = ds2UnpackRGB(rgb);
    CGContextSetRGBFillColor(c, k.r, k.g, k.b, alpha);
}

static inline void ds2StrokeRGB(CGContextRef c, unsigned rgb, double alpha) {
    PSDS2RGB k = ds2UnpackRGB(rgb);
    CGContextSetRGBStrokeColor(c, k.r, k.g, k.b, alpha);
}

static inline void ds2InitCanvas(UIView *v, BOOL interactive) {
    v.opaque = 0;
    v.backgroundColor = [UIColor clearColor];
    v.contentMode = 3; // UIViewContentModeRedraw
    if (!interactive) v.userInteractionEnabled = 0;
}

void PSDS2LinearGradient(CGContextRef c, CGPoint a, CGPoint b,
                         const CGFloat *rgba, const CGFloat *stops, unsigned count);
void PSDS2RadialGradient(CGContextRef c, CGPoint center, double radius,
                         const CGFloat *rgba, const CGFloat *stops, unsigned count);
void PSDS2Diamond(CGContextRef c, double cx, double cy, double r);
void PSDS2OctagonPath(CGContextRef c, double x, double y, double w, double h, double cut);
void PSDrawDS2TaperedRule(CGContextRef c, double x, double y, double w,
                          unsigned rgb, double alpha, BOOL diamond);
void PSDrawDS2NotchedPanel(CGContextRef c, CGRect b, double fillAlpha,
                           double headerH, unsigned borderRGB, double borderAlpha, BOOL pressed);
void PSDrawDS2Glyph(CGContextRef c, PSDS2IconKind kind, CGRect r, unsigned rgb, double alpha);

@interface PSDS2GlyphView ()
@property double glyphAlpha;
@end
