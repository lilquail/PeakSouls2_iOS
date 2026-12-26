"""Shared AOT translation-unit staging for Scholar specialization passes."""
from __future__ import annotations

from collections.abc import Callable, Iterable
from pathlib import Path
import re

FUNCTIONS_PER_FILE = 400


def stage_units(
    gen: Path,
    dest: Path,
    functions: Iterable[str],
    specialize: Callable[[str, str], str],
    header: str,
) -> dict[Path, Path]:
    """Stage specialized copies of generated code_NNNN.c units under dest."""
    names = re.findall(r"^void F_([0-9a-f]+)\(", (gen / "funcs.h").read_text(encoding="utf-8"), re.M)
    units: dict[Path, list[str]] = {}
    for fn in functions:
        chunk = names.index(fn) // FUNCTIONS_PER_FILE
        units.setdefault(gen / f"code_{chunk:04d}.c", []).append(fn)
    dest.mkdir(parents=True, exist_ok=True)
    staged: dict[Path, Path] = {}
    for source, unit_funcs in units.items():
        text = source.read_text(encoding="utf-8")
        for fn in unit_funcs:
            start = text.index(f"void F_{fn}(CPU *c) {{")
            end = text.index("\n}", start)
            text = text[:start] + specialize(text[start:end], fn) + text[end:]
        text = f'#include "{header}"\n' + text
        target = dest / source.name
        if not target.is_file() or target.read_text(encoding="utf-8") != text:
            target.write_text(text, encoding="utf-8", newline="\n")
        staged[source] = target
    return staged


def stage_all(
    gen: Path,
    dest_root: Path,
    specs: Iterable[tuple[str, Callable[[Path, Path], dict[Path, Path]]]],
    *,
    exclude: Iterable[Path] = (),
) -> dict[str, dict[Path, Path]]:
    """Stage multiple named specialization passes and fail if any units overlap."""
    seen = set(exclude)
    staged: dict[str, dict[Path, Path]] = {}
    for tag, stager in specs:
        units = stager(gen, dest_root / tag)
        overlap = seen & set(units)
        if overlap:
            names = ", ".join(sorted(p.name for p in overlap))
            raise RuntimeError(f"AOT specialization units overlap ({tag}): {names}")
        seen.update(units)
        staged[tag] = units
    return staged
