#pragma once
#import "UITheme.h"

// Shared by the launcher and the live overlay. The owner decides when to
// persist a selection, so dragging the in-game slider never resizes the GPU.
@interface PSRenderScaleControl : UIControl
@property(readonly) unsigned preset;
@property(readonly) unsigned percent;
@property(readonly) double controlHeight;
- (void)setNativeSize:(PSRenderSize)size;
@end

#ifdef PS_AOT
#import "MetalD3D11.h"
@interface PSGameDisplayMenu : UIView
- (instancetype)initWithRenderer:(PSMetalD3D11 *)renderer native:(PSRenderSize)native
                         current:(PSRenderSize)current motion:(PSMotionView)motion
                          target:(id)target apply:(SEL)apply cancel:(SEL)cancel;
@property(readonly) unsigned preset;
@property(readonly) unsigned percent;
@property(readonly) PSRenderSize renderSize;
@property(readonly) PSMotionView motionView;
@end
#endif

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
