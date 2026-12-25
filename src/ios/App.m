#import "Launch.h"
#import "SteamLogin.h"
#import "SteamInstall.h"
#import "SettingsSheet.h"
#import "DiagnosticsSheet.h"
#ifndef BUILD_ID
#include "build_id.h"
#endif
#ifdef PS_AOT
#import "Gamepad.h"
#import "AudioOut.h"
#include "metal_pass.h"
#include "Prologue.h"
#include "recomp_ios.h"
#endif

#ifdef PS_AOT
#if __has_include(<mach/mach.h>)
#include <mach/mach.h>
_Static_assert(TASK_VM_INFO==22 && TASK_VM_INFO_REV1_COUNT==38 &&
               offsetof(task_vm_info_data_t,phys_footprint)==144,"Unexpected TASK_VM_INFO layout");
#else
extern unsigned mach_task_self_;
extern int task_info(unsigned task, unsigned flavor, int *out, unsigned *count);
#endif

typedef struct {
    unsigned long long current, peak;
    BOOL valid;
} PSMemorySample;

static void sampleFootprint(PSMemorySample *m) {
    int words[38]={0};
    unsigned count=38;
    if (task_info(mach_task_self_,22,words,&count)==0 && count>=38) {
        unsigned long long bytes=(unsigned long long)(unsigned)words[36] |
                                 ((unsigned long long)(unsigned)words[37] << 32);
        m->current=bytes;
        if (bytes>m->peak) m->peak=bytes;
        m->valid=1;
    }
}

static NSString *mib(unsigned long long bytes) {
    return bytes ? [NSString stringWithFormat:@"%.1f MiB",bytes/1048576.0] : @"N/A";
}
#endif

#import "StartupReport.h"
#import "UITheme.h"
#import "DS2UI.h"

#ifdef PS_AOT
// The guest drives presentation. UIKit owns the viewport in points and the
// session owns the pixel dimensions, even across rotation and app switches.
@interface PSGameView : UIView
@end
@implementation PSGameView
+ (Class)layerClass { return [CAMetalLayer class]; }
@end
#endif

@interface PSController : UIViewController <UIDocumentPickerDelegate, PSSteamObserver, PSSettingsSheetDelegate, PSDiagnosticsDelegate, PSInstallObserver> {
    PSLaunchView *launcher;
    __weak PSDiagnosticsSheet *diagSheet;
    PSSteamLogin *login;
    PSSteamInstall *installer;
    BOOL previousIdleTimer;
    PSGameFolder *folder;
    PSGameFolder *launching;
    double launchBegan, firstSubmit;
    NSString *lastStartupReport;
    NSString *folderSource;
    unsigned bootStep;
    BOOL reading, picking, pickingClient, sceneActive, showLaunchResult, showRecoveredCrash;
#ifdef PS_AOT
    UIView *gameSurface;
    PSGameView *gameView;
    PSRenderSize nativeSize, renderSize;
    PSRenderSize outputSize;
    UIView *hudContainer;
    UIButton *stopGame;
    UIButton *padToggle;
    UIButton *aspectToggle;
    UIButton *displayToggle;
    PSGameDisplayMenu *displayMenu;
    UILabel *motionLegend;
    PSMotionView motionView;
    PSGamepadOverlay *gamepad;
    PSGameFolder *compiledSession;
    PSMemorySample gameMemory;
    NSString *sessionTag;
    BOOL awaitingFrame;
    unsigned resumeFrame;
    unsigned gameSamples;
#endif
}
@end

#ifdef PS_AOT
@interface PSKeyboardRequest : NSObject {
@public
    NSString *title;
    NSString *existing;
    uint32_t maxChars;
    BOOL isPassword;
}
@end
@implementation PSKeyboardRequest @end

static __weak id g_activeController = nil;

static void psShowKeyboardCallback(const char *desc, const char *existing,
                                   uint32_t max_chars, int is_password) {
    @autoreleasepool {
        id ctrl = g_activeController;
        if (!ctrl) {
            PSAOTSubmitKeyboard(0, "");
            return;
        }
        PSKeyboardRequest *req = [PSKeyboardRequest new];
        req->title = (desc && desc[0]) ? [NSString stringWithUTF8String:desc] : @"Enter Text";
        req->existing = (existing && existing[0]) ? [NSString stringWithUTF8String:existing] : @"";
        req->maxChars = max_chars ? max_chars : 16;
        req->isPassword = is_password != 0;
        [ctrl performSelectorOnMainThread:@selector(presentKeyboard:) withObject:req waitUntilDone:0];
    }
}
#endif

static void psUncaughtException(NSException *exc) {
    NSString *stack = [exc.callStackSymbols componentsJoinedByString:@"\n"];
    NSString *report = [NSString stringWithFormat:
        @"PeakSouls " PS_DEVICE_TEST " · " BUILD_ID " | Uncaught Objective-C Exception\n"
         "Name: %@\nReason: %@\n\nStack:\n%@",
        exc.name ?: @"(unknown)", exc.reason ?: @"(none)", stack ?: @"(unavailable)"];
#ifdef PS_AOT
    const char *utf8 = report.UTF8String;
    if (utf8) PSAOTLogLine("objc-exc", utf8);
    PSAOTLogFlush();
    char logBuf[4096];
    if (PSAOTLogRead(logBuf, sizeof logBuf)) {
        report = [NSString stringWithFormat:@"%@\n\nSession log:\n%s", report, logBuf];
    }
#endif
    [[NSUserDefaults standardUserDefaults] setObject:report forKey:PSStartupReportKey];
}

#ifdef PS_AOT
static NSString *psLogField(char *buf, const char *tag) {
    char *start = strstr(buf,tag);
    if (!start) return nil;
    start += __builtin_strlen(tag);
    char *end = strstr(start,"\n");
    if (!end || end == start) return nil;
    *end = 0;
    NSString *value = [NSString stringWithUTF8String:start];
    *end = '\n';
    return value;
}

