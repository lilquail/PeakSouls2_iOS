#pragma once
#import "SteamLogin.h"

@protocol PSInstallObserver
- (void)installProgress:(NSString *)title detail:(NSString *)detail fraction:(double)fraction;
- (void)installFinished:(NSString *)error game:(BOOL)game;
@end

@interface PSSteamInstall : NSObject
+ (BOOL)hasPartialGame;
+ (BOOL)discardPartialGame;
- (void)start:(PSSteamLogin *)login game:(BOOL)game observer:(id<PSInstallObserver>)observer;
- (void)pause;
@end
