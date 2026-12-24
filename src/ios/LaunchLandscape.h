#pragma once

// Original vector backdrop. It is drawn only when the size changes. Nothing
// from the game needs to be opened or decoded to display the first screen.
static void vistaFill(CGContextRef c, unsigned rgb, double alpha) {
    CGContextSetRGBFillColor(c,(rgb>>16)/255.,((rgb>>8)&255)/255.,(rgb&255)/255.,alpha);
}

static void vistaGradient(CGContextRef c, double y, double h, const CGFloat *rgba,
                          const CGFloat *positions, unsigned count) {
    CGColorSpaceRef space=CGColorSpaceCreateDeviceRGB();
    CGGradientRef gradient=CGGradientCreateWithColorComponents(space,rgba,positions,count);
    if (gradient) {
        CGContextDrawLinearGradient(c,gradient,(CGPoint){0,y},(CGPoint){0,y+h},0);
        CGGradientRelease(gradient);
    }
    CGColorSpaceRelease(space);
}

static unsigned vistaRand(unsigned *state) {
    *state = 1664525u * *state + 1013904223u;
    return *state >> 16;
}

static void vistaPine(CGContextRef c, double x, double y, double height) {
    for (int i=0;i<5;i++) {
        double base=y-height*(.65-.16*i), radius=height*(.046+.023*i);
        CGContextMoveToPoint(c,x-radius,base);
        CGContextAddLineToPoint(c,x,base-.35*height);
        CGContextAddLineToPoint(c,x+radius,base);
        CGContextFillPath(c);
    }
}

