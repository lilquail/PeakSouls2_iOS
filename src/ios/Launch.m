#import "Launch.h"
#import "UITheme.h"
#include "steam_auth.h"

enum { background=PS_COLOR_PAPER, bright=PS_COLOR_BRIGHT, quiet=0xa7b0ba, gold=PS_COLOR_GOLD,
       mint=PS_COLOR_GOOD, coral=PS_COLOR_BAD, slate=0x242c35, line=0x303943 };

#define ink PSInk
#define rect PSBox

// Original, static landscape on a 192 x 96 grid. No artwork or files
// from the game are required to open the launcher.
static unsigned fade(unsigned a,unsigned b,unsigned t) {
    unsigned c=0;
    for (unsigned i=0;i<24;i+=8)
        c|=((((a>>i)&255)*(64-t)+((b>>i)&255)*t)/64)<<i;
    return c;
}
static void pixel(int x,int y,int w,int h,unsigned color) {
    [ink(color) setFill];
    UIRectFill(rect(x,y,w,h));
}
static int ridge(int x,const int *points) {
    while (x>points[2]) points+=2;
    return points[1]+(points[3]-points[1])*(x-points[0])/(points[2]-points[0]);
}
@interface PSVista : UIView @end
@implementation PSVista
- (void)drawRect:(CGRect)area {
    (void)area;
    if (self.bounds.size.width<=0 || self.bounds.size.height<=0) return;
    CGContextRef ctx=UIGraphicsGetCurrentContext();
    if (!ctx) return;
    CGContextSaveGState(ctx);
    CGContextScaleCTM(ctx,self.bounds.size.width/192,self.bounds.size.height/96);
    CGContextSetShouldAntialias(ctx,0);
    for (int y=0;y<63;y++) {
        unsigned c=y<34 ? fade(0x27253e,0xb45661,y*64/34) : fade(0xb45661,0xffbc68,(y-34)*64/29);
        pixel(0,y,192,1,c);
    }
    for (int y=63;y<96;y++) pixel(0,y,192,1,fade(0xca7163,0x423753,(y-63)*64/33));
    for (int i=1;i<45;i++) pixel((i*73)%192,(i*i*11+i)%23,1,1,i%4 ? 0x9d7a8a : 0xffddaa);
    for (int y=-16;y<=16;y++) {
        int d=16;
        while (d*d+y*y>262) --d;
        pixel(128-d,42+y,2*d+1,1,fade(0xffefd0,0xffb351,(y+16)*2));
    }
    for (int j=0;j<20;j++) {
        int y=24+(j*17)%30;
        pixel((j*j*29)%186,y,5+j%18,1,y<34 ? 0xa65569 : 0xed9064);
    }
    const int far[]={0,38,19,32,28,44,55,26,81,46,89,41,98,50,112,46,132,60,158,40,170,45,192,23};
    const int near[]={0,29,25,48,38,40,59,53,78,49,101,60,112,61,126,65,136,64,158,53,172,54,192,35};
    for (int x=0;x<192;x++) {
        int a=ridge(x,far)+(x*13%7)/3,b=ridge(x,near)+(x*5%7)/3;
        pixel(x,a,1,63-a,0x83485e);
        if (b<65) pixel(x,b,1,65-b,0x493650);
    }
    for (int i=0;i<130;i++) {
        int y=65+(i*19)%28;
        int x=(i*67+i*i*3)%192;
        pixel(x,y,1+i%8,1,x>113 && x<142 ? 0xffc167 : 0x97566a);
    }
    for (int i=0;i<23;i++) {
        int d=(i*11%13);
        pixel(128-d,64+i,3+d,1,i%3 ? 0xffcd74 : 0xff9958);
    }
    const int land[]={0,46,27,51,43,48,58,50,72,61,91,67,103,71,112,76,127,81,147,78,172,65,192,59};
    for (int x=0;x<192;x++) {
        int y=ridge(x,land)+x*13%3;
        if (x<101 || x>151) pixel(x,y,1,(x<101 ? 74 : 81)-y,0x29233b);
    }
    pixel(40,29,10,23,0x29233b); pixel(39,28,12,3,0x29233b);
    pixel(51,40,7,13,0x29233b); pixel(34,42,7,11,0x29233b);
    for (int i=0;i<4;i++) pixel(39+3*i,26,2,2,0x29233b);
    pixel(45,34,2,4,0xffb661); pixel(54,44,1,2,0xf19359);
    pixel(43,15,1,14,0x29233b); pixel(34,16,9,3,0xbf4f45); pixel(32,18,6,2,0xbf4f45);
    for (int i=0;i<3;i++) {
        int x=83+9*i,y=25+i*i*2;
        pixel(x,y,2,1,0x342639); pixel(x+2,y+1,1,1,0x342639); pixel(x+3,y,2,1,0x342639);
    }
    const int bank[]={0,62,18,65,37,77,64,78,98,90,127,88,146,81,165,79,192,66};
    for (int x=0;x<192;x++) {
        int y=ridge(x,bank)+(x*5%3);
        pixel(x,y,1,96-y,0x11151e);
    }
    for (int i=0;i<14;i++) {
        int x=i<8 ? 2+i*4 : 191-(i-8)*6;
        int y=ridge(x,bank)+3,h=(i*17)%19+12;
        pixel(x,y-h,1,h,0x11151e);
        for (int j=2;j<h-3;j++) {
            int w=j/5-(j%5==0);
            pixel(x-w,y-h+j,2*w+1,1,0x11151e);
        }
    }
    pixel(58,82,17,2,0x793f3c); pixel(61,81,11,2,0xf36934);
    for (int j=0;j<13;j++) {
        int w=(13-j)/3,x=66+(j>6 ? (j-6)/2 : -1);
        pixel(x-w,80-j,w*2+1,1,0xf96838);
        if (w) pixel(x-w+1,80-j,2*w-1,1,j<5 ? 0xffeb9a : 0xffae44);
    }
    for (int i=1;i<8;i++) pixel(62+(i*7)%12,69-2*i,1,1,0xffb255);
    CGContextRestoreGState(ctx);
}
@end

