#import "Gamepad.h"
#import "UITheme.h"
#include <stdint.h>
#ifdef PS_AOT
#include "recomp_ios.h"
#endif

#if !__has_include(<UIKit/UIKit.h>)
@interface NSArray (PSGamepad)
@property(readonly) NSUInteger count;
- (id)objectAtIndex:(NSUInteger)index;
@end

@interface NSSet : NSObject
- (id)anyObject;
- (BOOL)containsObject:(id)anObject;
- (NSArray *)allObjects;
@end
#endif

#if __has_include(<GameController/GameController.h>)
#import <GameController/GameController.h>
#else
extern NSString *const GCControllerDidConnectNotification;
extern NSString *const GCControllerDidDisconnectNotification;
@class GCExtendedGamepad;
typedef void (^GCExtendedGamepadValueChangedHandler)(GCExtendedGamepad *gamepad, id element);
@interface GCControllerButtonInput : NSObject
@property(readonly) float value;
@property(readonly, getter=isPressed) BOOL pressed;
@end
@interface GCControllerDirectionPad : NSObject
@property(readonly) GCControllerButtonInput *up;
@property(readonly) GCControllerButtonInput *down;
@property(readonly) GCControllerButtonInput *left;
@property(readonly) GCControllerButtonInput *right;
@property(readonly) GCControllerButtonInput *xAxis;
@property(readonly) GCControllerButtonInput *yAxis;
@end
@interface GCExtendedGamepad : NSObject
@property(copy) GCExtendedGamepadValueChangedHandler valueChangedHandler;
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

enum { PS_BTN_COUNT = 16, PS_MAX_TOUCHES = 10 };

static const struct {
    const char *label;
    const char *symbol;
    uint16_t mask;
    uint8_t trigger; // 1 = LT, 2 = RT
} kPadButtons[PS_BTN_COUNT] = {
    { 0,       "chevron.up",    PS_PAD_UP,    0 },
    { 0,       "chevron.down",  PS_PAD_DOWN,  0 },
    { 0,       "chevron.left",  PS_PAD_LEFT,  0 },
    { 0,       "chevron.right", PS_PAD_RIGHT, 0 },
    { "A",     0,               PS_PAD_A,     0 },
    { "B",     0,               PS_PAD_B,     0 },
    { "X",     0,               PS_PAD_X,     0 },
    { "Y",     0,               PS_PAD_Y,     0 },
    { "LB",    0,               PS_PAD_LB,    0 },
    { "RB",    0,               PS_PAD_RB,    0 },
    { "LT",    0,               0,            1 },
    { "RT",    0,               0,            2 },
    { "BACK",  0,               PS_PAD_BACK,  0 },
    { "START", 0,               PS_PAD_START, 0 },
    { "L3",    0,               PS_PAD_L3,    0 },
    { "R3",    0,               PS_PAD_R3,    0 },
};