static NSString *psRecoverUnfinishedSessionLog(void) {
    NSURL *support = [[NSFileManager defaultManager] URLForDirectory:NSApplicationSupportDirectory
        inDomain:NSUserDomainMask appropriateForURL:nil create:0 error:0];
    NSURL *logURL = [[support URLByAppendingPathComponent:@"PeakSouls" isDirectory:1]
        URLByAppendingPathComponent:@"last_session.log" isDirectory:0];
    const char *path = logURL.fileSystemRepresentation;
    if (!path) return nil;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return nil;
    // Keep the original build and session identity, even after an IPA update.
    // The shutdown/crash marker is at the END even for a long play session.
    char head[768], buf[4096];
    long nHead = read(fd,head,sizeof head - 1);
    head[nHead > 0 ? nHead : 0] = 0;
    NSString *header = psLogField(head,"[report] ");
    if (header.length) header = [header stringByReplacingOccurrencesOfString:@" | iOS "
        withString:@" | Recovered crash log · iOS "];
    NSString *tag = psLogField(head,"[run] ");
    long long length = lseek(fd,0,2);
    BOOL clipped = length >= (long long)sizeof buf;
    if (lseek(fd,clipped ? length - (long long)sizeof buf + 1 : 0,0) < 0) {
        close(fd);
        return nil;
    }
    long total = 0;
    while (total < (long)(sizeof buf - 1)) {
        long n = read(fd, buf + total, (unsigned long)(sizeof buf - 1 - (unsigned long)total));
        if (n <= 0) break;
        total += n;
    }
    close(fd);
    if (total <= 0) return nil;
    buf[total] = '\0';
    // Clean sessions always finish with "[ui] folderReady done".
    if (strstr(buf, "[ui] folderReady done")) return nil;
    // Mark recovered so subsequent normal launches don't re-pop the same report.
    int wfd = open(path, O_WRONLY | O_APPEND);
    if (wfd >= 0) {
        const char marker[] = "[ui] folderReady done (recovered)\n";
        (void)write(wfd, marker, sizeof marker - 1);
        close(wfd);
    }
    char *tail = buf;
    if (clipped) {
        char *line = strstr(buf,"\n");
        if (line) tail = line + 1;
    }
    if (!header.length) header = [NSString stringWithFormat:
        @"PeakSouls " PS_DEVICE_TEST " · %@ | Recovered crash log · iOS %@",
        @BUILD_ID, [UIDevice currentDevice].systemVersion];
    NSString *saved = [[NSUserDefaults standardUserDefaults] stringForKey:PSStartupReportKey];
    // A previous launch's report can outlive a crash during initial setup.
    BOOL matches = tag.length && saved.length && strstr(saved.UTF8String, tag.UTF8String);
    NSString *snapshot = matches ? [NSString stringWithFormat:@"\nLast checkpoint\n%@",saved] : @"";
    NSString *reason = strstr(tail,"[fault]") ? @"Native fault recorded." :
        strstr(tail,"[objc-exc]") ? @"Objective-C exception recorded." :
        strstr(tail,"[aot-fatal]") ? @"Compiled game error recorded." :
        @"No fault was recorded. The last event alone does not identify the cause.";
    return [NSString stringWithFormat:
        @"%@\nPrevious session ended before returning to the launcher. %@\n\nSession log:\n%@%@",
        header, reason, [NSString stringWithUTF8String:tail] ?: [NSString stringWithFormat:@"%s",tail], snapshot];
}
#endif

@implementation PSController
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor=PSInk(PS_COLOR_PAPER);
    login=[PSSteamLogin new];
    [login attach:self];
    launcher=[PSLaunchView new];
    [self.view addSubview:launcher];
    [launcher build:self];
    // Make Saves visible in Files even before the first game launch.
    [PSGameFolder saveFolder];
#ifdef PS_AOT
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(gameScreenshot:)
        name:UIApplicationUserDidTakeScreenshotNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(gameMemoryWarning:)
        name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
    NSString *recovered = psRecoverUnfinishedSessionLog();
    if (recovered.length) {
        lastStartupReport = recovered;
        [[NSUserDefaults standardUserDefaults] setObject:recovered forKey:PSStartupReportKey];
        showRecoveredCrash = 1;
    }
