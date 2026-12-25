"""Probe Scholar 9527516's projection and camera motion in isolation.

Set PEAKSOULS_TEST_GAME to a local Game directory. Only synthetic camera
state enters the emulator. No game process, renderer or profile is needed.
"""
from math import cos, sin
import os
from pathlib import Path
import struct
from typing import NamedTuple
import unittest


GAME = os.environ.get("PEAKSOULS_TEST_GAME")
SCRATCH, STACK, RETURN = 0x100000, 0x10F008, 0x10D000
CURRENT, PREVIOUS, MATRIX = 0x101000, 0x102000, 0x103000
PROJECTION = 0x140AE7AB0
CAMERA_MOTION = 0x140B9A900
SUBMIT_PASS = 0x140B9ACF8
SIZES = ((1311, 603), (1312, 604), (1280, 720))


class Pose(NamedTuple):
    x: float = 0
    y: float = 0
    z: float = 0
    jitter: float = 0
    yaw: float = 0


def transform(point, matrix):
    return tuple(sum(value * matrix[4 * row + col] for row, value in enumerate(point))
                 for col in range(4))


def screen_point(point, pose, projection):
    dx, dy, dz = (a - b for a, b in zip(point, pose[:3]))
    c, s = cos(pose.yaw), sin(pose.yaw)
    x, y, z, w = transform((c * dx - s * dz, dy, s * dx + c * dz, 1), projection)
    return ((1 + x / w) / 2, (1 - y / w) / 2, z / w, 1)