static BOOL pointInRectPad(CGPoint p, CGRect r, double pad) {
    return p.x >= r.origin.x - pad && p.x <= r.origin.x + r.size.width + pad &&
           p.y >= r.origin.y - pad && p.y <= r.origin.y + r.size.height + pad;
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

@protocol PSThumbstickDelegate
- (void)stickDidChange;
@end

// Virtual circular Liquid Glass thumbstick tracking a single UITouch independently.
@interface PSThumbstickView : UIView {
    UIVisualEffectView *_well;
    UIVisualEffectView *_knob;
    UILabel *_tag;
    UITouch *_activeTouch;
    __weak id<PSThumbstickDelegate> _owner;
    float _axisX;
    float _axisY;
}
- (instancetype)initWithTag:(const char *)label owner:(id<PSThumbstickDelegate>)owner;
- (float)axisX;
- (float)axisY;
- (void)resetStick;
- (void)layoutStick:(CGRect)rect;
@end

@implementation PSThumbstickView

- (instancetype)initWithTag:(const char *)label owner:(id<PSThumbstickDelegate>)owner {
    self = [super initWithFrame:(CGRect){{0, 0}, {100, 100}}];
    if (!self) return nil;
    _owner = owner;
    self.multipleTouchEnabled = 0;
    self.backgroundColor = [UIColor clearColor];

    _well = PSMakeGlassView(PSGlassStyleClear, 1, nil);
    _well.userInteractionEnabled = 0;
    [self addSubview:_well];

    _tag = [UILabel new];
    _tag.text = [NSString stringWithUTF8String:label];
    _tag.textColor = PSInkAlpha(PS_COLOR_BRIGHT, 0.55);
    _tag.font = [UIFont systemFontOfSize:13 weight:0.6];
    _tag.textAlignment = NSTextAlignmentCenter;
    _tag.userInteractionEnabled = 0;
    [_well.contentView addSubview:_tag];

    _knob = PSMakeGlassView(PSGlassStyleRegular, 0, PSInkAlpha(PS_COLOR_BRIGHT, 0.14));
    _knob.userInteractionEnabled = 0;
    [self addSubview:_knob];
    return self;
}

- (float)axisX { return _axisX; }
- (float)axisY { return _axisY; }

- (void)positionKnob {
    CGRect b = self.bounds;
    double size = b.size.width < b.size.height ? b.size.width : b.size.height;
    double knobSize = size * 0.44;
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
    double size = rect.size.width < rect.size.height ? rect.size.width : rect.size.height;
    _well.frame = (CGRect){{0, 0}, rect.size};
    PSSetCapsuleCorners(_well, size * 0.5);
    _tag.frame = (CGRect){{0, (rect.size.height - 18.0) * 0.5}, {rect.size.width, 18.0}};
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
    double dy = -(pt.y - b.size.height * 0.5) / maxR; // negate for XInput +Y = up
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
    _knob.effect = PSMakeGlassEffect(PSGlassStyleRegular, 0, PSInkAlpha(PS_COLOR_BRIGHT, 0.14));
    [self positionKnob];
    if (wasActive) [self notifyOwner];
}

- (void)touchesBegan:(NSSet *)touches withEvent:(id)event {
    (void)event;
    if (_activeTouch) return;
    UITouch *t = [touches anyObject];
    if (!t) return;
    _activeTouch = t;
    _knob.effect = PSMakeGlassEffect(PSGlassStyleRegular, 0, PSInkAlpha(PS_COLOR_GOLD, 0.45));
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
@end

@implementation PSGamepadOverlay {
    UIView *_touchLayer;
    UIButton *_btns[PS_BTN_COUNT];
    PSThumbstickView *_leftStick;
    PSThumbstickView *_rightStick;
    UITouch *_touchIds[PS_MAX_TOUCHES];
    int8_t _touchBtn[PS_MAX_TOUCHES];
    uint16_t _touchButtons;
    uint8_t _touchLT, _touchRT;
    GCController *_boundController;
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

    UIColor *fg = PSInk(PS_COLOR_BRIGHT);
    for (unsigned i = 0; i < PS_BTN_COUNT; i++) {
        NSString *title = kPadButtons[i].label ? [NSString stringWithUTF8String:kPadButtons[i].label] : nil;
        NSString *sym = kPadButtons[i].symbol ? [NSString stringWithUTF8String:kPadButtons[i].symbol] : nil;
        UIColor *bgFallback = PSHasLiquidGlass() ? nil : PSInkAlpha(0x202833, 0.72);
        UIButton *b = PSMakeGlassButton(title, sym, 0, 1, bgFallback, fg, nil, (SEL)0);
        // Handle all button touches directly on PSGamepadOverlay so thumb-rolling across
        // D-pad / face buttons, slide-off release, and multi-finger holds have zero UIButton lag.
        b.userInteractionEnabled = 0;
        [_touchLayer addSubview:b];
        _btns[i] = b;
    }
    _leftStick = [[PSThumbstickView alloc] initWithTag:"L" owner:self];
    _rightStick = [[PSThumbstickView alloc] initWithTag:"R" owner:self];
    [_touchLayer addSubview:_leftStick];
    [_touchLayer addSubview:_rightStick];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(controllersChanged:) name:GCControllerDidConnectNotification object:nil];
    [nc addObserver:self selector:@selector(controllersChanged:) name:GCControllerDidDisconnectNotification object:nil];
    _hwConnected = [GCController controllers].firstObject != nil;
    [self refreshVisibility];
    return self;
}

- (void)unbindHardwareController {
    if (_boundController) {
        _boundController.extendedGamepad.valueChangedHandler = nil;
        _boundController = nil;
    }
}

- (void)bindHardwareController {
    GCController *ctrl = [GCController controllers].firstObject;
    if (ctrl == _boundController) {
        if (_active && ctrl.extendedGamepad && !ctrl.extendedGamepad.valueChangedHandler) {
            __weak PSGamepadOverlay *weakSelf = self;
            ctrl.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad *gp, id element) {
                (void)gp; (void)element;
                PSGamepadOverlay *strong = weakSelf;
                if (strong) [strong publishState];
            };
        }
        return;
    }
    [self unbindHardwareController];
    _boundController = ctrl;
    if (_active && ctrl.extendedGamepad) {
        __weak PSGamepadOverlay *weakSelf = self;
        ctrl.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad *gp, id element) {
            (void)gp; (void)element;
            PSGamepadOverlay *strong = weakSelf;
            if (strong) [strong publishState];
        };
    }
}

