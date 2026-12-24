#import "GameFolder.h"
#ifdef PS_AOT
#include "Prologue.h"
#endif
extern void arc4random_buf(void *, unsigned long);
#if __has_include(<unistd.h>)
#include <fcntl.h>
#include <unistd.h>
#else
extern int open(const char *, int, ...);
extern long read(int, void *, unsigned long);
extern long long lseek(int, long long, int);
extern int close(int);
enum { O_RDONLY=0, O_NOFOLLOW=0x100, O_NONBLOCK=4, SEEK_SET=0, SEEK_END=2 };
#endif

#if __has_include(<time.h>)
#include <time.h>
#else
struct timespec { long tv_sec, tv_nsec; };
extern int clock_gettime(int, struct timespec *);
enum { CLOCK_REALTIME=0 };
#endif

static uint64_t sampleClock(unsigned wall) {
    if (!wall) return (uint64_t)(CACurrentMediaTime()*1000000000.0);
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME,&t)) return 0;
    // Windows FILETIME counts 100 ns intervals from 1601.
    return 116444736000000000ULL+(uint64_t)t.tv_sec*10000000ULL+t.tv_nsec/100;
}

static NSString *const bookmarkKey=@"PSGameFolder21";
static NSString *const steamFolderKey=@"PSHeadlessSteamFolder88";
static NSString *const internalGame=@"PSInstalledGame";
static NSString *const internalSteam=@"PSInstalledSteam";

static int readAt(int fd, uint64_t position, void *output, unsigned length) {
    if (lseek(fd,(long long)position,SEEK_SET)!=(long long)position) return 0;
    unsigned char *p=output;
    while (length) {
        long n=read(fd,p,length);
        if (n<=0) return 0;
        p+=n;
        length-=(unsigned)n;
    }
    return 1;
}

static void progress(PSGameFolder *result, NSObject *target, unsigned done, NSString *next) {
    result->stage=done;
    [target performSelectorOnMainThread:@selector(bootProgress:) withObject:next waitUntilDone:0];
}