static void drawVista(CGContextRef c, double w, double h) {
    int wide=w>h;
    // On compact portrait screens keep the bright lake above the tallest
    // setup panel and its title. Keep this position stable between steps.
    double horizon=wide ? h*.57 : __builtin_fmin(h*.49,h*.78-225);
    if (horizon<h*.37) horizon=h*.37;
    double sun=w*(wide ? .41 : .67);
    double unit=wide ? h : w, radius=unit*.093;
    double sy=horizon-unit*(wide ? .24 : .34);
    const CGFloat sky[]={.035,.069,.136,1,  .118,.202,.325,1,  .447,.460,.597,1,
                         .965,.578,.414,1,  1,.814,.545,1};
    const CGFloat stops[]={0,.33,.60,.84,1};
    vistaGradient(c,0,horizon+1,sky,stops,5);
    unsigned seed=412;
    for (int i=0;i<78;i++) {
        double x=w*vistaRand(&seed)/65536.,y=horizon*.62*vistaRand(&seed)/65536.;
        double r=.35+(vistaRand(&seed)%9)*.082;
        vistaFill(c,0xffefd7,.12+(vistaRand(&seed)%35)*.01);
        CGContextFillEllipseInRect(c,(CGRect){{x,y},{r,r}});
    }
    // A soft halo over the ridge line and a pale, sharply edged solar disk.
    const CGFloat glow[]={1,.74,.43,.48, 1,.68,.39,.14, 1,.62,.34,0};
    CGColorSpaceRef space=CGColorSpaceCreateDeviceRGB();
    CGGradientRef halo=CGGradientCreateWithColorComponents(space,glow,0,3);
    if (halo) {
        CGPoint center={sun,sy};
        CGContextDrawRadialGradient(c,halo,center,0,center,radius*4.4,0);
        CGGradientRelease(halo);
    }
    CGColorSpaceRelease(space);
    vistaFill(c,0xffedbe,1);
    CGContextFillEllipseInRect(c,(CGRect){{sun-radius,sy-radius},{2*radius,2*radius}});
    for (int i=0;i<24;i++) {
        double x=w*vistaRand(&seed)/65536., y=sy+unit*((vistaRand(&seed)%210)-85.)/1000.;
        double len=unit*(.03+(vistaRand(&seed)%200)*.001);
        vistaFill(c,0xffc19b,.16);
        CGContextFillEllipseInRect(c,(CGRect){{x-len,y},{len,unit*.006}});
    }

    // Ridge profiles in hundredths of the shorter dimension. A little
    // deterministic contour detail keeps their silhouettes crisp at 3x.
    static const int ridge[][13]={
        {34,29,25,30,20,19,25,17,12,17,23,20,32},
        {23,17,20,15,12,15,10,7,9,14,12,18,23},
        {15,12,8,10,7,6,3,4,6,7,10,12,16}
    };
    static const unsigned stone[]={0x956e7a,0x645875,0x413f5b};
    for (int j=0;j<3;j++) {
        vistaFill(c,stone[j],1);
        CGContextMoveToPoint(c,0,horizon+1);
        for (int k=0;k<=600;k++) {
            int u=wide ? 600-k : k, i=u==600 ? 11 : u/50;
            double m=ridge[j][i]+(ridge[j][i+1]-ridge[j][i])*(u-i*50)/50.;
            double noise=((vistaRand(&seed)%11)-5.)*.095+((k/9*31)%7-3)*.22;
            CGContextAddLineToPoint(c,k*w/600.,horizon-unit*(m+noise)*.01);
        }
        CGContextAddLineToPoint(c,w,horizon+1);
        CGContextFillPath(c);
        const CGFloat mist[]={1,.64,.38,0, 1,.64,.38,.27};
        vistaGradient(c,horizon-unit*.12,unit*.12,mist,0,2);
    }
    const CGFloat lake[]={.79,.477,.392,1, .225,.248,.352,1, .058,.10,.18,1, .025,.047,.093,1};
    const CGFloat waterStops[]={0,.16,.53,1};
    vistaGradient(c,horizon,h-horizon,lake,waterStops,4);
    for (unsigned i=0;i<185;i++) {
        double d=unit*.21*vistaRand(&seed)/65536.;
        double x=sun+((vistaRand(&seed)%201)-100.)*(.00085*unit+d*.004);
        double len=unit*(.003+(vistaRand(&seed)%36)*.001);
        vistaFill(c,0xffcd86,.03+.72*(1-d/(.21*unit))*(1-d/(.21*unit)));
        CGContextFillRect(c,(CGRect){{x-len*.5,horizon+d},{len,.38+len*.05}});
    }

    // A ruined watchtower and beacon on a wooded headland.
    double keep=w*(wide ? .24 : .297), foot=horizon-unit*.081;
    vistaFill(c,0x242943,1);
    for (int i=-2;i<=2;i++) {
        double dx=keep+unit*.035*i;
        double height=unit*(i==0 ? .145 : i==-1 ? .098 : i==2 ? .079 : .064);
        CGContextFillRect(c,(CGRect){{dx,foot-height},{.036*unit,height+.07*unit}});
        CGContextFillRect(c,(CGRect){{dx-.003*unit,foot-height},{.042*unit,.011*unit}});
        for (int k=0;k<3;k++)
            CGContextFillRect(c,(CGRect){{dx+unit*(.015*k-.003),foot-height-.008*unit},{.01*unit,.01*unit}});
    }
    vistaFill(c,0xffc476,1);
    CGContextFillRect(c,(CGRect){{keep+.019*unit,foot-.115*unit},{.006*unit,.016*unit}});
    CGContextFillRect(c,(CGRect){{keep-.014*unit,foot-.070*unit},{.004*unit,.010*unit}});
    for (int side=0;side<2;side++) {
        double end=side ? .18*w : keep+.24*unit;
        vistaFill(c,side ? 0x191f35 : 0x242943,1);
        CGContextMoveToPoint(c,side ? w : 0,h);
        for (int i=0;i<=120;i++) {
            double u=i/120., x=side ? w-u*end : u*end;
            double y=horizon+unit*(.035-.16*(1-u))+.003*unit*(vistaRand(&seed)%4);
            if (!side) {
                double d=__builtin_fabs(x-keep)/unit;
                if (d<.21) y-=unit*(.21-d)*.45;
            } else y+=unit*.055;
            CGContextAddLineToPoint(c,x,y);
        }
        for (int i=19;i>=0;i--) {
            double u=i/20.;
            double x=side ? w-u*end : u*end;
            double y=(side ? .093 : .037)+(1-u)*(side ? .086 : .062);
            CGContextAddLineToPoint(c,x,horizon+unit*(y+.004*(vistaRand(&seed)%4)));
        }
        CGContextFillPath(c);
        for (int i=0;i<83;i++) {
            double u=(vistaRand(&seed)%980)/1000.;
            double x=side ? w-u*end : u*end;
            double y=horizon+unit*(.05-.16*(1-u)+(side ? .055 : 0));
            double size=unit*(.018+(1-u)*(1-u)*(.07+.002*(vistaRand(&seed)%85)));
            vistaPine(c,x,y,size);
        }
    }
    const CGFloat shade[]={.025,.046,.09,0, .025,.046,.09,.75, .035,.063,.12,.98};
    const CGFloat shadeStops[]={0,!wide && h<720 ? .32 : .57,1};
    double start=horizon+unit*.018;
    vistaGradient(c,start,h-start,shade,shadeStops,3);
}
