#import "SettingsSheet.h"
#import "LoginPlatform.h"
#import "UITheme.h"

@implementation PSSettingsSheet {
    UIScrollView *_scroll;
    UILabel *_secDisplay, *_secControls, *_secAccount;
    UIView *_cardDisplay, *_cardControls;
    UILabel *_lblOrient, *_lblAspect, *_lblAutoHide, *_lblHaptics;
    UISegmentedControl *_segOrient, *_segAspect, *_segScale;
    UILabel *_lblScale, *_resolution, *_scaleHint;
    UISwitch *_swAutoHide, *_swHaptics;
    UIView *_sepDisplay, *_sepControls, *_sepScale;
    UIButton *_btnSteam, *_btnReport, *_btnGameDir, *_btnSteamDir;
}

- (UILabel *)sectionLabel:(NSString *)text {
    UILabel *l = [UILabel new];
    l.text = text;
    l.font = [UIFont systemFontOfSize:12 weight:0.6];
    l.textColor = PSInk(PS_COLOR_QUIET);
    [_scroll addSubview:l];
    return l;
}

- (UILabel *)rowLabel:(NSString *)text inCard:(UIView *)card {
    UILabel *l = [UILabel new];
    l.text = text;
    l.font = [UIFont systemFontOfSize:15 weight:0.35];
    l.textColor = PSInk(PS_COLOR_BRIGHT);
    l.adjustsFontSizeToFitWidth = 1;
    l.minimumScaleFactor = 0.8;
    [card addSubview:l];
    return l;
}

- (UIView *)cardView {
    UIView *v = [UIView new];
    v.backgroundColor = PSInk(PS_COLOR_CARD);
    PSSetRoundedCorners(v, 16.0);
    [_scroll addSubview:v];
    return v;
}

