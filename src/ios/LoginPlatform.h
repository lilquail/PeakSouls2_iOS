#pragma once
#import "Platform.h"
#if __has_include(<Security/Security.h>)
#import <Security/Security.h>
#include <errno.h>
#include <zlib.h>
#else
// Networking, Security/Keychain, and zlib declarations for SteamLogin & SteamInstall.
@interface NSJSONSerialization : NSObject
+ (id)JSONObjectWithData:(NSData *)data options:(NSUInteger)options error:(NSError **)error;
@end
@interface NSURL (LoginURL)
+ (instancetype)URLWithString:(NSString *)s;
@end
extern NSString *const NSURLErrorDomain,*const NSPOSIXErrorDomain;
enum { EPIPE=32, ECONNABORTED=53, ECONNRESET=54, ENOTCONN=57, ETIMEDOUT=60 };
enum { NSURLErrorCancelled=-999, NSURLErrorTimedOut=-1001, NSURLErrorCannotConnectToHost=-1004,
       NSURLErrorNetworkConnectionLost=-1005, NSURLErrorNotConnectedToInternet=-1009 };
@interface NSURLResponse : NSObject @end
@interface NSHTTPURLResponse : NSURLResponse
@property(readonly) NSInteger statusCode;
@end
@interface NSURLRequest : NSObject @end
@interface NSURLSessionTask : NSObject
- (void)resume;
- (void)cancel;
@end
@interface NSURLSessionWebSocketMessage : NSObject
- (instancetype)initWithData:(NSData *)data;
@property(readonly) NSData *data;
@end
@interface NSURLSessionWebSocketTask : NSURLSessionTask
@property NSInteger maximumMessageSize;
- (void)sendMessage:(NSURLSessionWebSocketMessage *)m completionHandler:(void (^)(NSError *))block;
- (void)receiveMessageWithCompletionHandler:(void (^)(NSURLSessionWebSocketMessage *,NSError *))block;
- (void)sendPingWithPongReceiveHandler:(void (^)(NSError *))pongReceiveHandler;
@end
@interface NSURLSessionConfiguration : NSObject
+ (instancetype)ephemeralSessionConfiguration;
@property BOOL HTTPShouldSetCookies;
@property BOOL allowsCellularAccess;
@property double timeoutIntervalForRequest,timeoutIntervalForResource;
@property(strong) id HTTPCookieStorage,URLCache,URLCredentialStorage;
@end
@protocol NSURLSessionTaskDelegate @end
@interface NSURLSession : NSObject
+ (instancetype)sessionWithConfiguration:(NSURLSessionConfiguration *)c delegate:(id)d delegateQueue:(NSOperationQueue *)queue;
- (NSURLSessionTask *)dataTaskWithURL:(NSURL *)url completionHandler:(void (^)(NSData *,NSURLResponse *,NSError *))block;
- (NSURLSessionWebSocketTask *)webSocketTaskWithURL:(NSURL *)url;
- (void)invalidateAndCancel;
@end
typedef const void *CFTypeRef,*CFDataRef,*CFStringRef,*CFDictionaryRef,*SecKeyRef;
extern void CFRelease(CFTypeRef);
extern CFStringRef const kSecAttrKeyType,kSecAttrKeyTypeRSA,kSecAttrKeyClass,kSecAttrKeyClassPublic;
extern CFStringRef const kSecKeyAlgorithmRSAEncryptionPKCS1;
extern SecKeyRef SecKeyCreateWithData(CFDataRef,CFDictionaryRef,void *);
extern CFDataRef SecKeyCreateEncryptedData(SecKeyRef,CFStringRef,CFDataRef,void *);
extern CFStringRef const kSecClass,kSecClassGenericPassword,kSecAttrService,kSecAttrAccount,kSecValueData;
extern CFStringRef const kSecAttrAccessible,kSecAttrAccessibleWhenUnlockedThisDeviceOnly,kSecAttrSynchronizable;
extern CFTypeRef const kCFBooleanFalse,kCFBooleanTrue;
extern CFStringRef const kSecReturnData;
extern int SecItemAdd(CFDictionaryRef,CFTypeRef *);
extern int SecItemCopyMatching(CFDictionaryRef,CFTypeRef *);
extern int SecItemDelete(CFDictionaryRef);
enum { errSecItemNotFound=-25300 };
typedef struct {
    unsigned char *next_in; unsigned avail_in; unsigned long total_in;
    unsigned char *next_out; unsigned avail_out; unsigned long total_out;
    void *msg,*state,*zalloc,*zfree,*opaque;
    int data_type; unsigned long adler,reserved;
} z_stream;
extern const char *zlibVersion(void);
extern int inflateInit2_(z_stream *,int,const char *,int),inflate(z_stream *,int),inflateEnd(z_stream *);
enum { Z_FINISH=4,Z_STREAM_END=1 };
#endif
