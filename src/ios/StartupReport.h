#pragma once
#import "UIHelpers.h"

// Only the most recent, already redacted startup report survives dismissal or an
// app restart. Never serialize guest state.
extern NSString *const PSStartupReportKey;

BOOL PSWriteReportToPasteboard(NSString *text);
void PSSaveStartupReport(NSString *report);
NSString *PSLoadStartupReport(void);
void PSHandleUncaughtException(NSException *exc, NSString *revision);

#ifdef PS_AOT
typedef struct {
    unsigned long long current, peak;
    BOOL valid;
} PSMemorySample;

void PSSampleFootprint(PSMemorySample *m);
NSString *PSFormatMiB(unsigned long long bytes);
NSString *PSReadLiveSessionLog(void);
NSString *PSRecoverUnfinishedSessionLog(NSString *revision);
NSString *PSFormatLiveReport(NSString *revision, NSString *status, unsigned elapsedSec,
                             unsigned displayedFrames, PSMemorySample mem,
                             NSString *sessionTag, NSString *timingReport);
#endif

@interface PSStartupReport : UIViewController {
@public
    NSString *details;
    NSString *summary;
@private
    UILabel *outcome;
    UILabel *feedback;
    UITextView *body;
}
@end
