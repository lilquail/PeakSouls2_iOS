#import "Gamepad.h"
#import "GamepadLayout.h"
#import "DS2UIPrivate.h"
#import "UITheme.h"
#include <stdint.h>
#ifdef PS_AOT
#include "recomp_ios.h"
#endif

#if __has_include(<GameController/GameController.h>)
#import <GameController/GameController.h>
#else
extern NSString *const GCControllerDidConnectNotification;
extern NSString *const GCControllerDidDisconnectNotification;
@interface GCControllerButtonInput : NSObject
@property(readonly) float value;
@property(readonly, getter=isPressed) BOOL pressed;
@property(copy) void (^valueChangedHandler)(GCControllerButtonInput *, float, BOOL);
@end
@interface GCControllerDirectionPad : NSObject
@property(copy) void (^valueChangedHandler)(GCControllerDirectionPad *, float, float);
@property(readonly) GCControllerButtonInput *up;
@property(readonly) GCControllerButtonInput *down;
@property(readonly) GCControllerButtonInput *left;
@property(readonly) GCControllerButtonInput *right;
@property(readonly) GCControllerButtonInput *xAxis;
@property(readonly) GCControllerButtonInput *yAxis;
@end
@interface GCExtendedGamepad : NSObject
@property(readonly) GCControllerDirectionPad *dpad;
@property(readonly) GCControllerDirectionPad *leftThumbstick;
@property(readonly) GCControllerDirectionPad *rightThumbstick;
@property(readonly) GCControllerButtonInput *buttonA;
@property(readonly) GCControllerButtonInput *buttonB;
@property(readonly) GCControllerButtonInput *buttonX;
@property(readonly) GCControllerButtonInput *buttonY;
@property(readonly) GCControllerButtonInput *leftShoulder;
@property(readonly) GCControllerButtonInput *rightShoulder;
@property(readonly) GCControllerButtonInput *leftTrigger;
@property(readonly) GCControllerButtonInput *rightTrigger;
@property(readonly) GCControllerButtonInput *leftThumbstickButton;
@property(readonly) GCControllerButtonInput *rightThumbstickButton;
@property(readonly) GCControllerButtonInput *buttonMenu;
@property(readonly) GCControllerButtonInput *buttonOptions;
@end
@interface GCController : NSObject
+ (NSArray *)controllers;
@property(readonly) GCExtendedGamepad *extendedGamepad;
@end
#endif

// Standard XINPUT_GAMEPAD_* bitmasks
enum {
    PS_PAD_UP     = 0x0001,
    PS_PAD_DOWN   = 0x0002,
    PS_PAD_LEFT   = 0x0004,
    PS_PAD_RIGHT  = 0x0008,
    PS_PAD_START  = 0x0010,
    PS_PAD_BACK   = 0x0020,
    PS_PAD_L3     = 0x0040,
    PS_PAD_R3     = 0x0080,
    PS_PAD_LB     = 0x0100,
    PS_PAD_RB     = 0x0200,
    PS_PAD_A      = 0x1000,
    PS_PAD_B      = 0x2000,
    PS_PAD_X      = 0x4000,
    PS_PAD_Y      = 0x8000,
};

typedef enum {
    PSPadShapeCircle = 0,
    PSPadShapeShoulderL,
    PSPadShapeShoulderR,
    PSPadShapeDpadUp,
    PSPadShapeDpadDown,
    PSPadShapeDpadLeft,
    PSPadShapeDpadRight,
    PSPadShapePillBack,
    PSPadShapePillStart,
} PSPadShape;

enum {
    PS_BTN_UP = 0, PS_BTN_DOWN, PS_BTN_LEFT, PS_BTN_RIGHT,
    PS_BTN_A, PS_BTN_B, PS_BTN_X, PS_BTN_Y,
    PS_BTN_LB, PS_BTN_RB, PS_BTN_LT, PS_BTN_RT,
    PS_BTN_BACK, PS_BTN_START, PS_BTN_L3, PS_BTN_R3,
    PS_BTN_COUNT,
    PS_MAX_TOUCHES = 10,
};

