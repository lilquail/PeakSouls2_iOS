"""Replay the translated opening-movie controller with a deterministic player."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from tools import config

ROOT = config.ROOT
CLANG = config.find_clang()


@unittest.skipUnless(os.name == "nt" and CLANG, "Windows LLVM required")
class MovieController(unittest.TestCase):
    def test_scene_controls_movie_before_game_surface_exists(self):
        # Inspect the compiled iOS handler. A Steam Guard switch can happen
        # with neither a game surface nor an AudioQueue. Both activation edges
        # must reach the movie clock before any game-dependent branch.
        ir = subprocess.check_output([
            CLANG, "-target", config.TARGET_IOS, "-ffreestanding", "-fblocks", "-fobjc-arc",
            "-Oz", "-std=gnu11", "-Isrc/drm", "-Isrc/graphics", "-Isrc/audio", "-Isrc/ios",
            "-Isrc/recomp", "-DPS_AOT=1", '-DPS_DEVICE_TEST="Test"', '-DBUILD_ID="Fixture"',
            "-S", "-emit-llvm", "src/ios/App.m", "-o", "-",
        ], cwd=ROOT, text=True, encoding="utf-8")
        handler = re.search(r'^define [^\n]*PSController setSceneActive:\][^\n]*\n(.*?)^\}', ir, re.M | re.S)
        self.assertIsNotNone(handler)
        entry = handler.group(1).split("  br ", 1)[0]
        self.assertIn("call void @PSMoviePause(", entry)

    @unittest.skipUnless(os.environ.get("PEAKSOULS_TEST_GAME"), "Set PEAKSOULS_TEST_GAME to a matching Game directory")
    def test_prologue(self):
        game = Path(os.environ["PEAKSOULS_TEST_GAME"]).resolve()
        build = ROOT / "build/recomp"
        objects = (build / "windows/objs.rsp").read_text(encoding="utf-8").splitlines()
        # Redirect only the controller's calls. The real implementations stay in
        # the link and neither the generated sources nor the IPA are changed.
        hooks = {"14003e610": "start", "14003e5d0": "finished", "14003e690": "release",
                 "14003e6d0": "skip", "14003e3d0": "abort"}
        unit = next(src for src in sorted((build / "gen").glob("code_*.c"))
                    if b"void F_1400fdcd0(CPU *c) {" in src.read_bytes())
        text = unit.read_text(encoding="utf-8")
        for addr in hooks:
            self.assertIn(f"F_{addr}(c)", text)
        flags = ["-std=gnu11", "-Ithird_party/recomp-framework/win64/runtime",
                 "-Isrc/recomp", "-Ibuild/recomp/gen"]
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            rsp = out / "movie.rsp"
            rsp.write_text("\n".join(obj for obj in objects
                                     if Path(obj.strip('"')).stem not in ("recomp_main", unit.stem)) + "\n",
                           encoding="utf-8")
            controller = out / "controller.obj"
            subprocess.run([CLANG, *flags, "-O0", "-include", "src/recomp/movie_calls.h",
                            "-c", unit, "-o", controller], cwd=ROOT, check=True)
            exe = out / "movie.exe"
            subprocess.run([CLANG, *flags, "-O1", "-fuse-ld=lld",
                            "-Wl,/BASE:0x10000000,/DYNAMICBASE:NO,/STACK:67108864",
                            "tests/recomp_movie.c", controller, f"@{rsp}", "-o", exe], cwd=ROOT, check=True)
            subprocess.run([exe, game, game / "DarkSoulsII.exe"], cwd=out, check=True, timeout=20)
