#import "SteamLogin.h"
#import "LoginPlatform.h"
#include "steam_auth.h"

// No access to a folder, the guest, dev server, pasteboard or report buffers.
// All state transitions and URLSession completions run on the main queue.
static uint64_t nowMS(void) { return (uint64_t)(CACurrentMediaTime()*1000); }
static uint64_t unixSeconds(void) {
    struct timespec t;
    return !clock_gettime(CLOCK_REALTIME,&t) && t.tv_sec>0 ? (uint64_t)t.tv_sec : 0;
}
static PSBytes view(NSData *d) {
    return d.length>1048576 ? (PSBytes){0} : (PSBytes){d.bytes,(unsigned)d.length};
}
static NSData *copyBytes(PSBytes b) { return [NSData dataWithBytes:b.p length:b.n]; }
static void clearBytes(void *p,unsigned n) {
    volatile uint8_t *bytes=p;
    while (n--) *bytes++=0;
}

static BOOL interrupted(NSError *error) {
    if ([error.domain isEqualToString:NSURLErrorDomain])
        return error.code==NSURLErrorNetworkConnectionLost || error.code==NSURLErrorTimedOut ||
            error.code==NSURLErrorNotConnectedToInternet || error.code==NSURLErrorCannotConnectToHost;
    if ([error.domain isEqualToString:NSPOSIXErrorDomain])
        return error.code==ENOTCONN || error.code==ECONNRESET || error.code==EPIPE ||
            error.code==ECONNABORTED || error.code==ETIMEDOUT;
    return 0;
}

static NSData *encrypt(PSRSAKey *key,NSString *password) {
    NSData *plain=[password dataUsingEncoding:4];
    if (!plain.length || plain.length>245) return nil;
    NSDictionary *options=@{(__bridge id)kSecAttrKeyType:(__bridge id)kSecAttrKeyTypeRSA,
                            (__bridge id)kSecAttrKeyClass:(__bridge id)kSecAttrKeyClassPublic};
    NSData *publicKey=[NSData dataWithBytes:key->der length:sizeof key->der];
    SecKeyRef rsa=SecKeyCreateWithData((__bridge CFDataRef)publicKey,(__bridge CFDictionaryRef)options,0);
    if (!rsa) return nil;
    CFDataRef encrypted=SecKeyCreateEncryptedData(rsa,kSecKeyAlgorithmRSAEncryptionPKCS1,(__bridge CFDataRef)plain,0);
    CFRelease(rsa);
    if (!encrypted) return nil;
    NSData *encoded=[(__bridge NSData *)encrypted base64EncodedDataWithOptions:0];
    CFRelease(encrypted);
    return encoded;
}