static const struct {
    const char *label;
    PSPadShape shape;
    uint16_t mask;
    uint8_t trigger; // 1 = LT, 2 = RT
} kPadButtons[PS_BTN_COUNT] = {
    { 0,     PSPadShapeDpadUp,    PS_PAD_UP,    0 },
    { 0,     PSPadShapeDpadDown,  PS_PAD_DOWN,  0 },
    { 0,     PSPadShapeDpadLeft,  PS_PAD_LEFT,  0 },
    { 0,     PSPadShapeDpadRight, PS_PAD_RIGHT, 0 },
    { "A",   PSPadShapeCircle,    PS_PAD_A,     0 },
    { "B",   PSPadShapeCircle,    PS_PAD_B,     0 },
    { "X",   PSPadShapeCircle,    PS_PAD_X,     0 },
    { "Y",   PSPadShapeCircle,    PS_PAD_Y,     0 },
    { "LB",  PSPadShapeShoulderL, PS_PAD_LB,    0 },
    { "RB",  PSPadShapeShoulderR, PS_PAD_RB,    0 },
    { "LT",  PSPadShapeShoulderL, 0,            1 },
    { "RT",  PSPadShapeShoulderR, 0,            2 },
    { 0,     PSPadShapePillBack,  PS_PAD_BACK,  0 },
    { 0,     PSPadShapePillStart, PS_PAD_START, 0 },
    { "L3",  PSPadShapeCircle,    PS_PAD_L3,    0 },
    { "R3",  PSPadShapeCircle,    PS_PAD_R3,    0 },
};

static CGRect psExpandRect(CGRect r, double pad) {
    return pad ? PSBox(r.origin.x - pad, r.origin.y - pad, r.size.width + 2.0 * pad, r.size.height + 2.0 * pad) : r;
}

