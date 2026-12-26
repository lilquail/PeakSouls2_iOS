"""Specialize Scholar's analog stick deadzone filters in the AOT build.

Follows tools/recomp_ui.py and tools/recomp_camera.py: stage only the affected
translation unit (code_0217.c), fail loudly on translation drift instead of
silently applying partial hooks, and preserve bit-identical stock axial
behavior whenever Stock deadzone mode is selected.
"""
from pathlib import Path

from tools.recomp_stage import stage_units

# All four deadzone filter passes in Scholar's input pipeline (code_0217.c):
# - 140f18b20 / 140f18ec0: raw hardware axis deadzone/rescale/clamp (slots 0/1)
# - 140f18ca0 / 140f19040: logical paired-axis deadzone + offset/clamp (slots 0/1)
FUNCTIONS = (
    "140f18b20",
    "140f18ca0",
    "140f18ec0",
    "140f19040",
)


def _replace_once(body: str, before: str, after: str, label: str) -> str:
    if body.count(before) != 1:
        raise ValueError(f"Scholar input hook pattern changed ({label}, matches={body.count(before)})")
    return body.replace(before, after, 1)


def specialize(body: str, fn: str) -> str:
    if fn == "140f18b20":
        before = "    if ((zf||sf!=of)) goto L_140f18c7a;"
        after = (
            before
            + "\n    if (PSRecompFilterRawAxes(0, R_rdi, R_rbp, (int32_t)R_rsi)) goto L_140f18c7a;"
        )
        return _replace_once(body, before, after, "F_140f18b20 raw axis filter")

    if fn == "140f18ec0":
        before = "    if ((zf||sf!=of)) goto L_140f1901a;"
        after = (
            before
            + "\n    if (PSRecompFilterRawAxes(1, R_rdi, R_rbp, (int32_t)R_rsi)) goto L_140f1901a;"
        )
        return _replace_once(body, before, after, "F_140f18ec0 raw axis filter")

    if fn == "140f18ca0":
        before = "    if ((zf||sf!=of)) goto L_140f18db2;"
        after = (
            before
            + "\n    if (PSRecompFilterMappedAxes(0, rd64((uint64_t)(R_r14 + 0x100ull)), R_rbp, (int32_t)R_rsi)) goto L_140f18e8d;"
        )
        return _replace_once(body, before, after, "F_140f18ca0 mapped axis filter")

    if fn == "140f19040":
        before = "    if ((zf||sf!=of)) goto L_140f1914f;"
        after = (
            before
            + "\n    if (PSRecompFilterMappedAxes(1, rd64((uint64_t)(R_r14 + 0x20ull)), R_rbp, (int32_t)R_rsi)) goto L_140f1922a;"
        )
        return _replace_once(body, before, after, "F_140f19040 mapped axis filter")

    raise ValueError(f"Unknown input specialization target F_{fn}")


def stage(gen: Path, dest: Path) -> dict[Path, Path]:
    return stage_units(gen, dest, FUNCTIONS, specialize, "scholar_input.h")
