#pragma once
#import "UITheme.h"

// Reusable Dark Souls II-inspired UI components shared across the launcher,
// diagnostics, options sheet, and startup report screens.
typedef enum {
    PSDS2IconNone = 0,
    PSDS2IconBonfire,
    PSDS2IconPlay,
    PSDS2IconGear,
    PSDS2IconDiagnostics,
    PSDS2IconBack,
    PSDS2IconCheck,
    PSDS2IconWarning,
    PSDS2IconFolder,
    PSDS2IconSteam,
    PSDS2IconKey,
    PSDS2IconDownload,
    PSDS2IconPause,
    PSDS2IconCancel,
    PSDS2IconCopy,
    PSDS2IconShare,
    PSDS2IconRefresh,
    PSDS2IconTrash,
    PSDS2IconScroll,
} PSDS2IconKind;

typedef enum {
    PSDS2ButtonPrimary = 0,   // DS2 crimson-ember glow selection bar with burnished iron/gold rules
    PSDS2ButtonSecondary = 1, // hammered-iron notched-corner dark stone plate
    PSDS2ButtonIcon = 2,      // DS2 octagonal iron medallion button
} PSDS2ButtonStyle;

// Draw any custom DS2 vector glyph centered inside rect.
void PSDrawDS2Glyph(CGContextRef ctx, PSDS2IconKind kind, CGRect rect, unsigned rgb, double alpha);
// Draw the atmospheric Dark Souls II mist & ash backdrop.
void PSDrawDS2Vista(CGContextRef ctx, double width, double height);
// Draw a tapered silver/iron/gold horizontal hairline rule.
void PSDrawDS2TaperedRule(CGContextRef ctx, double x, double y, double width,
                          unsigned rgb, double alpha, BOOL diamond);
// Create a shadowed DS2-styled label attached to parent.
UILabel *PSDS2MakeLabel(UIView *parent, UIFont *font, unsigned rgb);
// Style modal UINavigationController bars in DS2 obsidian, steel-blue tint, hammered iron, and serif.
void PSStyleDS2NavigationBar(UINavigationController *nav);

@interface PSDS2GlyphView : UIView
@property PSDS2IconKind kind;
@property unsigned colorRGB;
@property double glyphAlpha;
+ (instancetype)glyph:(PSDS2IconKind)kind color:(unsigned)rgb;
@end

@interface PSDS2Rule : UIView
@property unsigned colorRGB;
@property double ruleAlpha;
@property BOOL showDiamond;
+ (instancetype)ruleWithColor:(unsigned)rgb alpha:(double)alpha diamond:(BOOL)diamond;
@end

// SotFS title-logo horizontal silver hairline & ember glow behind "DARK SOULS II".
@interface PSDS2TitleLine : UIView
@property BOOL centered;
@end

// DS2 menu window plate with hammered-iron notched corners and optional steel-blue top header band.
@interface PSDS2Panel : UIView
@property double fillAlpha;
@property double headerHeight; // > 0 draws DS2's signature steel-blue header bar across the top
+ (instancetype)panelWithFillAlpha:(double)alpha headerHeight:(double)headerHeight;
@end

@interface PSDS2Button : UIControl
@property PSDS2ButtonStyle style;
@property PSDS2IconKind icon;
@property unsigned accentRGB;
@property unsigned titleRGB;
@property(copy) NSString *title;
@property double titleSize;
+ (instancetype)buttonWithStyle:(PSDS2ButtonStyle)style title:(NSString *)title
                           icon:(PSDS2IconKind)icon target:(id)target action:(SEL)action;
- (void)setTitle:(NSString *)title icon:(PSDS2IconKind)icon style:(PSDS2ButtonStyle)style
       accentRGB:(unsigned)accent titleRGB:(unsigned)inkRGB;
@end

// DS2 HP/Stamina-inspired beveled iron-framed meter bar.
@interface PSDS2ProgressBar : UIView
@property unsigned fillRGB;
- (void)setSteps:(unsigned)count completed:(unsigned)completed;
- (void)setFraction:(double)fraction;
@end

// DS2 Player Status-style section heading ("Attributes", "Display") with iron rule & steel glint.
@interface PSDS2SectionHeader : UIView
+ (instancetype)headerWithTitle:(NSString *)title;
@end

@interface PSDS2SegmentedControl : UIControl
@property NSInteger selectedSegmentIndex;
- (instancetype)initWithItems:(NSArray *)items;
- (void)setEnabled:(BOOL)enabled forSegmentAtIndex:(NSUInteger)index;
@end

@interface PSDS2Switch : UIControl
@property(nonatomic, getter=isOn) BOOL on;
@end