static void padFillRGB(CGContextRef c, unsigned rgb, double alpha) {
    CGContextSetRGBFillColor(c, ((rgb >> 16) & 255) / 255.0,
                             ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

static void padStrokeRGB(CGContextRef c, unsigned rgb, double alpha) {
    CGContextSetRGBStrokeColor(c, ((rgb >> 16) & 255) / 255.0,
                               ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

static void padRoundedRectPath(CGContextRef c, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    const double pi = 3.14159265358979;
    CGContextMoveToPoint(c, x + r, y);
    CGContextAddArc(c, x + w - r, y + r, r, -pi * 0.5, 0.0, 0);
    CGContextAddArc(c, x + w - r, y + h - r, r, 0.0, pi * 0.5, 0);
    CGContextAddArc(c, x + r, y + h - r, r, pi * 0.5, pi, 0);
    CGContextAddArc(c, x + r, y + r, r, pi, pi * 1.5, 0);
    CGContextClosePath(c);
}

static void padShoulderPath(CGContextRef c, double w, double h, BOOL rightSide) {
    double m = 1.25;
    double slant = h * 0.24;
    if (!rightSide) {
        CGContextMoveToPoint(c, m + 4.0, m);
        CGContextAddLineToPoint(c, w - m - 3.0, m);
        CGContextAddLineToPoint(c, w - m, m + 4.0);
        CGContextAddLineToPoint(c, w - m - slant, h - m);
        CGContextAddLineToPoint(c, m + 4.0, h - m);
        CGContextAddLineToPoint(c, m, h - m - 4.0);
        CGContextAddLineToPoint(c, m, m + 4.0);
    } else {
        CGContextMoveToPoint(c, m + 3.0, m);
        CGContextAddLineToPoint(c, w - m - 4.0, m);
        CGContextAddLineToPoint(c, w - m, m + 4.0);
        CGContextAddLineToPoint(c, w - m, h - m - 4.0);
        CGContextAddLineToPoint(c, w - m - 4.0, h - m);
        CGContextAddLineToPoint(c, m + slant, h - m);
        CGContextAddLineToPoint(c, m, m + 4.0);
    }
    CGContextClosePath(c);
}

static void padDpadArmPath(CGContextRef c, double w, double h, PSPadShape dir) {
    double m = 1.5;
    double tip = (w < h ? w : h) * 0.26;
    if (dir == PSPadShapeDpadUp) {
        CGContextMoveToPoint(c, m + 3.0, m);
        CGContextAddLineToPoint(c, w - m - 3.0, m);
        CGContextAddLineToPoint(c, w - m, h - tip);
        CGContextAddLineToPoint(c, w * 0.5, h - m);
        CGContextAddLineToPoint(c, m, h - tip);
    } else if (dir == PSPadShapeDpadDown) {
        CGContextMoveToPoint(c, w * 0.5, m);
        CGContextAddLineToPoint(c, w - m, tip);
        CGContextAddLineToPoint(c, w - m - 3.0, h - m);
        CGContextAddLineToPoint(c, m + 3.0, h - m);
        CGContextAddLineToPoint(c, m, tip);
    } else if (dir == PSPadShapeDpadLeft) {
        CGContextMoveToPoint(c, m, m + 3.0);
        CGContextAddLineToPoint(c, w - tip, m);
        CGContextAddLineToPoint(c, w - m, h * 0.5);
        CGContextAddLineToPoint(c, w - tip, h - m);
        CGContextAddLineToPoint(c, m, h - m - 3.0);
    } else {
        CGContextMoveToPoint(c, m, h * 0.5);
        CGContextAddLineToPoint(c, tip, m);
        CGContextAddLineToPoint(c, w - m, m + 3.0);
        CGContextAddLineToPoint(c, w - m, h - m - 3.0);
        CGContextAddLineToPoint(c, tip, h - m);
    }
    CGContextClosePath(c);
}

#ifdef PS_AOT
static int16_t axisToS16(float v) {
    if (v >= 1.0f) return 32767;
    if (v <= -1.0f) return -32767;
    return (int16_t)(v * 32767.0f);
}

static uint8_t trigToU8(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    return (uint8_t)(v * 255.0f);
}

// Pick the 2D stick vector with larger magnitude so slight hardware drift on one
// axis never mixes with the virtual touch thumbstick's other axis.
static void pickStick(float tx, float ty, float hx, float hy, float *ox, float *oy) {
    float t2 = tx * tx + ty * ty;
    float h2 = hx * hx + hy * hy;
    if (h2 > t2) {
        *ox = hx;
        *oy = hy;
    } else {
        *ox = tx;
        *oy = ty;
    }
}
#endif

// Lightweight translucent overlay button drawn once on resize or highlight change
// (zero per-frame blur or UIButton overhead over the live Metal viewport).
@interface PSPadButtonView : UIView {
    PSPadShape _shape;
    UILabel *_label;
    BOOL _highlighted;
}
- (instancetype)initWithLabel:(const char *)text shape:(PSPadShape)shape;
@property(nonatomic) BOOL highlighted;
@end

@implementation PSPadButtonView

- (instancetype)initWithLabel:(const char *)text shape:(PSPadShape)shape {
    self = [super initWithFrame:PSBox(0, 0, 44, 44)];
    if (!self) return nil;
    _shape = shape;
    self.opaque = 0;
    self.backgroundColor = [UIColor clearColor];
    self.userInteractionEnabled = 0;
    self.contentMode = 3;
    if (text) {
        _label = [UILabel new];
        _label.text = [NSString stringWithUTF8String:text];
        _label.font = [UIFont systemFontOfSize:(shape == PSPadShapeCircle ? 14.5 : 13.5) weight:0.56];
        _label.textColor = PSInkAlpha(PS_COLOR_BRIGHT, 0.88);
        _label.textAlignment = NSTextAlignmentCenter;
        _label.adjustsFontSizeToFitWidth = 1;
        _label.minimumScaleFactor = 0.72;
        _label.userInteractionEnabled = 0;
        PSApplyTextShadow(_label, 0.75);
        [self addSubview:_label];
    }
    return self;
}

- (BOOL)highlighted { return _highlighted; }
- (void)setHighlighted:(BOOL)h {
    if (_highlighted == h) return;
    _highlighted = h;
    if (_label) _label.textColor = h ? PSInk(PS_COLOR_GOLD_HI) : PSInkAlpha(PS_COLOR_BRIGHT, 0.88);
    [self setNeedsDisplay];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    if (_label) _label.frame = self.bounds;
}

- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (!c || w < 6.0 || h < 6.0) return;

    CGContextSaveGState(c);
    CGContextSetShouldAntialias(c, 1);
    CGContextSetLineCap(c, 1);
    CGContextSetLineJoin(c, 1);

    unsigned fillCol = _highlighted ? PS_COLOR_CRIMSON : 0x0d0d0c;
    double fillAlpha = _highlighted ? 0.56 : 0.36;
    unsigned rimCol  = _highlighted ? PS_COLOR_GOLD_HI : 0xdcd6c8;
    double rimAlpha  = _highlighted ? 0.88 : 0.30;

    if (_shape == PSPadShapeCircle) {
        double r = (w < h ? w : h) * 0.5 - 1.25;
        double cx = w * 0.5, cy = h * 0.5;
        padFillRGB(c, fillCol, fillAlpha);
        CGContextAddArc(c, cx, cy, r, 0, 6.2831853, 0);
        CGContextFillPath(c);
        padStrokeRGB(c, rimCol, rimAlpha);
        CGContextSetLineWidth(c, _highlighted ? 1.5 : 1.05);
        CGContextAddArc(c, cx, cy, r, 0, 6.2831853, 0);
        CGContextStrokePath(c);
    } else if (_shape == PSPadShapeShoulderL || _shape == PSPadShapeShoulderR) {
        BOOL rightSide = _shape == PSPadShapeShoulderR;
        padFillRGB(c, fillCol, fillAlpha);
        padShoulderPath(c, w, h, rightSide);
        CGContextFillPath(c);
        padStrokeRGB(c, rimCol, rimAlpha);
        CGContextSetLineWidth(c, _highlighted ? 1.5 : 1.05);
        padShoulderPath(c, w, h, rightSide);
        CGContextStrokePath(c);
    } else if (_shape == PSPadShapePillBack || _shape == PSPadShapePillStart) {
        double rad = h * 0.42;
        padFillRGB(c, fillCol, _highlighted ? 0.58 : 0.40);
        padRoundedRectPath(c, 1.25, 1.25, w - 2.5, h - 2.5, rad);
        CGContextFillPath(c);
        padStrokeRGB(c, rimCol, _highlighted ? 0.88 : 0.34);
        CGContextSetLineWidth(c, _highlighted ? 1.4 : 1.0);
        padRoundedRectPath(c, 1.25, 1.25, w - 2.5, h - 2.5, rad);
        CGContextStrokePath(c);

        double cx = w * 0.5, cy = h * 0.5;
        padStrokeRGB(c, _highlighted ? PS_COLOR_GOLD_HI : PS_COLOR_BRIGHT, _highlighted ? 0.96 : 0.82);
        CGContextSetLineWidth(c, 1.45);
        if (_shape == PSPadShapePillBack) {
            CGContextStrokeRect(c, PSBox(cx - 6.5, cy - 5.5, 8.5, 7.0));
            CGContextStrokeRect(c, PSBox(cx - 2.0, cy - 1.5, 8.5, 7.0));
        } else {
            for (int i = -1; i <= 1; ++i) {
                double ly = cy + i * 4.2;
                CGContextMoveToPoint(c, cx - 7.5, ly);
                CGContextAddLineToPoint(c, cx + 7.5, ly);
                CGContextStrokePath(c);
            }
        }
    } else {
        padFillRGB(c, fillCol, _highlighted ? 0.54 : 0.24);
        padDpadArmPath(c, w, h, _shape);
        CGContextFillPath(c);
        padStrokeRGB(c, rimCol, _highlighted ? 0.86 : 0.26);
        CGContextSetLineWidth(c, _highlighted ? 1.4 : 0.95);
        padDpadArmPath(c, w, h, _shape);
        CGContextStrokePath(c);

        double cx = w * 0.5, cy = h * 0.5, a = (w < h ? w : h) * 0.16;
        padStrokeRGB(c, _highlighted ? PS_COLOR_GOLD_HI : PS_COLOR_BRIGHT, _highlighted ? 0.95 : 0.45);
        CGContextSetLineWidth(c, 1.35);
        if (_shape == PSPadShapeDpadUp) {
            CGContextMoveToPoint(c, cx - a, cy + a * 0.35);
            CGContextAddLineToPoint(c, cx, cy - a * 0.65);
            CGContextAddLineToPoint(c, cx + a, cy + a * 0.35);
        } else if (_shape == PSPadShapeDpadDown) {
            CGContextMoveToPoint(c, cx - a, cy - a * 0.35);
            CGContextAddLineToPoint(c, cx, cy + a * 0.65);
            CGContextAddLineToPoint(c, cx + a, cy - a * 0.35);
        } else if (_shape == PSPadShapeDpadLeft) {
            CGContextMoveToPoint(c, cx + a * 0.35, cy - a);
            CGContextAddLineToPoint(c, cx - a * 0.65, cy);
            CGContextAddLineToPoint(c, cx + a * 0.35, cy + a);
        } else {
            CGContextMoveToPoint(c, cx - a * 0.35, cy - a);
            CGContextAddLineToPoint(c, cx + a * 0.65, cy);
            CGContextAddLineToPoint(c, cx - a * 0.35, cy + a);
        }
        CGContextStrokePath(c);
    }
    CGContextRestoreGState(c);
}
@end

@protocol PSThumbstickDelegate
- (void)stickDidChange;
@end

@interface PSStickWellView : UIView @end
@implementation PSStickWellView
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
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef c = UIGraphicsGetCurrentContext();
    double w = self.bounds.size.width, h = self.bounds.size.height;
    if (!c || w < 12.0 || h < 12.0) return;
    double r = (w < h ? w : h) * 0.5 - 1.25;
    double cx = w * 0.5, cy = h * 0.5;
    CGContextSaveGState(c);
    CGContextSetShouldAntialias(c, 1);
    const CGFloat cols[] = {
        0.08, 0.08, 0.07, 0.16,
        0.14, 0.14, 0.13, 0.28,
        0.86, 0.84, 0.78, 0.22,
    };
    const CGFloat stops[] = {0.0, 0.76, 1.0};
    PSDS2RadialGradient(c, (CGPoint){cx, cy}, r, cols, stops, 3);

    padStrokeRGB(c, 0xdedad0, 0.30);
    CGContextSetLineWidth(c, 1.05);
    CGContextAddArc(c, cx, cy, r, 0, 6.2831853, 0);
    CGContextStrokePath(c);
    CGContextRestoreGState(c);
}
@end

// Virtual circular flat translucent thumbstick tracking a single UITouch independently.
@interface PSThumbstickView : UIView {
    PSStickWellView *_well;
    UIView *_knob;
    UITouch *_activeTouch;
    __weak id<PSThumbstickDelegate> _owner;
    float _axisX;
    float _axisY;
}
- (instancetype)initWithOwner:(id<PSThumbstickDelegate>)owner;
- (float)axisX;
- (float)axisY;
- (void)resetStick;
- (void)layoutStick:(CGRect)rect;
@end

@implementation PSThumbstickView

- (instancetype)initWithOwner:(id<PSThumbstickDelegate>)owner {
    self = [super initWithFrame:(CGRect){{0, 0}, {100, 100}}];
    if (!self) return nil;
    _owner = owner;
    self.multipleTouchEnabled = 0;
    self.backgroundColor = [UIColor clearColor];

    _well = [PSStickWellView new];
    [self addSubview:_well];

    _knob = [UIView new];
    _knob.backgroundColor = PSInkAlpha(PS_COLOR_BRIGHT, 0.34);
    _knob.userInteractionEnabled = 0;
    [self addSubview:_knob];
    return self;
}

- (float)axisX { return _axisX; }
- (float)axisY { return _axisY; }

- (void)positionKnob {
    CGRect b = self.bounds;
    double size = b.size.width < b.size.height ? b.size.width : b.size.height;
    double knobSize = size * 0.42;
    double maxR = (size - knobSize) * 0.5;
    if (maxR < 1.0) maxR = 1.0;
    double cx = b.size.width * 0.5 + (double)_axisX * maxR;
    // XInput +Y is up; UIKit +Y is down.
    double cy = b.size.height * 0.5 - (double)_axisY * maxR;
    _knob.frame = (CGRect){{cx - knobSize * 0.5, cy - knobSize * 0.5}, {knobSize, knobSize}};
    PSSetCapsuleCorners(_knob, knobSize * 0.5);
}

- (void)layoutStick:(CGRect)rect {
    self.frame = rect;
    _well.frame = (CGRect){{0, 0}, rect.size};
    [self positionKnob];
}

- (void)notifyOwner {
    id<PSThumbstickDelegate> target = _owner;
    if (target) [target stickDidChange];
}

- (void)updateFromTouch:(UITouch *)touch {
    CGPoint pt = [touch locationInView:self];
    CGRect b = self.bounds;
    double size = b.size.width < b.size.height ? b.size.width : b.size.height;
    double maxR = size * 0.36;
    if (maxR < 8.0) maxR = 8.0;
    double dx = (pt.x - b.size.width * 0.5) / maxR;
    double dy = -(pt.y - b.size.height * 0.5) / maxR;
    double len = __builtin_sqrt(dx * dx + dy * dy);
    if (len > 1.0) {
        dx /= len;
        dy /= len;
    }
    _axisX = (float)dx;
    _axisY = (float)dy;
    [self positionKnob];
    [self notifyOwner];
}

- (void)resetStick {
    BOOL wasActive = (_activeTouch != nil || _axisX != 0.0f || _axisY != 0.0f);
    _activeTouch = nil;
    _axisX = 0.0f;
    _axisY = 0.0f;
    _knob.backgroundColor = PSInkAlpha(PS_COLOR_BRIGHT, 0.34);
    [self positionKnob];
    if (wasActive) [self notifyOwner];
}

- (void)touchesBegan:(NSSet *)touches withEvent:(id)event {
    (void)event;
    if (_activeTouch) return;
    UITouch *t = [touches anyObject];
    if (!t) return;
    _activeTouch = t;
    _knob.backgroundColor = PSInkAlpha(PS_COLOR_GOLD, 0.68);
    [self updateFromTouch:t];
}

- (void)touchesMoved:(NSSet *)touches withEvent:(id)event {
    (void)event;
    if (!_activeTouch || ![touches containsObject:_activeTouch]) return;
    [self updateFromTouch:_activeTouch];
}

- (void)touchesEnded:(NSSet *)touches withEvent:(id)event {
    (void)event;
    if (!_activeTouch || ![touches containsObject:_activeTouch]) return;
    [self resetStick];
}

- (void)touchesCancelled:(NSSet *)touches withEvent:(id)event {
    (void)event;
    if (!_activeTouch || ![touches containsObject:_activeTouch]) return;
    [self resetStick];
}
@end

@interface PSGamepadOverlay () <PSThumbstickDelegate>
- (void)publishState;
@end

@implementation PSGamepadOverlay {
    UIView *_touchLayer;
    PSPadButtonView *_btns[PS_BTN_COUNT];
    PSThumbstickView *_leftStick;
    PSThumbstickView *_rightStick;
    UITouch *_touchIds[PS_MAX_TOUCHES];
    int8_t _touchBtn[PS_MAX_TOUCHES];
    uint16_t _touchButtons;
    uint8_t _touchLT, _touchRT;
    GCController *_boundController;
    GCControllerButtonInput *_hardwareButtons[PS_BTN_COUNT];
    float _hardwareValues[PS_BTN_COUNT];
    BOOL _active;
    BOOL _userVisible;
    BOOL _manualOverride;
    BOOL _hwConnected;
}

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    self.multipleTouchEnabled = 1;
    self.backgroundColor = [UIColor clearColor];
    _userVisible = 1;
    for (unsigned i = 0; i < PS_MAX_TOUCHES; i++) _touchBtn[i] = -1;

    _touchLayer = [[UIView alloc] initWithFrame:self.bounds];
    _touchLayer.multipleTouchEnabled = 1;
    _touchLayer.backgroundColor = [UIColor clearColor];
    [self addSubview:_touchLayer];

    for (unsigned i = 0; i < PS_BTN_COUNT; i++) {
        PSPadButtonView *b = [[PSPadButtonView alloc] initWithLabel:kPadButtons[i].label
                                                              shape:kPadButtons[i].shape];
        [_touchLayer addSubview:b];
        _btns[i] = b;
    }
    _leftStick = [[PSThumbstickView alloc] initWithOwner:self];
    _rightStick = [[PSThumbstickView alloc] initWithOwner:self];
    [_touchLayer addSubview:_leftStick];
    [_touchLayer addSubview:_rightStick];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(controllersChanged:) name:GCControllerDidConnectNotification object:nil];
    [nc addObserver:self selector:@selector(controllersChanged:) name:GCControllerDidDisconnectNotification object:nil];
    _hwConnected = [self availableController] != nil;
    [self refreshVisibility];
    return self;
}

