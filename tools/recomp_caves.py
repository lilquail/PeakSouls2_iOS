#!/usr/bin/env python3
"""Closure pass for Arxan cave micro-blocks and push-ret trampolines in build/recomp/gen/.

1. Finds indirect switch destinations and in-image missing_func targets across code_*.c.
   Translates them iteratively into code_caves_*.c, then registers them in tables.c and caves.h.
2. Rewrites `R_rsp += 8; { ... return; }` in functions that execute Arxan's
   `xchg [rsp], reg` (`__atomic_exchange_n(..., R_rsp, ...)`) to call
   `rt_arxan_ret(c, _ret_target)` so `push target; ret` jumps execute cleanly.
"""
from __future__ import annotations

import argparse
import collections
import os
from pathlib import Path
import re
import struct
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import config, scholar_target

FW = config.FW
GEN_DIR = config.GEN_DIR
DEFAULT_EXE = config.DEFAULT_GAME_DIR / "DarkSoulsII.exe"

RDATA_IAT_SHIFT = scholar_target.RDATA_IAT_SHIFT
GAME_IAT_LAST = scholar_target.GAME_IAT_LAST

MISSING_RE = re.compile(r"missing_func\(c, (0x14[01][0-9a-f]{6})ull")
LEA_TARGET_RE = re.compile(
    r"(?:(?:R_\w+|C\.\w+) = \(uint64_t\)\((?:\(uint64_t\))?|wrs64\([^,]+,\s*(?:\(uint64_t\))?\(?)(0x14[01][0-9a-f]{6})ull"
)
FUNC_DEF_RE = re.compile(r"^void F_([0-9a-f]+)\(CPU \*c\) \{", re.M)

# A guest return can land on a compiled entry or jump straight to one.
# A normal branch to the same PC must still run.
CALL_PUSH = re.compile(r"(?:PUSHL\(|PUSH\(c, )0x([0-9a-f]+)ull\);[^\n]*")
GUEST_CALL = re.compile(r"\b(?:F_[0-9a-f]+\(c\)|call_ind\(c, t\)|missing_func\(c, [^;]+\));")
STORE_FLAGS = "C.carried_cf = cf; C.carried_zf = zf; C.carried_sf = sf; C.carried_of = of; C.carried_pr = pr;"
DISPATCH_TAIL = re.compile(
    rf"(?<!{re.escape(STORE_FLAGS)} )missing_func\(c, 0x[0-9a-f]+ull, 0x[0-9a-f]+ull\); return;"
)


def carry_dispatch_flags(text: str) -> str:
    """Preserve the live comparison when a block continues via missing_func.

    The first pass cannot see entries discovered during closure. A split can
    fall between CMP and Jcc, so these jumps need the same flag handoff as
    direct jumps. Ordinary calls push a return address and resume inline.
    """
    return DISPATCH_TAIL.sub(STORE_FLAGS + r" \g<0>", text)


def shared_return(pc: int, entries: set[int], image) -> bool:
    """Match the direct jumps followed by the runtime's indirect dispatcher."""
    if pc in entries:
        return True
    if image is None:
        return False
    # A translated caller already contains the continuation after its call.
    # If its inline PC begins with JMP rel8/rel32, the return dispatcher can
    # also reach that continuation, even though the PC itself has no entry.
    for _ in range(32):
        data, offset = image.seg(pc)
        if data is None:
            return False
        if data[offset] == 0xEB and offset + 2 <= len(data):
            pc += 2 + struct.unpack_from("<b", data, offset + 1)[0]
        elif data[offset] == 0xE9 and offset + 5 <= len(data):
            pc += 5 + struct.unpack_from("<i", data, offset + 1)[0]
        else:
            return False
        if pc in entries:
            return True
    return False


