#pragma once
#import "Platform.h"

// Hardware GCController + on-screen touch gamepad feeding XInput player 0.
@interface PSGamepadOverlay : UIView
- (instancetype)initWithFrame:(CGRect)frame;
- (void)layoutForBounds:(CGRect)bounds safe:(UIEdgeInsets)safe;
- (void)startPolling;
- (void)stopPolling;
- (void)setMenuOpen:(BOOL)open;
- (void)toggleTouchControls;
- (void)refreshVisibility;
@property(readonly) BOOL touchControlsVisible;
@end
