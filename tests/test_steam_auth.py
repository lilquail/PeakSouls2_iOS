"""Run native, account-free Steam transport tests without an installed Steam client."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


from tools.config import ROOT, SRC_DRM, find_clang


class SteamAuthTests(unittest.TestCase):
    def test_native_client(self):
        compiler = find_clang() or shutil.which("cc")
        if not compiler:
            self.skipTest("C compiler unavailable")
        with tempfile.TemporaryDirectory() as output:
            exe = Path(output) / "steam_auth_tests.exe"
            subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", SRC_DRM, SRC_DRM / "steam_guard.c", SRC_DRM / "steam_auth.c",
                            SRC_DRM / "steam_depot.c", ROOT / "tests/steam_auth_test.c", "-o", exe], cwd=output, check=True)
            subprocess.run([exe], cwd=output, check=True, timeout=10)
