"""Project-only Win64 metadata reader for the pinned Recomp-Framework."""
from pathlib import Path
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