def guard_shared_returns(text: str, entries: set[int], image=None) -> str:
    def wrap(match):
        line = match[0]
        if "C.resume_at =" in line or not shared_return(int(match[1], 16), entries, image):
            return line
        call = GUEST_CALL.search(line)
        if not call:
            return line  # imports consume their own return address
        if line.startswith("PUSHL(") and "C.rsp = R_rsp;" not in line[:call.start()]:
            raise RuntimeError(f"Unflushed guest stack before call returning to {match[1]}")
        # The non-V8 translator leaves CPU.resume_at/resume_rsp unused.
        # Save this pair in native locals so nesting and recursion restore
        # the previous frame. Never alter the guest's return address.
        guard = (
            "{ uint64_t ps_pc = C.resume_at, ps_sp = C.resume_rsp; "
            f"C.resume_at = 0x{match[1]}ull; C.resume_rsp = C.rsp + 8; "
            + call[0] + " C.resume_at = ps_pc; C.resume_rsp = ps_sp; }"
        )
        return line[:call.start()] + guard + line[call.end():]

    return CALL_PUSH.sub(wrap, text)


def guard_render_queries(text: str) -> str:
    """Keep the original Begin, End and Poll bodies for backed queries.

    The single-query producer can enqueue a null wrapper on CreateQuery
    failure. The four-entry ring can instead keep a wrapper with no backend.
    Check at execution time, including direct calls outside the packet loop.
    """
    for pc, offset, poll in scholar_target.RENDER_QUERY_GUARDS:
        start = text.find(f"void F_{pc}(CPU *c) {{\n")
        if start < 0:
            continue
        end = text.index("\n}", start)
        if "PSRecompMissingQuery" in text[start:end]:
            continue
        if f"rd8((uint64_t)(R_rcx + 0x{offset}ull))" not in text[start:end]:
            raise RuntimeError(f"Unexpected query layout in F_{pc}")
        marker = f"    c->fn = 0x{pc}ull;\n"
        pos = text.index(marker, start, end) + len(marker)
        guard = (
            "    if (!C.rcx || !rd64(C.rcx + 0x20ull)) {\n"
            "        extern void PSRecompMissingQuery(CPU *, int);\n"
            f"        PSRecompMissingQuery(c, {poll}); c->rsp += 8; return;\n"
            "    }\n"
        )
        text = text[:pos] + guard + text[pos:]
    return text


def patch_translation_units(entries: set[int], image) -> None:
    changed = 0
    for path in sorted(GEN_DIR.glob("code_*.c")):
        before = path.read_text(encoding="utf-8")
        after = carry_dispatch_flags(before)
        after = guard_shared_returns(after, entries, image)
        after = guard_render_queries(after)
        if after != before:
            path.write_text(after, encoding="utf-8", newline="\n")
            changed += 1
    print(f"Updated flag handoffs, returns and query guards in {changed} translation units", flush=True)

# Some MSVC switches compute image_base + table[index] in a different
# function from the case blocks. The normal in-function switch recognizer
# leaves an indirect tail transfer here. Its targets are RVAs, not relocated
# pointers, so neither the LEA scan nor the relocation scan can see them.
RVA_LOAD = re.compile(
    r"(?P<dst>R_\w+) = \(uint32_t\)\(rd32\(\(uint64_t\)\("
    r"(?P<base>R_\w+) \+ R_\w+\*4u \+ 0x(?P<table>[0-9a-f]+)ull\)\)\);"
)


def switch_tables(text: str) -> set[int]:
    tables = set()
    for load in RVA_LOAD.finditer(text):
        # Match the base addition and the following indirect jump in this
        # block only. Ordinary indexed reads and local switch/goto code stay
        # with the original translator.
        following = text[load.end():load.end() + 1536].split("\n}", 1)[0]
        dst, base = load["dst"], load["base"]
        if not following.lstrip().startswith(f"{{ uint64_t a = {dst}, b = {base}, r;"):
            continue
        if "switch (" in following.split("call_ind", 1)[0]:
            continue
        if re.search(r"\bcall_ind(?:_tail)?\(c[,)]", following):
            tables.add(int(load["table"], 16))
    return tables


