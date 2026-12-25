"""Build and validate the interpreter's private, read-only guest module."""
from concurrent.futures import ThreadPoolExecutor
import ctypes
import subprocess

import lief

BASE = 0x7ff900000000
STRIDE = 0x10000000
SIZE = 0x3000
# A published address gives an export identity only. entry.c explicitly
# handles a small subset and stops before every unimplemented call.
EXPORTS = tuple("""CloseHandle CreateEventA CreateFileW DeleteCriticalSection EnterCriticalSection ExitProcess
FindClose FindFirstFileExW FindNextFileW FlushFileBuffers FlushInstructionCache
FreeEnvironmentStringsW FreeLibrary GetACP GetCPInfo GetCommandLineA GetCommandLineW GetConsoleCP
GetConsoleMode GetCurrentDirectoryW GetCurrentProcess GetCurrentProcessId GetCurrentThread
GetCurrentThreadId GetEnvironmentStringsW GetExitCodeProcess GetFileAttributesExW
GetFileAttributesW GetFileSize GetFileType GetLastError GetModuleFileNameW GetModuleHandleA
GetModuleHandleExA GetModuleHandleExW GetModuleHandleW GetOEMCP GetProcAddress GetProcessHeap
GetStartupInfoW GetStdHandle GetStringTypeW GetSystemTimeAsFileTime GetTickCount HeapAlloc HeapFree
HeapReAlloc HeapSize InitializeCriticalSection InitializeCriticalSectionAndSpinCount
InitializeSListHead InterlockedFlushSList IsBadReadPtr IsDebuggerPresent IsProcessorFeaturePresent
IsValidCodePage LCMapStringW LeaveCriticalSection LoadLibraryA LoadLibraryExA LoadLibraryExW
MapViewOfFile MultiByteToWideChar OpenEventA OpenFileMappingA OpenProcess OutputDebugStringA
QueryPerformanceCounter RaiseException ReadConsoleW ReadFile RtlCaptureContext
RtlLookupFunctionEntry RtlPcToFileHeader RtlUnwindEx RtlVirtualUnwind SetEndOfFile SetFilePointerEx
SetLastError SetStdHandle SetUnhandledExceptionFilter TerminateProcess TlsAlloc TlsFree TlsGetValue
TlsSetValue UnhandledExceptionFilter UnmapViewOfFile VirtualAlloc VirtualFree VirtualProtect
VirtualQuery WaitForSingleObject WideCharToMultiByte WriteConsoleW WriteFile""".split())
LOCALE_EXPORTS = ("CompareStringEx","EnumSystemLocalesEx","GetDateFormatEx","GetLocaleInfoEx","GetTimeFormatEx",
                  "GetUserDefaultLocaleName","IsValidLocaleName","LCIDToLocaleName","LocaleNameToLCID")
CLIENT_EXPORTS = ("QueryPerformanceFrequency","TryAcquireSRWLockExclusive","AcquireSRWLockExclusive",
                  "ReleaseSRWLockExclusive","InitializeSRWLock","WakeAllConditionVariable","GetSystemInfo")
MODULES = {
    "kernel32": EXPORTS+("AreFileApisANSI",)+CLIENT_EXPORTS+("GetSystemTimePreciseAsFileTime","GetTempPath2W",
        "EncodePointer","InitOnceBeginInitialize","InitOnceComplete"),
    "msvcrt": ("calloc", "free", "vsprintf"),
    "advapi32": ("RegCloseKey", "RegOpenKeyExA", "RegOpenKeyExW", "RegQueryValueExW",
                 "EventRegister", "EventSetInformation"),
    "shell32": ("ShellExecuteA", "ShellExecuteW"),
    "kernelbase": ("FlsAlloc", "FlsGetValue", "FlsSetValue", "InitializeCriticalSectionEx", "LCMapStringEx",
                   "FlsGetValue2")+LOCALE_EXPORTS+("GetProcAddress",),
    "ntdll": ("NtSetInformationThread",),
    "user32": ("MessageBoxA","GetForegroundWindow","GetActiveWindow","GetShellWindow"),
}


