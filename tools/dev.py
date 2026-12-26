"""Build, install and report session for a trusted private network."""
from dataclasses import dataclass
from datetime import datetime
from functools import cached_property
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import ipaddress
import json
import os
import plistlib
import re
import secrets
import subprocess
import sys
import threading
import time
import uuid
import zipfile
import zlib

import lief

from tools import config, crash, share

ROOT = config.ROOT
BUILD = config.BUILD
WEB = ROOT / "tools" / "phone"
MAX_POST = 32768
MAX_REPORT_CHARS = 24000
MAX_REPORT_LINES = 320
MAX_IMAGE = 16 * 1024 * 1024
IMAGE_TYPES = {
    "image/png": ".png",
    "image/jpeg": ".jpg",
    "image/webp": ".webp",
    "image/heic": ".heic",
    "image/heif": ".heif",
}


def valid_image_magic(mime, data):
    if mime == "image/png":
        return data.startswith(b"\x89PNG\r\n\x1a\n")
    if mime == "image/jpeg":
        return data.startswith(b"\xff\xd8\xff")
    if mime == "image/webp":
        return len(data) >= 12 and data[:4] == b"RIFF" and data[8:12] == b"WEBP"
    if mime in ("image/heic", "image/heif"):
        return len(data) >= 12 and data[4:8] == b"ftyp"
    return False


@dataclass(frozen=True)
class Build:
    phase: str
    revision: str = ""
    version: str = ""
    test: int = 0
    ipa: bytes = b""
    executable_uuid: str = ""

    @property
    def filename(self):
        return f"{config.APP_NAME}-{self.revision}.ipa"

    @cached_property
    def crc32(self):
        return zlib.crc32(self.ipa)


def verified(folder):
    revision, ipa = share.latest(folder)
    with zipfile.ZipFile(io.BytesIO(ipa)) as archive:
        info = plistlib.loads(archive.read(f"Payload/{config.APP_NAME}.app/Info.plist"))
        binary = lief.MachO.parse(archive.read(f"Payload/{config.APP_NAME}.app/{config.APP_NAME}"))
        # If the build lacks a unique UUID the page can still compare versions.
        executable_uuid = ""
        if binary and len(binary) == 1 and binary.at(0).has_uuid:
            executable_uuid = str(uuid.UUID(bytes=bytes(binary.at(0).uuid.uuid)))
    record = json.loads((folder/"latest.json").read_text(encoding="utf-8"))
    if record["build"] != revision:
        raise ValueError("Build changed while loading the IPA")
    return Build("ready", revision, info["CFBundleShortVersionString"], int(record["device_test"]),
                 ipa, executable_uuid)


def inputs(fast=False):
    """Watch source and checks, excluding outputs, the venv and third_party."""
    paths = [ROOT / "peak.py"]
    folders = list(config.WATCH_SRC_DIRS)
    archive = config.AOT_ARCHIVE
    if archive.is_file():
        paths.append(archive)
    if fast:
        paths.extend(ROOT / "tools" / name for name in (
            "build_ios.py", "build_movie.py", "config.py", "depot_codec.py",
            "recomp_camera.py", "recomp_input.py", "recomp_stage.py", "recomp_ui.py", "winmodule.py",
        ))
    else:
        folders += [ROOT / "tests", ROOT / "tools"]
    for folder in folders:
        if folder.is_dir():
            paths.extend(p for p in folder.iterdir() if p.is_file() and p.suffix in
                         {".c", ".m", ".h", ".py", ".metal", ".json", ".txt"})
    snapshot = []
    for path in sorted(set(paths)):
        stat = path.stat()
        snapshot.append((str(path), stat.st_mtime_ns, stat.st_size))
    return tuple(snapshot)


