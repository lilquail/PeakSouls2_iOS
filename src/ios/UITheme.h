#pragma once
#import "Platform.h"
#include "render_size.h"

// Shared UI theme colors, geometry helpers, iOS 26+ Liquid Glass runtime helpers,
// and user preferences for native iOS screens.
enum {
    PS_COLOR_PAPER  = 0x101419,
    PS_COLOR_CARD   = 0x1a2029,
    PS_COLOR_BRIGHT = 0xf5f2ea,
    PS_COLOR_QUIET  = 0xadb7c1,
    PS_COLOR_GOLD   = 0xffbe66,
    PS_COLOR_GOOD   = 0x72e0af,
    PS_COLOR_BAD    = 0xff9078,
};

enum {
    PSGlassStyleRegular   = 0,  // UIGlassEffectStyleRegular
    PSGlassStyleClear     = 1,  // UIGlassEffectStyleClear
    PSBlurDarkThin        = 16, // UIBlurEffectStyleSystemUltraThinMaterialDark
    PSBlurDarkRegular     = 18, // UIBlurEffectStyleSystemMaterialDark
    PSCornerStyleFixed    = 0,  // UIButtonConfigurationCornerStyleFixed
    PSCornerStyleLarge    = 3,  // UIButtonConfigurationCornerStyleLarge
    PSCornerStyleCapsule  = 4,  // UIButtonConfigurationCornerStyleCapsule
    PSImpactLight         = 0,  // UIImpactFeedbackStyleLight
    PSImpactMedium        = 1,  // UIImpactFeedbackStyleMedium
};

// Typed ObjC runtime declarations for iOS 16+ / iOS 26+ classes resolved via NSClassFromString.
@protocol PSGlassEffectProto
+ (id)effectWithStyle:(NSInteger)style;
- (void)setInteractive:(BOOL)interactive;
- (void)setTintColor:(UIColor *)color;
@end

@protocol PSGlassContainerProto
- (void)setSpacing:(CGFloat)spacing;
@end

@protocol PSCornerRadiusProto
+ (id)fixedRadius:(CGFloat)radius;
@end

@protocol PSCornerConfigProto
+ (id)capsuleConfiguration;
+ (id)configurationWithRadius:(id)radius;
@end

@protocol PSGeoPrefIOSProto
- (id)initWithInterfaceOrientations:(NSUInteger)interfaceOrientations;
@end

static inline UIColor *PSInk(unsigned rgb) {
    return [UIColor colorWithRed:(rgb >> 16) / 255.0
                           green:((rgb >> 8) & 255) / 255.0
                            blue:(rgb & 255) / 255.0
                           alpha:1];
}

static inline UIColor *PSInkAlpha(unsigned rgb, double alpha) {
    return [UIColor colorWithRed:(rgb >> 16) / 255.0
                           green:((rgb >> 8) & 255) / 255.0
                            blue:(rgb & 255) / 255.0
                           alpha:alpha];
}

static inline CGRect PSBox(double x, double y, double w, double h) {
    return (CGRect){{x, y}, {w, h}};
}

static inline BOOL PSHasLiquidGlass(void) {
    return NSClassFromString(@"UIGlassEffect") != nil;
}

static inline void PSSetCapsuleCorners(UIView *view, double fallbackRadius) {
    if (!view) return;
    Class cc = NSClassFromString(@"UICornerConfiguration");
    if (cc && [cc respondsToSelector:@selector(capsuleConfiguration)] &&
        [view respondsToSelector:@selector(setCornerConfiguration:)]) {
        view.cornerConfiguration = [(id<PSCornerConfigProto>)cc capsuleConfiguration];
    } else {
        view.layer.cornerRadius = fallbackRadius;
        view.clipsToBounds = 1;
    }
}

static inline void PSSetRoundedCorners(UIView *view, double radius) {
    if (!view) return;
    Class cc = NSClassFromString(@"UICornerConfiguration");
    Class cr = NSClassFromString(@"UICornerRadius");
    if (cc && cr && [cr respondsToSelector:@selector(fixedRadius:)] &&
        [cc respondsToSelector:@selector(configurationWithRadius:)] &&
        [view respondsToSelector:@selector(setCornerConfiguration:)]) {
        id r = [(id<PSCornerRadiusProto>)cr fixedRadius:radius];
        view.cornerConfiguration = [(id<PSCornerConfigProto>)cc configurationWithRadius:r];
    } else {
        view.layer.cornerRadius = radius;
        view.clipsToBounds = 1;
    }
}

static inline UIVisualEffect *PSMakeGlassEffect(NSInteger style, BOOL interactive, UIColor *tint) {
    Class glassCls = NSClassFromString(@"UIGlassEffect");
    if (glassCls && [glassCls respondsToSelector:@selector(effectWithStyle:)]) {
        id ge = [(id<PSGlassEffectProto>)glassCls effectWithStyle:style];
        if (ge) {
            if (interactive && [ge respondsToSelector:@selector(setInteractive:)])
                [(id<PSGlassEffectProto>)ge setInteractive:1];
            if (tint && [ge respondsToSelector:@selector(setTintColor:)])
                [(id<PSGlassEffectProto>)ge setTintColor:tint];
            return (UIVisualEffect *)ge;
        }
    }
    return [UIBlurEffect effectWithStyle:(style == PSGlassStyleClear ? PSBlurDarkThin : PSBlurDarkRegular)];
}

