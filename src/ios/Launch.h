#pragma once
#import "GameFolder.h"
#import "SteamLogin.h"

BOOL PSOfferLaunch(PSSteamLogin *login,PSGameFolder *folder);

@interface PSLaunchView : UIView
- (void)build:(id)controller revision:(NSString *)revision;
- (void)home:(PSSteamLogin *)login folder:(PSGameFolder *)folder reading:(BOOL)reading;
- (void)arrange:(UIEdgeInsets)safe;
- (void)display:(PSGameFolder *)folder progress:(NSString *)progress step:(unsigned)step;
- (void)copied:(BOOL)success;
- (void)launchProgress:(NSString *)text;
@end
