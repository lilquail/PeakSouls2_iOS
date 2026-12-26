#import "DiagnosticsSheet.h"
#import "UITheme.h"
#import "DS2UI.h"

enum { PS_DIAG_ROWS = 4 };

@implementation PSDiagnosticsSheet {
    UILabel *_subtitle, *_note, *_headerTitle;
    UILabel *_keys[PS_DIAG_ROWS], *_values[PS_DIAG_ROWS];
    PSDS2GlyphView *_headerIcon;
    PSDS2Panel *_statusCard;
    PSDS2Rule *_rowRules[PS_DIAG_ROWS];
    PSDS2Button *_choose, *_steam, *_forget, *_run, *_copy;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = PSInk(PS_COLOR_PAPER);
    self.navigationItem.title = @"DIAGNOSTICS";
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc]
        initWithBarButtonSystemItem:0 target:self action:@selector(closeSheet)];

    _subtitle = PSDS2MakeLabel(self.view, PSFontBody(14.5), PS_COLOR_QUIET);
    _note = PSDS2MakeLabel(self.view, PSFontBody(14.0), PS_COLOR_QUIET);
    _note.numberOfLines = 3;

    _statusCard = [PSDS2Panel panelWithFillAlpha:0.92 headerHeight:38.0];
    [self.view addSubview:_statusCard];
    _headerIcon = [PSDS2GlyphView glyph:PSDS2IconDiagnostics color:PS_COLOR_IRON_HI];
    [_statusCard addSubview:_headerIcon];
    _headerTitle = PSDS2MakeLabel(_statusCard, PSFontBodyBold(16.5), PS_COLOR_BRIGHT);
    _headerTitle.text = @"System Status";

    for (unsigned i = 0; i < PS_DIAG_ROWS; ++i) {
        _rowRules[i] = [PSDS2Rule ruleWithColor:PS_COLOR_IRON alpha:0.32 diamond:0];
        [_statusCard addSubview:_rowRules[i]];
        _keys[i] = PSDS2MakeLabel(_statusCard, PSFontBodyMedium(16.0), PS_COLOR_BRIGHT);
        _values[i] = PSDS2MakeLabel(_statusCard, PSFontBodyBold(15.5), PS_COLOR_QUIET);
        _values[i].textAlignment = NSTextAlignmentRight;
    }

    _choose = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Game" icon:PSDS2IconNone
                                 accentRGB:PS_COLOR_IRON titleRGB:PS_COLOR_BRIGHT titleSize:14.5
                                    target:self action:@selector(pickGame)];
    _steam = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Steam" icon:PSDS2IconNone
                                accentRGB:PS_COLOR_GOLD titleRGB:PS_COLOR_GOLD_HI titleSize:14.5
                                   target:self action:@selector(pickSteam)];
    _forget = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Forget" icon:PSDS2IconNone
                                 accentRGB:PS_COLOR_BAD titleRGB:PS_COLOR_BAD titleSize:14.5
                                    target:self action:@selector(forgetFolder)];
    _run = [PSDS2Button buttonWithStyle:PSDS2ButtonPrimary title:@"RUN CHECKS" icon:PSDS2IconRefresh
                              accentRGB:PS_COLOR_CRIMSON titleRGB:0xf6f0e2 titleSize:14.0
                                 target:self action:@selector(runChecks)];
    _copy = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Copy" icon:PSDS2IconCopy
                               accentRGB:PS_COLOR_IRON titleRGB:PS_COLOR_BRIGHT titleSize:15.0
                                  target:self action:@selector(copyReport)];
    [self.view addSubview:_choose];
    [self.view addSubview:_steam];
    [self.view addSubview:_forget];
    [self.view addSubview:_run];
    [self.view addSubview:_copy];

    [self updateFolder:initialFolder progress:initialBusy ? @"Checking DarkSoulsII.exe…" : nil step:0];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGRect b = self.view.bounds;
    UIEdgeInsets safe = self.view.safeAreaInsets;
    double pad = 18.0;
    double x = safe.left + pad;
    double w = b.size.width - safe.left - safe.right - 2.0 * pad;
    if (w > 640.0) { x += (w - 640.0) * 0.5; w = 640.0; }
    double top = safe.top + 10.0;
    double bottom = b.size.height - safe.bottom - 16.0;
    double action = b.size.height < 680.0 ? 44.0 : 48.0;

    _subtitle.frame = PSBox(x, top, w, 22.0);
    double cardY = top + 30.0;
    double cardH = 38.0 + 4.0 + PS_DIAG_ROWS * 46.0 + 8.0;
    double maxCardH = bottom - 2.0 * action - 74.0 - cardY;
    if (cardH > maxCardH && maxCardH >= 150.0) cardH = maxCardH;
    _statusCard.frame = PSBox(x, cardY, w, cardH);

    double hdr = 38.0;
    _headerIcon.frame = PSBox(14.0, 11.0, 18.0, 18.0);
    _headerTitle.frame = PSBox(38.0, 8.0, w - 52.0, 24.0);
    double rowH = (cardH - hdr - 10.0) / PS_DIAG_ROWS;
    for (unsigned i = 0; i < PS_DIAG_ROWS; ++i) {
        double dy = hdr + 4.0 + rowH * i;
        _rowRules[i].hidden = i == 0;
        _rowRules[i].frame = PSBox(14.0, dy, w - 28.0, 2.0);
        _keys[i].frame = PSBox(16.0, dy, w * 0.52 - 16.0, rowH);
        _values[i].frame = PSBox(w * 0.52, dy, w * 0.48 - 16.0, rowH);
    }

    _note.frame = PSBox(x + 2.0, cardY + cardH + 12.0, w - 4.0, 48.0);

    double row1Y = bottom - 2.0 * action - 10.0;
    double gap = 8.0, third = (w - 2.0 * gap) / 3.0;
    _choose.frame = PSBox(x, row1Y, third, action);
    _steam.frame  = PSBox(x + third + gap, row1Y, third, action);
    _forget.frame = PSBox(x + 2.0 * (third + gap), row1Y, third, action);
    _run.frame    = PSBox(x, bottom - action, (w - 10.0) * 0.5, action);
    _copy.frame   = PSBox(x + (w + 10.0) * 0.5, bottom - action, (w - 10.0) * 0.5, action);
}

