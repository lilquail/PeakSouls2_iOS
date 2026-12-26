#pragma once
#import "Platform.h"

// Shared filesystem, alert, presentation, and report-formatting helpers.

static inline NSURL *PSAppDirectory(NSUInteger dir, NSString *subdir, BOOL create) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSURL *base = [fm URLForDirectory:dir inDomain:NSUserDomainMask
                    appropriateForURL:nil create:create error:0];
    NSURL *url = subdir ? [base URLByAppendingPathComponent:subdir isDirectory:1] : base;
    if (create && url && ![fm createDirectoryAtURL:url withIntermediateDirectories:1
                                        attributes:nil error:0])
        return nil;
    return url;
}

static inline NSURL *PSDocumentsDir(NSString *subdir, BOOL create) {
    return PSAppDirectory(NSDocumentDirectory, subdir, create);
}

static inline NSURL *PSAppSupportDir(NSString *subdir, BOOL create) {
    return PSAppDirectory(NSApplicationSupportDirectory, subdir, create);
}

static inline NSURL *PSSessionLogURL(BOOL create) {
    NSURL *dir = PSAppSupportDir(@"PeakSouls", create);
    return [dir URLByAppendingPathComponent:@"last_session.log" isDirectory:0];
}

// Skip any leading UTF-8 continuation bytes left when a fixed ring buffer wraps mid-character.
static inline NSString *PSSafeUTF8String(const char *s) {
    if (!s) return @"";
    while (((unsigned char)*s & 0xC0) == 0x80) ++s;
    return [NSString stringWithUTF8String:s] ?: [NSString stringWithFormat:@"%s", s];
}

#ifdef PS_DEVICE_TEST
static inline NSString *PSReportHeader(NSString *revision, NSString *section) {
    NSString *ios = [UIDevice currentDevice].systemVersion;
    if (section.length)
        return [NSString stringWithFormat:@"PeakSouls " PS_DEVICE_TEST " · %@ | %@ · iOS %@",
                revision, section, ios];
    return [NSString stringWithFormat:@"PeakSouls " PS_DEVICE_TEST " · %@ | iOS %@",
            revision, ios];
}
#endif

enum {
    PSAlertActionDefault     = 0,
    PSAlertActionCancel      = 1,
    PSAlertActionDestructive = 2,
};

static inline UIAlertController *PSMakeAlert(NSString *title, NSString *message) {
    return [UIAlertController alertControllerWithTitle:title message:message preferredStyle:1];
}

static inline void PSAlertAddAction(UIAlertController *alert, NSString *title,
                                    NSInteger style, void (^handler)(void)) {
    void (^wrap)(UIAlertAction *) = 0;
    if (handler) wrap = ^(UIAlertAction *a) { (void)a; handler(); };
    [alert addAction:[UIAlertAction actionWithTitle:title style:style handler:wrap]];
}

static inline void PSPresentNotice(UIViewController *host, NSString *title, NSString *message) {
    if (!host || host.presentedViewController) return;
    UIAlertController *a = PSMakeAlert(title, message);
    PSAlertAddAction(a, @"OK", PSAlertActionDefault, nil);
    [host presentViewController:a animated:1 completion:nil];
}

static inline void PSPresentConfirm(UIViewController *host, NSString *title, NSString *message,
                                    NSString *confirmTitle, NSString *cancelTitle,
                                    BOOL destructive, void (^onConfirm)(void)) {
    if (!host || host.presentedViewController) return;
    UIAlertController *a = PSMakeAlert(title, message);
    PSAlertAddAction(a, cancelTitle ?: @"Cancel", PSAlertActionCancel, nil);
    PSAlertAddAction(a, confirmTitle,
                     destructive ? PSAlertActionDestructive : PSAlertActionDefault, onConfirm);
    [host presentViewController:a animated:1 completion:nil];
}

// Retry presentation until any currently presented modal/alert finishes dismissing.
@interface UIViewController (PSPresentation)
- (void)ps_runWhenReady:(void (^)(void))block;
@end
