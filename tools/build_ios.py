#!/usr/bin/env python3
"""Cross-compile and package the unsigned PeakSouls iOS ARM64 IPA on Windows.

Links:
  - src/drm/*    (Valve CM auth + SteamStub .bind interpreter handoff)
  - src/ios/*    (native UIKit launcher, Steam login, MetalD3D11 display)
  - When build/recomp/ios/libscholar_arm64.a is present:
    src/recomp/* + src/graphics/* + src/ios/MetalD3D11*.m + libscholar_arm64.a
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

import lief

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import build_movie, config, depot_codec, recomp_camera, recomp_input, recomp_stage, recomp_ui, winmodule

CACHE_SCHEMA = "v2"
DEVICE_TEST = 130
BUNDLE_VERSION = str(DEVICE_TEST + 6)
PREFIX = f"Payload/{config.APP_NAME}.app/"

# Public iOS system dylib/framework TBD stubs for ld64.lld on Windows.
LIBS = {
    "System": (
        "/usr/lib/libSystem.B.dylib",
        "___memcpy_chk ___memset_chk ___stderrp ___strcpy_chk ___tolower _abort _calloc _CC_SHA256_Final "
        "_CC_SHA256_Init _CC_SHA256_Update _closedir _dirfd _fclose _fflush _fileno _fopen _fread "
        "_CCCrypt _CC_SHA1 _pwrite _free _fseek _fseeko _fstat _fstatat _ftello _ftruncate _fwrite _ldexp _lstat _malloc "
        "_malloc_create_zone _malloc_destroy_zone _malloc_zone_malloc _malloc_zone_calloc _malloc_zone_realloc _malloc_zone_free _malloc_zone_pressure_relief "
        "_mkdir _mmap _mprotect _munmap _opendir _pthread_attr_destroy _pthread_attr_init "
        "_pthread_attr_setdetachstate _pthread_attr_setstacksize _pthread_cond_broadcast _pthread_cond_init "
        "_pthread_cond_destroy _pthread_cond_signal "
        "_pthread_cond_timedwait_relative_np _pthread_cond_wait _pthread_create _pthread_join _pthread_mutex_destroy _pthread_mutex_init "
        "_pthread_mutex_lock _pthread_mutex_trylock _pthread_mutex_unlock _pthread_once _pthread_set_qos_class_self_np "
        "_os_unfair_lock_lock _os_unfair_lock_unlock _os_unfair_lock_trylock _readdir _remove _renamex_np _rmdir _sysconf "
        "_sched_yield _snprintf _stat _strchr _strcmp _strcpy _strlen _strncasecmp "
        "_strncmp _strncpy _strrchr _strstr _vfprintf "
        "_statvfs _chmod _gmtime_r _timegm _gettimeofday __setjmp _fcntl "
        "___error _CC_SHA256 _sigaction _signal "
        "___stack_chk_fail ___stack_chk_guard _bzero _memset _memcpy _memmove _memcmp _arc4random_buf "
        "_cos _sin ___sincos_stret ___sincosf_stret _cosf _sinf _pow _powf _exp _expf _exp2f _log _logf _floor _floorf _ceil _ceilf _fabs _fabsf _sqrt _sqrtf _tanhf _qsort _realloc _memset_pattern16 ___assert_rtn "
        "_task_info _mach_task_self_ __tlv_bootstrap __NSConcreteStackBlock __Unwind_Resume "
        "__NSConcreteGlobalBlock __Block_object_assign __Block_object_dispose "
        "_usleep _clock_gettime _mach_continuous_time _mach_absolute_time _mach_wait_until _mach_timebase_info "
        "_open _read _pread _write _fsync _lseek _close "
        "_sigsetjmp _siglongjmp "
        "_acos _acosf _asin _asinf _atan _atanf _atan2 _atan2f _bsearch _cosh _exp2 _ferror _fmod _fmodf _fprintf _fputc _fputs _frexp _ftell "
        "_getenv _hypot _isatty _localtime_r _memchr _mktime _nanosleep _posix_memalign _scalbn _sinh _sscanf "
        "_strcspn _strerror_r _strspn _strtod _strtol _strtoll _strtoul _strtoull _tan _tanf _tanh _vsnprintf",
    ),
    "z": ("/usr/lib/libz.1.dylib", "_inflate _inflateEnd _inflateInit2_ _zlibVersion"),
    "objc": (
        "/usr/lib/libobjc.A.dylib",
        "__objc_empty_cache _objc_alloc _objc_autoreleasePoolPop _objc_autoreleasePoolPush "
        "_objc_autoreleaseReturnValue _objc_unsafeClaimAutoreleasedReturnValue _objc_msgSend _objc_msgSendSuper2 _objc_release "
        "_objc_autorelease _objc_copyWeak _objc_destroyWeak _objc_initWeak _objc_loadWeakRetained _objc_storeWeak "
        "_objc_retain _objc_retainBlock _objc_retainAutoreleasedReturnValue _objc_storeStrong _objc_sync_enter _objc_sync_exit "
        "___objc_personality_v0 _OBJC_METACLASS_$_NSObject _OBJC_CLASS_$_NSObject",
    ),
    "Security": (
        None,
        "_SecKeyCreateWithData _SecKeyCreateEncryptedData "
        "_kSecKeyAlgorithmRSAEncryptionPKCS1 _kSecAttrKeyClass _kSecAttrKeyClassPublic _kSecAttrKeyType "
        "_kSecAttrKeyTypeRSA _SecItemAdd _SecItemCopyMatching _SecItemDelete _kSecClass _kSecClassGenericPassword "
        "_kSecAttrService _kSecAttrAccount _kSecAttrSynchronizable _kSecAttrAccessible "
        "_kSecAttrAccessibleWhenUnlockedThisDeviceOnly _kSecValueData _kSecReturnData",
    ),
    "CoreFoundation": (
        None,
        "___CFConstantStringClassReference _CFRelease _kCFBooleanTrue _kCFBooleanFalse",
    ),
    "Foundation": (
        None,
        "_NSClassFromString _NSSetUncaughtExceptionHandler _OBJC_CLASS_$_NSNotificationCenter "
        "_OBJC_CLASS_$_NSThread _OBJC_CLASS_$_NSFileManager _NSURLErrorDomain _NSPOSIXErrorDomain "
        "_OBJC_CLASS_$_NSString _OBJC_CLASS_$_NSMutableData _OBJC_CLASS_$_NSCondition "
        "_OBJC_CLASS_$_NSMutableString _OBJC_CLASS_$_NSData _OBJC_CLASS_$_NSDictionary _OBJC_CLASS_$_NSHTTPURLResponse "
        "_OBJC_CLASS_$_NSJSONSerialization _OBJC_CLASS_$_NSOperationQueue _OBJC_CLASS_$_NSURLSession "
        "_OBJC_CLASS_$_NSOperation _OBJC_METACLASS_$_NSOperation _OBJC_CLASS_$_NSProcessInfo "
        "_OBJC_CLASS_$_NSURLSessionConfiguration _OBJC_CLASS_$_NSURLSessionWebSocketMessage "
        "_OBJC_CLASS_$_NSArray _OBJC_CLASS_$_NSURL _OBJC_CLASS_$_NSFileCoordinator _OBJC_CLASS_$_NSUserDefaults "
        "_OBJC_CLASS_$_NSNumber _OBJC_CLASS_$_NSAttributedString _NSURLIsExcludedFromBackupKey _NSURLVolumeAvailableCapacityForImportantUsageKey",
    ),
    "UniformTypeIdentifiers": (None, "_OBJC_CLASS_$_UTType"),
    "GameController": (
        None,
        "_OBJC_CLASS_$_GCController _GCControllerDidConnectNotification _GCControllerDidDisconnectNotification",
    ),
    "AudioToolbox": (
        None,
        "_AudioQueueNewOutput _AudioQueueAllocateBuffer _AudioQueueEnqueueBuffer "
        "_AudioQueueStart _AudioQueuePause _AudioQueueStop _AudioQueueDispose",
    ),
    "AVFAudio": (
        None,
        "_OBJC_CLASS_$_AVAudioSession _AVAudioSessionCategoryPlayback",
    ),
    "QuartzCore": (None, "_CACurrentMediaTime _OBJC_CLASS_$_CAMetalLayer"),
    "Metal": (
        None,
        "_MTLCreateSystemDefaultDevice _OBJC_CLASS_$_MTLRenderPassDescriptor "
        "_OBJC_CLASS_$_MTLTextureDescriptor _OBJC_CLASS_$_MTLRenderPipelineDescriptor "
        "_OBJC_CLASS_$_MTLSamplerDescriptor _OBJC_CLASS_$_MTLStencilDescriptor "
        "_OBJC_CLASS_$_MTLVertexDescriptor _OBJC_CLASS_$_MTLDepthStencilDescriptor "
        "_OBJC_CLASS_$_MTLBinaryArchiveDescriptor _OBJC_CLASS_$_MTLCompileOptions",
    ),
    "MetalFX": (
        None,
        "_OBJC_CLASS_$_MTLFXTemporalScalerDescriptor",
    ),
    "CoreGraphics": (
        None,
        "_CGContextSaveGState _CGContextRestoreGState _CGContextScaleCTM _CGContextSetShouldAntialias "
        "_CGColorSpaceCreateDeviceRGB _CGGradientCreateWithColorComponents _CGGradientRelease "
        "_CGContextDrawLinearGradient _CGContextDrawRadialGradient _CGContextSetRGBFillColor "
        "_CGContextSetRGBStrokeColor _CGContextSetLineWidth _CGContextSetLineCap _CGContextSetLineJoin "
        "_CGContextFillRect _CGContextStrokeRect _CGContextFillEllipseInRect _CGContextClipToRect "
        "_CGContextMoveToPoint _CGContextAddLineToPoint _CGContextAddQuadCurveToPoint "
        "_CGContextAddArc _CGContextClosePath _CGContextFillPath _CGContextStrokePath",
    ),
    "UIKit": (
        None,
        "_UIApplicationMain _UIApplicationUserDidTakeScreenshotNotification _UIApplicationDidReceiveMemoryWarningNotification "
        "_UIDeviceBatteryLevelDidChangeNotification _UIDeviceBatteryStateDidChangeNotification "
        "_UIGraphicsGetCurrentContext "
        "_NSFontAttributeName _NSForegroundColorAttributeName _NSKernAttributeName "
        "_OBJC_METACLASS_$_UIView _OBJC_METACLASS_$_UIControl _OBJC_METACLASS_$_UIResponder _OBJC_METACLASS_$_UIViewController "
        + " ".join(
            "_OBJC_CLASS_$_UI" + cls
            for cls in (
                "ActivityIndicatorView", "ActivityViewController", "AlertAction", "AlertController", "Application", "BarButtonItem",
                "Button", "ButtonConfiguration", "Color", "Control", "Device",
                "DocumentPickerViewController", "Font", "Image",
                "ImpactFeedbackGenerator", "Label", "NavigationBarAppearance", "NavigationController", "Pasteboard",
                "Responder", "ScrollView", "Slider",
                "SheetPresentationControllerDetent", "TextView", "View",
                "ViewController", "Window",
            )
        ),
    ),
}

_MOVIE_CALL_SITES = (b"14003e610", b"14003e5d0", b"14003e690", b"14003e6d0", b"14003e3d0")
_REQUIRED_IOS_SYMS = (
    "_main",
    "_OBJC_CLASS_$_PSDelegate",
    "_OBJC_CLASS_$_PSScene",
    "_OBJC_CLASS_$_PSController",
    "_PSLaunchScholarDirect",
    "_PSKernelImage",
    "_PSCMLogon",
    "_OBJC_CLASS_$_PSSteamInstall",
    "_PSDepotMatches",
    "_PSDepotVZip",
)
_REQUIRED_AOT_SYMS = (
    "_PSAOTRun",
    "_PSRecompUIPlacement",
    "_PSRecompFilterRawAxes", "_PSRecompFilterMappedAxes",
    "_movie_start", "_movie_finished", "_movie_skip", "_movie_release", "_movie_abort",
    "_PSMovieDecode", "_PSMoviePresent", "_PSMovieMix",
    "_PSAOT_call_ind_slow",
    "_PSAOT_I_kernel32_dll_CreateFileW",
    "_PSAOT_I_d3d11_dll_D3D11CreateDevice",
    "_PSAOT_I_steam_api64_dll_SteamAPI_Init",
    "_PSAOT_I_ws2_32_dll__23",
    "_PSAOT_I_ole32_dll_CoCreateInstance",
)
_FORBIDDEN_IPA_EXTS = (
    ".bnd", ".texbnd", ".bdt", ".bhd", ".flv", ".dds", ".tpf",
    ".dll", ".exe", ".manifest", ".fsb", ".zip",
)


@dataclass(frozen=True)
class AOTContext:
    archive: Path
    prefix: Path
    darwin_hdrs: Path
    controller: Path
    movie_srcs: tuple[Path, ...]
    staged_specs: dict[str, dict[Path, Path]]


def write_tbds(out: Path) -> list[str]:
    tbds: list[str] = []
    for name, (path, names) in LIBS.items():
        install = path or f"/System/Library/Frameworks/{name}.framework/{name}"
        stub = out / f"lib{name}.tbd"
        symbols = ", ".join(f"'{s}'" for s in names.split())
        stub.write_text(
            "--- !tapi-tbd\n"
            "tbd-version: 4\n"
            "targets: [ arm64-ios ]\n"
            f"install-name: '{install}'\n"
            "exports:\n"
            "  - targets: [ arm64-ios ]\n"
            f"    symbols: [ {symbols} ]\n"
            "...\n",
            encoding="ascii",
        )
        tbds.append(str(stub))
    return tbds


def manifest(revision: str) -> bytes:
    return plistlib.dumps(
        {
            "CFBundlePackageType": "APPL",
            "CFBundleExecutable": config.APP_NAME,
            "CFBundleIdentifier": "dev.peaksouls.deviceprobe",
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundleName": config.APP_NAME,
            "CFBundleDisplayName": "PeakSouls",
            "CFBundleDevelopmentRegion": "en",
            "CFBundleVersion": BUNDLE_VERSION,
            "CFBundleShortVersionString": f"0.{DEVICE_TEST}.0",
            "CFBundleSupportedPlatforms": ["iPhoneOS"],
            "MinimumOSVersion": "18.0",
            "UIDeviceFamily": [1],
            "UIRequiredDeviceCapabilities": ["arm64", "metal"],
            "LSRequiresIPhoneOS": True,
            "UIFileSharingEnabled": True,
            "LSSupportsOpeningDocumentsInPlace": True,
            "UILaunchScreen": {},
            "UISupportedInterfaceOrientations": [
                "UIInterfaceOrientationPortrait",
                "UIInterfaceOrientationLandscapeLeft",
                "UIInterfaceOrientationLandscapeRight",
            ],
            "LSApplicationCategoryType": "public.app-category.games",
            "LSSupportsGameMode": True,
            "CADisableMinimumFrameDurationOnPhone": True,
            "UIUserInterfaceStyle": "Dark",
            "UIAppFonts": ["Cinzel.ttf", "EBGaramond.ttf"],
            "PSBuild": revision,
            "CFBundleIcons": {"CFBundlePrimaryIcon": {"CFBundleIconFiles": ["Peak60"]}},
            "UIApplicationSceneManifest": {
                "UIApplicationSupportsMultipleScenes": False,
                "UISceneConfigurations": {
                    "UIWindowSceneSessionRoleApplication": [
                        {
                            "UISceneClassName": "UIWindowScene",
                            "UISceneConfigurationName": "Default",
                            "UISceneDelegateClassName": "PSScene",
                        }
                    ]
                },
            },
        },
        fmt=plistlib.FMT_XML,
    )


def icon(size: int) -> bytes:
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    pixels = bytearray()
    for y in range(size):
        pixels.append(0)
        for x in range(size):
            u, v = (x + 0.5) / size, (y + 0.5) / size
            rgb = (16, 20, 25)
            if (u - 0.682) ** 2 + (v - 0.31) ** 2 < 0.107**2:
                rgb = (255, 190, 102)
            if 0.244 + 1.53 * abs(u - 0.43) < v < 0.751:
                rgb = (245, 242, 234) if u < 0.43 else (173, 183, 193)
            if 0.48 + 1.33 * abs(u - 0.68) < v < 0.751:
                rgb = (114, 224, 175)
            pixels.extend(rgb)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes(pixels)))
        + chunk(b"IEND", b"")
    )


def _file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 16), b""):
            h.update(block)
    return h.hexdigest()


def _parse_depfile(path: Path) -> list[str]:
    text = path.read_text(encoding="utf-8", errors="replace").replace("\\\r\n", " ").replace("\\\n", " ")
    colon = text.find(": ")
    if colon < 0:
        return []
    raw = text[colon + 2 :].strip()
    return [t.replace(r"\ ", " ") for t in re.findall(r"(?:\\ |[^\s])+", raw) if t]


def _clang_version(clang: Path) -> str:
    return subprocess.check_output([str(clang), "--version"], text=True, encoding="utf-8").splitlines()[0].strip()


def _compile_cached(cmd: list[str], out: Path, obj_name: str, clang_ver: str, obj_cache: Path | None) -> bool:
    obj_path = out / obj_name
    if obj_cache is None:
        subprocess.run(cmd, check=True, cwd=out)
        return False

    out_str = str(out.resolve()).lower()
    norm_cmd = [str(a).replace(str(out), "<OUT>") for a in cmd]
    slot_key = hashlib.sha256(
        (f"{CACHE_SCHEMA}\n{clang_ver}\n{obj_name}\n" + "\0".join(norm_cmd)).encode("utf-8")
    ).hexdigest()[:24]
    cached_o = obj_cache / f"{slot_key}.o"
    cached_m = obj_cache / f"{slot_key}.json"

    if cached_o.is_file() and cached_m.is_file():
        try:
            deps = json.loads(cached_m.read_text(encoding="utf-8"))["deps"]
            hit = True
            for raw_p, want_hash in deps.items():
                p = (out / raw_p[4:]) if raw_p.startswith("OUT:") else Path(raw_p)
                if not p.is_file() or _file_sha256(p) != want_hash:
                    hit = False
                    break
            if hit:
                shutil.copy2(cached_o, obj_path)
                return True
        except (OSError, ValueError, KeyError):
            pass

    dep_file = out / (obj_name + ".d")
    subprocess.run([*cmd, "-MMD", "-MF", str(dep_file)], check=True, cwd=out)
    deps: dict[str, str] = {}
    if dep_file.is_file():
        for raw_d in _parse_depfile(dep_file):
            dp = Path(raw_d)
            dp = (out / dp).resolve() if not dp.is_absolute() else dp.resolve()
            if not dp.is_file():
                continue
            dp_str = str(dp)
            key_p = ("OUT:" + dp.relative_to(out.resolve()).as_posix()) if dp_str.lower().startswith(out_str + os.sep) else dp_str
            deps[key_p] = _file_sha256(dp)
    if deps:
        tmp_o = obj_cache / f"{slot_key}.{os.getpid()}.o"
        tmp_m = obj_cache / f"{slot_key}.{os.getpid()}.json"
        shutil.copy2(obj_path, tmp_o)
        tmp_m.write_text(json.dumps({"deps": deps}), encoding="utf-8")
        try:
            os.replace(tmp_o, cached_o)
            os.replace(tmp_m, cached_m)
        except OSError:
            tmp_o.unlink(missing_ok=True)
            tmp_m.unlink(missing_ok=True)
    return False


def _prepare_winmodule_tables(out: Path, clang: Path, use_cache: bool) -> bytes:
    """Build or load cached kernel32.inc + locale.inc for src/drm/winmodule.c."""
    key_src = (ROOT / "tools" / "winmodule.py").read_bytes() + _clang_version(clang).encode("utf-8")
    key = hashlib.sha256(key_src).hexdigest()[:16]
    cache_entry = config.CACHE_DIR / f"winmod-{key}"
    if use_cache and (cache_entry / "kernel32.inc").is_file() and (cache_entry / "locale.inc").is_file():
        shutil.copy2(cache_entry / "kernel32.inc", out / "kernel32.inc")
        shutil.copy2(cache_entry / "locale.inc", out / "locale.inc")
        return (cache_entry / "kernel32.bin").read_bytes()
    kernel = winmodule.emit_tables(out, clang)
    if use_cache:
        cache_entry.mkdir(parents=True, exist_ok=True)
        shutil.copy2(out / "kernel32.inc", cache_entry / "kernel32.inc")
        shutil.copy2(out / "locale.inc", cache_entry / "locale.inc")
        (cache_entry / "kernel32.bin").write_bytes(kernel)
    return kernel


def _prepare_aot_context(out: Path, archive_path: Path) -> AOTContext:
    """Verify AOT prerequisites, locate the movie controller, and stage specializations."""
    prefix = archive_path.with_name("scholar_symbols.h")
    darwin_hdrs = config.DARWIN_HDRS
    if not (darwin_hdrs / "pthread.h").exists():
        raise RuntimeError(
            "Install Darwin headers once: .venv\\Scripts\\python.exe -m pip install --no-deps --target build/aot-deps ziglang==0.14.1"
        )
    if not prefix.exists() or not archive_path.with_name("archive.opt").exists():
        raise RuntimeError("Rebuild ARM64 archive with: python tools/build_recomp.py --target ios --opt=-Os")
    if not all(p.is_file() for p in build_movie.LIBRARIES):
        build_movie.build()

    controller = config.GEN_DIR / "code_0017.c"
    if not controller.exists() or b"void F_1400fdcd0(CPU *c) {" not in controller.read_bytes():
        controller = next(
            p for p in sorted(config.GEN_DIR.glob("code_*.c"))
            if b"void F_1400fdcd0(CPU *c) {" in p.read_bytes()
        )
    text = controller.read_bytes()
    if not all(b"F_" + a + b"(c)" in text for a in _MOVIE_CALL_SITES):
        raise RuntimeError("New Game controller call sites changed. Check movie_calls.h.")

    staged_specs = recomp_stage.stage_all(
        config.GEN_DIR, out,
        (("ui", recomp_ui.stage), ("cam", recomp_camera.stage), ("input", recomp_input.stage)),
        exclude=(controller,),
    )
    movie_srcs = (config.SRC_IOS / "Prologue.c", config.SRC_IOS / "PrologueDecode.c")
    return AOTContext(archive_path, prefix, darwin_hdrs, controller, movie_srcs, staged_specs)


def _bundle_assets(fw: Path, aot: bool) -> tuple[dict[str, Path], dict[str, Path]]:
    notices = {
        "PeakSouls-LICENSE.txt": ROOT / "LICENSE",
        "Third-party-notices.txt": ROOT / "THIRD_PARTY.md",
        "Recomp-Framework-LICENSE.txt": fw / "LICENSE",
        "Cinzel-OFL.txt": config.FONTS_DIR / "Cinzel-OFL.txt",
        "EBGaramond-OFL.txt": config.FONTS_DIR / "EBGaramond-OFL.txt",
    }
    if aot:
        notices["FFmpeg-COPYING.LGPLv2.1.txt"] = build_movie.SRC / "COPYING.LGPLv2.1"
        notices["vgmstream-COPYING.txt"] = ROOT / "third_party/audio/coding/COPYING"
    fonts = {
        "Cinzel.ttf": config.FONTS_DIR / "Cinzel.ttf",
        "EBGaramond.ttf": config.FONTS_DIR / "EBGaramond.ttf",
    }
    return notices, fonts


def _compute_revision(out: Path, aot_ctx: AOTContext | None, notices: dict[str, Path], fonts: dict[str, Path], cpu: str) -> str:
    inputs: list[Path] = [
        Path(__file__),
        Path(config.__file__),
        *config.DRM_SRCS,
        config.SRC_DRM / "steam_vzip.c", *depot_codec.sources(),
        *sorted(config.SRC_DRM.glob("*.h")),
        *config.IOS_SHELL_SRCS,
        *sorted(config.SRC_IOS.glob("*.h")),
        out / "kernel32.inc",
        out / "locale.inc",
    ]
    if aot_ctx is not None:
        inputs += [
            Path(recomp_stage.__file__),
            Path(recomp_ui.__file__),
            Path(recomp_camera.__file__),
            Path(recomp_input.__file__),
            *[src for units in aot_ctx.staged_specs.values() for src in units.values()],
            aot_ctx.controller, *aot_ctx.movie_srcs, *build_movie.LIBRARIES, Path(build_movie.__file__),
            *config.RECOMP_IOS_SRCS, *sorted(config.SRC_RECOMP.glob("*.h")),
            *config.AUDIO_SRCS, *sorted(config.SRC_AUDIO.glob("*.h")),
            *config.GFX_SRCS, *sorted(config.SRC_GRAPHICS.glob("*.h")),
            *config.METAL_SRCS, config.AUDIO_OUT_SRC,
            aot_ctx.prefix, aot_ctx.archive,
        ]
    inputs.extend(notices.values())
    inputs.extend(fonts.values())

    stamp = f"{DEVICE_TEST}/{BUNDLE_VERSION}/{int(aot_ctx is not None)}/{cpu}/".encode("ascii")
    digest = hashlib.sha256(stamp)
    for f in inputs:
        with f.open("rb") as fp:
            while chunk := fp.read(1 << 20):
                digest.update(chunk)
    return digest.hexdigest()[:8].upper()


def _plan_compile_jobs(
    out: Path, clang: Path, fw: Path, aot_ctx: AOTContext | None, cpu: str
) -> tuple[list[tuple[str, list[str]]], list[str], list[str]]:
    base_flags = [
        str(clang),
        "-target", config.TARGET_IOS,
        f"-mcpu={cpu}",
        "-ffreestanding",
        "-fblocks",
        "-Oz",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-std=gnu11",
        f"-I{config.SRC_DRM}",
        f"-I{config.SRC_GRAPHICS}",
        f"-I{config.SRC_AUDIO}",
        f"-I{config.SRC_IOS}",
        "-I.",
    ]
    if aot_ctx is not None:
        base_flags += ["-DPS_AOT=1", f"-I{config.SRC_RECOMP}"]

    jobs: list[tuple[str, list[str]]] = []
    objs: list[str] = []

    # Only the standalone decoder needs these C library declarations.
    shim = out / "lzma-headers"
    shim.mkdir()
    (shim / "errno.h").write_text("/* Only unused 7zTypes macros reference errno. */\n")
    (shim / "string.h").write_text("#include <stddef.h>\nvoid *memcpy(void *,const void *,size_t);\n")
    for src in (config.SRC_DRM / "steam_vzip.c", depot_codec.DIR / "LzmaDec.c"):
        obj = f"{src.stem}.o"
        jobs.append((obj, [*base_flags, "-O3", f"-I{depot_codec.DIR}", f"-I{shim}", "-c", str(src), "-o", obj]))
        objs.append(obj)

    for src in config.DRM_SRCS:
        obj = f"{src.stem}.o"
        opt = ["-O3"] if src.stem == "x64_interp" else []
        jobs.append((obj, [*base_flags, *opt, "-c", str(src), "-o", obj]))
        objs.append(obj)

    for src in config.IOS_SHELL_SRCS:
        obj = f"{src.stem}.o"
        jobs.append((obj, [*base_flags, "-fobjc-arc", f'-DPS_DEVICE_TEST="{DEVICE_TEST}"', "-c", str(src), "-o", obj]))
        objs.append(obj)

    link_extra: list[str] = []
    if aot_ctx is not None:
        fw_rt = fw / "win64" / "runtime"
        native_flags = [
            str(clang), "-target", config.TARGET_IOS, f"-mcpu={cpu}", "-DRT_RELAX_FP",
            "-isystem", str(aot_ctx.darwin_hdrs), "-std=gnu11", "-O2", "-fno-math-errno", "-flto=thin",
            f"-I{config.SRC_GRAPHICS}", f"-I{config.SRC_RECOMP}", f"-I{fw_rt}", f"-I{config.GEN_DIR}",
            "-include", str(aot_ctx.prefix),
        ]
        for src in config.RECOMP_IOS_SRCS:
            obj = f"{src.stem}.o"
            jobs.append((obj, [*native_flags, "-c", str(src), "-o", obj]))
            link_extra.append(obj)

        audio_flags = [
            str(clang), "-target", config.TARGET_IOS, f"-mcpu={cpu}",
            "-isystem", str(aot_ctx.darwin_hdrs), "-std=gnu11", "-O3", "-fno-math-errno", "-flto=thin", "-DNDEBUG",
            f"-I{config.SRC_AUDIO}",
        ]
        for src in config.AUDIO_SRCS:
            obj = f"{src.stem}.o"
            jobs.append((obj, [*audio_flags, "-c", str(src), "-o", obj]))
            link_extra.append(obj)
        for src in aot_ctx.movie_srcs:
            obj = f"{src.stem}.o"
            jobs.append((obj, [*audio_flags, f"-I{build_movie.OBJ}", f"-I{build_movie.SRC}", "-c", str(src), "-o", obj]))
            link_extra.append(obj)

        # Specialized translation units resolve ahead of the stock archive,
        # keeping the original guest function table and IDs intact.
        spec_flags = [
            str(clang), "-target", config.TARGET_IOS, f"-mcpu={cpu}", *config.AOT_SAFE_FLAGS,
            "-ffreestanding", "-std=gnu11", "-O2", "-include", str(aot_ctx.prefix),
            f"-I{aot_ctx.archive.parent / 'headers'}", f"-I{fw_rt}", f"-I{config.GEN_DIR}",
        ]
        jobs.append((
            "movie_controller.o",
            [*spec_flags, "-include", str(config.SRC_RECOMP / "movie_calls.h"),
             "-c", str(aot_ctx.controller), "-o", "movie_controller.o"],
        ))
        link_extra.extend(("movie_controller.o", *map(str, build_movie.LIBRARIES)))
        for tag, units in aot_ctx.staged_specs.items():
            for source in units.values():
                obj = f"{tag}_{source.stem}.o"
                jobs.append((obj, [*spec_flags, f"-I{config.SRC_RECOMP}", "-c", str(source), "-o", obj]))
                link_extra.append(obj)

        for src in config.GFX_SRCS:
            obj = f"{src.stem}.o"
            jobs.append((obj, [*base_flags, "-O2", "-fno-math-errno", "-flto=thin", "-c", str(src), "-o", obj]))
            link_extra.append(obj)
        for msrc in (*config.METAL_SRCS, config.AUDIO_OUT_SRC):
            m_obj = f"{msrc.stem}.o"
            jobs.append((m_obj, [*base_flags, "-O2", "-fno-math-errno", "-flto=thin", "-fobjc-arc", "-c", str(msrc), "-o", m_obj]))
            link_extra.append(m_obj)
        # Keep local symbols for crash symbolication without bloating dyld's export trie.
        link_extra.extend(("-unexported_symbol", "_PSAOT_F_*", str(aot_ctx.archive)))

    return jobs, objs, link_extra


def _compile_objects(jobs: list[tuple[str, list[str]]], out: Path, clang: Path, use_cache: bool) -> None:
    obj_cache = (config.CACHE_DIR / "obj") if use_cache else None
    if obj_cache is not None:
        obj_cache.mkdir(parents=True, exist_ok=True)
    clang_ver = _clang_version(clang)
    workers = min(12, max(1, os.cpu_count() or 4))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        hits = list(pool.map(lambda j: _compile_cached(j[1], out, j[0], clang_ver, obj_cache), jobs))
    if use_cache:
        print(f"CACHE objects {sum(hits)}/{len(hits)} hits ({len(hits) - sum(hits)} compiled)", flush=True)


def _link_executable(linker: Path, out: Path, objs: list[str], link_extra: list[str]) -> bytes:
    subprocess.run(
        [
            str(linker),
            "-arch", "arm64",
            "-platform_version", "ios", "18.0", "26.0",
            "-dead_strip",
            "-no_adhoc_codesign",
            "-fixup_chains",
            "-headerpad", "0x1000",
            "-o", config.APP_NAME,
            *objs,
            *link_extra,
            *write_tbds(out),
        ],
        cwd=out,
        check=True,
    )
    return (out / config.APP_NAME).read_bytes()


def _verify_executable(exe_bytes: bytes, kernel: bytes, aot: bool) -> int:
    app = lief.MachO.parse(exe_bytes)
    executable = app.at(0)
    if (
        executable.header.file_type.name != "EXECUTE"
        or executable.header.cpu_type.name != "ARM64"
        or executable.build_version.platform.name != "IOS"
        or executable.has_code_signature
    ):
        raise RuntimeError("Expected an unsigned arm64 iPhoneOS executable")

    for sym in _REQUIRED_IOS_SYMS:
        if not executable.has_symbol(sym):
            raise RuntimeError(f"Missing required iOS symbol {sym}")

    pos = executable.get_symbol("_PSKernelImage").value
    linked_kernel = bytes(executable.get_content_from_virtual_address(pos, len(kernel)))
    if linked_kernel != kernel:
        raise RuntimeError("Linked guest Win32 module image differs from generated table")

    if not aot:
        return 0

    translated_count = sum(s.name.startswith("_PSAOT_F_") for s in executable.symbols)
    tbl = executable.get_symbol("_ngfuncs")
    count = int.from_bytes(bytes(executable.get_content_from_virtual_address(tbl.value, 4)), "little")
    if not count or count != translated_count:
        raise RuntimeError(f"Scholar function table mismatch ({count} vs {translated_count})")
    for sym in _REQUIRED_AOT_SYMS:
        impl = executable.get_symbol(sym)
        if not impl or not impl.value or (impl.description & 0x80):
            raise RuntimeError(f"Missing strong ARM64 implementation for {sym}")
    print(f"PASS  {count:,} compiled Scholar ARM64 functions and core guest services", flush=True)
    return translated_count


def _package_and_verify_ipa(
    out: Path, revision: str, exe_bytes: bytes, fonts: dict[str, Path], notices: dict[str, Path]
) -> Path:
    contents = {
        config.APP_NAME: exe_bytes,
        "Info.plist": manifest(revision),
        "Peak60@2x.png": icon(120),
        "Peak60@3x.png": icon(180),
        **{name: path.read_bytes() for name, path in fonts.items()},
        **{name: path.read_bytes() for name, path in notices.items()},
    }
    ipa_tmp = out / f"{config.APP_NAME}.ipa"
    with zipfile.ZipFile(ipa_tmp, "w", compression=zipfile.ZIP_DEFLATED) as z:
        for name, content in contents.items():
            entry = zipfile.ZipInfo(PREFIX + name)
            entry.create_system = 3
            entry.external_attr = (0o100755 if name == config.APP_NAME else 0o100644) << 16
            z.writestr(entry, content, compress_type=zipfile.ZIP_DEFLATED)

    with zipfile.ZipFile(ipa_tmp) as z:
        info = plistlib.loads(z.read(PREFIX + "Info.plist"))
        if (
            z.testzip()
            or info["PSBuild"] != revision
            or not info.get("UIFileSharingEnabled")
            or not info.get("LSSupportsOpeningDocumentsInPlace")
            or z.read(PREFIX + info["CFBundleExecutable"]) != exe_bytes
            or sorted(z.namelist()) != sorted(PREFIX + n for n in contents)
            or any(n.lower().endswith(_FORBIDDEN_IPA_EXTS) for n in z.namelist())
        ):
            raise RuntimeError("IPA validation failed")
    print("PASS  IPA contents, unsigned ARM64 Mach-O, and entry points", flush=True)
    return ipa_tmp


def _publish_ipa(ipa_tmp: Path, revision: str, aot_ctx: AOTContext | None, translated_count: int, cpu: str) -> None:
    package = config.BUILD / f"{config.APP_NAME}-{revision}.ipa"
    ipa_bytes = ipa_tmp.read_bytes()
    digest = hashlib.sha256(ipa_bytes).hexdigest()
    if package.exists() and hashlib.sha256(package.read_bytes()).hexdigest() != digest:
        raise RuntimeError("Same build ID produced different bytes; existing IPA preserved.")

    record = {
        "build": revision,
        "sha256": digest,
        "device_test": DEVICE_TEST,
        "cpu": cpu,
        "aot": {"enabled": aot_ctx is not None},
    }
    if aot_ctx is not None:
        record["aot"].update(
            {
                "functions": translated_count,
                "guest_stack": 8 * 1024 * 1024,
                "host_stack": 16 * 1024 * 1024,
                "entry": "verified x64 SteamStub handoff to ARM64 CRT",
                "optimization": aot_ctx.archive.with_name("archive.opt").read_text(encoding="ascii").strip(),
                "renderer": "Metal",
                "game_network": "offline",
            }
        )
    if not package.exists():
        ipa_tmp.replace(package)
    (config.BUILD / "latest.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    print(f"UNSIGNED  {package}  |  build {revision}  |  {len(ipa_bytes) / (1024*1024):.1f} MiB", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--test-only", action="store_true", help="Verify and discard the temporary IPA.")
    parser.add_argument("--no-cache", action="store_true", help="Ignore build/.cache and rebuild objects from scratch.")
    parser.add_argument("--no-aot", action="store_true", help="Build diagnostics/launcher IPA without libscholar_arm64.a.")
    parser.add_argument("--cpu", choices=config.IOS_CPUS, default=None, help="Target Apple Silicon -mcpu (default: PEAKSOULS_IOS_CPU, archive.opt, or apple-a12).")
    parser.add_argument("--framework", type=Path, default=config.FW)
    parser.add_argument("--clang", type=Path, default=config.find_clang(require_lld=True) or Path(r"C:\Program Files\LLVM\bin\clang.exe"))
    args = parser.parse_args()

    fw, clang = args.framework.resolve(), args.clang.resolve()
    linker = clang.with_name("ld64.lld.exe")
    use_cache = not args.no_cache
    archive_path = config.AOT_ARCHIVE
    aot = (not args.no_aot) and archive_path.is_file()

    config.BUILD.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ios-", dir=config.BUILD) as tmp:
        out = Path(tmp)
        kernel = _prepare_winmodule_tables(out, clang, use_cache)
        aot_ctx = _prepare_aot_context(out, archive_path) if aot else None
        archive_opt = aot_ctx.archive.with_name("archive.opt").read_text(encoding="ascii") if aot_ctx is not None else None
        cpu = config.resolve_ios_cpu(args.cpu, archive_opt=archive_opt)
        notices, fonts = _bundle_assets(fw, aot)
        revision = _compute_revision(out, aot_ctx, notices, fonts, cpu)
        (out / "build_id.h").write_text(f'#define BUILD_ID "{revision}"\n', encoding="utf-8")

        jobs, objs, link_extra = _plan_compile_jobs(out, clang, fw, aot_ctx, cpu)
        _compile_objects(jobs, out, clang, use_cache)
        exe_bytes = _link_executable(linker, out, objs, link_extra)
        translated_count = _verify_executable(exe_bytes, kernel, aot)
        ipa_tmp = _package_and_verify_ipa(out, revision, exe_bytes, fonts, notices)

        if args.test_only:
            print(f"PASS  Build {revision} ({cpu}) verified (test-only; no IPA written).")
            return 0
        _publish_ipa(ipa_tmp, revision, aot_ctx, translated_count, cpu)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