- (GCController *)availableController {
    NSArray *controllers = [GCController controllers];
    GCController *first = nil;
    for (NSUInteger i = 0; i < controllers.count; ++i) {
        GCController *controller = controllers[i];
        if (!controller.extendedGamepad) continue;
        if (controller == _boundController) return controller;
        if (!first) first = controller;
    }
    return first;
}

- (void)unbindHardwareController {
    if (!_boundController) return;
    for (unsigned i = 0; i < PS_BTN_COUNT; ++i) {
        _hardwareButtons[i].valueChangedHandler = nil;
        _hardwareButtons[i] = nil;
        _hardwareValues[i] = 0;
    }
    _boundController.extendedGamepad.leftThumbstick.valueChangedHandler = nil;
    _boundController.extendedGamepad.rightThumbstick.valueChangedHandler = nil;
    _boundController = nil;
}

- (void)bindHardwareController:(GCController *)controller {
    if (_boundController == controller) return;
    [self unbindHardwareController];
    _boundController = controller;
    GCExtendedGamepad *gp = controller.extendedGamepad;
    if (!gp) return;

    GCControllerButtonInput *inputs[PS_BTN_COUNT] = {
        gp.dpad.up, gp.dpad.down, gp.dpad.left, gp.dpad.right,
        gp.buttonA, gp.buttonB, gp.buttonX, gp.buttonY,
        gp.leftShoulder, gp.rightShoulder, gp.leftTrigger, gp.rightTrigger,
        gp.buttonOptions, gp.buttonMenu, gp.leftThumbstickButton, gp.rightThumbstickButton
    };
    __weak PSGamepadOverlay *weakSelf = self;
    for (unsigned i = 0; i < PS_BTN_COUNT; ++i) {
        GCControllerButtonInput *input = inputs[i];
        if (!input) continue;
        _hardwareButtons[i] = input;
        _hardwareValues[i] = kPadButtons[i].trigger ? input.value : input.pressed;
        input.valueChangedHandler = ^(GCControllerButtonInput *button, float value, BOOL pressed) {
            PSGamepadOverlay *pad = weakSelf;
            if (!pad || !pad->_active || button != pad->_hardwareButtons[i]) return;
            pad->_hardwareValues[i] = kPadButtons[i].trigger ? value : pressed;
            [pad publishState];
        };
    }
    void (^stickChanged)(GCControllerDirectionPad *, float, float) =
        ^(GCControllerDirectionPad *stick, float x, float y) {
            (void)stick; (void)x; (void)y;
            [weakSelf publishState];
        };
    gp.leftThumbstick.valueChangedHandler = stickChanged;
    gp.rightThumbstick.valueChangedHandler = stickChanged;
}

