"""Exercise the same launcher state and safe-area calculations as UIKit."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from tests import _build
from tools import config


@unittest.skipUnless(_build.CLANG, "LLVM required")
class LauncherTests(unittest.TestCase):
    def test_setup_and_layout(self):
        with tempfile.TemporaryDirectory() as folder:
            fixture = Path(folder) / "launcher.c"
            exe = fixture.with_suffix(".exe")
            fixture.write_text(r"""
#include <assert.h>
#include "LaunchLayout.h"

static void screen(double w,double h,double l,double t,double r,double b) {
    for (int page=0;page<3;page++) {
        PSLaunchLayout a=PSLaunchMeasure(w,h,l,t,r,b,page==1,page==2);
        assert(a.top >= t && a.left >= l && a.left + a.width <= w-r);
        assert(a.panelY >= a.top+44 && a.panelY+a.panelH <= h-b);
        assert(a.panelW >= 258 && a.panelX >= l && a.panelX+a.panelW <= w-r);
        assert(a.headingY >= a.top+44 && a.headingY+76 <= h-b);
        assert(a.headingX >= l && a.headingX+a.headingW <= w-r);
        if (a.sideBySide) assert(a.headingX+a.headingW < a.panelX);
        else assert(a.headingY+76 < a.panelY);
    }
}

int main(void) {
    // All combinations, including a cached ticket during a reconnect.
    for (int i=0;i<64;i++) {
        int step=PSHomeNext(i&1,i&2,i&4,i&8,i&16,i&32);
        if (i&1) assert(step==PSHomeReading);
        else if ((i&4) && (i&16) && (i&32)) assert(step==PSHomePlay);
        else if (i&2) assert(step==PSHomeSigningIn);
        else if (!(i&8)) assert(step==PSHomeSignIn);
        else if (!(i&16)) assert(step==PSHomeOwnership);
        else if (!(i&4)) assert(step==PSHomeGameFolder);
        else assert(step==PSHomeSteamFolder);
    }
    screen(320,568,0,20,0,0);
    screen(568,320,0,0,0,0);
    screen(375,667,0,20,0,0);
    screen(667,375,0,0,0,0);
    screen(375,812,0,50,0,34);
    screen(812,375,50,0,50,21);
    screen(402,874,0,62,0,34);
    screen(874,402,62,0,62,21);
    screen(440,956,0,62,0,34);
    screen(956,440,62,0,62,21);
    return 0;
}
""", encoding="utf-8")
            _build.compile_host(
                (fixture,), exe, cwd=config.ROOT,
                opt="", werror=False, includes=(config.SRC_IOS,),
            )
            subprocess.run([exe], cwd=folder, check=True)

    def test_gamepad_layout_invariants(self):
        with tempfile.TemporaryDirectory() as folder:
            fixture = Path(folder) / "gamepad_layout.c"
            exe = fixture.with_suffix(".exe")
            fixture.write_text(r"""
#include <assert.h>
#include "GamepadLayout.h"

static int overlaps(PSPadRect a, PSPadRect b, int bothCircles) {
    if (bothCircles) {
        double dx = (a.x + a.w * 0.5) - (b.x + b.w * 0.5);
        double dy = (a.y + a.h * 0.5) - (b.y + b.h * 0.5);
        double r = (a.w + b.w) * 0.5 - 0.5;
        return dx * dx + dy * dy < r * r;
    }
    return a.x < b.x + b.w - 0.5 && a.x + a.w > b.x + 0.5 &&
           a.y < b.y + b.h - 0.5 && a.y + a.h > b.y + 0.5;
}

static int isCircle(int idx) {
    return (idx >= 4 && idx <= 7) || idx == 14 || idx == 15 || idx == 16 || idx == 17;
}

static void check_screen(double w, double h, double l, double t, double r, double b) {
    PSPadLayout p = PSPadMeasure(w, h, l, t, r, b);
    PSPadRect all[18];
    for (int i = 0; i < 16; ++i) all[i] = p.btn[i];
    all[16] = p.leftStick;
    all[17] = p.rightStick;
    for (int i = 0; i < 18; ++i) {
        assert(all[i].w > 10.0 && all[i].h > 10.0);
        assert(all[i].x >= l - 0.5 && all[i].x + all[i].w <= w - r + 0.5);
        assert(all[i].y >= t - 0.5 && all[i].y + all[i].h <= h - b + 0.5);
        for (int j = i + 1; j < 18; ++j)
            assert(!overlaps(all[i], all[j], isCircle(i) && isCircle(j)));
    }
    if (w > h) {
        // Stacked shoulders with top breathing room: LT -> LB on left, RT -> RB on right.
        assert(p.btn[10].y >= t + 18.0 && p.btn[11].y >= t + 18.0);
        assert(p.btn[10].y + p.btn[10].h < p.btn[8].y);
        assert(p.btn[11].y + p.btn[11].h < p.btn[9].y);
        // Large lower-corner sticks; D-Pad lowered above-inward of Left Stick; ABXY above-inward of Right Stick.
        assert(p.leftStick.w >= 95.0 && p.rightStick.w >= 95.0);
        assert(p.btn[2].y + p.btn[2].h < p.leftStick.y);
        assert(p.btn[5].y + p.btn[5].h < p.rightStick.y);
        // L3 outer-above Left Stick (below LB); R3 outer-above Right Stick (below RB).
        assert(p.btn[8].y + p.btn[8].h < p.btn[14].y && p.btn[14].y + p.btn[14].h < p.leftStick.y);
        assert(p.btn[9].y + p.btn[9].h < p.btn[15].y && p.btn[15].y + p.btn[15].h < p.rightStick.y);
        assert(p.btn[14].x < p.leftStick.x + p.leftStick.w * 0.5);
        assert(p.btn[15].x + p.btn[15].w > p.rightStick.x + p.rightStick.w * 0.5);
        // BACK tucked beside bottom-right of Left Stick; START beside bottom-left of Right Stick.
        assert(p.leftStick.x + p.leftStick.w < p.btn[12].x);
        assert(p.btn[12].x + p.btn[12].w < p.btn[13].x);
        assert(p.btn[13].x + p.btn[13].w < p.rightStick.x);
    }
}

int main(void) {
    check_screen(568, 320, 0, 0, 0, 0);
    check_screen(667, 375, 0, 0, 0, 0);
    check_screen(812, 375, 50, 0, 50, 21);
    check_screen(852, 393, 59, 0, 59, 21);
    check_screen(874, 402, 62, 0, 62, 21);
    check_screen(956, 440, 62, 0, 62, 21);
    check_screen(375, 667, 0, 20, 0, 0);
    check_screen(375, 812, 0, 50, 0, 34);
    check_screen(402, 874, 0, 62, 0, 34);
    check_screen(440, 956, 0, 62, 0, 34);
    return 0;
}
""", encoding="utf-8")
            _build.compile_host(
                (fixture,), exe, cwd=config.ROOT,
                opt="", werror=False, includes=(config.SRC_IOS,),
            )
            subprocess.run([exe], cwd=folder, check=True)
