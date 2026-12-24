#pragma once
#import "Platform.h"
#include "render_size.h"

// Shared Dark Souls II: Scholar of the First Sin palette (hammered pewter/iron
// frames, steel-blue menu header sheen, smoked obsidian stone, SotFS ember glow,
// HP crimson & Stamina moss accents), typography, and preferences.
enum {
    PS_COLOR_PAPER     = 0x090908, // pitch charcoal obsidian
    PS_COLOR_CARD      = 0x141311, // smoked dark stone plate
    PS_COLOR_STEEL     = 0x2b3d4e, // DS2 menu header steel-blue sheen
    PS_COLOR_IRON      = 0x7b786f, // hammered aged iron / pewter border
    PS_COLOR_IRON_HI   = 0xb7b2a4, // burnished silver-iron corner highlight
    PS_COLOR_IRON_LO   = 0x3b3934, // recessed iron inner line
    PS_COLOR_BRIGHT    = 0xece6d8, // warm parchment white
    PS_COLOR_QUIET     = 0x9f9b8f, // weathered stone gray
    PS_COLOR_GOLD      = 0xd69b54, // SotFS ember / torchlight gold
    PS_COLOR_GOLD_HI   = 0xf4d8a2, // candlelit highlight
    PS_COLOR_BRONZE    = 0x7b786f, // alias to hammered iron for frame consistency
    PS_COLOR_BRONZE_LO = 0x3b3934,
    PS_COLOR_CRIMSON   = 0x9a3d34, // DS2 HP bar & active medallion crimson
    PS_COLOR_GOOD      = 0x629660, // DS2 stamina bar moss-emerald
    PS_COLOR_BAD       = 0xc25042, // DS2 crimson warning/error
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

static inline BOOL PSPointInRect(CGPoint p, CGRect r) {
    return p.x >= r.origin.x && p.x <= r.origin.x + r.size.width &&
           p.y >= r.origin.y && p.y <= r.origin.y + r.size.height;
}

// DS2-style serif typography backed by bundled Cinzel & EB Garamond (SIL OFL),
// falling back gracefully to iOS Baskerville / system fonts if ever absent.
static inline UIFont *PSResolveFont(NSString *const *names, unsigned count, double size, double fallbackWeight) {
    for (unsigned i = 0; i < count; ++i) {
        UIFont *f = [UIFont fontWithName:names[i] size:size];
        if (f) return f;
    }
    return [UIFont systemFontOfSize:size weight:fallbackWeight];
}

static inline UIFont *PSFontTitle(double size) {
    NSString *names[] = {@"CinzelRoman-Bold", @"Cinzel-Regular", @"Baskerville-SemiBold"};
    return PSResolveFont(names, 3, size, 0.56);
}

static inline UIFont *PSFontTitleRegular(double size) {
    NSString *names[] = {@"Cinzel-Regular", @"CinzelRoman-Regular", @"Baskerville"};
    return PSResolveFont(names, 3, size, 0.32);
}

static inline UIFont *PSFontBody(double size) {
    NSString *names[] = {@"EBGaramond-Regular", @"Baskerville"};
    return PSResolveFont(names, 2, size, 0.0);
}

static inline UIFont *PSFontBodyMedium(double size) {
    NSString *names[] = {@"EBGaramond-Medium", @"EBGaramond-Regular", @"Baskerville"};
    return PSResolveFont(names, 3, size, 0.25);
}

static inline UIFont *PSFontBodyBold(double size) {
    NSString *names[] = {@"EBGaramond-SemiBold", @"EBGaramond-Bold", @"Baskerville-SemiBold"};
    return PSResolveFont(names, 3, size, 0.45);
}

static inline void PSSetTrackedText(UILabel *label, NSString *text, UIFont *font,
                                    unsigned rgb, double kern) {
    if (!label) return;
    if (!text.length) {
        label.attributedText = nil;
        label.text = nil;
        return;
    }
    UIFont *useFont = font ?: PSFontBody(16);
    UIColor *color = PSInk(rgb);
    if (kern != 0.0) {
        id keys[3] = {NSFontAttributeName, NSForegroundColorAttributeName, NSKernAttributeName};
        id vals[3] = {useFont, color, [NSNumber numberWithDouble:kern]};
        NSDictionary *attrs = [NSDictionary dictionaryWithObjects:vals forKeys:keys count:3];
        label.attributedText = [[NSAttributedString alloc] initWithString:text attributes:attrs];
    } else {
        label.attributedText = nil;
        label.font = useFont;
        label.textColor = color;
        label.text = text;
    }
}

static inline void PSApplyTextShadow(UILabel *label, double alpha) {
    if (!label) return;
    label.shadowColor = PSInkAlpha(0x000000, alpha);
    label.shadowOffset = (CGSize){0.0, 1.0};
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

// Flat translucent capsule button for overlays drawn over the live 60 FPS MTKView.
// Avoids UIVisualEffectView/UIGlassEffect backdrop blur passes every frame.
static inline UIButtonConfiguration *PSOverlayButtonConfig(NSString *title, NSString *sfSymbol,
                                                           UIColor *bgTint, UIColor *fgTint) {
    UIButtonConfiguration *cfg = [UIButtonConfiguration filledButtonConfiguration];
    cfg.title = title;
    if (sfSymbol) {
        UIImage *img = [UIImage systemImageNamed:sfSymbol];
        if (img) cfg.image = img;
    }
    if (title.length && sfSymbol.length) cfg.imagePadding = 7.0;
    cfg.baseBackgroundColor = bgTint ?: PSInkAlpha(0x141920, 0.56);
    if (fgTint) cfg.baseForegroundColor = fgTint;
    cfg.cornerStyle = PSCornerStyleCapsule;
    return cfg;
}

static inline UIButton *PSMakeOverlayButton(NSString *title, NSString *sfSymbol,
                                            UIColor *bgTint, UIColor *fgTint,
                                            id target, SEL action) {
    UIButtonConfiguration *cfg = PSOverlayButtonConfig(title, sfSymbol, bgTint, fgTint);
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
    static UIImpactFeedbackGenerator *lightGen, *medGen;
    UIImpactFeedbackGenerator *gen = (style == PSImpactMedium)
        ? (medGen ?: (medGen = [[UIImpactFeedbackGenerator alloc] initWithStyle:PSImpactMedium]))
        : (lightGen ?: (lightGen = [[UIImpactFeedbackGenerator alloc] initWithStyle:PSImpactLight]));
    [gen impactOccurred];
    [gen prepare];
}
