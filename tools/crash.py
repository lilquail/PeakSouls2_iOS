"""Summarize one iOS crash locally. Never print the raw report or read unrelated logs."""
import json
from pathlib import Path
import re
import sys
import uuid
import zipfile

import lief

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import config

NAME = config.APP_NAME
BUILD = config.BUILD
GEN_DIR = config.GEN_DIR
LIMIT = 16 * 1024 * 1024
EXE_LIMIT = 160 * 1024 * 1024

_GUEST_FN_RE = re.compile(r"(?:_?PSAOT_)?F_([0-9a-fA-F]{8,16})")
_CODE_DEF_RE = re.compile(r"^void (F_[0-9a-f]+)\(CPU \*c\)", re.M)


def lookup(slice_uuid, folder):
    """AltStore re-signs the executable. Match its Mach-O UUID to our unsigned build."""
    if not slice_uuid:
        return "unknown", []
    target = uuid.UUID(slice_uuid)
    for path in folder.glob(f"{NAME}-????????.ipa"):
        revision = path.stem.split("-")[-1]
        if not re.fullmatch("[0-9A-F]{8}", revision) or path.is_symlink():
            continue
        try:
            with zipfile.ZipFile(path) as archive:
                entry = archive.getinfo(f"Payload/{NAME}.app/{NAME}")
                if entry.file_size > EXE_LIMIT:
                    continue
                fat = lief.MachO.parse(archive.read(entry))
                if fat:
                    for app in fat:
                        if app.has_uuid and bytes(app.uuid.uuid) == target.bytes:
                            return revision, function_ranges(app)
        except (OSError, KeyError, zipfile.BadZipFile, RuntimeError):
            continue
    return "no local match", []


def function_ranges(app):
    """Keep local function boundaries, including unnamed gaps. Never guess across them."""
    section = app.get_section("__text")
    if not section or not app.has_function_starts:
        return []
    start = section.virtual_address - app.imagebase
    end = start + section.size
    offsets = [x for x in app.function_starts.functions if start <= x < end] + [end]
    symbols = {s.value - app.imagebase: s.name for s in app.symbols if s.value}
    return [(lo, hi, symbols[lo]) for lo, hi in zip(offsets, offsets[1:]) if lo in symbols]


def label(value, length=80):
    if not isinstance(value, str) or not re.fullmatch(r"[a-zA-Z0-9_$.+:\[\]<>() -]+", value[:length]):
        return "?"
    return value[:length]


def build_generated_source_index(gen_dir=GEN_DIR):
    """Index all generated F_* definitions once per crash report (avoids rescanning per frame)."""
    index = {}
    if not gen_dir.is_dir():
        return index
    for path in sorted(gen_dir.glob("code_*.c")):
        try:
            text = path.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            continue
        for m in _CODE_DEF_RE.finditer(text):
            fn_name = m.group(1)
            if fn_name not in index:
                lineno = text.count("\n", 0, m.start()) + 1
                index[fn_name] = f"{path.name}:{lineno}"
    return index


def locate_generated_source(symbol, gen_dir=GEN_DIR, source_index=None):
    """Resolve _PSAOT_F_140xxxxxx back to build/recomp/gen/code_XXXX.c:line when available."""
    if not isinstance(symbol, str):
        return None
    m = _GUEST_FN_RE.search(symbol)
    if not m:
        return None
    fn_name = f"F_{m.group(1).lower()}"
    if source_index is not None:
        return source_index.get(fn_name)
    if not gen_dir.is_dir():
        return None
    return build_generated_source_index(gen_dir).get(fn_name)


def _reg_int(state, key):
    if not isinstance(state, dict):
        return None
    entry = state.get(key)
    val = entry.get("value") if isinstance(entry, dict) else entry
    if isinstance(val, int) and not isinstance(val, bool) and 0 <= val < (1 << 64):
        return val
    return None


def _format_registers(thread):
    state = thread.get("threadState")
    if not isinstance(state, dict):
        return []
    out = []
    primary = []
    for k in ("pc", "lr", "sp", "fp", "far", "esr"):
        v = _reg_int(state, k)
        if v is not None:
            primary.append(f"{k}=0x{v:x}")
    if primary:
        out.append("Regs   " + "  ".join(primary))
    xregs = state.get("x")
    if isinstance(xregs, list):
        gprs = []
        for idx in range(min(4, len(xregs))):
            entry = xregs[idx]
            val = entry.get("value") if isinstance(entry, dict) else entry
            if isinstance(val, int) and not isinstance(val, bool) and 0 <= val < (1 << 64):
                gprs.append(f"x{idx}=0x{val:x}")
        if gprs:
            out.append("Args   " + "  ".join(gprs))
    return out


