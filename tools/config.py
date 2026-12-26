"""Shared paths, source manifests, and toolchain discovery for PeakSouls tooling & tests.

Uses only the Python standard library so peak.py bootstrapping remains dependency-free.
"""
from __future__ import annotations

import os
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
CACHE_DIR = BUILD / ".cache"
FW = ROOT / "third_party" / "recomp-framework"
FW_RT = FW / "win64" / "runtime"
GEN_DIR = BUILD / "recomp" / "gen"
DARWIN_HDRS = BUILD / "aot-deps" / "ziglang" / "lib" / "libc" / "include" / "any-macos-any"
AOT_ARCHIVE = BUILD / "recomp" / "ios" / "libscholar_arm64.a"

SRC_DRM = ROOT / "src" / "drm"
SRC_GRAPHICS = ROOT / "src" / "graphics"
SRC_AUDIO = ROOT / "src" / "audio"
SRC_RECOMP = ROOT / "src" / "recomp"
SRC_IOS = ROOT / "src" / "ios"
FONTS_DIR = ROOT / "third_party" / "fonts"

APP_NAME = "PeakSoulsProbe"
TARGET_IOS = "arm64-apple-ios18.0"
IOS_CPU_DEFAULT = "apple-a12"
IOS_CPUS = ("apple-a12", "apple-a13", "apple-a14", "apple-a15", "apple-a16", "apple-a17", "apple-a18")
AOT_OPT_CHOICES = ("-O1", "-O2", "-Os")
AOT_OPT_DEFAULT = "-O2"
# Safe AOT flags shared between generated code_*.c units and specialized AOT units:
# guest stacks live on R_rsp (no host stack canary needed), and x86 SSE ops never set errno or trap.
AOT_SAFE_FLAGS = ("-DRT_RELAX_FP", "-fno-stack-protector", "-fno-math-errno", "-fno-trapping-math")
DEFAULT_GAME_DIR = Path(os.environ.get("PEAKSOULS_GAME") or
                        r"C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game")


def resolve_ios_cpu(cpu: str | None = None, archive_opt: str | None = None) -> str:
    """Resolve target Apple Silicon -mcpu: CLI arg > PEAKSOULS_IOS_CPU > archive.opt > apple-a12."""
    chosen = cpu or os.environ.get("PEAKSOULS_IOS_CPU") or ""
    if not chosen and archive_opt:
        for tok in archive_opt.split():
            if tok.startswith("-mcpu="):
                chosen = tok.split("=", 1)[1]
                break
    if not chosen:
        chosen = IOS_CPU_DEFAULT
    if chosen not in IOS_CPUS:
        raise ValueError(f"Unsupported iOS CPU '{chosen}'. Expected one of: {', '.join(IOS_CPUS)}")
    return chosen

# Central source manifests shared across build_ios.py, build_recomp.py, and test runners.
DRM_SRCS = tuple(SRC_DRM / f"{n}.c" for n in (
    "x64_interp", "steamstub", "winmodule", "scholar", "steam_guard", "steam_auth", "steam_depot",
))
IOS_SHELL_SRCS = tuple(SRC_IOS / f"{n}.m" for n in (
    "DS2Artwork", "DS2UI", "SteamLogin", "SteamInstall", "GameFolder", "Launch", "Gamepad",
    "StartupReport", "SettingsSheet", "DiagnosticsSheet", "App",
))
RECOMP_COMMON_SRCS = tuple(SRC_RECOMP / f"recomp_{n}.c" for n in (
    "core", "win32", "sync", "files", "input", "steam", "d3d_bridge", "fmod", "fmod_event",
))
RECOMP_WIN_SRCS = (*RECOMP_COMMON_SRCS, SRC_RECOMP / "recomp_main.c")
RECOMP_IOS_SRCS = (*RECOMP_COMMON_SRCS, SRC_RECOMP / "recomp_ios.c")
AUDIO_SRCS = tuple(SRC_AUDIO / f"{n}.c" for n in ("fsb5", "audio_decode", "audio_mixer"))
GFX_SRCS = tuple(SRC_GRAPHICS / f"{n}.c" for n in ("dxbc_msl", "d3d11_runtime", "d3d11_com_bridge"))
METAL_SRCS = tuple(SRC_IOS / f"{n}.m" for n in ("MetalD3D11", "MetalD3D11Backend", "MetalD3D11Present"))
AUDIO_OUT_SRC = SRC_IOS / "AudioOut.m"
WATCH_SRC_DIRS = (SRC_IOS, SRC_DRM, SRC_GRAPHICS, SRC_AUDIO, SRC_RECOMP)


def find_clang(require_lld: bool = False) -> Path | None:
    """Locate clang.exe honoring PEAKSOULS_LLVM, Program Files, VS2022, and PATH."""
    candidates: list[Path] = []
    env_llvm = os.environ.get("PEAKSOULS_LLVM")
    if env_llvm:
        candidates.append(Path(env_llvm) / "clang.exe")
    prog_files = os.environ.get("ProgramFiles", r"C:\Program Files")
    candidates.extend((
        Path(prog_files) / "LLVM" / "bin" / "clang.exe",
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin\clang.exe"),
    ))
    which = shutil.which("clang")
    if which:
        candidates.append(Path(which))

    for cand in candidates:
        if not cand.is_file():
            continue
        resolved = cand.resolve()
        if require_lld and not resolved.with_name("ld64.lld.exe").is_file():
            continue
        return resolved
    return None


def find_fxc() -> Path | None:
    """Locate the newest installed Windows SDK x64 fxc.exe shader compiler."""
    kits = sorted(Path(r"C:\Program Files (x86)\Windows Kits\10\bin").glob("10.*/x64/fxc.exe"))
    return kits[-1] if kits else None
