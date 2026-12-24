#import "Launch.h"
#import "SteamInstall.h"
#import "UITheme.h"
#import "DS2UI.h"
#import "LaunchLandscape.h"
#include "steam_auth.h"

enum {
    background = PS_COLOR_PAPER,
    bright     = PS_COLOR_BRIGHT,
    quiet      = PS_COLOR_QUIET,
    iron       = PS_COLOR_IRON,
    ironHi     = PS_COLOR_IRON_HI,
    gold       = PS_COLOR_GOLD,
    goldHi     = PS_COLOR_GOLD_HI,
    crimson    = PS_COLOR_CRIMSON,
    good       = PS_COLOR_GOOD,
    bad        = PS_COLOR_BAD,
};

#define ink PSInk
#define rect PSBox

@interface PSVista : UIView @end
@implementation PSVista
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (!ctx || self.bounds.size.width <= 0 || self.bounds.size.height <= 0) return;
    CGContextSaveGState(ctx);
    drawVista(ctx, self.bounds.size.width, self.bounds.size.height);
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

static UILabel *dsLabel(UIView *parent, UIFont *font, unsigned color) {
    UILabel *v = [UILabel new];
    v.font = font;
    v.textColor = ink(color);
    v.adjustsFontSizeToFitWidth = 1;
    v.minimumScaleFactor = 0.72;
    PSApplyTextShadow(v, 0.92);
    [parent addSubview:v];
    return v;
}

enum { rows = 6 };
@implementation PSLaunchView {
    UILabel *tag, *title, *subtitle, *note, *keys[rows], *values[rows];
    UILabel *diagHeaderTitle;
    PSDS2GlyphView *diagHeaderIcon;
    PSDS2Panel *panel, *statusCard;
    PSDS2TitleLine *titleLine;
    PSDS2Rule *diagRule, *rowRules[rows];
    PSVista *vista;
    PSDS2Button *mode, *account, *choose, *forget, *copy, *run, *steam;
    UIActivityIndicatorView *spinner;
    PSDS2GlyphView *brand, *badge;
    UILabel *headline, *detail, *metric;
    PSDS2ProgressBar *progressBar;
    UIEdgeInsets lastInsets;
    BOOL home, ready, loading, installing;
    unsigned lastSecond;
    NSString *revision;
}

- (void)build:(id)controller revision:(NSString *)build {
    revision = build;
    self.backgroundColor = ink(background);

    vista = [PSVista new];
    vista.backgroundColor = ink(background);
    vista.contentMode = 3;
    vista.userInteractionEnabled = 0;
    [self addSubview:vista];

    brand = [PSDS2GlyphView glyph:PSDS2IconBonfire color:gold];
    [self addSubview:brand];
    tag = dsLabel(self, PSFontTitle(12.5), quiet);

    // SotFS horizontal silver hairline + ember halo sitting behind "DARK SOULS II"
    titleLine = [PSDS2TitleLine new];
    [self addSubview:titleLine];
    title = dsLabel(self, PSFontTitle(34.0), bright);
    subtitle = dsLabel(self, PSFontTitleRegular(13.0), 0xd2cbb8);
    diagRule = [PSDS2Rule ruleWithColor:ironHi alpha:0.55 diamond:0];
    [self addSubview:diagRule];

    note = dsLabel(self, PSFontBody(14.5), quiet);
    note.numberOfLines = 3;

    // Octagonal DS2 iron medallions in the top right (Diagnostics & Options)
    mode = [PSDS2Button buttonWithStyle:PSDS2ButtonIcon title:nil icon:PSDS2IconDiagnostics
                                 target:controller action:@selector(toggleDiagnostics)];
    choose = [PSDS2Button buttonWithStyle:PSDS2ButtonIcon title:nil icon:PSDS2IconGear
                                   target:controller action:@selector(pickFolder)];
    [self addSubview:mode];
    [self addSubview:choose];

    // Main DS2 menu plate with signature steel-blue top header strip
    panel = [PSDS2Panel panelWithFillAlpha:0.88 headerHeight:44.0];
    [self addSubview:panel];
    headline = dsLabel(panel, PSFontBodyBold(17.5), bright);
    detail = dsLabel(panel, PSFontBody(15.5), 0xcac3b3);
    detail.numberOfLines = 2;
    metric = dsLabel(panel, PSFontTitle(11.0), goldHi);
    metric.textAlignment = NSTextAlignmentRight;
    badge = [PSDS2GlyphView glyph:PSDS2IconCheck color:good];
    [panel addSubview:badge];
    spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:100];
    spinner.color = ink(goldHi);
    [panel addSubview:spinner];
    progressBar = [PSDS2ProgressBar new];
    [panel addSubview:progressBar];
    account = [PSDS2Button buttonWithStyle:PSDS2ButtonPrimary title:nil icon:PSDS2IconNone
                                    target:controller action:@selector(steamLogin:)];
    [panel addSubview:account];

    // Diagnostics DS2 "Player Status" plate with steel-blue header bar
    statusCard = [PSDS2Panel panelWithFillAlpha:0.92 headerHeight:38.0];
    [self addSubview:statusCard];
    diagHeaderIcon = [PSDS2GlyphView glyph:PSDS2IconDiagnostics color:ironHi];
    [statusCard addSubview:diagHeaderIcon];
    diagHeaderTitle = dsLabel(statusCard, PSFontBodyBold(16.5), bright);
    diagHeaderTitle.text = @"System Status";
    for (unsigned i = 0; i < rows; ++i) {
        rowRules[i] = [PSDS2Rule ruleWithColor:iron alpha:0.32 diamond:0];
        [statusCard addSubview:rowRules[i]];
        keys[i] = dsLabel(statusCard, PSFontBodyMedium(16.0), bright);
        values[i] = dsLabel(statusCard, PSFontBodyBold(15.5), quiet);
        values[i].textAlignment = NSTextAlignmentRight;
    }

    steam = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Steam" icon:PSDS2IconSteam
                                  target:controller action:@selector(pickClient)];
    forget = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Forget" icon:PSDS2IconNone
                                   target:controller action:@selector(forgetFolder)];
    copy = [PSDS2Button buttonWithStyle:PSDS2ButtonSecondary title:@"Copy" icon:PSDS2IconCopy
                                 target:controller action:@selector(copyBoot)];
    run = [PSDS2Button buttonWithStyle:PSDS2ButtonPrimary title:@"RUN CHECKS" icon:PSDS2IconRefresh
                                target:controller action:@selector(recheckFolder)];
    [self addSubview:steam];
    [self addSubview:forget];
    [self addSubview:copy];
    [self addSubview:run];
}

