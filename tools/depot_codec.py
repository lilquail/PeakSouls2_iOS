"""Pinned public-domain LZMA decoder for SteamPipe VZip chunks."""
import hashlib
from urllib.request import urlopen

from tools.config import BUILD

DIR = BUILD / "steam-lzma"
BASE = "https://raw.githubusercontent.com/ip7z/7zip/26.06/C/"
DIGESTS = {
    "7zTypes.h": "a5d03b8cb65cd3a2a56bde46dd68fb356d2ebacd9d70283e7d4d20b4e0a64713",
    "Compiler.h": "d5e42be77d26beaa8c81d3e62ef99fc5685736cfc079779fdb9154d05fa8bc4a",
    "LzmaDec.c": "4e6ec665a6df01f1722e2b2fc36dc5e3aa7c3890e0f8cb11c6a07c9a01f3309b",
    "LzmaDec.h": "3aaf07b4ae4173a2d103179455dc7089b5ddbc7fc3db3c0e40964a7499c69266",
    "Precomp.h": "c8903f2e36a771a272d8981e1e9ffed5ba16ca3d2f3dca6d1414d2340a6829d0",
}


def sources(install=False):
    if install:
        DIR.mkdir(exist_ok=True, parents=True)
    for name, digest in DIGESTS.items():
        path = DIR / name
        if not path.exists():
            if not install:
                raise RuntimeError("Missing SteamPipe decoder. Run python peak.py setup.")
            with urlopen(BASE + name, timeout=30) as response:
                data = response.read(256 * 1024)
            if hashlib.sha256(data).hexdigest() != digest:
                raise RuntimeError(f"Unexpected download for {name}.")
            path.write_bytes(data)
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise RuntimeError(f"Unexpected SteamPipe dependency at {path}.")
    return [DIR / name for name in DIGESTS]