def rebuild(folder, fast=False):
    # Each run gets a fresh interpreter, so edits to the build scripts take effect.
    log = folder / "dev-build.log"
    cmd = [sys.executable, "-B", ROOT/"peak.py", "build"]
    if fast:
        cmd.append("--fast")
    with log.open("wb") as stream:
        result = subprocess.run(cmd, cwd=ROOT,
                                env=dict(os.environ, PYTHONUTF8="1", PYTHONUNBUFFERED="1"),
                                stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
        errors = [line for line in lines if re.search(r"error|failed|unsupported: \{.+\}", line, re.I)]
        for line in (errors[:4] or lines[-4:]):
            print(line[:200])
        print(f"Full build output  {log}", flush=True)
        return Build("failed")
    try:
        return verified(folder)
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as error:
        print(f"Cannot publish build. {error}", flush=True)
        return Build("failed")


def watch(server, repeat, fast=False):
    previous = None
    while time.monotonic() < server.deadline:
        try:
            current = inputs(fast=True) if fast else inputs()
            if previous != current:
                server.build = Build("building")
                if previous is not None:
                    time.sleep(.6)
                    if current != (inputs(fast=True) if fast else inputs()):
                        continue
                started = time.monotonic()
                print("\nBuilding (fast)..." if fast else "\nBuilding and running tests...", flush=True)
                result = rebuild(server.folder, fast=True) if fast else rebuild(server.folder)
                if repeat and current != (inputs(fast=True) if fast else inputs()):
                    print("Sources changed during the build. Checking again.", flush=True)
                    previous = ()
                    continue
                server.build = result
                previous = current
                if result.phase == "ready":
                    print(f"Ready on the phone page  |  {result.revision}  |  v{result.version}"
                          f"  |  {time.monotonic()-started:.1f}s", flush=True)
                else:
                    print("\nBuild failed. Downloads paused. Last good IPA preserved.", flush=True)
                if repeat:
                    print("Watching for edits. Keep the same Safari tab open.", flush=True)
        except FileNotFoundError:
            # Editors may briefly remove an input during an atomic save.
            server.build = Build("failed")
            previous = ()
        if not repeat:
            while time.monotonic() < server.deadline:
                time.sleep(.5)
            return
        time.sleep(.65)


def format_report(payload, folder):
    kind = payload["kind"]
    if kind == "crash":
        return crash.describe(payload["meta"], payload["data"], folder)
    if kind != "results":
        raise ValueError("Unknown report")
    report = payload["text"].strip()
    lines = report.splitlines()
    if not 3 <= len(lines) <= MAX_REPORT_LINES or not all(line.isprintable() and len(line) <= 512 for line in lines):
        raise ValueError("Unexpected results")
    match = re.fullmatch(r"PeakSouls \d{2,4} · ([0-9A-F]{8}) \| .{1,100}", lines[0])
    if not match:
        raise ValueError("Unknown results format")
    if " | Recovered crash log · iOS " in lines[0]:
        if (len(report) > MAX_REPORT_CHARS or not lines[1].startswith("Previous session ") or
                "Session log:" not in lines or not any(re.match(r"^\[(?:\+\d+\.\d+s\]\[|fault\])", line)
                                                      for line in lines)):
            raise ValueError("Incomplete recovered session")
    elif " | Scholar startup · iOS " in lines[0]:
        # Accept both direct Valve AOT startup reports (including trailing peak memory/perf lines)
        # and periodic memory checkpoints.
        is_direct = (
            any(line.startswith("Direct Valve Steamworks:") for line in lines)
            and any(re.fullmatch(r"Relaunch \d+, exit requested [01], code \d+", line) for line in lines)
        )
        is_checkpoint = lines[1].startswith(("Reached the compiled entry.", "Stopped by user at "))
        if len(report) > MAX_REPORT_CHARS or not (is_direct or is_checkpoint):
            raise ValueError("Incomplete startup report")
    elif (len(lines) > 40 or len(report) > 2400 or lines[1] not in ("ALL PASSED", "FAILED")):
        raise ValueError("Unknown results format")
    revision = match[1]
    if not (folder/f"{config.APP_NAME}-{revision}.ipa").is_file():
        raise ValueError("No matching IPA")
    return revision, "\n".join(lines)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass  # The request URL contains the session secret.

    def send(self, code, data=b"", mime="text/plain", filename=None):
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Referrer-Policy", "same-origin")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy", "default-src 'self'; img-src 'self' data: blob:; base-uri 'none'; "
                         "frame-ancestors 'none'; form-action 'none'; object-src 'none'")
        if filename:
            self.send_header("Content-Disposition", f'attachment; filename="{filename}"')
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(data)

    def json(self, fields):
        self.send(200, json.dumps(fields).encode(), "application/json")

    def route(self):
        if (self.headers.get("Host") != self.server.host or time.monotonic() >= self.server.deadline
                or not self.path.startswith(self.server.prefix)):
            return None
        return self.path[len(self.server.prefix):]

    def do_GET(self):
        route = self.route()
        build = self.server.build
        if route in self.server.assets:
            self.send(200, *self.server.assets[route])
        elif route == "status":
            self.json(dict(phase=build.phase, build=build.revision, version=build.version,
                           test=build.test, size=len(build.ipa), crc32=build.crc32,
                           executableUUID=build.executable_uuid,
                           seconds=self.server.seconds_left()))
        elif build.phase == "ready" and route == build.filename:
            self.send(200, build.ipa, "application/octet-stream", build.filename)
            if self.command == "GET":
                print(f"Sent {build.filename}. Waiting for device feedback.", flush=True)
        else:
            self.send(404)

    do_HEAD = do_GET

    def do_POST(self):
        if self.headers.get("Transfer-Encoding") or len(self.headers.get_all("Content-Length", [])) != 1:
            return self.send(400)
        route = self.route()
        length_raw = self.headers["Content-Length"]
        if not re.fullmatch("[0-9]{1,8}", length_raw):
            return self.send(413)
        length = int(length_raw)
        if route == "screenshot":
            if not 0 < length <= MAX_IMAGE:
                return self.send(413)
            if self.headers.get("Origin") != "http://" + self.server.host:
                return self.send(403)
            mime = self.headers.get_content_type()
            ext = IMAGE_TYPES.get(mime)
            if not ext:
                return self.send(403)
            body = self.rfile.read(length)
            if len(body) != length or not valid_image_magic(mime, body):
                return self.send(400)
            current = self.server.build.revision or "unknown"
            stamp = datetime.now()
            folder = self.server.folder / "reports"
            try:
                folder.mkdir(exist_ok=True)
                path = folder / f"{stamp:%Y%m%d-%H%M%S-%f}-screenshot{ext}"
                with path.open("xb") as file:
                    file.write(body)
            except OSError:
                return self.send(500)
            print(f"\n{stamp:%Y-%m-%d %H:%M:%S} | screenshot | {current} | {len(body)} B\nSaved {path}\n", flush=True)
            return self.json(dict(build=current, file=path.name, bytes=len(body)))

        if not 0 < length <= 2 * MAX_POST:
            return self.send(413)
        # Drain small rejected bodies too. Closing a Windows socket with unread
        # request data can reset the connection before the error reaches Safari.
        body = self.rfile.read(length)
        if route != "report":
            return self.send(404)
        if (self.headers.get("Origin") != "http://" + self.server.host
                or self.headers.get_content_type() != "application/json"):
            return self.send(403)
        if length > MAX_POST:
            return self.send(413)
        if len(body) != length:
            return self.send(400)
        try:
            payload = json.loads(body)
            revision, text = format_report(payload, self.server.folder)
        except (ValueError, KeyError, TypeError, IndexError, AttributeError, RecursionError):
            return self.send(400)
        current = self.server.build.revision
        match = "current" if revision == current else "other" if re.fullmatch("[0-9A-F]{8}", revision) else "unknown"
        stamp = datetime.now()
        title = f"{stamp:%Y-%m-%d %H:%M:%S} | {payload['kind']} | {revision} ({match})"
        folder = self.server.folder / "reports"
        try:
            folder.mkdir(exist_ok=True)
            path = folder / f"{stamp:%Y%m%d-%H%M%S-%f}-{payload['kind']}.txt"
            with path.open("x", encoding="utf-8") as file:
                file.write(f"{title}\n{text}\n")
        except OSError:
            return self.send(500)
        print(f"\n{title}\n{text}\nSaved {path.name}\n", flush=True)
        self.json(dict(build=revision, match=match))


