#pragma once
#import "Platform.h"
#include "entry.h"
#include "steam_guard.h"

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
- (BOOL)fillNativeSession:(PSNativeSteamSession *)out;
- (unsigned)library;
- (void)checkOwnership;
- (NSString *)ownershipSummary;
- (NSString *)connectionLabel;
@end
