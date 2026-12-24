"""Exception-directory and PE mapping regressions using synthetic metadata."""
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace as Record
import unittest

from tools import pe_reader


def metadata(offset=0, size=24, virtual=160, raw=160):
    section = Record(name=".pdata", virtual_address=4096, offset=16, size=raw, virtual_size=virtual)
    table = Record(type=Record(name="EXCEPTION_TABLE"), rva=4096 + offset, size=size)
    return Record(sections=[section], data_directories=[table])


class ReaderTests(unittest.TestCase):
    def test_trailing_bytes_are_not_function_entries(self):
        rows = struct.pack("<6I", 1, 2, 4, 5, 6, 8)
        data = bytes(16) + rows + b"x" * 136
        self.assertEqual(pe_reader.exception_table(metadata(), data), rows)

    def test_directory_can_start_inside_a_differently_named_section(self):
        binary = metadata(offset=4)
        binary.sections[0].name = ".rdata"
        binary.sections.insert(0, Record(name=".pdata", virtual_address=2048, virtual_size=100))
        self.assertEqual(pe_reader.exception_table(binary, bytes(range(176))), bytes(range(20, 44)))

    def test_reject_partial_outside_virtual_raw_and_truncated(self):
        for binary, data in (
            (metadata(size=23), bytes(176)),
            (metadata(offset=200), bytes(300)),
            (metadata(offset=8, virtual=31), bytes(176)),
            (metadata(offset=8, raw=31), bytes(176)),
            (metadata(), bytes(39)),
        ):
            with self.subTest(binary=binary), self.assertRaises(ValueError):
                pe_reader.exception_table(binary, data)

    def test_empty_and_ambiguous(self):
        binary = metadata(size=0)
        self.assertEqual(pe_reader.exception_table(binary, b""), b"")
        binary.data_directories.clear()
        self.assertEqual(pe_reader.exception_table(binary, b""), b"")
        binary = metadata()
        binary.sections *= 2
        with self.assertRaises(ValueError):
            pe_reader.exception_table(binary, bytes(176))

    def test_unknown_framework_fails_before_running_source(self):
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "win64/tools/pe.py"
            source.parent.mkdir(parents=True)
            source.write_text("raise AssertionError()", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "reader changed"):
                pe_reader.load_reader(folder)


def mapping(delta=0):
    base = 0x140000000 + delta
    data = bytes(64) + struct.pack("<Q", base + 72)
    return Record(
        base=base,
        entry=base + 16,
        is_code=lambda address: address == base + 16,
        iat={base + 24: "a.dll!#1", base + 32: "a.dll!#1", base + 40: "b.dll!Name"},
        relocs=[base + 64],
        seg=lambda address: (data, address - base),
    )


class MappingTests(unittest.TestCase):
    imports = {"a.dll": ["#1", "#1"], "b.dll": ["Name"]}

    def test_duplicates_and_ordinal_imports_at_two_bases(self):
        pe_reader.check_slots(mapping(), mapping(1 << 32), self.imports)

    def test_entry_duplicate_loss_moved_slot_or_bad_fixup_rejected(self):
        source = mapping()
        for field, value in (
            ("entry", source.entry),
            ("iat", source.iat),
            ("relocs", source.relocs),
            ("seg", lambda _: (bytes(8), 0)),
            ("seg", lambda _: (bytes(7), 0)),
            ("seg", lambda _: (None, 0)),
        ):
            moved = mapping(1 << 32)
            setattr(moved, field, value)
            with self.subTest(field=field), self.assertRaises(ValueError):
                pe_reader.check_slots(source, moved, self.imports)
        with self.assertRaisesRegex(ValueError, "Import slots"):
            pe_reader.check_slots(source, mapping(1 << 32), {**self.imports, "a.dll": ["#1"]})
