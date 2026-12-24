#pragma once
#import "Platform.h"
#include "entry.h"
#include "steam_guard.h"
#include "steam_auth.h"

@protocol PSSteamObserver
- (void)steamDidChange;
@end

@interface PSSteamLogin : NSObject
- (void)attach:(UIViewController<PSSteamObserver> *)controller;
- (void)show;
- (void)connectSaved;
- (void)setGameRunning:(BOOL)running;
- (void)active:(BOOL)active;
- (void)cancel;
- (BOOL)busy;
- (BOOL)online;
- (BOOL)saved;
- (BOOL)inLibrary;
- (BOOL)hasTicket;
- (BOOL)checkingOwnership;
- (BOOL)canDownload;
// Borrowed only for the duration of the callback, NULL on refusal or disconnect.
- (void)requestDepot:(void (^)(const PSDepotAccess *))completion;
- (void)requestTokenFor:(NSString *)server completion:(void (^)(NSString *))completion;
- (void)cancelDepot;
- (BOOL)fillNativeSession:(PSNativeSteamSession *)out;
- (unsigned)library;
- (void)checkOwnership;
- (NSString *)ownershipSummary;
- (NSString *)connectionLabel;
@end
