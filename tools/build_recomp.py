#!/usr/bin/env python3
"""Parallel Clang builder for statically recompiled DarkSoulsII.exe.

Supports:
  --target windows  Builds native x64 local runner build/recomp/scholar_recomp.exe
                    (incremental .o cache -> ~1-2s rebuilds after runtime edits!)
  --target ios      Cross-compiles arm64-apple-ios18.0 static library
                    build/recomp/ios/libscholar_arm64.a right on Windows!
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import re
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import config, recomp_camera, recomp_input, recomp_stage, recomp_ui


def ensure_ios_headers(hdr_dir: Path) -> None:
    hdr_dir.mkdir(parents=True, exist_ok=True)
    (hdr_dir / "string.h").write_text(
        "#pragma once\n"
        "#include <stddef.h>\n"
        "#define memcpy __builtin_memcpy\n"
        "#define memset __builtin_memset\n"
        "#define memcmp __builtin_memcmp\n"
        "#define memmove __builtin_memmove\n",
        encoding="ascii",
    )
    (hdr_dir / "math.h").write_text(
        "#pragma once\n"
        "#define isnan __builtin_isnan\n"
        "#define isinf __builtin_isinf\n"
        "#define NAN __builtin_nanf(\"\")\n"
        "#define INFINITY __builtin_inff()\n"
        "#define floor __builtin_floor\n"
        "#define floorf __builtin_floorf\n"
        "#define ceil __builtin_ceil\n"
        "#define ceilf __builtin_ceilf\n"
        "#define trunc __builtin_trunc\n"
        "#define truncf __builtin_truncf\n"
        "#define rint __builtin_rint\n"
        "#define rintf __builtin_rintf\n"
        "#define fabs __builtin_fabs\n"
        "#define fabsf __builtin_fabsf\n"
        "#define sqrt __builtin_sqrt\n"
        "#define sqrtf __builtin_sqrtf\n"
        "#define fmod __builtin_fmod\n"
        "#define fmodf __builtin_fmodf\n"
        "#define ldexp __builtin_ldexp\n"
        "#define sin __builtin_sin\n"
        "#define cos __builtin_cos\n"
        "#define tan __builtin_tan\n"
        "#define atan2 __builtin_atan2\n"
        "#define log2 __builtin_log2\n"
        "#define exp2 __builtin_exp2\n",
        encoding="ascii",
    )
    (hdr_dir / "setjmp.h").write_text(
        "#pragma once\n"
        "typedef int jmp_buf[48];\n"
        "int setjmp(jmp_buf);\n"
        "int _setjmp(jmp_buf);\n"
        "void longjmp(jmp_buf, int);\n",
        encoding="ascii",
    )


def namespace_header(out: Path) -> Path:
    # Scholar and the small Windows fixtures use overlapping guest addresses
    # and import names. Both sets of native symbols must coexist in one IPA.
    names = set(re.findall(r"\b[FI]_\w+", (config.GEN_DIR / "tables.c").read_text()))
    names.update(("rt_fast_tab","rt_fast_lo","rt_fast_n","call_ind_slow"))
    header = out / "scholar_symbols.h"
    text = "".join(f"#define {name} PSAOT_{name}\n" for name in sorted(names))
    if not header.exists() or header.read_text() != text:
        header.write_text(text, encoding="ascii", newline="\n")
    return header


def needs_compile(src: Path, obj: Path, deps: list[Path]) -> bool:
    if not obj.is_file():
        return True
    om = obj.stat().st_mtime
    if src.stat().st_mtime > om:
        return True
    return any(d.is_file() and d.stat().st_mtime > om for d in deps)


def compile_one(job: tuple[list[str], Path, Path, list[Path]]) -> tuple[str, bool, str]:
    cmd, src, obj, deps = job
    if not needs_compile(src, obj, deps):
        return src.name, False, ""
    res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if res.returncode != 0:
        return src.name, True, f"FAIL {src.name}:\n{res.stdout}"
    return src.name, True, ""


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=("windows", "ios"), default="windows")
    parser.add_argument("--opt", default="-O1", help="Optimization level for generated code_*.c (-O1 fast compile, -O2 release, -Os size)")
    parser.add_argument("--cpu", choices=config.IOS_CPUS, default=None, help="Target Apple Silicon -mcpu for iOS builds (default: PEAKSOULS_IOS_CPU or apple-a12)")
    parser.add_argument("--debug", action="store_true", help="Emit CodeView line tables and PDB (Windows target only)")
    parser.add_argument("--jobs", type=int, default=min(16, max(1, os.cpu_count() or 4)))
    parser.add_argument("--limit", type=int, default=0, help="Only compile first N code_*.c files (for quick compile check)")
    args = parser.parse_args()

    clang = config.find_clang()
    if not clang:
        raise SystemExit("clang not found (set PEAKSOULS_LLVM or add LLVM to PATH)")
    code_files = sorted(config.GEN_DIR.glob("code_*.c"))
    if not code_files:
        raise SystemExit(f"No generated files in {config.GEN_DIR}. Run tools/recomp_scholar.py first.")
    if args.limit:
        code_files = code_files[: args.limit]

    out_root = config.BUILD / "recomp" / args.target
    obj_dir = out_root / ("obj-debug" if (args.target == "windows" and args.debug) else "obj")
    obj_dir.mkdir(parents=True, exist_ok=True)

    t0 = time.perf_counter()
    jobs: list[tuple[list[str], Path, Path, list[Path]]] = []
    all_objs: list[Path] = []

    if args.target == "windows":
        staged_specs = recomp_stage.stage_all(
            config.GEN_DIR, out_root,
            (("ui", recomp_ui.stage), ("cam", recomp_camera.stage), ("input", recomp_input.stage)),
        )
        staged: dict[Path, Path] = {}
        staged_prefix: dict[Path, str] = {}
        for tag, units in staged_specs.items():
            for orig, target in units.items():
                staged[orig] = target
                staged_prefix[target] = f"{tag}_"
        code_files = [staged.get(path, path) for path in code_files]
        common = [
            str(clang),
            "-std=gnu11",
            "-D_CRT_SECURE_NO_WARNINGS",
            "-Wno-unused-variable",
            "-Wno-unused-but-set-variable",
            "-Wno-unused-label",
            "-Wno-parentheses-equality",
            f"-I{config.FW_RT}",
            f"-I{config.GEN_DIR}",
            f"-I{config.SRC_RECOMP}",
            f"-I{config.SRC_AUDIO}",
            f"-I{config.SRC_GRAPHICS}",
        ]
        if args.debug:
            common += ["-gline-tables-only", "-gcodeview"]
        gen_deps = [config.FW_RT / "cpu.h", config.GEN_DIR / "funcs.h", config.GEN_DIR / "caves.h"]
        for src in code_files:
            obj = obj_dir / (staged_prefix.get(src, "") + src.stem + ".obj")
            all_objs.append(obj)
            jobs.append(([*common, args.opt, "-c", str(src), "-o", str(obj)], src, obj, gen_deps))
        # tables.c
        tbl = config.GEN_DIR / "tables.c"
        tbl_obj = obj_dir / "tables.obj"
        all_objs.append(tbl_obj)
        jobs.append(([*common, "-O1", "-c", str(tbl), "-o", str(tbl_obj)], tbl, tbl_obj, gen_deps + [config.FW_RT / "tables.h"]))
        # Runtime + audio + graphics C files
        rt_srcs = [*config.RECOMP_WIN_SRCS, *config.AUDIO_SRCS, *config.GFX_SRCS]
        rt_deps = [
            *config.SRC_RECOMP.glob("*.h"), *config.SRC_AUDIO.glob("*.h"),
            config.FW_RT / "cpu.h", config.FW_RT / "tables.h", *config.SRC_GRAPHICS.glob("*.h"),
        ]
        for src in rt_srcs:
            obj = obj_dir / (src.stem + ".obj")
            all_objs.append(obj)
            jobs.append(([*common, "-O2", "-Wall", "-Wextra", "-c", str(src), "-o", str(obj)], src, obj, rt_deps))
    else:
        cpu = config.resolve_ios_cpu(args.cpu)
        hdr_dir = out_root / "headers"
        ensure_ios_headers(hdr_dir)
        prefix = namespace_header(out_root)
        obj_dir = out_root / f"aot{args.opt}-{cpu}-rfp-nsp"
        obj_dir.mkdir(exist_ok=True)
        common = [
            str(clang),
            "-target", config.TARGET_IOS,
            f"-mcpu={cpu}",
            *config.AOT_SAFE_FLAGS,
            "-include", str(prefix),
            "-ffreestanding",
            "-std=gnu11",
            "-Wno-unused-variable",
            "-Wno-unused-but-set-variable",
            "-Wno-unused-label",
            "-Wno-parentheses-equality",
            f"-I{hdr_dir}",
            f"-I{config.FW_RT}",
            f"-I{config.GEN_DIR}",
        ]
        gen_deps = [config.FW_RT / "cpu.h", config.GEN_DIR / "funcs.h", config.GEN_DIR / "caves.h", prefix]
        for src in code_files:
            obj = obj_dir / (src.stem + ".o")
            all_objs.append(obj)
            jobs.append(([*common, args.opt, "-c", str(src), "-o", str(obj)], src, obj, gen_deps))
        tbl = config.GEN_DIR / "tables.c"
        tbl_obj = obj_dir / "tables.o"
        all_objs.append(tbl_obj)
        jobs.append(([*common, "-O1", "-c", str(tbl), "-o", str(tbl_obj)], tbl, tbl_obj, gen_deps + [config.FW_RT / "tables.h"]))

    target_desc = f"{args.target}/{cpu}" if args.target == "ios" else args.target
    print(f"Building {len(jobs)} units for {target_desc} ({args.opt}, {args.jobs} jobs)...", flush=True)
    compiled = 0
    errors: list[str] = []
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for _name, did_compile, err in pool.map(compile_one, jobs):
            compiled += int(did_compile)
            if err:
                errors.append(err)
    if errors:
        print("\n".join(errors[:5]), file=sys.stderr)
        raise SystemExit(f"{len(errors)} compilation errors")
    t1 = time.perf_counter()
    print(f"Compiled {compiled}/{len(jobs)} units in {t1 - t0:.2f}s", flush=True)

    if args.limit:
        print("Compile check (--limit) succeeded; skipping link.")
        return 0

    if args.target == "windows":
        exe_out = out_root / "scholar_recomp.exe"
        rsp = out_root / "objs.rsp"
        rsp.write_text("\n".join(str(o).replace("\\", "/") for o in all_objs) + "\n", encoding="utf-8")
        # Link with lld-link (via clang -fuse-ld=lld) so weak stubs in tables.c resolve cleanly!
        # Also set /BASE:0x10000000 and /DYNAMICBASE:NO so the host EXE never collides with 0x140000000!
        link_cmd = [
            str(clang),
            "-fuse-ld=lld",
            f"@{rsp}",
            "-o", str(exe_out),
            "-Wl,/BASE:0x10000000,/DYNAMICBASE:NO,/STACK:67108864" + (",/DEBUG" if args.debug else ""),
        ]
        subprocess.run(link_cmd, check=True)
        t2 = time.perf_counter()
        print(f"Linked {exe_out} in {t2 - t1:.2f}s (total {t2 - t0:.2f}s)", flush=True)
    else:
        lib_out = out_root / "libscholar_arm64.a"
        ar = clang.with_name("llvm-ar.exe")
        rsp = out_root / "objs.rsp"
        rsp.write_text("\n".join(str(o).replace("\\", "/") for o in all_objs) + "\n", encoding="utf-8")
        temporary = lib_out.with_suffix(".tmp")
        temporary.unlink(missing_ok=True)
        subprocess.run([str(ar), "rcs", str(temporary), f"@{rsp}"], check=True)
        temporary.replace(lib_out)
        opt_meta = " ".join((args.opt, f"-mcpu={cpu}", *config.AOT_SAFE_FLAGS))
        (out_root / "archive.opt").write_text(opt_meta, encoding="ascii")
        t2 = time.perf_counter()
        print(f"Archived {lib_out} ({lib_out.stat().st_size / (1024*1024):.1f} MiB) in {t2 - t1:.2f}s", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