def phone_address(value):
    """Only an individual private address may supplement the LAN allowlist."""
    if value is None:
        return None
    try:
        peer = ipaddress.IPv4Address(value.removesuffix("/32"))
    except ValueError:
        raise ValueError("Use the phone's single private IPv4 address, optionally with /32.") from None
    if not any(peer in block for block in share.PRIVATE):
        raise ValueError("The phone's VPN address must be in 10/8, 172.16/12 or 192.168/16.")
    return peer


def configured_peer(root, override, local):
    """Keep the phone address on this PC. PC-only sessions skip the saved setting."""
    if local and override is not None:
        raise ValueError("Cannot combine --vpn-peer with --local.")
    if local or override is not None:
        return override
    try:
        return (root / "local" / "vpn-peer.txt").read_text(encoding="utf-8-sig").strip()
    except FileNotFoundError:
        return None


class Session(ThreadingHTTPServer):
    allow_reuse_address = False

    def __init__(self, lan, folder, minutes, vpn_peer=None):
        self.network = lan.network
        if lan.ip.is_loopback and vpn_peer is not None:
            raise ValueError("Cannot combine --vpn-peer with --local.")
        self.vpn_peer = phone_address(vpn_peer)
        self.folder = folder
        self.deadline = time.monotonic() + 60*minutes if minutes else float("inf")
        self.build = Build("building")
        self.prefix = "/" + secrets.token_urlsafe(24) + "/"
        self.assets = {
            "": ((WEB/"index.html").read_bytes(), "text/html; charset=utf-8"),
            "phone.css": ((WEB/"phone.css").read_bytes(), "text/css; charset=utf-8"),
            "phone.js": ((WEB/"phone.js").read_bytes(), "text/javascript; charset=utf-8"),
            "Cinzel.ttf": ((config.FONTS_DIR/"Cinzel.ttf").read_bytes(), "font/ttf"),
            "EBGaramond.ttf": ((config.FONTS_DIR/"EBGaramond.ttf").read_bytes(), "font/ttf"),
        }
        super().__init__((str(lan.ip), 0), Handler)
        self.host = f"{lan.ip}:{self.server_port}"
        self.url = "http://" + self.host + self.prefix

    def seconds_left(self):
        if self.deadline == float("inf"):
            return None
        return max(0, int(self.deadline-time.monotonic()))

    def verify_request(self, request, client_address):
        request.settimeout(6)
        source = ipaddress.ip_address(client_address[0])
        return source in self.network or source == self.vpn_peer