- (void)arrange:(UIEdgeInsets)safe {
    lastInsets = safe;
    double width = self.bounds.size.width, height = self.bounds.size.height;
    if (width < 260 || height < 200) return;
    PSLaunchLayout a = PSLaunchMeasure(width, height, safe.left, safe.top, safe.right, safe.bottom,
                                       ready, loading);
    double x = a.left, y = a.top, w = a.width, bottom = a.bottom;
    vista.frame = self.bounds;

    if (home) {
        brand.frame = rect(x + 2, y + 10, 22, 24);
        tag.frame = rect(x + 30, y, w - 134, 44);
        mode.frame = rect(x + w - 94, y + 1, 42, 42);
        choose.frame = rect(x + w - 42, y + 1, 42, 42);

        BOOL centered = !a.sideBySide;
        title.textAlignment = centered ? NSTextAlignmentCenter : 0;
        subtitle.textAlignment = centered ? NSTextAlignmentCenter : 0;
        titleLine.centered = centered;
        double linePad = centered ? 18.0 : 8.0;
        titleLine.frame = rect(a.headingX - linePad, a.headingY - 2, a.headingW + linePad * 2.0, 46);
        title.frame = rect(a.headingX, a.headingY, a.headingW, 42);
        subtitle.frame = rect(a.headingX, a.headingY + 46, a.headingW, 24);

        panel.frame = rect(a.panelX, a.panelY, a.panelW, a.panelH);
        double pw = a.panelW, inset = pw < 310 ? 15 : 18;
        double headerH = 44.0;
        double right = ready ? 114 : 84;
        badge.frame = rect(inset, 14, 18, 18);
        spinner.frame = rect(inset, 13, 20, 20);
        headline.frame = rect(inset + 26, 10, pw - inset * 2 - 28 - right, 26);
        metric.frame = rect(pw - inset - right, 12, right, 22);

        detail.frame = rect(inset, headerH + 10, pw - 2 * inset, 42);
        double barY = loading ? headerH + 22.0 : a.panelH - 86.0;
        progressBar.frame = rect(inset, barY, pw - 2 * inset, 10);
        account.frame = rect(14, a.panelH - 64, pw - 28, 50);
        return;
    }

    // Diagnostics: DS2 "Player Status" sheet layout.
    tag.frame = rect(x, y, w - 108, 44);
    mode.frame = rect(x + w - 98, y + 2, 98, 40);
    double top = y + 52, col = a.sideBySide ? (w - 16) * 0.5 : w;
    double action = height < 700 ? 44 : 48;
    double end = bottom - 2 * action - 10;
    double cy = a.sideBySide ? top : top + 72;
    double ch = a.sideBySide ? bottom - top : end - 62 - cy;
    if (ch < 140) ch = 140;
    if (a.sideBySide) {
        statusCard.frame = rect(x, cy, col, ch);
        x += col + 16;
        w = col;
    } else {
        statusCard.frame = rect(x, cy, w, ch);
    }
    title.textAlignment = 0;
    subtitle.textAlignment = 0;
    title.frame = rect(x, top, w, 34);
    diagRule.frame = rect(x, top + 36, w, 4);
    subtitle.frame = rect(x, top + 42, w, 22);
    note.frame = rect(x + 2, end - 54, w - 4, 48);

    double hdr = 38.0;
    diagHeaderIcon.frame = rect(14, 11, 18, 18);
    diagHeaderTitle.frame = rect(38, 8, col - 52, 24);
    double rowH = (ch - hdr - 10.0) / rows;
    for (unsigned i = 0; i < rows; ++i) {
        double dy = hdr + 4.0 + rowH * i;
        rowRules[i].hidden = i == 0;
        rowRules[i].frame = rect(14, dy, col - 28, 2);
        keys[i].frame = rect(16, dy, col * 0.52 - 16, rowH);
        values[i].frame = rect(col * 0.52, dy, col * 0.48 - 16, rowH);
    }
    double gap = 8, third = (w - 2 * gap) / 3;
    choose.frame = rect(x, end, third, action);
    steam.frame = rect(x + third + gap, end, third, action);
    forget.frame = rect(x + 2 * (third + gap), end, third, action);
    run.frame = rect(x, bottom - action, (w - 10) / 2, action);
    copy.frame = rect(x + (w + 10) / 2, bottom - action, (w - 10) / 2, action);
}

