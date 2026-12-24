import json
from pathlib import Path
import tempfile
import unittest

from tools.crash import LIMIT, NAME, detailed_summary, summary


class CrashSummaryTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.path = self.folder / "probe.ips"
        self.header = {"app_name": NAME, "bug_type": "309", "app_version": "0.3.0"}

    def test_only_bounded_crash_fields(self):
        frames = [{"imageIndex": 0, "imageOffset": 8, "symbol": "helper"}] * 100
        frames += [{"imageIndex": 1, "imageOffset": 0x6E04, "symbol": "-[PSRenderTest runWithDevice:queue:]"}]
        body = {"procName": NAME, "procPath": "PRIVATE", "incident": "PRIVATE",
                "exception": {"type": "EXC_BAD_ACCESS", "signal": "SIGSEGV"},
                "termination": {"namespace": "SIGNAL", "code": 11},
                "usedImages": [{"name": "system"}, {"name": NAME, "path": "PRIVATE"}],
                "threads": [{"frames": [{"imageIndex": 1, "symbol": "PRIVATE"}]},
                            {"frames": frames, "threadState": "PRIVATE"}], "faultingThread": 1}
        self.path.write_text(json.dumps(self.header) + "\n" + json.dumps(body))
        result = summary(self.path, self.folder)
        self.assertIn("EXC_BAD_ACCESS SIGSEGV", result)
        self.assertIn("PeakSoulsProbe +0x6e04  -[PSRenderTest runWithDevice:queue:]", result)
        self.assertNotIn("PRIVATE", result)
        self.assertLessEqual(len(result.splitlines()), 8)

    def test_skip_unrelated_report_before_parsing_body(self):
        for changes in ({"app_name": "OtherApp"}, {"bug_type": "288"}):
            self.path.write_text(json.dumps(self.header | changes) + "\ninvalid body")
            with self.assertRaisesRegex(ValueError, "not a PeakSoulsProbe"):
                summary(self.path, self.folder)

    def test_skip_oversized_file(self):
        with self.path.open("wb") as stream:
            stream.truncate(LIMIT + 1)
        with self.assertRaisesRegex(ValueError, "16 MiB"):
            summary(self.path, self.folder)

    def test_detailed_summary_registers_and_generated_source(self):
        gen = self.folder / "gen"
        gen.mkdir()
        (gen / "code_0007.c").write_text("\n\nvoid F_140123450(CPU *c) {\n}\n", encoding="ascii")
        frames = [
            {"imageIndex": 1, "imageOffset": 0x100 + i * 4, "symbol": f"_PSAOT_F_14012345{i}"}
            for i in range(8)
        ]
        body = {
            "procName": NAME,
            "exception": {"type": "EXC_BAD_ACCESS", "signal": "SIGSEGV"},
            "termination": {"namespace": "SIGNAL", "code": 11},
            "usedImages": [{"name": "system"}, {"name": NAME}],
            "threads": [{
                "frames": frames,
                "threadState": {
                    "pc": {"value": 0x104000100},
                    "lr": {"value": 0x104000200},
                    "sp": {"value": 0x16f000000},
                    "far": {"value": 0x8},
                    "x": [{"value": 0x11}, {"value": 0x22}],
                    "flavor": "PRIVATE_STRING",
                },
            }],
            "faultingThread": 0,
        }
        self.path.write_text(json.dumps(self.header) + "\n" + json.dumps(body))
        result = detailed_summary(self.path, self.folder, gen_dir=gen)
        self.assertIn("Regs   pc=0x104000100  lr=0x104000200  sp=0x16f000000  far=0x8", result)
        self.assertIn("Args   x0=0x11  x1=0x22", result)
        self.assertIn("[code_0007.c:3]", result)
        self.assertIn("Fault 7", result)
        self.assertNotIn("PRIVATE_STRING", result)