- (void)updateFolder:(PSGameFolder *)folder progress:(NSString *)progress step:(unsigned)step {
    if (!_statusCard) return;
    BOOL busy = progress != nil;
    BOOL saved = [PSGameFolder hasBookmark];
    BOOL linked = [PSGameFolder hasSteamFolder];

    NSString *sub = busy
        ? [NSString stringWithFormat:@"%u / 4  ·  %@", step + 1, progress]
        : [NSString stringWithFormat:@"Test " PS_DEVICE_TEST "  ·  Build %@", revision ?: @""];
    PSSetTrackedText(_subtitle, sub, PSFontBody(14.0), PS_COLOR_QUIET, 0.3);

    NSString *labels[PS_DIAG_ROWS] = {@"Game Folder", @"Scholar EXE", @"Game Archive", @"Steam Library"};
    for (unsigned i = 0; i < PS_DIAG_ROWS; ++i) {
        _keys[i].text = labels[i];
        _values[i].text = @"—";
        _values[i].textColor = PSInk(PS_COLOR_QUIET);
    }
    if (folder) {
        BOOL ok[PS_DIAG_ROWS] = { folder->saved, folder->imageOK, folder->passed, linked };
        _values[0].text = folder->saved ? @"Linked" : @"Check folder";
        _values[1].text = folder->imageOK ? @"Verified" : @"Check report";
        _values[2].text = folder->passed ? @"3 / 3" : @"Check report";
        _values[3].text = linked ? @"Linked" : @"Not set";
        for (unsigned i = 0; i < PS_DIAG_ROWS; ++i)
            _values[i].textColor = PSInk(ok[i] ? PS_COLOR_GOOD : PS_COLOR_BAD);
    }

    _note.text = busy ? @"Running local checks. Your Steam account is separate." :
        folder && (!folder->passed || !folder->imageOK) ?
        @"A check stopped. Copy the report for the failing step." :
        @"Verifies DarkSoulsII.exe, GameDataEbl.bdt, and local Steam files offline.";

    [_run setTitle:busy ? @"CHECKING…" : saved ? @"RUN AGAIN" : @"CHOOSE GAME"
              icon:PSDS2IconRefresh style:PSDS2ButtonPrimary
         accentRGB:PS_COLOR_CRIMSON titleRGB:0xf6f0e2];
    [_copy setTitle:@"Copy" icon:PSDS2IconCopy style:PSDS2ButtonSecondary
          accentRGB:PS_COLOR_IRON titleRGB:PS_COLOR_BRIGHT];
    [_steam setTitle:linked ? @"Steam" : @"Steam Dir" icon:PSDS2IconNone style:PSDS2ButtonSecondary
           accentRGB:PS_COLOR_GOLD titleRGB:PS_COLOR_GOLD_HI];

    _choose.hidden = _steam.hidden = _forget.hidden = !saved;
    _copy.enabled = _run.enabled = _forget.enabled = _steam.enabled = !busy;
}

- (void)closeSheet { [self dismissViewControllerAnimated:1 completion:nil]; }
- (void)dismissAndRun:(void (^)(id<PSDiagnosticsDelegate> d))block {
    id<PSDiagnosticsDelegate> d = delegate;
    [self dismissViewControllerAnimated:1 completion:^{ if (d && block) block(d); }];
}
- (void)runChecks {
    if (![PSGameFolder hasBookmark])
        [self dismissAndRun:^(id<PSDiagnosticsDelegate> d) { [d diagnosticsPickGameFolder]; }];
    else
        [delegate diagnosticsRunChecks];
}
- (void)pickGame     { [self dismissAndRun:^(id<PSDiagnosticsDelegate> d) { [d diagnosticsPickGameFolder]; }]; }
- (void)pickSteam    { [self dismissAndRun:^(id<PSDiagnosticsDelegate> d) { [d diagnosticsPickSteamFolder]; }]; }
- (void)forgetFolder { [delegate diagnosticsForgetFolder]; }
- (void)copyReport {
    BOOL ok = [delegate diagnosticsCopyReport];
    [_copy setTitle:ok ? @"Copied" : @"Retry"
               icon:ok ? PSDS2IconCheck : PSDS2IconCopy
              style:PSDS2ButtonSecondary
          accentRGB:ok ? PS_COLOR_GOOD : PS_COLOR_IRON
           titleRGB:ok ? PS_COLOR_GOOD : PS_COLOR_BRIGHT];
}
@end
