"""Project-only Win64 metadata reader for the pinned Recomp-Framework."""
from collections import Counter
from pathlib import Path
import struct
from types import ModuleType


# Limit the adaptation to the pinned reader's two source lines. Keep upstream
# section loading, relocations and unwind parsing unchanged.
_SECTION_SCAN = '''        pdata_section = sections_by_name[".pdata"]
        pdata_bytes = self.read(self.base + pdata_section.virtual_address, pdata_section.virtual_size)'''


def exception_table(binary, raw):
    """The x64 directory can occupy only part of its containing section."""
    table = next((d for d in binary.data_directories if d.type.name == "EXCEPTION_TABLE"), None)
    if table is None or not table.size:
        return b""
    if not table.rva or table.size % 12:
        raise ValueError("Invalid x64 exception directory or partial 12-byte record")
    sections = [s for s in binary.sections
                if s.virtual_address <= table.rva < s.virtual_address + s.virtual_size]
    if len(sections) != 1:
        raise ValueError("Expected one section containing the x64 exception directory")
    section = sections[0]
    offset = table.rva - section.virtual_address
    if offset + table.size > min(section.virtual_size, section.size):
        raise ValueError("Exception directory exceeds the section's file-backed range")
    start = section.offset + offset
    end = start + table.size
    if end > len(raw):
        raise ValueError("Truncated x64 exception directory")
    return raw[start:end]


def load_reader(framework):
    """Load the trusted Python reader, never native code from the input image."""
    path = Path(framework) / "win64/tools/pe.py"
    source = path.read_text(encoding="utf-8")
    if source.count(_SECTION_SCAN) != 1:
        raise RuntimeError("The pinned PE reader changed. Review the exception directory adapter.")
    source = source.replace(_SECTION_SCAN, "        pdata_bytes = exception_table(binary, raw)")
    module = ModuleType("pe")
    module.__file__ = str(path)
    module.exception_table = exception_table
    exec(compile(source, str(path), "exec"), module.__dict__)
    return module


def check_slots(original, moved, imports):
    """Compare two data-only mappings. No address is called or made executable."""
    delta = moved.base - original.base
    if (not delta or moved.entry != original.entry + delta or
            not original.is_code(original.entry) or not moved.is_code(moved.entry)):
        raise ValueError("Invalid image base or unmapped entry point")
    expected = Counter(f"{dll}!{name}" for dll, names in imports.items() for name in names)
    if (Counter(original.iat.values()) != expected or
            moved.iat != {slot + delta: name for slot, name in original.iat.items()}):
        raise ValueError("Import slots disagree with the PE descriptors or changed after rebasing")
    if moved.relocs != [slot + delta for slot in original.relocs]:
        raise ValueError("Relocation table changed after rebasing")

    def pointer(image, address):
        data, offset = image.seg(address)
        if data is None or offset + 8 > len(data):
            raise ValueError("Unmapped or truncated DIR64 slot")
        return struct.unpack_from("<Q", data, offset)[0]

    for slot in original.iat:
        pointer(original, slot)
        pointer(moved, slot + delta)
    for slot in original.relocs:
        expected_pointer = (pointer(original, slot) + delta) % (1 << 64)
        if pointer(moved, slot + delta) != expected_pointer:
            raise ValueError("DIR64 value did not move by the image base delta")


def check_mapping(path, framework, imports):
    reader = load_reader(framework)
    image = reader.PE(str(path))
    # Cross the 32-bit boundary to catch accidental truncation in x64 fixups.
    moved = reader.PE(str(path), base=image.base + (1 << 32))
    check_slots(image, moved, imports)
    tail = 0
    for _, address, size, _, raw, _ in image.sections:
        if size > raw:
            data = image.mem[address]
            if len(data) != size or any(data[raw:]):
                raise ValueError("Uninitialized section tail was not zero-filled")
            tail += size - raw
    return dict(executable_ranges=len(image.code_ranges), mapped_entry=True,
                zero_filled_bytes=tail, runtime_function_records=len(image.pdata),
                dir64_checked=len(image.relocs), import_slots_checked=len(image.iat))