@unittest.skipUnless(GAME, "Set PEAKSOULS_TEST_GAME to a matching Game directory")
class ScholarCamera(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import lief
        import unicorn
        from unicorn import x86_const as x86

        pe = lief.PE.parse(str(Path(GAME) / "DarkSoulsII.exe"))
        base = pe.optional_header.imagebase
        # All probe addresses refer to this build, including the stop before submission.
        if (base, pe.header.time_date_stamps, pe.optional_header.sizeof_image) != (
                0x140000000, 1663233821, 30892032):
            raise ValueError("Camera probe requires Scholar build 9527516")
        cls.x86 = x86
        uc = cls.uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_64)
        uc.mem_map(base, pe.optional_header.sizeof_image)
        for section in pe.sections:
            if section.name in (".text", ".rdata", ".data"):
                uc.mem_write(base + section.virtual_address, bytes(section.content))
        uc.mem_map(SCRATCH, 0x10000)

        # Return scratch space for the pass payload. Stop before any renderer call.
        def allocate(uc, address, size, context):
            sp = uc.reg_read(x86.UC_X86_REG_RSP)
            uc.reg_write(x86.UC_X86_REG_RAX, MATRIX)
            uc.reg_write(x86.UC_X86_REG_RIP, struct.unpack("<Q", uc.mem_read(sp, 8))[0])
            uc.reg_write(x86.UC_X86_REG_RSP, sp + 8)

        allocator = 0x140B79C10
        uc.hook_add(unicorn.UC_HOOK_CODE, allocate, begin=allocator, end=allocator)
        uc.hook_add(unicorn.UC_HOOK_CODE, lambda uc, *_: uc.emu_stop(), begin=RETURN, end=RETURN)

    def setUp(self):
        self.uc.mem_write(SCRATCH, bytes(0x10000))

    def camera(self, ptr, size, pose, flag=0, extra=0.0):
        c, s = cos(pose.yaw), sin(pose.yaw)
        self.uc.mem_write(ptr, struct.pack("<16f", c, 0, -s, 0, 0, 1, 0, 0,
                                          s, 0, c, 0, pose.x, pose.y, pose.z, 1))
        self.uc.mem_write(ptr + 0x50, struct.pack("<fffIIfffB3xff", 1.0, 0.1, 1000.0,
                                                 *size, 0, 0, 0, flag, pose.jitter, extra))

    def run_camera(self, start, rcx, rdx, stop=RETURN):
        x86 = self.x86
        self.uc.reg_write(x86.UC_X86_REG_RSP, STACK)
        self.uc.mem_write(STACK, struct.pack("<Q", RETURN))
        self.uc.reg_write(x86.UC_X86_REG_RCX, rcx)
        self.uc.reg_write(x86.UC_X86_REG_RDX, rdx)
        self.uc.emu_start(start, stop, count=20000)
        pc = self.uc.reg_read(x86.UC_X86_REG_RIP)
        self.assertIn(pc, (stop, RETURN))
        if pc == RETURN and stop != RETURN:
            return None
        return struct.unpack("<16f", self.uc.mem_read(MATRIX, 64))

    def motion(self, strength):
        lens, context = 0x104000, 0x105000
        self.uc.mem_write(lens + 0xF0, struct.pack("<f", 1.0))
        self.uc.mem_write(lens + 0x6C, struct.pack("<f", strength))
        self.uc.mem_write(context + 0x3E8, struct.pack("<Q", CURRENT))
        self.uc.mem_write(STACK + 0x30, struct.pack("<Q", PREVIOUS))
        self.uc.reg_write(self.x86.UC_X86_REG_R8, 0x31)
        self.uc.reg_write(self.x86.UC_X86_REG_R9, 1)
        return self.run_camera(CAMERA_MOTION, lens, context, SUBMIT_PASS)

    def test_projection_offset_is_one_scalar(self):
        for width, height in SIZES:
            for flag, jitter, expected in ((0, 0, 0), (0, 0.25, 0.25),
                                           (0, -0.25, -0.25), (1, 0.25, -0.25)):
                with self.subTest(size=(width, height), flag=flag, jitter=jitter):
                    self.camera(CURRENT, (width, height), Pose(jitter=jitter), flag, extra=-0.35)
                    m = self.run_camera(PROJECTION, CURRENT, MATRIX)
                    for z, depth in ((0.1, 0), (1000.0, 1)):
                        x, y, d, w = transform((0, 0, z, 1), m)
                        self.assertAlmostEqual(x / w * width / 2, expected, places=5)
                        self.assertAlmostEqual(-y / w * height / 2, expected, places=5)
                        self.assertAlmostEqual(d / w, depth, places=5)

    def test_camera_reprojects_raw_depth_including_jitter(self):
        poses = (
            (Pose(), Pose()),
            (Pose(jitter=0.25), Pose(jitter=-0.25)),
            (Pose(x=0.1), Pose()),
            (Pose(y=0.1), Pose()),
            (Pose(y=0.1, z=-0.05, jitter=-0.25), Pose(x=0.1, y=0.05, jitter=0.25)),
            (Pose(yaw=0.15, jitter=0.25), Pose(yaw=-0.05, jitter=-0.25)),
        )
        for size in SIZES:
            for current, previous in poses:
                with self.subTest(size=size, current=current, previous=previous):
                    self.camera(CURRENT, size, current)
                    self.camera(PREVIOUS, size, previous)
                    now = self.run_camera(PROJECTION, CURRENT, MATRIX)
                    prior = self.run_camera(PROJECTION, PREVIOUS, MATRIX)
                    motion = self.motion(1.0)
                    self.assertIsNotNone(motion)
                    for point in ((0, 0, 0.5), (0.1, 0.1, 1), (0.3, -0.4, 2), (-2, 3, 100)):
                        old = transform(screen_point(point, current, now), motion)
                        expected = screen_point(point, previous, prior)
                        for i, pixels in enumerate(size):
                            error = (old[i] / old[3] - expected[i]) * pixels
                            self.assertLess(abs(error), 0.001)

    def test_zero_strength_skips_camera_submission(self):
        for p in (CURRENT, PREVIOUS):
            self.camera(p, SIZES[0], Pose())
        self.assertIsNotNone(self.motion(1.0))
        self.assertIsNone(self.motion(0.0))