// Read each DLL within its own coordination callback. Only mapped bytes
// survive the callback, never a descriptor or a provider URL.
static void readLibraries(NSURL *root,void *work) {
    NSString *names[]={@"steam_api64.dll",@"fmod_event64.dll",@"fmodex64.dll"};
    for (unsigned i=0;i<3;i++) {
        NSURL *file=[root URLByAppendingPathComponent:names[i] isDirectory:0];
        if (!file) continue;
        NSFileCoordinator *coordinator=[NSFileCoordinator new];
        [coordinator coordinateReadingItemAtURL:file options:0 error:0 byAccessor:^(NSURL *url){
            if (!url.isFileURL || !url.fileSystemRepresentation) return;
            int fd=open(url.fileSystemRepresentation,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
            if (fd<0) return;
            long long size=lseek(fd,0,SEEK_END);
            if (size>0) PSGroupRead(work,i+1,fd,(uint64_t)size,readAt);
            close(fd);
        }];
    }
}

static void loadImage(PSGameFolder *result, NSObject *target, int fd, long long size, void *libraries) {
    PSImagePlan plan;
    uint8_t header[PS_GAME_PAGE];
    result->message=@"Could not read the EXE header";
    if (!readAt(fd,0,header,sizeof header)) return;
    progress(result,target,1,@"Checking the PE64 header…");
    result->message=@"Unexpected image layout";
    if (!PSGamePlan(&plan,header,sizeof header,size)) return;
    PSLaunchImage *game=result->staged;
    if (!result->diagnostic && !game) { result->imageOK=1; return; }
    progress(result,target,2,@"Allocating the image…");
    __attribute__((objc_precise_lifetime)) NSMutableData *memory=game ? nil : [NSMutableData dataWithLength:PS_IMAGE_BYTES];
    result->message=@"Image allocation failed";
    uint8_t *bytes=game ? game->bytes : memory.mutableBytes;
    if (!bytes) return;
    progress(result,target,3,@"Mapping the nine sections…");
    result->message=@"Section read failed";
    if (!PSGameMap(&plan,bytes,PS_IMAGE_BYTES,&result->image,fd,readAt)) return;
    result->tail=plan.tail;
    progress(result,target,4,@"Applying DIR64 fixups…");
    result->message=@"Invalid relocation or import table";
    if (!PSGameRelocate(&plan,bytes,&result->image,&result->layout)) return;
    progress(result,target,5,@"Checking Steam discovery and library links…");
    result->message=@"Invalid import directory";
    if (!PSGameImports(&plan,bytes,&result->image)) return;
    result->imageOK=1;
    if (game) {
        game->plan=plan;
        game->image=result->image;
        return;
    }
    __attribute__((objc_precise_lifetime)) NSMutableData *work=[NSMutableData dataWithLength:sizeof(PSGuestState)];
    PSGuestState *guest=work.mutableBytes;
    if (!guest) {
        result->entry.stop=PS_ENTRY_HEAP;
        return;
    }
    result->guardChecks=PSGuardExercise();
    result->presenceOK=PSGroupPresence(libraries,guest,&result->presence);
    result->group.fixed=result->image.fixed;
    result->groupOK=PSCheckGroup(libraries,&plan,bytes,&result->group,guest);
    if (!result->groupOK && result->group.step==7) return;
    progress(result,target,6,@"Interpreting Scholar startup and checking the archive…");
    double start=CACurrentMediaTime();
    guest->sample=sampleClock;
    result->entryOK=PSGameStart(&plan,bytes,&result->image,guest,&result->entry,PS_ENTRY_BUDGET);
    result->entryMS=(CACurrentMediaTime()-start)*1000;
}

static void inspectFile(PSGameFolder *result, NSURL *root, BOOL archive, NSObject *target, void *libraries) {
    NSString *name=archive ? @"GameDataEbl.bdt" : @"DarkSoulsII.exe";
    NSURL *file=[root URLByAppendingPathComponent:name isDirectory:0];
    result->message=archive ? @"Archive unavailable" : @"EXE unavailable";
    if (!file) return;
    NSFileCoordinator *coordinator=[NSFileCoordinator new];
    [coordinator coordinateReadingItemAtURL:file options:0 error:0 byAccessor:^(NSURL *url){
        if (!url.isFileURL || !url.fileSystemRepresentation) return;
        int fd=open(url.fileSystemRepresentation,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
        if (fd<0) return;
        long long size=lseek(fd,0,SEEK_END);
        uint8_t pages[3*PS_GAME_PAGE];
        if (!archive) {
            @autoreleasepool { loadImage(result,target,fd,size,libraries); }
        } else {
            result->message=@"Archive size differs";
            for (unsigned index=0;index<3;++index) {
                uint64_t offset=PSGameOffset(index,size);
                if (!offset) break;
                result->message=@"Archive read failed";
                uint8_t *page=pages+index*PS_GAME_PAGE;
                if (!readAt(fd,offset,page,PS_GAME_PAGE)) break;
                result->message=@"Archive data differs";
                if (!PSGameSample(index,page,PS_GAME_PAGE)) break;
                ++result->pages;
            }
            if (result->pages==3) result->passed=1;
        }
        close(fd);
    }];
}

static BOOL readSteamClientFile(NSURL *root,PSLaunchImage *game) {
    NSURL *file=[root URLByAppendingPathComponent:@"steamclient64.dll" isDirectory:0];
    if (!file) return 0;
    __block BOOL ok=0;
    NSFileCoordinator *coordinator=[NSFileCoordinator new];
    [coordinator coordinateReadingItemAtURL:file options:0 error:0 byAccessor:^(NSURL *url){
        if (!url.isFileURL || !url.fileSystemRepresentation) return;
        int fd=open(url.fileSystemRepresentation,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
        if (fd<0) return;
        long long size=lseek(fd,0,SEEK_END);
        if (size>4096 && (uint64_t)size<=sizeof game->clientFile &&
            readAt(fd,0,game->clientFile,(unsigned)size)) {
            game->clientLength=(unsigned)size;
            ok=1;
        }
        close(fd);
    }];
    return ok;
}

// Called roughly 500 times per launch. Cancellation stays responsive here,
// while the UI receives a single main-thread update per real transition.
static int gameProgress(void *opaque,uint64_t steps) {
    (void)steps;
    PSGameFolder *f=(__bridge PSGameFolder *)opaque;
    return !__atomic_load_n(&f->cancelled,__ATOMIC_RELAXED);
}

@implementation PSGameFolder
+ (NSURL *)saveFolder {
    NSFileManager *manager=[NSFileManager defaultManager];
    NSURL *documents=[manager URLForDirectory:NSDocumentDirectory
        inDomain:NSUserDomainMask appropriateForURL:nil create:1 error:0];
    NSURL *saves=[documents URLByAppendingPathComponent:@"Saves" isDirectory:1];
    if (!saves || ![manager createDirectoryAtURL:saves withIntermediateDirectories:1
                                     attributes:nil error:0]) return nil;
    return saves;
}
+ (NSURL *)installedFolder:(BOOL)client {
    NSURL *documents=[[NSFileManager defaultManager] URLForDirectory:NSDocumentDirectory
        inDomain:NSUserDomainMask appropriateForURL:nil create:1 error:0];
    return [documents URLByAppendingPathComponent:client ? @"Steam" : @"Game" isDirectory:1];
}
+ (void)useInstalledFolder:(BOOL)client {
    // Rebuild local URLs on each launch. iOS can relocate the app container.
    NSUserDefaults *defaults=[NSUserDefaults standardUserDefaults];
    [defaults setBool:1 forKey:client ? internalSteam : internalGame];
    [defaults removeObjectForKey:client ? steamFolderKey : bookmarkKey];
}
+ (BOOL)usingInstalledFolder:(BOOL)client {
    if (![[NSUserDefaults standardUserDefaults] boolForKey:client ? internalSteam : internalGame]) return 0;
    NSURL *file=[[self installedFolder:client] URLByAppendingPathComponent:
        client ? @"steamclient64.dll" : @"DarkSoulsII.exe" isDirectory:0];
    return file && [[NSFileManager defaultManager] fileExistsAtPath:file.path];
}
+ (BOOL)hasBookmark {
    return [self usingInstalledFolder:0] || [[NSUserDefaults standardUserDefaults] dataForKey:bookmarkKey]!=nil;
}
+ (BOOL)hasSteamFolder {
    return [self usingInstalledFolder:1] || [[NSUserDefaults standardUserDefaults] dataForKey:steamFolderKey]!=nil;
}
+ (BOOL)isInstalledLocation:(NSURL *)root client:(BOOL)client {
    // Files can return our own Documents folder without a security scope.
    NSURL *local=[self installedFolder:client].URLByResolvingSymlinksInPath;
    NSURL *selected=root.URLByResolvingSymlinksInPath;
    return selected.fileSystemRepresentation && local.fileSystemRepresentation &&
        !__builtin_strcmp(selected.fileSystemRepresentation,local.fileSystemRepresentation);
}
+ (BOOL)saveSteamFolder:(NSURL *)root {
    if (!root.isFileURL) return 0;
    BOOL local=[self isInstalledLocation:root client:1];
    if (!local && ![root startAccessingSecurityScopedResource]) return 0;
    NSURL *file=[root URLByAppendingPathComponent:@"steamclient64.dll" isDirectory:0];
    BOOL valid=file && [[NSFileManager defaultManager] fileExistsAtPath:file.path];
    if (local) {
        if (valid) [self useInstalledFolder:1];
        return valid;
    }
    NSData *bm=valid ? [root bookmarkDataWithOptions:NSURLBookmarkCreationMinimalBookmark
        includingResourceValuesForKeys:nil relativeToURL:nil error:0] : nil;
    if (bm) {
        [[NSUserDefaults standardUserDefaults] removeObjectForKey:internalSteam];
        [[NSUserDefaults standardUserDefaults] setObject:bm forKey:steamFolderKey];
    }
    [root stopAccessingSecurityScopedResource];
    return bm!=nil;
}
+ (void)forgetSteam {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:internalSteam];
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:steamFolderKey];
}
+ (void)forget {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:internalGame];
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:bookmarkKey];
}
- (void)inspect:(NSURL *)selection diagnostics:(BOOL)full notify:(NSObject *)target {
    diagnostic=full;
    if (!full) target=nil;
    NSUserDefaults *defaults=[NSUserDefaults standardUserDefaults];
    NSURL *root=selection;
    BOOL stale=0;
    installedGame=root ? [PSGameFolder isInstalledLocation:root client:0] : [PSGameFolder usingInstalledFolder:0];
    if (installedGame) root=[PSGameFolder installedFolder:0];
    if (!root) {
        NSData *bookmark=[defaults dataForKey:bookmarkKey];
        if (bookmark)
            root=[NSURL URLByResolvingBookmarkData:bookmark options:NSURLBookmarkResolutionWithoutUI
                     relativeToURL:nil bookmarkDataIsStale:&stale error:0];
        restored=1;
    }
    if (!root.isFileURL || (!installedGame && ![root startAccessingSecurityScopedResource])) {
        message=@"Pick folder again";
        return;
    }
    double start=CACurrentMediaTime();
    @autoreleasepool {
        __attribute__((objc_precise_lifetime)) NSMutableData *libraries=full ? [NSMutableData dataWithLength:PSGroupSize()] : nil;
        if (libraries.mutableBytes) readLibraries(root,libraries.mutableBytes);
        inspectFile(self,root,0,target,libraries.mutableBytes);
    }
    if (imageOK) inspectFile(self,root,1,target,0);
    milliseconds=(CACurrentMediaTime()-start)*1000;
    if (imageOK && pages==3 && passed) {
        stage=7;
        if (installedGame && selection) [PSGameFolder useInstalledFolder:0];
        saved=installedGame || (restored && !stale);
        if (!saved) {
            NSData *bookmark=[root bookmarkDataWithOptions:NSURLBookmarkCreationMinimalBookmark
                        includingResourceValuesForKeys:nil relativeToURL:nil error:0];
            if (bookmark) {
                [defaults removeObjectForKey:internalGame];
                [defaults setObject:bookmark forKey:bookmarkKey];
                saved=1;
            }
        }
        if (saved) archiveBookmark=[defaults dataForKey:bookmarkKey];
        message=!saved ? @"Read once" : restored ? @"Reopened" : @"Linked";
    }
    if (!installedGame) [root stopAccessingSecurityScopedResource];
}
- (void)cancelLaunch {
    __atomic_store_n(&cancelled,1,__ATOMIC_RELAXED);
#ifdef PS_AOT
    PSAOTLogLine("ui", "cancelLaunch");
    PSMovieCancel();
    [renderer suspendOutput];
#endif
}
- (void)launchDirect:(NSObject *)target {
    attempting=1;
    nativeDirect=1;
    clientOK=0;
    clientMS=0;
    message=@"Could not allocate game memory";
    __attribute__((objc_precise_lifetime)) NSMutableData *memory=[NSMutableData dataWithLength:sizeof(PSLaunchImage)];
    staged=memory.mutableBytes;
    if (!staged) { PSClearPrivate(&nativeSession,sizeof nativeSession); return; }
    observer=target;
#ifdef PS_AOT
    staged->compiledEntry=PSAOTEntryOffset();
#endif
    staged->progress=gameProgress;
    staged->observer=(__bridge void *)self;
    [self inspect:nil diagnostics:0 notify:nil];
    if (passed && saved && imageOK && !__atomic_load_n(&cancelled,__ATOMIC_RELAXED)) {
        NSUserDefaults *defaults=[NSUserDefaults standardUserDefaults];
        BOOL local=[PSGameFolder usingInstalledFolder:1];
        NSURL *root=local ? [PSGameFolder installedFolder:1] : nil;
        if (!local) {
            BOOL stale=0;
            NSData *link=[defaults dataForKey:steamFolderKey];
            if (link) root=[NSURL URLByResolvingBookmarkData:link options:NSURLBookmarkResolutionWithoutUI
                        relativeToURL:nil bookmarkDataIsStale:&stale error:0];
            if (stale) root=nil;
        }
        BOOL haveClient=0;
        if (root.isFileURL && (local || [root startAccessingSecurityScopedResource])) {
            haveClient=readSteamClientFile(root,staged);
            if (!local) [root stopAccessingSecurityScopedResource];
        }
        if (!haveClient) [PSGameFolder forgetSteam];
        if (haveClient && !__atomic_load_n(&cancelled,__ATOMIC_RELAXED)) {
            [observer performSelectorOnMainThread:@selector(launchWillVerify:) withObject:self waitUntilDone:0];
            staged->cpu.sample=sampleClock;
            arc4random_buf(staged->cpu.randomBytes,sizeof staged->cpu.randomBytes);
            double begin=CACurrentMediaTime();
            clientOK=PSLaunchScholarDirect(staged,&launch,&nativeSession)!=0;
            clientMS=(CACurrentMediaTime()-begin)*1000;
        }
    }
#ifdef PS_AOT
    reachedAOT=clientOK && staged->reachedEntry;
#endif
    PSClearPrivate(staged,sizeof *staged);
    staged=0;
    memory=nil;
#ifdef PS_AOT
    if (reachedAOT && !__atomic_load_n(&cancelled,__ATOMIC_RELAXED)) {
        [self runCompiledGame];
    }
#endif
    PSClearPrivate(&nativeSession,sizeof nativeSession);
    observer=nil;
}
#ifdef PS_AOT
- (void)runCompiledGame {
    [observer performSelectorOnMainThread:@selector(launchWillPrepare:) withObject:self waitUntilDone:0];
    message=@"Could not reopen the Game folder.";
    BOOL stale=0;
    NSURL *game=installedGame ? [PSGameFolder installedFolder:0] :
        [NSURL URLByResolvingBookmarkData:archiveBookmark options:NSURLBookmarkResolutionWithoutUI
                    relativeToURL:nil bookmarkDataIsStale:&stale error:0];
    if (stale || !game.isFileURL || (!installedGame && ![game startAccessingSecurityScopedResource])) return;
    NSURL *support=[[NSFileManager defaultManager] URLForDirectory:NSApplicationSupportDirectory
        inDomain:NSUserDomainMask appropriateForURL:nil create:1 error:0];
    NSURL *work=[support URLByAppendingPathComponent:@"PeakSouls" isDirectory:1];
    NSURL *saves=[PSGameFolder saveFolder];
    if (!saves || !work || ![[NSFileManager defaultManager] createDirectoryAtURL:work
            withIntermediateDirectories:1 attributes:nil error:0]) {
        message=@"Couldn’t open PeakSouls/Saves or private app storage. Check Files and free space.";
        if (!installedGame) [game stopAccessingSecurityScopedResource];
        return;
    }
    NSURL *logURL=[work URLByAppendingPathComponent:@"last_session.log" isDirectory:0];
    PSAOTLogBegin(logURL.fileSystemRepresentation);
    PSAOTLogLine("boot", "prepareGameDisplay");
    [observer performSelectorOnMainThread:@selector(prepareGameDisplay:) withObject:self waitUntilDone:1];
    if (!renderer || renderer.failure) {
        message=renderer.failure ?: @"Metal display unavailable.";
        PSAOTLogLine("boot", "prepareGameDisplay failed");
    } else {
        PSAOTLogLine("boot", "PSAOTRun start");
        int result=PSAOTRun(game.fileSystemRepresentation,saves.fileSystemRepresentation,work.fileSystemRepresentation,
            nativeSession.steamId,nativeSession.appId,nativeSession.ticket,nativeSession.ticketLength,
            renderer.runtime,&cancelled,&exitCode);
        cleanStop = PSAOTCanReuse() != 0;
        if (cleanStop) {
            PSAOTLogLine("boot", "finishRendering");
            [renderer finishRendering];
        } else {
            PSAOTLogLine("boot", "suspendOutput only (non-reusable)");
            [renderer suspendOutput];
        }
        switch (result) {
            case PS_AOT_SESSION: message=@"Steam session unavailable. Reconnect Steam."; break;
            case PS_AOT_STACK: message=@"Could not allocate the guest CPU stack."; break;
            case PS_AOT_ADDRESS: message=@"Could not reserve the game address at 0x140000000. Reopen PeakSouls."; break;
            case PS_AOT_PATH: message=@"Couldn’t open Game, PeakSouls/Saves or temporary storage."; break;
            case PS_AOT_IMAGE: message=@"Cannot load the exact DarkSoulsII.exe build used for this translation."; break;
            case PS_AOT_RESTART: message=@"Reopen PeakSouls before another game session."; break;
            default: {
                char crash[512];
                char fatal[256];
                if (PSAOTLastCrash(crash,sizeof crash))
                    message=@"Scholar crashed and was safely contained. Copy or share the report below.";
                else if (PSAOTLastFatal(fatal,sizeof fatal))
                    message=[NSString stringWithFormat:@"AOT stopped: %s",fatal];
                else
                    message=[NSString stringWithFormat:@"Scholar returned %u. %@",exitCode,
                        cleanStop ? @"Ready to launch again." : @"Reopen PeakSouls to play again."];
                break;
            }
        }
    }
    PSAOTLogLine("boot", "runCompiledGame done");
    PSAOTLogFlush();
    if (!installedGame) [game stopAccessingSecurityScopedResource];
}
#endif
- (NSString *)launchNote {
#ifdef PS_AOT
    if (reachedAOT) {
        char crash[512];
        if (PSAOTLastCrash(crash,sizeof crash))
            return @"Scholar crashed and was safely contained. Copy or share the report below.";
        if (__atomic_load_n(&cancelled,__ATOMIC_RELAXED))
            return cleanStop ? @"Scholar stopped cleanly. Ready to launch again."
                                   : @"Scholar stopped. Reopen PeakSouls before another game session.";
        return message;
    }
#endif
    if (cancelled || launch.entry.stop==PS_ENTRY_CANCELLED) return @"Launch cancelled.";
    if (!passed || !saved) return message ?: @"Check the game folder.";
    if (!launch.started)
        return @"Could not read steamclient64.dll. Choose the Steam folder containing steamclient64.dll.";
    if (launch.userReleased && launch.pipeReleased && launch.entry.stop!=PS_ENTRY_TERMINATE)
        return [NSString stringWithFormat:@"Steam interfaces closed. Scholar stopped at offset 0x%x before the compiled entry (stop %u).",
            launch.address,launch.entry.stop];
    if (launch.loadGroup && launch.entry.stop==PS_ENTRY_TERMINATE)
        return [NSString stringWithFormat:@"Scholar reported application load error %c:%010u and requested exit %u.",
            launch.loadGroup,launch.loadCode,launch.entry.exitCode];
    if (launch.entry.stop==PS_ENTRY_TERMINATE)
        return [NSString stringWithFormat:@"Scholar requested exit %u.",launch.entry.exitCode];
    if (launch.entry.stop==PS_ENTRY_LIMIT) return @"Scholar reached the instruction limit.";
    return [NSString stringWithFormat:@"Scholar stopped at offset 0x%x (stop %u).",launch.address,launch.entry.stop];
}
- (NSString *)launchDetails:(NSString *)revision {
    PSEntryReport *e=&launch.entry;
    NSString *appID=launch.appQueries ? [NSString stringWithFormat:@"%u",launch.appID] : @"not queried";
    NSMutableString *text=[NSMutableString stringWithCapacity:1024];
    [text appendFormat:@"PeakSouls " PS_DEVICE_TEST " · %@ | Scholar startup · iOS %@\n%@\n",
        revision,[UIDevice currentDevice].systemVersion,[self launchNote]];
#ifdef PS_AOT
    if (reachedAOT && renderer) {
        PSD3D11Stats stats=renderer.runtime->stats;
        [text appendFormat:@"%@\n",[renderer displayReport]];
        char crash[512];
        if (PSAOTLastCrash(crash,sizeof crash))
            [text appendFormat:@"Guest crash • %s\n",crash];
        char fatal[256];
        if (PSAOTLastFatal(fatal,sizeof fatal))
            [text appendFormat:@"AOT fatal • %s\n",fatal];
        char imports[1024];
        unsigned count=PSAOTMissingImports(imports,sizeof imports);
        if (count) [text appendFormat:@"Unimplemented imports called %u • %s\n",count,imports];
        if (renderer.runtime->last_error[0])
            [text appendFormat:@"D3D %s\n",renderer.runtime->last_error];
        [text appendFormat:@"ARM64 draws %u, presents %u, shaders %u, textures %u, pipelines %u, hardware BC %u\n",
            stats.draws,stats.presents,stats.shaders_created,stats.tex2d_created,
            renderer.cachedPipelineCount,renderer.supportsBC];
        char perf[640];
        if (PSAOTPerfReport(perf,sizeof perf))
            [text appendFormat:@"%@\n",[NSString stringWithUTF8String:perf]];
        [text appendFormat:@"%@\n",renderer.failure ?: @"No Metal error reported."];
    }
#endif
    [text appendFormat:@"Direct Valve Steamworks: ready %u, ticket returned %u/%u\n",
        launch.ready,launch.ticketReturned,launch.ticketQueries];
    [text appendFormat:@"Scholar %llu steps, %.1f ms, calls %u, stop %u, opcode %u, offset 0x%x (%u), stack %u B\n",
        (unsigned long long)launch.instructions,clientMS,e->apiCalls,e->stop,
        e->stop==PS_ENTRY_OPCODE ? e->opcode : 0,launch.address,launch.address,e->stackUsed];
    [text appendFormat:@"Registry %u/%u/%u, PID %u, path %u, process %u/%u/%u, loaded %u, files %u/%u, read %u B\n",
        launch.keys,launch.reads,launch.closed,launch.pid,launch.path,
        launch.opened,launch.alive,launch.released,launch.library,launch.filesClosed,launch.files,launch.bytes];
    [text appendFormat:@"Pipe %u/%u (handle %u), connect %u/%u, methods %u/%u, interfaces %u, last %u.%u\n",
        launch.pipeReturns,launch.pipeCalls,launch.pipeHandle,launch.connectReturns,launch.connectCalls,
        launch.methodReturns,launch.methodCalls,launch.interfaces,launch.methodKind,launch.methodSlot];
    [text appendFormat:@"SteamUtils universe %u, App ID %@ (calls %u), SteamUser %u (ID queries %u), released user %u, pipe %u\n",
        launch.universe,appID,launch.appQueries,launch.userInterface,launch.identityQueries,
        launch.userReleased,launch.pipeReleased];
    [text appendFormat:@"Relaunch %u, exit requested %u, code %u",
        e->relaunchStep,e->stop==PS_ENTRY_TERMINATE,e->exitCode];
#ifdef PS_AOT
    if (reachedAOT) {
        char logBuf[4096];
        if (PSAOTLogRead(logBuf,sizeof logBuf)) {
            const char *start = logBuf;
            // The ring can wrap in the middle of a UTF-8 character.
            while (((unsigned char)*start & 0xC0) == 0x80) ++start;
            [text appendFormat:@"\n\nSession log:\n%@",
                [NSString stringWithUTF8String:start] ?: [NSString stringWithFormat:@"%s",start]];
        }
    }
#endif
    return [NSString stringWithString:text];
}
- (NSString *)summaryFor:(NSString *)source {
    NSString *summary=[NSString stringWithFormat:
        @"Game files %@, %@, step %u/7, archive %u/3, Guard fixtures %u/%u"
         "\nScholar x64 %u steps, %.1f ms, stop %u, requested exit %u, isolated",
        message ?: @"Unavailable",source ?: @"local",stage,pages,
        guardChecks,PS_GUARD_TESTS,entry.steps,entryMS,entry.stop,entry.exitCode];
    if (!passed || !groupOK || !presenceOK || !entryOK) {
        summary=[NSString stringWithFormat:
            @"%@\nGroup %u/4, file %u, step %u, FMOD %u, presence %u, opcode %u",
            summary,group.mapped,group.file,group.step,group.stop,presence.stop,
            entry.stop==PS_ENTRY_OPCODE ? entry.opcode : 0u];
    }
    return summary;
}
@end