#endif
    [self steamDidChange];
}
- (NSUInteger)supportedInterfaceOrientations {
#ifdef PS_AOT
    if (gameSurface)
        return PSPrefLandscapeGame() ? UIInterfaceOrientationMaskLandscape : UIInterfaceOrientationMaskPortrait;
#endif
    return UIInterfaceOrientationMaskAllButUpsideDown;
}
- (BOOL)prefersStatusBarHidden {
#ifdef PS_AOT
    return gameSurface != nil;
#else
    return 0;
#endif
}
- (BOOL)prefersHomeIndicatorAutoHidden {
#ifdef PS_AOT
    return gameSurface != nil;
#else
    return 0;
#endif
}
- (NSUInteger)preferredScreenEdgesDeferringSystemGestures {
#ifdef PS_AOT
    return gameSurface ? UIRectEdgeAll : UIRectEdgeNone;
#else
    return UIRectEdgeNone;
#endif
}
- (void)applyOrientationMask:(NSUInteger)mask {
    [self setNeedsUpdateOfSupportedInterfaceOrientations];
    [self setNeedsStatusBarAppearanceUpdate];
    [self setNeedsUpdateOfHomeIndicatorAutoHidden];
    [self setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
    UIWindowScene *scene = self.view.window.windowScene;
    if (!scene) return;
    Class prefCls = NSClassFromString(@"UIWindowSceneGeometryPreferencesIOS");
    if (!prefCls) return;
    id prefs = [(id<PSGeoPrefIOSProto>)[prefCls alloc] initWithInterfaceOrientations:mask];
    if (prefs) [scene requestGeometryUpdateWithPreferences:prefs errorHandler:^(NSError *err) { (void)err; }];
}
- (void)steamDidChange {
    if (installer) {
        if (!login.canDownload) [installer pause];
        return;
    }
    if (!launching) [launcher home:login folder:folder reading:reading];
}
- (void)openDiagnostics {
    if (installer || login.busy || reading || picking || self.presentedViewController) return;
    BOOL runNow = (!folder || !folder->diagnostic) && [PSGameFolder hasBookmark];
    PSDiagnosticsSheet *sheet = [PSDiagnosticsSheet new];
    sheet->delegate = self;
    sheet->revision = @BUILD_ID;
    sheet->initialFolder = folder;
    sheet->initialBusy = runNow;
    diagSheet = sheet;
    [self presentSheet:sheet detents:@[[UISheetPresentationControllerDetent largeDetent]]];
    if (runNow) [self beginRead:nil source:@"retry" diagnostics:1];
}
- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    [self layoutPages];
}
#ifdef PS_AOT
- (void)syncGameDrawable {
    CAMetalLayer *layer = (CAMetalLayer *)gameView.layer;
    CGSize current = layer.drawableSize;
    if (!PSMetalDrawableMatches(outputSize.width, outputSize.height, current.width, current.height))
        layer.drawableSize = (CGSize){outputSize.width, outputSize.height};
}
#endif
- (void)layoutPages {
    CGRect rect=self.view.bounds;
    UIEdgeInsets safe=self.view.safeAreaInsets;
    launcher.frame=rect;
    [launcher arrange:safe];
#ifdef PS_AOT
    if (!gameSurface) return;
    gameSurface.frame=rect;
    displayMenu.frame=rect;
    BOOL landscape = rect.size.width > rect.size.height;
    double width, height;
    if (renderSize.mode == PS_WIDE) {
        width = rect.size.width;
        height = width * renderSize.height / renderSize.width;
        if (height > rect.size.height) {
            height = rect.size.height;
            width = height * renderSize.width / renderSize.height;
        }
    } else if (landscape && PSPrefAspectFill()) {
        width = __builtin_fmax(rect.size.width, rect.size.height * 16.0 / 9.0);
        height = width * 9.0 / 16.0;
    } else {
        width = __builtin_fmin(rect.size.width, rect.size.height * 16.0 / 9.0);
        height = width * 9.0 / 16.0;
    }
    double topBar = safe.top + 54.0;
    double y = (rect.size.height - height) * 0.5;
    if (gamepad && gamepad.touchControlsVisible && !landscape && y > topBar) y = topBar;
    gameView.frame=(CGRect){{(rect.size.width - width) * 0.5, y}, {width, height}};
    [self syncGameDrawable];
    [gamepad layoutForBounds:rect safe:safe];

    // Keep diagnostics within the existing HUD, including in Wide mode.
    double btnW = 42.0, btnH = 34.0, gap = 8.0, padX = 8.0;
    // Wide is a distinct game resolution, so an in-session crop toggle
    // only makes sense for the two 16:9 presentation modes.
    aspectToggle.hidden = !landscape || renderSize.mode == PS_WIDE;
    double buttons = aspectToggle.hidden ? 3 : 4;
    double hudW = buttons * btnW + (buttons - 1) * gap + 2.0 * padX;
    double hudH = btnH + 8.0;
    double hudY = safe.top + (landscape ? 8.0 : 6.0);
    hudContainer.frame = PSBox((rect.size.width - hudW) * 0.5, hudY, hudW, hudH);
    PSSetCapsuleCorners(hudContainer, hudH * 0.5);
    stopGame.frame     = PSBox(padX, 4.0, btnW, btnH);
    padToggle.frame    = PSBox(padX + btnW + gap, 4.0, btnW, btnH);
    aspectToggle.frame = PSBox(padX + 2.0 * (btnW + gap), 4.0, btnW, btnH);
    displayToggle.frame = PSBox(hudW - padX - btnW, 4.0, btnW, btnH);
    if (motionLegend) {
        double labelW = __builtin_fmin(400.0, rect.size.width - safe.left - safe.right - 12.0);
        motionLegend.frame = PSBox((rect.size.width - labelW) * 0.5, hudY + hudH + 4.0, labelW, 24.0);
    }
#endif
}
- (void)launchWillVerify:(PSGameFolder *)attempt {
    if (attempt==launching && !__atomic_load_n(&attempt->cancelled,__ATOMIC_RELAXED))
        [launcher launchStage:PSLaunchVerify];
}
- (void)launchWillPrepare:(PSGameFolder *)attempt {
    if (attempt==launching && !__atomic_load_n(&attempt->cancelled,__ATOMIC_RELAXED))
        [launcher launchStage:PSLaunchGraphics];
}
- (void)tickLaunch:(PSGameFolder *)attempt {
    if (attempt!=launching || __atomic_load_n(&attempt->cancelled,__ATOMIC_RELAXED)) return;
    double now=CACurrentMediaTime();
    double delay=.25;
#ifdef PS_AOT
    if (gameSurface && sceneActive) {
        // A covered Metal layer may defer its presented callback. Only use
        // the fallback after the renderer has submitted a real drawable.
        if (!firstSubmit && attempt->renderer.hasSubmittedDrawable) firstSubmit=now;
        if (attempt->renderer.displayedFrames || (firstSubmit && now-firstSubmit>.35)) {
            [launcher endLoading];
            return;
        }
        delay=.05;
    }
#endif
    [launcher elapsed:(unsigned)(now-launchBegan)];
    [self performSelector:@selector(tickLaunch:) withObject:attempt afterDelay:delay];
}
#ifdef PS_AOT
- (void)refreshHudIcons {
    if (!padToggle || !aspectToggle) return;
    UIColor *bg = PSInkAlpha(0x141920, 0.52);
    BOOL padOn = gamepad && gamepad.touchControlsVisible;
    padToggle.configuration = PSOverlayButtonConfig(nil, @"gamecontroller.fill", bg,
                                                    padOn ? PSInk(PS_COLOR_GOLD) : PSInkAlpha(PS_COLOR_BRIGHT, 0.65));
    NSString *aspSym = PSPrefAspectFill() ? @"arrow.down.right.and.arrow.up.left"
                                          : @"arrow.up.left.and.arrow.down.right";
    aspectToggle.configuration = PSOverlayButtonConfig(nil, aspSym, bg,
                                                       PSPrefAspectFill() ? PSInk(PS_COLOR_GOLD) : PSInk(PS_COLOR_BRIGHT));
    displayToggle.configuration = PSOverlayButtonConfig(nil, @"gearshape.fill", bg,
        PSInk(motionView == PSMotionOff ? PS_COLOR_BRIGHT : PS_COLOR_GOLD));
}
- (void)updateMotionLegend:(PSGameFolder *)attempt {
    if (!motionLegend || attempt != launching || motionView == PSMotionOff) return;
    unsigned sources = [attempt->renderer motionSources];
    NSString *label = nil;
    switch (motionView) {
        case PSMotionCoverage: label = @"Coverage · cyan skinned · gold rigid · red depth mismatch"; break;
        case PSMotionObjects: label = @"Object vectors · hue shows direction · brightness shows speed"; break;
        case PSMotionMetalFX: label = @"MetalFX input · final motion vectors"; break;
        case PSMotionRelative: label = @"Object motion · camera motion removed"; break;
        default: return;
    }
    if (!(sources & PSMotionHasCamera)) label = @"Motion vectors · waiting for world";
    else if (!(sources & PSMotionHasObjects))
        label = motionView == PSMotionMetalFX ? @"MetalFX input · camera only" : @"No object vectors this frame";
    if (![motionLegend.text isEqualToString:label]) motionLegend.text = label;
    [self performSelector:@selector(updateMotionLegend:) withObject:attempt afterDelay:0.25];
}
- (void)openGameDisplay {
    if (!launching || !gameSurface || displayMenu || self.presentedViewController) return;
    PSHapticImpact(PSImpactLight);
    displayMenu = [[PSGameDisplayMenu alloc] initWithRenderer:launching->renderer native:nativeSize
        current:renderSize motion:motionView target:self apply:@selector(applyGameDisplay) cancel:@selector(closeGameDisplay)];
    displayMenu.frame = gameSurface.bounds;
    hudContainer.hidden = 1;
    motionLegend.hidden = 1;
    [gamepad setMenuOpen:1];
    [gameSurface addSubview:displayMenu];
}
- (void)closeGameDisplay {
    [displayMenu removeFromSuperview];
    displayMenu = nil;
    hudContainer.hidden = 0;
    motionLegend.hidden = motionView == PSMotionOff;
    [gamepad setMenuOpen:0];
}
- (void)applyGameDisplay {
    if (!displayMenu || !launching) return;
    PSRenderSize next = displayMenu.renderSize;
    PSMotionView mode = displayMenu.motionView;
    unsigned preset = displayMenu.preset, percent = displayMenu.percent;
    [self closeGameDisplay];
    __weak PSController *owner = self;
    __weak PSGameFolder *attempt = launching;
    void (^finish)(BOOL) = ^(BOOL applied) {
        PSController *controller = owner;
        if (!controller || !controller->gameSurface || controller->launching != attempt) return;
        controller->displayToggle.enabled = 1;
        if (!applied) {
            PSAOTLogLine("display", "resize rejected");
            [controller installNotice:@"Scholar could not change resolution. The previous scale is still selected."];
            return;
        }
        PSSaveRenderScale(preset, percent);
        controller->renderSize = next;
        controller->outputSize = PSPrefTemporalUpscale() ? controller->nativeSize : next;
        PSAOTLogLine("display", PSRenderSizeLabel(next, controller->outputSize).UTF8String);
        [controller selectMotionView:mode];
        [controller layoutPages];
        [controller->launcher updateDisplayChoice];
    };
    if (PSSameRenderSize(next, renderSize)) {
        finish(1);
    } else {
        displayToggle.enabled = 0;
        [launching->renderer requestWidth:next.width height:next.height completion:finish];
    }
}
- (void)selectMotionView:(PSMotionView)mode {
    motionView = mode;
    [launching->renderer setMotionView:motionView];
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(updateMotionLegend:) object:launching];
    motionLegend.hidden = motionView == PSMotionOff;
    [self updateMotionLegend:launching];
    [self refreshHudIcons];
}
- (void)logGameEvent:(const char *)event {
    if (!gameSurface || !launching) return;
    sampleFootprint(&gameMemory);
    NSString *sample = [NSString stringWithFormat:
        @"%@, footprint %@, peak %@",[launching->renderer progressSummary],
        mib(gameMemory.current),mib(gameMemory.peak)];
    PSAOTLogLine(event,sample.UTF8String);
}
- (void)gameScreenshot:(id)note {
    (void)note;
    [self logGameEvent:"screenshot"];
}
- (void)gameMemoryWarning:(id)note {
    (void)note;
    if (!gameSurface || !launching) return;
    [self logGameEvent:"memory warning"];
    unsigned bytes = [launching->renderer discardReusableBuffers];
    PSAOTLogLine("released buffers",mib(bytes).UTF8String);
    if (launching->renderer) {
        lastStartupReport = [self formatLiveReport:@"Memory warning" attempt:launching];
        [[NSUserDefaults standardUserDefaults] setObject:lastStartupReport forKey:PSStartupReportKey];
    }
}
- (NSString *)formatLiveReport:(NSString *)status attempt:(PSGameFolder *)attempt {
    char perf[1024] = {0};
    PSAOTPerfReport(perf, sizeof perf);
    unsigned elapsed = (unsigned)(CACurrentMediaTime() - launchBegan);
    return [NSString stringWithFormat:
        @"PeakSouls " PS_DEVICE_TEST " · %@ | Scholar startup · iOS %@\n%@ at %u s.\nDisplayed %u frames, footprint %@, sampled peak %@.\n%@\n%@\n%s",
        @BUILD_ID, [UIDevice currentDevice].systemVersion, status, elapsed,
        attempt->renderer.displayedFrames, mib(gameMemory.current), mib(gameMemory.peak),
        sessionTag, [attempt->renderer timingReport], perf];
}
- (void)sampleGameMemory:(PSGameFolder *)attempt {
    if (!gameSurface || attempt!=launching || !sceneActive) return;
    if (__atomic_load_n(&attempt->cancelled,__ATOMIC_RELAXED)) return;
    if (awaitingFrame && attempt->renderer.displayedFrames > resumeFrame) {
        awaitingFrame = 0;
        [self logGameEvent:resumeFrame ? "frames resumed" : "first display"];
    }
    if (awaitingFrame) {
        sampleFootprint(&gameMemory);
        [self performSelector:@selector(sampleGameMemory:) withObject:attempt afterDelay:1.0];
        return;
    }
    // Steady state: poll every 5 s, log every 15 s (persist NSUserDefaults only on lifecycle/stop events).
    unsigned tick = gameSamples++;
    if (!(tick % 3)) [self logGameEvent:"sample"];
    else sampleFootprint(&gameMemory);
    [self performSelector:@selector(sampleGameMemory:) withObject:attempt afterDelay:5.0];
}
- (void)prepareGameDisplay:(PSGameFolder *)attempt {
    if (!sceneActive || attempt!=launching || compiledSession || __atomic_load_n(&attempt->cancelled,__ATOMIC_RELAXED)) return;
    unsigned long long nonce;
    arc4random_buf(&nonce,sizeof nonce);
    sessionTag = [NSString stringWithFormat:@"Session %016llx",nonce];
    PSAOTLogLine("report",[NSString stringWithFormat:
        @"PeakSouls " PS_DEVICE_TEST " · %@ | iOS %@",
        @BUILD_ID, [UIDevice currentDevice].systemVersion].UTF8String);
    PSAOTLogLine("run",sessionTag.UTF8String);
    awaitingFrame = 1;
    resumeFrame = 0;
    PSAOTLogLine("ui", "prepareGameDisplay start");
    sampleFootprint(&gameMemory);
    PSAOTLogLine("before Metal",mib(gameMemory.current).UTF8String);
    id<MTLDevice> displayDevice=MTLCreateSystemDefaultDevice();
    if (!displayDevice) return;
    gameView = [[PSGameView alloc] initWithFrame:self.view.bounds];
    if (!gameView) return;
    gameView.opaque=1;
    nativeSize = PSSelectedNativeSize(self.view);
    renderSize = PSChooseRenderSize(nativeSize, PSPrefRenderScale(), PSPrefCustomPercent());
    BOOL temporal = PSPrefTemporalUpscale();
    outputSize = temporal ? nativeSize : renderSize;
    attempt->renderer=[[PSMetalD3D11 alloc] initWithDevice:displayDevice
                                                     width:renderSize.width height:renderSize.height
                                               outputWidth:outputSize.width outputHeight:outputSize.height
                                                  temporal:temporal];
    if (![attempt->renderer attachOutput:(CAMetalLayer *)gameView.layer]) return;
    gameSurface=[UIView new];
    gameSurface.backgroundColor=[UIColor colorWithRed:0 green:0 blue:0 alpha:1];
    gameSurface.clipsToBounds=1;
    [gameSurface addSubview:gameView];
    gamepad=[[PSGamepadOverlay alloc] initWithFrame:self.view.bounds];
    [gameSurface addSubview:gamepad];

    hudContainer = [UIView new];
    hudContainer.backgroundColor = PSInkAlpha(PS_COLOR_PAPER, 0.58);
    [gameSurface addSubview:hudContainer];
    UIColor *hudBg = PSInkAlpha(0x141920, 0.52);
    stopGame = PSMakeOverlayButton(nil, @"xmark", hudBg, PSInk(PS_COLOR_BAD),
                                   self, @selector(confirmStopGame));
    padToggle = PSMakeOverlayButton(nil, @"gamecontroller.fill", hudBg, PSInk(PS_COLOR_GOLD),
                                    self, @selector(toggleGamepad));
    aspectToggle = PSMakeOverlayButton(nil, @"arrow.up.left.and.arrow.down.right", hudBg, PSInk(PS_COLOR_BRIGHT),
                                       self, @selector(toggleAspectMode));
    [hudContainer addSubview:stopGame];
    [hudContainer addSubview:padToggle];
    [hudContainer addSubview:aspectToggle];
    displayToggle = PSMakeOverlayButton(nil, @"gearshape.fill", hudBg, PSInk(PS_COLOR_BRIGHT),
                                        self, @selector(openGameDisplay));
    displayToggle.accessibilityLabel = @"Display settings";
    [hudContainer addSubview:displayToggle];
    motionView = PSMotionOff;
    if (temporal) {
        motionLegend = [UILabel new];
        motionLegend.userInteractionEnabled = 0;
        motionLegend.textAlignment = NSTextAlignmentCenter;
        motionLegend.font = [UIFont systemFontOfSize:12.0 weight:0.4];
        motionLegend.textColor = PSInk(PS_COLOR_BRIGHT);
        motionLegend.backgroundColor = PSInkAlpha(0x101419, 0.88);
        motionLegend.adjustsFontSizeToFitWidth = 1;
        motionLegend.minimumScaleFactor = 0.7;
        motionLegend.hidden = 1;
        PSSetCapsuleCorners(motionLegend, 12.0);
        [gameSurface addSubview:motionLegend];
    }

    [gamepad startPolling];
    g_activeController = self;
    PSAOTSetKeyboardHandler(psShowKeyboardCallback);
    PSAudioOutStart();
    [login setGameRunning:1];
    [self.view insertSubview:gameSurface atIndex:0];
    [launcher launchStage:PSLaunchFirstFrame];
    [self refreshHudIcons];
    [self applyOrientationMask:PSPrefLandscapeGame() ? UIInterfaceOrientationMaskLandscape
                                                     : UIInterfaceOrientationMaskPortrait];
    [self sampleGameMemory:attempt];
    [self layoutPages];
    PSAOTLogLine("ui", "prepareGameDisplay done");
}
- (void)confirmStopGame {
    if (!launching || self.presentedViewController) return;
    PSAOTLogLine("ui", "confirmStopGame");
    PSHapticImpact(PSImpactLight);
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"Stop Scholar?"
        message:@"Make sure you quit to title in-game to save your progress." preferredStyle:1];
    [alert addAction:[UIAlertAction actionWithTitle:@"Keep Playing" style:1 handler:nil]];
    [alert addAction:[UIAlertAction actionWithTitle:@"Stop" style:2 handler:^(UIAlertAction *a) {
        (void)a;
        // Let the alert finish dismissing before stopping Scholar and rotating back to portrait.
        [self performSelector:@selector(stopActiveGame) withObject:nil afterDelay:0.15];
    }]];
    [self presentViewController:alert animated:1 completion:nil];
}
- (void)presentKeyboard:(PSKeyboardRequest *)req {
    if (!sceneActive || !gameSurface || self.presentedViewController) {
        PSAOTSubmitKeyboard(0, "");
        return;
    }
    NSString *title = req->title.length ? req->title : @"Character Name";
    NSString *existing = req->existing ?: @"";
    uint32_t maxChars = req->maxChars;
    BOOL isPwd = req->isPassword;
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:title
        message:nil preferredStyle:1];
    [alert addTextFieldWithConfigurationHandler:^(UITextField *tf) {
        tf.text = existing;
        tf.placeholder = @"Enter name";
        tf.secureTextEntry = isPwd;
    }];
    __weak UIAlertController *weakAlert = alert;
    [alert addAction:[UIAlertAction actionWithTitle:@"Cancel" style:1 handler:^(UIAlertAction *a) {
        (void)a;
        PSAOTSubmitKeyboard(0, "");
    }]];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:0 handler:^(UIAlertAction *a) {
        (void)a;
        UIAlertController *strongAlert = weakAlert;
        UITextField *tf = strongAlert ? strongAlert.textFields.firstObject : nil;
        NSString *txt = tf.text ?: @"";
        if (maxChars && txt.length > maxChars) txt = [txt substringToIndex:maxChars];
        const char *utf8 = txt.UTF8String;
        PSAOTSubmitKeyboard(1, utf8 ? utf8 : "");
    }]];
    [self presentViewController:alert animated:1 completion:nil];
}
- (void)toggleGamepad {
    PSHapticImpact(PSImpactLight);
    [gamepad toggleTouchControls];
    [self refreshHudIcons];
    [self layoutPages];
}
- (void)toggleAspectMode {
    PSHapticImpact(PSImpactLight);
    PSPrefSetBool(@"PSPrefAspectFill", !PSPrefAspectFill());
    [self refreshHudIcons];
    [self layoutPages];
}
#endif
- (void)runDirectLaunch:(id)unused {
    (void)unused;
    @autoreleasepool {
        PSGameFolder *attempt=launching;
        [attempt launchDirect:self];
        [self performSelectorOnMainThread:@selector(folderReady:) withObject:attempt waitUntilDone:0];
    }
}
- (void)beginDirectLaunch {
    if (installer || reading || picking || !sceneActive || !PSOfferLaunch(login,folder) || !login.hasTicket)
        return;
#ifdef PS_AOT
    if (compiledSession) { [self showStartupReport:@"Reopen PeakSouls before another game session."]; return; }
#endif
    PSGameFolder *attempt=[PSGameFolder new];
    if (!attempt || ![login fillNativeSession:&attempt->nativeSession]) return;
    launching=attempt;
    reading=1;
    launchBegan=CACurrentMediaTime();
    firstSubmit=0;
    [launcher launchStage:PSLaunchFiles];
    [self tickLaunch:attempt];
#ifdef PS_AOT
    NSThread *thread=[[NSThread alloc] initWithTarget:self selector:@selector(runDirectLaunch:) object:nil];
    thread.stackSize=16u<<20;
    thread.qualityOfService=25; // NSQualityOfServiceUserInitiated
    [thread start];
#else
    [self performSelectorInBackground:@selector(runDirectLaunch:) withObject:nil];
#endif
}
- (void)stopActiveGame {
    if (!launching) return;
#ifdef PS_AOT
    PSAOTLogLine("ui", "stopActiveGame start");
    if (gameSurface && launching->renderer) {
        sampleFootprint(&gameMemory);
        lastStartupReport = [self formatLiveReport:@"Stopped by user" attempt:launching];
        [[NSUserDefaults standardUserDefaults] setObject:lastStartupReport forKey:PSStartupReportKey];
    }
    stopGame.enabled = 0;
    if (gameSurface)
        [self performSelector:@selector(reportPendingStop:) withObject:launching afterDelay:2.0];
#endif
    [launching cancelLaunch];
#ifdef PS_AOT
    PSAOTLogFlush();
#endif
    if (!launcher.hidden) [launcher launchStage:PSLaunchStopping];
}
- (void)installNotice:(NSString *)message {
    if (!sceneActive || self.presentedViewController) return;
    UIAlertController *a=[UIAlertController alertControllerWithTitle:@"PeakSouls Setup" message:message preferredStyle:1];
    [a addAction:[UIAlertAction actionWithTitle:@"OK" style:0 handler:nil]];
    [self presentViewController:a animated:1 completion:nil];
}
- (void)installProgress:(NSString *)status detail:(NSString *)detail fraction:(double)fraction {
    if (installer) [launcher installProgress:status detail:detail fraction:fraction];
}
- (void)installFinished:(NSString *)error game:(BOOL)game {
    if (!installer) return;
    installer=nil;
    [UIApplication sharedApplication].idleTimerDisabled=previousIdleTimer;
    if (!error && game) {
        [self beginRead:nil source:@"Steam download" diagnostics:0];
        return;
    }
    [self steamDidChange];
    if (error.length) [self installNotice:error];
}
- (void)beginInstall:(BOOL)game {
    if (installer || reading || picking || launching || !sceneActive || !login.canDownload) {
        [self steamDidChange];
        return;
    }
    installer=[PSSteamInstall new];
    previousIdleTimer=[UIApplication sharedApplication].idleTimerDisabled;
    [UIApplication sharedApplication].idleTimerDisabled=1;
    [self installProgress:@"Preparing" detail:@"Checking the install location in Files." fraction:-1];
    [installer start:login game:game observer:self];
}
- (void)setupFiles:(BOOL)game {
    if (self.presentedViewController || installer) return;
    BOOL partial=game && [PSSteamInstall hasPartialGame];
    NSString *message=game ?
        @"Install Scholar and Steam files in On My iPhone → PeakSouls. Allow 20 GB free and keep PeakSouls open on Wi-Fi. New folders are linked automatically. Your originals stay in place." :
        @"Download the Windows update package from Valve over Wi-Fi (about 73 MB). PeakSouls keeps only steamclient64.dll in its Steam folder in Files.";
    UIAlertController *a=[UIAlertController alertControllerWithTitle:game ? @"Install Scholar" : @"Set Up Steam Files"
        message:message preferredStyle:1];
    [a addAction:[UIAlertAction actionWithTitle:partial ? @"Resume Download" : @"Download from Steam"
        style:0 handler:^(UIAlertAction *action){
            (void)action;
            [self beginInstall:game];
        }]];
    [a addAction:[UIAlertAction actionWithTitle:game ? @"Choose Game Folder" : @"Choose Steam Folder"
        style:0 handler:^(UIAlertAction *action){
            (void)action;
            [self openFolderPicker:!game];
        }]];
    [a addAction:[UIAlertAction actionWithTitle:@"Cancel" style:1 handler:nil]];
    [self presentViewController:a animated:1 completion:nil];
}
- (void)steamLogin:(UIButton *)sender {
    (void)sender;
    if (installer) { [installer pause]; return; }
    if (launching) {
        [self stopActiveGame];
        return;
    }
    if (picking || !sceneActive) return;
    switch (PSCurrentHomeStep(login,folder,reading)) {
    case PSHomeReading: return;
    case PSHomeSigningIn: [login cancel]; return;
    case PSHomeGameFolder: [self setupFiles:1]; return;
    case PSHomeSignIn:
        if (login.saved) [login connectSaved];
        else [login show];
        return;
    case PSHomeOwnership:
        if (login.checkingOwnership) return;
        if (login.inLibrary) [login checkOwnership];
        else [login show];
        return;
    case PSHomeSteamFolder: [self setupFiles:0]; return;
    case PSHomePlay: [self beginDirectLaunch]; return;
    }
}
- (BOOL)diagnosticsCopyReport {
    if (reading) return 0;
    BOOL passed=!folder || (folder->passed && folder->imageOK && folder->saved);
    NSString *folderReport=folder ? [folder summaryFor:folderSource] : @"No game folder selected.";
    NSString *text=[NSString stringWithFormat:
        @"PeakSouls " PS_DEVICE_TEST " · %@ | Offline diagnostics   ·   iOS %@\n%@\n%@",
        @BUILD_ID,[UIDevice currentDevice].systemVersion,passed ? @"ALL PASSED" : @"FAILED",folderReport];
    return PSWriteReportToPasteboard(text);
}
- (void)diagnosticsForgetFolder {
    if (login.busy || reading || picking) return;
    [PSGameFolder forget];
    folder=nil;
    [diagSheet updateFolder:nil progress:nil step:0];
    [self steamDidChange];
}
- (void)diagnosticsRunChecks {
    if (!login.busy && [PSGameFolder hasBookmark])
        [self beginRead:nil source:@"retry" diagnostics:1];
}
- (void)diagnosticsPickGameFolder  { [self openFolderPicker:0]; }
- (void)diagnosticsPickSteamFolder { [self openFolderPicker:1]; }
- (void)bootProgress:(NSString *)note {
    if (reading) [diagSheet updateFolder:nil progress:note step:++bootStep];
}
- (void)presentSheet:(UIViewController *)vc detents:(NSArray *)detents {
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:vc];
    PSStyleDS2NavigationBar(nav);
    UISheetPresentationController *sheet = nav.sheetPresentationController;
    if (sheet) {
        if (detents) sheet.detents = detents;
        sheet.prefersGrabberVisible = 1;
        sheet.prefersScrollingExpandsWhenScrolledToEdge = 1;
    }
    [self presentViewController:nav animated:1 completion:nil];
}
#ifdef PS_AOT
- (void)reportPendingStop:(PSGameFolder *)attempt {
    // The guest may never get back to PeekMessage. Keep its objects alive,
    // and make the independent UI checkpoint available for copying.
    if (!gameSurface || attempt!=launching || !sceneActive || self.presentedViewController) return;
    char perf[1024] = {0};
    PSAOTPerfReport(perf,sizeof perf);
    NSString *details=[NSString stringWithFormat:
        @"%@\nStop still pending at %u frames\n%s",lastStartupReport ?: @"",attempt->renderer.displayedFrames,perf];
    [[NSUserDefaults standardUserDefaults] setObject:details forKey:PSStartupReportKey];
    PSStartupReport *screen=[PSStartupReport new];
    screen->details=details;
    screen->summary=@"Scholar hasn’t stopped. Copy these details before reopening PeakSouls.";
    [self presentSheet:screen detents:@[[UISheetPresentationControllerDetent largeDetent]]];
}
#endif
- (void)showStartupReport:(NSString *)summary {
    if (!sceneActive || reading || !lastStartupReport.length) return;
    if (self.presentedViewController) {
        [self performSelector:@selector(showStartupReport:) withObject:summary afterDelay:0.25];
        return;
    }
    PSStartupReport *screen=[PSStartupReport new];
    if (!screen) return;
    screen->details=lastStartupReport;
    screen->summary=summary;
    [self presentSheet:screen detents:@[[UISheetPresentationControllerDetent largeDetent]]];
}
- (void)presentLaunchResult {
    if (showRecoveredCrash && sceneActive && !reading && lastStartupReport.length) {
        showRecoveredCrash = 0;
        [self showStartupReport:@"Recovered crash log from the previous session. Copy or share below."];
        return;
    }
    if (!showLaunchResult || !sceneActive || !folder || !folder->attempting) return;
    showLaunchResult=0;
    [self showStartupReport:[folder launchNote]];
}
- (void)folderReady:(PSGameFolder *)result {
    folder=result;
    reading=0;
    if (result==launching && launching) {
#ifdef PS_AOT
        PSAOTLogLine("ui", "folderReady start");
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(reportPendingStop:) object:launching];
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(sampleGameMemory:) object:launching];
        [gamepad stopPolling];
        PSAOTSetKeyboardHandler(NULL);
        g_activeController = nil;
        BOOL canReuse = PSAOTCanReuse() != 0;
        if (canReuse) [self logGameEvent:"after Metal drain"];
        PSAOTLogLine("ui", canReuse ? "audio stop full" : "audio stop output-only");
        if (canReuse) PSAudioOutStop();
        else PSAudioOutStopOutputOnly();
        [login setGameRunning:0];
        PSAOTLogLine("ui", "removeSurface");
        [gameSurface removeFromSuperview];
        gameSurface=nil;
        gameView=nil;
        hudContainer=nil;
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(updateMotionLegend:) object:launching];
        displayMenu=nil;
        displayToggle=nil;
        motionLegend=nil;
        stopGame=nil;
        padToggle=nil;
        aspectToggle=nil;
        gamepad=nil;
        PSAOTLogLine("ui", "rotatePortrait");
        [self applyOrientationMask:UIInterfaceOrientationMaskPortrait];
