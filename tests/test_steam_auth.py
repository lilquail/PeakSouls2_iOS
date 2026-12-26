"""Run native, account-free Steam transport tests without an installed Steam client."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


from tests import _build
from tools import config


class SteamAuthTests(unittest.TestCase):
    def test_native_client(self):
        compiler = _build.CLANG or shutil.which("cc")
        if not compiler:
            self.skipTest("C compiler unavailable")
        with tempfile.TemporaryDirectory() as output:
            exe = _build.compile_host(
                (config.SRC_DRM / "steam_guard.c", config.SRC_DRM / "steam_auth.c",
                 config.SRC_DRM / "steam_depot.c", config.ROOT / "tests/steam_auth_test.c"),
                Path(output) / "steam_auth_tests.exe", cwd=Path(output),
                opt="", includes=(config.SRC_DRM,), compiler=compiler,
            )
            subprocess.run([exe], cwd=output, check=True, timeout=10)