def _read_ips(path):
    if path.suffix.lower() != ".ips" or not path.is_file() or path.stat().st_size > LIMIT:
        raise ValueError("Choose one PeakSoulsProbe .ips file up to 16 MiB.")
    with path.open("rb") as stream:
        meta = json.loads(stream.readline(65536))
        if meta.get("bug_type") != "309" or (meta.get("app_name") or meta.get("name")) != NAME:
            raise ValueError("This is not a PeakSoulsProbe crash report.")
        data = json.loads(stream.read(LIMIT))
    return meta, data


def summary(path, folder=BUILD):
    meta, data = _read_ips(path)
    return describe(meta, data, folder, detailed=False)[1]


def detailed_summary(path, folder=BUILD, gen_dir=GEN_DIR):
    meta, data = _read_ips(path)
    return describe(meta, data, folder, detailed=True, gen_dir=gen_dir)[1]


def describe(meta, data, folder=BUILD, detailed=False, gen_dir=GEN_DIR):
    """Format bounded fields for a local file or phone-side extract.

    detailed=False stays compact (<= 8 lines) and strictly omits threadState for phone-side summaries.
    detailed=True adds integer-only ARM64 registers, up to 16 frames, and generated code_XXXX.c:line hits.
    """
    if meta.get("bug_type") != "309" or (meta.get("app_name") or meta.get("name")) != NAME:
        raise ValueError("This is not a PeakSoulsProbe crash report.")
    if data.get("procName") != NAME:
        raise ValueError("Unexpected process in report.")

    images = data.get("usedImages", [])
    image = next((im for im in images if im.get("name") == NAME), {})
    build, functions = lookup(image.get("uuid") or meta.get("slice_uuid"), folder)
    exc, term = data.get("exception", {}), data.get("termination", {})
    lines = [f"{NAME} {label(meta.get('app_version'), 16)} | build {build}",
             f"{label(exc.get('type'))} {label(exc.get('signal'))} | "
             f"{label(term.get('namespace'))} {label(str(term.get('code', '?')), 16)}"]
    if exc.get("subtype"):
        lines.append(label(exc["subtype"]))
    threads = data.get("threads", [])
    index = data.get("faultingThread")
    thread = threads[index] if isinstance(index, int) and 0 <= index < len(threads) else next(
        (t for t in threads if t.get("triggered")), {})
    if detailed:
        lines.extend(_format_registers(thread))

    source_index = None
    max_frames = 16 if detailed else 5
    for section, frames in (("Exception", data.get("lastExceptionBacktrace", [])),
                            ("Fault", thread.get("frames", []))):
        # Reserve room for app frames even when system frames precede them.
        count = 0
        for i, frame in enumerate(frames):
            idx = frame.get("imageIndex")
            if not isinstance(idx, int) or not 0 <= idx < len(images):
                continue
            name = images[idx].get("name")
            if i >= 3 and name != NAME:
                continue
            offset = frame.get("imageOffset", 0)
            if not isinstance(offset, int) or not 0 <= offset < 2**64:
                continue
            symbol = label(frame.get("symbol"))
            if name == NAME and symbol == "?":
                for lo, hi, local in functions:
                    if lo <= offset < hi:
                        symbol = f"{label(local)} +0x{offset-lo:x} (local)"
                        break
            number = frame.get("originalIndex", i)
            if not isinstance(number, int) or not 0 <= number < 100000:
                number = i
            loc = ""
            if detailed and name == NAME and symbol != "?":
                if source_index is None and _GUEST_FN_RE.search(symbol):
                    source_index = build_generated_source_index(gen_dir)
                if source_index is not None:
                    src_loc = locate_generated_source(symbol, gen_dir=gen_dir, source_index=source_index)
                    if src_loc:
                        loc = f"  [{src_loc}]"
            lines.append(f"{section} {number}  {label(name, 40)} +0x{offset:x}  {symbol}{loc}")
            count += 1
            if count == max_frames:
                break
    return build, "\n".join(lines)


if __name__ == "__main__":
    try:
        args = sys.argv[1:]
        brief = False
        if "--brief" in args:
            brief = True
            args = [a for a in args if a != "--brief"]
        report = Path(args[0])
        print(summary(report) if brief else detailed_summary(report))
    except (OSError, AttributeError, ValueError, TypeError, RecursionError, IndexError):
        sys.exit("Could not read the report. Choose a PeakSoulsProbe crash .ips up to 16 MiB.")