def serve(args):
    if args.ip and args.local:
        raise RuntimeError("Choose either --ip or --local.")
    try:
        lan = ipaddress.IPv4Interface("127.0.0.1/32") if args.local else share.private_interface(args.ip)
        BUILD.mkdir(exist_ok=True)
        peer = configured_peer(ROOT, args.vpn_peer, args.local)
        session = Session(lan, BUILD, args.minutes, peer)
    except ValueError as exc:
        raise RuntimeError(str(exc)) from exc
    with session as server:
        qr = BUILD / f"dev-{secrets.token_hex(4)}.png"
        worker = threading.Thread(target=server.serve_forever, args=(.2,), daemon=True)
        worker.start()
        try:
            duration = f"{args.minutes} min" if args.minutes else "No time limit"
            print(f"PeakSouls dev  |  {duration}  |  Ctrl+C stops the session", flush=True)
            if server.vpn_peer is not None:
                print("One private VPN address allowed in addition to the local subnet.", flush=True)
            if args.local:
                print(f"PC only  {server.url}", flush=True)
                if not args.no_open:
                    os.startfile(server.url)
            else:
                share.present_qr(server.url, qr, "Scan once on trusted Wi-Fi. Keep this QR private.", args.no_open)
            watch(server, not args.no_watch, fast=getattr(args, "fast", False))
        finally:
            server.shutdown()
            worker.join()
            qr.unlink(missing_ok=True)
            print("Dev session closed.", flush=True)
