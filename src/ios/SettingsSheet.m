#import "SettingsSheet.h"
#import "UITheme.h"
#import "DS2UI.h"

@implementation PSSettingsSheet {
    UIScrollView *_scroll;
    PSDS2SectionHeader *_secDisplay, *_secControls, *_secAccount;
    PSDS2Panel *_cardDisplay, *_cardControls;
    UILabel *_lblOrient, *_lblAspect, *_lblAutoHide, *_lblHaptics;
    PSDS2SegmentedControl *_segOrient, *_segAspect, *_segScale;
    UILabel *_lblScale, *_resolution, *_lblTemporal, *_scaleHint;
    PSDS2Switch *_swTemporal, *_swAutoHide, *_swHaptics;
    PSDS2Rule *_sepDisplay, *_sepControls, *_sepScale, *_sepTemporal;
    PSDS2Button *_btnSteam, *_btnReport, *_btnGameDir, *_btnSteamDir, *_btnDownload, *_btnDiscard;
}

- (UILabel *)rowLabel:(NSString *)text inCard:(UIView *)card {
    UILabel *l = [UILabel new];
    l.text = text;
    l.font = PSFontBodyMedium(16.0);
    l.textColor = PSInk(PS_COLOR_BRIGHT);
    l.adjustsFontSizeToFitWidth = 1;
    l.minimumScaleFactor = 0.78;
    PSApplyTextShadow(l, 0.85);
    [card addSubview:l];
    return l;
}

- (PSDS2Rule *)separatorInCard:(UIView *)card {
    PSDS2Rule *r = [PSDS2Rule ruleWithColor:PS_COLOR_IRON alpha:0.36 diamond:0];
    [card addSubview:r];
    return r;
}

- (PSDS2Button *)menuButton:(NSString *)title icon:(PSDS2IconKind)icon
                     accent:(unsigned)accent fg:(unsigned)fg action:(SEL)action {
    PSDS2Button *b = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:title
                                             icon:icon target:self action:action];
    b.titleSize = 15.5;
    [b setTitle:title icon:icon style:PSDS2ButtonSecondary accentRGB:accent titleRGB:fg];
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
    _segScale = [[PSDS2SegmentedControl alloc] initWithItems:@[@"720p", @"50%", @"2/3", @"75%", @"Native"]];
    _segScale.selectedSegmentIndex = PSPrefRenderScale();
    [_segScale addTarget:self action:@selector(scaleChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_segScale];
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
    PSRenderSize size = PSSelectedRenderSize(self.view);
    _segAspect.enabled = landscape;
    CGSize px = self.view.window.windowScene.screen.nativeBounds.size;
    PSRenderSize wide = PSChooseRenderSize((unsigned)px.width, (unsigned)px.height, 1, PS_WIDE, PS_NATIVE);
    [_segAspect setEnabled:wide.mode == PS_WIDE forSegmentAtIndex:PS_WIDE];
    _segAspect.selectedSegmentIndex = size.mode;
    PSRenderSize out = PSSelectedOutputSize(self.view);
    BOOL upscaling = PSPrefTemporalUpscale() && (out.width > size.width || out.height > size.height);
    if (upscaling)
        _resolution.text = [NSString stringWithFormat:@"%u×%u → %u×%u", size.width, size.height, out.width, out.height];
    else
        _resolution.text = [NSString stringWithFormat:@"%u × %u", size.width, size.height];
    if (upscaling)
        _scaleHint.text = @"Temporal MetalFX upscales HDR 3D to native and draws HUD at native res.";
    else if (size.mode == PS_WIDE)
        _scaleHint.text = @"Experimental ultrawide. Menus and HUD stay centered at 16:9.";
    else if (!landscape)
        _scaleHint.text = @"Portrait uses 16:9 Fit. Minimum resolution is 800 × 450.";
    else if (size.mode == PS_FILL)
        _scaleHint.text = @"Fill crops the 16:9 image. Scale applies at launch.";
    else
        _scaleHint.text = @"Scale applies at launch. Lower it for smoother gameplay.";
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
    double displayH = rowH + 266.0;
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
    _segScale.frame = PSBox(14.0, rowH + 120.0, w - 28.0, 34.0);
    _sepTemporal.frame = PSBox(14.0, rowH + 162.0, w - 28.0, 2.0);
    _lblTemporal.frame = PSBox(14.0, rowH + 166.0, w - swW - 28.0, rowH);
    _swTemporal.frame = PSBox(w - swW - 14.0, rowH + 166.0 + (rowH - swH) * 0.5, swW, swH);
    _scaleHint.frame = PSBox(14.0, rowH + 220.0, w - 28.0, 40.0);
    y += displayH + 22.0;

    // Controls
    _secControls.frame = PSBox(x, y, w, 24.0);
    y += 28.0;
    _cardControls.frame = PSBox(x, y, w, rowH * 2.0 + 4.0);
    _lblAutoHide.frame = PSBox(14.0, 2.0, w - swW - 28.0, rowH);
    _swAutoHide.frame = PSBox(w - swW - 14.0, 2.0 + (rowH - swH) * 0.5, swW, swH);
    _sepControls.frame = PSBox(14.0, rowH + 2.0, w - 28.0, 2.0);
    _lblHaptics.frame = PSBox(14.0, rowH + 2.0, w - swW - 28.0, rowH);
    _swHaptics.frame = PSBox(w - swW - 14.0, rowH + 2.0 + (rowH - swH) * 0.5, swW, swH);
    y += rowH * 2.0 + 26.0;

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

- (void)orientChanged:(PSDS2SegmentedControl *)seg {
    PSPrefSetBool(@"PSPrefLandscapeGame", seg.selectedSegmentIndex == 0);
    [self refreshRenderSize];
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)aspectChanged:(PSDS2SegmentedControl *)seg {
    PSPrefSetBool(@"PSPrefUltrawide", seg.selectedSegmentIndex == PS_WIDE);
    PSPrefSetBool(@"PSPrefAspectFill", seg.selectedSegmentIndex == PS_FILL);
    [self refreshRenderSize];
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)scaleChanged:(PSDS2SegmentedControl *)seg {
    [[NSUserDefaults standardUserDefaults] setInteger:seg.selectedSegmentIndex forKey:@"PSPrefRenderScale"];
    [self refreshRenderSize];
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)temporalChanged:(PSDS2Switch *)sw {
    PSPrefSetBool(@"PSPrefTemporalUpscale", sw.on);
    PSHapticImpact(PSImpactLight);
    [self refreshRenderSize];
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)autoHideChanged:(PSDS2Switch *)sw {
    PSPrefSetBool(@"PSPrefAutoHidePad", sw.on);
    PSHapticImpact(PSImpactLight);
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)hapticsChanged:(PSDS2Switch *)sw {
    PSPrefSetBool(@"PSPrefHaptics", sw.on);
    if (sw.on) PSHapticImpact(PSImpactLight);
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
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
