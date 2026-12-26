"""PeakSouls Windows development CLI. Bootstrapping uses only the standard library."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from tools.config import AOT_OPT_CHOICES, AOT_OPT_DEFAULT, BUILD, FW as FRAMEWORK, IOS_CPUS, ROOT, find_clang
from tools import depot_codec

ENV = ROOT / ".venv"
PY = ENV / "Scripts" / "python.exe"
REQUIREMENTS = ROOT / "requirements.txt"
ORIGIN = "https://github.com/NightSightProductions/Recomp-Framework.git"
REV = "71aa9fae79a0b9bcdca6d847e604cc7819c933ec"
VGMSTREAM = "https://github.com/vgmstream/vgmstream.git"
VGM_REV = "cd98dc3337de202a7bf641a3e6e718546f1ecb99"
CODEBOOK_DIR = ROOT / "third_party/audio/coding"
CODEBOOK = Path("libs/vorbis_codebooks_fsb.h")
CODEBOOK_SHA256 = "f1e7a8c46de6babd0ed577bde0a13e8b7dab68dd9fd3082188b78dbc8057e752"


def output(*cmd):
    return subprocess.check_output(cmd, cwd=ROOT, text=True, encoding="utf-8").strip()


def run(*cmd):
    subprocess.run(cmd, cwd=ROOT, check=True)


def check_framework():
    if not (FRAMEWORK / ".git").exists():
        raise RuntimeError(f"Missing checkout at {FRAMEWORK}. Run: python peak.py setup")
    if output("git", "-C", FRAMEWORK, "rev-parse", "HEAD") != REV:
        raise RuntimeError(f"Expected Recomp-Framework at {REV}. Existing checkout left untouched.")
    if output("git", "-C", FRAMEWORK, "status", "--porcelain", "--untracked-files=no"):
        raise RuntimeError("Pinned Recomp-Framework checkout has local edits.")


def check_codebooks(folder=CODEBOOK_DIR):
    header = folder / CODEBOOK
    if not header.is_file() or not (folder / "COPYING").is_file():
        raise RuntimeError(f"Missing audio dependency in {folder}. Run python peak.py setup.")
    if hashlib.sha256(header.read_bytes()).hexdigest() != CODEBOOK_SHA256:
        raise RuntimeError(f"Unexpected audio header at {header}. Existing files left untouched.")


def setup_codebooks():
    # Keep upstream's FSB table out of the source distribution. Install only
    # the verified header and its upstream notice from a shallow checkout.
    if CODEBOOK_DIR.exists():
        check_codebooks()
        return
    with tempfile.TemporaryDirectory(dir=CODEBOOK_DIR.parent) as tmp:
        source = Path(tmp) / "vgmstream"
        run("git", "init", "--quiet", source)
        run("git", "-C", source, "remote", "add", "origin", VGMSTREAM)
        run("git", "-C", source, "fetch", "--quiet", "--depth=1", "--no-tags", "origin", VGM_REV)
        run("git", "-C", source, "-c", "core.autocrlf=false", "checkout", "--quiet",
            VGM_REV, "--", "COPYING", "src/coding/" + CODEBOOK.as_posix())
        coding = source / "src/coding"
        shutil.copyfile(source / "COPYING", coding / "COPYING")
        check_codebooks(coding)
        coding.rename(CODEBOOK_DIR)


def setup():
    FRAMEWORK.parent.mkdir(parents=True, exist_ok=True)
    if not FRAMEWORK.exists():
        with tempfile.TemporaryDirectory(dir=FRAMEWORK.parent) as tmp:
            dest = Path(tmp) / "recomp-framework"
            run("git", "init", "--quiet", dest)
            run("git", "-C", dest, "remote", "add", "origin", ORIGIN)
            run("git", "-C", dest, "fetch", "--depth=1", "--no-tags", "origin", REV)
            run("git", "-C", dest, "checkout", "--quiet", "--detach", REV)
            dest.rename(FRAMEWORK)
    check_framework()
    setup_codebooks()
    depot_codec.sources(install=True)
    if not PY.exists():
        run(sys.executable, "-m", "venv", ENV)
    run(
        PY, "-m", "pip", "install", "--disable-pip-version-check", "--no-input",
        "--only-binary=:all:", "-r", REQUIREMENTS,
    )
    run(PY, "-m", "pip", "check")


def environment():
    if not PY.is_file():
        raise RuntimeError("Missing Python environment (.venv). Run: python peak.py setup")
    versions = json.loads(
        output(
            PY, "-I", "-c",
            "from importlib.metadata import distributions; import json; "
            "print(json.dumps({d.name.lower():d.version for d in distributions()}))",
        )
    )
    for entry in REQUIREMENTS.read_text(encoding="utf-8").splitlines():
        entry = entry.strip()
        if not entry or entry.startswith("#"):
            continue
        name, desired = entry.split("==")
        if versions.get(name) != desired:
            raise RuntimeError(f"Expected {entry}. Run: python peak.py setup")


def toolchain():
    clang = find_clang(require_lld=True)
    if not clang:
        raise RuntimeError("Set PEAKSOULS_LLVM to the LLVM bin directory with clang.exe and ld64.lld.exe.")
    if "aarch64" not in output(clang, "--print-targets"):
        raise RuntimeError("LLVM needs the AArch64 target. Check PEAKSOULS_LLVM.")
    print(output(clang, "--version").splitlines()[0], flush=True)
    return clang


def run_unittests():
    """Run all tests/test_*.py modules in parallel subprocesses."""
    test_files = sorted((ROOT / "tests").glob("test_*.py"))
    modules = [".".join(p.relative_to(ROOT).with_suffix("").parts) for p in test_files]

    def _run_one(mod):
        r = subprocess.run(
            [PY, "-B", "-m", "unittest", mod],
            cwd=ROOT,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        return mod, r.returncode, r.stdout, r.stderr

    workers = min(8, max(1, os.cpu_count() or 4))
    failed = []
    with ThreadPoolExecutor(max_workers=workers) as pool:
        for mod, rc, out, err in pool.map(_run_one, modules):
            if rc != 0:
                failed.append((mod, out, err))
    if failed:
        for mod, out, err in failed:
            print(f"FAIL  {mod}\n{out}{err}", flush=True)
        raise RuntimeError(f"{len(failed)} unit test module(s) failed.")
    print(f"PASS  {len(modules)} unit test modules (parallel)", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("setup", help="Fetch pinned framework, audio table, SteamPipe decoder and Python dependencies.")
    commands.add_parser("doctor", help="Check LLVM toolchain, Python .venv, and pinned framework.")
    commands.add_parser("test", help="Run all unit tests and verify iOS link without writing an IPA.")

    recomp_cmd = commands.add_parser("recomp", help="Generate C from DarkSoulsII.exe and run Arxan cave closure.")
    recomp_cmd.add_argument("folder", nargs="?", default=os.getenv("PEAKSOULS_GAME"))

    build_cmd = commands.add_parser("build", help="Run tests and build the Windows runner or unsigned iOS IPA.")
    build_cmd.add_argument("--fast", action="store_true", help="Skip unit tests for fast iOS iteration.")
    build_cmd.add_argument("--no-cache", action="store_true", help="Ignore build/.cache and rebuild objects.")
    build_cmd.add_argument("--windows", action="store_true", help="Build native Windows runner build/recomp/windows/scholar_recomp.exe.")
    build_cmd.add_argument("--debug", action="store_true", help="Emit CodeView PDB symbols when building the Windows runner.")
    build_cmd.add_argument("--aot", action="store_true", help="Rebuild build/recomp/ios/libscholar_arm64.a before packaging the IPA.")
    build_cmd.add_argument("--opt", choices=AOT_OPT_CHOICES, default=AOT_OPT_DEFAULT, help="Optimization level for --aot (default: -O2).")
    build_cmd.add_argument("--cpu", choices=IOS_CPUS, default=None, help="Target Apple Silicon -mcpu for iOS builds (default: PEAKSOULS_IOS_CPU, archive.opt, or apple-a12).")
    build_cmd.add_argument("--no-aot", action="store_true", help="Build launcher/diagnostics IPA without libscholar_arm64.a.")

    run_cmd = commands.add_parser("run", help="Incrementally build and launch the Windows bring-up runner.")
    run_cmd.add_argument("folder", nargs="?", default=os.getenv("PEAKSOULS_GAME"))
    run_cmd.add_argument("--frames", type=int, default=0, help="Exit cleanly after N presents.")
    run_cmd.add_argument("--press", help="Timed gamepad script, e.g. 920:A,1040:Down,1080:A.")
    run_cmd.add_argument("--saves", help="Writable save root directory.")
    run_cmd.add_argument("--fresh-save", action="store_true", help="Use a clean temporary save folder for this run.")
    run_cmd.add_argument("--audio", action="store_true", help="Enable live Windows waveOut audio playback.")
    run_cmd.add_argument("--trace-audio", action="store_true", help="Log FMOD bank loads and Event::start calls.")
    run_cmd.add_argument("--sample", action="store_true", help="Sample main thread PC/stack every 1s for 6s.")
    run_cmd.add_argument("--debug", action="store_true", help="Build Windows runner with CodeView PDB line info.")
    run_cmd.add_argument("--no-build", action="store_true", help="Skip incremental rebuild and launch existing runner.")

    dev = commands.add_parser("dev", help="Build, watch for edits and serve the phone install page until Ctrl+C.")
    dev.add_argument("--fast", action="store_true", help="Skip unit tests for fast iPhone rebuilds.")
    dev.add_argument("--ip", help="Private IPv4 interface if more than one network is active.")
    dev.add_argument("--vpn-peer", metavar="PHONE_IP", help="Allow one private IPv4 address over your home VPN.")
    dev.add_argument("--minutes", type=int, default=0, choices=range(121), metavar="0..120")
    dev.add_argument("--no-open", action="store_true")
    dev.add_argument("--no-watch", action="store_true")
    dev.add_argument("--local", action="store_true")

    commands.add_parser("last", help="Print the latest phone summary saved by the dev session.")
    crash = commands.add_parser("crash", help="Summarize a local PeakSoulsProbe .ips crash report.")
    crash.add_argument("report", type=Path)
    crash.add_argument("--brief", action="store_true", help="Show compact phone-style summary instead of full trace/registers.")

    share = commands.add_parser("share", help="Serve only the latest verified IPA on your private LAN.")
    share.add_argument("--ip")
    share.add_argument("--minutes", type=int, default=15, choices=range(1, 61), metavar="1..60")
    share.add_argument("--no-open", action="store_true")

    audit = commands.add_parser("audit", help="Translate and audit all DXBC shaders in a local Game folder.")
    audit.add_argument("folder", nargs="?", default=os.getenv("PEAKSOULS_GAME"))

    args = parser.parse_args()
    if os.name != "nt":
        raise RuntimeError("Run these commands from Windows x64.")

    if args.action == "last":
        reports = list((BUILD / "reports").glob("*.txt"))
        if not reports:
            raise RuntimeError("No phone summaries yet. Start: python peak.py dev")
        report = max(reports, key=lambda p: p.stat().st_mtime_ns)
        with report.open(encoding="utf-8") as summary:
            print(summary.read(3072).rstrip())
        return

    if args.action == "dev" and PY.is_file() and Path(sys.executable) != PY:
        raise SystemExit(subprocess.call([PY, "-B", ROOT / "peak.py", *sys.argv[1:]], cwd=ROOT))

    if args.action == "setup":
        setup()
    environment()

    if args.action == "dev":
        from tools.dev import serve
        serve(args)
        return
    if args.action == "crash":
        crash_args = [PY, "-B", ROOT / "tools/crash.py"]
        if args.brief:
            crash_args.append("--brief")
        crash_args.append(args.report.resolve())
        raise SystemExit(subprocess.call(crash_args))
    if args.action == "share":
        params = ["--minutes", str(args.minutes)]
        if args.ip:
            params += ["--ip", args.ip]
        if args.no_open:
            params += ["--no-open"]
        run(PY, "-B", ROOT / "tools/share.py", *params)
        return
    if args.action == "audit":
        if not args.folder or not (Path(args.folder) / "DarkSoulsII.exe").is_file():
            raise RuntimeError("Pass the Game folder containing DarkSoulsII.exe or set PEAKSOULS_GAME.")
        run(PY, "-B", ROOT / "tools/audit_scholar_shaders.py", Path(args.folder).resolve())
        return

    check_framework()
    check_codebooks()
    clang = toolchain()
    if args.action in ("doctor", "setup"):
        depot_codec.sources()
        print(f"Ready  |  {output(PY, '--version')}  |  Recomp-Framework {REV[:8]}")
        return

    if args.action == "recomp":
        extra = ["--image", str(Path(args.folder).resolve() / "DarkSoulsII.exe")] if args.folder else []
        run(PY, "-B", ROOT / "tools/recomp_scholar.py", *extra)
        run(PY, "-B", ROOT / "tools/recomp_caves.py", *extra)
        return

    if args.action == "build" and args.windows:
        if not args.fast:
            run_unittests()
        extra = ["--debug"] if args.debug else []
        run(PY, "-B", ROOT / "tools/build_recomp.py", "--target", "windows", *extra)
        return

    if args.action == "run":
        if not args.no_build:
            extra = ["--debug"] if args.debug else []
            run(PY, "-B", ROOT / "tools/build_recomp.py", "--target", "windows", *extra)
        exe = BUILD / "recomp" / "windows" / "scholar_recomp.exe"
        if not exe.is_file():
            raise RuntimeError(f"Missing {exe}. Run without --no-build first.")
        cmd = [str(exe)]
        if args.frames > 0:
            cmd += ["--frames", str(args.frames)]
        if args.press:
            cmd += ["--press", args.press]
        if args.audio:
            cmd.append("--audio")
        if args.trace_audio:
            cmd.append("--trace-audio")
        if args.sample:
            cmd.append("--sample")
        if args.folder:
            cmd += ["--game", str(Path(args.folder).resolve())]
        if args.fresh_save:
            with tempfile.TemporaryDirectory(prefix="peaksouls-saves-") as tmp_saves:
                rc = subprocess.call([*cmd, "--saves", tmp_saves], cwd=ROOT)
            raise SystemExit(rc)
        if args.saves:
            cmd += ["--saves", str(Path(args.saves).resolve())]
        raise SystemExit(subprocess.call(cmd, cwd=ROOT))

    if args.action == "build" and args.aot:
        aot_cmd = [PY, "-B", ROOT / "tools/build_recomp.py", "--target", "ios", f"--opt={args.opt}"]
        if args.cpu:
            aot_cmd.append(f"--cpu={args.cpu}")
        run(*aot_cmd)

    fast = getattr(args, "fast", False)
    if not fast:
        run_unittests()

    flags = ["--test-only"] if args.action == "test" else []
    if getattr(args, "no_cache", False):
        flags.append("--no-cache")
    if getattr(args, "no_aot", False):
        flags.append("--no-aot")
    if getattr(args, "cpu", None):
        flags.append(f"--cpu={args.cpu}")
    run(PY, "-B", ROOT / "tools/build_ios.py", "--framework", FRAMEWORK, "--clang", clang, *flags)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"PeakSouls: {error}")
    except KeyboardInterrupt:
        sys.exit(130)
