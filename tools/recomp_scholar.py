#!/usr/bin/env python3
"""Static recompiler driver for Dark Souls II: Scholar of the First Sin (Win64 -> C).

Wraps Recomp-Framework's win64 translator for Windows hosts (parallel ProcessPoolExecutor
instead of POSIX fork), applies PeakSouls's PE exception-directory reader, and registers
DarkSoulsII.exe's 400 .rdata IAT mirror slots (0x1410a6000..0x1410a6ce8) so every direct
and indirect game import resolves cleanly to native I_<dll>_dll_<name> handlers.

Never writes game-derived output inside tracked directories; outputs go under build/.
"""
from __future__ import annotations

import argparse
import collections
from concurrent.futures import ProcessPoolExecutor
import os
from pathlib import Path
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import config, scholar_target

DEFAULT_GAME_DIR = config.DEFAULT_GAME_DIR
DEFAULT_OUTDIR = config.GEN_DIR
RDATA_IAT_SHIFT = scholar_target.RDATA_IAT_SHIFT
GAME_IAT_LAST = scholar_target.GAME_IAT_LAST

FUNCTIONS_PER_FILE = 400

_TR = None


def _load_translator(image: str, rebase: int | None, add_rdata_mirror: bool, quiet: bool = False):
    return scholar_target.load_translator(image, rebase, add_rdata_mirror=add_rdata_mirror, quiet=quiet)


def _worker_init(image: str, rebase: int | None, add_rdata_mirror: bool) -> None:
    global _TR
    _TR = _load_translator(image, rebase, add_rdata_mirror, quiet=True)


def _write_if_changed(path: Path, text: str) -> bool:
    try:
        if path.read_text(encoding="utf-8") == text:
            return False
    except FileNotFoundError:
        pass
    path.write_text(text, encoding="utf-8", newline="\n")
    return True


def _worker_translate(
    job: tuple[int, list[int], str, dict[int, str]]
) -> tuple[int, bool, dict[str, int], list[str], int]:
    from translator.codegen import FuncGen

    chunk_idx, addrs, outdir, native_map = job
    _TR.unsupported = collections.Counter()
    _TR.imports_used = set()
    bodies: list[str] = []
    errs = 0
    for addr in addrs:
        if addr in native_map:
            fn_name = native_map[addr]
            bodies.append(
                f"void {fn_name}(CPU *c);\n"
                f"void F_{addr:x}(CPU *c) {{ c->fn = 0x{addr:x}ull; {fn_name}(c); c->rsp += 8; }}"
            )
            continue
        try:
            bodies.append(FuncGen(_TR, addr).gen())
        except Exception as exc:
            errs += 1
            msg = str(exc).replace('"', "'")[:80]
            bodies.append(f'void F_{addr:x}(CPU *c) {{ bad_insn(c, 0x{addr:x}ull, "translator error: {msg}"); }}')
    header = (
        '#include "cpu.h"\n'
        '#include "funcs.h"\n'
        '#pragma clang diagnostic ignored "-Wunused-label"\n'
        '#pragma clang diagnostic ignored "-Wparentheses-equality"\n'
    )
    changed = _write_if_changed(Path(outdir) / f"code_{chunk_idx:04d}.c", header + "\n\n".join(bodies) + "\n")
    return chunk_idx, changed, dict(_TR.unsupported), sorted(_TR.imports_used), errs


def _cname(name: str) -> str:
    return "".join(ch if ch.isalnum() or ch == "_" else "_" for ch in name)


def _write_funcs_h(outdir: Path, funcs: list[int], import_names: list[str]) -> None:
    lines = [
        "#pragma once",
        "#include <setjmp.h>",
        "jmp_buf *rt_sj_prepare(CPU *c);",
        "void rt_sj_resumed(CPU *c);",
        "#define rt_setjmp_site(c) do { if (setjmp(*rt_sj_prepare(c))) rt_sj_resumed(c); } while (0)",
        "jmp_buf *rt_eh_prepare(CPU *c);",
        "void rt_eh_resumed(CPU *c);",
        "void rt_arxan_ret(CPU *c, uint64_t target);",
        "#ifdef _WIN32",
        "#define rt_eh_site(c) do { if (setjmp(*rt_eh_prepare(c))) { rt_eh_resumed(c); return; } } while (0)",
        "#else",
        "#define rt_eh_site(c) do { if (_setjmp(*rt_eh_prepare(c))) { rt_eh_resumed(c); return; } } while (0)",
        "#endif",
    ]
    lines.extend(f"void F_{a:x}(CPU *c);" for a in funcs)
    lines.extend(f"void I_{_cname(name)}(CPU *c);" for name in import_names)
    _write_if_changed(outdir / "funcs.h", "\n".join(lines) + "\n")


