#import "SettingsSheet.h"
#import "UITheme.h"
#import "DS2UI.h"

static PSDS2SegmentedControl *frameRateControl(UIView *parent) {
    id names[PS_FPS_COUNT];
    for (unsigned i = 0; i < PS_FPS_COUNT; ++i)
        names[i] = [NSString stringWithFormat:@"%u", PSFrameRateAt(i)];
    PSDS2SegmentedControl *rates = [[PSDS2SegmentedControl alloc]
        initWithItems:[NSArray arrayWithObjects:names count:PS_FPS_COUNT]];
    rates.selectedSegmentIndex = PSFrameRateIndex(PSPrefFrameRate());
    rates.accessibilityLabel = @"Frame rate cap in frames per second";
    [parent addSubview:rates];
    return rates;
}

@implementation PSRenderScaleControl {
    PSDS2SegmentedControl *_presets;
    UISlider *_slider;
    UIButton *_down, *_up;
    UILabel *_value;
    unsigned _percent;
    PSRenderSize _native;
}
- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    id names[PS_SCALE_COUNT];
    for (unsigned i = 0; i < PS_SCALE_COUNT; ++i) names[i] = PSRenderScaleName(i, 0);
    _presets = [[PSDS2SegmentedControl alloc] initWithItems:[NSArray arrayWithObjects:names count:PS_SCALE_COUNT]];
    _presets.selectedSegmentIndex = PSPrefRenderScale();
    [_presets addTarget:self action:@selector(pickPreset) forControlEvents:UIControlEventValueChanged];
    [self addSubview:_presets];
    _slider = [UISlider new];
    _slider.maximumValue = 100;
    _slider.minimumTrackTintColor = PSInk(PS_COLOR_GOLD);
    _slider.maximumTrackTintColor = PSInk(PS_COLOR_IRON_LO);
    _slider.accessibilityLabel = @"Render percentage";
    [_slider addTarget:self action:@selector(adjust:) forControlEvents:UIControlEventValueChanged];
    [self addSubview:_slider];
    _down = PSMakeOverlayButton(nil, @"minus", nil, PSInk(PS_COLOR_GOLD_HI), self, @selector(adjust:));
    _up = PSMakeOverlayButton(nil, @"plus", nil, PSInk(PS_COLOR_GOLD_HI), self, @selector(adjust:));
    _down.accessibilityLabel = @"Decrease render scale by one percent";
    _up.accessibilityLabel = @"Increase render scale by one percent";
    [self addSubview:_down];
    [self addSubview:_up];
    _value = PSDS2MakeLabel(self, [UIFont monospacedSystemFontOfSize:15 weight:0.4], PS_COLOR_GOLD_HI);
    _value.textAlignment = NSTextAlignmentRight;
    _percent = PSPrefCustomPercent();
    return self;
}
- (unsigned)preset { return (unsigned)_presets.selectedSegmentIndex; }
- (unsigned)percent { return PSRenderPercent(_native, _percent); }
- (double)controlHeight { return self.preset == PS_CUSTOM ? 86 : 38; }
- (void)syncPercent {
    unsigned percent = self.percent;
    _value.text = [NSString stringWithFormat:@"%u%%", percent];
    _down.enabled = percent > _slider.minimumValue;
    _up.enabled = percent < 100;
    _slider.enabled = _slider.minimumValue < 100;
    _slider.value = (float)percent;
}
- (void)setNativeSize:(PSRenderSize)size {
    if (PSSameRenderSize(_native, size)) return;
    _native = size;
    _slider.minimumValue = (float)PSMinimumRenderPercent(size);
    [self syncPercent];
}
- (void)adjust:(UIControl *)sender {
    int step = sender == _down ? -1 : 1;
    int value = sender == _slider ? (int)(_slider.value + 0.5f) : (int)self.percent + step;
    if (value < _slider.minimumValue || value > 100 || value == (int)self.percent) return;
    _percent = (unsigned)value;
    [self syncPercent];
    [self sendActionsForControlEvents:UIControlEventValueChanged];
}
- (void)pickPreset {
    [self setNeedsLayout];
    [self sendActionsForControlEvents:UIControlEventValueChanged];
}
- (void)layoutSubviews {
    [super layoutSubviews];
    double w = self.bounds.size.width;
    _presets.frame = PSBox(0, 0, w, 38);
    _down.hidden = _up.hidden = _slider.hidden = _value.hidden = self.preset != PS_CUSTOM;
    _down.frame = PSBox(0, 44, 42, 40);
    _slider.frame = PSBox(50, 42, w - 158, 44);
    _up.frame = PSBox(w - 100, 44, 42, 40);
    _value.frame = PSBox(w - 54, 42, 54, 44);
}
@end