- (UIView *)separatorInCard:(UIView *)card {
    UIView *v = [UIView new];
    v.backgroundColor = PSInkAlpha(PS_COLOR_BRIGHT, 0.08);
    [card addSubview:v];
    return v;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = PSInk(PS_COLOR_PAPER);
    self.navigationItem.title = @"Options";
    self.navigationItem.rightBarButtonItem =
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:0 target:self action:@selector(closeSheet)];
    self.navigationItem.rightBarButtonItem.tintColor = PSInk(PS_COLOR_GOLD);

    _scroll = [UIScrollView new];
    _scroll.alwaysBounceVertical = 1;
    _scroll.showsVerticalScrollIndicator = 1;
    [self.view addSubview:_scroll];

    // Display section
    _secDisplay = [self sectionLabel:@"DISPLAY"];
    _cardDisplay = [self cardView];
    _lblOrient = [self rowLabel:@"Game Orientation" inCard:_cardDisplay];
    _segOrient = [[UISegmentedControl alloc] initWithItems:@[@"Landscape", @"Portrait"]];
    _segOrient.selectedSegmentIndex = PSPrefLandscapeGame() ? 0 : 1;
    _segOrient.selectedSegmentTintColor = PSInk(PS_COLOR_GOLD);
    [_segOrient addTarget:self action:@selector(orientChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_segOrient];

    _sepDisplay = [self separatorInCard:_cardDisplay];

    _lblAspect = [self rowLabel:@"Viewport" inCard:_cardDisplay];
    _segAspect = [[UISegmentedControl alloc] initWithItems:@[@"16:9 Fit", @"Fill", @"Wide β"]];
    _segAspect.selectedSegmentIndex = PSPrefViewport();
    _segAspect.selectedSegmentTintColor = PSInk(PS_COLOR_GOLD);
    [_segAspect addTarget:self action:@selector(aspectChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_segAspect];

    _sepScale = [self separatorInCard:_cardDisplay];
    _lblScale = [self rowLabel:@"Render resolution" inCard:_cardDisplay];
    _resolution = [self rowLabel:nil inCard:_cardDisplay];
    _resolution.textAlignment = NSTextAlignmentRight;
    _resolution.textColor = PSInk(PS_COLOR_GOLD);
    _segScale = [[UISegmentedControl alloc] initWithItems:@[@"720p", @"50%", @"2/3", @"75%", @"Native"]];
    _segScale.selectedSegmentIndex = PSPrefRenderScale();
    _segScale.selectedSegmentTintColor = PSInk(PS_COLOR_GOLD);
    [_segScale addTarget:self action:@selector(scaleChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardDisplay addSubview:_segScale];
    _scaleHint = [self rowLabel:nil inCard:_cardDisplay];
    _scaleHint.font = [UIFont systemFontOfSize:12 weight:0.1];
    _scaleHint.textColor = PSInk(PS_COLOR_QUIET);
    _scaleHint.numberOfLines = 2;

    // Controls section
    _secControls = [self sectionLabel:@"CONTROLS"];
    _cardControls = [self cardView];
    _lblAutoHide = [self rowLabel:@"Auto-Hide Touch Pad" inCard:_cardControls];
    _swAutoHide = [UISwitch new];
    _swAutoHide.on = PSPrefAutoHidePad();
    _swAutoHide.onTintColor = PSInk(PS_COLOR_GOLD);
    [_swAutoHide addTarget:self action:@selector(autoHideChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardControls addSubview:_swAutoHide];

    _sepControls = [self separatorInCard:_cardControls];

    _lblHaptics = [self rowLabel:@"Haptic Feedback" inCard:_cardControls];
    _swHaptics = [UISwitch new];
    _swHaptics.on = PSPrefHaptics();
    _swHaptics.onTintColor = PSInk(PS_COLOR_GOLD);
    [_swHaptics addTarget:self action:@selector(hapticsChanged:) forControlEvents:UIControlEventValueChanged];
    [_cardControls addSubview:_swHaptics];

    // Steam & Files section
    _secAccount = [self sectionLabel:@"STEAM & FILES"];
    UIColor *pillBg = PSHasLiquidGlass() ? nil : PSInk(PS_COLOR_CARD);
    UIColor *fg = PSInk(PS_COLOR_BRIGHT);
    _btnSteam = PSMakeGlassButton(@"Steam Account", @"person.crop.circle", 0, 0, pillBg, fg, self, @selector(tapSteam));
    [_scroll addSubview:_btnSteam];

    _btnReport = PSMakeGlassButton(@"Last Startup Report", @"doc.text", 0, 0, pillBg, fg, self, @selector(tapReport));
    _btnReport.hidden = !hasReport;
    [_scroll addSubview:_btnReport];

    _btnGameDir = PSMakeGlassButton(@"Choose Game Folder", @"folder", 0, 0, pillBg, fg, self, @selector(tapGameDir));
    [_scroll addSubview:_btnGameDir];

    _btnSteamDir = PSMakeGlassButton(@"Choose Steam Folder", @"shippingbox", 0, 0, pillBg, fg, self, @selector(tapSteamDir));
    _btnSteamDir.hidden = !canPickSteam;
    [_scroll addSubview:_btnSteamDir];
}

- (void)refreshRenderSize {
    BOOL landscape = PSPrefLandscapeGame();
    PSRenderSize size = PSSelectedRenderSize(self.view);
    _segAspect.enabled = landscape;
    CGSize px = self.view.window.windowScene.screen.nativeBounds.size;
    PSRenderSize wide = PSChooseRenderSize((unsigned)px.width, (unsigned)px.height, 1, PS_WIDE, PS_NATIVE);
    [_segAspect setEnabled:wide.mode == PS_WIDE forSegmentAtIndex:PS_WIDE];
    _segAspect.selectedSegmentIndex = size.mode;
    _resolution.text = [NSString stringWithFormat:@"%u × %u", size.width, size.height];
    if (size.mode == PS_WIDE)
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
    _secDisplay.frame = PSBox(x + 6.0, y, w - 12.0, 20.0);
    y += 24.0;
    [self refreshRenderSize];
    double displayH = rowH + 204.0;
    _cardDisplay.frame = PSBox(x, y, w, displayH);
    double segW = w < 340.0 ? 156.0 : 178.0;
    _lblOrient.frame = PSBox(14.0, 0, w - segW - 28.0, rowH);
    _segOrient.frame = PSBox(w - segW - 12.0, (rowH - 32.0) * 0.5, segW, 32.0);
    _sepDisplay.frame = PSBox(14.0, rowH, w - 28.0, 1.0);
    _lblAspect.frame = PSBox(14.0, rowH + 6, w - 28, 24);
    _segAspect.frame = PSBox(12.0, rowH + 35, w - 24, 32);
    _sepScale.frame = PSBox(14.0, rowH + 79, w - 28, 1);
    _lblScale.frame = PSBox(14.0, rowH + 86, w * 0.55 - 14, 26);
    _resolution.frame = PSBox(w * 0.55, rowH + 86, w * 0.45 - 14, 26);
    _segScale.frame = PSBox(12.0, rowH + 118, w - 24, 32);
    _scaleHint.frame = PSBox(14.0, rowH + 156, w - 28, 38);
    y += displayH + 22.0;

    // Controls
    _secControls.frame = PSBox(x + 6.0, y, w - 12.0, 20.0);
    y += 24.0;
    _cardControls.frame = PSBox(x, y, w, rowH * 2.0);
    double swW = 52.0, swH = 31.0;
    _lblAutoHide.frame = PSBox(14.0, 0, w - swW - 28.0, rowH);
    _swAutoHide.frame = PSBox(w - swW - 14.0, (rowH - swH) * 0.5, swW, swH);
    _sepControls.frame = PSBox(14.0, rowH, w - 28.0, 1.0);
    _lblHaptics.frame = PSBox(14.0, rowH, w - swW - 28.0, rowH);
    _swHaptics.frame = PSBox(w - swW - 14.0, rowH + (rowH - swH) * 0.5, swW, swH);
    y += rowH * 2.0 + 22.0;

    // Steam & Files
    _secAccount.frame = PSBox(x + 6.0, y, w - 12.0, 20.0);
    y += 26.0;
    double btnH = 48.0, gap = 10.0;
    UIButton *actions[4] = {_btnSteam, _btnReport, _btnGameDir, _btnSteamDir};
    for (int i = 0; i < 4; ++i) {
        if (actions[i].hidden) continue;
        actions[i].frame = PSBox(x, y, w, btnH);
        y += btnH + gap;
    }
    _scroll.contentSize = (CGSize){b.size.width, y + safe.bottom + 18.0};
}

- (void)orientChanged:(UISegmentedControl *)seg {
    PSPrefSetBool(@"PSPrefLandscapeGame", seg.selectedSegmentIndex == 0);
    [self refreshRenderSize];
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)aspectChanged:(UISegmentedControl *)seg {
    PSPrefSetBool(@"PSPrefUltrawide", seg.selectedSegmentIndex == PS_WIDE);
    PSPrefSetBool(@"PSPrefAspectFill", seg.selectedSegmentIndex == PS_FILL);
    [self refreshRenderSize];
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)scaleChanged:(UISegmentedControl *)seg {
    [[NSUserDefaults standardUserDefaults] setInteger:seg.selectedSegmentIndex forKey:@"PSPrefRenderScale"];
    [self refreshRenderSize];
}

- (void)autoHideChanged:(UISwitch *)sw {
    PSPrefSetBool(@"PSPrefAutoHidePad", sw.on);
    id<PSSettingsSheetDelegate> d = delegate;
    if (d) [d settingsDidChangePreferences];
}

- (void)hapticsChanged:(UISwitch *)sw {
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
- (void)tapReport   { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsOpenReport]; }]; }
- (void)tapGameDir  { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsPickGameFolder]; }]; }
- (void)tapSteamDir { [self dismissAndRun:^(id<PSSettingsSheetDelegate> d) { [d settingsPickSteamFolder]; }]; }
@end