def _write_exe_tables(outdir: Path, pe, funcs: list[int], import_names: list[str], entry_override: int | None) -> None:
    entry = entry_override if entry_override is not None else pe.entry
    lines = [
        '#include "cpu.h"',
        '#include "tables.h"',
        '#include "funcs.h"',
        "const GFunc gfuncs[] = {",
    ]
    lines.extend(f"  {{0x{a:x}ull, F_{a:x}}}," for a in funcs)
    lines.append("};")
    lines.append(f"const int ngfuncs = {len(funcs)};")
    for name in import_names:
        lines.append(f'__attribute__((weak)) void I_{_cname(name)}(CPU *c) {{ unimpl_import(c, "{name}"); }}')
    lines.append("const GImport gimports[] = {")
    for slot, name in sorted(pe.iat.items()):
        lines.append(f'  {{0x{slot:x}ull, "{name}", I_{_cname(name)}}},')
    lines.append("};")
    lines.append(f"const int ngimports = {len(pe.iat)};")
    lines.append("const GSection gsections[] = {")
    for sec in pe.sections:
        lines.append('  {"%s", 0x%xull, 0x%x, 0x%x, 0x%x, 0x%x},' % sec)
    lines.append("};")
    lines.append(f"const int ngsections = {len(pe.sections)};")
    lines.append(f"const uint64_t gimage_base = 0x{pe.base:x}ull, gimage_size = 0x{pe.size:x}ull, gentry = 0x{entry:x}ull;")
    tls = pe.tls or dict(start=0, end=0, index=0, callbacks=[], zero=0)
    lines.append(
        f'const uint64_t gtls_start = 0x{tls["start"]:x}ull, gtls_end = 0x{tls["end"]:x}ull, '
        f'gtls_index = 0x{tls["index"]:x}ull;'
    )
    lines.append(f'const char gimage_sha256[] = "{pe.loaded_sha256}";')
    _write_if_changed(outdir / "tables.c", "\n".join(lines) + "\n")


