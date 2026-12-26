#import "StartupReport.h"
#import "UITheme.h"
#import "DS2UI.h"
#ifdef PS_AOT
#include "recomp_ios.h"
#if __has_include(<mach/mach.h>)
#include <mach/mach.h>
_Static_assert(TASK_VM_INFO==22 && TASK_VM_INFO_REV1_COUNT==38 &&
               offsetof(task_vm_info_data_t,phys_footprint)==144,"Unexpected TASK_VM_INFO layout");
#else
extern unsigned mach_task_self_;
extern int task_info(unsigned task, unsigned flavor, int *out, unsigned *count);
#endif
#endif

NSString *const PSStartupReportKey = @"PSLastScholarStartup";

@implementation UIViewController (PSPresentation)
- (void)ps_runWhenReady:(void (^)(void))block {
    if (!block) return;
    if (self.presentedViewController) {
        [self performSelector:@selector(ps_runWhenReady:) withObject:[block copy] afterDelay:0.25];
        return;
    }
    block();
}
@end

void PSSaveStartupReport(NSString *report) {
    if (report.length)
        [[NSUserDefaults standardUserDefaults] setObject:report forKey:PSStartupReportKey];
}

NSString *PSLoadStartupReport(void) {
    return [[NSUserDefaults standardUserDefaults] stringForKey:PSStartupReportKey];
}

#ifdef PS_AOT
void PSSampleFootprint(PSMemorySample *m) {
    int words[38] = {0};
    unsigned count = 38;
    if (task_info(mach_task_self_, 22, words, &count) == 0 && count >= 38) {
        unsigned long long bytes = (unsigned long long)(unsigned)words[36] |
                                   ((unsigned long long)(unsigned)words[37] << 32);
        m->current = bytes;
        if (bytes > m->peak) m->peak = bytes;
        m->valid = 1;
    }
}

NSString *PSFormatMiB(unsigned long long bytes) {
    return bytes ? [NSString stringWithFormat:@"%.1f MiB", bytes / 1048576.0] : @"N/A";
}

NSString *PSReadLiveSessionLog(void) {
    char logBuf[4096];
    return PSAOTLogRead(logBuf, sizeof logBuf) ? PSSafeUTF8String(logBuf) : nil;
}

static NSString *psLogField(char *buf, const char *tag) {
    char *start = strstr(buf, tag);
    if (!start) return nil;
    start += __builtin_strlen(tag);
    char *end = strstr(start, "\n");
    if (!end || end == start) return nil;
    *end = 0;
    NSString *value = [NSString stringWithUTF8String:start];
    *end = '\n';
    return value;
}

NSString *PSRecoverUnfinishedSessionLog(NSString *revision) {
    const char *path = PSSessionLogURL(0).fileSystemRepresentation;
    if (!path) return nil;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return nil;
    // Keep the original build and session identity, even after an IPA update.
    // The shutdown/crash marker is at the END even for a long play session.
    char head[768], buf[4096];
    long nHead = read(fd, head, sizeof head - 1);
    head[nHead > 0 ? nHead : 0] = 0;
    NSString *header = psLogField(head, "[report] ");
    if (header.length)
        header = [header stringByReplacingOccurrencesOfString:@" | iOS "
                                                   withString:@" | Recovered crash log · iOS "];
    NSString *tag = psLogField(head, "[run] ");
    long long length = lseek(fd, 0, SEEK_END);
    BOOL clipped = length >= (long long)sizeof buf;
    if (lseek(fd, clipped ? length - (long long)sizeof buf + 1 : 0, SEEK_SET) < 0) {
        close(fd);
        return nil;
    }
    long total = 0;
    while (total < (long)(sizeof buf - 1)) {
        long n = read(fd, buf + total, (unsigned long)(sizeof buf - 1 - (unsigned long)total));
        if (n <= 0) break;
        total += n;
    }
    close(fd);
    if (total <= 0) return nil;
    buf[total] = '\0';
    // Clean sessions always finish with "[ui] folderReady done".
    if (strstr(buf, "[ui] folderReady done")) return nil;
    // Mark recovered so subsequent normal launches don't re-pop the same report.
    int wfd = open(path, O_WRONLY | O_APPEND);
    if (wfd >= 0) {
        const char marker[] = "[ui] folderReady done (recovered)\n";
        (void)write(wfd, marker, sizeof marker - 1);
        close(wfd);
    }
    char *tail = buf;
    if (clipped) {
        char *line = strstr(buf, "\n");
        if (line) tail = line + 1;
    }
    if (!header.length) header = PSReportHeader(revision, @"Recovered crash log");
    NSString *saved = PSLoadStartupReport();
    // A previous launch's report can outlive a crash during initial setup.
    BOOL matches = tag.length && saved.length && strstr(saved.UTF8String, tag.UTF8String);
    NSString *snapshot = matches ? [NSString stringWithFormat:@"\nLast checkpoint\n%@", saved] : @"";
    NSString *reason = strstr(tail, "[fault]") ? @"Native fault recorded." :
        strstr(tail, "[objc-exc]") ? @"Objective-C exception recorded." :
        strstr(tail, "[aot-fatal]") ? @"Compiled game error recorded." :
        @"No fault was recorded. The last event alone does not identify the cause.";
    return [NSString stringWithFormat:
        @"%@\nPrevious session ended before returning to the launcher. %@\n\nSession log:\n%@%@",
        header, reason, PSSafeUTF8String(tail), snapshot];
}

