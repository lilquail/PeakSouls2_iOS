"""Specialize Scholar's main camera projection, velocity gates, and FXAA
submission in the AOT build for MetalFX Temporal Upscaling.

Follows tools/recomp_ui.py: stage only affected translation units, fail loudly
on translation drift instead of silently applying partial hooks, and preserve
bit-identical stock behavior whenever temporal upscaling is disabled.
"""
from pathlib import Path
import re

from tools.recomp_scholar import FUNCTIONS_PER_FILE

FUNCTIONS = (
    "1404b12e0",  # KatanaDrawScene world frame + main camera setup
    "140ae7ab0",  # Camera perspective projection builder (single diagonal scalar -> 2D Halton)
    "1404ad640",  # Outer velocity pass gate (+0x1a61, +0x1a78, motion blur setting)
    "1404ad4b0",  # Inner camera-motion gate
    "140b8be10",  # GXAntiAliasingFilter::Apply (FXAA bypass when temporally resolved)
)


def _replace_once(body: str, before: str, after: str, label: str) -> str:
    if body.count(before) != 1:
        raise ValueError(f"Scholar temporal hook pattern changed ({label}, matches={body.count(before)})")
    return body.replace(before, after, 1)


def specialize(body: str, fn: str) -> str:
    if fn == "1404b12e0":
        before = (
            "L_1404b14db:;\n"
            "    R_rdx = (uint64_t)((uint64_t)(R_rbp + 0xffffffffffffffa0ull));\n"
            "    R_rcx = (uint64_t)((uint64_t)(R_rbp + 0x120ull));"
        )
        after = (
            "L_1404b14db:;\n"
            "    PSRecompWorldCameraBegin((uint64_t)(R_rbp + 0x120ull));\n"
            "    R_rdx = (uint64_t)((uint64_t)(R_rbp + 0xffffffffffffffa0ull));\n"
            "    R_rcx = (uint64_t)((uint64_t)(R_rbp + 0x120ull));"
        )
        return _replace_once(body, before, after, "F_1404b12e0 world camera begin")

    if fn == "140ae7ab0":
        # Declare locals at function top so no goto crosses initialization.
        body = _replace_once(
            body,
            "    c->fn = 0x140ae7ab0ull;",
            "    c->fn = 0x140ae7ab0ull;\n    float ps_jx = 0.0f, ps_jy = 0.0f;",
            "F_140ae7ab0 locals",
        )
        before_gate = (
            "L_140ae7b3e:;\n"
            "    { XMM x = {0}; x.f[0] = rdf((uint64_t)(R_rcx + 0x74ull)); X_5 = x; }"
        )
        after_gate = (
            "L_140ae7b3e:;\n"
            "    { XMM x = {0}; x.f[0] = rdf((uint64_t)(R_rcx + 0x74ull)); X_5 = x; }\n"
            "    ps_jx = X_5.f[0]; ps_jy = X_5.f[0];\n"
            "    if (PSRecompCameraJitterXY(R_rcx, &ps_jx, &ps_jy)) {\n"
            "        X_5.f[0] = (ps_jx != 0.0f || ps_jy != 0.0f) ? 1.0f : 0.0f;\n"
            "    }"
        )
        body = _replace_once(body, before_gate, after_gate, "F_140ae7ab0 jitter gate")

        before_apply = (
            "    X_1 = X_5;\n"
            "    X_5.f[0] = X_5.f[0] * rdcf(0x1410ada3cull);\n"
            "    X_1.f[0] = X_1.f[0] * rdcf(0x1410acb14ull);"
        )
        after_apply = (
            "    X_1 = X_5;\n"
            "    X_5.f[0] = ps_jy * rdcf(0x1410ada3cull);\n"
            "    X_1.f[0] = ps_jx * rdcf(0x1410acb14ull);"
        )
        return _replace_once(body, before_apply, after_apply, "F_140ae7ab0 independent XY jitter")

    if fn == "1404ad640":
        before = (
            "    PUSHL(0x1404ad66eull); { C.rax = R_rax; C.rcx = R_rcx; C.rdx = R_rdx; "
            "C.rsp = R_rsp; F_140248aa0(c); R_rax = C.rax; R_rcx = C.rcx; R_rdx = C.rdx; R_rsp = C.rsp; }"
        )
        after = (
            before + "\n    R_rax = (R_rax & ~0xFFull) | (uint8_t)PSRecompVelocityGate(0, (uint8_t)R_rax);"
        )
        return _replace_once(body, before, after, "F_1404ad640 outer velocity gate")

    if fn == "1404ad4b0":
        before = (
            "    PUSHL(0x1404ad4e3ull); { C.rax = R_rax; C.rcx = R_rcx; C.rdx = R_rdx; "
            "C.rbx = R_rbx; C.rsp = R_rsp; F_140248aa0(c); R_rax = C.rax; R_rcx = C.rcx; R_rdx = C.rdx; R_rsp = C.rsp; }"
        )
        after = (
            before + "\n    R_rax = (R_rax & ~0xFFull) | (uint8_t)PSRecompVelocityGate(1, (uint8_t)R_rax);"
        )
        return _replace_once(body, before, after, "F_1404ad4b0 inner velocity gate")

    if fn == "140b8be10":
        before = (
            "    { uint8_t a = rd8((uint64_t)(R_rbx + 0x1cull)), b = (uint8_t)0x0ull, r; "
            "uint64_t cf_in = cf; (void)cf_in; r = (uint8_t)(a - b); cf = a < b; "
            "of = (((a ^ b) & (a ^ r)) >> 7) & 1; zf = ((r) & 0xFFu) == 0; sf = ((r) >> 7) & 1; pr = (uint8_t)(r);  }\n"
            "    if (zf) goto L_140b8be67;"
        )
        after = before + "\n    if (PSRecompSkipFXAA()) goto L_140b8be67;"
        return _replace_once(body, before, after, "F_140b8be10 FXAA bypass")

    raise ValueError(f"Unknown temporal specialization target F_{fn}")


def stage(gen: Path, dest: Path) -> dict[Path, Path]:
    names = re.findall(r"^void F_([0-9a-f]+)\(", (gen / "funcs.h").read_text(), re.M)
    units: dict[Path, list[str]] = {}
    for fn in FUNCTIONS:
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
        text = '#include "scholar_camera.h"\n' + text
        target = dest / source.name
        if not target.is_file() or target.read_text(encoding="utf-8") != text:
            target.write_text(text, encoding="utf-8", newline="\n")
        staged[source] = target
    return staged
