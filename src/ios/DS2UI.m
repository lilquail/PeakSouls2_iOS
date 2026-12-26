#import "DS2UIPrivate.h"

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

@implementation PSDS2Panel {
    double _fillAlpha;
    double _headerHeight;
}
+ (instancetype)panelWithFillAlpha:(double)alpha headerHeight:(double)headerHeight {
    PSDS2Panel *v = [PSDS2Panel new];
    ds2InitCanvas(v, 1);
    v->_fillAlpha = alpha;
    v->_headerHeight = headerHeight;
    return v;
}
- (void)drawRect:(CGRect)area {
    (void)area;
    PSDrawDS2NotchedPanel(UIGraphicsGetCurrentContext(), self.bounds, _fillAlpha,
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
                           icon:(PSDS2IconKind)icon accentRGB:(unsigned)accent
                       titleRGB:(unsigned)inkRGB titleSize:(double)titleSize
                         target:(id)target action:(SEL)action {
    PSDS2Button *b = [PSDS2Button new];
    ds2InitCanvas(b, 1);
    b->_titleSize = titleSize;
    b->_label = PSDS2MakeLabel(b, PSFontBodyBold(titleSize), inkRGB);
    b->_label.userInteractionEnabled = 0;
    b->_label.textAlignment = NSTextAlignmentCenter;
    b->_label.minimumScaleFactor = 0.76;
    b->_glyph = [PSDS2GlyphView glyph:icon color:inkRGB];
    [b addSubview:b->_glyph];
    [b setTitle:title icon:icon style:style accentRGB:accent titleRGB:inkRGB];
    if (target && action) [b addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
    return b;
}
+ (instancetype)buttonWithStyle:(PSDS2ButtonStyle)style title:(NSString *)title
                           icon:(PSDS2IconKind)icon target:(id)target action:(SEL)action {
    unsigned accent = style == PSDS2ButtonPrimary ? PS_COLOR_CRIMSON : PS_COLOR_IRON;
    double size = style == PSDS2ButtonPrimary ? 16.0 : 15.5;
    return [self buttonWithStyle:style title:title icon:icon accentRGB:accent
                        titleRGB:PS_COLOR_BRIGHT titleSize:size target:target action:action];
}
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
        PSDS2OctagonPath(c, 1.5, 1.5, w - 3.0, h - 3.0, cut);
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
            PSDS2LinearGradient(c, (CGPoint){0, 3.0}, (CGPoint){0, h * 0.55}, sCols, stops, 2);
        }
        CGContextRestoreGState(c);

        // Outer shadow + hammered-iron octagonal rim + inner octagon
        ds2StrokeRGB(c, 0x000000, 0.85);
        CGContextSetLineWidth(c, 2.0);
        PSDS2OctagonPath(c, 1.5, 1.5, w - 3.0, h - 3.0, cut);
        CGContextStrokePath(c);

        ds2StrokeRGB(c, pressed ? PS_COLOR_GOLD_HI : _accentRGB, enabled ? (pressed ? 0.95 : 0.80) : 0.35);
        CGContextSetLineWidth(c, 1.15);
        PSDS2OctagonPath(c, 1.5, 1.5, w - 3.0, h - 3.0, cut);
        CGContextStrokePath(c);

        ds2StrokeRGB(c, PS_COLOR_IRON_HI, enabled ? 0.34 : 0.14);
        CGContextSetLineWidth(c, 0.7);
        PSDS2OctagonPath(c, 4.0, 4.0, w - 8.0, h - 8.0, cut * 0.78);
        CGContextStrokePath(c);
        return;
    }

    if (_style == PSDS2ButtonPrimary) {
        // DS2 signature ember-crimson / warm copper selection bar with silver-gold rules.
        PSDS2RGB k = ds2UnpackRGB(_accentRGB);
        double peak = !enabled ? 0.10 : pressed ? 0.62 : 0.38;

        CGContextSaveGState(c);
        CGContextClipToRect(c, b);
        const CGFloat wash[] = {
            k.r, k.g, k.b, 0.0,
            k.r, k.g, k.b, peak * 0.62,
            k.r, k.g, k.b, peak,
            k.r, k.g, k.b, peak * 0.62,
            k.r, k.g, k.b, 0.0,
        };
        const CGFloat stops[] = {0.0, 0.18, 0.50, 0.82, 1.0};
        PSDS2LinearGradient(c, (CGPoint){0, h * 0.5}, (CGPoint){w, h * 0.5}, wash, stops, 5);
        // Subtle warm ember core glow
        if (enabled) {
            const CGFloat core[] = {0.88, 0.56, 0.28, pressed ? 0.24 : 0.12, 0.88, 0.56, 0.28, 0.0};
            const CGFloat cStops[] = {0.0, 1.0};
            PSDS2RadialGradient(c, (CGPoint){w * 0.5, h * 0.5}, w * 0.42, core, cStops, 2);
        }
        const CGFloat vFade[] = {0, 0, 0, 0.40, 0, 0, 0, 0.0, 0, 0, 0, 0.40};
        const CGFloat vStops[] = {0.0, 0.5, 1.0};
        PSDS2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){0, h}, vFade, vStops, 3);
        CGContextRestoreGState(c);

        unsigned ruleCol = pressed ? PS_COLOR_GOLD_HI : PS_COLOR_GOLD;
        double la = !enabled ? 0.28 : pressed ? 1.0 : 0.82;
        PSDrawDS2TaperedRule(c, 4.0, 1.0, w - 8.0, ruleCol, la, 0);
        PSDrawDS2TaperedRule(c, 4.0, h - 2.0, w - 8.0, ruleCol, la, 0);
        PSDrawDS2TaperedRule(c, 24.0, 3.5, w - 48.0, PS_COLOR_IRON_HI, la * 0.32, 0);
        PSDrawDS2TaperedRule(c, 24.0, h - 4.5, w - 48.0, PS_COLOR_IRON_HI, la * 0.32, 0);

        ds2FillRGB(c, ruleCol, la * 0.85);
        PSDS2Diamond(c, 11.0, h * 0.5, 2.4);
        CGContextFillPath(c);
        PSDS2Diamond(c, w - 11.0, h * 0.5, 2.4);
        CGContextFillPath(c);
        return;
    }

    PSDrawDS2NotchedPanel(c, b, 0.90, 0.0, _accentRGB, enabled ? (pressed ? 0.96 : 0.70) : 0.32, pressed);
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
        ds2InitCanvas(self, 0);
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
        PSDS2RGB k = ds2UnpackRGB(_fillRGB);
        CGContextSaveGState(c);
        CGContextClipToRect(c, PSBox(1.0, y + 1.0, fillW, barH - 2.0));
        // DS2 vertical glossy sheen on HP/Stamina bars (brighter top half, deeper bottom half).
        const CGFloat sheen[] = {
            k.r * 1.18 > 1 ? 1 : k.r * 1.18, k.g * 1.18 > 1 ? 1 : k.g * 1.18, k.b * 1.18 > 1 ? 1 : k.b * 1.18, 1.0,
            k.r, k.g, k.b, 1.0,
            k.r * 0.55, k.g * 0.55, k.b * 0.55, 1.0,
        };
        const CGFloat stops[] = {0.0, 0.45, 1.0};
        PSDS2LinearGradient(c, (CGPoint){0, y + 1.0}, (CGPoint){0, y + barH - 1.0}, sheen, stops, 3);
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
    ds2InitCanvas(h, 0);
    h->_label = PSDS2MakeLabel(h, PSFontTitle(12.0), PS_COLOR_BRIGHT);
    h->_label.textAlignment = 0; // left-aligned like DS2 "Attributes" / "Performance"
    PSSetTrackedText(h->_label, title, PSFontTitle(12.0), PS_COLOR_BRIGHT, 2.0);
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
    PSDS2LinearGradient(c, (CGPoint){0, 0}, (CGPoint){w, 0}, steel, stops, 3);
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
    NSArray *_labels;
    NSMutableData *_disabled;
    NSInteger _selected;
    NSUInteger _count;
}
- (instancetype)initWithItems:(NSArray *)items {
    self = [super initWithFrame:PSBox(0, 0, 0, 0)];
    if (!self) return nil;
    ds2InitCanvas(self, 1);
    _items = items;
    _count = items.count;
    _selected = 0;
    if (_count) {
        NSMutableData *buf = [NSMutableData dataWithLength:_count * sizeof(id)];
        __unsafe_unretained id *tmp = (__unsafe_unretained id *)buf.mutableBytes;
        for (NSUInteger i = 0; i < _count; ++i) {
            UILabel *l = PSDS2MakeLabel(self, PSFontBodyMedium(14.0), PS_COLOR_QUIET);
            l.userInteractionEnabled = 0;
            l.textAlignment = NSTextAlignmentCenter;
            tmp[i] = l;
        }
        _labels = [NSArray arrayWithObjects:tmp count:_count];
        _disabled = [NSMutableData dataWithLength:_count];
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
    ((uint8_t *)_disabled.mutableBytes)[index] = !enabled;
    [self syncLabels];
    [self setNeedsDisplay];
}
- (void)syncLabels {
    const uint8_t *dis = _disabled.bytes;
    for (NSUInteger i = 0; i < _count; ++i) {
        BOOL active = (NSInteger)i == _selected;
        BOOL ok = self.enabled && (!dis || !dis[i]);
        UIFont *f = active ? PSFontBodyBold(14.0) : PSFontBodyMedium(14.0);
        unsigned col = !ok ? PS_COLOR_IRON_LO : active ? PS_COLOR_BRIGHT : PS_COLOR_QUIET;
        UILabel *label = _labels[i];
        PSSetTrackedText(label, _items[i], f, col, active ? 0.3 : 0.1);
        label.alpha = ok ? 1.0 : 0.50;
    }
}
- (void)layoutSubviews {
    [super layoutSubviews];
    if (!_count) return;
    double w = self.bounds.size.width / (double)_count;
    double h = self.bounds.size.height;
    for (NSUInteger i = 0; i < _count; ++i)
        ((UILabel *)_labels[i]).frame = PSBox(i * w + 3.0, 0, w - 6.0, h);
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
    const uint8_t *dis = _disabled.bytes;
    if ((dis && dis[idx]) || idx == _selected) return;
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
        PSDS2LinearGradient(c, (CGPoint){sr.origin.x, 0}, (CGPoint){sr.origin.x + sr.size.width, 0}, glow, stops, 3);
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
    if (self) ds2InitCanvas(self, 1);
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
        PSDS2LinearGradient(c, (CGPoint){0, h * 0.5}, (CGPoint){w, h * 0.5}, glow, stops, 2);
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
    PSDS2Diamond(c, tx + thumb * 0.5, 3.0 + thumb * 0.5, thumb * 0.24);
    CGContextFillPath(c);
}
@end
