#import "Launch.h"
#import "SteamInstall.h"
#import "UITheme.h"
#import "DS2UI.h"
#include "steam_auth.h"

@interface PSVista : UIView @end
@implementation PSVista
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (!ctx || self.bounds.size.width <= 0 || self.bounds.size.height <= 0) return;
    CGContextSaveGState(ctx);
    PSDrawDS2Vista(ctx, self.bounds.size.width, self.bounds.size.height);
    CGContextRestoreGState(ctx);
}
@end

BOOL PSOfferLaunch(PSSteamLogin *login, PSGameFolder *folder) {
    return (!login.busy || login.hasTicket) && [PSGameFolder hasBookmark] &&
           (!folder || (folder->saved && folder->passed));
}

PSHomeStep PSCurrentHomeStep(PSSteamLogin *login, PSGameFolder *folder, BOOL reading) {
    BOOL game = PSOfferLaunch(login, folder), client = [PSGameFolder hasSteamFolder];
    BOOL authorized = game && client ? login.hasTicket : login.canDownload;
    return PSHomeNext(reading, login.busy, game, login.online, authorized, client);
}

@implementation PSLaunchView {
    UILabel *tag, *title, *subtitle, *headline, *detail, *metric;
    PSDS2Panel *panel;
    PSDS2TitleLine *titleLine;
    PSVista *vista;
    PSDS2Button *diagBtn, *optionsBtn, *primaryBtn;
    UIActivityIndicatorView *spinner;
    PSDS2GlyphView *brand, *badge;
    PSDS2ProgressBar *progressBar;
    UIEdgeInsets lastInsets;
    BOOL ready, loading, installing;
    unsigned lastSecond;
}

- (void)build:(id)controller {
    self.backgroundColor = PSInk(PS_COLOR_PAPER);

    vista = [PSVista new];
    vista.backgroundColor = PSInk(PS_COLOR_PAPER);
    vista.contentMode = 3;
    vista.userInteractionEnabled = 0;
    [self addSubview:vista];

    brand = [PSDS2GlyphView glyph:PSDS2IconBonfire color:PS_COLOR_GOLD];
    [self addSubview:brand];
    tag = PSDS2MakeLabel(self, PSFontTitle(12.5), PS_COLOR_QUIET);
    PSSetTrackedText(tag, @"PEAKSOULS", PSFontTitle(12.5), 0xc7c2b4, 2.8);

    titleLine = [PSDS2TitleLine new];
    [self addSubview:titleLine];
    title = PSDS2MakeLabel(self, PSFontTitle(33.0), 0xf6f0e4);
    PSSetTrackedText(title, @"DARK SOULS II", PSFontTitle(33.0), 0xf6f0e4, 2.8);
    subtitle = PSDS2MakeLabel(self, PSFontTitleRegular(12.5), 0xd4ccb8);
    PSSetTrackedText(subtitle, @"SCHOLAR OF THE FIRST SIN", PSFontTitleRegular(12.5), 0xd4ccb8, 2.6);

    diagBtn = [PSDS2Button buttonWithStyle:PSDS2ButtonIcon title:nil icon:PSDS2IconDiagnostics
                                    target:controller action:@selector(openDiagnostics)];
    diagBtn.accessibilityLabel = @"Diagnostics";
    optionsBtn = [PSDS2Button buttonWithStyle:PSDS2ButtonIcon title:nil icon:PSDS2IconGear
                                       target:controller action:@selector(openSettings)];
    optionsBtn.accessibilityLabel = @"Options";
    [self addSubview:diagBtn];
    [self addSubview:optionsBtn];

    panel = [PSDS2Panel panelWithFillAlpha:0.88 headerHeight:44.0];
    [self addSubview:panel];
    headline = PSDS2MakeLabel(panel, PSFontBodyBold(17.5), PS_COLOR_BRIGHT);
    detail = PSDS2MakeLabel(panel, PSFontBody(15.5), 0xcac3b3);
    detail.numberOfLines = 2;
    metric = PSDS2MakeLabel(panel, PSFontTitle(11.0), PS_COLOR_GOLD_HI);
    metric.textAlignment = NSTextAlignmentRight;
    badge = [PSDS2GlyphView glyph:PSDS2IconCheck color:PS_COLOR_GOOD];
    [panel addSubview:badge];

    spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:100];
    spinner.color = PSInk(PS_COLOR_GOLD_HI);
    [panel addSubview:spinner];

    progressBar = [PSDS2ProgressBar new];
    [panel addSubview:progressBar];

    primaryBtn = [PSDS2Button buttonWithStyle:PSDS2ButtonPrimary title:@"PLAY" icon:PSDS2IconNone
                                       target:controller action:@selector(steamLogin:)];
    [panel addSubview:primaryBtn];
}

