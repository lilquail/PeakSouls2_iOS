#import "Launch.h"
#import "UITheme.h"
#import "LaunchLandscape.h"
#include "steam_auth.h"

enum { background=PS_COLOR_PAPER, bright=PS_COLOR_BRIGHT, quiet=0xb6c1ce,
       gold=PS_COLOR_GOLD, mint=PS_COLOR_GOOD, coral=PS_COLOR_BAD, slate=0x242c35 };

#define ink PSInk
#define rect PSBox

@interface PSVista : UIView @end
@implementation PSVista
- (void)drawRect:(CGRect)area {
    (void)area;
    CGContextRef ctx=UIGraphicsGetCurrentContext();
    if (!ctx || self.bounds.size.width<=0 || self.bounds.size.height<=0) return;
    CGContextSaveGState(ctx);
    drawVista(ctx,self.bounds.size.width,self.bounds.size.height);
    CGContextRestoreGState(ctx);
}
@end

BOOL PSOfferLaunch(PSSteamLogin *login,PSGameFolder *folder) {
    return !login.busy && [PSGameFolder hasBookmark] &&
           (!folder || (folder->saved && folder->passed));
}

PSHomeStep PSCurrentHomeStep(PSSteamLogin *login,PSGameFolder *folder,BOOL reading) {
    return PSHomeNext(reading,login.busy,PSOfferLaunch(login,folder),
                      login.online,login.hasTicket,[PSGameFolder hasSteamFolder]);
}

static UILabel *label(UIView *parent,double size,double weight,unsigned color) {
    UILabel *v=[UILabel new];
    v.font=[UIFont systemFontOfSize:size weight:weight];
    v.textColor=ink(color);
    v.adjustsFontSizeToFitWidth=1;
    v.minimumScaleFactor=.74;
    [parent addSubview:v];
    return v;
}

static UIImageView *symbol(UIView *parent,NSString *name,unsigned color) {
    UIImageView *v=[[UIImageView alloc] initWithImage:[UIImage systemImageNamed:name]];
    v.contentMode=UIViewContentModeScaleAspectFit;
    v.tintColor=ink(color);
    [parent addSubview:v];
    return v;
}

enum { rows=6 };
@implementation PSLaunchView {
    UILabel *tag,*title,*subtitle,*note,*keys[rows],*values[rows];
    UIView *statusCard,*rules[rows];
    PSVista *vista;
    UIButton *mode,*account,*choose,*forget,*copy,*run,*steam;
    UIVisualEffectView *panel;
    UIActivityIndicatorView *spinner;
    UIImageView *brand,*badge;
    UILabel *headline,*detail,*metric;
    UIView *segments[4];
    UIEdgeInsets lastInsets;
    BOOL home,ready,loading;
    unsigned lastSecond;
    NSString *revision;
}

- (void)setButton:(UIButton *)btn title:(NSString *)text symbol:(NSString *)sym
        prominent:(BOOL)prominent bg:(UIColor *)bg fg:(UIColor *)fg {
    btn.configuration=PSGlassButtonConfig(text,sym,prominent,0,bg,fg);
}

