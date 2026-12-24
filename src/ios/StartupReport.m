#import "StartupReport.h"
#import "LoginPlatform.h"
#import "UITheme.h"
#import "DS2UI.h"

NSString *const PSStartupReportKey = @"PSLastScholarStartup";

BOOL PSWriteReportToPasteboard(NSString *text) {
    if (!text.length) return 0; // Assigning nil would empty the clipboard.
    UIPasteboard *board = [UIPasteboard generalPasteboard];
    if (!board) return 0;
    NSInteger before = board.changeCount;
    board.string = text;
    // Inspect only a write that changed the pasteboard. Never log its contents.
    if (board.changeCount != before && [text isEqualToString:board.string]) return 1;
    NSData *utf8 = [text dataUsingEncoding:4];
    if (!utf8.length) return 0;
    before = board.changeCount;
    [board setData:utf8 forPasteboardType:@"public.utf8-plain-text"];
    return board.changeCount != before && [text isEqualToString:board.string];
}

@implementation PSStartupReport {
    PSDS2Panel *logFrame;
    PSDS2GlyphView *logIcon;
    UILabel *logHeader;
    PSDS2Button *dsCopy, *dsShare;
}
- (UILabel *)caption:(NSString *)text size:(double)size bold:(BOOL)bold color:(unsigned)color {
    UILabel *label = [UILabel new];
    label.text = text;
    label.textColor = PSInk(color);
    label.font = bold ? PSFontBodyBold(size) : PSFontBody(size);
    label.adjustsFontSizeToFitWidth = 1;
    label.minimumScaleFactor = 0.75;
    PSApplyTextShadow(label, 0.85);
    [self.view addSubview:label];
    return label;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = PSInk(PS_COLOR_PAPER);
    self.navigationItem.title = @"SCHOLAR STARTUP";
    self.navigationItem.leftBarButtonItem =
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:0 target:self action:@selector(finishReport)];
    self.navigationItem.leftBarButtonItem.tintColor = PSInk(PS_COLOR_GOLD);

    UIBarButtonItem *shareItem = [[UIBarButtonItem alloc]
        initWithImage:[UIImage systemImageNamed:@"square.and.arrow.up"] style:0 target:self action:@selector(shareReport)];
    UIBarButtonItem *copyItem = [[UIBarButtonItem alloc]
        initWithImage:[UIImage systemImageNamed:@"doc.on.doc"] style:0 target:self action:@selector(copyDetails)];
    self.navigationItem.rightBarButtonItems = @[shareItem, copyItem];

    outcome = [self caption:summary ?: @"Last completed startup report" size:16.5 bold:1 color:PS_COLOR_BRIGHT];
    outcome.numberOfLines = 3;

    logFrame = [PSDS2Panel panelWithFillAlpha:0.94 headerHeight:34.0];
    [self.view addSubview:logFrame];
    logIcon = [PSDS2GlyphView glyph:PSDS2IconScroll color:PS_COLOR_IRON_HI];
    [logFrame addSubview:logIcon];
    logHeader = [UILabel new];
    logHeader.text = @"Startup Log";
    logHeader.font = PSFontBodyBold(15.0);
    logHeader.textColor = PSInk(PS_COLOR_BRIGHT);
    PSApplyTextShadow(logHeader, 0.85);
    [logFrame addSubview:logHeader];

    body = [UITextView new];
    body.backgroundColor = [UIColor clearColor];
    body.textColor = PSInk(PS_COLOR_BRIGHT);
    body.font = [UIFont monospacedSystemFontOfSize:12.0 weight:0.1];
    body.editable = 0;
    body.selectable = 1;
    body.text = details;
    [logFrame addSubview:body];

    feedback = [self caption:@"Reopen from Options → Last Startup Report." size:14.0 bold:0 color:PS_COLOR_QUIET];
    feedback.numberOfLines = 2;

    dsCopy = [PSDS2Button buttonWithStyle:PSDS2ButtonPrimary title:@"COPY DETAILS" icon:PSDS2IconCopy
                                   target:self action:@selector(copyDetails)];
    dsCopy.titleSize = 14.0;
    [dsCopy setTitle:@"COPY DETAILS" icon:PSDS2IconCopy style:PSDS2ButtonPrimary
           accentRGB:PS_COLOR_CRIMSON titleRGB:0xf6f0e2];

    dsShare = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Share" icon:PSDS2IconShare
                                    target:self action:@selector(shareReport)];
    dsShare.titleSize = 15.0;
    [dsShare setTitle:@"Share" icon:PSDS2IconShare style:PSDS2ButtonSecondary
            accentRGB:PS_COLOR_IRON titleRGB:PS_COLOR_BRIGHT];

    [self.view addSubview:dsCopy];
    [self.view addSubview:dsShare];
}
- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    UIEdgeInsets safe = self.view.safeAreaInsets;
    CGSize size = self.view.bounds.size;
    double x = safe.left + 16, y = safe.top + 8, w = size.width - x - safe.right - 16;
    double footer = size.height - safe.bottom - 58, half = (w - 10) / 2;
    if (w < 120 || footer < y + 120) return;
    double h = summary.length ? 54 : 28;
    outcome.frame = PSBox(x, y, w, h);
    double top = y + h + 8;
    double frameH = footer - top - 40;
    logFrame.frame = PSBox(x, top, w, frameH);
    logIcon.frame = PSBox(12, 9, 16, 16);
    logHeader.frame = PSBox(34, 6, w - 46, 22);
    body.frame = PSBox(8, 38, w - 16, frameH > 46 ? frameH - 46 : 0);
    feedback.frame = PSBox(x + 4, footer - 36, w - 8, 32);
    dsCopy.frame = PSBox(x, footer, half, 48);
    dsShare.frame = PSBox(x + half + 10, footer, half, 48);
}
- (void)copyDetails {
    BOOL copied = PSWriteReportToPasteboard(details);
    PSHapticImpact(PSImpactLight);
    feedback.textColor = PSInk(copied ? PS_COLOR_GOOD : PS_COLOR_BAD);
    feedback.text = copied
        ? [NSString stringWithFormat:@"Copied %lu characters.", (unsigned long)details.length]
        : @"Couldn’t confirm the copy. Use Share or select text above.";
}
- (void)shareReport {
    if (self.presentedViewController || !details.length) return;
    UIActivityViewController *sheet = [[UIActivityViewController alloc]
        initWithActivityItems:@[details] applicationActivities:nil];
    if (sheet) [self presentViewController:sheet animated:1 completion:nil];
}
- (void)finishReport {
    [self dismissViewControllerAnimated:1 completion:nil];
}
@end
