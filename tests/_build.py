"""Shared compilation helpers for C/ObjC/iOS/HLSL test fixtures."""
from __future__ import annotations

from collections.abc import Iterable, Sequence
from concurrent.futures import ThreadPoolExecutor
import ctypes
from pathlib import Path
import subprocess

from tools import config

CLANG = config.find_clang()
FXC = config.find_fxc()

SIMPLE_VS_PS_HLSL = (
    "cbuffer C : register(b0) { float4 m[4]; };\n"
    "float4 vs(float4 p : POSITION) : SV_Position { return p + m[0]; }\n"
    "float4 ps(float4 p : SV_Position) : SV_Target0 { return m[0]; }\n"
)


def _inc_flags(includes: Iterable[Path | str]) -> list[str]:
    return [f"-I{p}" for p in includes]


def _def_flags(defines: Iterable[str]) -> list[str]:
    return [f"-D{d}" for d in defines]


def run_parallel(cmds: Sequence[Sequence[str | Path]], *, cwd: Path | None = None,
                 max_workers: int | None = None) -> None:
    """Execute independent build commands in parallel, failing loudly with captured output."""
    if not cmds:
        return
    cmd_strs = [[str(a) for a in c] for c in cmds]
    workers = max_workers or min(8, len(cmd_strs))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        results = list(pool.map(
            lambda c: subprocess.run(c, cwd=cwd, capture_output=True, text=True),
            cmd_strs,
        ))
    for cmd, res in zip(cmd_strs, results):
        if res.returncode != 0:
            raise RuntimeError(f"Build step failed ({cmd[0]}):\n{res.stdout}\n{res.stderr}")


def host_cmd(
    sources: Iterable[Path | str],
    out: Path | str,
    *,
    includes: Iterable[Path | str] = (),
    defines: Iterable[str] = (),
    std: str = "c11",
    opt: str = "-O0",
    shared: bool = False,
    werror: bool = True,
    lld: bool = False,
    extra: Iterable[str | Path] = (),
    compiler: Path | str | None = None,
) -> list[str]:
    cc = compiler or CLANG
    if not cc:
        raise RuntimeError("C compiler not found")
    cmd = [str(cc), f"-std={std}"]
    if opt:
        cmd.append(opt)
    if lld:
        cmd.append("-fuse-ld=lld")
    if werror:
        cmd.extend(("-Wall", "-Wextra", "-Werror"))
    cmd.extend(_def_flags(defines))
    cmd.extend(_inc_flags(includes))
    if shared:
        cmd.append("-shared")
    cmd.extend(str(a) for a in extra)
    cmd.extend(str(s) for s in sources)
    cmd.extend(("-o", str(out)))
    return cmd


def compile_host(sources: Iterable[Path | str], out: Path | str, *,
                 cwd: Path | None = None, **kwargs) -> Path:
    run_parallel([host_cmd(sources, out, **kwargs)], cwd=cwd)
    return Path(out)


def ios_obj_cmd(
    src: Path | str,
    out: Path | str,
    *,
    includes: Iterable[Path | str] = (),
    defines: Iterable[str] = (),
    objc: bool = False,
    freestanding: bool = True,
    darwin_hdrs: Path | None = None,
    opt: str = "-Oz",
    werror: bool = True,
    extra: Iterable[str | Path] = (),
) -> list[str]:
    if not CLANG:
        raise RuntimeError("Clang not found")
    cmd = [str(CLANG), "-target", config.TARGET_IOS]
    if freestanding:
        cmd.append("-ffreestanding")
    if darwin_hdrs is not None:
        cmd.extend(("-isystem", str(darwin_hdrs)))
    if objc:
        cmd.extend(("-fblocks", "-fobjc-arc"))
    if opt:
        cmd.append(opt)
    if werror:
        cmd.extend(("-Wall", "-Wextra", "-Werror"))
    cmd.append("-std=gnu11")
    cmd.extend(_def_flags(defines))
    cmd.extend(_inc_flags(includes))
    cmd.extend(str(a) for a in extra)
    cmd.extend(("-c", str(src), "-o", str(out)))
    return cmd


def fxc_cmd(src: Path | str, profile: str, entry: str, out: Path | str) -> list[str]:
    if not FXC:
        raise RuntimeError("fxc.exe not found")
    return [str(FXC), "/nologo", "/WX", "/T", profile, "/E", entry, "/Fo", str(out), str(src)]


def compile_hlsl_batch(specs: Sequence[tuple[Path, str, str]], out_dir: Path) -> list[bytes]:
    """Compile (source_path, profile, entry) specs in parallel via fxc.exe and return DXBC bytes."""
    outs = [out_dir / f"{src.stem}_{entry}_{profile}.dxbc" for src, profile, entry in specs]
    cmds = [fxc_cmd(src, profile, entry, out) for (src, profile, entry), out in zip(specs, outs)]
    run_parallel(cmds)
    return [out.read_bytes() for out in outs]


def simple_vs_ps_cmds(tmp: Path) -> tuple[list[list[str]], Path, Path]:
    """Write minimal VS+PS HLSL fixture and return (fxc cmds, vs_dxbc_path, ps_dxbc_path)."""
    hlsl = tmp / "simple.hlsl"
    hlsl.write_text(SIMPLE_VS_PS_HLSL, encoding="ascii")
    vs_bin = tmp / "vs.dxbc"
    ps_bin = tmp / "ps.dxbc"
    return [fxc_cmd(hlsl, "vs_5_0", "vs", vs_bin), fxc_cmd(hlsl, "ps_5_0", "ps", ps_bin)], vs_bin, ps_bin


def free_dll(dll: ctypes.CDLL) -> None:
    ctypes.windll.kernel32.FreeLibrary.argtypes = [ctypes.c_void_p]
    ctypes.windll.kernel32.FreeLibrary(dll._handle)