#ifdef PS_AOT
@implementation PSGameDisplayMenu {
    PSRenderSize _native;
    UIControl *_shade;
    PSDS2Panel *_panel;
    UILabel *_title, *_current, *_scaleLabel, *_preview, *_rateLabel;
    PSDS2SegmentedControl *_rates;
    PSRenderScaleControl *_scale;
    PSDS2Button *_apply, *_cancel;
}
- (instancetype)initWithNative:(PSRenderSize)native current:(PSRenderSize)current
                        target:(id)target apply:(SEL)apply cancel:(SEL)cancel {
    self = [super initWithFrame:PSBox(0,0,0,0)];
    if (!self) return nil;
    _native = native;
    _shade = [UIControl new];
    _shade.backgroundColor = PSInkAlpha(0, 0.48);
    [_shade addTarget:target action:cancel forControlEvents:UIControlEventTouchUpInside];
    [self addSubview:_shade];
    _panel = [PSDS2Panel panelWithFillAlpha:0.98 headerHeight:42];
    [self addSubview:_panel];
    _title = PSDS2MakeLabel(_panel, PSFontTitle(17), PS_COLOR_BRIGHT);
    _title.text = @"Display";
    _current = PSDS2MakeLabel(_panel, PSFontBodyMedium(15), PS_COLOR_BRIGHT);
    _current.text = [NSString stringWithFormat:@"Current   %u × %u", current.width, current.height];
    _current.textAlignment = NSTextAlignmentRight;
    _scaleLabel = PSDS2MakeLabel(_panel, PSFontBodyBold(17), PS_COLOR_BRIGHT);
    _scaleLabel.text = @"Render scale";
    _preview = PSDS2MakeLabel(_panel, PSFontBodyBold(16), PS_COLOR_GOLD_HI);
    _preview.textAlignment = NSTextAlignmentRight;
    _scale = [[PSRenderScaleControl alloc] initWithFrame:PSBox(0,0,0,0)];
    [_scale setNativeSize:native];
    [_scale addTarget:self action:@selector(previewScale) forControlEvents:UIControlEventValueChanged];
    [_panel addSubview:_scale];
    _rateLabel = PSDS2MakeLabel(_panel, PSFontBodyBold(17), PS_COLOR_BRIGHT);
    _rateLabel.text = @"FPS cap";
    _rates = frameRateControl(_panel);
    _cancel = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Cancel" icon:PSDS2IconBack
                                    target:target action:cancel];
    _apply = [PSDS2Button buttonWithStyle:PSDS2ButtonPrimary title:@"Apply" icon:PSDS2IconCheck
                                   target:target action:apply];
    [_panel addSubview:_cancel];
    [_panel addSubview:_apply];
    [self previewScale];
    return self;
}
- (unsigned)preset { return _scale.preset; }
- (unsigned)percent { return _scale.percent; }
- (unsigned)frameRate { return PSFrameRateAt((unsigned)_rates.selectedSegmentIndex); }
- (PSRenderSize)renderSize { return PSChooseRenderSize(_native, self.preset, self.percent); }
- (void)previewScale {
    PSRenderSize size = self.renderSize;
    _preview.text = PSRenderSizeLabel(size, PSPrefTemporalUpscale() ? _native : size);
    [self setNeedsLayout];
}
- (void)layoutSubviews {
    [super layoutSubviews];
    _shade.frame = self.bounds;
    UIEdgeInsets safe = self.safeAreaInsets;
    double areaW = self.bounds.size.width - safe.left - safe.right;
    double areaH = self.bounds.size.height - safe.top - safe.bottom;
    double w = __builtin_fmin(492, areaW - 20);
    if (w < 200) return;
    double inner = w - 32, y = 78 + _scale.controlHeight;
    double h = y + 114;
    _panel.frame = PSBox(safe.left + (areaW - w) * 0.5, safe.top + (areaH - h) * 0.5, w, h);
    _title.frame = PSBox(16, 1, inner * 0.4, 40);
    _current.frame = PSBox(16 + inner * 0.4, 1, inner * 0.6, 40);
    _scaleLabel.frame = PSBox(16, 46, inner * 0.4, 30);
    _preview.frame = PSBox(16 + inner * 0.4, 46, inner * 0.6, 30);
    _scale.frame = PSBox(16, 78, inner, _scale.controlHeight);
    _rateLabel.frame = PSBox(16, y + 10, 78, 36);
    _rates.frame = PSBox(94, y + 10, inner - 78, 36);
    y += 48;
    double buttonW = (inner - 12) * 0.5;
    _cancel.frame = PSBox(16, y + 14, buttonW, 40);
    _apply.frame = PSBox(28 + buttonW, y + 14, buttonW, 40);
}
@end
#endif

