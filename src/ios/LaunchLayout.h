#pragma once

// Keep the primary action and the label on the same path through setup.
typedef enum {
    PSHomeReading, PSHomeSigningIn, PSHomeGameFolder, PSHomeSignIn,
    PSHomeOwnership, PSHomeSteamFolder, PSHomePlay
} PSHomeStep;

static inline PSHomeStep PSHomeNext(int reading, int signingIn, int gameReady,
                                    int online, int ticket, int steamFolder) {
    if (reading) return PSHomeReading;
    // Both folders and a usable ownership ticket are sufficient for local
    // play while the remembered Steam connection recovers.
    if (gameReady && steamFolder && ticket) return PSHomePlay;
    if (signingIn) return PSHomeSigningIn;
    if (!online) return PSHomeSignIn;
    if (!ticket) return PSHomeOwnership;
    if (!gameReady) return PSHomeGameFolder;
    return PSHomeSteamFolder;
}

typedef enum {
    PSLaunchFiles, PSLaunchVerify, PSLaunchGraphics, PSLaunchFirstFrame, PSLaunchStopping
} PSLaunchPhase;

typedef struct {
    double left, top, width, bottom;
    double panelX, panelY, panelW, panelH;
    double headingX, headingY, headingW;
    int sideBySide;
} PSLaunchLayout;

// All coordinates are in points. The artwork extends under system bars,
// while the title and controls stay within the safe area.
static inline PSLaunchLayout PSLaunchMeasure(double w, double h, double l, double t,
                                            double r, double b, int ready, int loading) {
    PSLaunchLayout a = {0};
    double margin = w < 375 ? 16 : 22;
    a.left = l + margin;
    a.width = w - l - r - 2*margin;
    if (a.width > 960) {
        a.left += (a.width - 960)/2;
        a.width = 960;
    }
    a.top = t + 8;
    a.bottom = h - b - (b > 0 ? 12 : 20);
    a.sideBySide = w > h && a.width >= 520;
    a.panelH = ready ? 128 : loading ? 162 : 202;
    a.panelW = a.sideBySide ? a.width*0.52 : a.width;
    if (a.panelW > 470) a.panelW = 470;
    a.panelX = a.left + (a.width-a.panelW)*(a.sideBySide ? 1 : 0.5);
    a.panelY = a.bottom-a.panelH;
    a.headingX = a.sideBySide ? a.left+4 : a.panelX+4;
    a.headingW = a.sideBySide ? a.panelX - a.headingX - 18 : a.panelW-8;
    a.headingY = (a.sideBySide ? a.bottom-6 : a.panelY-22)-76;
    return a;
}