- (void)build:(id)controller revision:(NSString *)build {
    revision=build;
    self.backgroundColor=ink(background);
    vista=[PSVista new];
    vista.backgroundColor=ink(background);
    vista.contentMode=3; // redraw at the new aspect after rotation
    vista.userInteractionEnabled=0;
    [self addSubview:vista];
    brand=symbol(self,@"mountain.2.fill",gold);
    tag=label(self,19,.58,bright);
    title=label(self,41,.70,bright);
    subtitle=label(self,20,.26,0xe3e6ee);
    note=label(self,13,.2,quiet);
    note.numberOfLines=3;

    UIColor *pillBg=PSHasLiquidGlass() ? nil : ink(slate);
    mode=PSMakeGlassButton(nil,@"stethoscope",0,0,pillBg,ink(bright),
                           controller,@selector(toggleDiagnostics));
    choose=PSMakeGlassButton(nil,@"gearshape",0,0,pillBg,ink(bright),
                             controller,@selector(pickFolder));
    [self addSubview:mode];
    [self addSubview:choose];

    panel=PSMakeGlassView(PSGlassStyleRegular,0,PSInkAlpha(0x102039,.20));
    PSSetRoundedCorners(panel,32);
    [self addSubview:panel];
    UIView *content=panel.contentView;
    headline=label(content,17,.45,bright);
    detail=label(content,15,.10,0xd4dce6);
    detail.numberOfLines=2;
    metric=label(content,13,.28,quiet);
    metric.textAlignment=NSTextAlignmentRight;
    badge=symbol(content,@"checkmark.circle.fill",mint);
    spinner=[[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:100]; // medium
    spinner.color=ink(gold);
    [content addSubview:spinner];
    for (unsigned i=0;i<4;i++) {
        segments[i]=[UIView new];
        PSSetCapsuleCorners(segments[i],2);
        [content addSubview:segments[i]];
    }
    // A solid primary action inside one glass surface, without stacked blur.
    account=[UIButton buttonWithType:UIButtonTypeSystem];
    [account addTarget:controller action:@selector(steamLogin:) forControlEvents:UIControlEventTouchUpInside];
    [content addSubview:account];

    statusCard=[UIView new];
    statusCard.backgroundColor=ink(PS_COLOR_CARD);
    PSSetRoundedCorners(statusCard,18);
    [self addSubview:statusCard];
    for (unsigned i=0;i<rows;i++) {
        rules[i]=[UIView new];
        rules[i].backgroundColor=PSInkAlpha(bright,.08);
        [statusCard addSubview:rules[i]];
        keys[i]=label(statusCard,15,.28,bright);
        values[i]=label(statusCard,14,.28,quiet);
        values[i].textAlignment=NSTextAlignmentRight;
    }
    steam=PSMakeGlassButton(@"Steam",@"shippingbox",0,0,pillBg,ink(gold),controller,@selector(pickClient));
    forget=PSMakeGlassButton(@"Forget",nil,0,0,pillBg,ink(quiet),controller,@selector(forgetFolder));
    copy=PSMakeGlassButton(@"Copy",@"doc.on.doc",0,0,pillBg,ink(bright),controller,@selector(copyBoot));
    run=PSMakeGlassButton(@"Run checks",@"arrow.clockwise",1,0,ink(gold),ink(background),controller,@selector(recheckFolder));
    [self addSubview:steam];
    [self addSubview:forget];
    [self addSubview:copy];
    [self addSubview:run];
}

- (void)arrange:(UIEdgeInsets)safe {
    lastInsets=safe;
    double width=self.bounds.size.width, height=self.bounds.size.height;
    if (width<260 || height<200) return;
    PSLaunchLayout a=PSLaunchMeasure(width,height,safe.left,safe.top,safe.right,safe.bottom,ready,loading);
    double x=a.left,y=a.top,w=a.width,bottom=a.bottom;
    if (home) {
        vista.frame=self.bounds;
        brand.frame=rect(x+2,y+10,28,24);
        tag.frame=rect(x+38,y,w-144,44);
        mode.frame=rect(x+w-98,y,44,44);
        choose.frame=rect(x+w-44,y,44,44);
        title.frame=rect(a.headingX,a.headingY,a.headingW,50);
        subtitle.frame=rect(a.headingX+1,a.headingY+50,a.headingW-1,26);
        panel.frame=rect(a.panelX,a.panelY,a.panelW,a.panelH);
        double pw=a.panelW,inset=pw<310 ? 17 : 22;
        double ty=ready ? 15 : 17;
        double right=ready ? 100 : 61;
        badge.frame=rect(inset,ty+3,21,21);
        spinner.frame=rect(inset,ty+3,21,21);
        headline.frame=rect(inset+29,ty,pw-inset*2-30-right,27);
        metric.frame=rect(pw-inset-right,ty,right,27);
        detail.frame=rect(inset,49,pw-2*inset,45);
        unsigned n=loading ? 4 : 3;
        double seg=(pw-2*inset-6*(n-1))/n;
        for (unsigned i=0;i<n;i++)
            segments[i].frame=rect(inset+i*(seg+6),a.panelH-94,seg,4);
        account.frame=rect(14,a.panelH-68,pw-28,54);
        return;
    }

    // Diagnostics keeps all checks available even on short landscape screens.
    tag.frame=rect(x,y,w-104,44);
    mode.frame=rect(x+w-100,y,100,44);
    double top=y+54, col=a.sideBySide ? (w-16)*.5 : w;
    double action=height<700 ? 44 : 52;
    double end=bottom-2*action-10;
    double cy=a.sideBySide ? top : top+72;
    double ch=a.sideBySide ? bottom-top : end-68-cy;
    if (ch<120) ch=120;
    if (a.sideBySide) {
        statusCard.frame=rect(x,cy,col,ch);
        x+=col+16;
        w=col;
    } else statusCard.frame=rect(x,cy,w,ch);
    title.frame=rect(x,top,w,40);
    subtitle.frame=rect(x,top+40,w,22);
    note.frame=rect(x+2,end-58,w-4,52);
    double row=ch/rows;
    for (unsigned i=0;i<rows;i++) {
        double dy=row*i;
        rules[i].hidden=i==0;
        rules[i].frame=rect(14,dy,col-28,1);
        keys[i].frame=rect(14,dy,col*.52-14,row);
        values[i].frame=rect(col*.52,dy,col*.48-14,row);
    }
    double gap=6, third=(w-2*gap)/3;
    choose.frame=rect(x,end,third,action);
    steam.frame=rect(x+third+gap,end,third,action);
    forget.frame=rect(x+2*(third+gap),end,third,action);
    run.frame=rect(x,bottom-action,(w-8)/2,action);
    copy.frame=rect(x+(w+8)/2,bottom-action,(w-8)/2,action);
}
- (void)page:(BOOL)main busy:(BOOL)busy {
    home=main;
    vista.hidden=brand.hidden=panel.hidden=!main;
    statusCard.hidden=note.hidden=run.hidden=copy.hidden=main;
    mode.hidden=main && loading;
    mode.enabled=!busy;
    choose.enabled=!busy;
    UIColor *pillBg=PSHasLiquidGlass() ? nil : ink(slate);
    title.font=[UIFont systemFontOfSize:main ? 41 : 31 weight:.68];
    subtitle.font=[UIFont systemFontOfSize:main ? 20 : 15 weight:.26];
    tag.font=[UIFont systemFontOfSize:main ? 19 : 14 weight:.55];
    tag.textColor=ink(main ? bright : gold);
    mode.accessibilityLabel=main ? @"Diagnostics" : @"Home";
    choose.accessibilityLabel=main ? @"Options" : @"Game folder";
    [self setButton:mode title:main ? nil : @"Home"
        symbol:main ? @"stethoscope" : @"chevron.left" prominent:0 bg:pillBg fg:ink(bright)];
    if (main) {
        tag.text=@"PeakSouls";
        title.text=@"Dark Souls II";
        subtitle.text=@"Scholar of the First Sin";
        choose.hidden=loading;
        steam.hidden=forget.hidden=1;
        [self setButton:choose title:nil symbol:@"gearshape" prominent:0 bg:pillBg fg:ink(bright)];
    }
    [self arrange:lastInsets];
}

- (void)action:(NSString *)text symbol:(NSString *)name enabled:(BOOL)enabled {
    UIButtonConfiguration *cfg=loading ? [UIButtonConfiguration grayButtonConfiguration] :
                                        [UIButtonConfiguration filledButtonConfiguration];
    cfg.title=text;
    if (name) cfg.image=[UIImage systemImageNamed:name];
    cfg.imagePadding=8;
    cfg.cornerStyle=PSCornerStyleCapsule;
    cfg.baseForegroundColor=ink(loading ? bright : background);
    cfg.baseBackgroundColor=loading ? PSInkAlpha(bright,.13) : ink(gold);
    account.configuration=cfg;
    account.enabled=enabled;
}

- (void)progress:(unsigned)current count:(unsigned)count spinning:(BOOL)spinning {
    badge.hidden=spinning;
    spinner.hidden=!spinning;
    if (spinning) [spinner startAnimating];
    else [spinner stopAnimating];
    for (unsigned i=0;i<4;i++) {
        segments[i].hidden=i>=count;
        segments[i].backgroundColor=i<current ? ink(gold) : PSInkAlpha(bright,.19);
    }
}

- (void)updateDisplayChoice {
    if (!home || !ready || loading) return;
    NSString *scale[]={@"720p",@"50%",@"2/3",@"75%",@"Native"};
    unsigned viewport=PSPrefLandscapeGame() ? PSPrefViewport() : PS_FIT;
    NSString *aspect=viewport==PS_WIDE ? @"Wide" : viewport==PS_FILL ? @"Fill" : @"16:9";
    metric.text=[NSString stringWithFormat:@"%@ · %@",aspect,scale[PSPrefRenderScale()]];
}

- (void)home:(PSSteamLogin *)login folder:(PSGameFolder *)folder reading:(BOOL)reading {
    PSHomeStep next=PSCurrentHomeStep(login,folder,reading);
    ready=next==PSHomePlay;
    loading=0;
    [self page:1 busy:reading || login.busy];
    BOOL issue=folder && (!folder->saved || !folder->passed);
    BOOL checking=next==PSHomeOwnership && login.checkingOwnership;
    unsigned step=1;
    NSString *icon=@"folder.fill", *cta=nil;
    badge.tintColor=ink(gold);
    detail.hidden=ready;
    switch (next) {
    case PSHomeReading:
        headline.text=@"Checking files";
        detail.text=@"Checking the selected folder for Scholar and its game data.";
        cta=@"Checking…";
        break;
    case PSHomeSigningIn:
        step=2;
        headline.text=[login connectionLabel];
        detail.text=@"Connecting to Steam and checking ownership of Scholar.";
        cta=@"Cancel Sign-In";
        icon=@"xmark";
        break;
    case PSHomeGameFolder:
        headline.text=issue ? @"Check game files" : @"Game files";
        if (issue) badge.tintColor=ink(coral);
        detail.text=issue ? @"Select the complete Game folder again. Open Diagnostics for details." :
                            @"Choose the Game folder containing DarkSoulsII.exe in Files.";
        cta=@"Choose Game Folder";
        break;
    case PSHomeSignIn:
        step=2;
        headline.text=@"Steam account";
        detail.text=login.saved ? @"Reconnect with your saved Steam account to play." :
                                  @"Sign in with the Steam account that owns Scholar of the First Sin.";
        cta=login.saved ? @"Connect Steam" : @"Sign in to Steam";
        icon=@"person.crop.circle";
        break;
    case PSHomeOwnership:
        step=2;
        headline.text=@"Game ownership";
        if (checking) {
            detail.text=@"Checking your Steam library for Scholar of the First Sin.";
            cta=@"Checking…";
            break;
        }
        detail.text=login.library==PS_LIBRARY_ABSENT ? @"This account doesn’t own Scholar. Choose another Steam account." :
                    login.library==PS_LIBRARY_SHARED ? @"This is a shared copy. Sign in with the account that owns Scholar." :
                    login.inLibrary ? @"Request the ownership ticket for Scholar from Steam." :
                                      @"Open Steam Account to check your library and sign-in status.";
        cta=login.inLibrary ? @"Request Ticket" : @"Steam Account";
        icon=@"key.fill";
        break;
    case PSHomeSteamFolder:
        step=3;
        headline.text=@"Steam files";
        detail.text=@"Choose the folder containing steamclient64.dll from your PC.";
        cta=@"Choose Steam Folder";
        break;
    case PSHomePlay:
        headline.text=@"Steam connected";
        detail.text=nil;
        icon=@"play.fill";
        cta=@"Play";
        badge.tintColor=ink(mint);
        [self updateDisplayChoice];
        break;
    }
    if (!ready) metric.text=[NSString stringWithFormat:@"%u of 3",step];
    badge.image=[UIImage systemImageNamed:ready ? @"checkmark.circle.fill" : icon];
    [self progress:step count:ready ? 0 : 3 spinning:reading || login.busy || checking];
    [self action:cta symbol:ready ? icon : nil enabled:!reading && !checking];
}

- (void)launchStage:(PSLaunchPhase)phase {
    if (!loading) {
        loading=1;
        ready=0;
        lastSecond=~0u;
        [self page:1 busy:1];
        detail.hidden=1;
        [self elapsed:0];
    }
    BOOL stopping=phase==PSLaunchStopping;
    switch (phase) {
    case PSLaunchFiles: headline.text=@"Opening game files"; break;
    case PSLaunchVerify: headline.text=@"Verifying ownership"; break;
    case PSLaunchGraphics: headline.text=@"Preparing graphics"; break;
    case PSLaunchFirstFrame: headline.text=@"Starting Scholar"; break;
    case PSLaunchStopping: headline.text=@"Stopping Scholar"; break;
    }
    [self progress:phase+1 count:stopping ? 0 : 4 spinning:1];
    [self action:stopping ? @"Stopping…" : @"Cancel" symbol:nil enabled:!stopping];
}

- (void)elapsed:(unsigned)seconds {
    if (!loading || seconds==lastSecond) return;
    lastSecond=seconds;
    metric.text=[NSString stringWithFormat:@"%u:%02u",seconds/60,seconds%60];
}

- (void)endLoading {
    [spinner stopAnimating];
    loading=0;
    self.hidden=1;
}

- (void)copied:(BOOL)success {
    UIColor *pillBg = PSHasLiquidGlass() ? nil : ink(slate);
    [self setButton:copy title:success ? @"Copied" : @"Retry" symbol:success ? @"checkmark" : @"doc.on.doc"
          prominent:0 bg:pillBg fg:ink(success ? mint : bright)];
}
- (void)display:(PSGameFolder *)folder progress:(NSString *)progress step:(unsigned)step {
    loading=0;
    ready=0;
    [spinner stopAnimating];
    BOOL busy=progress!=nil,saved=[PSGameFolder hasBookmark],linked=[PSGameFolder hasSteamFolder];
    [self page:0 busy:busy];
    tag.text=@"PEAKSOULS   /   TEST " PS_DEVICE_TEST;
    title.text=@"Diagnostics";
    subtitle.text=busy ? [NSString stringWithFormat:@"%u/7  %@",step+1,progress] :
        [NSString stringWithFormat:@"Offline checks  ·  %@",revision];
    NSString *labels[]={@"Game folder",@"x64 entry",@"FMOD + DLLs",@"Steam presence",@"Game archive",@"Guard fixtures"};
    for (unsigned i=0;i<rows;i++) {
        keys[i].text=labels[i];
        values[i].text=@"—";
    }
    if (folder) {
        values[0].text=folder->saved ? @"Linked" : @"Check folder";
        values[1].text=folder->entryOK ? @"Exit 53" : @"Check report";
        values[2].text=folder->groupOK ? @"Passed" : @"Check report";
        values[3].text=folder->presenceOK ? @"Passed" : @"Check report";
        values[4].text=folder->passed ? @"3 / 3" : @"Check report";
        values[5].text=[NSString stringWithFormat:@"%u / %u",folder->guardChecks,PS_GUARD_TESTS];
    }
    note.text=busy ? @"Running local checks. Your Steam account is separate." :
        folder && (!folder->passed || !folder->entryOK || !folder->groupOK || !folder->presenceOK) ?
        @"A check stopped. Copy the report for the failing step." :
        @"The isolated game expects exit 53. These checks do not use your live Steam account.";
    UIColor *pillBg = PSHasLiquidGlass() ? nil : ink(slate);
    [self setButton:run title:busy ? @"Checking…" : saved ? @"Run Again" : @"Choose Game"
             symbol:@"arrow.clockwise" prominent:1 bg:ink(gold) fg:ink(background)];
    [self setButton:copy title:@"Copy" symbol:@"doc.on.doc" prominent:0 bg:pillBg fg:ink(bright)];
    [self setButton:choose title:@"Game" symbol:nil prominent:0 bg:pillBg fg:ink(bright)];
    [self setButton:steam title:linked ? @"Steam" : @"Steam Dir" symbol:nil prominent:0 bg:pillBg fg:ink(gold)];
    [self setButton:forget title:@"Forget" symbol:nil prominent:0 bg:pillBg fg:ink(quiet)];
    choose.hidden=steam.hidden=forget.hidden=!saved;
    copy.enabled=run.enabled=forget.enabled=!busy;
    steam.enabled=!busy;
}
@end
