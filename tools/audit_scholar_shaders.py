"""Translate installed Scholar shaders without writing assets or generated MSL to disk."""
import argparse
from collections import Counter
import ctypes
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import config

GFX = config.SRC_GRAPHICS


def u32(data, start):
    return struct.unpack_from("<I", data, start)[0]


def assets(game):
    for pattern in ("font/SM5/*.fxo", "shader/GUIShader_SM5/*.x?u", "shader/Simple_SM5/*.fxo",
                    "shader/*SM5*.bnd"):
        for path in sorted(game.glob(pattern)):
            data = path.read_bytes()
            if path.suffix.lower() != ".bnd":
                yield path.parent.name, path.name, data
                continue
            if data[:4] != b"BND4":
                raise ValueError(f"{path.name} is not a Scholar BND4 file")
            stride = u32(data, 32)
            for i in range(u32(data, 12)):
                pos = 64 + i * stride
                size, expected, offset = struct.unpack_from("<QQI", data, pos + 8)
                if expected > 16 << 20 or offset + size > len(data):
                    raise ValueError(f"Bad entry bounds in {path.name} at {i}")
                stream = zlib.decompressobj()
                payload = stream.decompress(data[offset:offset+size], expected + 1)
                if not stream.eof or len(payload) != expected:
                    raise ValueError(f"Bad entry length in {path.name} at {i}")
                yield path.stem, f"{path.name}#{i}", payload


def chunks(blob):
    for i in range(u32(blob, 28)):
        off = u32(blob, 32 + 4*i)
        end = off + 8 + u32(blob, off + 4)
        if end > len(blob):
            raise ValueError("Truncated DXBC chunk")
        yield blob[off:off+4], blob[off+8:end]


def inspect(game, translator):
    definitions = (GFX / "dxbc_msl.c").read_text(encoding="utf-8")
    names = {int(i): n for n, i in re.findall(r"OP_(\w+)\s*=\s*(\d+)", definitions)}
    runtime = (GFX / "d3d11_runtime.h").read_text(encoding="utf-8")
    m_cap = re.search(r"PS_D3D11_MSL_SCRATCH_BYTES\s+(\d+)", runtime) or re.search(r"msl_scratch\[(\d+)\]", runtime)
    capacity = int(m_cap.group(1))
    output = ctypes.create_string_buffer(capacity)
    error = ctypes.create_string_buffer(256)
    written = ctypes.c_size_t()
    translator.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_void_p,
                           ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t), ctypes.c_void_p,
                           ctypes.c_void_p, ctypes.c_size_t]
    groups, ops, semantics = Counter(), Counter(), Counter()
    dimensions, samplers = Counter(), Counter()
    failed = []
    peak = 0
    for group, source, payload in assets(game):
        seen = 0
        for match in re.finditer(b"DXBC", payload):
            off = match.start()
            if off + 32 > len(payload):
                continue
            length = u32(payload, off + 24)
            if length < 32 or off + length > len(payload):
                continue
            blob = payload[off:off+length]
            parts = dict(chunks(blob))
            code = parts.get(b"SHEX") or parts.get(b"SHDR")
            if not code:
                continue
            seen += 1
            groups[group] += 1
            stage = u32(code, 0) >> 16
            if stage > 1:
                failed.append([source, off, f"unsupported stage {stage}"])
                continue
            for name in (b"ISGN", b"OSGN"):
                sig = parts.get(name)
                if sig:
                    for idx in range(u32(sig, 0)):
                        start = u32(sig, 8 + idx*24)
                        semantics[sig[start:].split(b"\0", 1)[0].decode("ascii")] += 1
            word = 2
            while word < len(code)//4:
                token = u32(code, word*4)
                op = token & 2047
                count = u32(code, word*4+4) if op == 53 else (token >> 24) & 127
                if count < 1 or word + count > len(code)//4:
                    raise ValueError(f"Malformed instruction in {source}")
                ops[names.get(op, str(op))] += 1
                if op == 88:
                    dimensions[(token >> 11) & 31] += 1
                if op == 90:
                    samplers[(token >> 11) & 15] += 1
                word += count
            rc = translator(blob, len(blob), b"vsMain" if stage else b"psMain", output,
                            capacity, ctypes.byref(written), None, error, len(error))
            if rc:
                failed.append([source, off, error.value.decode("utf8", "replace")])
            else:
                peak = max(peak, written.value)
        if not seen and payload.startswith(b"DXBC"):
            failed.append([source, 0, "missing shader program"])
    if not groups:
        raise ValueError("No DXBC shaders found under this Game directory")
    return dict(total=sum(groups.values()), groups=groups, opcodes=ops, semantics=semantics,
                dimensions=dimensions, sampler_modes=samplers, largest_msl_bytes=peak,
                runtime_buffer_bytes=capacity, failures=failed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Local Scholar Game directory")
    args = parser.parse_args()
    clang = config.find_clang()
    if not clang:
        raise RuntimeError("clang not found (set PEAKSOULS_LLVM or install LLVM)")
    with tempfile.TemporaryDirectory() as work:
        dll = Path(work) / "shader_audit.dll"
        subprocess.run([clang, "-shared", "-O2", GFX/"dxbc_msl.c", "-Xlinker",
                        "/EXPORT:PSDxbcToMsl", "-o", dll], cwd=work, check=True, stdout=subprocess.DEVNULL)
        library = ctypes.CDLL(str(dll))
        try:
            report = inspect(args.game, library.PSDxbcToMsl)
        finally:
            import _ctypes
            _ctypes.FreeLibrary(library._handle)
    print(json.dumps(report, indent=2))
    return int(bool(report["failures"]))


if __name__ == "__main__":
    raise SystemExit(main())
