import struct
import unittest
from types import SimpleNamespace

import capstone

from tools.recomp_caves import (
    carry_dispatch_flags, collect_targets, guard_render_queries, guard_shared_returns,
    section_tail_blocks, switch_tables, switch_targets,
)


class DispatchFlags(unittest.TestCase):
    def test_split_compare_preserves_flags_on_each_taken_tail(self):
        jump = "missing_func(c, 0x140358415ull, 0x14035840eull); return;"
        stores = " ".join(f"C.carried_{f} = {f};" for f in ("cf", "zf", "sf", "of", "pr"))
        for prefix, suffix in (("", ""), ("{ C.rcx = R_rcx; ", " }"), ("if (zf) { { ", " } }")):
            with self.subTest(prefix=prefix):
                result = carry_dispatch_flags(prefix + jump + suffix)
                self.assertEqual(result, prefix + stores + " " + jump + suffix)
                self.assertEqual(carry_dispatch_flags(result), result)

    def test_call_with_local_continuation_does_not_transfer_flags(self):
        call = ("PUSHL(0x140123456ull); { C.rsp = R_rsp; "
                "missing_func(c, 0x140358415ull, 0x140123451ull); R_rsp = C.rsp; }")
        self.assertEqual(carry_dispatch_flags(call), call)


class RenderQueries(unittest.TestCase):
    def test_scoped_idempotent_guards(self):
        def body(pc, off):
            return (f"void F_{pc}(CPU *c) {{\n    c->fn = 0x{pc}ull;\n"
                    f"    rd8((uint64_t)(R_rcx + 0x{off}ull));\n}}\n")
        other = body("14096f600", "28")
        source = body("14096f520", "28") + other + body("14096f560", "28") + body("14096f5b0", "29")
        guarded = guard_render_queries(source)
        self.assertIn(other, guarded)
        self.assertEqual(guarded.count("PSRecompMissingQuery(c, 0)"), 2)
        self.assertEqual(guarded.count("PSRecompMissingQuery(c, 1)"), 1)
        self.assertEqual(guarded, guard_render_queries(guarded))
        with self.assertRaises(RuntimeError):
            guard_render_queries(body("14096f520", "30"))


class SectionTails(unittest.TestCase):
    def test_only_control_transfers_identify_candidates_in_data(self):
        source = """    R_rbp = (uint64_t)(0x14155b614ull);
    { uint64_t v = __atomic_exchange_n((uint64_t *)(uintptr_t)(uint64_t)(R_rsp), R_rbp, __ATOMIC_SEQ_CST); }
    R_rax = (uint64_t)((uint64_t)0x14155b780ull);
    R_rcx = (uint64_t)(0x14155b740ull);
    { uint64_t v = __atomic_exchange_n((uint64_t *)(uintptr_t)(uint64_t)(R_rsp), R_rdx, __ATOMIC_SEQ_CST); }
    missing_func(c, 0x14155b729ull, 0x14014c17eull);
    missing_func(c, 0x14017e0d6ull, 0x140000010ull);
"""
        pending, outside = set(), set()
        collect_targets(source, pending, outside)
        self.assertEqual(pending, {0x14017e0d6})
        self.assertEqual(outside, {0x14155b614, 0x14155b729})

    def test_exact_bounds_and_rejection_of_unbacked_or_unrelated_bytes(self):
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        md.detail = True
        start, dest = 0x14155b000, 0x140001010
        raw = bytearray(b"\xcc"*0x400)
        stack = bytes.fromhex("48 8d 64 24 08")
        tail = stack + bytes.fromhex("ff 64 24 f8")
        direct = stack + b"\xe9" + struct.pack("<i", dest - (start+0x24a))
        for offset, block in [(0,tail), (0x220,tail), (0x240,direct), (0x260,stack+b"\xc3"),
                              (0x280,stack+b"\xe9"+bytes(4)), (0x2a0,b"\xc3"+tail), (0x3fc,stack[:4])]:
            raw[offset:offset+len(block)] = block
        image = SimpleNamespace(
            bin=SimpleNamespace(optional_header=SimpleNamespace(file_alignment=0x200)),
            sections=[(".rdata",start,0x500,0,len(raw),0)],
            read=lambda a,n: bytes(raw[a-start:a-start+n]),
            is_code=lambda a: a==dest,
        )
        refs = {start+i for i in [0,0x220,0x240,0x260,0x280,0x2a0,0x3fc,0x410]}
        self.assertEqual(section_tail_blocks(image,md,refs),
                         {start+0x220:start+0x229, start+0x240:start+0x24a})
        self.assertFalse(section_tail_blocks(image,md,set()))
        self.assertFalse(image.is_code(start+0x220))


