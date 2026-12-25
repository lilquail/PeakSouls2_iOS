#pragma once
#import "GameFolder.h"

@protocol PSDiagnosticsDelegate
- (void)diagnosticsRunChecks;
- (void)diagnosticsPickGameFolder;
- (void)diagnosticsPickSteamFolder;
- (void)diagnosticsForgetFolder;
- (BOOL)diagnosticsCopyReport;
@end

// Dedicated modal DS2 "System Status" sheet for offline folder/EXE/archive verification.
@interface PSDiagnosticsSheet : UIViewController {
@public
    __weak id<PSDiagnosticsDelegate> delegate;
    NSString *revision;
    PSGameFolder *initialFolder;
    BOOL initialBusy;
}
- (void)updateFolder:(PSGameFolder *)folder progress:(NSString *)progress step:(unsigned)step;
@end