def _write_module_tables(outdir: Path, module: str, pe, funcs: list[int], import_names: list[str]) -> None:
    c_mod = _cname(module)
    lines = [
        '#include "cpu.h"',
        '#include "tables.h"',
        '#include "funcs.h"',
        "static const GFunc funcs[] = {",
    ]
    lines.extend(f"  {{0x{a:x}ull, F_{a:x}}}," for a in funcs)
    lines.append("};")
    for name in import_names:
        lines.append(f'__attribute__((weak)) void I_{_cname(name)}(CPU *c) {{ unimpl_import(c, "{name}"); }}')
    lines.append("static const GImport imports[] = {")
    for slot, name in sorted(pe.iat.items()):
        lines.append(f'  {{0x{slot:x}ull, "{name}", I_{_cname(name)}}},')
    lines.append("  {0, 0, 0}")
    lines.append("};")
    lines.append("static const GSection sections[] = {")
    for sec in pe.sections:
        lines.append('  {"%s", 0x%xull, 0x%x, 0x%x, 0x%x, 0x%x},' % sec)
    lines.append("};")
    relocs = pe.relocs if pe.delta else []
    lines.append("static const uint64_t relocs[] = {")
    lines.extend(f"  0x{slot:x}ull," for slot in relocs)
    lines.append("  0")
    lines.append("};")
    lines.append(
        f'const GModule gmod_{c_mod} = {{ "{module.lower()}", funcs, {len(funcs)}, imports, {len(pe.iat)}, '
        f'sections, {len(pe.sections)}, 0x{pe.base:x}ull, 0x{pe.size:x}ull, 0x{pe.entry:x}ull, '
        f'relocs, {len(relocs)}, {pe.delta}ll, "{pe.loaded_sha256}" }};'
    )
    dll = module.lower() + ".dll"
    for name, addr in sorted(pe.exports.items()):
        if not name.startswith("#"):
            lines.append(f'void I_{_cname(dll + "!" + name)}(CPU *c) {{ rt_module_call(c, &gmod_{c_mod}, 0x{addr:x}ull); }}')
    for ordinal, addr in sorted(pe.export_ordinals.items()):
        lines.append(f'void I_{_cname(f"{dll}!#{ordinal}")}(CPU *c) {{ rt_module_call(c, &gmod_{c_mod}, 0x{addr:x}ull); }}')
    lines.append(f"__attribute__((constructor)) static void register_module_{c_mod}(void) {{ rt_register_module(&gmod_{c_mod}); }}")
    _write_if_changed(outdir / "tables.c", "\n".join(lines) + "\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=DEFAULT_GAME_DIR / "DarkSoulsII.exe")
    parser.add_argument("--outdir", type=Path, default=DEFAULT_OUTDIR)
    parser.add_argument("--module", type=str, default=None, help="Translate as a DLL module (e.g. fmodex64)")
    parser.add_argument("--rebase", type=lambda s: int(s, 16), default=None)
    parser.add_argument("--entry", type=lambda s: int(s, 16), default=scholar_target.DEFAULT_ENTRY, help="Override entry (default mainCRTStartup)")
    parser.add_argument("--native", type=Path, default=config.SRC_RECOMP / "native.txt", help="Native C function override list")
    parser.add_argument("--workers", type=int, default=min(12, max(1, os.cpu_count() or 4)))
    parser.add_argument("--skip-bind", action=argparse.BooleanOptionalAction, default=True, help="Exclude .bind SteamStub functions (0x141d43000+)")
    args = parser.parse_args()

    native_map: dict[int, str] = {}
    if args.module is None and args.native and args.native.is_file():
        for raw_line in args.native.read_text(encoding="utf-8").splitlines():
            line = raw_line.split("#", 1)[0].strip()
            if line:
                a_hex, fn_name = line.split(None, 1)
                native_map[int(a_hex, 16)] = fn_name.strip()

    if not args.image.is_file():
        raise SystemExit(f"Image not found: {args.image}")

    t0 = time.perf_counter()
    is_exe = args.module is None
    tr = _load_translator(str(args.image), args.rebase, add_rdata_mirror=is_exe)
    t1 = time.perf_counter()

    funcs = sorted(tr.funcs_set)
    if is_exe and args.skip_bind:
        funcs = [a for a in funcs if a < scholar_target.BIND_START]

    args.outdir.mkdir(parents=True, exist_ok=True)
    stale = {p.name for p in args.outdir.glob("code_*.c")}
    chunks = [funcs[i : i + FUNCTIONS_PER_FILE] for i in range(0, len(funcs), FUNCTIONS_PER_FILE)]
    jobs = [(idx, chunk, str(args.outdir), native_map) for idx, chunk in enumerate(chunks)]
    for idx in range(len(chunks)):
        stale.discard(f"code_{idx:04d}.c")

    print(
        f"Discovered {len(funcs)} functions ({len(chunks)} C files) from {args.image.name} in {t1 - t0:.2f}s; "
        f"translating with {args.workers} workers...",
        flush=True,
    )

    unsup = collections.Counter()
    imps: set[str] = set()
    written = 0
    total_errs = 0
    with ProcessPoolExecutor(
        max_workers=args.workers,
        initializer=_worker_init,
        initargs=(str(args.image), args.rebase, is_exe),
    ) as pool:
        for _idx, changed, u, im, errs in pool.map(_worker_translate, jobs):
            written += int(changed)
            total_errs += errs
            unsup.update(u)
            imps.update(im)

    for name in stale:
        (args.outdir / name).unlink(missing_ok=True)

    import_names = sorted(set(tr.pe.iat.values()))
    _write_funcs_h(args.outdir, funcs, import_names)
    if is_exe:
        _write_exe_tables(args.outdir, tr.pe, funcs, import_names, args.entry)
    else:
        _write_module_tables(args.outdir, args.module, tr.pe, funcs, import_names)

    t2 = time.perf_counter()
    print(
        f"Done in {t2 - t0:.2f}s (codegen {t2 - t1:.2f}s): {len(funcs)} funcs across {len(chunks)} files "
        f"({written} written), {len(imps)}/{len(import_names)} imports used, {total_errs} errors.",
        flush=True,
    )
    print("Top unsupported:", unsup.most_common(15), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