- (void)arrange:(UIEdgeInsets)safe {
    lastInsets = safe;
    double width = self.bounds.size.width, height = self.bounds.size.height;
    if (width < 260 || height < 200) return;
    PSLaunchLayout a = PSLaunchMeasure(width, height, safe.left, safe.top, safe.right, safe.bottom,
                                       ready, loading);
    double x = a.left, y = a.top, w = a.width;
    vista.frame = self.bounds;

    brand.frame = PSBox(x + 2, y + 10, 22, 24);
    tag.frame = PSBox(x + 30, y, w - 134, 44);
    diagBtn.frame = PSBox(x + w - 94, y + 1, 42, 42);
    optionsBtn.frame = PSBox(x + w - 42, y + 1, 42, 42);

    BOOL centered = !a.sideBySide;
    title.textAlignment = centered ? NSTextAlignmentCenter : 0;
    subtitle.textAlignment = centered ? NSTextAlignmentCenter : 0;
    titleLine.centered = centered;
    double linePad = centered ? 18.0 : 8.0;
    titleLine.frame = PSBox(a.headingX - linePad, a.headingY - 2, a.headingW + linePad * 2.0, 46);
    title.frame = PSBox(a.headingX, a.headingY, a.headingW, 42);
    subtitle.frame = PSBox(a.headingX, a.headingY + 46, a.headingW, 24);

    panel.frame = PSBox(a.panelX, a.panelY, a.panelW, a.panelH);
    double pw = a.panelW, inset = pw < 310 ? 15 : 18;
    double headerH = 44.0;
    double right = ready ? 114 : 84;
    badge.frame = PSBox(inset, 14, 18, 18);
    spinner.frame = PSBox(inset, 13, 20, 20);
    headline.frame = PSBox(inset + 26, 10, pw - inset * 2 - 28 - right, 26);
    metric.frame = PSBox(pw - inset - right, 12, right, 22);

    detail.frame = PSBox(inset, headerH + 10, pw - 2 * inset, 42);
    double barY = loading ? headerH + 22.0 : a.panelH - 86.0;
    progressBar.frame = PSBox(inset, barY, pw - 2 * inset, 10);
    primaryBtn.frame = PSBox(14, a.panelH - 64, pw - 28, 50);
}

- (void)setChromeBusy:(BOOL)busy {
    diagBtn.hidden = optionsBtn.hidden = loading;
    diagBtn.enabled = optionsBtn.enabled = !busy;
    [self arrange:lastInsets];
}

- (void)action:(NSString *)text icon:(PSDS2IconKind)icon primary:(BOOL)primary enabled:(BOOL)enabled {
    PSDS2ButtonStyle st = primary ? PSDS2ButtonPrimary : PSDS2ButtonSecondary;
    unsigned accent = primary ? PS_COLOR_CRIMSON : PS_COLOR_IRON;
    unsigned fg = primary ? 0xf6f0e2 : PS_COLOR_BRIGHT;
    primaryBtn.titleSize = primary ? 16.0 : 15.0;
    [primaryBtn setTitle:text icon:icon style:st accentRGB:accent titleRGB:fg];
    primaryBtn.enabled = enabled;
}

- (void)progressSteps:(unsigned)current count:(unsigned)count spinning:(BOOL)spinning fillRGB:(unsigned)fill {
    badge.hidden = spinning;
    spinner.hidden = !spinning;
    if (spinning) [spinner startAnimating];
    else [spinner stopAnimating];
    progressBar.hidden = count == 0;
    progressBar.fillRGB = fill;
    if (count > 0) [progressBar setSteps:count completed:current];
}

