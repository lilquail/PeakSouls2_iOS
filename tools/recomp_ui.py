"""Specialize the Scholar front-end layout decisions in the AOT build.

Stage only the affected translation units. Keep the generated tree usable by
the translator and the unmodified PC install usable for comparison. Stop on
translation drift instead of silently applying only part of the layout.
"""
from pathlib import Path
import re

from tools.recomp_scholar import FUNCTIONS_PER_FILE


# Layer creation and deferred layer creation. Offsets refer to R_rsp at
# the argument load, after the translated function's own stack prologue.
LAYERS = {
    "140505c50": ("R_r8", 0x60, 0x38),
    "140020850": ("R_rax", 0x28, 0),
}
# Sprite, text and clipping transforms all consult the same anchor bits.
TRANSFORMS = {
    "140b51c90": "R_rcx",
    "140b52650": "R_rsi",
    "140b528a0": "R_rsi",
    "140b52b80": "R_r8",
    "140b53c80": "R_r15",
}


def specialize(body: str, fn: str) -> str:
    if fn in LAYERS:
        reg, arg, ret = LAYERS[fn]
        load = f"    {reg} = (uint32_t)(rds32((uint64_t)(R_rsp + 0x{arg:x}ull)));"
        if body.count(load) != 1:
            raise ValueError(f"Scholar UI layer arguments changed in F_{fn}")
        return body.replace(load, load + f"\n    {reg} = PSRecompUIPlacement({reg}, rds64(R_rsp + {ret}));")
    reg = TRANSFORMS[fn]
    # Only feed the horizontal tests. Preserve the register for the
    # vertical selector, any subsequent operations and the guest ABI.
    for bit in (1, 2, 4, 8):
        before = f"    {{ uint8_t r = (uint8_t)((uint8_t){reg} & (uint8_t)0x{bit:x}ull);"
        if body.count(before) != 1:
            raise ValueError(f"Scholar UI selector {bit} changed in F_{fn}")
        after = before.replace(reg, "ps_ui_x")
        if bit == 1:
            after = f"    const uint32_t ps_ui_x = PSRecompUIPlacement((uint8_t){reg}, 0);\n" + after
        body = body.replace(before, after)
    return body


def stage(gen: Path, dest: Path) -> dict[Path, Path]:
    names = re.findall(r"^void F_([0-9a-f]+)\(", (gen / "funcs.h").read_text(), re.M)
    units: dict[Path, list[str]] = {}
    for fn in (*LAYERS, *TRANSFORMS):
        chunk = names.index(fn) // FUNCTIONS_PER_FILE
        units.setdefault(gen / f"code_{chunk:04d}.c", []).append(fn)
    dest.mkdir(parents=True, exist_ok=True)
    staged = {}
    for source, functions in units.items():
        text = source.read_text(encoding="utf-8")
        for fn in functions:
            start = text.index(f"void F_{fn}(CPU *c) {{")
            end = text.index("\n}", start)
            text = text[:start] + specialize(text[start:end], fn) + text[end:]
        text = '#include <stdint.h>\nextern uint32_t PSRecompUIPlacement(uint32_t, uint64_t);\n' + text
        target = dest / source.name
        if not target.is_file() or target.read_text(encoding="utf-8") != text:
            target.write_text(text, encoding="utf-8", newline="\n")
        staged[source] = target
    return staged