- (void)page:(BOOL)main busy:(BOOL)busy {
    home = main;
    brand.hidden = titleLine.hidden = panel.hidden = !main;
    statusCard.hidden = diagRule.hidden = note.hidden = run.hidden = copy.hidden = main;
    mode.hidden = main && loading;
    mode.enabled = !busy;
    choose.enabled = !busy;
    mode.accessibilityLabel = main ? @"Diagnostics" : @"Home";
    choose.accessibilityLabel = main ? @"Options" : @"Game folder";

    if (main) {
        PSSetTrackedText(tag, @"PEAKSOULS", PSFontTitle(12.5), 0xc7c2b4, 2.8);
        PSSetTrackedText(title, @"DARK SOULS II", PSFontTitle(33.0), 0xf6f0e4, 2.8);
        PSSetTrackedText(subtitle, @"SCHOLAR OF THE FIRST SIN", PSFontTitleRegular(12.5), 0xd4ccb8, 2.6);
        [mode setTitle:nil icon:PSDS2IconDiagnostics style:PSDS2ButtonIcon
             accentRGB:iron titleRGB:bright];
        [choose setTitle:nil icon:PSDS2IconGear style:PSDS2ButtonIcon
               accentRGB:iron titleRGB:bright];
        choose.hidden = loading;
        steam.hidden = forget.hidden = 1;
    } else {
        [mode setTitle:@"Home" icon:PSDS2IconBack style:PSDS2ButtonSecondary
             accentRGB:iron titleRGB:bright];
        mode.titleSize = 14.5;
    }
    [self arrange:lastInsets];
}

- (void)action:(NSString *)text icon:(PSDS2IconKind)icon primary:(BOOL)primary enabled:(BOOL)enabled {
    PSDS2ButtonStyle st = primary ? PSDS2ButtonPrimary : PSDS2ButtonSecondary;
    unsigned accent = primary ? crimson : iron;
    unsigned fg = primary ? 0xf6f0e2 : bright;
    account.titleSize = primary ? 16.0 : 15.0;
    [account setTitle:text icon:icon style:st accentRGB:accent titleRGB:fg];
    account.enabled = enabled;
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
    if (!home || !ready || loading) return;
    NSString *scale[] = {@"720P", @"50%", @"2/3", @"75%", @"NATIVE"};
    unsigned viewport = PSPrefLandscapeGame() ? PSPrefViewport() : PS_FIT;
    NSString *aspect = viewport == PS_WIDE ? @"WIDE" : viewport == PS_FILL ? @"FILL" : @"16:9";
    NSString *text = [NSString stringWithFormat:@"%@ · %@", aspect, scale[PSPrefRenderScale()]];
    PSSetTrackedText(metric, text, PSFontTitle(10.5), goldHi, 1.3);
}