static inline UIVisualEffectView *PSMakeGlassView(NSInteger style, BOOL interactive, UIColor *tint) {
    return [[UIVisualEffectView alloc] initWithEffect:PSMakeGlassEffect(style, interactive, tint)];
}

// Coalesces child UIGlassEffect views into a single compositing pass on iOS 26+.
static inline UIVisualEffectView *PSMakeGlassContainer(double spacing) {
    Class ctrCls = NSClassFromString(@"UIGlassContainerEffect");
    UIVisualEffect *effect = nil;
    if (ctrCls) {
        id ce = [ctrCls new];
        if (ce) {
            if (spacing > 0 && [ce respondsToSelector:@selector(setSpacing:)])
                [(id<PSGlassContainerProto>)ce setSpacing:spacing];
            effect = (UIVisualEffect *)ce;
        }
    }
    return [[UIVisualEffectView alloc] initWithEffect:effect];
}

static inline UIButtonConfiguration *PSGlassButtonConfig(NSString *title, NSString *sfSymbol,
                                                         BOOL prominent, BOOL clearStyle,
                                                         UIColor *bgTint, UIColor *fgTint) {
    UIButtonConfiguration *cfg = nil;
    if (prominent && clearStyle && [UIButtonConfiguration respondsToSelector:@selector(prominentClearGlassButtonConfiguration)]) {
        cfg = [UIButtonConfiguration prominentClearGlassButtonConfiguration];
    } else if (prominent && [UIButtonConfiguration respondsToSelector:@selector(prominentGlassButtonConfiguration)]) {
        cfg = [UIButtonConfiguration prominentGlassButtonConfiguration];
    } else if (clearStyle && [UIButtonConfiguration respondsToSelector:@selector(clearGlassButtonConfiguration)]) {
        cfg = [UIButtonConfiguration clearGlassButtonConfiguration];
    } else if ([UIButtonConfiguration respondsToSelector:@selector(glassButtonConfiguration)]) {
        cfg = [UIButtonConfiguration glassButtonConfiguration];
    } else {
        cfg = prominent ? [UIButtonConfiguration filledButtonConfiguration]
                        : [UIButtonConfiguration grayButtonConfiguration];
    }
    cfg.title = title;
    if (sfSymbol) {
        UIImage *img = [UIImage systemImageNamed:sfSymbol];
        if (img) cfg.image = img;
    }
    if (title.length && sfSymbol.length) cfg.imagePadding = 7.0;
    if (bgTint) cfg.baseBackgroundColor = bgTint;
    if (fgTint) cfg.baseForegroundColor = fgTint;
    cfg.cornerStyle = PSCornerStyleCapsule;
    return cfg;
}

static inline UIButton *PSMakeGlassButton(NSString *title, NSString *sfSymbol,
                                          BOOL prominent, BOOL clearStyle,
                                          UIColor *bgTint, UIColor *fgTint,
                                          id target, SEL action) {
    UIButtonConfiguration *cfg = PSGlassButtonConfig(title, sfSymbol, prominent, clearStyle, bgTint, fgTint);
    UIButton *btn = [UIButton buttonWithConfiguration:cfg primaryAction:nil];
    if (target && action) [btn addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
    return btn;
}

// Persistent user preferences (safe defaults when keys are unset).
static inline BOOL PSPrefBool(NSString *key, BOOL fallback) {
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    return [ud objectForKey:key] ? [ud boolForKey:key] : fallback;
}
static inline void PSPrefSetBool(NSString *key, BOOL value) {
    [[NSUserDefaults standardUserDefaults] setBool:value forKey:key];
}

static inline BOOL PSPrefLandscapeGame(void) { return PSPrefBool(@"PSPrefLandscapeGame", 1); }
static inline BOOL PSPrefAspectFill(void)    { return PSPrefBool(@"PSPrefAspectFill", 0); }
static inline unsigned PSPrefViewport(void) {
    if (PSPrefBool(@"PSPrefUltrawide", 0)) return PS_WIDE;
    return PSPrefAspectFill() ? PS_FILL : PS_FIT;
}
static inline unsigned PSPrefRenderScale(void) {
    NSInteger i = [[NSUserDefaults standardUserDefaults] integerForKey:@"PSPrefRenderScale"];
    return i >= 0 && i < PS_SCALE_COUNT ? (unsigned)i : PS_720P;
}
static inline PSRenderSize PSSelectedRenderSize(UIView *view) {
    // The launcher can still be portrait when a landscape game starts.
    CGSize px = view.window.windowScene.screen.nativeBounds.size;
    return PSChooseRenderSize((unsigned)px.width, (unsigned)px.height, PSPrefLandscapeGame(),
                              PSPrefViewport(), PSPrefRenderScale());
}
static inline BOOL PSPrefAutoHidePad(void)   { return PSPrefBool(@"PSPrefAutoHidePad", 1); }
static inline BOOL PSPrefHaptics(void)       { return PSPrefBool(@"PSPrefHaptics", 1); }

static inline void PSHapticImpact(NSInteger style) {
    if (!PSPrefHaptics()) return;
    UIImpactFeedbackGenerator *gen = [[UIImpactFeedbackGenerator alloc] initWithStyle:style];
    [gen impactOccurred];
}
