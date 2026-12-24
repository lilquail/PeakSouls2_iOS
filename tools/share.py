"""Temporary download of one verified, unsigned PeakSouls test build."""
import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import ipaddress
import json
import os
from pathlib import Path
import plistlib
import re
import secrets
import subprocess
import sys
import time
import zipfile

import segno

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from tools import config

BUILD = config.BUILD
NAME = config.APP_NAME
PRIVATE = [ipaddress.ip_network(cidr) for cidr in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")]


def private_lans():
    script = """
    $ErrorActionPreference = 'Stop'
    foreach ($profile in Get-NetConnectionProfile) {
        if ($profile.NetworkCategory -ne 'Private') { continue }
        Get-NetIPAddress -InterfaceIndex $profile.InterfaceIndex -AddressFamily IPv4 |
            Where-Object { $_.AddressState -eq 'Preferred' -and !$_.SkipAsSource } |
            ForEach-Object { "$($_.IPAddress)/$($_.PrefixLength)" }
    }
    """
    lines = subprocess.check_output(["powershell.exe", "-NoProfile", "-NonInteractive",
                                     "-Command", script], text=True)
    return [lan for lan in map(ipaddress.IPv4Interface, lines.splitlines())
            if any(lan.network.subnet_of(space) for space in PRIVATE)]


def latest(folder):
    record = json.loads((folder / "latest.json").read_text(encoding="utf-8"))
    revision = record["build"]
    if not re.fullmatch("[0-9A-F]{8}", revision):
        raise ValueError("Invalid build ID")
    package = folder / f"{NAME}-{revision}.ipa"
    # The translated ARM64 text alone is ~74 MiB before compression.
    limit = 96 if record.get("aot", {}).get("enabled") is True else 32
    if package.is_symlink() or package.stat().st_size > limit*1024*1024:
        raise ValueError("Unexpected IPA file")
    data = package.read_bytes()
    if hashlib.sha256(data).hexdigest() != record["sha256"]:
        raise ValueError("IPA differs from the verified build")
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        info = plistlib.loads(archive.read(f"Payload/{NAME}.app/Info.plist"))
        if info["PSBuild"] != revision or info["CFBundleIdentifier"] != "dev.peaksouls.deviceprobe":
            raise ValueError("Unexpected app metadata")
    return revision, data


def present_qr(url, image_path, banner, no_open=False):
    """Render a temporary QR PNG for url, print banner + path, and optionally open it."""
    segno.make_qr(url, error="m").save(str(image_path), scale=9, border=4)
    print(f"{banner}\n{image_path}", flush=True)
    if not no_open:
        os.startfile(image_path)


class Download(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass  # Keep the token and the phone's IP out of logs.

    def reply(self, body):
        if self.path != self.server.path:
            self.send_error(404)
            return
        data = self.server.payload
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Content-Disposition", f'attachment; filename="{NAME}.ipa"')
        self.send_header("Cache-Control", "private, no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        if body:
            self.wfile.write(data)
            if not self.server.network.is_loopback:
                print("Sent IPA. Press Ctrl+C to stop sharing.", flush=True)

    def do_GET(self):
        self.reply(True)

    def do_HEAD(self):
        self.reply(False)


class Transfer(ThreadingHTTPServer):
    allow_reuse_address = False

    def __init__(self, lan, payload):
        self.network = lan.network
        self.path = f"/{secrets.token_urlsafe(16)}/{NAME}.ipa"
        self.payload = payload
        super().__init__((str(lan.ip), 0), Download)
        self.timeout = 0.5
        self.url = f"http://{lan.ip}:{self.server_port}{self.path}"

    def verify_request(self, request, client_address):
        request.settimeout(4)
        return ipaddress.ip_address(client_address[0]) in self.network


def private_interface(ip=None):
    options = private_lans()
    candidates = [lan for lan in options if not ip or str(lan.ip) == ip]
    if len(candidates) != 1:
        choices = ", ".join(str(lan.ip) for lan in options) or "no eligible private IPv4 interface"
        raise ValueError(f"Choose one private LAN with --ip. Detected {choices}")
    return candidates[0]


def share(folder, ip=None, minutes=15, no_open=False):
    revision, payload = latest(folder)
    with Transfer(private_interface(ip), payload) as server:
        image = folder / f"transfer-{secrets.token_hex(4)}.png"
        try:
            present_qr(
                server.url,
                image,
                f"Build {revision}. Scan on the same LAN. Expires in {minutes} min. Ctrl+C stops it.",
                no_open,
            )
            deadline = time.monotonic() + 60*minutes
            while time.monotonic() < deadline:
                server.handle_request()
        finally:
            image.unlink(missing_ok=True)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--ip")
    p.add_argument("--minutes", type=int, default=15, choices=range(1,61))
    p.add_argument("--no-open", action="store_true")
    args = p.parse_args()
    try:
        share(BUILD, **vars(args))
    except (OSError, ValueError, KeyError, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        p.exit(1, f"Transfer unavailable. {error}\nRun python peak.py build to create a fresh IPA.\n")
    except KeyboardInterrupt:
        print("Transfer closed.")
