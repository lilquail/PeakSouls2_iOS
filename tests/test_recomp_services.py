import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tests import _build
from tools import config, recomp_camera, recomp_input, recomp_ui

TESTS_DIR = config.ROOT / "tests"
RECOMP_SERVICE_TESTS = tuple(
    TESTS_DIR / f"recomp_services_{name}.c" for name in ("win32", "files", "fmod", "misc")
)
# White-box #included directly by the domain test units above so static internals stay visible.
WHITEBOX_RECOMP_SRCS = {
    "recomp_win32.c", "recomp_sync.c", "recomp_input.c", "recomp_fmod_event.c",
}


@unittest.skipUnless(os.name == "nt" and _build.CLANG is not None, "Windows LLVM required")
class RecompServices(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("PEAKSOULS_TEST_GAME"), "Set PEAKSOULS_TEST_GAME to a matching Game directory")
    def test_guest_render_resolution(self):
        # Share only a disposable profile. The second launch must override
        # the previous window size even when Scholar saved graphics settings.
        exe = config.ROOT / "build/recomp/windows/scholar_recomp.exe"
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
        build = config.BUILD / "recomp"
        objects = (build / "windows/objs.rsp").read_text(encoding="utf-8").splitlines()
        with tempfile.TemporaryDirectory() as folder:
            rsp = Path(folder) / "loop.rsp"
            rsp.write_text("\n".join(obj for obj in objects if Path(obj.strip('"')).stem != "recomp_main")
                           + "\n", encoding="utf-8")
            exe = _build.compile_host(
                (TESTS_DIR / "recomp_new_game.c", f"@{rsp}"),
                Path(folder) / "loop.exe", cwd=config.ROOT,
                std="gnu11", opt="-O1", lld=True, werror=False,
                includes=(config.FW_RT, config.SRC_RECOMP, config.GEN_DIR),
                extra=("-Wl,/BASE:0x10000000,/DYNAMICBASE:NO,/STACK:67108864",),
            )
            subprocess.run([exe, game, game / "DarkSoulsII.exe"], cwd=folder, check=True, timeout=20)

    def test_guest_calls(self):
        recomp_srcs = tuple(s for s in config.RECOMP_COMMON_SRCS if s.name not in WHITEBOX_RECOMP_SRCS)
        with tempfile.TemporaryDirectory() as folder:
            exe = _build.compile_host(
                (*RECOMP_SERVICE_TESTS, *recomp_srcs, *config.AUDIO_SRCS, *config.GFX_SRCS),
                Path(folder) / "services.exe", cwd=config.ROOT,
                std="gnu11", opt="-O1", lld=True, werror=False,
                defines=("_CRT_SECURE_NO_WARNINGS",),
                includes=(config.FW_RT, config.SRC_RECOMP, config.SRC_GRAPHICS, config.SRC_AUDIO, TESTS_DIR),
                extra=("-Wl,/opt:ref",),
            )
            subprocess.run([exe], cwd=folder, check=True, timeout=15)

    def test_recomp_input_staging_and_drift_guard(self):
        with self.assertRaises(ValueError):
            recomp_input.specialize("void F_140f18b20(CPU *c) { }", "140f18b20")
        if not (config.GEN_DIR / "funcs.h").is_file():
            self.skipTest("Generated Scholar tree not present")
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            ui = recomp_ui.stage(config.GEN_DIR, root / "ui")
            cam = recomp_camera.stage(config.GEN_DIR, root / "cam")
            inp = recomp_input.stage(config.GEN_DIR, root / "input")
            self.assertEqual(len(inp), 1)
            self.assertFalse(set(inp) & set(ui))
            self.assertFalse(set(inp) & set(cam))
            text = next(iter(inp.values())).read_text(encoding="utf-8")
            self.assertIn('#include "scholar_input.h"', text)
            self.assertIn("PSRecompFilterRawAxes(0,", text)
            self.assertIn("PSRecompFilterRawAxes(1,", text)
            self.assertIn("PSRecompFilterMappedAxes(0,", text)
            self.assertIn("PSRecompFilterMappedAxes(1,", text)