static NSDictionary *keychainQuery(id extraKey, id extraVal, id extraKey2, id extraVal2) {
    if (extraKey2) {
        return @{(__bridge id)kSecClass:(__bridge id)kSecClassGenericPassword,
                 (__bridge id)kSecAttrService:@"dev.peaksouls.deviceprobe.steam.login.v1",
                 (__bridge id)kSecAttrAccount:@"client",
                 (__bridge id)kSecAttrSynchronizable:(__bridge id)kCFBooleanFalse,
                 extraKey:extraVal,
                 extraKey2:extraVal2};
    }
    if (extraKey) {
        return @{(__bridge id)kSecClass:(__bridge id)kSecClassGenericPassword,
                 (__bridge id)kSecAttrService:@"dev.peaksouls.deviceprobe.steam.login.v1",
                 (__bridge id)kSecAttrAccount:@"client",
                 (__bridge id)kSecAttrSynchronizable:(__bridge id)kCFBooleanFalse,
                 extraKey:extraVal};
    }
    return @{(__bridge id)kSecClass:(__bridge id)kSecClassGenericPassword,
             (__bridge id)kSecAttrService:@"dev.peaksouls.deviceprobe.steam.login.v1",
             (__bridge id)kSecAttrAccount:@"client",
             (__bridge id)kSecAttrSynchronizable:(__bridge id)kCFBooleanFalse};
}
static NSDictionary *item(void) { return keychainQuery(nil, nil, nil, nil); }
static int saveSignIn(PSBytes name,PSBytes renewal) {
    // One-byte account length, account and renewal only. Never overwrite an
    // existing login and never store a password, approval code or access token.
    unsigned n=name.n+renewal.n+1;
    NSMutableData *record=[NSMutableData dataWithLength:n];
    uint8_t *p=record.mutableBytes;
    if (!p) return 0;
    *p=(uint8_t)name.n;
    __builtin_memcpy(p+1,name.p,name.n);
    __builtin_memcpy(p+1+name.n,renewal.p,renewal.n);
    NSDictionary *attributes=keychainQuery(
        (__bridge id)kSecAttrAccessible,(__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
        (__bridge id)kSecValueData,record);
    int status=SecItemAdd((__bridge CFDictionaryRef)attributes,0);
    clearBytes(p,n);
    return status==0;
}

// Accept only WebSocket endpoints advertised by Steam's HTTPS directory.
// Returns up to 16 validated :443 endpoints (plus non-443 fallback) so reconnects
// can rotate past a flaky CM node.
static NSArray *endpoints(NSData *data) {
    if (!data.length || data.length>1048576) return nil;
    NSDictionary *outer=[NSJSONSerialization JSONObjectWithData:data options:0 error:0];
    if (![outer isKindOfClass:[NSDictionary class]]) return nil;
    NSDictionary *response=outer[@"response"];
    if (![response isKindOfClass:[NSDictionary class]]) return nil;
    NSArray *rows=response[@"serverlist"];
    if (![rows isKindOfClass:[NSArray class]] || rows.count>4096) return nil;
    id list[16];
    NSUInteger count=0;
    NSString *fallback=nil;
    for (NSUInteger i=0;i<rows.count && count<16;i++) {
        NSDictionary *row=rows[i];
        if (![row isKindOfClass:[NSDictionary class]] || ![@"websockets" isEqual:row[@"type"]] ||
            ![@"steamglobal" isEqual:row[@"realm"]]) continue;
        NSString *host=row[@"endpoint"];
        if (![host isKindOfClass:[NSString class]] || host.length>100) continue;
        NSData *bytes=[host dataUsingEncoding:4];
        if (!PSAuthEndpoint(bytes.bytes,(unsigned)bytes.length)) continue;
        if ([host hasSuffix:@":443"]) list[count++]=host;
        else if (!fallback) fallback=host;
    }
    if (!count && fallback) list[count++]=fallback;
    return count ? [NSArray arrayWithObjects:list count:count] : nil;
}

// Resolve a single matching reply. CM can group multiple length-prefixed
// messages, optionally gzip encoded. Bound both nesting and expansion.
static int visitMessages(PSBytes input,unsigned depth,int (^visit)(PSBytes)) {
    uint32_t envelope;
    if (input.n<4) return 0;
    __builtin_memcpy(&envelope,input.p,4);
    if (envelope!=0x80000001u) return visit(input);
    PSBytes body;
    unsigned value=0;
    if (depth || PSAuthRead(input,1,&body,&value)!=PS_FRAME_MULTI) return 0;
    __attribute__((objc_precise_lifetime)) NSMutableData *buffer=nil;
    if (value) {
        buffer=[NSMutableData dataWithLength:value];
        if (!buffer.mutableBytes) return 0;
        z_stream z={0};
        z.next_in=(unsigned char *)body.p;
        z.avail_in=body.n;
        z.next_out=buffer.mutableBytes;
        z.avail_out=value;
        if (inflateInit2_(&z,31,zlibVersion(),sizeof z)) return 0;
        int valid=inflate(&z,Z_FINISH)==Z_STREAM_END && !z.avail_out && !z.avail_in;
        inflateEnd(&z);
        if (!valid) return 0;
        body=(PSBytes){buffer.mutableBytes,value};
    }
    for (unsigned count=0;body.n;count++) {
        unsigned n;
        if (count>=256 || body.n<4) return 0;
        __builtin_memcpy(&n,body.p,4);
        if (n>body.n-4 || !visitMessages((PSBytes){body.p+4,n},depth+1,visit)) return 0;
        body.p+=4+n;
        body.n-=4+n;
    }
    return 1;
}

@interface PSSteamLogin () <NSURLSessionTaskDelegate> {
    __weak UIViewController<PSSteamObserver> *host;
    NSURLSession *session;
    NSURLSessionWebSocketTask *socket;
    NSURL *address;
    NSArray *cmHosts;
    NSUInteger cmIndex;
    NSData *account;
    PSRSAKey key;
    PSGuard guard;
    uint64_t job,timeout;
    unsigned phase,ignored;
    BOOL remember,waiting,foreground,switched,gameRunning;
    BOOL hasSaved,usingSaved,clientStarted,closing,saveFailed;
    BOOL userDisconnected,autoConnectPending;
    unsigned reconnectAttempts;
    PSCM cm;
    PSNativeSteamSession cached;
    uint32_t ticketExpiry;
    uint64_t nextBeat,liveUntil,queryDeadline;
    uint64_t depotJob,depotDeadline;
    unsigned depotAction;
    PSDepotAccess depot;
    void (^depotCompletion)(const PSDepotAccess *);
    NSString *notice;
}
@end

@implementation PSSteamLogin
- (void)attach:(UIViewController<PSSteamObserver> *)controller {
    host=controller;
    hasSaved=SecItemCopyMatching((__bridge CFDictionaryRef)item(),0)==0;
}
- (BOOL)busy { return (session && (!cm.session || closing)) || autoConnectPending; }
- (BOOL)online { return cm.session && !closing; }
- (BOOL)saved { return hasSaved; }
- (BOOL)canDownload {
    if (!socket || closing || !PSCMCanDownload(&cm)) return 0;
    if (!ticketExpiry) return 1; // Unrecognized layouts are live-only.
    uint64_t now=unixSeconds();
    return now && now<ticketExpiry;
}
- (void)finishDepot:(BOOL)success {
    void (^completion)(const PSDepotAccess *)=depotCompletion;
    depotCompletion=nil;
    depotJob=depotDeadline=0;
    if (completion) completion(success ? &depot : 0);
    clearBytes(&depot,sizeof depot);
}
- (void)cancelDepot { [self finishDepot:0]; }
- (void)sendDepot:(unsigned)action server:(NSString *)server {
    depotAction=action;
    arc4random_buf(&depotJob,sizeof depotJob);
    depotJob=(depotJob>>1)|1;
    depotDeadline=nowMS()+25000;
    PSFrame packet;
    BOOL valid=action==PS_CDN_TOKEN ? PSCMTokenRequest(&packet,&cm,view([server dataUsingEncoding:4]),depotJob) :
        PSCMContentRequest(&packet,&cm,action,depotJob);
    if (!self.canDownload || !valid) {
        [self cancelDepot];
        return;
    }
    NSData *data=[NSData dataWithBytes:packet.data length:packet.n];
    NSURLSessionWebSocketTask *task=socket;
    uint64_t current=depotJob;
    [task sendMessage:[[NSURLSessionWebSocketMessage alloc] initWithData:data] completionHandler:^(NSError *err){
        if (err && task==self->socket && current==self->depotJob) [self cancelDepot];
    }];
}
- (void)requestDepot:(void (^)(const PSDepotAccess *))completion {
    if (depotJob || !self.canDownload) { completion(0); return; }
    depotCompletion=completion;
    [self sendDepot:PS_DEPOT_KEY server:nil];
}
- (void)requestTokenFor:(NSString *)server completion:(void (^)(NSString *))completion {
    if (depotJob || !self.canDownload) { completion(nil); return; }
    depotCompletion=^(const PSDepotAccess *grant){
        completion(grant ? [NSString stringWithUTF8String:grant->token] : nil);
    };
    [self sendDepot:PS_CDN_TOKEN server:server];
}
- (BOOL)inLibrary {
    return self.online && cm.library==PS_LIBRARY_LISTED;
}
- (BOOL)checkingOwnership {
    return cm.session && !closing &&
        (cm.library==PS_LIBRARY_PENDING || cm.ticketState==PS_TICKET_PENDING);
}
- (BOOL)hasTicket {
    if (self.canDownload) return 1;
    // Bridge only an automatic reconnect for the same remembered account.
    // An explicit refresh, cancellation or negative reply invalidates the cache.
    if (!cached.steamId || !ticketExpiry || closing || userDisconnected || !hasSaved ||
        !(autoConnectPending || usingSaved) || (cm.user && cm.user!=cached.steamId) ||
        (cm.session && cm.library!=PS_LIBRARY_PENDING)) return 0;
    uint64_t now=unixSeconds();
    return now && now<ticketExpiry;
}
- (void)updateOwnership {
    if (cm.library==PS_LIBRARY_LISTED && cm.ticketState==PS_TICKET_NONE) {
        PSBytes prior={cached.ticket,cached.ticketLength};
        if (usingSaved && PSCMResumeTicket(&cm,prior,unixSeconds())) return;
        [self clearCachedTicket];
        [self command:PS_CM_OWNERSHIP];
        return;
    }

    [self clearCachedTicket];
    if (!PSCMCanDownload(&cm)) return;
    ticketExpiry=PSCMTicketExpiry((PSBytes){cm.ticket,cm.ticketLength},cm.user);
    if (!ticketExpiry) return;
    if (unixSeconds()>=ticketExpiry) {
        [self clearCachedTicket];
        cm.ticketState=PS_TICKET_FAILED;
        return;
    }
    if (hasSaved) [self fillNativeSession:&cached];
}
- (BOOL)fillNativeSession:(PSNativeSteamSession *)out {
    if (!out || !self.hasTicket) return 0;
    if (cm.ticketState==PS_TICKET_RECEIVED) {
        *out=(PSNativeSteamSession){0};
        out->steamId=cm.user;
        out->appId=PS_SCHOLAR_APP_ID;
        out->ticketLength=cm.ticketLength;
        __builtin_memcpy(out->ticket,cm.ticket,cm.ticketLength);
    } else *out=cached;
    return 1;
}
- (void)clearCachedTicket {
    ticketExpiry=0;
    clearBytes(&cached,sizeof cached);
}
- (unsigned)library {
    return cm.library;
}
- (NSString *)ownershipSummary {
    if (self.hasTicket) return @"iPhone Steam received the Scholar ownership ticket.";
    switch (cm.ticketState) {
    case PS_TICKET_RECEIVED: return @"iPhone Steam received the Scholar ownership ticket.";
    case PS_TICKET_PENDING: return @"iPhone Steam is waiting for the ownership ticket.";
    case PS_TICKET_FAILED: return [NSString stringWithFormat:@"No matching ownership ticket on iPhone (result %u).",cm.ticketResult];
    case PS_TICKET_TIMEOUT: return @"The iPhone ownership request timed out.";
    default: return @"No iPhone ownership ticket result for this session.";
    }
}
- (NSString *)connectionLabel {
    if (closing) return @"Disconnecting";
    if (cm.session) return @"Online";
    if (autoConnectPending) return @"Reconnecting";
    if (clientStarted || usingSaved) return @"Connecting";
    if (waiting || phase==PS_POLL || phase==PS_CODE || guard.client) return @"Steam Guard";
    if (session) return @"Signing in";
    return @"Offline";
}
- (void)dropTransport {
    [self cancelDepot];
    [NSObject cancelPreviousPerformRequestsWithTarget:self];
    [session invalidateAndCancel];
    session=nil;
    socket=nil;
    address=nil;
    clearBytes(&cm,sizeof cm);
    usingSaved=clientStarted=closing=saveFailed=0;
    nextBeat=liveUntil=queryDeadline=0;
    account=nil;
    waiting=0;
    switched=0;
    timeout=job=0;
    phase=0;
    remember=0;
    PSGuardClear(&guard);
    clearBytes(&key,sizeof key);
}
- (void)cancel {
    autoConnectPending=0;
    reconnectAttempts=0;
    notice=nil;
    [self clearCachedTicket];
    [self dropTransport];
    [host steamDidChange];
}
- (void)setGameRunning:(BOOL)running {
    gameRunning=running;
    if (running) {
        // Offline gameplay already received its ownership ticket in nativeSession.
        // Drop the idle Steam CM WebSocket and 1 Hz tick while playing so Wi-Fi/cellular
        // radios can sleep; saved sessions auto-reconnect on exit with cached ticket intact.
        if (hasSaved && !closing) {
            autoConnectPending=0;
            [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(runAutoReconnect) object:nil];
            if (session) [self dropTransport];
        }
        return;
    }
    if (foreground && hasSaved && !userDisconnected && !session && !autoConnectPending) {
        [self scheduleAutoReconnect:0.5];
    } else if (foreground && notice) {
        [self displayNotice];
    }
}
- (void)connectSaved {
    if (!hasSaved || session || closing) return;
    userDisconnected=0;
    autoConnectPending=0;
    reconnectAttempts=0;
    [self connect:nil persist:1];
}
- (void)scheduleAutoReconnect:(double)delay {
    if (!foreground || gameRunning || !hasSaved || userDisconnected || session ||
        autoConnectPending || reconnectAttempts>=5) return;
    autoConnectPending=1;
    [host steamDidChange];
    [self performSelector:@selector(runAutoReconnect) withObject:nil afterDelay:delay];
}
- (void)runAutoReconnect {
    if (!autoConnectPending) return;
    autoConnectPending=0;
    if (!hasSaved || userDisconnected || session || closing) { [host steamDidChange]; return; }
    if (!foreground || gameRunning) return;
    ++reconnectAttempts;
    [self connect:nil persist:1];
}
- (void)present:(UIAlertController *)alert {
    [host presentViewController:alert animated:1 completion:nil];
}
- (void)displayNotice {
    if (!foreground || gameRunning || !notice || !host) return;
    if (host.presentedViewController) {
        [self performSelector:@selector(displayNotice) withObject:nil afterDelay:0.35];
        return;
    }
    UIAlertController *a=[UIAlertController alertControllerWithTitle:@"PeakSouls · Steam" message:notice preferredStyle:1];
    notice=nil;
    [a addAction:[UIAlertAction actionWithTitle:@"OK" style:0 handler:nil]];
    [self present:a];
}
- (void)finish:(NSString *)message {
    [self cancel];
    notice=message;
    [self displayNotice];
}
- (void)fail:(NSString *)reason {
    NSString *where=phase==PS_KEY ? @"Account key" : phase==PS_BEGIN ? @"Sign-in" :
        phase==PS_CODE ? @"Guard code" : phase==PS_POLL ? @"Approval" : @"Connection";
    [self finish:[NSString stringWithFormat:@"%@ stopped%@. %@ No sign-in saved.",where,
        guard.reconnected ? @" after reconnect" : @"",reason]];
}
- (void)openSocket {
    socket=[session webSocketTaskWithURL:address];
    if (!socket) { [self fail:@"Could not open the connection."]; return; }
    socket.maximumMessageSize=1048576;
    [socket resume];
    [self send:PS_HELLO secret:nil];
}
- (BOOL)recoverPoll {
    if (phase!=PS_POLL || !job || !address || !PSGuardReconnect(&guard,nowMS())) return 0;
    // Drop the transport before cancelling it. Late completions must never
    // affect the replacement poll, even if they arrive after foregrounding.
    NSURLSessionWebSocketTask *old=socket;
    socket=nil;
    job=0;
    waiting=1;
    timeout=guard.deadline;
    [old cancel];
    return 1;
}
- (void)transportError:(NSError *)error operation:(NSString *)operation {
    // User cancellation already invalidated the task, so its completion
    // cannot reach here. iOS may also cancel a task during an app switch.
    BOOL suspended=switched && [error.domain isEqualToString:NSURLErrorDomain] && error.code==NSURLErrorCancelled;
    if (usingSaved && (suspended || interrupted(error))) { [self clientError:error]; return; }
    if ((suspended || interrupted(error)) && [self recoverPoll]) return;
    [self fail:[NSString stringWithFormat:@"%@ failed (network %ld).",operation,(long)error.code]];
}
- (void)tick {
    if (!session) return;
    uint64_t now=nowMS();
    if (clientStarted) {
        if (closing && now>=timeout) { [self cancel]; return; }
        if (!closing) [self serviceClient:now];
        if (session) [self performSelector:@selector(tick) withObject:nil afterDelay:1.0];
        return;
    }
    if (usingSaved && now>=timeout) { [self clientError:nil]; return; }
    if (guard.deadline && now>=guard.deadline) {
        [self finish:@"The two-minute Steam Guard request expired. No sign-in saved."];
        return;
    }
    if (now>=timeout && ![self recoverPoll]) {
        [self fail:@"Timed out waiting for a response."];
        return;
    }
    if (foreground && waiting && !job && now>=guard.next) {
        waiting=0;
        if (!socket) [self openSocket];
        else [self send:PS_POLL secret:nil];
    }
    if (session) [self performSelector:@selector(tick) withObject:nil afterDelay:0.4];
}
- (void)active:(BOOL)active {
    if (foreground==active) return;
    foreground=active;
    if (!active && session) switched=1;
    if (!active && autoConnectPending) {
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(runAutoReconnect) object:nil];
        autoConnectPending=0;
    }
    if (active) {
        if (cm.session && socket && !closing) {
            // An overdue tick can run before the first pong after suspension.
            // Give a stale connection one short probe before replacing it.
            uint64_t now=nowMS();
            liveUntil=now+5000;
            if ((cm.query || cm.ticketJob) && queryDeadline<now+5000) queryDeadline=now+5000;
            if (now>=nextBeat) [self sendHeartbeat:now];
            else [self probeClient];
        } else if (hasSaved && !userDisconnected && !session && !autoConnectPending && !gameRunning) {
            reconnectAttempts=0;
            [self scheduleAutoReconnect:0.1];
        }
        if (notice && !gameRunning) [self displayNotice];
    }
}
- (void)prompt:(unsigned)op {
    if (!session) return;
    if (!foreground || host.presentedViewController) {
        [self performSelector:op==PS_CODE ? @selector(codePrompt) : @selector(passwordPrompt)
                   withObject:nil afterDelay:0.3];
        return;
    }
    BOOL password=op==PS_BEGIN;
    NSString *message=password ? @"Enter your Steam password in PeakSouls. It is encrypted on this phone for Valve and never saved." :
        guard.method==PS_DEVICE_CODE ? @"Enter the five-character code from your Steam Mobile app." :
        @"Enter the five-character Steam Guard code from your email.";
    UIAlertController *a=[UIAlertController alertControllerWithTitle:password ? @"PeakSouls · Password" : @"PeakSouls · Steam Guard"
        message:message preferredStyle:1];
    [a addTextFieldWithConfigurationHandler:^(UITextField *t) {
        t.placeholder=password ? @"Password" : @"Code";
        t.secureTextEntry=1;
        t.autocorrectionType=1;
        t.spellCheckingType=1;
        t.autocapitalizationType=0;
    }];
    UITextField *field=a.textFields.firstObject;
    [a addAction:[UIAlertAction actionWithTitle:@"Cancel" style:1 handler:^(UIAlertAction *action){
        (void)action;
        field.text=nil;
        [self cancel];
    }]];
    [a addAction:[UIAlertAction actionWithTitle:password ? @"Sign in" : @"Submit" style:0 handler:^(UIAlertAction *action){
        (void)action;
        NSData *data=nil;
        if (self->session && nowMS()<self->timeout)
            data=password ? encrypt(&self->key,field.text) : [field.text.uppercaseString dataUsingEncoding:4];
        field.text=nil;
        if (!self->session) return;
        if (!data.length) { [self fail:@"Input unavailable or expired."]; return; }
        [self send:op secret:data];
    }]];
    [self present:a];
}
- (void)passwordPrompt { [self prompt:PS_BEGIN]; }
- (void)codePrompt { [self prompt:PS_CODE]; }
- (void)reply:(NSData *)data status:(unsigned)status {
    job=0;
    uint64_t now=nowMS();
    if (status!=1) { [self fail:[NSString stringWithFormat:@"Steam returned %u.",status]]; return; }
    if ((guard.deadline && now>=guard.deadline) || (phase!=PS_POLL && now>=timeout)) {
        [self fail:@"Reply expired."];
        return;
    }
    __attribute__((objc_precise_lifetime)) NSData *backing=data;
    PSBytes body=view(backing);
    switch (phase) {
    case PS_KEY:
        if (!PSAuthKey(body,&key)) { [self fail:@"Invalid key reply."]; return; }
        timeout=nowMS()+90000;
        [self passwordPrompt];
        break;
    case PS_BEGIN:
        if (!PSGuardBegin(&guard,status,body.p,body.n,nowMS())) {
            [self finish:@"Steam did not offer a supported sign-in method. No sign-in saved."];
            return;
        }
        timeout=guard.deadline;
        [host steamDidChange];
        if (guard.method==PS_DEVICE_CONFIRM) {
            notice=@"Open Steam Mobile. Approve only your own PeakSouls request, then return here within two minutes. PeakSouls will check Valve’s reply.";
            [self displayNotice];
            waiting=1;
        } else if (guard.method==PS_DIRECT) waiting=1;
        else [self codePrompt];
        break;
    case PS_CODE:
        waiting=1;
        timeout=guard.deadline;
        break;
    case PS_POLL: {
        uint64_t expected=guard.account;
        unsigned result=PSGuardReply(&guard,status,body.p,body.n,now);
        if (result==PS_GUARD_WAIT) {
            waiting=1;
            timeout=guard.deadline;
            return;
        }
        // A matched grant can omit the account name. Do not persist an
        // unconfirmed name or substitute user input for a returned identity.
        if (result==PS_GUARD_UNNAMED) {
            [self finish:@"Steam approved sign-in without returning an account name. Nothing saved. The game client is still offline."];
            return;
        }
        PSBytes name,renewal;
        if (result!=PS_GUARD_HANDOFF) { [self fail:@"Unexpected Guard status reply."]; return; }
        if (!PSAuthRenewal(body,&name,&renewal)) { [self fail:@"Incomplete sign-in reply."]; return; }
        NSString *returned=[[NSString alloc] initWithData:copyBytes(name) encoding:4];
        NSString *requested=[[NSString alloc] initWithData:account encoding:4];
        if (!returned || !requested || [returned caseInsensitiveCompare:requested]!=0) {
            [self fail:@"Account did not match."];
            return;
        }
        if (remember) {
            hasSaved=saveSignIn(name,renewal);
            saveFailed=!hasSaved;
        }
        cm.expected=expected;
        [self startClient:name grant:renewal];
        break;
    }
    default: [self fail:@"Unexpected reply."];
    }
}
- (void)receive {
    uint64_t current=job;
    NSURLSessionWebSocketTask *task=socket;
    [task receiveMessageWithCompletionHandler:^(NSURLSessionWebSocketMessage *msg,NSError *error) {
        if (self->socket!=task || self->job!=current) return;
        if (error) { [self transportError:error operation:@"Receive"]; return; }
        if (!msg.data) { [self fail:@"Expected a binary reply."]; return; }
        __block NSData *body=nil;
        __block unsigned status=0;
        if (!visitMessages(view(msg.data),0,^int(PSBytes packet) {
            PSBytes payload;
            unsigned result;
            int kind=PSAuthRead(packet,current,&payload,&result);
            if (kind==PS_FRAME_IGNORE) return 1;
            if (kind!=PS_FRAME_REPLY || body || payload.n>65536) return 0;
            body=copyBytes(payload);
            status=result;
            return body!=nil;
        })) { [self fail:@"Invalid message envelope."]; return; }
        if (body) [self reply:body status:status];
        else if (++self->ignored<32) [self receive];
        else [self fail:@"No matching reply."];
    }];
}
- (void)send:(unsigned)op secret:(NSData *)secret {
    if (!session || job || !socket) return;
    phase=op;
    if (op) {
        arc4random_buf(&job,sizeof job);
        job=(job>>1)|1;
    }
    PSFrame packet;
    int ok=PSAuthFrame(&packet,op,job,view(account),view(secret),key.timestamp,&guard,nowMS(),remember);
    NSData *data=ok ? [NSData dataWithBytes:packet.data length:packet.n] : nil;
    clearBytes(&packet,sizeof packet);
    if (!data) { [self fail:@"Could not prepare the request."]; return; }
    timeout=nowMS()+20000;
    ignored=0;
    NSURLSessionWebSocketMessage *message=[[NSURLSessionWebSocketMessage alloc] initWithData:data];
    NSURLSessionWebSocketTask *task=socket;
    uint64_t current=job;
    [task sendMessage:message completionHandler:^(NSError *error) {
        if (self->socket!=task || self->job!=current) return;
        if (error) [self transportError:error operation:@"Send"];
        else if (op==PS_HELLO && self->guard.reconnected) {
            self->timeout=self->guard.deadline;
            self->waiting=1;
        } else if (op==PS_HELLO && self->usingSaved) [self resumeSaved];
        else if (op==PS_HELLO) [self send:PS_KEY secret:nil];
        else [self receive];
    }];
}
- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)t
 willPerformHTTPRedirection:(NSHTTPURLResponse *)response newRequest:(NSURLRequest *)request
 completionHandler:(void (^)(NSURLRequest *))completion {
    (void)s; (void)t; (void)response; (void)request;
    completion(nil);
}
- (void)connect:(NSString *)name persist:(BOOL)persist {
    if (session || !foreground) return;
    userDisconnected=0;
    autoConnectPending=0;
    account=[name dataUsingEncoding:4];
    usingSaved=!name && persist && hasSaved;
    if (!usingSaved) [self clearCachedTicket];
    if (!usingSaved && (!account.length || account.length>64)) { [self finish:@"Check the Steam account name."]; return; }
    remember=persist;
    NSURLSessionConfiguration *cfg=[NSURLSessionConfiguration ephemeralSessionConfiguration];
    cfg.HTTPShouldSetCookies=0;
    cfg.HTTPCookieStorage=nil;
    cfg.URLCache=nil;
    cfg.URLCredentialStorage=nil;
    cfg.timeoutIntervalForRequest=180;
    cfg.timeoutIntervalForResource=86400;
    NSURLSession *attempt=[NSURLSession sessionWithConfiguration:cfg delegate:self delegateQueue:[NSOperationQueue mainQueue]];
    session=attempt;
    [host steamDidChange];
    timeout=nowMS()+20000;
    if (usingSaved && cmHosts.count>0 && cmIndex<cmHosts.count) {
        NSString *server=cmHosts[cmIndex++];
        if (cmIndex>=cmHosts.count) cmIndex=0;
        address=[NSURL URLWithString:[NSString stringWithFormat:@"wss://%@/cmsocket/",server]];
        [self openSocket];
        [self tick];
        return;
    }
    NSURL *url=[NSURL URLWithString:@"https://api.steampowered.com/ISteamDirectory/GetCMListForConnect/v1/?cellid=0&cmtype=websockets&realm=steamglobal&format=json"];
    [[attempt dataTaskWithURL:url completionHandler:^(NSData *data,NSURLResponse *r,NSError *error) {
        if (self->session!=attempt) return;
        NSArray *servers=!error && [r isKindOfClass:[NSHTTPURLResponse class]] && [(NSHTTPURLResponse *)r statusCode]==200 ?
            endpoints(data) : nil;
        if (!servers.count) {
            if (self->usingSaved && self->hasSaved && !self->userDisconnected && self->reconnectAttempts<5) {
                [self dropTransport];
                double delay=1.5*(double)(1u<<(self->reconnectAttempts<4 ? self->reconnectAttempts : 4));
                [self scheduleAutoReconnect:delay];
            } else {
                [self finish:@"Steam directory unavailable. No account information sent."];
            }
            return;
        }
        self->cmHosts=servers;
        self->cmIndex=1 % servers.count;
        NSString *server=servers[0];
        self->address=[NSURL URLWithString:[NSString stringWithFormat:@"wss://%@/cmsocket/",server]];
        [self openSocket];
    }] resume];
    [self tick];
}
// The authentication service issues a client grant. Establish a separate
// server-confirmed logon before displaying Online or requesting Scholar.
- (void)startClient:(PSBytes)name grant:(PSBytes)grant {
    if (!session || !socket || clientStarted) return;
    uint32_t instance;
    arc4random_buf(&instance,sizeof instance);
    PSFrame packet;
    int ok=PSCMLogon(&packet,name,grant,instance|1u,remember);
    NSMutableData *data=ok ? [NSMutableData dataWithLength:packet.n] : nil;
    if (data.mutableBytes) __builtin_memcpy(data.mutableBytes,packet.data,packet.n);
    clearBytes(&packet,sizeof packet);
    account=nil;
    clearBytes(&key,sizeof key);
    if (!data.mutableBytes) { [self finish:@"Could not prepare Steam logon."]; return; }
    clientStarted=1;
    waiting=0;
    phase=0;
    notice=nil;
    timeout=nowMS()+30000;
    [host steamDidChange];
    NSURLSessionWebSocketTask *task=socket;
    NSURLSessionWebSocketMessage *msg=[[NSURLSessionWebSocketMessage alloc] initWithData:data];
    [task sendMessage:msg completionHandler:^(NSError *error) {
        clearBytes(data.mutableBytes,(unsigned)data.length);
        if (self->socket!=task || self->closing) return;
        if (error) { [self clientError:error]; return; }
        [self receiveClient];
    }];
}
- (void)resumeSaved {
    // Read the remembered account only after connecting to a validated CM.
    // Never expose it to a guest DLL.
    // If the phone locked during the handshake, wait for the next activation
    // instead of treating a locked Keychain as a failed sign-in.
    if (!foreground) { [self dropTransport]; return; }
    NSDictionary *query=keychainQuery((__bridge id)kSecReturnData,(__bridge id)kCFBooleanTrue,nil,nil);
    CFTypeRef found=0;
    int err=SecItemCopyMatching((__bridge CFDictionaryRef)query,&found);
    __attribute__((objc_precise_lifetime)) NSData *record=(__bridge_transfer NSData *)found;
    PSBytes name,grant;
    if (err || ![record isKindOfClass:[NSData class]] || !PSCMSaved(view(record),&name,&grant)) {
        if (err==errSecItemNotFound) hasSaved=0;
        [self finish:@"Could not open this iPhone’s saved sign-in. Unlock the phone or remove the saved sign-in to start over."];
        return;
    }
    [self startClient:name grant:grant];
}
- (void)clientError:(NSError *)error {
    if (hasSaved && !userDisconnected && reconnectAttempts<5) {
        [self dropTransport];
        // Rotate past flaky CM servers with gentle exponential backoff.
        double delay=reconnectAttempts ? 1.5*(double)(1u<<(reconnectAttempts-1)) : 0.25;
        [self scheduleAutoReconnect:delay];
        return;
    }
    [self finish:[NSString stringWithFormat:@"Steam disconnected (network %ld). %@",(long)error.code,
        hasSaved ? @"Tap Connect to resume." : @"Sign in to reconnect."]];
}
- (void)sendHeartbeat:(uint64_t)now {
    nextBeat=now+1000*cm.heartbeat;
    [self command:PS_CM_HEARTBEAT];
}
- (void)probeClient {
    // A successful write can be buffered. Only an inbound message or pong
    // establishes that the remote endpoint is still responding.
    NSURLSessionWebSocketTask *task=socket;
    [task sendPingWithPongReceiveHandler:^(NSError *error) {
        if (task!=self->socket || self->closing) return;
        if (error) [self clientError:error];
        else self->liveUntil=nowMS()+4000*self->cm.heartbeat+30000;
    }];
}
- (void)command:(unsigned)action {
    if (!cm.session || closing || !socket) return;
    uint64_t request=0;
    if (action==PS_CM_LOOKUP || action==PS_CM_OWNERSHIP) {
        if (cm.query || (action==PS_CM_OWNERSHIP && (cm.ticketJob || cm.library!=PS_LIBRARY_LISTED))) return;
        arc4random_buf(&request,sizeof request);
        request=(request>>1)|1;
        queryDeadline=nowMS()+20000;
    }
    PSFrame packet;
    if (!PSCMCommand(&packet,&cm,action,request)) { [self finish:@"Steam session unavailable."]; return; }
    if (action==PS_CM_DISCONNECT) { closing=1; userDisconnected=1; [self clearCachedTicket]; timeout=nowMS()+2000; }
    if (action!=PS_CM_HEARTBEAT) [host steamDidChange];
    NSData *data=[NSData dataWithBytes:packet.data length:packet.n];
    NSURLSessionWebSocketTask *task=socket;
    NSURLSessionWebSocketMessage *msg=[[NSURLSessionWebSocketMessage alloc] initWithData:data];
    [task sendMessage:msg completionHandler:^(NSError *error) {
        if (task!=self->socket) return;
        if (action==PS_CM_DISCONNECT) [self cancel];
        else if (error && !self->closing) [self clientError:error];
        else if (action==PS_CM_HEARTBEAT && !self->closing) [self probeClient];
    }];
}
- (void)checkOwnership {
    [self command:PS_CM_OWNERSHIP];
}
- (void)serviceClient:(uint64_t)now {
    if (depotJob && now>=depotDeadline) [self cancelDepot];
    if (!foreground) return;
    if (!cm.session) {
        if (now>=timeout) {
            if (hasSaved && !userDisconnected && reconnectAttempts<5) {
                [self dropTransport];
                [self scheduleAutoReconnect:2.0];
            } else {
                [self finish:@"Steam logon timed out. Tap Connect to retry."];
            }
        }
        return;
    }
    if (now>=liveUntil) {
        if (hasSaved && !userDisconnected && reconnectAttempts<5) {
            [self dropTransport];
            [self scheduleAutoReconnect:1.5];
        } else {
            [self finish:@"Steam connection expired. Reconnect when ready."];
        }
        return;
    }
    if (now>=queryDeadline && PSCMExpireQuery(&cm)) {
        [self clearCachedTicket];
        [host steamDidChange];
    }
    if (!gameRunning && ticketExpiry && unixSeconds()>=ticketExpiry) {
        [self clearCachedTicket];
        if (cm.ticketState==PS_TICKET_RECEIVED) [self command:PS_CM_LOOKUP];
        else [host steamDidChange];
    }
    if (now>=nextBeat) [self sendHeartbeat:now];
}
- (void)receiveClient {
    NSURLSessionWebSocketTask *task=socket;
    [task receiveMessageWithCompletionHandler:^(NSURLSessionWebSocketMessage *msg,NSError *error) {
        if (task!=self->socket || self->closing) return;
        if (error) { [self clientError:error]; return; }
        __block PSCM next=self->cm;
        __block unsigned reason=0;
        __block BOOL ended=0,connected=0,updated=0,alive=0;
        __block int content=PS_FRAME_IGNORE;
        int valid=visitMessages(view(msg.data),0,^int(PSBytes packet) {
            if (ended) return 1;
            if (self->depotJob && content==PS_FRAME_IGNORE)
                content=PSCMContentReply(&next,packet,self->depotAction,self->depotJob,&self->depot);
            unsigned code=0;
            int result=PSCMRead(&next,packet,&code);
            if (result==PS_CM_BAD) return 0;
            if (result==PS_CM_END) { ended=1; reason=code; }
            if (result==PS_CM_ONLINE) connected=1;
            if (result==PS_CM_LIBRARY || result==PS_CM_TICKET) updated=1;
            if (result==PS_CM_PULSE || connected || updated) alive=1;
            return 1;
        });
        if (!valid) { [self clientError:nil]; return; }
        if (ended) {
            // Transient CM rotation (TryAnotherCM=48, ServiceUnavailable=20, Timeout=16) auto-retries;
            // credential rejection clears cached ticket and prompts the user.
            BOOL transient=(reason==16 || reason==20 || reason==48 || reason==35) &&
                           self->hasSaved && !self->userDisconnected && self->reconnectAttempts<5;
            if (transient) {
                [self dropTransport];
                [self scheduleAutoReconnect:2.0];
                return;
            }
            [self finish:[NSString stringWithFormat:@"Steam %@ (result %u). %@",
                self->cm.session ? @"ended the session" : @"declined client logon",reason,
                self->usingSaved ? @"If the saved sign-in expired, remove it and sign in again." : @"Tap Connect to retry."]];
            return;
        }
        self->cm=next;
        if (content==PS_FRAME_BAD) [self cancelDepot];
        if (content==PS_FRAME_REPLY) {
            alive=1;
            if (self->depotAction==PS_DEPOT_KEY) [self sendDepot:PS_MANIFEST_CODE server:nil];
            else [self finishDepot:self.canDownload];
        }
        uint64_t now=nowMS();
        if (alive) self->liveUntil=now+4000*(next.heartbeat ? next.heartbeat : 15)+30000;
        if (connected) {
            self->reconnectAttempts=0;
            self->nextBeat=now+1000*(next.heartbeat ? next.heartbeat : 15);
            if (self->cached.steamId!=next.user) [self clearCachedTicket];
            if (self->saveFailed) {
                self->notice=@"Steam is online. Keychain couldn’t save this sign-in, so it only lasts for this connection.";
                [self displayNotice];
            }
            [self command:PS_CM_LOOKUP];
        } else if (updated) {
            [self updateOwnership];
            [self->host steamDidChange];
        }
        if (self->socket==task && !self->closing) [self receiveClient];
    }];
}
- (void)show {
    if (!host || host.presentedViewController || !foreground || closing) return;
    if (self.busy) { [self cancel]; return; }
    int lookup=SecItemCopyMatching((__bridge CFDictionaryRef)item(),0);
    if (!self.online && lookup && lookup!=errSecItemNotFound) {
        [self finish:@"Could not check the local Keychain."]; return;
    }
    hasSaved=lookup==0;
    NSString *message;
    if (self.online) {
        message=cm.libraryError ? [NSString stringWithFormat:@"Steam is online. Library lookup returned %u.",cm.libraryError] :
            (hasSaved ? @"Disconnecting keeps the sign-in on this iPhone." : @"This connection ends when you disconnect or quit.");
    } else if (hasSaved) {
        message=@"Connect directly to Steam using this iPhone’s saved sign-in and check for Scholar in your library.";
    } else {
        message=@"Connect to Steam and check for Scholar in your library. Remember saves your sign-in in this iPhone’s Keychain.";
    }
    UIAlertController *a=[UIAlertController alertControllerWithTitle:@"PeakSouls · Steam" message:message preferredStyle:1];
    if (self.online) {
        if (!cm.query) [a addAction:[UIAlertAction actionWithTitle:@"Refresh library" style:0 handler:^(UIAlertAction *action){
            (void)action;
            [self clearCachedTicket];
            [self command:PS_CM_LOOKUP];
        }]];
        [a addAction:[UIAlertAction actionWithTitle:@"Disconnect" style:0 handler:^(UIAlertAction *action){
            (void)action;
            [self command:PS_CM_DISCONNECT];
        }]];
    } else if (hasSaved) {
        [a addAction:[UIAlertAction actionWithTitle:@"Connect" style:0 handler:^(UIAlertAction *action) {
            (void)action;
            [self connect:nil persist:1];
        }]];
    } else {
        [a addTextFieldWithConfigurationHandler:^(UITextField *field) {
            field.placeholder=@"Steam account name";
            field.autocapitalizationType=0;
            field.autocorrectionType=1;
            field.spellCheckingType=1;
        }];
        UITextField *field=a.textFields.firstObject;
        for (int i=0;i<2;i++) {
            [a addAction:[UIAlertAction actionWithTitle:i ? @"Connect and remember" : @"Connect once" style:0 handler:^(UIAlertAction *action) {
                (void)action;
                NSString *name=field.text;
                field.text=nil;
                if (name.length) [self connect:name persist:i!=0];
                else [self finish:@"Enter a Steam account name."];
            }]];
        }
    }
    if (hasSaved) {
        [a addAction:[UIAlertAction actionWithTitle:@"Remove saved sign-in" style:2 handler:^(UIAlertAction *action) {
            (void)action;
            int err=SecItemDelete((__bridge CFDictionaryRef)item());
            self->hasSaved=err && err!=errSecItemNotFound;
            self->userDisconnected=1;
            [self clearCachedTicket];
            [self finish:self->hasSaved ? @"Could not remove the saved sign-in." : @"Disconnected. Saved sign-in removed from this iPhone."];
        }]];
    }
    [a addAction:[UIAlertAction actionWithTitle:@"Cancel" style:1 handler:nil]];
    [self present:a];
}
@end
