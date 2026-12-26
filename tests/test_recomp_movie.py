"""Replay the translated opening-movie controller with a deterministic player."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from tests import _build
from tools import config


@unittest.skipUnless(os.name == "nt" and _build.CLANG, "Windows LLVM required")
class MovieController(unittest.TestCase):
    def test_scene_controls_movie_before_game_surface_exists(self):
        # Inspect the compiled iOS handler. A Steam Guard switch can happen
        # with neither a game surface nor an AudioQueue. Both activation edges
        # must reach the movie clock before any game-dependent branch.
        ir = subprocess.check_output([
            _build.CLANG, "-target", config.TARGET_IOS, "-ffreestanding", "-fblocks", "-fobjc-arc",
            "-Oz", "-std=gnu11",
            f"-I{config.SRC_DRM}", f"-I{config.SRC_GRAPHICS}", f"-I{config.SRC_AUDIO}",
            f"-I{config.SRC_IOS}", f"-I{config.SRC_RECOMP}",
            "-DPS_AOT=1", '-DPS_DEVICE_TEST="Test"', '-DBUILD_ID="Fixture"',
            "-S", "-emit-llvm", config.SRC_IOS / "App.m", "-o", "-",
        ], cwd=config.ROOT, text=True, encoding="utf-8")
        handler = re.search(r'^define [^\n]*PSController setSceneActive:\][^\n]*\n(.*?)^\}', ir, re.M | re.S)
        self.assertIsNotNone(handler)
        entry = handler.group(1).split("  br ", 1)[0]
        self.assertIn("call void @PSMoviePause(", entry)

    @unittest.skipUnless(os.environ.get("PEAKSOULS_TEST_GAME"), "Set PEAKSOULS_TEST_GAME to a matching Game directory")
    def test_prologue(self):
        game = Path(os.environ["PEAKSOULS_TEST_GAME"]).resolve()
        build = config.BUILD / "recomp"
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
        includes = (config.FW_RT, config.SRC_RECOMP, config.GEN_DIR)
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            rsp = out / "movie.rsp"
            rsp.write_text("\n".join(obj for obj in objects
                                     if Path(obj.strip('"')).stem not in ("recomp_main", unit.stem)) + "\n",
                           encoding="utf-8")
            controller = _build.compile_host(
                (unit,), out / "controller.obj", cwd=config.ROOT,
                std="gnu11", opt="-O0", werror=False, includes=includes,
                extra=("-include", config.SRC_RECOMP / "movie_calls.h", "-c"),
            )
            exe = _build.compile_host(
                (config.ROOT / "tests/recomp_movie.c", controller, f"@{rsp}"),
                out / "movie.exe", cwd=config.ROOT,
                std="gnu11", opt="-O1", lld=True, werror=False, includes=includes,
                extra=("-Wl,/BASE:0x10000000,/DYNAMICBASE:NO,/STACK:67108864",),
            )
            subprocess.run([exe, game, game / "DarkSoulsII.exe"], cwd=out, check=True, timeout=20)