enum { rows=6 };
@implementation PSLaunchView {
    UILabel *tag,*title,*subtitle,*note,*keys[rows],*values[rows];
    UIView *statusCard,*rules[rows],*dot;
    PSVista *vista;
    UIButton *mode,*account,*choose,*forget,*copy,*run,*steam;
    UIEdgeInsets lastInsets;
    BOOL home;
    NSString *revision;
}
- (UILabel *)label:(double)size color:(unsigned)color mono:(BOOL)mono parent:(UIView *)parent {
    UILabel *v=[UILabel new];
    v.font=mono ? [UIFont monospacedSystemFontOfSize:size weight:0.33] :
                  [UIFont systemFontOfSize:size weight:size>=20 ? 0.65 : 0.28];
    v.textColor=ink(color);
    v.adjustsFontSizeToFitWidth=1;
    v.minimumScaleFactor=0.68;
    [parent addSubview:v];
    return v;
}
- (void)setButton:(UIButton *)btn title:(NSString *)text symbol:(NSString *)sym
        prominent:(BOOL)prominent bg:(UIColor *)bg fg:(UIColor *)fg {
    btn.configuration = PSGlassButtonConfig(text, sym, prominent, 0, bg, fg);
}
- (void)build:(id)controller revision:(NSString *)build {
    revision=build;
    self.backgroundColor=ink(background);

    tag=[self label:12 color:gold mono:1 parent:self];
    UIColor *pillBg = PSHasLiquidGlass() ? nil : ink(slate);
    mode = PSMakeGlassButton(@"Diagnostics", @"wrench.and.screwdriver", 0, 0, pillBg, ink(quiet),
                             controller, @selector(toggleDiagnostics));
    [self addSubview:mode];

    vista=[PSVista new];
    vista.backgroundColor=ink(slate);
    PSSetRoundedCorners(vista, 22.0);
    [self addSubview:vista];

    title=[self label:32 color:bright mono:0 parent:self];
    subtitle=[self label:16 color:quiet mono:0 parent:self];
    note=[self label:13 color:quiet mono:0 parent:self];
    note.numberOfLines=2;

    statusCard=[UIView new];
    statusCard.backgroundColor=ink(PS_COLOR_CARD);
    PSSetRoundedCorners(statusCard, 18.0);
    [self addSubview:statusCard];

    for (unsigned i=0;i<rows;i++) {
        rules[i]=[UIView new];
        rules[i].backgroundColor=PSInkAlpha(bright, 0.08);
        [statusCard addSubview:rules[i]];
        keys[i]=[self label:15 color:bright mono:0 parent:statusCard];
        values[i]=[self label:14 color:quiet mono:1 parent:statusCard];
        values[i].textAlignment=NSTextAlignmentRight;
    }
    dot=[UIView new];
    [statusCard addSubview:dot];

    account = PSMakeGlassButton(@"Sign in to Steam", @"person.crop.circle", 1, 0,
                                ink(gold), ink(background), controller, @selector(steamLogin:));
    choose  = PSMakeGlassButton(@"Options", @"gearshape", 0, 0,
                                pillBg, ink(bright), controller, @selector(pickFolder));
    steam   = PSMakeGlassButton(@"Steam", @"shippingbox", 0, 0,
                                pillBg, ink(gold), controller, @selector(pickClient));
    forget  = PSMakeGlassButton(@"Unlink", nil, 0, 0,
                                pillBg, ink(quiet), controller, @selector(forgetFolder));
    copy    = PSMakeGlassButton(@"Copy", @"doc.on.doc", 0, 0,
                                pillBg, ink(bright), controller, @selector(copyBoot));
    run     = PSMakeGlassButton(@"Run checks", @"arrow.clockwise", 1, 0,
                                ink(gold), ink(background), controller, @selector(recheckFolder));
    [self addSubview:account];
    [self addSubview:choose];
    [self addSubview:steam];
    [self addSubview:forget];
    [self addSubview:copy];
    [self addSubview:run];
}
- (void)arrange:(UIEdgeInsets)safe {
    lastInsets=safe;
    double width=self.bounds.size.width, totalH=self.bounds.size.height;
    if (width<260 || totalH<200) return;

    BOOL landscape = width > totalH;
    unsigned count = home ? 3 : rows;
    vista.hidden = account.hidden = dot.hidden = !home;
    run.hidden = copy.hidden = home;
    if (home) {
        steam.hidden = forget.hidden = 1;
        choose.hidden = 0;
    }
    for (unsigned i=0;i<rows;i++) {
        keys[i].hidden = values[i].hidden = i>=count;
        rules[i].hidden = (i==0 || i>=count);
    }

    double x = safe.left + (width < 375 ? 16 : 22);
    double w = width - safe.left - safe.right - 2.0 * (width < 375 ? 16 : 22);
    double y = safe.top + 8;
    double bottom = totalH - safe.bottom - 12;
    double modeW = home ? 144 : 112;
    tag.frame = rect(x, y, w - modeW - 8, 36);
    mode.frame = rect(x + w - modeW, y, modeW, 36);
    double top = y + 46;

    if (landscape && home) {
        // Two-column landscape launcher: hero vista + title on left, status card + Glass CTAs on right.
        double colGap = 20.0;
        double leftW = (w - colGap) * 0.48;
        double rightX = x + leftW + colGap;
        double rightW = w - leftW - colGap;
        double availH = bottom - top;

        double titleH = 60.0;
        double vistaH = availH - titleH - 12.0;
        if (vistaH > leftW * 0.62) vistaH = leftW * 0.62;
        if (vistaH < 90.0) vistaH = 90.0;
        vista.frame = rect(x, top, leftW, vistaH);
        [vista setNeedsDisplay];
        title.frame = rect(x, top + vistaH + 10.0, leftW, 36.0);
        subtitle.frame = rect(x, top + vistaH + 46.0, leftW, 22.0);

        double btnH = 44.0, btnGap = 10.0;
        double actionsH = 2.0 * btnH + btnGap;
        double cardH = availH - actionsH - 46.0;
        if (cardH > 156.0) cardH = 156.0;
        if (cardH < 108.0) cardH = 108.0;
        statusCard.frame = rect(rightX, top, rightW, cardH);
        double row = cardH / count;
        for (unsigned i=0;i<count;i++) {
            double dy = row * i;
            if (i > 0) rules[i].frame = rect(14, dy, rightW - 28, 1);
            double inset = i == 0 ? 28 : 14;
            keys[i].frame = rect(inset, dy, rightW * 0.50 - inset, row);
            values[i].frame = rect(rightW * 0.50, dy, rightW * 0.50 - 14, row);
        }
        dot.frame = rect(14, row * 0.5 - 3.5, 7, 7);
        PSSetCapsuleCorners(dot, 3.5);
        note.frame = rect(rightX + 2, top + cardH + 6, rightW - 4, 34);
        account.frame = rect(rightX, bottom - actionsH, rightW, btnH);
        choose.frame  = rect(rightX, bottom - btnH, rightW, btnH);
        return;
    }

    // Portrait layout (and diagnostics view)
    double height = bottom - y;
    BOOL compact = height < 625;
    double action = compact ? 46 : 52;
    double end = bottom - 2 * action - 12;
    if (home) {
        double h = height - 2 * action - 46 - 78 - 54 - 3 * 48 - 18;
        if (h > w * 0.54) h = w * 0.54;
        if (h < 0) h = 0;
        vista.frame = rect(x, top, w, h);
        [vista setNeedsDisplay];
        top += h + (compact ? 10 : 16);
    }
    title.frame = rect(x, top, w, 38);
    subtitle.frame = rect(x, top + 38, w, 22);
    top += compact ? 66 : 74;
    note.frame = rect(x + 4, end - 48, w - 8, 42);

    double cardH = end - 54 - top;
    if (cardH < 60) cardH = 60;
    statusCard.frame = rect(x, top, w, cardH);
    double row = cardH / count;
    for (unsigned i=0;i<count;i++) {
        double dy = row * i;
        if (i > 0) rules[i].frame = rect(16, dy, w - 32, 1);
        double inset = (home && i == 0) ? 30 : 16;
        keys[i].frame = rect(inset, dy, w * 0.51 - inset, row);
        values[i].frame = rect(w * 0.51, dy, w * 0.49 - 16, row);
    }
    if (home) {
        dot.frame = rect(16, row * 0.5 - 3.5, 7, 7);
        PSSetCapsuleCorners(dot, 3.5);
        account.frame = rect(x, end + 2, w, action);
        choose.frame  = rect(x, bottom - action, w, action);
        return;
    }
    double gap = 8.0;
    double w3 = (w - 2.0 * gap) / 3.0;
    choose.frame = rect(x, end, w3, action);
    steam.frame  = rect(x + w3 + gap, end, w3, action);
    forget.frame = rect(x + 2.0 * (w3 + gap), end, w3, action);
    run.frame    = rect(x, bottom - action, (w - 10) / 2, action);
    copy.frame   = rect(x + (w + 10) / 2, bottom - action, (w - 10) / 2, action);
}
- (void)page:(BOOL)main busy:(BOOL)busy {
    home=main;
    mode.enabled=!busy;
    UIColor *pillBg = PSHasLiquidGlass() ? nil : ink(slate);
    [self setButton:mode title:main ? @"Diagnostics" : @"Home"
             symbol:main ? @"wrench.and.screwdriver" : @"chevron.left"
          prominent:0 bg:pillBg fg:ink(quiet)];
    choose.enabled=!busy;
    for (unsigned i=0;i<rows;i++) values[i].textColor=ink(quiet);
    [self arrange:lastInsets];
}
BOOL PSOfferLaunch(PSSteamLogin *login,PSGameFolder *folder) {
    return !login.busy &&
        [PSGameFolder hasBookmark] && (!folder || (folder->saved && folder->passed));
}
- (void)launchProgress:(NSString *)text {
    note.text=text;
    [self setButton:account title:@"Cancel Launch" symbol:@"xmark"
          prominent:1 bg:ink(coral) fg:ink(background)];
    account.enabled=1;
}
- (void)home:(PSSteamLogin *)login folder:(PSGameFolder *)folder reading:(BOOL)reading {
    BOOL linked=[PSGameFolder hasBookmark],busy=reading || login.busy;
    BOOL issue=folder && (!folder->saved || !folder->passed);
    [self page:1 busy:busy];
    tag.text=@"P E A K S O U L S";
    title.text=@"Dark Souls II";
    subtitle.text=@"Scholar of the First Sin";
    BOOL tried=folder && folder->attempting;
    BOOL online=login.online;
    BOOL hasTicket=login.hasTicket;
    unsigned lib=login.library;
    keys[0].text=@"Steam";
    values[0].text=login ? [login connectionLabel] : @"Offline";
    dot.backgroundColor=values[0].textColor=ink(online ? mint : login.busy ? gold : quiet);
    keys[1].text=@"Scholar license";
    values[1].text=hasTicket ? @"Ticket ready" :
        !online ? @"Sign in to check" :
        lib==PS_LIBRARY_LISTED ? @"Requesting ticket…" :
        lib==PS_LIBRARY_SHARED ? @"Family shared" :
        lib==PS_LIBRARY_ABSENT ? @"Not in library" :
        lib==PS_LIBRARY_FAILED ? @"Lookup failed" : @"Checking…";
    values[1].textColor=ink(hasTicket ? mint : (online && lib==PS_LIBRARY_ABSENT) ? coral : online ? gold : quiet);
    keys[2].text=@"Game files";
    values[2].text=reading ? @"Opening…" : issue ? @"Check folder" : linked ? @"Linked" : @"Choose folder";
    values[2].textColor=ink(issue ? coral : linked ? mint : quiet);
    BOOL gameReady=linked && !issue;
    note.text=login.busy ? @"Connecting directly to Valve’s Steam servers…" :
        issue ? @"Choose the Scholar Game folder again, or open Diagnostics for details." :
        tried ? [folder launchNote] :
        !gameReady ? @"Choose the Game folder containing DarkSoulsII.exe." :
        !online ? (login.saved ? @"Connect to Steam with your saved sign-in to launch Scholar." :
            @"Sign in to Steam directly on this iPhone to fetch your Scholar ownership ticket.") :
        !hasTicket ? [login ownershipSummary] :
        [PSGameFolder hasSteamFolder] ? @"Valve ownership ticket ready. Tap Launch Scholar to start." :
            @"Choose the folder containing steamclient64.dll (needed once for SteamStub verification).";
    account.enabled=!reading;
    NSString *ctaTitle = login.busy ? @"Cancel Sign-In" :
        !gameReady ? @"Choose Game Folder" :
        !online ? (login.saved ? @"Connect Steam" : @"Sign in to Steam") :
        !hasTicket ? (lib==PS_LIBRARY_LISTED ? @"Request Ticket" : @"Steam Account") :
        [PSGameFolder hasSteamFolder] ? @"Launch Scholar" : @"Choose Steam Folder";
    NSString *ctaSym = login.busy ? @"xmark" :
        !gameReady ? @"folder.fill" :
        !online ? @"person.crop.circle" :
        !hasTicket ? @"key.fill" :
        [PSGameFolder hasSteamFolder] ? @"play.fill" : @"shippingbox.fill";
    [self setButton:account title:ctaTitle symbol:ctaSym prominent:1 bg:ink(gold) fg:ink(background)];
    UIColor *pillBg = PSHasLiquidGlass() ? nil : ink(slate);
    [self setButton:choose title:@"Options" symbol:@"gearshape" prominent:0 bg:pillBg fg:ink(bright)];
}
- (void)copied:(BOOL)success {
    UIColor *pillBg = PSHasLiquidGlass() ? nil : ink(slate);
    [self setButton:copy title:success ? @"Copied" : @"Retry" symbol:success ? @"checkmark" : @"doc.on.doc"
          prominent:0 bg:pillBg fg:ink(success ? mint : bright)];
}
- (void)display:(PSGameFolder *)folder progress:(NSString *)progress step:(unsigned)step {
    (void)step;
    BOOL busy=progress!=nil,saved=[PSGameFolder hasBookmark],linked=[PSGameFolder hasSteamFolder];
    [self page:0 busy:busy];
    tag.text=@"PEAKSOULS   /   TEST " PS_DEVICE_TEST;
    title.text=@"Diagnostics";
    subtitle.text=progress ?: [NSString stringWithFormat:@"Offline checks   /   %@",revision];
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
    [self setButton:choose title:@"Game" symbol:@"folder" prominent:0 bg:pillBg fg:ink(bright)];
    [self setButton:steam title:linked ? @"Steam" : @"Steam Dir" symbol:@"shippingbox" prominent:0 bg:pillBg fg:ink(gold)];
    [self setButton:forget title:@"Forget" symbol:nil prominent:0 bg:pillBg fg:ink(quiet)];
    choose.hidden=steam.hidden=forget.hidden=!saved;
    copy.enabled=run.enabled=forget.enabled=!busy;
    steam.enabled=!busy;
}
@end
