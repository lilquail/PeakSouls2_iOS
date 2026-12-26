#pragma once
#import "LoginPlatform.h"
#include "steam_auth.h"

// Shared ephemeral URLSession, zlib inflate, NSData->PSBytes, and JSON
// directory envelope helpers used by both SteamLogin and SteamInstall.

@interface PSNoRedirectDelegate : NSObject <NSURLSessionTaskDelegate>
@end

static inline PSBytes PSDataBytes(NSData *d, unsigned maxLen) {
    return (!d.length || d.length > maxLen) ? (PSBytes){0} : (PSBytes){d.bytes, (unsigned)d.length};
}

static inline NSURLSession *PSMakeSteamSession(NSOperationQueue *queue, BOOL allowCellular,
                                               double reqTimeout, double resTimeout) {
    NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    cfg.HTTPShouldSetCookies = 0;
    cfg.HTTPCookieStorage = nil;
    cfg.URLCache = nil;
    cfg.URLCredentialStorage = nil;
    cfg.allowsCellularAccess = allowCellular;
    cfg.timeoutIntervalForRequest = reqTimeout;
    cfg.timeoutIntervalForResource = resTimeout;
    return [NSURLSession sessionWithConfiguration:cfg
                                         delegate:[PSNoRedirectDelegate new]
                                    delegateQueue:queue];
}

static inline BOOL PSInflateExact(PSBytes input, void *out, unsigned outLen, int windowBits) {
    z_stream z = {0};
    z.next_in = (unsigned char *)input.p;
    z.avail_in = input.n;
    z.next_out = out;
    z.avail_out = outLen;
    if (inflateInit2_(&z, windowBits, zlibVersion(), sizeof z)) return 0;
    BOOL ok = inflate(&z, Z_FINISH) == Z_STREAM_END && !z.avail_out && !z.avail_in;
    inflateEnd(&z);
    return ok;
}

static inline NSArray *PSExtractSteamResponseList(NSData *data, NSString *listKey, NSUInteger maxRows) {
    if (!data.length || data.length > 1048576) return nil;
    NSDictionary *outer = [NSJSONSerialization JSONObjectWithData:data options:0 error:0];
    if (![outer isKindOfClass:[NSDictionary class]]) return nil;
    NSDictionary *response = outer[@"response"];
    if (![response isKindOfClass:[NSDictionary class]]) return nil;
    NSArray *rows = response[listKey];
    if (![rows isKindOfClass:[NSArray class]] || rows.count > maxRows) return nil;
    return rows;
}