- (void)updateDisplayChoice {
    if (!ready || loading) return;
    PSRenderSize native = PSSelectedNativeSize(self);
    unsigned viewport = native.mode;
    NSString *aspect = viewport == PS_WIDE ? @"WIDE" : viewport == PS_FILL ? @"FILL" : @"16:9";
    unsigned preset = PSPrefRenderScale();
    unsigned percent = PSRenderPercent(native, PSPrefCustomPercent());
    NSString *scale[] = {@"720P", @"50%", @"2/3", @"75%", @"NATIVE",
                         [NSString stringWithFormat:@"%u%%", percent]};
    PSRenderSize render = PSChooseRenderSize(native, preset, percent);
    BOOL mfx = PSPrefTemporalUpscale() && (native.width > render.width || native.height > render.height);
    NSString *text = [NSString stringWithFormat:@"%@ · %@%@", aspect, scale[preset], mfx ? @" · MFX" : @""];
    PSSetTrackedText(metric, text, PSFontTitle(10.5), PS_COLOR_GOLD_HI, 1.3);
}

- (void)home:(PSSteamLogin *)login folder:(PSGameFolder *)folder reading:(BOOL)reading {
    PSHomeStep next = PSCurrentHomeStep(login, folder, reading);
    ready = next == PSHomePlay;
    installing = loading = 0;
    [self setChromeBusy:reading || login.busy];
    BOOL issue = folder && (!folder->saved || !folder->passed);
    BOOL checking = next == PSHomeOwnership && login.checkingOwnership;
    unsigned step = 1;
    PSDS2IconKind icon = PSDS2IconFolder;
    unsigned badgeColor = PS_COLOR_IRON_HI;
    NSString *cta = nil;
    BOOL primaryCTA = 1;
    detail.hidden = ready;

    switch (next) {
    case PSHomeReading:
        step = 3;
        headline.text = @"Checking Game Files";
        detail.text = @"Verifying Scholar of the First Sin and its archive data.";
        cta = @"CHECKING…";
        primaryCTA = 0;
        break;
    case PSHomeSigningIn:
        headline.text = [login connectionLabel];
        detail.text = @"Connecting to Steam and verifying ownership of Scholar.";
        cta = @"CANCEL SIGN-IN";
        icon = PSDS2IconCancel;
        primaryCTA = 0;
        break;
    case PSHomeGameFolder: {
        step = 3;
        BOOL partial = [PSSteamInstall hasPartialGame];
        headline.text = issue ? @"Check Game Files" : partial ? @"Download Paused" : @"Install Scholar";
        badgeColor = issue ? PS_COLOR_BAD : PS_COLOR_GOLD;
        detail.text = issue ? @"Check your Game folder in Files or install a fresh copy from Steam." :
            partial ? @"Resume over Wi-Fi. PeakSouls will verify the files already saved." :
            @"Download from Steam over Wi-Fi or choose your Game folder in Files.";
        icon = issue ? PSDS2IconWarning : PSDS2IconDownload;
        cta = partial ? @"RESUME DOWNLOAD" : @"SET UP GAME";
        break;
    }
    case PSHomeSignIn:
        headline.text = @"Steam Account";
        badgeColor = PS_COLOR_GOLD;
        detail.text = login.saved ? @"Reconnect with your saved Steam account to enter Drangleic." :
                                    @"Sign in with the Steam account that owns Scholar of the First Sin.";
        cta = login.saved ? @"CONNECT STEAM" : @"SIGN IN TO STEAM";
        icon = PSDS2IconSteam;
        break;
    case PSHomeOwnership:
        step = 2;
        headline.text = @"Game Ownership";
        badgeColor = PS_COLOR_GOLD;
        icon = PSDS2IconKey;
        if (checking) {
            detail.text = @"Checking your Steam library for Scholar of the First Sin.";
            cta = @"CHECKING…";
            primaryCTA = 0;
            break;
        }
        detail.text = login.library == PS_LIBRARY_ABSENT ? @"This account doesn’t own Scholar. Choose another Steam account." :
                      login.library == PS_LIBRARY_SHARED ? @"This is a shared copy. Sign in with the account that owns Scholar." :
                      login.inLibrary ? @"Request the ownership ticket for Scholar from Steam." :
                                        @"Open Steam Account to check your library and sign-in status.";
        cta = login.inLibrary ? @"REQUEST TICKET" : @"STEAM ACCOUNT";
        break;
    case PSHomeSteamFolder:
        step = 3;
        headline.text = @"Steam Files";
        badgeColor = PS_COLOR_GOLD;
        detail.text = @"Download steamclient64.dll from Valve or choose a folder in Files.";
        cta = @"SET UP STEAM FILES";
        icon = PSDS2IconDownload;
        break;
    case PSHomePlay:
        headline.text = login.canDownload ? @"Steam Connected" : @"Steam Verified";
        detail.text = nil;
        icon = PSDS2IconPlay;
        badgeColor = PS_COLOR_GOOD;
        cta = @"PLAY";
        [self updateDisplayChoice];
        break;
    }

    if (!ready) {
        NSString *stepText = [NSString stringWithFormat:@"STEP %u / 3", step];
        PSSetTrackedText(metric, stepText, PSFontTitle(10.5), PS_COLOR_GOLD_HI, 1.3);
    }
    badge.kind = ready ? PSDS2IconCheck : icon;
    badge.colorRGB = badgeColor;
    [self progressSteps:step count:ready ? 0 : 3 spinning:reading || (!ready && login.busy) || checking
                fillRGB:issue ? PS_COLOR_BAD : PS_COLOR_CRIMSON];
    [self action:cta icon:ready ? PSDS2IconPlay : PSDS2IconNone primary:primaryCTA
         enabled:!reading && !checking];
}

