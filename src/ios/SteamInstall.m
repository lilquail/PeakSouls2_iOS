#import "SteamInstall.h"
#import "GameFolder.h"
#import "LoginPlatform.h"
#include "steam_depot.h"

#if __has_include(<CommonCrypto/CommonCryptor.h>)
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#else
extern NSString *const NSURLIsExcludedFromBackupKey, *const NSURLVolumeAvailableCapacityForImportantUsageKey;
@interface NSURL (PSInstallResources)
- (BOOL)setResourceValue:(id)value forKey:(NSString *)name error:(NSError **)error;
- (BOOL)getResourceValue:(id *)value forKey:(NSString *)name error:(NSError **)error;
@end
extern unsigned char *CC_SHA1(const void *, unsigned, unsigned char *);
extern unsigned char *CC_SHA256(const void *, unsigned, unsigned char *);
extern int CCCrypt(unsigned, unsigned, unsigned, const void *, unsigned long, const void *,
                   const void *, unsigned long, void *, unsigned long, unsigned long *);
enum { kCCDecrypt=1, kCCAlgorithmAES=0, kCCOptionPKCS7Padding=1, kCCOptionECBMode=2 };
#endif

// Steam login and UIKit stay on main. Network completions, decoding, and
// staging are serialized on a separate queue with up to six GETs in flight.
static NSString *const updateBase=@"https://client-update.akamai.steamstatic.com";
static NSString *const directory=@"https://api.steampowered.com/IContentServerDirectoryService/GetServersForSteamPipe/v1/?cell_id=0&max_servers=40";
static NSString *const diskError=@"Couldn’t write the install. Check free space, then resume.";
static NSString *const networkError=@"Steam download interrupted. Check Wi-Fi and try again.";
static NSString *const accessError=@"Steam didn’t authorize this depot. Reconnect with the account that owns Scholar and try again.";
static NSURL *staging(void) {
    NSURL *support=[[NSFileManager defaultManager] URLForDirectory:NSApplicationSupportDirectory
        inDomain:NSUserDomainMask appropriateForURL:nil create:1 error:0];
    return [support URLByAppendingPathComponent:@"SteamInstall-9527516" isDirectory:1];
}
static BOOL exists(NSURL *url) {
    return url && [[NSFileManager defaultManager] fileExistsAtPath:url.path];
}
static BOOL prepare(NSURL *url) {
    return url && [[NSFileManager defaultManager] createDirectoryAtURL:url
        withIntermediateDirectories:1 attributes:nil error:0] &&
        [url setResourceValue:[NSNumber numberWithBool:1] forKey:NSURLIsExcludedFromBackupKey error:0];
}
static BOOL spaceFor(uint64_t bytes) {
    NSNumber *freeSpace=nil;
    if (![staging() getResourceValue:&freeSpace forKey:NSURLVolumeAvailableCapacityForImportantUsageKey error:0]
        || !freeSpace || freeSpace.longLongValue<0) return 1; // Still handle ENOSPC on every write.
    return (uint64_t)freeSpace.longLongValue>=bytes+256*1024*1024;
}
static PSBytes bytes(NSData *d) {
    return d.length>UINT32_MAX ? (PSBytes){0} : (PSBytes){d.bytes,(unsigned)d.length};
}
static void digest(const void *p,unsigned n,uint8_t *hash) { CC_SHA256(p,n,hash); }

static BOOL matches(const PSDepotChunk *chunk,const void *data) {
    uint8_t hash[20];
    CC_SHA1(data,chunk->size,hash);
    return !__builtin_memcmp(chunk->sha,hash,sizeof hash);
}

