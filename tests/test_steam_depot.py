"""Synthetic SteamPipe install fixtures. No network, game, or account required."""
import base64
import io
import lzma
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zipfile

from tools import config, depot_codec


def varint(value):
    out = bytearray()
    while value >= 128:
        out.append(128 | (value & 127))
        value >>= 7
    out.append(value)
    return bytes(out)


def field(tag, value):
    if isinstance(value, bytes):
        return varint(tag * 8 + 2) + varint(len(value)) + value
    return varint(tag * 8) + varint(value)


def section(magic, body):
    return struct.pack("<II", magic, len(body)) + body


def manifest():
    # Match the parser's exact bounds while using fake names and hashes.
    # One large multi-GB archive and 214 tiny files, in reverse order.
    size = 19_302_833_578
    payload = bytearray()
    for i in reversed(range(215)):
        length = 1 if i else size - 214
        count = 1 if i else 19555 - 214
        name = f"Game\\file{i:03}.dat".encode()
        # Exercise trailing LF and embedded CRLF as received from Steam.
        if i == 0:
            name = base64.encodebytes(bytes(96)).replace(b"\n", b"\r\n")
        elif i == 1:
            name = base64.encodebytes(bytes(48))
        row = bytearray(field(1, name) + field(2, length))
        for j in reversed(range(count)):
            start = j * length // count
            chunk = (field(1, b"x" * 20) + field(3, start) +
                     field(4, (j + 1) * length // count - start) + field(5, 64))
            row.extend(field(6, chunk))
        payload.extend(field(1, bytes(row)))
    meta = (field(1, 335301) + field(2, 2962083928887153929) + field(4, 1) + field(5, size))
    return (section(0x71F617D0, payload) + section(0x1F4812BE, meta) +
            section(0x1B81B817, b"") + struct.pack("<I", 0x32C415AB))


@unittest.skipUnless(config.find_clang(), "LLVM required")
class DepotTests(unittest.TestCase):
    def test_native_download(self):
        depot_codec.sources()
        with tempfile.TemporaryDirectory() as output:
            folder = Path(output)
            (folder / "test.manifest").write_bytes(manifest())
            archive = io.BytesIO()
            with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
                z.writestr("other.dll", b"unrelated")
                z.writestr("steamclient64.dll", b"MZ" + b"example" * 1024)
            (folder / "test.zip").write_bytes(archive.getvalue())
            chunk = b"PeakSouls" * 1024
            filters = [dict(id=lzma.FILTER_LZMA1, dict_size=1 << 20, lc=3, lp=0, pb=2)]
            stream = lzma.compress(chunk, format=lzma.FORMAT_RAW, filters=filters)
            frame = (b"VZa" + struct.pack("<IBI", 0, 0x5D, 1 << 20) + stream +
                     struct.pack("<II", 0, len(chunk)) + b"zv")
            (folder / "test.vz").write_bytes(frame)
            exe = folder / "test.exe"
            subprocess.run([config.find_clang(), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-D_CRT_SECURE_NO_WARNINGS", "-I", config.SRC_DRM, "-I", depot_codec.DIR,
                            config.SRC_DRM / "steam_depot.c", config.SRC_DRM / "steam_vzip.c",
                            depot_codec.DIR / "LzmaDec.c", config.ROOT / "tests/steam_depot_test.c",
                            "-o", exe], cwd=output, check=True)
            subprocess.run([exe], cwd=output, check=True, timeout=15)
