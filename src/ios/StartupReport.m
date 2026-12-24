#import "StartupReport.h"
#import "LoginPlatform.h"
#import "UITheme.h"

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

@implementation PSStartupReport
- (UILabel *)caption:(NSString *)text size:(double)size color:(unsigned)color {
    UILabel *label = [UILabel new];
    label.text = text;
    label.textColor = PSInk(color);
    label.font = [UIFont systemFontOfSize:size weight:size > 18 ? 0.6 : 0.3];
    label.adjustsFontSizeToFitWidth = 1;
    label.minimumScaleFactor = 0.75;
    [self.view addSubview:label];
    return label;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = PSInk(PS_COLOR_PAPER);
    self.navigationItem.title = @"Scholar Startup";
    self.navigationItem.leftBarButtonItem =
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:0 target:self action:@selector(finishReport)];
    self.navigationItem.leftBarButtonItem.tintColor = PSInk(PS_COLOR_GOLD);

    UIBarButtonItem *shareItem = [[UIBarButtonItem alloc]
        initWithImage:[UIImage systemImageNamed:@"square.and.arrow.up"] style:0 target:self action:@selector(shareReport)];
    UIBarButtonItem *copyItem = [[UIBarButtonItem alloc]
        initWithImage:[UIImage systemImageNamed:@"doc.on.doc"] style:0 target:self action:@selector(copyDetails)];
    self.navigationItem.rightBarButtonItems = @[shareItem, copyItem];

    outcome = [self caption:summary ?: @"Last completed startup report" size:15 color:PS_COLOR_BRIGHT];
    outcome.numberOfLines = 3;

    body = [UITextView new];
    body.backgroundColor = PSInk(PS_COLOR_CARD);
    body.textColor = PSInk(PS_COLOR_BRIGHT);
    body.font = [UIFont monospacedSystemFontOfSize:12.5 weight:0.1];
    body.editable = 0;
    body.selectable = 1;
    body.text = details;
    PSSetRoundedCorners(body, 16.0);
    [self.view addSubview:body];

    feedback = [self caption:@"Reopen from Options → Last Startup Report." size:13 color:PS_COLOR_QUIET];
    feedback.numberOfLines = 2;

    UIColor *pillBg = PSHasLiquidGlass() ? nil : PSInk(PS_COLOR_CARD);
    copyButton = PSMakeGlassButton(@"Copy Details", @"doc.on.doc", 1, 0,
                                   PSInk(PS_COLOR_GOLD), PSInk(PS_COLOR_PAPER), self, @selector(copyDetails));
    share = PSMakeGlassButton(@"Share", @"square.and.arrow.up", 0, 0,
                              pillBg, PSInk(PS_COLOR_BRIGHT), self, @selector(shareReport));
    [self.view addSubview:copyButton];
    [self.view addSubview:share];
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
    body.frame = PSBox(x, top, w, footer - top - 40);
    feedback.frame = PSBox(x + 4, footer - 36, w - 8, 32);
    copyButton.frame = PSBox(x, footer, half, 48);
    share.frame = PSBox(x + half + 10, footer, half, 48);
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
