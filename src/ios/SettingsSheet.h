#pragma once
#import "Platform.h"

@protocol PSSettingsSheetDelegate
- (void)settingsOpenSteam;
- (void)settingsOpenReport;
- (void)settingsPickGameFolder;
- (void)settingsPickSteamFolder;
- (void)settingsDownload;
- (void)settingsDiscardDownload;
- (void)settingsDidChangePreferences;
@end

// Native iOS sheet (UINavigationController + UISheetPresentationController) for
// display orientation, aspect fit, controller preferences, and Steam/folder actions.
@interface PSSettingsSheet : UIViewController {
@public
    __weak id<PSSettingsSheetDelegate> delegate;
    BOOL canPickSteam;
    BOOL canDownload;
    BOOL partialGame;
    BOOL hasReport;
}
@end