#endif
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(tickLaunch:) object:launching];
        launching=nil;
        launcher.hidden=0;
#ifdef PS_AOT
        PSAOTLogLine("ui", "launchDetails");
#endif
        lastStartupReport=[result launchDetails:@BUILD_ID];
#ifdef PS_AOT
        if (result->reachedAOT) {
            lastStartupReport=[NSString stringWithFormat:@"%@\nApp sampled peak %@",lastStartupReport,mib(gameMemory.peak)];
            [[NSUserDefaults standardUserDefaults] setObject:lastStartupReport forKey:PSStartupReportKey];
            if (canReuse) {
                PSAOTLogLine("ui", "renderer shutdown");
                [result->renderer shutdown];
                result->renderer=nil;
                PSAOTLogLine("ui", "PSAOTResetSession");
                PSAOTResetSession();
                PSMemorySample afterReset = {0};
                sampleFootprint(&afterReset);
                NSString *memory = [NSString stringWithFormat:@"Footprint after Metal drain %@, after guest reset %@",
                    mib(gameMemory.current), mib(afterReset.current)];
                PSAOTLogLine("ui",memory.UTF8String);
                lastStartupReport=[NSString stringWithFormat:@"%@\n%@",lastStartupReport,memory];
                gameMemory=(PSMemorySample){0};
                gameSamples=0;
            } else if (result->renderer && !compiledSession) {
                compiledSession=result;
            }
        }