- (void)home:(PSSteamLogin *)login folder:(PSGameFolder *)folder reading:(BOOL)reading {
    PSHomeStep next = PSCurrentHomeStep(login, folder, reading);
    ready = next == PSHomePlay;
    installing = loading = 0;
    [self page:1 busy:reading || login.busy];
    BOOL issue = folder && (!folder->saved || !folder->passed);
    BOOL checking = next == PSHomeOwnership && login.checkingOwnership;
    unsigned step = 1;
    PSDS2IconKind icon = PSDS2IconFolder;
    unsigned badgeColor = ironHi;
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
        badgeColor = issue ? bad : gold;
        detail.text = issue ? @"Check your Game folder in Files or install a fresh copy from Steam." :
            partial ? @"Resume over Wi-Fi. PeakSouls will verify the files already saved." :
            @"Download from Steam over Wi-Fi or choose your Game folder in Files.";
        icon = issue ? PSDS2IconWarning : PSDS2IconDownload;
        cta = partial ? @"RESUME DOWNLOAD" : @"SET UP GAME";
        break;
    }
    case PSHomeSignIn:
        headline.text = @"Steam Account";
        badgeColor = gold;
        detail.text = login.saved ? @"Reconnect with your saved Steam account to enter Drangleic." :
                                    @"Sign in with the Steam account that owns Scholar of the First Sin.";
        cta = login.saved ? @"CONNECT STEAM" : @"SIGN IN TO STEAM";
        icon = PSDS2IconSteam;
        break;
    case PSHomeOwnership:
        step = 2;
        headline.text = @"Game Ownership";
        badgeColor = gold;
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
        badgeColor = gold;
        detail.text = @"Download steamclient64.dll from Valve or choose a folder in Files.";
        cta = @"SET UP STEAM FILES";
        icon = PSDS2IconDownload;
        break;
    case PSHomePlay:
        headline.text = login.canDownload ? @"Steam Connected" : @"Steam Verified";
        detail.text = nil;
        icon = PSDS2IconPlay;
        badgeColor = good;
        cta = @"PLAY";
        [self updateDisplayChoice];
        break;
    }

    if (!ready) {
        NSString *stepText = [NSString stringWithFormat:@"STEP %u / 3", step];
        PSSetTrackedText(metric, stepText, PSFontTitle(10.5), goldHi, 1.3);
    }
    badge.kind = ready ? PSDS2IconCheck : icon;
    badge.colorRGB = badgeColor;
    [self progressSteps:step count:ready ? 0 : 3 spinning:reading || (!ready && login.busy) || checking
                fillRGB:issue ? bad : crimson];
    [self action:cta icon:ready ? PSDS2IconPlay : PSDS2IconNone primary:primaryCTA
         enabled:!reading && !checking];
}

- (void)installProgress:(NSString *)status detail:(NSString *)description fraction:(double)fraction {
    if (!installing) {
        installing = 1;
        ready = loading = 0;
        [self page:1 busy:1];
        detail.hidden = 0;
        badge.hidden = 1;
        spinner.hidden = 0;
        [spinner startAnimating];
        progressBar.hidden = 0;
        progressBar.fillRGB = good; // DS2 stamina-bar moss green for active download
        [self action:@"PAUSE DOWNLOAD" icon:PSDS2IconPause primary:0 enabled:1];
    } else {
        [self arrange:lastInsets];
    }
    headline.text = status;
    detail.text = description;
    [progressBar setFraction:fraction];
    NSString *pct = fraction < 0 ? @"" : [NSString stringWithFormat:@"%u%%", (unsigned)(100.0 * fraction)];
    PSSetTrackedText(metric, pct, PSFontTitle(11.5), goldHi, 1.4);
}