def switch_targets(pe, tables: set[int]) -> set[int]:
    """Read contiguous, local code RVAs without crossing into the next table."""
    starts = sorted(pe.base + rva for rva in tables if pe.is_code(pe.base + rva))
    targets = set()
    for i, table in enumerate(starts):
        end = min(pe.code_end(table), table + 2048 * 4)
        if i + 1 < len(starts):
            end = min(end, starts[i + 1])
        entries = []
        for rva, in struct.iter_unpack("<I", pe.read(table, (end - table) // 4 * 4)):
            target = pe.base + rva
            if not pe.is_code(target) or abs(target - table) > 0x10000:
                break
            if table <= target < table + (len(entries) + 1) * 4:
                break
            entries.append(target)
        if len(entries) >= 2 and len(set(entries)) >= 2:
            targets.update(entries)
    return targets


def is_text_va(addr: int) -> bool:
    return scholar_target.is_text_va(addr)


XCHG_RSP_MARKER = "__atomic_exchange_n((uint64_t *)(uintptr_t)(uint64_t)(R_rsp),"
STACK_TARGET = re.compile(
    r"(R_\w+) = \(uint64_t\)\((?:\(uint64_t\))?(0x14[01][0-9a-f]{6})ull\);\s*"
    r"\{ uint64_t v = " + re.escape(XCHG_RSP_MARKER) + r" \1,"
)


def collect_targets(text: str, pending: set[int], outside: set[int]) -> None:
    """Distinguish control transfers from ordinary pointers to image data."""
    for m in MISSING_RE.finditer(text):
        target = int(m[1], 16)
        (pending if is_text_va(target) else outside).add(target)
    for m in LEA_TARGET_RE.finditer(text):
        target = int(m[1], 16)
        if is_text_va(target):
            pending.add(target)
    if XCHG_RSP_MARKER in text:
        for m in STACK_TARGET.finditer(text):
            target = int(m[2], 16)
            if not is_text_va(target):
                outside.add(target)


def section_tail_blocks(pe, md, targets: set[int]) -> dict[int, int]:
    """Bound referenced straight-line code in the last file-alignment unit.

    Scholar places some continuations after the contents of data sections.
    Give FuncGen the exact decoded extent, without extending PE code ranges,
    scanning arbitrary data for code, or changing the host's page permissions.
    """
    import capstone as cs
    from capstone import x86_const as x86

    blocks = {}
    alignment = pe.bin.optional_header.file_alignment
    for name, start, size, _, raw, _ in pe.sections:
        if name not in {".rdata", ".pdata", ".rsrc", ".idata"}:
            continue
        end = start + min(size, raw)
        for target in targets:
            if not max(start, end - alignment) <= target < end or pe.is_code(target):
                continue
            stack_used = False
            for ins in md.disasm(pe.read(target, end - target), target):
                if ins.id == x86.X86_INS_JMP:
                    op = ins.operands[0]
                    to_text = op.type == x86.X86_OP_IMM and is_text_va(op.imm) and pe.is_code(op.imm)
                    via_stack = (op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RSP
                                 and not op.mem.index and op.mem.disp == -8)
                    if stack_used and (to_text or via_stack):
                        blocks[target] = ins.address + ins.size
                    break
                if any(ins.group(g) for g in (cs.CS_GRP_JUMP, cs.CS_GRP_CALL, cs.CS_GRP_RET,
                                               cs.CS_GRP_INT, cs.CS_GRP_IRET)):
                    break
                stack_used |= any(op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RSP
                                  for op in ins.operands)
    return blocks


RET_STMT_RE = re.compile(r"R_rsp \+= 8; \{ ([^}]+)return; \}")
OLD_ARXAN_RET_RE = re.compile(r"\{ uint64_t _at = rds64\(R_rsp\); R_rsp \+= 8; ([^}]+)rt_arxan_ret\(c, _at\); return; \}")
TAIL_DIRECT_RE = re.compile(r"\{ ([^{}]*?)(F_[0-9a-f]+)\(c\); [^{}]*\} \{ [^{}]*return; \}")
TAIL_IND_RE = re.compile(r"\{ ([^{}]*?)call_ind\(c, t\); [^{}]*\} \{ [^{}]*return; \}")
TAIL_MISSING_RE = re.compile(r"\{ ([^{}]*?)(missing_func\(c, [^{};]+\)); [^{}]*\} \{ [^{}]*return; \}")


def rewrite_arxan_push_ret(fn_body: str) -> str:
    # 1. Fix Recomp-Framework register-promoter bug on ALL tail calls:
    #    never flush stale promoted locals back into C after a tail call returns!
    fn_body = TAIL_DIRECT_RE.sub(r"{ \1__attribute__((musttail)) return \2(c); }", fn_body)
    fn_body = TAIL_IND_RE.sub(
        r"{ \1" + STORE_FLAGS + " "
        r"C.ret_target = t; __attribute__((musttail)) return call_ind_tail(c); }",
        fn_body,
    )
    fn_body = TAIL_MISSING_RE.sub(r"{ \1\2; return; }", fn_body)

    # 2. Rewrite `ret` in Arxan / non-.pdata functions to `musttail rt_arxan_ret_tail`.
    m = FUNC_DEF_RE.match(fn_body)
    addr = int(m.group(1), 16) if m else 0
    is_arxan = (
        addr >= scholar_target.TEXT2_START
        or XCHG_RSP_MARKER in fn_body
        or "cf = C.carried_cf;" in fn_body
        or "wrs64((uint64_t)(R_rsp + 0x10ull)" in fn_body
    )
    if not is_arxan:
        return fn_body

    def repl(m: re.Match[str]) -> str:
        save = m.group(1)
        return (
            "{ uint64_t _at = rds64(R_rsp); R_rsp += 8; "
            + save
            + STORE_FLAGS + " "
            + "C.ret_target = _at; __attribute__((musttail)) return rt_arxan_ret_tail(c); }"
        )

    fn_body = OLD_ARXAN_RET_RE.sub(repl, fn_body)
    if "rt_arxan_ret_tail(" in fn_body:
        return fn_body
    return RET_STMT_RE.sub(repl, fn_body)


def patch_push_ret_in_file(path: Path) -> bool:
    txt = path.read_text(encoding="utf-8")
    parts = re.split(r"(?m)(?=^void F_[0-9a-f]+\(CPU \*c\) \{)", txt)
    changed = False
    for i in range(1, len(parts)):
        new_p = rewrite_arxan_push_ret(parts[i])
        if new_p != parts[i]:
            parts[i] = new_p
            changed = True
    if changed:
        out = "".join(parts)
        decls = ""
        if "rt_arxan_ret_tail(" in out and "void rt_arxan_ret_tail(CPU *c);" not in out:
            decls += "void rt_arxan_ret_tail(CPU *c);\n"
        if "call_ind_tail(" in out and "void call_ind_tail(CPU *c);" not in out:
            decls += "void call_ind_tail(CPU *c);\n"
        if decls:
            out = out.replace('#include "funcs.h"\n', '#include "funcs.h"\n' + decls, 1)
        path.write_text(out, encoding="utf-8", newline="\n")
    return changed


def is_truncated_fn(fn_body: str) -> bool:
    lines = [l.strip() for l in fn_body.splitlines() if l.strip()]
    if len(lines) < 2:
        return False
    body = [l for l in lines[1:-1] if not l.startswith(("uint64_t cf = 0", "c->fn = ", "cf = C.carried_cf;"))]
    while body and re.fullmatch(r"(?:(?:C\.\w+(?:\[\d+\])? = [RX]_\w+;)\s*)+", body[-1]):
        body.pop()
    last = body[-1] if body else ""
    return not any(k in last for k in ("return;", "return ", "goto L_", "bad_insn(", "bad_jump(", "missing_func(", "cpu_syscall_trap("))


LBL_RE = re.compile(r"^L_([0-9a-f]+):;")


def is_inverted_entry(fn_body: str) -> bool:
    """True when Recomp-Framework emitted a lower-VA basic block BEFORE the function entry with no goto."""
    m = FUNC_DEF_RE.match(fn_body)
    if not m:
        return False
    entry = int(m.group(1), 16)
    for line in fn_body.splitlines()[1:]:
        s = line.strip()
        if not s or s.startswith(("uint64_t ", "uint32_t ", "int64_t ", "__m128", "double ", "c->fn =", "cf = C.carried_cf")):
            continue
        lm = LBL_RE.match(s)
        return bool(lm and int(lm.group(1), 16) < entry)
    return False


def fix_truncated_in_files(tr, FuncGen, code_files: list[Path]) -> tuple[int, int]:
    fixed_fns = 0
    fixed_files = 0
    for p in code_files:
        txt = p.read_text(encoding="utf-8")
        parts = re.split(r"(?m)(?=^void F_[0-9a-f]+\(CPU \*c\) \{)", txt)
        changed = False
        for i in range(1, len(parts)):
            if not (is_truncated_fn(parts[i]) or is_inverted_entry(parts[i])):
                continue
            m = FUNC_DEF_RE.match(parts[i])
            if not m:
                continue
            a = int(m.group(1), 16)
            if not tr.pe.is_code(a):
                continue
            sec_end = scholar_target.TEXT1_END if a < scholar_target.TEXT1_END else scholar_target.BIND_START
            hi = min(sec_end, a + 0x400)
            tr.regions[a] = [(a, max(hi, a + 0x40))]
            try:
                body = FuncGen(tr, a).gen()
            except Exception:
                continue
            body = rewrite_arxan_push_ret(body)
            if not is_truncated_fn(body):
                # Preserve any trailing forward decls (e.g. `void ps_native_...`) attached to this chunk.
                tail_decls = "\n".join(
                    l for l in parts[i].splitlines()
                    if l.startswith("void ps_native_") and l.endswith(";")
                )
                parts[i] = body + "\n\n" + (tail_decls + "\n" if tail_decls else "")
                changed = True
                fixed_fns += 1
        if changed:
            out = "".join(parts)
            decls = ""
            if "rt_arxan_ret_tail(" in out and "void rt_arxan_ret_tail(CPU *c);" not in out:
                decls += "void rt_arxan_ret_tail(CPU *c);\n"
            if "call_ind_tail(" in out and "void call_ind_tail(CPU *c);" not in out:
                decls += "void call_ind_tail(CPU *c);\n"
            if decls:
                out = out.replace('#include "funcs.h"\n', '#include "funcs.h"\n' + decls, 1)
            p.write_text(out, encoding="utf-8", newline="\n")
            fixed_files += 1
    return fixed_fns, fixed_files


def check_image(image) -> None:
    table_text = (GEN_DIR / "tables.c").read_text(encoding="utf-8")
    if f'const char gimage_sha256[] = "{image.loaded_sha256}";' not in table_text:
        raise RuntimeError("The generated tables and input image differ. Use the same executable for both passes.")


def main() -> int:
    t0 = time.perf_counter()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=DEFAULT_EXE)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--extend", action="store_true", help="Add missing entries to a completed translation")
    modes.add_argument("--patch-only", action="store_true")
    modes.add_argument("--fix-empty", action="store_true")
    args = parser.parse_args()
    extend = args.extend
    scholar_target.setup_framework_paths()
    import pe_reader

    sys.modules["pe"] = pe_reader.load_reader(FW)
    if args.patch_only:
        image = sys.modules["pe"].PE(str(args.image))
        check_image(image)
        code_files = sorted(GEN_DIR.glob("code_*.c"))
        patched = sum(1 for p in code_files if patch_push_ret_in_file(p))
        entries = {int(a, 16) for p in code_files for a in FUNC_DEF_RE.findall(p.read_text(encoding="utf-8"))}
        patch_translation_units(entries, image)
        print(f"Patched {patched}/{len(code_files)} files in {time.perf_counter() - t0:.2f}s")
        return 0

    scholar_target.install_arxan_patches()
    from translator.codegen import FuncGen

    # 1. Collect all already-defined F_* functions and all in-image missing_func targets.
    existing: set[int] = set()
    pending: set[int] = set()
    outside: set[int] = set()
    tables: set[int] = set()
    code_files = sorted(GEN_DIR.glob("code_[0-9]*.c"))
    prior = sorted(GEN_DIR.glob("code_caves_*.c")) if extend else []
    prior_entries = set()
    for p in prior:
        prior_entries.update(int(a, 16) for a in FUNC_DEF_RE.findall(p.read_text(encoding="utf-8")))
    existing.update(prior_entries)
    for p in code_files + prior:
        txt = p.read_text(encoding="utf-8")
        tables.update(switch_tables(txt))
        for m in FUNC_DEF_RE.finditer(txt):
            existing.add(int(m.group(1), 16))
        collect_targets(txt, pending, outside)
    pending -= existing
    print(f"Found {len(existing)} existing funcs, {len(pending)} initial cave targets", flush=True)

    # 2. Load Translator once (with unified Arxan patches + .rdata IAT mirror).
    tr = scholar_target.load_translator(str(args.image), add_rdata_mirror=True, quiet=True)
    check_image(tr.pe)
    # Also recover all real vtable/function-pointer targets from PE relocations that
    # drop_mid_instruction_starts falsely dropped due to Arxan junk padding after `ret`.
    reloc_recovered = 0
    for slot in tr.pe.relocs:
        try:
            ptr = struct.unpack("<Q", tr.pe.read(slot, 8))[0]
        except Exception:
            continue
        if scholar_target.TEXT1_START <= ptr < scholar_target.BIND_START and ptr not in existing and tr.pe.is_code(ptr):
            if ptr not in pending:
                pending.add(ptr)
                reloc_recovered += 1
    print(f"Recovered {reloc_recovered} relocation-pointed functions (vtables/callbacks)", flush=True)
    tr.funcs_set = set(tr.funcs) | existing
    tr.funcs = tr.funcs_set
    tr.unsupported = collections.Counter()
    tr.imports_used = set()

    # 2b. Re-lift any truncated/empty functions in existing code_*.c (caused by bogus neighbor clipping).
    fixed_fns, fixed_files = (0, 0) if extend else fix_truncated_in_files(tr, FuncGen, sorted(GEN_DIR.glob("code_*.c")))
    print(f"Re-lifted {fixed_fns} truncated/empty functions across {fixed_files} files", flush=True)
    if args.fix_empty:
        return 0
    if fixed_fns:
        for p in sorted(GEN_DIR.glob("code_*.c")):
            txt = p.read_text(encoding="utf-8")
            tables.update(switch_tables(txt))
            collect_targets(txt, pending, outside)

    cases = switch_targets(tr.pe, tables)
    pending.update(cases - existing)
    print(f"Found {len(tables)} indirect switch tables with {len(cases)} distinct targets", flush=True)

    # 3. Iteratively translate newly discovered targets until closure.
    cave_bodies: dict[int, str] = {}
    tails: dict[int, int] = {}
    for rnd in range(20):
        tails.update(section_tail_blocks(tr.pe, tr.md, outside))
        outside.clear()
        pending.update(tails)
        batch = sorted(a for a in pending if a not in existing and a not in cave_bodies
                       and (a in tails or tr.pe.is_code(a)))
        if not batch:
            break
        tr.funcs_set.update(batch)
        for a in batch:
            # Do NOT clip to neighboring candidate starts (junk bytes after `ret` can sit
            # mid-instruction of a real function); FuncGen stops cleanly at ret/jmp/int3.
            hi = tails[a] if a in tails else min(tr.pe.code_end(a), a + 0x400)
            tr.regions[a] = [(a, hi)]

        new_targets: set[int] = set()
        for a in batch:
            try:
                body = FuncGen(tr, a).gen()
            except Exception as exc:
                if a in tails:
                    raise RuntimeError(f"Cannot translate section tail {a:#x}") from exc
                msg = str(exc).replace('"', "'")[:80]
                body = f'void F_{a:x}(CPU *c) {{ bad_insn(c, 0x{a:x}ull, "cave error: {msg}"); }}'
            body = rewrite_arxan_push_ret(body)
            cave_bodies[a] = body
            new_tables = switch_tables(body) - tables
            if new_tables:
                tables.update(new_tables)
                cases = switch_targets(tr.pe, tables)
                new_targets.update(cases - existing - cave_bodies.keys())
            collect_targets(body, new_targets, outside)
        new_targets.difference_update(existing, cave_bodies)
        print(f"  Round {rnd + 1}: lifted {len(batch)} caves, discovered {len(new_targets)} new targets", flush=True)
        pending = new_targets

    print(f"Referenced section-tail blocks: {len(tails)}", flush=True)
    missing_cases = cases - existing - cave_bodies.keys()
    if missing_cases:
        raise RuntimeError(f"Untranslated switch destinations: {len(missing_cases)}")
    if extend and not cave_bodies:
        patch_translation_units(existing, tr.pe)
        print("No new entries required.")
        return 0
    # A branch to a destination discovered in a later round was originally
    # emitted as missing_func. Re-emit with the complete set of entries so a
    # direct jump carries the guest flags and uses the normal tail transfer.
    for a, body in cave_bodies.items():
        if any(int(t, 16) in cave_bodies for t in MISSING_RE.findall(body)):
            cave_bodies[a] = rewrite_arxan_push_ret(FuncGen(tr, a).gen())
        if a in tails and ("bad_insn(" in cave_bodies[a] or is_truncated_fn(cave_bodies[a])):
            raise RuntimeError(f"Incomplete section-tail translation at {a:#x}")
    # 4. Write caves.h and code_caves_NNNN.c files (400 funcs per file) without touching funcs.h.
    if not extend:
        for old in GEN_DIR.glob("code_caves_*.c"):
            old.unlink()
    cave_addrs = sorted(cave_bodies)
    (GEN_DIR / "caves.h").write_text(
        "#pragma once\n"
        "void rt_arxan_ret(CPU *c, uint64_t target);\n"
        "void rt_arxan_ret_tail(CPU *c);\n"
        "void call_ind_tail(CPU *c);\n"
        + "".join(f"void F_{a:x}(CPU *c);\n" for a in sorted(prior_entries | cave_bodies.keys())),
        encoding="utf-8",
        newline="\n",
    )
    header = (
        '#include "cpu.h"\n'
        '#include "funcs.h"\n'
        '#include "caves.h"\n'
        '#pragma clang diagnostic ignored "-Wunused-label"\n'
        '#pragma clang diagnostic ignored "-Wparentheses-equality"\n'
    )
    chunk_size = 400
    first_chunk = 1 + max((int(p.stem.split("_")[-1]) for p in prior), default=-1)
    for idx in range(0, len(cave_addrs), chunk_size):
        part = cave_addrs[idx : idx + chunk_size]
        out = GEN_DIR / f"code_caves_{first_chunk + idx // chunk_size:04d}.c"
        out.write_text(header + "\n\n".join(cave_bodies[a] for a in part) + "\n", encoding="utf-8", newline="\n")

    # 5. Patch Arxan push-ret in existing code_*.c files that use xchg [rsp], reg.
    patched_files = 0
    if not extend:
        for p in code_files:
            if patch_push_ret_in_file(p):
                patched_files += 1
    print(f"Patched Arxan push-ret in {patched_files} code_*.c files", flush=True)

    # 6. Rebuild gfuncs[] in tables.c with ALL functions (existing + caves) sorted!
    all_funcs = sorted(existing | set(cave_addrs))
    patch_translation_units(set(all_funcs), tr.pe)
    tables_c = GEN_DIR / "tables.c"
    tc_txt = tables_c.read_text(encoding="utf-8")
    if '#include "caves.h"' not in tc_txt:
        tc_txt = tc_txt.replace('#include "funcs.h"\n', '#include "funcs.h"\n#include "caves.h"\n', 1)
    i = tc_txt.index("const GFunc gfuncs[] = {")
    j = tc_txt.index("const int ngfuncs =", i)
    k = tc_txt.index("\n", j) + 1
    new_table = (
        "const GFunc gfuncs[] = {\n"
        + "".join(f"  {{0x{a:x}ull, F_{a:x}}},\n" for a in all_funcs)
        + "};\n"
        + f"const int ngfuncs = {len(all_funcs)};\n"
    )
    tables_c.write_text(tc_txt[:i] + new_table + tc_txt[k:], encoding="utf-8", newline="\n")
    print(f"Done in {time.perf_counter() - t0:.2f}s: total gfuncs = {len(all_funcs)} (+{len(cave_addrs)} caves)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
