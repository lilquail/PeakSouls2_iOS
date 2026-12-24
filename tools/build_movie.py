"""Build the framework's pinned FFmpeg subset for iPhone with Windows LLVM and Git Bash."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tools import config

OUT = config.BUILD / "movie-deps"
SRC = OUT / "src"
OBJ = OUT / "ios"
LIBRARIES = tuple(OBJ / name / (name + ".a") for name in
                  ("libavformat", "libavcodec", "libswresample", "libavutil"))
PIN = "3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587"


def run_logged(cmd, env, name):
    path = OBJ / name
    with path.open("wb") as log:
        proc = subprocess.run(cmd, cwd=OBJ, env=env, stdout=log, stderr=subprocess.STDOUT)
    if proc.returncode:
        raise RuntimeError(f"See {path}\n{path.read_text(errors='replace')[-1400:]}")


def build():
    ff = config.FW / "third_party/ffmpeg"
    cc = config.find_clang(True)
    make = OUT / "bin/make.exe"
    git = Path(shutil.which("git") or "").resolve().parent.parent / "usr/bin"
    if not cc or not (git / "dash.exe").exists() or not (config.DARWIN_HDRS / "pthread.h").exists():
        raise RuntimeError("Movie build needs LLVM, Git for Windows and the iOS build's Darwin headers")
    if not make.exists():
        raise RuntimeError("Run python -m pip install --no-deps --target build/movie-deps gnumake==4.4.1")
    if not (ff / "configure").exists():
        raise RuntimeError("Run git -C third_party/recomp-framework submodule update --init --depth 1 -- third_party/ffmpeg")
    if subprocess.check_output(["git", "-C", ff, "rev-parse", "HEAD"], text=True).strip() != PIN:
        raise RuntimeError("Unexpected FFmpeg revision. Update the framework submodule first.")
    OBJ.mkdir(exist_ok=True, parents=True)
    if not (SRC / "configure").exists():
        # Keep LF sources even with core.autocrlf on the Windows checkout.
        SRC.mkdir(exist_ok=True)
        with (OUT / "source.tar").open("wb") as f:
            subprocess.run(["git", "-C", ff, "-c", "core.autocrlf=false", "archive", PIN], stdout=f, check=True)
        subprocess.run(["tar", "-xf", OUT / "source.tar", "-C", SRC], check=True)

    paths = os.pathsep.join(map(str, [cc.parent, git, make.parent, os.environ["PATH"]]))
    env = dict(os.environ, PATH=paths, LC_ALL="C", MSYSTEM="MINGW64", MSYS2_ARG_CONV_EXCL="--extra-")
    # Only the SDK-free configure probes use dynamic lookup. build_ios.py
    # links against explicit system symbols and rejects unresolved references.
    flags = [
        "--host-cc=clang", "--arch=aarch64", "--target-os=darwin", "--enable-cross-compile",
        "--cc=clang", "--ld=clang", "--ar=llvm-ar", "--ranlib=llvm-ranlib", "--nm=llvm-nm",
        "--disable-programs", "--disable-doc", "--disable-debug", "--enable-small",
        "--disable-network", "--disable-autodetect", "--disable-everything",
        "--disable-avdevice", "--disable-avfilter", "--disable-swscale", "--disable-postproc",
        "--disable-asm", "--disable-pthreads", "--disable-iconv", "--disable-securetransport",
        "--disable-videotoolbox", "--disable-audiotoolbox", "--disable-coreimage",
        "--disable-appkit", "--disable-metal", "--enable-decoder=wmv3,wmapro",
        "--enable-demuxer=asf", "--enable-parser=vc1", "--enable-swresample",
        "--enable-static", "--disable-shared", "--disable-symver", "--enable-pic",
        "--extra-cflags=-target arm64-apple-ios18.0 -mcpu=apple-a12 -isystem ../../aot-deps/ziglang/lib/libc/include/any-macos-any",
        "--extra-ldflags=-target arm64-apple-ios18.0 -fuse-ld=lld -nostdlib -Wl,-undefined,dynamic_lookup",
    ]
    mk = OBJ / "ffbuild/config.mak"
    cfg = OBJ / "config.h"
    if not (mk.exists() and cfg.exists() and (OBJ / "config_components.h").exists()):
        print("Configuring ARM64 movie decoder...", flush=True)
        run_logged([git / "dash.exe", "../src/configure", *flags], env, "conf.log")
    # gethrtime is a false positive of the SDK-free configure probes.
    for file, old, new in ((cfg, "#define HAVE_GETHRTIME 1", "#define HAVE_GETHRTIME 0"),
                           (mk, " -Oz ", " -O2 ")):
        data = file.read_text()
        if old in data:
            file.write_text(data.replace(old, new), newline="\n")
    print("Building ARM64 movie decoder...", flush=True)
    run_logged([make, "-f", "../src/Makefile", "SRC_PATH=../src", "SRC_LINK=../src", "SHELL=sh.exe",
                "V=1", "-j8", *(p.relative_to(OBJ).as_posix() for p in LIBRARIES)], env, "build.log")


if __name__ == "__main__":
    build()