@implementation PSSettingsSheet {
    UIScrollView *_scroll;
    PSDS2SectionHeader *_secDisplay, *_secControls, *_secAccount;
    PSDS2Panel *_cardDisplay, *_cardControls;
    UILabel *_lblOrient, *_lblAspect, *_lblAutoHide, *_lblHaptics, *_lblDeadzone;
    PSDS2SegmentedControl *_segOrient, *_segAspect, *_segDeadzone, *_rates;
    UILabel *_rateLabel;
    PSDS2Rule *_sepRate;
    PSRenderScaleControl *_scale;
    UILabel *_lblScale, *_resolution, *_lblTemporal, *_scaleHint;
    PSDS2Switch *_swTemporal, *_swAutoHide, *_swHaptics;
    PSDS2Rule *_sepDisplay, *_sepControls, *_sepDeadzone, *_sepScale, *_sepTemporal;
    PSDS2Button *_btnSteam, *_btnReport, *_btnGameDir, *_btnSteamDir, *_btnDownload, *_btnDiscard;
}

- (UILabel *)rowLabel:(NSString *)text inCard:(UIView *)card {
    UILabel *l = PSDS2MakeLabel(card, PSFontBodyMedium(16.0), PS_COLOR_BRIGHT);
    l.text = text;
    l.minimumScaleFactor = 0.78;
    return l;
}

- (PSDS2Rule *)separatorInCard:(UIView *)card {
    PSDS2Rule *r = [PSDS2Rule ruleWithColor:PS_COLOR_IRON alpha:0.36 diamond:0];
    [card addSubview:r];
    return r;
}