#endif
        if (lastStartupReport.length)
            [[NSUserDefaults standardUserDefaults] setObject:lastStartupReport forKey:PSStartupReportKey];
        showLaunchResult=1;
        [self presentLaunchResult];
#ifdef PS_AOT
        PSAOTLogLine("ui", "folderReady done");
        PSAOTLogFlush();
#endif
    }
    [diagSheet updateFolder:folder progress:nil step:0];
    [self steamDidChange];
}
- (void)readFolder:(NSArray *)args {
    @autoreleasepool {
        NSURL *url = args.count > 1 ? args[1] : nil;
        BOOL full = [(NSNumber *)args[0] longLongValue] != 0;
        PSGameFolder *result=[PSGameFolder new];
        [result inspect:url diagnostics:full notify:self];
        [self performSelectorOnMainThread:@selector(folderReady:) withObject:result waitUntilDone:0];
    }
}
- (void)beginRead:(NSURL *)url source:(NSString *)source diagnostics:(BOOL)full {
    if (reading || picking) return;
    reading=1;
    bootStep=0;
    folderSource=source;
    folder=nil;
    [diagSheet updateFolder:nil progress:@"Checking DarkSoulsII.exe…" step:0];
    [self steamDidChange];
    id items[2] = {[NSNumber numberWithBool:full], url};
    [self performSelectorInBackground:@selector(readFolder:)
                           withObject:[NSArray arrayWithObjects:items count:url ? 2 : 1]];
}
- (void)openSettings {
    if (installer || login.busy || reading || picking || self.presentedViewController) return;
    if (!lastStartupReport) lastStartupReport=[[NSUserDefaults standardUserDefaults] stringForKey:PSStartupReportKey];
    PSSettingsSheet *sheet = [PSSettingsSheet new];
    sheet->delegate = self;
    sheet->canPickSteam = PSOfferLaunch(login, folder);
    sheet->canDownload = login.canDownload &&
        (![PSGameFolder usingInstalledFolder:0] || ![PSGameFolder usingInstalledFolder:1]);
    sheet->partialGame = [PSSteamInstall hasPartialGame];
    sheet->hasReport = lastStartupReport.length > 0;
    [self presentSheet:sheet detents:@[
        [UISheetPresentationControllerDetent mediumDetent],
        [UISheetPresentationControllerDetent largeDetent],
    ]];
}
- (void)settingsOpenSteam       { [login show]; }
- (void)settingsOpenReport      { [self showStartupReport:nil]; }
- (void)settingsPickGameFolder  { [self openFolderPicker:0]; }
- (void)settingsPickSteamFolder { [self openFolderPicker:1]; }
- (void)settingsDownload {
    if (!login.canDownload) { [self steamDidChange]; return; }
    [self setupFiles:![PSGameFolder usingInstalledFolder:0]];
}
- (void)settingsDiscardDownload {
    if (installer || self.presentedViewController) return;
    UIAlertController *a=[UIAlertController alertControllerWithTitle:@"Discard partial download?"
        message:@"This frees the space used by unfinished game files. Installed folders and saves stay in place." preferredStyle:1];
    [a addAction:[UIAlertAction actionWithTitle:@"Discard" style:2 handler:^(UIAlertAction *action){
        (void)action;
        if (self->installer) return;
        if (![PSSteamInstall discardPartialGame]) [self installNotice:@"Couldn’t remove the partial download."];
        [self steamDidChange];
    }]];
    [a addAction:[UIAlertAction actionWithTitle:@"Cancel" style:1 handler:nil]];
    [self presentViewController:a animated:1 completion:nil];
}
- (void)settingsDidChangePreferences {
    [launcher updateDisplayChoice];
#ifdef PS_AOT
    if (gamepad) [gamepad refreshVisibility];
    if (gameSurface) {
        [self refreshHudIcons];
        [self applyOrientationMask:PSPrefLandscapeGame() ? UIInterfaceOrientationMaskLandscape
                                                         : UIInterfaceOrientationMaskPortrait];
    }
#endif
    [self layoutPages];
}
- (void)openFolderPicker:(BOOL)client {
    if (installer || reading || picking || !sceneActive) return;
    UTType *type=[UTType typeWithIdentifier:@"public.folder"];
    UIDocumentPickerViewController *picker=type ? [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:@[type] asCopy:0] : nil;
    if (!picker) {
        if (client) { [launcher home:login folder:folder reading:0]; return; }
        PSGameFolder *error=[PSGameFolder new];
        error->message=@"Files unavailable";
        folderSource=@"picker";
        [self folderReady:error];
        return;
    }
    picker.delegate=self;
    picker.modalPresentationStyle=0;
    picking=1;
    pickingClient=client;
    [self presentViewController:picker animated:1 completion:nil];
}
- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray *)urls {
    (void)controller;
    picking=0;
    BOOL client=pickingClient;
    pickingClient=0;
    if (!urls.firstObject) return;
    if (!client) { [self beginRead:urls.firstObject source:@"picker" diagnostics:0]; return; }
    if (![PSGameFolder saveSteamFolder:urls.firstObject])
        [self installNotice:@"Select a local folder that contains steamclient64.dll."];
    [diagSheet updateFolder:folder progress:nil step:0];
    [self steamDidChange];
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller {
    (void)controller;
    picking=0;
    pickingClient=0;
}
- (void)sceneBackgrounded {
    [installer pause];
#ifdef PS_AOT
    [gamepad stopPolling];
    if (gameSurface && launching) {
        [self logGameEvent:"background"];
        [launching->renderer setPaused:1];
        PSAudioOutSetPaused(1);
        [launching->renderer discardReusableBuffers];
        if (launching->renderer) {
            lastStartupReport = [self formatLiveReport:@"Backgrounded" attempt:launching];
            [[NSUserDefaults standardUserDefaults] setObject:lastStartupReport forKey:PSStartupReportKey];
        }
        [self logGameEvent:"background ready"];
    }
#endif
}
- (void)disconnectClient {
    [installer pause];
#ifdef PS_AOT
    [gamepad stopPolling];
    [self logGameEvent:"disconnect"];
#endif
    [launching cancelLaunch];
#ifdef PS_AOT
    PSAOTSetKeyboardHandler(NULL);
    g_activeController = nil;
    if (launching) {
        [launching->renderer suspendOutput];
        PSAudioOutStopOutputOnly();
    } else {
        PSAudioOutStop();
    }
#endif
    [login cancel];
}
- (void)setSceneActive:(BOOL)isActive {
    sceneActive=isActive;
#ifdef PS_AOT
    // App switches during setup must balance too, before a game surface or
    // AudioQueue exists. Otherwise New Game can wait forever at frame zero.
    PSMoviePause(!isActive);
    if (isActive) [gamepad startPolling];
    else [gamepad stopPolling];
    if (gameSurface && launching) {
        [self logGameEvent:isActive ? "resuming" : "pausing"];
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(sampleGameMemory:) object:launching];
        if (isActive) {
            [self syncGameDrawable];
            resumeFrame = launching->renderer.displayedFrames;
            awaitingFrame = 1;
        }
        [launching->renderer setPaused:!isActive];
        PSAudioOutSetPaused(!isActive);
        [self logGameEvent:isActive ? "active" : "inactive"];
        if (isActive)
            [self performSelector:@selector(sampleGameMemory:) withObject:launching afterDelay:0.5];
    }
#endif
    [login active:isActive];
    if (isActive) [self presentLaunchResult];
}
@end

@interface PSDelegate : UIResponder <UIApplicationDelegate> @end
@implementation PSDelegate @end

@interface PSScene : UIResponder <UIWindowSceneDelegate>
@property(strong,nonatomic) UIWindow *window;
@end
@implementation PSScene
- (void)sceneDidBecomeActive:(UIScene *)scene {
    (void)scene;
    [(PSController *)self.window.rootViewController setSceneActive:1];
}
- (void)sceneDidDisconnect:(UIScene *)scene {
    (void)scene;
    [(PSController *)self.window.rootViewController disconnectClient];
}
- (void)sceneDidEnterBackground:(UIScene *)scene {
    (void)scene;
    [(PSController *)self.window.rootViewController sceneBackgrounded];
}
- (void)sceneWillResignActive:(UIScene *)scene {
    (void)scene;
    [(PSController *)self.window.rootViewController setSceneActive:0];
}
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    (void)session; (void)options;
    self.window=[[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController=[PSController new];
    [self.window makeKeyAndVisible];
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        NSSetUncaughtExceptionHandler(psUncaughtException);
#ifdef PS_AOT
        PSAOTInstallFaultHandler();
#endif
        return UIApplicationMain(argc,argv,nil,@"PSDelegate");
    }
}
