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
    UILabel *title;
    UILabel *outcome;
    UILabel *feedback;
    UITextView *body;
    UIButton *done;
    UIButton *copyButton;
    UIButton *share;
}
@end
