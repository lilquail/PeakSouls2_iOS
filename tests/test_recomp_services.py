import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools import config

ROOT = config.ROOT
CLANG = config.find_clang()


@unittest.skipUnless(os.name == "nt" and CLANG is not None, "Windows LLVM required")
class RecompServices(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("PEAKSOULS_TEST_GAME"), "Set PEAKSOULS_TEST_GAME to a matching Game directory")
    def test_guest_render_resolution(self):
        # Share only a disposable profile. The second launch must override
        # the previous window size even when Scholar saved graphics settings.
        exe = ROOT / "build/recomp/windows/scholar_recomp.exe"
        game = Path(os.environ["PEAKSOULS_TEST_GAME"]).resolve()
        with tempfile.TemporaryDirectory() as folder:
            for width, height in ((2144, 1206), (1311, 603)):
                dims = f"{width}x{height}"
                env = dict(os.environ, PEAKSOULS_TEST_RESOLUTION=dims)
                env.pop("PEAKSOULS_AUDIO", None)
                env.pop("PEAKSOULS_TEST_PRESS", None)
                env.pop("PEAKSOULS_TEST_RESIZE", None)
                # Exercise the live menu path at 75%, Native, Custom (57%),
                # then 50% in the same Wide session.
                changes = [(1967, 905), (2622, 1206), (1495, 687), (width, height)] if width == 1311 else []
                if changes:
                    env["PEAKSOULS_TEST_RESIZE"] = ",".join(
                        f"{15 + i * 10}:{w}x{h}" for i, (w, h) in enumerate(changes))
                result = subprocess.run([exe, "--game", game, "--frames", "65"],
                                        env=env, cwd=folder, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, errors="replace",
                                        check=True, timeout=30)
                self.assertIn(f"frame 60 client {dims} backbuffer {dims} viewport {dims}", result.stdout)
                # The engine pads scene targets to four pixels but presents
                # exact dimensions. This distinguishes rendering from scaling.
                self.assertIn(f"target {(width+3)&~3}x{(height+3)&~3} format 44 bind 72", result.stdout)
                remaining = result.stdout
                for w, h in changes:
                    target = f"target {(w+3)&~3}x{(h+3)&~3} format 44 bind 72"
                    frame = f"client {w}x{h} backbuffer {w}x{h} viewport {w}x{h}"
                    self.assertIn(target, remaining)
                    remaining = remaining.split(target, 1)[1]
                    self.assertIn(frame, remaining)
                    remaining = remaining.split(frame, 1)[1]

    @unittest.skipUnless(os.environ.get("PEAKSOULS_TEST_GAME"), "Set PEAKSOULS_TEST_GAME to a matching Game directory")
    def test_new_game_return(self):
        game = Path(os.environ["PEAKSOULS_TEST_GAME"]).resolve()
        build = ROOT / "build/recomp"
        objects = (build / "windows/objs.rsp").read_text(encoding="utf-8").splitlines()
        with tempfile.TemporaryDirectory() as folder:
            rsp = Path(folder) / "loop.rsp"
            rsp.write_text("\n".join(obj for obj in objects if Path(obj.strip('"')).stem != "recomp_main")
                           + "\n", encoding="utf-8")
            exe = Path(folder) / "loop.exe"
            subprocess.run([CLANG, "-std=gnu11", "-O1", "-fuse-ld=lld",
                            "-Wl,/BASE:0x10000000,/DYNAMICBASE:NO,/STACK:67108864",
                            "-Ithird_party/recomp-framework/win64/runtime", "-Isrc/recomp",
                            "-Ibuild/recomp/gen", "tests/recomp_new_game.c", f"@{rsp}", "-o", exe],
                           cwd=ROOT, check=True)
            subprocess.run([exe, game, game / "DarkSoulsII.exe"], cwd=folder, check=True, timeout=20)

    def test_guest_calls(self):
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "services.exe"
            subprocess.run([CLANG, "-std=gnu11", "-O1", "-fuse-ld=lld",
                            "-Wl,/opt:ref", "-D_CRT_SECURE_NO_WARNINGS",
                            "-Ithird_party/recomp-framework/win64/runtime", "-Isrc/recomp",
                            "-Isrc/graphics", "-Isrc/audio",
                            "tests/recomp_services.c", "src/recomp/recomp_core.c",
                            *(str(s) for s in config.AUDIO_SRCS),
                            *(str(s) for s in config.GFX_SRCS),
                            "-o", exe], cwd=ROOT, check=True)
            subprocess.run([exe], cwd=folder, check=True, timeout=15)