def build_image(out, clang, dll, base, names):
    directory = out/"guest-module"/dll
    directory.mkdir(parents=True, exist_ok=True)
    # Give each guest entry a distinct RVA. The interpreter services calls at
    # these addresses. The trap bodies must never be executed or loaded by Windows.
    source = "".join(f"__declspec(dllexport) void {name}(void) {{ __builtin_trap(); }}\n"
                     for name in names)
    (directory/"entries.c").write_text(source, encoding="ascii", newline="\n")
    subprocess.run([clang, "-target", "x86_64-pc-windows-msvc", "-ffreestanding", "-c",
                    "entries.c", "-o", "entries.obj"], cwd=directory, check=True)
    subprocess.run([clang.with_name("lld-link.exe"), "/noentry", "/dll", "/fixed", "/nodefaultlib",
                    "/timestamp:0", "/noimplib", "/opt:noicf", f"/base:{base:#x}",
                    f"/out:{dll}.dll", "entries.obj"], cwd=directory, check=True)
    raw = (directory/f"{dll}.dll").read_bytes()
    pe = lief.PE.parse(raw)
    header = pe.optional_header
    if (header.imagebase != base or header.sizeof_image != SIZE or header.addressof_entrypoint or
            pe.has_imports or not pe.has_exports or pe.get_export().name.lower() != dll+".dll" or
            any(section.characteristics & 0x80000000 for section in pe.sections)):
        raise ValueError("Invalid guest module layout")
    image = bytearray(SIZE)
    image[:header.sizeof_headers] = raw[:header.sizeof_headers]
    for section in pe.sections:
        pos = section.virtual_address
        image[pos:pos+len(section.content)] = bytes(section.content)
    exports = {item.name:item.address for item in pe.get_export().entries}
    if (len(image) != SIZE or sorted(exports) != sorted(names) or len(set(exports.values())) != len(names) or
            any(not 4096 <= rva < 8191 or image[rva:rva+2] != b"\x0f\x0b" for rva in exports.values())):
        raise ValueError("Guest module exports are missing, malformed or aliased")
    return bytes(image)


def build_locale(out):
    """Generate an en-US case and character table from the full byte alphabet."""
    api=ctypes.WinDLL("kernel32")
    words,lower,upper,types=(ctypes.create_unicode_buffer(256) for _ in range(4))
    alphabet=bytes(range(256))
    if (api.MultiByteToWideChar(1252,1,alphabet,256,words,256)!=256 or
            not api.GetStringTypeW(1,words,256,types)):
        raise ValueError("Could not classify the CP1252 alphabet")
    for mode,dest in ((256,lower),(512,upper)):
        if api.LCMapStringEx("en-US",mode,words,256,dest,256,None,None,0)!=256:
            raise ValueError("Could not build the en-US case table")
    # Include best-fit encodings of case variants outside the byte alphabet.
    extra={}
    for src in (words,lower,upper):
        raw=ctypes.create_string_buffer(256)
        if api.WideCharToMultiByte(1252,0,src,256,raw,256,None,None)!=256:
            raise ValueError("Could not encode the CP1252 alphabet")
        for char,byte in zip(src,raw.raw):
            if char in words[:]:
                if words[byte]!=char:
                    raise ValueError("CP1252 round trip failed")
            else:
                extra[ord(char)]=byte
    table="static const struct { uint16_t code,kind,lower,upper; } latin[256]={\n"
    for row in zip(words,types,lower,upper):
        table+="{"+",".join(str(ord(ch)) for ch in row)+"},\n"
    table+="};\nstatic const uint16_t bestFit[][2]={\n"
    for char,byte in sorted(extra.items()):
        table+="{%d,%d},\n"%(char,byte)
    table+="{0,0}};\n"
    (out/"locale.inc").write_text(table,encoding="ascii",newline="\n")


def emit_tables(out, clang):
    build_locale(out)
    items = [(dll, BASE+i*STRIDE, names) for i, (dll, names) in enumerate(MODULES.items())]
    with ThreadPoolExecutor(max_workers=min(9, len(items))) as pool:
        parts = list(pool.map(lambda it: build_image(out, clang, *it), items))
    image = b"".join(parts)
    (out/"kernel32.inc").write_text("".join(
        ",".join(str(b) for b in image[i:i+32])+",\n" for i in range(0,len(image),32)),
        encoding="ascii", newline="\n")
    return bytes(image)
