#pragma once
#import "Platform.h"

// Hardware GCController + Liquid Glass on-screen touch gamepad feeding XInput player 0.
@interface PSGamepadOverlay : UIView
- (instancetype)initWithFrame:(CGRect)frame;
- (void)layoutForBounds:(CGRect)bounds safe:(UIEdgeInsets)safe;
- (void)startPolling;
- (void)stopPolling;
- (void)resetTouchInputs;
- (void)toggleTouchControls;
- (void)refreshVisibility;
@property(readonly) BOOL touchControlsVisible;
@property(readonly) BOOL hardwareControllerConnected;
@end