class SharedReturns(unittest.TestCase):
    def test_return_jumping_to_shared_code_keeps_the_original_pc(self):
        source = "PUSHL(0x140392c63ull); { C.rsp = R_rsp; F_140391fe0(c); R_rsp = C.rsp; }\n"
        pc = 0x140392c63
        def guarded(raw, dest):
            image = SimpleNamespace(seg=lambda va: (raw, va - pc) if pc <= va < pc + len(raw) else (None, 0))
            result = guard_shared_returns(source, {dest}, image)
            self.assertEqual(guard_shared_returns(result, {dest}, image), result)
            return result

        # Test 116 returns to a short jump directly over a second call.
        for raw, dest in [(b"\xeb\x05", pc + 7),
                          (b"\xe9" + struct.pack("<i", -25), pc - 20),
                          (b"\xeb\x00\xe9\x00\x00\x00\x00", pc + 7)]:
            result = guarded(raw, dest)
            self.assertIn("C.resume_at = 0x140392c63ull; C.resume_rsp = C.rsp + 8;", result)
            self.assertEqual(result.count("F_140391fe0(c)"), 1)
        for raw in (b"\xeb\xfe", b"\xeb", b"\xe9\x02", b"\x90", b"\xeb\x06"):
            self.assertEqual(guarded(raw, pc + 7), source)

    def test_scoped_resume_only_for_shared_guest_calls(self):
        for call in ("F_140b0db30(c);", "call_ind(c, t);",
                     "missing_func(c, 0x14034a1c0ull, 0x14014bc5full);"):
            with self.subTest(call=call):
                source = "    PUSHL(0x140b0d954ull); { C.rsp = R_rsp; " + call + " R_rsp = C.rsp; }\n"
                self.assertEqual(guard_shared_returns(source, set()), source)
                guarded = guard_shared_returns(source, {0x140b0d954})
                self.assertIn("C.rsp = R_rsp; { uint64_t ps_pc = C.resume_at, ps_sp = C.resume_rsp;", guarded)
                self.assertIn("C.resume_at = 0x140b0d954ull; C.resume_rsp = C.rsp + 8; " + call, guarded)
                self.assertIn(call + " C.resume_at = ps_pc; C.resume_rsp = ps_sp; } R_rsp = C.rsp;", guarded)
                self.assertEqual(guard_shared_returns(guarded, {0x140b0d954}), guarded)

    def test_import_and_unflushed_stack(self):
        source = "PUSHL(0x1406dc642ull); { C.rsp = R_rsp; I_kernel32_dll_TlsGetValue(c); } R_rsp += 8;\n"
        self.assertEqual(guard_shared_returns(source, {0x1406dc642}), source)
        with self.assertRaisesRegex(RuntimeError, "Unflushed guest stack"):
            guard_shared_returns("PUSHL(0x1406dc642ull); F_140000123(c);", {0x1406dc642})


class Image:
    base = 0x140000000

    def __init__(self, offset, *rvas):
        self.payload = bytes(offset) + struct.pack(f"<{len(rvas)}I", *rvas)

    def read(self, address, size):
        start = address - self.base
        assert 0 <= start <= start + size <= len(self.payload)
        return self.payload[start:start + size]

    def is_code(self, address):
        return 0x10 <= address - self.base < len(self.payload)

    def code_end(self, address):
        return self.base + len(self.payload)


class SwitchRecovery(unittest.TestCase):
    load = """    R_rcx = (uint32_t)(rd32((uint64_t)(R_rdx + R_rax*4u + 0x91ull)));
    { uint64_t a = R_rcx, b = R_rdx, r; r = a + b; R_rcx = r; }
"""

    def test_indirect_tail_and_unpatched_dispatch(self):
        tail = "    { uint64_t t = R_rcx; C.ret_target = t; return call_ind_tail(c); }"
        self.assertEqual(switch_tables(self.load + tail), {0x91})
        self.assertEqual(switch_tables(self.load + "    call_ind(c, t);"), {0x91})

    def test_ignore_unrelated_reads_and_already_local_switches(self):
        self.assertFalse(switch_tables(self.load.replace("b = R_rdx", "b = R_rbx") + "call_ind(c, t);"))
        self.assertFalse(switch_tables(self.load + "switch (t) { default: call_ind(c, t); }"))
        self.assertFalse(switch_tables(self.load + "return;\n}\nvoid other() { call_ind_tail(c); }"))

    def test_unaligned_and_adjacent_tables(self):
        image = Image(0x91, 0x11, 0x12, 0x12, 0x30, 0x44, 0, 0x77)
        expected = {image.base + i for i in (0x11, 0x12, 0x30, 0x44)}
        self.assertEqual(switch_targets(image, {0x91, 0x9d}), expected)

    def test_stop_at_section_edge_and_reject_noncode_or_singletons(self):
        image = Image(0x80, 0x17, 0x24)
        self.assertEqual(switch_targets(image, {0x80}), {image.base + 0x17, image.base + 0x24})
        self.assertFalse(switch_targets(image, {0x08, 0x84, 0x90}))
        self.assertFalse(switch_targets(Image(0x80, 0x18, 0x18, 0, 0x19), {0x80}))
