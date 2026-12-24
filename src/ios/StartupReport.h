#pragma once
#import "Platform.h"

// Only the most recent, already redacted startup report survives dismissal or an
// app restart. Never serialize guest state.
extern NSString *const PSStartupReportKey;

BOOL PSWriteReportToPasteboard(NSString *text);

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