- (void)installProgress:(NSString *)status detail:(NSString *)description fraction:(double)fraction {
    if (!installing) {
        installing = 1;
        ready = loading = 0;
        [self setChromeBusy:1];
        detail.hidden = 0;
        badge.hidden = 1;
        spinner.hidden = 0;
        [spinner startAnimating];
        progressBar.hidden = 0;
        progressBar.fillRGB = PS_COLOR_GOOD;
        [self action:@"PAUSE DOWNLOAD" icon:PSDS2IconPause primary:0 enabled:1];
    } else {
        [self arrange:lastInsets];
    }
    headline.text = status;
    detail.text = description;
    [progressBar setFraction:fraction];
    NSString *pct = fraction < 0 ? @"" : [NSString stringWithFormat:@"%u%%", (unsigned)(100.0 * fraction)];
    PSSetTrackedText(metric, pct, PSFontTitle(11.5), PS_COLOR_GOLD_HI, 1.4);
}

- (void)launchStage:(PSLaunchPhase)phase {
    if (!loading) {
        loading = 1;
        ready = 0;
        lastSecond = ~0u;
        [self setChromeBusy:1];
        detail.hidden = 1;
        [self elapsed:0];
    }
    BOOL stopping = phase == PSLaunchStopping;
    switch (phase) {
    case PSLaunchFiles:      headline.text = @"Opening Game Files"; break;
    case PSLaunchVerify:     headline.text = @"Verifying Ownership"; break;
    case PSLaunchGraphics:   headline.text = @"Preparing Graphics"; break;
    case PSLaunchFirstFrame: headline.text = @"Entering Drangleic"; break;
    case PSLaunchStopping:   headline.text = @"Returning to Launcher"; break;
    }
    [self progressSteps:phase + 1 count:stopping ? 0 : 4 spinning:1 fillRGB:PS_COLOR_CRIMSON];
    [self action:stopping ? @"STOPPING…" : @"CANCEL" icon:PSDS2IconNone primary:0 enabled:!stopping];
}

- (void)elapsed:(unsigned)seconds {
    if (!loading || seconds == lastSecond) return;
    lastSecond = seconds;
    NSString *t = [NSString stringWithFormat:@"%u:%02u", seconds / 60, seconds % 60];
    PSSetTrackedText(metric, t, PSFontTitle(11.5), PS_COLOR_GOLD_HI, 1.4);
}

- (void)endLoading {
    [spinner stopAnimating];
    loading = 0;
    self.hidden = 1;
}
@end