- (void)dealloc {
    [self unbindHardwareController];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (int)buttonIndexAtPoint:(CGPoint)pt current:(int)curIdx {
    if (_touchLayer.hidden) return -1;
    // 1) Check exact button rects first (closest center wins if touching a seam).
    int best = -1;
    double bestDist2 = 1e18;
    for (int i = 0; i < PS_BTN_COUNT; i++) {
        CGRect f = _btns[i].frame;
        if (!pointInRectPad(pt, f, 0.0)) continue;
        double cx = f.origin.x + f.size.width * 0.5;
        double cy = f.origin.y + f.size.height * 0.5;
        double d2 = (pt.x - cx) * (pt.x - cx) + (pt.y - cy) * (pt.y - cy);
        if (d2 < bestDist2) { bestDist2 = d2; best = i; }
    }
    if (best >= 0) return best;

    // 2) Small hysteresis margin for the currently held button so thumb wobble during
    //    a sprint/block hold doesn't drop the press unless the thumb genuinely leaves.
    if (curIdx >= 0 && curIdx < PS_BTN_COUNT && pointInRectPad(pt, _btns[curIdx].frame, 10.0)) {
        return curIdx;
    }

    // 3) Modest outer touch slop for initial/rolled presses near a button edge.
    for (int i = 0; i < PS_BTN_COUNT; i++) {
        CGRect f = _btns[i].frame;
        if (!pointInRectPad(pt, f, 6.0)) continue;
        double cx = f.origin.x + f.size.width * 0.5;
        double cy = f.origin.y + f.size.height * 0.5;
        double d2 = (pt.x - cx) * (pt.x - cx) + (pt.y - cy) * (pt.y - cy);
        if (d2 < bestDist2) { bestDist2 = d2; best = i; }
    }
    return best;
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
        UITouch *t = [list objectAtIndex:k];
        int idx = [self buttonIndexAtPoint:[t locationInView:_touchLayer] current:-1];
        if (idx < 0) continue;
        for (unsigned s = 0; s < PS_MAX_TOUCHES; s++) {
            if (!_touchIds[s]) {
                _touchIds[s] = t;
                _touchBtn[s] = (int8_t)idx;
                PSHapticImpact(idx >= 8 ? PSImpactMedium : PSImpactLight);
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
        UITouch *t = [list objectAtIndex:k];
        for (unsigned s = 0; s < PS_MAX_TOUCHES; s++) {
            if (_touchIds[s] != t) continue;
            int prev = _touchBtn[s];
            int next = [self buttonIndexAtPoint:[t locationInView:_touchLayer] current:prev];
            if (next != prev) {
                _touchBtn[s] = (int8_t)next;
                if (next >= 0) PSHapticImpact(next >= 8 ? PSImpactMedium : PSImpactLight);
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
        UITouch *t = [list objectAtIndex:k];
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

- (BOOL)hardwareControllerConnected {
    return _hwConnected;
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
    BOOL nowConn = [GCController controllers].firstObject != nil;
    if (nowConn != _hwConnected) {
        _hwConnected = nowConn;
        if (nowConn) _manualOverride = 0; // auto-hide when a hardware pad is plugged in
        [self refreshVisibility];
    }
    [self bindHardwareController];
    if (_active) [self publishState];
}

- (void)layoutForBounds:(CGRect)bounds safe:(UIEdgeInsets)safe {
    self.frame = bounds;
    _touchLayer.frame = self.bounds;
    double w = bounds.size.width, h = bounds.size.height;
    if (w < 240 || h < 200) return;

    double pad = 12.0;
    double left = safe.left + pad;
    double right = w - safe.right - pad;
    double bottom = h - safe.bottom - 10.0;
    double gap = 6.0;

    if (h >= w) {
        // Portrait layout: game 16:9 viewport sits above; controller occupies the lower area.
        double stick = w < 380 ? 104.0 : 118.0;
        double fs = w < 380 ? 44.0 : 48.0;
        double ds = w < 380 ? 38.0 : 42.0;
        double shH = 36.0;
        double rowGap = 14.0;

        double row2H = stick > (3.0 * ds + 2.0 * gap) ? stick : (3.0 * ds + 2.0 * gap);
        double row1H = (3.0 * fs + 2.0 * gap) > stick ? (3.0 * fs + 2.0 * gap) : stick;

        double row2Top = bottom - row2H;
        double row1Top = row2Top - rowGap - row1H;
        double row0Top = row1Top - rowGap - shH;
        double minTop = safe.top + 54.0 + (w * 9.0 / 16.0) + 6.0;
        if (row0Top < minTop) {
            double shift = minTop - row0Top;
            row0Top += shift;
            row1Top += shift * 0.5;
        }

        // Row 0: LB, LT | BACK, START | RT, RB
        double shW = w < 380 ? 50.0 : 56.0;
        double midW = w < 380 ? 58.0 : 64.0;
        _btns[8].frame  = (CGRect){{left, row0Top}, {shW, shH}};                                  // LB
        _btns[10].frame = (CGRect){{left + shW + gap, row0Top}, {shW, shH}};                      // LT
        _btns[12].frame = (CGRect){{w * 0.5 - midW - 4.0, row0Top}, {midW, shH}};                 // BACK
        _btns[13].frame = (CGRect){{w * 0.5 + 4.0, row0Top}, {midW, shH}};                        // START
        _btns[11].frame = (CGRect){{right - 2.0 * shW - gap, row0Top}, {shW, shH}};               // RT
        _btns[9].frame  = (CGRect){{right - shW, row0Top}, {shW, shH}};                           // RB

        // Row 1: Left Analog Stick (movement) on left, Face Buttons (A/B/X/Y) on right
        double lStickY = row1Top + (row1H - stick) * 0.5;
        [_leftStick layoutStick:(CGRect){{left + 4.0, lStickY}, {stick, stick}}];

        double step = fs * 0.90;
        double fcx = right - step - fs * 0.5 - 4.0;
        double fcy = row1Top + row1H * 0.5;
        _btns[4].frame = (CGRect){{fcx - fs * 0.5, fcy + step - fs * 0.5}, {fs, fs}};             // A
        _btns[5].frame = (CGRect){{fcx + step - fs * 0.5, fcy - fs * 0.5}, {fs, fs}};             // B
        _btns[6].frame = (CGRect){{fcx - step - fs * 0.5, fcy - fs * 0.5}, {fs, fs}};             // X
        _btns[7].frame = (CGRect){{fcx - fs * 0.5, fcy - step - fs * 0.5}, {fs, fs}};             // Y

        // Row 2: D-pad on left, L3/R3 center, Right Analog Stick (camera) on right
        double dstep = ds * 0.96;
        double dcx = left + dstep + ds * 0.5 + 2.0;
        double dcy = row2Top + row2H * 0.5;
        _btns[0].frame = (CGRect){{dcx - ds * 0.5, dcy - dstep - ds * 0.5}, {ds, ds}};            // UP
        _btns[1].frame = (CGRect){{dcx - ds * 0.5, dcy + dstep - ds * 0.5}, {ds, ds}};            // DOWN
        _btns[2].frame = (CGRect){{dcx - dstep - ds * 0.5, dcy - ds * 0.5}, {ds, ds}};            // LEFT
        _btns[3].frame = (CGRect){{dcx + dstep - ds * 0.5, dcy - ds * 0.5}, {ds, ds}};            // RIGHT

        double rStickY = row2Top + (row2H - stick) * 0.5;
        [_rightStick layoutStick:(CGRect){{right - stick - 4.0, rStickY}, {stick, stick}}];

        double lrW = 50.0, lrH = 34.0;
        double midX = (dcx + dstep + ds * 0.5 + right - stick - 4.0) * 0.5;
        double midY = row2Top + row2H * 0.5;
        _btns[14].frame = (CGRect){{midX - lrW * 0.5, midY - lrH - 6.0}, {lrW, lrH}};             // L3
        _btns[15].frame = (CGRect){{midX - lrW * 0.5, midY + 6.0}, {lrW, lrH}};                   // R3
    } else {
        // Landscape layout: zero-overlap thumb zones on both flanks, unobstructed 16:9 center.
        BOOL compactH = h < 390.0;
        double stick  = compactH ? 92.0 : 102.0;
        double rstick = compactH ? 86.0 : 94.0;
        double fs     = compactH ? 40.0 : 44.0;
        double ds     = compactH ? 32.0 : 36.0;
        double shW    = 58.0, shH = 34.0;
        double shY    = safe.top + 12.0;

        // Top shoulders & triggers
        _btns[8].frame  = (CGRect){{left, shY}, {shW, shH}};                                      // LB
        _btns[10].frame = (CGRect){{left + shW + gap, shY}, {shW, shH}};                          // LT
        _btns[9].frame  = (CGRect){{right - shW, shY}, {shW, shH}};                               // RB
        _btns[11].frame = (CGRect){{right - 2.0 * shW - gap, shY}, {shW, shH}};                   // RT

        // Left flank: D-pad upper-left, Left Analog Stick (movement) lower-left
        double dstep = ds * 0.94;
        double dcx = left + dstep + ds * 0.5 + 2.0;
        double dcy = shY + shH + 12.0 + dstep + ds * 0.5;
        _btns[0].frame = (CGRect){{dcx - ds * 0.5, dcy - dstep - ds * 0.5}, {ds, ds}};            // UP
        _btns[1].frame = (CGRect){{dcx - ds * 0.5, dcy + dstep - ds * 0.5}, {ds, ds}};            // DOWN
        _btns[2].frame = (CGRect){{dcx - dstep - ds * 0.5, dcy - ds * 0.5}, {ds, ds}};            // LEFT
        _btns[3].frame = (CGRect){{dcx + dstep - ds * 0.5, dcy - ds * 0.5}, {ds, ds}};            // RIGHT

        [_leftStick layoutStick:(CGRect){{left + 4.0, bottom - stick - 8.0}, {stick, stick}}];

        // Right flank: Face Diamond (A/B/X/Y) upper-right, Right Analog Stick (camera) lower-right
        double fstep = fs * 0.86;
        double fcx = right - fstep - fs * 0.5 - 4.0;
        double fcy = shY + shH + 10.0 + fstep + fs * 0.5;
        _btns[4].frame = (CGRect){{fcx - fs * 0.5, fcy + fstep - fs * 0.5}, {fs, fs}};            // A
        _btns[5].frame = (CGRect){{fcx + fstep - fs * 0.5, fcy - fs * 0.5}, {fs, fs}};            // B
        _btns[6].frame = (CGRect){{fcx - fstep - fs * 0.5, fcy - fs * 0.5}, {fs, fs}};            // X
        _btns[7].frame = (CGRect){{fcx - fs * 0.5, fcy - fstep - fs * 0.5}, {fs, fs}};            // Y

        [_rightStick layoutStick:(CGRect){{right - rstick - 6.0, bottom - rstick - 6.0}, {rstick, rstick}}];

        // Bottom center pill row: L3, BACK, START, R3
        double midW = 54.0, midH = 30.0, midY = bottom - midH;
        double span = 4.0 * midW + 3.0 * 8.0;
        double mx = (w - span) * 0.5;
        _btns[14].frame = (CGRect){{mx, midY}, {midW, midH}};                                     // L3
        _btns[12].frame = (CGRect){{mx + midW + 8.0, midY}, {midW, midH}};                        // BACK
        _btns[13].frame = (CGRect){{mx + 2.0 * (midW + 8.0), midY}, {midW, midH}};                // START
        _btns[15].frame = (CGRect){{mx + 3.0 * (midW + 8.0), midY}, {midW, midH}};                // R3
    }
}

- (void)stickDidChange {
    [self publishState];
}

- (void)publishState {
#ifdef PS_AOT
    if (!_active) return;
    uint16_t buttons = _touchButtons;
    uint8_t lt = _touchLT, rt = _touchRT;
    float flx = [_leftStick axisX], fly = [_leftStick axisY];
    float frx = [_rightStick axisX], fry = [_rightStick axisY];
    GCController *ctrl = [GCController controllers].firstObject;
    GCExtendedGamepad *gp = ctrl ? ctrl.extendedGamepad : nil;
    if ((ctrl != nil) != _hwConnected) {
        _hwConnected = (ctrl != nil);
        if (_hwConnected) _manualOverride = 0;
        [self refreshVisibility];
    }
    if (ctrl != _boundController) [self bindHardwareController];
    if (gp) {
        if (gp.dpad.up.pressed)    buttons |= PS_PAD_UP;
        if (gp.dpad.down.pressed)  buttons |= PS_PAD_DOWN;
        if (gp.dpad.left.pressed)  buttons |= PS_PAD_LEFT;
        if (gp.dpad.right.pressed) buttons |= PS_PAD_RIGHT;
        if (gp.buttonA.pressed)    buttons |= PS_PAD_A;
        if (gp.buttonB.pressed)    buttons |= PS_PAD_B;
        if (gp.buttonX.pressed)    buttons |= PS_PAD_X;
        if (gp.buttonY.pressed)    buttons |= PS_PAD_Y;
        if (gp.leftShoulder.pressed)  buttons |= PS_PAD_LB;
        if (gp.rightShoulder.pressed) buttons |= PS_PAD_RB;
        if (gp.buttonMenu.pressed)    buttons |= PS_PAD_START;
        if (gp.buttonOptions.pressed) buttons |= PS_PAD_BACK;
        if (gp.leftThumbstickButton.pressed)  buttons |= PS_PAD_L3;
        if (gp.rightThumbstickButton.pressed) buttons |= PS_PAD_R3;
        uint8_t hlt = trigToU8(gp.leftTrigger.value);
        uint8_t hrt = trigToU8(gp.rightTrigger.value);
        if (hlt > lt) lt = hlt;
        if (hrt > rt) rt = hrt;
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
    [self bindHardwareController];
    [self publishState];
}

- (void)stopPolling {
    _active = 0;
    [self unbindHardwareController];
    [self resetTouchInputs];
#ifdef PS_AOT
    PSAOTSetGamepad(0, 0, 0, 0, 0, 0, 0, 0);
#endif
}
@end