- (void)dealloc {
    [self unbindHardwareController];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (int)closestButtonAtPoint:(CGPoint)pt pad:(double)pad {
    int best = -1;
    double bestDist2 = 1e18;
    for (int i = 0; i < PS_BTN_COUNT; i++) {
        CGRect f = _btns[i].frame;
        if (!PSPointInRect(pt, psExpandRect(f, pad))) continue;
        double cx = f.origin.x + f.size.width * 0.5;
        double cy = f.origin.y + f.size.height * 0.5;
        double d2 = (pt.x - cx) * (pt.x - cx) + (pt.y - cy) * (pt.y - cy);
        if (d2 < bestDist2) { bestDist2 = d2; best = i; }
    }
    return best;
}

- (int)buttonIndexAtPoint:(CGPoint)pt current:(int)curIdx {
    if (_touchLayer.hidden) return -1;
    int hit = [self closestButtonAtPoint:pt pad:0.0];
    if (hit >= 0) return hit;
    if (curIdx >= 0 && curIdx < PS_BTN_COUNT && PSPointInRect(pt, psExpandRect(_btns[curIdx].frame, 7.0)))
        return curIdx;
    return [self closestButtonAtPoint:pt pad:2.5];
}

// Pass touches on empty regions through to any underlying views instead of swallowing them.
- (UIView *)hitTest:(CGPoint)point withEvent:(id)event {
    UIView *hit = [super hitTest:point withEvent:event];
    if (hit == self || hit == _touchLayer) {
        return [self buttonIndexAtPoint:point current:-1] >= 0 ? self : nil;
    }
    return hit;
}

- (void)syncTouchButtons {
    uint16_t btns = 0;
    uint8_t lt = 0, rt = 0;
    BOOL pressed[PS_BTN_COUNT] = {0};
    for (unsigned s = 0; s < PS_MAX_TOUCHES; s++) {
        int idx = _touchBtn[s];
        if (!_touchIds[s] || idx < 0 || idx >= PS_BTN_COUNT) continue;
        pressed[idx] = 1;
        btns |= kPadButtons[idx].mask;
        if (kPadButtons[idx].trigger == 1) lt = 255;
        if (kPadButtons[idx].trigger == 2) rt = 255;
    }
    for (unsigned i = 0; i < PS_BTN_COUNT; i++) {
        if (_btns[i].highlighted != pressed[i]) _btns[i].highlighted = pressed[i];
    }
    if (btns != _touchButtons || lt != _touchLT || rt != _touchRT) {
        _touchButtons = btns;
        _touchLT = lt;
        _touchRT = rt;
        [self publishState];
    }
}

- (void)touchesBegan:(NSSet *)touches withEvent:(id)event {
    (void)event;
    NSArray *list = [touches allObjects];
    NSUInteger count = list.count;
    for (NSUInteger k = 0; k < count; k++) {
        UITouch *t = list[k];
        int idx = [self buttonIndexAtPoint:[t locationInView:_touchLayer] current:-1];
        if (idx < 0) continue;
        for (unsigned s = 0; s < PS_MAX_TOUCHES; s++) {
            if (!_touchIds[s]) {
                _touchIds[s] = t;
                _touchBtn[s] = (int8_t)idx;
                PSHapticImpact(idx >= PS_BTN_LB ? PSImpactMedium : PSImpactLight);
                break;
            }
        }
    }
    [self syncTouchButtons];
}

- (void)touchesMoved:(NSSet *)touches withEvent:(id)event {
    (void)event;
    NSArray *list = [touches allObjects];
    NSUInteger count = list.count;
    for (NSUInteger k = 0; k < count; k++) {
        UITouch *t = list[k];
        for (unsigned s = 0; s < PS_MAX_TOUCHES; s++) {
            if (_touchIds[s] != t) continue;
            int prev = _touchBtn[s];
            int next = [self buttonIndexAtPoint:[t locationInView:_touchLayer] current:prev];
            if (next != prev) {
                _touchBtn[s] = (int8_t)next;
                if (next >= 0) PSHapticImpact(next >= PS_BTN_LB ? PSImpactMedium : PSImpactLight);
            }
            break;
        }
    }
    [self syncTouchButtons];
}

- (void)finishTouches:(NSSet *)touches {
    NSArray *list = [touches allObjects];
    NSUInteger count = list.count;
    for (NSUInteger k = 0; k < count; k++) {
        UITouch *t = list[k];
        for (unsigned s = 0; s < PS_MAX_TOUCHES; s++) {
            if (_touchIds[s] == t) {
                _touchIds[s] = nil;
                _touchBtn[s] = -1;
            }
        }
    }
    [self syncTouchButtons];
}

- (void)touchesEnded:(NSSet *)touches withEvent:(id)event {
    (void)event;
    [self finishTouches:touches];
}

- (void)touchesCancelled:(NSSet *)touches withEvent:(id)event {
    (void)event;
    [self finishTouches:touches];
}

- (BOOL)touchControlsVisible {
    return !_touchLayer.hidden;
}

- (void)resetTouchInputs {
    for (unsigned s = 0; s < PS_MAX_TOUCHES; s++) {
        _touchIds[s] = nil;
        _touchBtn[s] = -1;
    }
    for (unsigned i = 0; i < PS_BTN_COUNT; i++) {
        if (_btns[i].highlighted) _btns[i].highlighted = 0;
    }
    _touchButtons = 0;
    _touchLT = _touchRT = 0;
    [_leftStick resetStick];
    [_rightStick resetStick];
    if (_active) [self publishState];
}

- (void)setMenuOpen:(BOOL)open {
    self.hidden = open;
    if (open) [self resetTouchInputs];
    else [self publishState];
}

- (void)refreshVisibility {
    BOOL shouldShow = _userVisible && !(_hwConnected && PSPrefAutoHidePad() && !_manualOverride);
    if (_touchLayer.hidden == !shouldShow) return;
    _touchLayer.hidden = !shouldShow;
    if (!shouldShow) [self resetTouchInputs];
}

- (void)toggleTouchControls {
    if (_touchLayer.hidden) {
        _userVisible = 1;
        _manualOverride = 1;
    } else {
        _userVisible = 0;
        _manualOverride = 0;
    }
    [self refreshVisibility];
}

- (void)controllersChanged:(id)note {
    (void)note;
    GCController *controller = [self availableController];
    if (_active && controller != _boundController) {
#ifdef PS_AOT
        PSAOTSetGamepad(0, 0, 0, 0, 0, 0, 0, 0);
#endif
        [self bindHardwareController:controller];
    }
    if ((controller != nil) != _hwConnected) {
        _hwConnected = controller != nil;
        if (_hwConnected) _manualOverride = 0;
        [self refreshVisibility];
    }
    if (_active) [self publishState];
}

- (void)layoutForBounds:(CGRect)bounds safe:(UIEdgeInsets)safe {
    self.frame = bounds;
    _touchLayer.frame = self.bounds;
    double w = bounds.size.width, h = bounds.size.height;
    if (w < 240.0 || h < 200.0) return;

    PSPadLayout l = PSPadMeasure(w, h, safe.left, safe.top, safe.right, safe.bottom);
    for (unsigned i = 0; i < PS_BTN_COUNT; ++i) {
        PSPadRect r = l.btn[i];
        _btns[i].frame = PSBox(r.x, r.y, r.w, r.h);
    }
    [_leftStick layoutStick:PSBox(l.leftStick.x, l.leftStick.y, l.leftStick.w, l.leftStick.h)];
    [_rightStick layoutStick:PSBox(l.rightStick.x, l.rightStick.y, l.rightStick.w, l.rightStick.h)];
}

- (void)stickDidChange {
    [self publishState];
}

- (void)publishState {
#ifdef PS_AOT
    if (!_active) return;
    if (self.hidden) {
        PSAOTSetGamepad(1, 0, 0, 0, 0, 0, 0, 0);
        return;
    }
    uint16_t buttons = _touchButtons;
    uint8_t lt = _touchLT, rt = _touchRT;
    float flx = [_leftStick axisX], fly = [_leftStick axisY];
    float frx = [_rightStick axisX], fry = [_rightStick axisY];
    GCExtendedGamepad *gp = _boundController.extendedGamepad;
    if (gp) {
        for (unsigned i = 0; i < PS_BTN_COUNT; ++i) {
            if (kPadButtons[i].trigger) {
                uint8_t level = trigToU8(_hardwareValues[i]);
                uint8_t *trigger = kPadButtons[i].trigger == 1 ? &lt : &rt;
                if (level > *trigger) *trigger = level;
            } else if (_hardwareValues[i]) {
                buttons |= kPadButtons[i].mask;
            }
        }
        pickStick(flx, fly, gp.leftThumbstick.xAxis.value, gp.leftThumbstick.yAxis.value, &flx, &fly);
        pickStick(frx, fry, gp.rightThumbstick.xAxis.value, gp.rightThumbstick.yAxis.value, &frx, &fry);
    }
    PSAOTSetGamepad(1, buttons, lt, rt,
                    axisToS16(flx), axisToS16(fly), axisToS16(frx), axisToS16(fry));
#endif
}

- (void)startPolling {
    if (_active) return;
    _active = 1;
    [self controllersChanged:nil];
}

- (void)stopPolling {
    if (!_active) return;
    _active = 0;
    [self unbindHardwareController];
    [self resetTouchInputs];
#ifdef PS_AOT
    PSAOTSetGamepad(0, 0, 0, 0, 0, 0, 0, 0);
#endif
}
@end
