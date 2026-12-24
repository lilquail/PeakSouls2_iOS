#pragma once
#import "GameFolder.h"
#import "SteamLogin.h"

#include "LaunchLayout.h"

PSHomeStep PSCurrentHomeStep(PSSteamLogin *login,PSGameFolder *folder,BOOL reading);
BOOL PSOfferLaunch(PSSteamLogin *login,PSGameFolder *folder);

@interface PSLaunchView : UIView
- (void)build:(id)controller revision:(NSString *)revision;
- (void)home:(PSSteamLogin *)login folder:(PSGameFolder *)folder reading:(BOOL)reading;
- (void)installProgress:(NSString *)title detail:(NSString *)detail fraction:(double)fraction;
- (void)arrange:(UIEdgeInsets)safe;
- (void)display:(PSGameFolder *)folder progress:(NSString *)progress step:(unsigned)step;
- (void)copied:(BOOL)success;
- (void)updateDisplayChoice;
- (void)launchStage:(PSLaunchPhase)phase;
- (void)elapsed:(unsigned)seconds;
- (void)endLoading;
@end