// Valve's SteamPipe format. CommonCrypto uses only the depot key returned
// by this account's live CM session. Discard it when the transfer ends.
static unsigned unpackAES(PSBytes data,uint8_t *out,unsigned capacity,const void *key) {
    if (!data.p || data.n<32 || data.n%16 || data.n-16>capacity) return 0;
    uint8_t iv[16];
    unsigned long n=0;
    if (CCCrypt(kCCDecrypt,kCCAlgorithmAES,kCCOptionECBMode,key,32,0,data.p,16,iv,16,&n) || n!=16) return 0;
    if (CCCrypt(kCCDecrypt,kCCAlgorithmAES,kCCOptionPKCS7Padding,key,32,iv,
                data.p+16,data.n-16,out,capacity,&n)) return 0;
    return (unsigned)n;
}
static unsigned decodeName(PSBytes name,uint8_t *out,unsigned capacity,const void *key) {
    NSData *encoded=[NSData dataWithBytes:name.p length:name.n];
    __attribute__((objc_precise_lifetime)) NSData *data=[[NSData alloc] initWithBase64EncodedData:encoded options:0];
    return unpackAES(bytes(data),out,capacity,key);
}

static BOOL unzip(PSZipEntry entry,void *out) {
    if (!entry.method) {
        __builtin_memcpy(out,entry.data.p,entry.size);
        return 1;
    }
    z_stream z={0};
    z.next_in=(unsigned char *)entry.data.p;
    z.avail_in=entry.data.n;
    z.next_out=out;
    z.avail_out=entry.size;
    if (inflateInit2_(&z,-15,zlibVersion(),sizeof z)) return 0;
    BOOL ok=inflate(&z,Z_FINISH)==Z_STREAM_END && !z.avail_out && !z.avail_in;
    inflateEnd(&z);
    return ok;
}

static NSArray *steamCaches(NSData *data) {
    if (!data || data.length>1048576) return nil;
    NSDictionary *root=[NSJSONSerialization JSONObjectWithData:data options:0 error:0];
    if (![root isKindOfClass:[NSDictionary class]]) return nil;
    NSDictionary *response=root[@"response"];
    if (![response isKindOfClass:[NSDictionary class]]) return nil;
    NSArray *rows=response[@"servers"];
    if (![rows isKindOfClass:[NSArray class]] || rows.count>2048) return nil;
    id servers[12];
    unsigned count=0;
    for (NSUInteger i=0;i<rows.count && count<12;i++) {
        NSDictionary *row=rows[i];
        if (![row isKindOfClass:[NSDictionary class]] || ![@"SteamCache" isEqual:row[@"type"]] ||
            (![@"mandatory" isEqual:row[@"https_support"]] && ![@"optional" isEqual:row[@"https_support"]])) continue;
        NSString *host=row[@"vhost"] ?: row[@"host"];
        if (![host isKindOfClass:[NSString class]] || !PSDepotHost(bytes([host dataUsingEncoding:4]))) continue;
        servers[count++]=host;
    }
    return count ? [NSArray arrayWithObjects:servers count:count] : nil;
}

@interface PSSteamInstall () <NSURLSessionTaskDelegate> {
    __weak id<PSInstallObserver> observer;
    PSSteamLogin *login;
    NSOperationQueue *queue;
    NSURLSession *session;
    BOOL game,finished;
    unsigned paused;
    NSArray *servers;
    unsigned preferred;
    NSString *queries[12];
    PSClientPackage package;
    PSDepotAccess access;
    NSMutableData *planStorage,*output,*scratch;
    PSDepotPlan *plan;
    PSDepotTransfer transfer;
    double lastProgress;
}
@end