- (void)launchStage:(PSLaunchPhase)phase {
    if (!loading) {
        loading = 1;
        ready = 0;
        lastSecond = ~0u;
        [self page:1 busy:1];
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
    [self progressSteps:phase + 1 count:stopping ? 0 : 4 spinning:1 fillRGB:crimson];
    [self action:stopping ? @"STOPPING…" : @"CANCEL" icon:PSDS2IconNone primary:0 enabled:!stopping];
}

- (void)elapsed:(unsigned)seconds {
    if (!loading || seconds == lastSecond) return;
    lastSecond = seconds;
    NSString *t = [NSString stringWithFormat:@"%u:%02u", seconds / 60, seconds % 60];
    PSSetTrackedText(metric, t, PSFontTitle(11.5), goldHi, 1.4);
}

- (void)endLoading {
    [spinner stopAnimating];
    loading = 0;
    self.hidden = 1;
}

- (void)copied:(BOOL)success {
    [copy setTitle:success ? @"Copied" : @"Retry"
              icon:success ? PSDS2IconCheck : PSDS2IconCopy
             style:PSDS2ButtonSecondary
         accentRGB:success ? good : iron
          titleRGB:success ? good : bright];
}

- (void)display:(PSGameFolder *)folder progress:(NSString *)progress step:(unsigned)step {
    loading = 0;
    ready = 0;
    [spinner stopAnimating];
    BOOL busy = progress != nil, saved = [PSGameFolder hasBookmark], linked = [PSGameFolder hasSteamFolder];
    [self page:0 busy:busy];

    PSSetTrackedText(tag, @"PEAKSOULS  ·  TEST " PS_DEVICE_TEST, PSFontTitle(11.0), gold, 2.0);
    PSSetTrackedText(title, @"DIAGNOSTICS", PSFontTitle(26.0), bright, 2.4);
    NSString *sub = busy ? [NSString stringWithFormat:@"%u / 7  ·  %@", step + 1, progress]
                         : [NSString stringWithFormat:@"Offline Checks  ·  Build %@", revision];
    PSSetTrackedText(subtitle, sub, PSFontBody(14.5), quiet, 0.3);

    NSString *labels[] = {@"Game Folder", @"x64 Entry", @"FMOD + DLLs",
                          @"Steam Presence", @"Game Archive", @"Guard Fixtures"};
    for (unsigned i = 0; i < rows; ++i) {
        keys[i].text = labels[i];
        values[i].text = @"—";
        values[i].textColor = ink(quiet);
    }
    if (folder) {
        BOOL ok[rows] = {
            folder->saved, folder->entryOK, folder->groupOK,
            folder->presenceOK, folder->passed, folder->guardChecks == PS_GUARD_TESTS,
        };
        values[0].text = folder->saved ? @"Linked" : @"Check folder";
        values[1].text = folder->entryOK ? @"Exit 53" : @"Check report";
        values[2].text = folder->groupOK ? @"Passed" : @"Check report";
        values[3].text = folder->presenceOK ? @"Passed" : @"Check report";
        values[4].text = folder->passed ? @"3 / 3" : @"Check report";
        values[5].text = [NSString stringWithFormat:@"%u / %u", folder->guardChecks, PS_GUARD_TESTS];
        for (unsigned i = 0; i < rows; ++i)
            values[i].textColor = ink(ok[i] ? good : bad);
    }

    note.text = busy ? @"Running local checks. Your Steam account is separate." :
        folder && (!folder->passed || !folder->entryOK || !folder->groupOK || !folder->presenceOK) ?
        @"A check stopped. Copy the report for the failing step." :
        @"The isolated game expects exit 53. These checks do not use your live Steam account.";

    run.titleSize = 14.0;
    [run setTitle:busy ? @"CHECKING…" : saved ? @"RUN AGAIN" : @"CHOOSE GAME"
             icon:PSDS2IconRefresh style:PSDS2ButtonPrimary accentRGB:crimson titleRGB:0xf6f0e2];
    copy.titleSize = 15.0;
    [copy setTitle:@"Copy" icon:PSDS2IconCopy style:PSDS2ButtonSecondary accentRGB:iron titleRGB:bright];
    choose.titleSize = 14.5;
    [choose setTitle:@"Game" icon:PSDS2IconNone style:PSDS2ButtonSecondary accentRGB:iron titleRGB:bright];
    steam.titleSize = 14.5;
    [steam setTitle:linked ? @"Steam" : @"Steam Dir" icon:PSDS2IconNone style:PSDS2ButtonSecondary
          accentRGB:gold titleRGB:goldHi];
    forget.titleSize = 14.5;
    [forget setTitle:@"Forget" icon:PSDS2IconNone style:PSDS2ButtonSecondary accentRGB:bad titleRGB:bad];

    choose.hidden = steam.hidden = forget.hidden = !saved;
    copy.enabled = run.enabled = forget.enabled = !busy;
    steam.enabled = !busy;
}
@end
