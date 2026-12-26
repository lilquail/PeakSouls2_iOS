"""Loopback-only checks for the phone install server and bounded feedback reports."""
from contextlib import redirect_stdout
from http.client import HTTPConnection
import io
import ipaddress
import json
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch
import zlib

from tools import config, dev


class DevTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(redirect_stdout(io.StringIO()))
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.server = dev.Session(ipaddress.IPv4Interface("127.0.0.1/32"), self.folder, 1)
        self.addCleanup(self.server.server_close)
        worker = threading.Thread(target=self.server.serve_forever, args=(0.01,), daemon=True)
        worker.start()
        self.addCleanup(worker.join, 2)
        self.addCleanup(self.server.shutdown)
        self.ready = dev.Build("ready", "11223344", "0.109.0", 109, b"test-only")
        (self.folder / self.ready.filename).write_bytes(self.ready.ipa)
        self.headers = {"Origin": "http://" + self.server.host, "Content-Type": "application/json"}
        self.results = {
            "kind": "results",
            "text": "PeakSouls 109 · 11223344 | Offline diagnostics · iOS 27.3\nALL PASSED\nGame files Linked",
        }

    def request(self, route, payload=None, headers=None):
        conn = HTTPConnection(*self.server.server_address, timeout=3)
        try:
            path = route if route.startswith("/") else self.server.prefix + route
            if payload is None:
                conn.request("GET", path, headers=headers or {})
            else:
                conn.request("POST", path, json.dumps(payload), headers or self.headers)
            response = conn.getresponse()
            return response.status, response.read()
        finally:
            conn.close()

    def test_ios_cpu_resolution_and_safe_aot_flags(self):
        with patch.dict("os.environ", {}, clear=True):
            self.assertEqual(config.resolve_ios_cpu(), "apple-a12")
            self.assertEqual(
                config.resolve_ios_cpu(archive_opt="-O2 -mcpu=apple-a18 -DRT_RELAX_FP"),
                "apple-a18",
            )
            self.assertEqual(
                config.resolve_ios_cpu("apple-a15", archive_opt="-O2 -mcpu=apple-a18"),
                "apple-a15",
            )
        with patch.dict("os.environ", {"PEAKSOULS_IOS_CPU": "apple-a16"}, clear=True):
            self.assertEqual(config.resolve_ios_cpu(archive_opt="-O2 -mcpu=apple-a18"), "apple-a16")
            self.assertEqual(config.resolve_ios_cpu("apple-a13"), "apple-a13")
        with self.assertRaises(ValueError):
            config.resolve_ios_cpu("apple-a99")
        for flag in ("-DRT_RELAX_FP", "-fno-stack-protector", "-fno-math-errno", "-fno-trapping-math"):
            self.assertIn(flag, config.AOT_SAFE_FLAGS)

    def test_install_targets_classic_when_pal_is_installed(self):
        self.assertIn(b"Open in AltStore Classic", self.request("")[1])
        code, script = self.request("phone.js")
        self.assertEqual(code, 200)
        self.assertIn(b"altstore-classic://install?url=", script)
        self.assertNotIn(b"altstore://install", script)

    def test_routed_phone_is_opt_in_and_limited_to_one_address(self):
        lan = ipaddress.IPv4Interface("192.168.10.5/24")
        with patch.object(dev.ThreadingHTTPServer, "__init__", return_value=None), patch.object(
            dev.Session, "server_port", 8080, create=True
        ):
            for peer in (None, "10.8.0.2", "10.8.0.2/32"):
                server = dev.Session(lan, self.folder, 1, peer)
                self.assertEqual(server.network, lan.network)
                self.assertTrue(server.verify_request(Mock(), ("192.168.10.4", 5050)))
                self.assertEqual(server.verify_request(Mock(), ("10.8.0.2", 5050)), peer is not None)
                for other in ("10.8.0.3", "172.16.0.7", "192.168.11.4", "203.0.113.8"):
                    self.assertFalse(server.verify_request(Mock(), (other, 5050)))

    def test_vpn_rejects_ranges_public_addresses_and_local_mode(self):
        for value in (
            "", "10.8.0.0/24", "10.8.0.2/16", "10.8.0.1/32/32",
            "10.1.1.2,10.1.1.3", "0.0.0.0", "127.0.0.1", "172.32.0.1", "8.8.8.8", "::1",
        ):
            with self.subTest(value=value), self.assertRaises(ValueError):
                dev.phone_address(value)
        with self.assertRaisesRegex(ValueError, "--local"):
            dev.Session(ipaddress.IPv4Interface("127.0.0.1/32"), self.folder, 1, "10.8.0.2")

    def test_saved_vpn_peer_is_local_and_can_be_overridden(self):
        self.assertIsNone(dev.configured_peer(self.folder, None, False))
        path = self.folder / "local" / "vpn-peer.txt"
        path.parent.mkdir()
        path.write_text("10.8.0.2/32\n", encoding="utf-8-sig")
        self.assertEqual(dev.configured_peer(self.folder, None, False), "10.8.0.2/32")
        self.assertEqual(dev.configured_peer(self.folder, "10.8.0.3", False), "10.8.0.3")
        self.assertIsNone(dev.configured_peer(self.folder, None, True))
        with self.assertRaises(ValueError):
            dev.configured_peer(self.folder, "10.8.0.2", True)

    def test_build_changes_without_changing_the_page(self):
        self.assertIn(b"Send to Windows", self.request("")[1])
        self.assertEqual(self.request(self.ready.filename)[0], 404)
        self.server.build = self.ready
        self.assertEqual(json.loads(self.request("status")[1])["build"], self.ready.revision)
        self.assertEqual(self.request(self.ready.filename), (200, self.ready.ipa))
        self.server.build = dev.Build("failed")
        self.assertEqual(self.request(self.ready.filename)[0], 404)
        self.server.build = dev.Build("ready", "AABBCCDD", "0.109.0", 109, b"updated")
        self.assertEqual(self.request(self.ready.filename)[0], 404)
        self.assertEqual(self.request(self.server.build.filename), (200, b"updated"))

    def test_status_checksum_and_uuid_track_active_build(self):
        executable_uuid = "00112233-4455-6677-8899-aabbccddeeff"
        self.server.build = dev.Build("ready", "AABBCCDD", "0.109.0", 109, b"123456789", executable_uuid)
        status = json.loads(self.request("status")[1])
        self.assertEqual(status["executableUUID"], executable_uuid)
        self.assertEqual(status["size"], 9)
        self.assertEqual(status["crc32"], 0xCBF43926)
        self.server.build = dev.Build("building")
        status = json.loads(self.request("status")[1])
        self.assertEqual(status["executableUUID"], "")
        self.assertEqual(status["crc32"], zlib.crc32(b""))

    def test_no_access_outside_session(self):
        for path in ("/", "/status", "../latest.json", "reports", "latest.json", "report"):
            self.assertEqual(self.request(path)[0], 404)
        self.assertEqual(self.request("status", headers={"Host": "example.org"})[0], 404)
        self.assertEqual(self.request("/report", self.results)[0], 404)
        self.server.deadline = 0
        self.assertEqual(self.request("status")[0], 404)
        self.assertEqual(self.request("report", self.results)[0], 404)

    def test_reject_unexpected_input(self):
        self.assertEqual(
            self.request("report", self.results, {"Origin": "http://example.org", "Content-Type": "application/json"})[0],
            403,
        )
        self.assertEqual(self.request("report", self.results, {"Origin": self.headers["Origin"]})[0], 403)
        self.assertEqual(self.request("report", {"text": "x" * dev.MAX_POST})[0], 413)
        for invalid in (
            {"kind": "crash", "meta": {"name": "Other"}, "data": {}},
            {},
            self.results | {"text": "clipboard contents"},
            self.results | {"text": self.results["text"] + "\n\x1b[31m"},
            self.results | {"text": self.results["text"].replace("11223344", "DEADBEEF")},
        ):
            self.assertEqual(self.request("report", invalid)[0], 400)
        self.assertFalse((self.folder / "reports").exists())

    def test_scholar_aot_startup_report_and_checkpoint(self):
        self.server.build = self.ready
        lines = [
            "PeakSouls 119 · 11223344 | Scholar startup · iOS 27.3",
            "Scholar stopped. Reopen PeakSouls before another game session.",
            "ARM64 draws 216, presents 60, shaders 217, textures 421, pipelines 12, hardware BC 1, kuser traps 0",
            "Direct Valve Steamworks: ready 1, ticket returned 1/1",
            "Relaunch 0, exit requested 0, code 0",
            "App sampled peak 936.7 MiB",
        ]
        code, reply = self.request("report", {"kind": "results", "text": "\n".join(lines)})
        self.assertEqual((code, json.loads(reply)["match"]), (200, "current"))

        checkpoint = "\n".join([
            "PeakSouls 109 · 11223344 | Scholar startup · iOS 27.3",
            "Reached the compiled entry. Last sample at 10 s.",
            "Displayed 60 frames, footprint 412.0 MiB, sampled peak 420.5 MiB.",
        ])
        code, reply = self.request("report", {"kind": "results", "text": checkpoint})
        self.assertEqual((code, json.loads(reply)["match"]), (200, "current"))

        # Long session reports (>4096 chars) must not be truncated by the textarea or rejected.
        html = self.request("")[1].decode("utf-8")
        self.assertIn(f'maxlength="{dev.MAX_REPORT_CHARS}"', html)
        long_lines = lines + ["Session log:"] + [
            f"[+{i * 5}.00s][sample] submitted {i * 300}, displayed {i * 300}, age ms 10/10, GPU errors 0, Metal 580 MiB"
            for i in range(1, 90)
        ]
        long_lines += [
            "Battery timeline • elapsed/active seconds, level, power, FPS cap, thermal",
            "0/0 35% charging 30 nominal start",
            "32 earlier readings omitted",
            *(f"{i*60}/{i*60-120} 45% unplugged 30 fair" for i in range(33, 159)),
            "9540/9420 30% unplugged 30 fair stop",
        ]
        long_text = "\n".join(long_lines)
        self.assertGreater(len(long_text), 8000)
        code, reply = self.request("report", {"kind": "results", "text": long_text})
        self.assertEqual((code, json.loads(reply)["match"]), (200, "current"))
        saved = (self.folder / "reports").glob("*-results.txt")
        self.assertTrue(any(long_text in path.read_text(encoding="utf-8") for path in saved))

    def test_recovered_session_and_pending_stop(self):
        self.server.build = self.ready
        prefix = "PeakSouls 124 · 11223344 | "
        stopped = (prefix + "Scholar startup · iOS 27.3\nStopped by user at 7 s.\n"
                   "Displayed 165 frames, footprint 450 MiB, sampled peak 460 MiB.")
        recovery = (prefix + "Recovered crash log · iOS 27.3\n"
                    "Previous session terminated unexpectedly before returning to the launcher.\n\n"
                    "Session log:\n[+0.00s][log] session begin\n[+2.32s][aot] enter guest")
        for text in (stopped, stopped + "\nStop still pending at 167 frames", recovery,
                     recovery + "\n[+5.20s][sample] frame 300" * 60 + "\nLast checkpoint\n" + stopped):
            code, reply = self.request("report", {"kind": "results", "text": text})
            self.assertEqual((code, json.loads(reply)["match"]), (200, "current"))
        for text in (recovery.split("[+")[0], recovery + "\n\x1b", recovery + "\n" + "x" * 513):
            self.assertEqual(self.request("report", {"kind": "results", "text": text})[0], 400)

    def test_return_results_and_old_crash(self):
        self.server.build = self.ready
        code, reply = self.request("report", self.results)
        self.assertEqual((code, json.loads(reply)["match"]), (200, "current"))
        with patch("tools.crash.lookup", return_value=("AABBCCDD", [(0x100, 0x200, "_render")])):
            code, reply = self.request(
                "report",
                {
                    "kind": "crash",
                    "meta": {"app_name": "PeakSoulsProbe", "app_version": "0.109.0", "bug_type": "309"},
                    "data": {
                        "procName": "PeakSoulsProbe",
                        "procPath": "PRIVATE",
                        "usedImages": [{"name": "PeakSoulsProbe"}],
                        "threads": [
                            {
                                "triggered": True,
                                "frames": [
                                    {"imageIndex": 0, "imageOffset": 0x104, "originalIndex": 8},
                                    {"imageIndex": 0, "imageOffset": 0x200},
                                ],
                            }
                        ],
                    },
                },
            )
        self.assertEqual(code, 200)
        self.assertEqual(json.loads(reply), {"build": "AABBCCDD", "match": "other"})
        reports = list((self.folder / "reports").glob("*.txt"))
        self.assertEqual(len(reports), 2)
        text = "\n".join(p.read_text(encoding="utf-8") for p in reports)
        self.assertNotIn("PRIVATE", text)
        self.assertIn("Fault 8  PeakSoulsProbe +0x104  _render +0x4 (local)", text)
        self.assertIn("+0x200  ?", text)

    def test_screenshot_upload_and_validation(self):
        self.server.build = self.ready
        png = b"\x89PNG\r\n\x1a\n" + b"\x00" * 32
        conn = HTTPConnection(*self.server.server_address, timeout=3)
        try:
            conn.request("POST", self.server.prefix + "screenshot", png,
                         {"Origin": self.headers["Origin"], "Content-Type": "image/png"})
            resp = conn.getresponse()
            body = resp.read()
            self.assertEqual(resp.status, 200)
            info = json.loads(body)
            self.assertEqual(info["build"], self.ready.revision)
            self.assertTrue(info["file"].endswith("-screenshot.png"))
            saved = self.folder / "reports" / info["file"]
            self.assertEqual(saved.read_bytes(), png)

            # Reject bad magic bytes, unsupported MIME, and wrong origin
            conn.request("POST", self.server.prefix + "screenshot", b"not-a-png",
                         {"Origin": self.headers["Origin"], "Content-Type": "image/png"})
            self.assertEqual(conn.getresponse().status, 400)
            conn.request("POST", self.server.prefix + "screenshot", png,
                         {"Origin": self.headers["Origin"], "Content-Type": "text/plain"})
            self.assertEqual(conn.getresponse().status, 403)
            conn.request("POST", self.server.prefix + "screenshot", png,
                         {"Origin": "http://example.org", "Content-Type": "image/png"})
            self.assertEqual(conn.getresponse().status, 403)
        finally:
            conn.close()

    def test_ios_cpu_resolution_and_safe_aot_flags(self):
        with patch.dict("os.environ", {}, clear=True):
            self.assertEqual(config.resolve_ios_cpu(), "apple-a12")
            self.assertEqual(
                config.resolve_ios_cpu(archive_opt="-O2 -mcpu=apple-a18 -DRT_RELAX_FP"),
                "apple-a18",
            )
            self.assertEqual(
                config.resolve_ios_cpu("apple-a15", archive_opt="-O2 -mcpu=apple-a18"),
                "apple-a15",
            )
        with patch.dict("os.environ", {"PEAKSOULS_IOS_CPU": "apple-a16"}, clear=True):
            self.assertEqual(config.resolve_ios_cpu(archive_opt="-O2 -mcpu=apple-a18"), "apple-a16")
            self.assertEqual(config.resolve_ios_cpu("apple-a13"), "apple-a13")
        with self.assertRaises(ValueError):
            config.resolve_ios_cpu("apple-a99")
        for flag in ("-DRT_RELAX_FP", "-fno-stack-protector", "-fno-math-errno", "-fno-trapping-math"):
            self.assertIn(flag, config.AOT_SAFE_FLAGS)