- (PSDS2Button *)menuButton:(NSString *)title icon:(PSDS2IconKind)icon
                     accent:(unsigned)accent fg:(unsigned)fg action:(SEL)action {
    PSDS2Button *b = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:title icon:icon
                                        accentRGB:accent titleRGB:fg titleSize:15.5
                                           target:self action:action];
    [_scroll addSubview:b];
    return b;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = PSInk(PS_COLOR_PAPER);
    self.navigationItem.title = @"OPTIONS";
    self.navigationItem.rightBarButtonItem =
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:0 target:self action:@selector(closeSheet)];
    self.navigationItem.rightBarButtonItem.tintColor = PSInk(PS_COLOR_GOLD);

    _scroll = [UIScrollView new];
    _scroll.alwaysBounceVertical = 1;
    _scroll.showsVerticalScrollIndicator = 1;
    [self.view addSubview:_scroll];

    // Display section
    _secDisplay = [PSDS2SectionHeader headerWithTitle:@"DISPLAY"];
    [_scroll addSubview:_secDisplay];
    _cardDisplay = [PSDS2Panel panelWithFillAlpha:0.94 headerHeight:0.0];
    [_scroll addSubview:_cardDisplay];

    _lblOrient = [self rowLabel:@"Game Orientation" inCard:_cardDisplay];
    _segOrient = [[PSDS2SegmentedControl alloc] initWithItems:@[@"Landscape", @"Portrait"]];
    _segOrient.selectedSegmentIndex = PSPrefLandscapeGame() ? 0 : 1;
    [_segOrient addTarget:self action:@selector(orientChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_segOrient];

    _sepDisplay = [self separatorInCard:_cardDisplay];

    _lblAspect = [self rowLabel:@"Viewport" inCard:_cardDisplay];
    _segAspect = [[PSDS2SegmentedControl alloc] initWithItems:@[@"16:9 Fit", @"Fill", @"Wide β"]];
    _segAspect.selectedSegmentIndex = PSPrefViewport();
    [_segAspect addTarget:self action:@selector(aspectChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_segAspect];

    _sepScale = [self separatorInCard:_cardDisplay];
    _lblScale = [self rowLabel:@"Render Resolution" inCard:_cardDisplay];
    _resolution = [self rowLabel:nil inCard:_cardDisplay];
    _resolution.textAlignment = NSTextAlignmentRight;
    _resolution.font = PSFontBodyBold(15.5);
    _resolution.textColor = PSInk(PS_COLOR_GOLD_HI);
    _scale = [[PSRenderScaleControl alloc] initWithFrame:PSBox(0,0,0,0)];
    [_scale addTarget:self action:@selector(scaleChanged) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_scale];
    _sepRate = [self separatorInCard:_cardDisplay];
    _rateLabel = [self rowLabel:@"FPS cap" inCard:_cardDisplay];
    _rates = frameRateControl(_cardDisplay);
    [_rates addTarget:self action:@selector(frameRateChanged) forControlEvents:UIControlEventValueChanged];
    _sepTemporal = [self separatorInCard:_cardDisplay];
    _lblTemporal = [self rowLabel:@"MetalFX Temporal β" inCard:_cardDisplay];
    _swTemporal = [PSDS2Switch new];
    _swTemporal.on = PSPrefTemporalUpscale();
    [_swTemporal addTarget:self action:@selector(temporalChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_swTemporal];
    _scaleHint = [self rowLabel:nil inCard:_cardDisplay];
    _scaleHint.font = PSFontBody(13.5);
    _scaleHint.textColor = PSInk(PS_COLOR_QUIET);
    _scaleHint.numberOfLines = 2;

    // Controls section
    _secControls = [PSDS2SectionHeader headerWithTitle:@"CONTROLS"];
    [_scroll addSubview:_secControls];
    _cardControls = [PSDS2Panel panelWithFillAlpha:0.94 headerHeight:0.0];
    [_scroll addSubview:_cardControls];

    _lblAutoHide = [self rowLabel:@"Auto-Hide Touch Pad" inCard:_cardControls];
    _swAutoHide = [PSDS2Switch new];
    _swAutoHide.on = PSPrefAutoHidePad();
    [_swAutoHide addTarget:self action:@selector(autoHideChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardControls addSubview:_swAutoHide];

    _sepControls = [self separatorInCard:_cardControls];

    _lblHaptics = [self rowLabel:@"Haptic Feedback" inCard:_cardControls];
    _swHaptics = [PSDS2Switch new];
    _swHaptics.on = PSPrefHaptics();
    [_swHaptics addTarget:self action:@selector(hapticsChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardControls addSubview:_swHaptics];

    _sepDeadzone = [self separatorInCard:_cardControls];

    _lblDeadzone = [self rowLabel:@"Stick Deadzone (Radial)" inCard:_cardControls];
    _segDeadzone = [[PSDS2SegmentedControl alloc] initWithItems:@[@"12%", @"20%", @"36%", @"Stock"]];
    _segDeadzone.selectedSegmentIndex = PSPrefStickDeadzone();
    [_segDeadzone addTarget:self action:@selector(deadzoneChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardControls addSubview:_segDeadzone];

    // Steam & Files section
    _secAccount = [PSDS2SectionHeader headerWithTitle:@"STEAM & FILES"];
    [_scroll addSubview:_secAccount];
    _btnSteam = [self menuButton:@"Steam Account" icon:PSDS2IconSteam
                          accent:PS_COLOR_IRON fg:PS_COLOR_BRIGHT action:@selector(tapSteam)];
    _btnDownload = [self menuButton:@"Download from Steam" icon:PSDS2IconDownload
                             accent:PS_COLOR_GOLD fg:PS_COLOR_GOLD_HI action:@selector(tapDownload)];
    _btnDownload.hidden = !canDownload;
    _btnReport = [self menuButton:@"Last Startup Report" icon:PSDS2IconScroll
                           accent:PS_COLOR_IRON fg:PS_COLOR_BRIGHT action:@selector(tapReport)];
    _btnReport.hidden = !hasReport;
    _btnGameDir = [self menuButton:@"Choose Game Folder" icon:PSDS2IconFolder
                            accent:PS_COLOR_IRON fg:PS_COLOR_BRIGHT action:@selector(tapGameDir)];
    _btnSteamDir = [self menuButton:@"Choose Steam Folder" icon:PSDS2IconKey
                             accent:PS_COLOR_IRON fg:PS_COLOR_BRIGHT action:@selector(tapSteamDir)];
    _btnSteamDir.hidden = !canPickSteam;
    _btnDiscard = [self menuButton:@"Discard Partial Download" icon:PSDS2IconTrash
                            accent:PS_COLOR_BAD fg:PS_COLOR_BAD action:@selector(tapDiscard)];
    _btnDiscard.hidden = !partialGame;
}

- (void)refreshRenderSize {
    BOOL landscape = PSPrefLandscapeGame();
    PSRenderSize native = PSSelectedNativeSize(self.view);
    [_scale setNativeSize:native];
    PSRenderSize size = PSChooseRenderSize(native, _scale.preset, _scale.percent);
    _segAspect.enabled = landscape;
    CGSize px = self.view.window.windowScene.screen.nativeBounds.size;
    PSRenderSize wide = PSNativeRenderSize((unsigned)px.width, (unsigned)px.height, 1, PS_WIDE);
    [_segAspect setEnabled:wide.mode == PS_WIDE forSegmentAtIndex:PS_WIDE];
    _segAspect.selectedSegmentIndex = size.mode;
    PSRenderSize out = PSPrefTemporalUpscale() ? native : size;
    BOOL upscaling = out.width > size.width || out.height > size.height;
    _resolution.text = PSRenderSizeLabel(size, out);
    if (upscaling)
        _scaleHint.text = @"Temporal MetalFX upscales HDR 3D to native and draws HUD at native res.";
    else if (size.mode == PS_WIDE)
        _scaleHint.text = @"Experimental ultrawide. Menus and HUD stay centered at 16:9.";
    else if (!landscape)
        _scaleHint.text = @"Portrait uses 16:9 Fit. Minimum resolution is 800 × 450.";
    else if (size.mode == PS_FILL)
        _scaleHint.text = @"Fill crops the 16:9 image. Change scale in the in-game display menu.";
    else
        _scaleHint.text = @"Use the gear in-game to adjust render scale while playing.";
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGRect b = self.view.bounds;
    UIEdgeInsets safe = self.view.safeAreaInsets;
    _scroll.frame = b;

    double pad = 18.0;
    double x = safe.left + pad;
    double w = b.size.width - safe.left - safe.right - 2.0 * pad;
    if (w < 180.0) return;
    double y = 14.0;
    double rowH = 52.0;

    // Display
    _secDisplay.frame = PSBox(x, y, w, 24.0);
    y += 28.0;
    [self refreshRenderSize];
    double swW = 54.0, swH = 28.0;
    double scaleBottom = rowH + 120.0 + _scale.controlHeight;
    double displayH = scaleBottom + rowH + 112.0;
    _cardDisplay.frame = PSBox(x, y, w, displayH);
    double segW = w < 340.0 ? 156.0 : 178.0;
    _lblOrient.frame = PSBox(14.0, 2.0, w - segW - 28.0, rowH);
    _segOrient.frame = PSBox(w - segW - 14.0, 2.0 + (rowH - 32.0) * 0.5, segW, 32.0);
    _sepDisplay.frame = PSBox(14.0, rowH + 2.0, w - 28.0, 2.0);
    _lblAspect.frame = PSBox(14.0, rowH + 8.0, w - 28.0, 24.0);
    _segAspect.frame = PSBox(14.0, rowH + 37.0, w - 28.0, 34.0);
    _sepScale.frame = PSBox(14.0, rowH + 81.0, w - 28.0, 2.0);
    _lblScale.frame = PSBox(14.0, rowH + 88.0, w * 0.44 - 14.0, 26.0);
    _resolution.frame = PSBox(w * 0.44, rowH + 88.0, w * 0.56 - 14.0, 26.0);
    _scale.frame = PSBox(14.0, rowH + 120.0, w - 28.0, _scale.controlHeight);
    _sepRate.frame = PSBox(14.0, scaleBottom + 8.0, w - 28.0, 2.0);
    _rateLabel.frame = PSBox(14.0, scaleBottom + 9.0, 78.0, rowH);
    _rates.frame = PSBox(92.0, scaleBottom + 18.0, w - 106.0, 34.0);
    scaleBottom += rowH;
    _sepTemporal.frame = PSBox(14.0, scaleBottom + 8.0, w - 28.0, 2.0);
    _lblTemporal.frame = PSBox(14.0, scaleBottom + 12.0, w - swW - 28.0, rowH);
    _swTemporal.frame = PSBox(w - swW - 14.0, scaleBottom + 12.0 + (rowH - swH) * 0.5, swW, swH);
    _scaleHint.frame = PSBox(14.0, scaleBottom + 66.0, w - 28.0, 40.0);
    y += displayH + 22.0;

    // Controls
    _secControls.frame = PSBox(x, y, w, 24.0);
    y += 28.0;
    double controlsH = rowH * 2.0 + 82.0;
    _cardControls.frame = PSBox(x, y, w, controlsH);
    _lblAutoHide.frame = PSBox(14.0, 2.0, w - swW - 28.0, rowH);
    _swAutoHide.frame = PSBox(w - swW - 14.0, 2.0 + (rowH - swH) * 0.5, swW, swH);
    _sepControls.frame = PSBox(14.0, rowH + 2.0, w - 28.0, 2.0);
    _lblHaptics.frame = PSBox(14.0, rowH + 2.0, w - swW - 28.0, rowH);
    _swHaptics.frame = PSBox(w - swW - 14.0, rowH + 2.0 + (rowH - swH) * 0.5, swW, swH);
    _sepDeadzone.frame = PSBox(14.0, rowH * 2.0 + 2.0, w - 28.0, 2.0);
    _lblDeadzone.frame = PSBox(14.0, rowH * 2.0 + 8.0, w - 28.0, 24.0);
    _segDeadzone.frame = PSBox(14.0, rowH * 2.0 + 37.0, w - 28.0, 34.0);
    y += controlsH + 22.0;

    // Steam & Files
    _secAccount.frame = PSBox(x, y, w, 24.0);
    y += 30.0;
    double btnH = 48.0, gap = 10.0;
    PSDS2Button *actions[] = {_btnSteam, _btnDownload, _btnReport, _btnGameDir, _btnSteamDir, _btnDiscard};
    for (unsigned i = 0; i < sizeof actions / sizeof *actions; ++i) {
        if (actions[i].hidden) continue;
        actions[i].frame = PSBox(x, y, w, btnH);
        y += btnH + gap;
    }
    _scroll.contentSize = (CGSize){b.size.width, y + safe.bottom + 20.0};
}

- (void)notifyChanged {
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)orientChanged:(PSDS2SegmentedControl *)seg {
    PSPrefSetBool(@"PSPrefLandscapeGame", seg.selectedSegmentIndex == 0);
    [self refreshRenderSize];
    [self notifyChanged];
}

- (void)aspectChanged:(PSDS2SegmentedControl *)seg {
    PSPrefSetBool(@"PSPrefUltrawide", seg.selectedSegmentIndex == PS_WIDE);
    PSPrefSetBool(@"PSPrefAspectFill", seg.selectedSegmentIndex == PS_FILL);
    [self refreshRenderSize];
    [self notifyChanged];
}

- (void)scaleChanged {
    PSSaveRenderScale(_scale.preset, _scale.percent);
    [self refreshRenderSize];
    [self.view setNeedsLayout];
    [self notifyChanged];
}

- (void)frameRateChanged {
    PSSaveFrameRate(PSFrameRateAt((unsigned)_rates.selectedSegmentIndex));
    [self notifyChanged];
}

- (void)temporalChanged:(PSDS2Switch *)sw {
    PSPrefSetBool(@"PSPrefTemporalUpscale", sw.on);
    PSHapticImpact(PSImpactLight);
    [self refreshRenderSize];
    [self notifyChanged];
}

- (void)autoHideChanged:(PSDS2Switch *)sw {
    PSPrefSetBool(@"PSPrefAutoHidePad", sw.on);
    PSHapticImpact(PSImpactLight);
    [self notifyChanged];
}

- (void)hapticsChanged:(PSDS2Switch *)sw {
    PSPrefSetBool(@"PSPrefHaptics", sw.on);
    if (sw.on) PSHapticImpact(PSImpactLight);
    [self notifyChanged];
}

- (void)deadzoneChanged:(PSDS2SegmentedControl *)seg {
    PSSaveStickDeadzone((unsigned)seg.selectedSegmentIndex);
    PSHapticImpact(PSImpactLight);
    [self notifyChanged];
}

- (void)closeSheet {
    [self dismissViewControllerAnimated:1 completion:nil];
}

- (void)dismissAndRun:(void (^)(id<PSSettingsSheetDelegate> d))block {
    id<PSSettingsSheetDelegate> d = delegate;
    [self dismissViewControllerAnimated:1 completion:^{
        if (d && block) block(d);
    }];
}

- (void)tapSteam    { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsOpenSteam]; }]; }
- (void)tapDownload { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsDownload]; }]; }
- (void)tapReport   { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsOpenReport]; }]; }
- (void)tapGameDir  { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsPickGameFolder]; }]; }
- (void)tapSteamDir { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsPickSteamFolder]; }]; }
- (void)tapDiscard  { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsDiscardDownload]; }]; }
@end