NSString *PSFormatLiveReport(NSString *revision, NSString *status, unsigned elapsedSec,
                             unsigned displayedFrames, PSMemorySample mem,
                             NSString *sessionTag, NSString *timingReport) {
    char perf[1024] = {0};
    PSAOTPerfReport(perf, sizeof perf);
    return [NSString stringWithFormat:
        @"%@\n%@ at %u s.\nDisplayed %u frames, footprint %@, sampled peak %@.\n%@\n%@\n%s",
        PSReportHeader(revision, @"Scholar startup"), status, elapsedSec,
        displayedFrames, PSFormatMiB(mem.current), PSFormatMiB(mem.peak),
        sessionTag, timingReport, perf];
}
#endif

void PSHandleUncaughtException(NSException *exc, NSString *revision) {
    NSString *stack = [exc.callStackSymbols componentsJoinedByString:@"\n"];
    NSString *report = [NSString stringWithFormat:
        @"%@\nName: %@\nReason: %@\n\nStack:\n%@",
        PSReportHeader(revision, @"Uncaught Objective-C Exception"),
        exc.name ?: @"(unknown)", exc.reason ?: @"(none)", stack ?: @"(unavailable)"];
#ifdef PS_AOT
    const char *utf8 = report.UTF8String;
    if (utf8) PSAOTLogLine("objc-exc", utf8);
    PSAOTLogFlush();
    NSString *logText = PSReadLiveSessionLog();
    if (logText.length)
        report = [NSString stringWithFormat:@"%@\n\nSession log:\n%@", report, logText];
#endif
    PSSaveStartupReport(report);
}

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
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = PSInk(PS_COLOR_PAPER);
    self.navigationItem.title = @"SCHOLAR STARTUP";
    self.navigationItem.rightBarButtonItem =
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:0 target:self action:@selector(finishReport)];
    self.navigationItem.rightBarButtonItem.tintColor = PSInk(PS_COLOR_GOLD);

    outcome = PSDS2MakeLabel(self.view, PSFontBodyBold(16.5), PS_COLOR_BRIGHT);
    outcome.text = summary ?: @"Last completed startup report";
    outcome.numberOfLines = 3;

    logFrame = [PSDS2Panel panelWithFillAlpha:0.94 headerHeight:34.0];
    [self.view addSubview:logFrame];
    logIcon = [PSDS2GlyphView glyph:PSDS2IconScroll color:PS_COLOR_IRON_HI];
    [logFrame addSubview:logIcon];
    logHeader = PSDS2MakeLabel(logFrame, PSFontBodyBold(15.0), PS_COLOR_BRIGHT);
    logHeader.text = @"Startup Log";

    body = [UITextView new];
    body.backgroundColor = [UIColor clearColor];
    body.textColor = PSInk(PS_COLOR_BRIGHT);
    body.font = [UIFont monospacedSystemFontOfSize:12.0 weight:0.1];
    body.editable = 0;
    body.selectable = 1;
    body.text = details;
    [logFrame addSubview:body];

    feedback = PSDS2MakeLabel(self.view, PSFontBody(14.0), PS_COLOR_QUIET);
    feedback.text = @"Reopen from Options → Last Startup Report.";
    feedback.numberOfLines = 2;

    dsCopy = [PSDS2Button buttonWithStyle:PSDS2ButtonPrimary title:@"COPY DETAILS" icon:PSDS2IconCopy
                                accentRGB:PS_COLOR_CRIMSON titleRGB:0xf6f0e2 titleSize:14.0
                                   target:self action:@selector(copyDetails)];
    dsShare = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Share" icon:PSDS2IconShare
                                 accentRGB:PS_COLOR_IRON titleRGB:PS_COLOR_BRIGHT titleSize:15.0
                                    target:self action:@selector(shareReport)];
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
