#pragma once
#import "Platform.h"
#import "SteamLogin.h"
#ifdef PS_AOT
#import "MetalD3D11.h"
#include "recomp_ios.h"
#endif
#include "entry.h"
#include "steam_guard.h"

@interface PSGameFolder : NSObject {
@public
    PSGameLayout layout;
    PSImageResult image;
    PSGroupStats group;
    PSPresence presence;
    unsigned guardChecks;
    BOOL presenceOK, attempting, nativeDirect, clientOK;
    double clientMS;
    PSNativeSteamSession nativeSession;
    PSLaunchImage *staged;
    PSLaunchResult launch;
    unsigned cancelled;
#ifdef PS_AOT
    PSMetalD3D11 *renderer;
    BOOL reachedAOT, cleanStop;
    unsigned exitCode;
#endif
    NSObject *observer;
    PSEntryReport entry;
    unsigned pages, stage, tail;
    double milliseconds, entryMS;
    BOOL saved, restored, imageOK, entryOK, groupOK, passed, diagnostic;
    NSString *message;
@private
    NSData *archiveBookmark;
    BOOL installedGame;
}
+ (NSURL *)installedFolder:(BOOL)client;
+ (NSURL *)saveFolder;
+ (BOOL)usingInstalledFolder:(BOOL)client;
+ (void)useInstalledFolder:(BOOL)client;
+ (BOOL)hasBookmark;
+ (BOOL)hasSteamFolder;
+ (BOOL)saveSteamFolder:(NSURL *)root;
+ (void)forgetSteam;
+ (void)forget;
- (void)inspect:(NSURL *)selection diagnostics:(BOOL)full notify:(NSObject *)target;
- (void)launchDirect:(NSObject *)target;
- (void)cancelLaunch;
- (NSString *)launchNote;
- (NSString *)launchDetails:(NSString *)revision;
- (NSString *)summaryFor:(NSString *)source;
@end