@implementation PSSteamInstall
+ (BOOL)hasPartialGame {
    return exists([staging() URLByAppendingPathComponent:@"Game" isDirectory:1]);
}
+ (BOOL)discardPartialGame {
    NSURL *url=[staging() URLByAppendingPathComponent:@"Game" isDirectory:1];
    return url && [[NSFileManager defaultManager] removeItemAtURL:url error:0];
}
- (BOOL)paused { return __atomic_load_n(&paused,__ATOMIC_RELAXED)!=0; }
- (void)pause {
    __atomic_store_n(&paused,1,__ATOMIC_RELAXED);
    [login cancelDepot];
    [queue addOperationWithBlock:^{ [self finish:@""]; }];
}
- (void)finish:(NSString *)error {
    if (finished) return;
    finished=1;
    [session invalidateAndCancel];
    session=nil;
    PSClearPrivate(&access,sizeof access);
    for (unsigned i=0;i<12;i++) queries[i]=nil;
    scratch=output=planStorage=nil;
    plan=0;
    [[NSOperationQueue mainQueue] addOperationWithBlock:^{
        [self->observer installFinished:error game:self->game];
    }];
}
- (void)report:(NSString *)title detail:(NSString *)detail fraction:(double)fraction {
    [[NSOperationQueue mainQueue] addOperationWithBlock:^{
        if (!self.paused) [self->observer installProgress:title detail:detail fraction:fraction];
    }];
}
- (void)reportGame:(BOOL)checking {
    double now=CACurrentMediaTime();
    if (now-lastProgress<0.25) return;
    lastProgress=now;
    NSString *status=[NSString stringWithFormat:@"%.2f of 19.30 GB verified. Keep PeakSouls open.",transfer.completed/1e9];
    [self report:checking ? @"Checking files" : @"Downloading" detail:status fraction:(double)transfer.completed/PS_SCHOLAR_BYTES];
}
- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)t
 willPerformHTTPRedirection:(NSHTTPURLResponse *)response newRequest:(NSURLRequest *)request
 completionHandler:(void (^)(NSURLRequest *))completion {
    (void)s; (void)t; (void)response; (void)request;
    completion(nil);
}
- (void)get:(NSString *)address limit:(unsigned)limit done:(void (^)(NSData *,NSInteger))done {
    if (finished || self.paused) return;
    NSURL *url=[NSURL URLWithString:address];
    if (!url) { [self finish:networkError]; return; }
    NSURLSessionTask *task=[session dataTaskWithURL:url completionHandler:^(NSData *data,NSURLResponse *r,NSError *error){
        @autoreleasepool {
            if (self->finished || self.paused) return;
            NSInteger status=!error && [r isKindOfClass:[NSHTTPURLResponse class]] ?
                ((NSHTTPURLResponse *)r).statusCode : 0;
            done(status==200 && data.length && data.length<=limit ? data : nil,status);
        }
    }];
    [task resume];
}
- (void)content:(NSString *)path server:(unsigned)i limit:(unsigned)limit
          retry:(BOOL)retry done:(void (^)(NSData *))done {
    NSString *server=servers[i],*query=queries[i];
    NSString *url=[NSString stringWithFormat:@"https://%@/%@%@",server,path,query ?: @""];
    [self get:url limit:limit done:^(NSData *data,NSInteger status){
        if (data) self->preferred=i;
        if (status!=403 || !retry) { done(data); return; }
        // Other GETs may have been issued before the last token refresh.
        if (self->queries[i]!=query) {
            [self content:path server:i limit:limit retry:0 done:done];
            return;
        }
        // One CM job at a time. Suspend only the serial content queue until
        // the main-queue reply, timeout or cancellation resumes it.
        self->queue.suspended=1;
        [[NSOperationQueue mainQueue] addOperationWithBlock:^{
            if (self.paused) { self->queue.suspended=0; return; }
            [self->login requestTokenFor:server completion:^(NSString *token){
                if (token.length) self->queries[i]=token.UTF8String[0]=='?' ? token :
                    [NSString stringWithFormat:@"?%@",token];
                [self->queue addOperationWithBlock:^{
                    if (self->finished || self.paused) return;
                    if (token.length) [self content:path server:i limit:limit retry:0 done:done];
                    else done(nil);
                }];
                self->queue.suspended=0;
            }];
        }];
    }];
}
- (void)start:(PSSteamLogin *)steam game:(BOOL)includeGame observer:(id<PSInstallObserver>)target {
    login=steam;
    observer=target;
    game=includeGame;
    queue=[NSOperationQueue new];
    queue.maxConcurrentOperationCount=1;
    NSURLSessionConfiguration *cfg=[NSURLSessionConfiguration ephemeralSessionConfiguration];
    cfg.HTTPShouldSetCookies=0;
    cfg.HTTPCookieStorage=nil;
    cfg.URLCache=nil;
    cfg.URLCredentialStorage=nil;
    cfg.allowsCellularAccess=0;
    cfg.timeoutIntervalForRequest=30;
    cfg.timeoutIntervalForResource=300;
    session=[NSURLSession sessionWithConfiguration:cfg delegate:self delegateQueue:queue];
    [queue addOperationWithBlock:^{
        if (!prepare(staging())) { [self finish:diskError]; return; }
        if (self->game && exists([PSGameFolder installedFolder:0])) {
            [self finish:@"Files already contains PeakSouls/Game. Choose that folder or move it first. Your files were left in place."];
            return;
        }
        if (![PSGameFolder usingInstalledFolder:1]) [self downloadClient];
        else [self startGame];
    }];
}
- (BOOL)publish:(BOOL)client {
    if (self.paused) return 0;
    NSURL *src=[staging() URLByAppendingPathComponent:client ? @"Steam" : @"Game" isDirectory:1];
    NSURL *dst=[PSGameFolder installedFolder:client];
    // Same filesystem, no replacement of user files. Never expose a partial tree.
    if (!dst || ![[NSFileManager defaultManager] moveItemAtURL:src toURL:dst error:0]) {
        [self finish:@"Couldn’t move the completed folder into Files. Check free space and move any existing folder first."];
        return 0;
    }
    [PSGameFolder useInstalledFolder:client];
    return 1;
}
- (void)downloadClient {
    if (exists([PSGameFolder installedFolder:1])) {
        [self finish:@"Files already contains PeakSouls/Steam. Choose that folder or move it first. Your files were left in place."];
        return;
    }
    if (!spaceFor(32*1024*1024)) { [self finish:diskError]; return; }
    [self report:@"Steam files" detail:@"Getting the Windows client library from Valve." fraction:-1];
    [self get:[NSString stringWithFormat:@"%@/steam_client_win64",updateBase] limit:65536 done:^(NSData *manifest,NSInteger status){
        (void)status;
        if (!manifest) { [self finish:networkError]; return; }
        if (!PSClientUpdate(bytes(manifest),&self->package)) {
            [self finish:@"Unknown Steam update format. Use Choose Steam Folder to link steamclient64.dll."];
            return;
        }
        NSString *address=[NSString stringWithFormat:@"%@/%s",updateBase,self->package.file];
        [self get:address limit:self->package.size done:^(NSData *zip,NSInteger code){
            (void)code;
            if (!zip) { [self finish:networkError]; return; }
            [self saveClient:zip];
        }];
    }];
}
- (void)saveClient:(NSData *)zip {
    uint8_t hash[32];
    digest(zip.bytes,(unsigned)zip.length,hash);
    PSZipEntry entry;
    if (zip.length!=package.size || __builtin_memcmp(hash,package.sha,32) ||
        !PSZipFind(bytes(zip),"steamclient64.dll",&entry) || entry.size<=4096 ||
        entry.size>PS_CLIENT_MAX_BYTES) {
        [self finish:@"Steam’s update failed verification. Retry or choose a Steam folder."];
        return;
    }
    NSMutableData *dll=[NSMutableData dataWithLength:entry.size];
    if (!dll || !unzip(entry,dll.mutableBytes) || __builtin_memcmp(dll.bytes,"MZ",2)) {
        [self finish:@"Couldn’t extract steamclient64.dll from Steam’s Windows update."];
        return;
    }
    NSURL *root=[staging() URLByAppendingPathComponent:@"Steam" isDirectory:1];
    NSURL *file=[root URLByAppendingPathComponent:@"steamclient64.dll" isDirectory:0];
    if (!prepare(root) || ![dll writeToURL:file options:1 error:0]) { [self finish:diskError]; return; }
    if ([self publish:1]) [self startGame];
}
- (void)startGame {
    if (!game) { [self finish:nil]; return; }
    [self report:@"Steam access" detail:@"Requesting Scholar build 9527516 from Steam." fraction:-1];
    [[NSOperationQueue mainQueue] addOperationWithBlock:^{
        if (self.paused) return;
        [self->login requestDepot:^(const PSDepotAccess *grant){
            if (self.paused) return;
            // Copy before the CM callback returns. Only the worker reads the copy.
            NSMutableData *data=grant ? [NSMutableData dataWithLength:sizeof *grant] : nil;
            if (data) __builtin_memcpy(data.mutableBytes,grant,sizeof *grant);
            [self->queue addOperationWithBlock:^{
                if (data && !self->finished) __builtin_memcpy(&self->access,data.bytes,sizeof self->access);
                if (data) PSClearPrivate(data.mutableBytes,sizeof self->access);
                if (self->finished || self.paused) return;
                if (!data) { [self finish:accessError]; return; }
                [self get:directory limit:1048576 done:^(NSData *list,NSInteger status){
                    (void)status;
                    self->servers=steamCaches(list);
                    if (!self->servers.count) { [self finish:networkError]; return; }
                    [self manifest:0];
                }];
            }];
        }];
    }];
}
- (void)manifest:(unsigned)attempt {
    NSString *path=[NSString stringWithFormat:@"depot/%u/manifest/%llu/5/%llu",
        PS_SCHOLAR_DEPOT,PS_SCHOLAR_MANIFEST,(unsigned long long)access.code];
    [self content:path server:attempt%servers.count limit:2*1024*1024 retry:1 done:^(NSData *zip){
        if (!zip) {
            if (attempt<3) [self manifest:attempt+1];
            else [self finish:@"Steam couldn’t serve this build. Retry on Wi-Fi or choose the Game folder in Files."];
            return;
        }
        [self readManifest:zip];
    }];
}
- (void)readManifest:(NSData *)zip {
    PSZipEntry entry;
    if (!PSZipFind(bytes(zip),0,&entry) || entry.size>2*1024*1024) {
        [self finish:@"Invalid Steam manifest archive."];
        return;
    }
    planStorage=[NSMutableData dataWithLength:sizeof(PSDepotPlan)];
    plan=planStorage.mutableBytes;
    NSMutableData *plain=[NSMutableData dataWithLength:entry.size];
    if (!plan || !plain) { [self finish:@"Not enough memory to read Steam’s file list."]; return; }
    if (!unzip(entry,plain.mutableBytes)) {
        [self finish:@"Couldn’t unpack Steam’s file list. Retry the download."];
        return;
    }
    if (!PSDepotParse(plan,bytes(plain),decodeName,access.key)) {
        NSString *reason;
        switch (plan->issue) {
        case PS_DEPOT_VERSION: reason=@"Unexpected Scholar depot, manifest ID or size."; break;
        case PS_DEPOT_FILENAME: reason=@"Couldn’t decode an encrypted filename."; break;
        case PS_DEPOT_PATH: reason=@"Unexpected game file path."; break;
        case PS_DEPOT_MAPPING: reason=@"Invalid file or chunk record."; break;
        case PS_DEPOT_LAYOUT: reason=@"Incomplete or duplicate file list."; break;
        default: reason=@"Unknown Steam manifest format."; break;
        }
        [self finish:[NSString stringWithFormat:@"Steam manifest for build 9527516. %@ Read %u files and %u chunks.",
            reason,plan->fileCount,plan->chunkCount]];
        return;
    }
    if (!PSDepotMatches(plan,digest)) {
        [self finish:@"The Steam manifest checksum differs from Scholar build 9527516. Choose the original Game folder."];
        return;
    }
    output=[NSMutableData dataWithLength:PS_CHUNK_SIZE];
    scratch=[NSMutableData dataWithLength:2*PS_CHUNK_SIZE];
    if (!output || !scratch) { [self finish:@"Not enough memory to start the download."]; return; }
    [self checkStaging];
}
- (NSURL *)fileURL:(const PSDepotFile *)file {
    return [staging() URLByAppendingPathComponent:[NSString stringWithUTF8String:file->path] isDirectory:0];
}
- (void)checkStaging {
    NSURL *root=[staging() URLByAppendingPathComponent:@"Game" isDirectory:1];
    if (!prepare(root)) { [self finish:diskError]; return; }
    // Never trust a completion marker or file size. A sparse 13 GB BDT can
    // have valid chunks on either side of an interrupted write.
    for (unsigned i=0;i<plan->fileCount;i++) {
        const PSDepotFile *file=plan->files+i;
        NSURL *url=[self fileURL:file];
        if (!url || ![[NSFileManager defaultManager] createDirectoryAtURL:url.URLByDeletingLastPathComponent
                withIntermediateDirectories:1 attributes:nil error:0]) { [self finish:diskError]; return; }
        if (self.paused) return;
        if (!exists(url)) continue;
        int fd=open(url.fileSystemRepresentation,O_RDONLY|O_NOFOLLOW);
        if (fd<0) { [self finish:diskError]; return; }
        long long length=lseek(fd,0,SEEK_END);
        if (length<0 || (uint64_t)length>file->size) {
            close(fd);
            [self finish:@"Unexpected partial file size. Discard the partial download and try again."];
            return;
        }
        for (unsigned j=0;j<file->count && !self.paused;j++) {
            unsigned k=file->first+j;
            const PSDepotChunk *chunk=plan->chunks+k;
            if (chunk->offset+chunk->size>(uint64_t)length) break;
            if (pread(fd,output.mutableBytes,chunk->size,chunk->offset)==(long)chunk->size &&
                matches(chunk,output.bytes)) {
                PSDepotMark(&transfer,plan,k);
            }
            [self reportGame:1];
        }
        close(fd);
    }
    if (!spaceFor(PS_SCHOLAR_BYTES-transfer.completed)) {
        [self finish:[NSString stringWithFormat:@"The remaining files need %.2f GB of available space. Free up space, then resume.",
            (PS_SCHOLAR_BYTES-transfer.completed+256*1024*1024)/1e9]];
        return;
    }
    lastProgress=0;
    [self scheduleChunks];
}
- (void)scheduleChunks {
    if (self.paused || finished) return;
    [self reportGame:0];
    unsigned file,index;
    while (!finished && !self.paused && PSDepotNext(&transfer,plan,&file,&index))
        [self fetch:index file:file attempt:0];
    if (finished || self.paused || transfer.pending) return;
    if (!PSDepotComplete(&transfer)) { [self finish:@"Incomplete install. Resume to check the files."]; return; }
    if ([self publish:0]) [self finish:nil];
}
- (BOOL)decode:(NSData *)data chunk:(const PSDepotChunk *)chunk {
    if (data.length!=chunk->packed) return 0;
    unsigned n=unpackAES(bytes(data),scratch.mutableBytes,(unsigned)scratch.length,access.key);
    if (!n) return 0;
    PSBytes packed={scratch.bytes,n};
    PSZipEntry zip;
    BOOL ok=PSDepotVZip(packed,output.mutableBytes,chunk->size) ||
        (PSZipFind(packed,0,&zip) && zip.size==chunk->size && unzip(zip,output.mutableBytes));
    return ok && matches(chunk,output.bytes);
}
- (BOOL)write:(const PSDepotChunk *)chunk file:(unsigned)index {
    NSURL *url=[self fileURL:plan->files+index];
    int fd=open(url.fileSystemRepresentation,O_WRONLY|O_CREAT|O_NOFOLLOW,0600);
    if (fd<0) return 0;
    long n=pwrite(fd,output.bytes,chunk->size,chunk->offset);
    return close(fd)==0 && n==(long)chunk->size;
}
- (void)fetch:(unsigned)index file:(unsigned)file attempt:(unsigned)attempt {
    const PSDepotChunk *chunk=plan->chunks+index;
    char sha[41];
    PSDepotHex(chunk->sha,20,sha);
    NSString *path=[NSString stringWithFormat:@"depot/%u/chunk/%s",PS_SCHOLAR_DEPOT,sha];
    [self content:path server:(preferred+attempt)%servers.count limit:chunk->packed retry:1 done:^(NSData *data){
        if (![self decode:data chunk:chunk]) {
            if (attempt<3) [self fetch:index file:file attempt:attempt+1];
            else [self finish:data ? @"A Steam chunk failed verification. Resume to retry." : networkError];
            return;
        }
        if (![self write:chunk file:file]) { [self finish:diskError]; return; }
        PSDepotMark(&self->transfer,self->plan,index);
        [self scheduleChunks];
    }];
}
@end
