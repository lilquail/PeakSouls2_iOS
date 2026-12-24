#pragma once
#import "LoginPlatform.h"
#if __has_include(<UIKit/UIKit.h>)
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <unistd.h>
#else
extern NSString *const NSURLIsExcludedFromBackupKey,*const NSURLVolumeAvailableCapacityForImportantUsageKey;
@interface NSURL (PSInstallResources)
- (BOOL)setResourceValue:(id)value forKey:(NSString *)name error:(NSError **)error;
- (BOOL)getResourceValue:(id *)value forKey:(NSString *)name error:(NSError **)error;
@end
@interface NSData (PSInstallData)
- (instancetype)initWithBase64EncodedData:(NSData *)data options:(NSUInteger)options;
- (BOOL)writeToURL:(NSURL *)url options:(NSUInteger)options error:(NSError **)error;
@end
@interface NSOperationQueue (PSInstallQueue)
@property NSInteger maxConcurrentOperationCount;
@property(getter=isSuspended) BOOL suspended;
- (void)addOperationWithBlock:(void (^)(void))block;
@end
@interface NSURLSessionConfiguration (PSInstallNetwork)
@property BOOL allowsCellularAccess;
@end
extern int open(const char *,int,...),close(int);
extern long pread(int,void *,unsigned long,long long),pwrite(int,const void *,unsigned long,long long);
extern long long lseek(int,long long,int);
enum { O_RDONLY=0,O_WRONLY=1,O_CREAT=0x200,O_NOFOLLOW=0x100,SEEK_END=2 };
extern unsigned char *CC_SHA1(const void *,unsigned,unsigned char *);
extern unsigned char *CC_SHA256(const void *,unsigned,unsigned char *);
extern int CCCrypt(unsigned,unsigned,unsigned,const void *,unsigned long,const void *,
                   const void *,unsigned long,void *,unsigned long,unsigned long *);
enum { kCCDecrypt=1,kCCAlgorithmAES=0,kCCOptionPKCS7Padding=1,kCCOptionECBMode=2 };
#endif
