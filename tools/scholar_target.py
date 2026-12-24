"""Target-specific constants and Recomp-Framework setup for Dark Souls II: Scholar of the First Sin."""
from __future__ import annotations

import os
import sys

from tools.config import FW, ROOT

TOOLS = ROOT / "tools"

# DarkSoulsII.exe's original .rdata IAT sits at 0x1410a6000..0x1410a6ce8, shifted by
# -0xa07e24 from .idata (0x141aade24..0x141aaeb0c). The last 8 slots (0x141aaeb1c+)
# are Arxan's own imports.
RDATA_IAT_SHIFT = 0x1AADE24 - 0x10A6000
GAME_IAT_LAST = 0x141AAEB0C

TEXT1_START = 0x140001000
TEXT1_END = 0x1410A5A00
TEXT2_START = 0x141AAF000
BIND_START = 0x141D43000
DEFAULT_ENTRY = 0x140C30BF8

# Occlusion query Begin/End/Poll functions guarded against unbacked wrappers.
RENDER_QUERY_GUARDS = (
    ("14096f520", "28", 0),
    ("14096f560", "28", 0),
    ("14096f5b0", "29", 1),
)


def is_text_va(addr: int) -> bool:
    return (TEXT1_START <= addr < TEXT1_END) or (TEXT2_START <= addr < BIND_START)


def setup_framework_paths() -> None:
    for p in (str(TOOLS), str(FW / "win64" / "tools"), str(FW / "tools")):
        if p not in sys.path:
            sys.path.insert(0, p)


def install_arxan_patches() -> None:
    """Install idempotent carry-flags and inverted-entry fixes on Recomp-Framework."""
    import translator.carried_flags as cf_mod

    if not getattr(cf_mod, "_ps_patched", False):
        orig = cf_mod.reads_flags_on_entry

        def arxan_reads_flags(tr, address):
            if not tr.carry_flags:
                return False
            # Arxan splits functions across .text #2 (TEXT2_START+) and non-.pdata caves,
            # passing EFLAGS through multiple unconditional hops into CMOVcc dispatchers.
            if address >= TEXT2_START or address not in tr.pe.pdata:
                return True
            return orig(tr, address)

        cf_mod.reads_flags_on_entry = arxan_reads_flags
        cf_mod._ps_patched = True

    import translator.codegen as cg_mod

    if not getattr(cg_mod, "_ps_entry_patched", False):
        orig_body = cg_mod.FuncGen.body

        def ordered_body(self):
            if self.instructions and self.instructions[0].address != self.addr:
                # Recomp-Framework sorts self.instructions by VA; if a cold region lies
                # below self.addr, jump straight to self.addr on entry.
                self.labels.add(self.addr)
                lines = orig_body(self)
                for idx, line in enumerate(lines):
                    if line.startswith("L_") and line.endswith(":;"):
                        lines.insert(idx, f"    goto L_{self.addr:x};")
                        break
                return lines
            return orig_body(self)

        cg_mod.FuncGen.body = ordered_body
        cg_mod._ps_entry_patched = True


def apply_rdata_iat_mirror(pe) -> None:
    for slot, name in list(pe.iat.items()):
        if slot <= GAME_IAT_LAST:
            pe.iat[slot - RDATA_IAT_SHIFT] = name


def load_translator(image: str, rebase: int | None = None, add_rdata_mirror: bool = True, quiet: bool = False):
    """Load Recomp-Framework's Translator with PeakSouls's PE reader and Arxan patches."""
    setup_framework_paths()
    import pe_reader

    sys.modules["pe"] = pe_reader.load_reader(FW)
    install_arxan_patches()
    from translator.discovery import Translator

    if quiet:
        with open(os.devnull, "w") as devnull:
            old_stdout = sys.stdout
            sys.stdout = devnull
            try:
                tr = Translator(image, rebase)
            finally:
                sys.stdout = old_stdout
    else:
        tr = Translator(image, rebase)

    if add_rdata_mirror:
        tr.carry_flags = True
        apply_rdata_iat_mirror(tr.pe)
    tr.funcs_set = set(tr.funcs)
    tr.funcs = tr.funcs_set
    return tr
