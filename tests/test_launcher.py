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
