// Bounded Win32/CRT/SteamStub host API emulation and direct Scholar launcher.
#include "entry_internal.h"

static int loadPeer(Machine *, U64 *);
static int gameFactory(Machine *, U64 *);
static int gamePipe(Machine *, U64 *);
static int gameClientMethod(Machine *, U64, U64, U64 *);

#define EXPORT_LIST(X) \
    X(PS_K32, GetModuleHandleW) X(PS_K32, GetModuleHandleA) X(PS_K32, GetProcAddress) \
    X(PS_K32, LoadLibraryA) X(PS_K32, VirtualAlloc) X(PS_K32, IsBadReadPtr) X(PS_K32, VirtualProtect) \
    X(PS_K32, FreeLibrary) X(PS_K32, DeleteCriticalSection) X(PS_K32, InterlockedFlushSList) \
    X(PS_K32, InitializeCriticalSectionAndSpinCount) X(PS_K32, SetUnhandledExceptionFilter) \
    X(PS_K32, EncodePointer) X(PS_K32, GetSystemInfo) X(PS_K32, VirtualQuery) \
    X(PS_K32, GetOEMCP) X(PS_K32, GetConsoleCP) X(PS_K32, GetFileType) X(PS_K32, GetConsoleMode) \
    X(PS_K32, HeapSize) X(PS_K32, TlsAlloc) X(PS_K32, TlsGetValue) X(PS_K32, TlsSetValue) \
    X(PS_K32, TlsFree) X(PS_K32, VirtualFree) X(PS_K32, LoadLibraryExW) \
    X(PS_K32, GetCurrentThreadId) X(PS_K32, GetCurrentProcessId) X(PS_K32, GetTickCount) \
    X(PS_K32, GetSystemTimeAsFileTime) X(PS_K32, QueryPerformanceCounter) \
    X(PS_K32, GetLastError) X(PS_K32, SetLastError) X(PS_K32, GetProcessHeap) X(PS_K32, HeapAlloc) \
    X(PS_K32, EnterCriticalSection) X(PS_K32, LeaveCriticalSection) X(PS_K32, GetStartupInfoW) \
    X(PS_K32, GetStdHandle) X(PS_K32, GetCommandLineA) X(PS_K32, GetCommandLineW) \
    X(PS_K32, GetModuleFileNameW) X(PS_K32, GetACP) X(PS_K32, AreFileApisANSI) \
    X(PS_K32, IsValidCodePage) X(PS_K32, GetCPInfo) X(PS_K32, GetStringTypeW) \
    X(PS_K32, MultiByteToWideChar) X(PS_K32, WideCharToMultiByte) X(PS_K32, InitializeSListHead) \
    X(PS_K32, GetEnvironmentStringsW) X(PS_K32, FreeEnvironmentStringsW) X(PS_K32, HeapFree) \
    X(PS_K32, InitializeCriticalSection) X(PS_K32, IsDebuggerPresent) X(PS_K32, OpenProcess) \
    X(PS_K32, GetExitCodeProcess) X(PS_K32, CloseHandle) X(PS_K32, CreateFileW) \
    X(PS_K32, GetFileSize) X(PS_K32, ReadFile) X(PS_K32, GetModuleHandleExA) \
    X(PS_K32, OutputDebugStringA) X(PS_K32, GetCurrentDirectoryW) X(PS_K32, GetFileAttributesExW) \
    X(PS_K32, TerminateProcess) X(PS_K32, GetCurrentThread) \
    X(PS_KERNELBASE, LCMapStringEx) X(PS_KERNELBASE, InitializeCriticalSectionEx) \
    X(PS_KERNELBASE, FlsAlloc) X(PS_KERNELBASE, FlsSetValue) X(PS_KERNELBASE, FlsGetValue) \
    X(PS_NTDLL, NtSetInformationThread) \
    X(PS_ADVAPI, RegQueryValueExW) X(PS_ADVAPI, RegCloseKey) \
    X(PS_ADVAPI, RegOpenKeyExW) X(PS_ADVAPI, RegOpenKeyExA) \
    X(PS_SHELL, ShellExecuteA) \
    X(PS_CRT, calloc) X(PS_CRT, free) \
    X(PS_USER32, MessageBoxA) X(PS_USER32, GetForegroundWindow) \
    X(PS_USER32, GetActiveWindow) X(PS_USER32, GetShellWindow)

enum ExportId {
#define EXP_ENUM(mod, name) EXP_##name,
    EXPORT_LIST(EXP_ENUM)
#undef EXP_ENUM
    EXP_COUNT
};

static const struct { uint8_t mod; const char *name; } exportSpecs[EXP_COUNT] = {
#define EXP_SPEC(mod, name) { (uint8_t)(mod), #name },
    EXPORT_LIST(EXP_SPEC)
#undef EXP_SPEC
};

static U64 exportAddrs[EXP_COUNT];
static int exportsReady;

static void ensureExports(void) {
    if (__atomic_load_n(&exportsReady, __ATOMIC_ACQUIRE)) return;
    for (unsigned i = 0; i < EXP_COUNT; i++)
        exportAddrs[i] = PSModuleExport(exportSpecs[i].mod, exportSpecs[i].name);
    __atomic_store_n(&exportsReady, 1, __ATOMIC_RELEASE);
}

static int findExport(U64 target) {
    if (!target) return -1;
    for (unsigned i = 0; i < EXP_COUNT; i++)
        if (exportAddrs[i] == target) return (int)i;
    return -1;
}

static void widenAscii(uint8_t *dst, const void *src, unsigned n) {
    const uint8_t *s = src;
    for (unsigned i = 0; i < n; i++) {
        dst[2*i] = s[i];
        dst[2*i+1] = 0;
    }
}

static void invalidateFastCache(Machine *m) {
    if (++m->fastGen >= 16384) {
        m->fastGen = 1;
        __builtin_memset(m->game->fastCache, 0, sizeof m->game->fastCache);
    }
}

// Only accept bounded ASCII or its UTF-16 equivalent for module and export names.
// Nothing read here escapes to a host loader or the device report.
static int readName(Machine *m,U64 at,unsigned width,int fold,char *name) {
    for (unsigned i=0;i<PS_MODULE_NAME;i++) {
        U64 ch;
        if (!ps_load(m,at+i*width,width,&ch)) return 0;
        if (ch>127) return stop(m,PS_ENTRY_ARGUMENT);
        if (fold && ch>='A' && ch<='Z') ch+=32;
        name[i]=(char)ch;
        if (!ch) return 1;
    }
    return stop(m,PS_ENTRY_ARGUMENT);
}

static int exactWide(Machine *m,U64 at,const char *expected) {
    for (unsigned i=0;;i++) {
        U64 ch;
        if (!ps_load(m,at+2*i,2,&ch)) return 0;
        unsigned c=(unsigned char)expected[i];
        if (ch!=c) return 0;
        if (!c) return 1;
    }
}

unsigned ps_library_id(const char *name) {
    if (ps_streq(name,"kernel32.dll") || ps_streq(name,"kernel32")) return PS_K32;
    if (ps_streq(name,"ntdll.dll") || ps_streq(name,"ntdll")) return PS_NTDLL;
    if (ps_streq(name,"msvcrt.dll") || ps_streq(name,"msvcrt")) return PS_CRT;
    if (ps_streq(name,"advapi32.dll") || ps_streq(name,"advapi32")) return PS_ADVAPI;
    if (ps_streq(name,"shell32.dll") || ps_streq(name,"shell32")) return PS_SHELL;
    if (ps_streq(name,"user32.dll") || ps_streq(name,"user32")) return PS_USER32;
    if (ps_streq(name,"api-ms-win-core-localization-l1-2-1") || ps_streq(name,"api-ms-win-core-localization-l1-2-1.dll") ||
        ps_streq(name,"kernelbase.dll") || ps_streq(name,"kernelbase") ||
        ps_streq(name,"api-ms-win-core-synch-l1-2-0") || ps_streq(name,"api-ms-win-core-synch-l1-2-0.dll") ||
        ps_streq(name,"api-ms-win-core-fibers-l1-1-1") || ps_streq(name,"api-ms-win-core-fibers-l1-1-1.dll") ||
        ps_streq(name,"api-ms-win-core-fibers-l1-1-2") || ps_streq(name,"api-ms-win-core-fibers-l1-1-2.dll"))
        return PS_KERNELBASE;
    return PS_MODULE_COUNT;
}

// A single, bounded private reservation. Deliberately exclude every host
// address and everything outside the guest's data allocation range. A
// repeated commit preserves existing bytes.
static int allocate(Machine *m,U64 *result) {
    U64 *regs=m->cpu->regs,at=regs[CX],n=regs[DX];
    unsigned kind=(unsigned)regs[8],flags=(unsigned)regs[9];
    if (!n || n>PS_ENTRY_DATA || flags!=4) return stop(m,PS_ENTRY_ALLOC);
    if (kind==0x2000) {
        if (!at) at=0x74000000;
        U64 base=at&~65535ULL;
        if (m->reserved || base<0x74000000 || at>=0x200000000ULL ||
            at-base+n>PS_ENTRY_DATA) return stop(m,PS_ENTRY_ALLOC);
        m->area=base;
        m->reserved=(unsigned)((at-base+n+4095)&~4095ULL);
        *result=base;
        return 1;
    }
    if (kind!=0x1000 || !range(at,m->area,m->reserved,(unsigned)n))
        return stop(m,PS_ENTRY_ALLOC);
    unsigned first=(unsigned)(at-m->area)/4096;
    unsigned last=(unsigned)(at-m->area+n-1)/4096;
    for (unsigned i=first;i<=last;i++) {
        if (!m->cpu->permission[i]) m->cpu->permission[i]=READ_WRITE;
    }
    *result=m->area+first*4096;
    return 1;
}

// Validate the full span before changing either the output word or any page.
// Windows rounds both ends outwards and returns the first page's old mode.
static int guestProtect(PSGuestState *cpu,unsigned first,unsigned last,unsigned mode) {
    if (first>last || last>=sizeof cpu->permission ||
        (mode!=READ_ONLY && mode!=READ_WRITE && mode!=NO_ACCESS && mode!=EXEC_READ)) return 0;
    for (unsigned i=first;i<=last;i++) if (!cpu->permission[i]) return 0;
    for (unsigned i=first;i<=last;i++) cpu->permission[i]=(uint8_t)mode;
    return 1;
}

static int protectPages(Machine *m) {
    U64 *r=m->cpu->regs,at=r[CX],n=r[DX],output=r[9];
    unsigned mode=(unsigned)r[8];
    if (n && range(at,m->base,m->plan->imageBytes,(unsigned)n) && ps_writable(m,output,4)) {
        unsigned first=(unsigned)(at-m->base)/4096;
        unsigned last=(unsigned)(at-m->base+n-1)/4096;
        unsigned old=m->game->imgProt[first];
        for (unsigned pg=first;pg<=last;pg++) m->game->imgProt[pg]=(uint8_t)mode;
        return ps_store(m,output,4,old);
    }
    if (!n || n>PS_ENTRY_DATA || !range(at,m->area,m->reserved,(unsigned)n) ||
        !ps_writable(m,output,4)) return stop(m,PS_ENTRY_ARGUMENT);
    unsigned first=(unsigned)(at-m->area)/4096;
    unsigned last=(unsigned)(at-m->area+n-1)/4096;
    unsigned old=m->cpu->permission[first];
    if (mode!=READ_WRITE && output<m->area+4096*(last+1) && output+4>m->area+4096*first)
        return stop(m,PS_ENTRY_ARGUMENT);
    if (!guestProtect(m->cpu,first,last,mode)) return stop(m,PS_ENTRY_PROTECT);
    invalidateFastCache(m);
    return ps_store(m,output,4,old);
}

static void zeroPages(Machine *m, unsigned first, unsigned last) {
    for (unsigned i=first;i<=last;i++) {
        if (!m->cpu->permission[i]) continue;
        m->cpu->permission[i]=0;
        __builtin_memset(m->cpu->pages+i*4096,0,4096);
    }
    invalidateFastCache(m);
}

// A mapped DLL may narrow its own data permissions, then restore them.
static int decommit(Machine *m) {
    U64 *r=m->cpu->regs,at=r[CX],n=r[DX];
    if ((unsigned)r[8]==0x8000 && !n && at==m->area && m->reserved) {
        zeroPages(m,0,m->reserved/4096-1);
        m->reserved=0;
        return 1;
    }
    if ((unsigned)r[8]!=0x4000 || !n || n>PS_ENTRY_DATA ||
        !range(at,m->area,m->reserved,(unsigned)n)) return stop(m,PS_ENTRY_ALLOC);
    zeroPages(m,(unsigned)(at-m->area)/4096,(unsigned)(at-m->area+n-1)/4096);
    return 1;
}

enum { INIT_LOCK, INIT_DEFAULT, INIT_SPIN, ENTER_LOCK, LEAVE_LOCK };
static int critical(Machine *m,U64 at,unsigned operation) {
    if ((at&7) || !ps_writable(m,at,40)) return stop(m,PS_ENTRY_LOCK);
    unsigned i=0;
    U64 *locks=m->cpu->lockAddress;
    while (i<m->locks && locks[i]!=at) i++;
    if (operation==INIT_LOCK || operation==INIT_DEFAULT || operation==INIT_SPIN) {
        if (i!=m->locks || (operation==INIT_LOCK && (unsigned)m->cpu->regs[8]) || i>=128u)
            return stop(m,PS_ENTRY_LOCK);
        locks[m->locks++]=at;
        return ps_store(m,at,8,UINT64_MAX) && ps_store(m,at+8,8,UINT32_MAX) &&
               ps_store(m,at+16,8,0) && ps_store(m,at+24,8,0) &&
               ps_store(m,at+32,8,operation==INIT_DEFAULT ? 0 : (unsigned)m->cpu->regs[DX]);
    }
    U64 depth,owner;
    if (i==m->locks || !ps_load(m,at+12,4,&depth) || !ps_load(m,at+16,8,&owner) ||
        owner!=(depth ? GUEST_TID : 0)) return stop(m,PS_ENTRY_LOCK);
    if (operation==ENTER_LOCK) {
        if (depth>=INT32_MAX) return stop(m,PS_ENTRY_LOCK);
        depth++;
    } else {
        if (!depth) return stop(m,PS_ENTRY_LOCK);
        depth--;
    }
    return ps_store(m,at+8,4,depth ? UINT32_MAX-1 : UINT32_MAX) && ps_store(m,at+12,4,depth) &&
           ps_store(m,at+16,8,depth ? GUEST_TID : 0);
}

// Private path in the guest namespace. Neither buffer aliases the host path
// or the other buffer. Calls in one run return the same writable storage.
#define GUEST_PROGRAM_FILES "C:\\Program Files"
#define GUEST_INSTALL GUEST_PROGRAM_FILES "\\Scholar"
#define GUEST_DIRECTORY GUEST_INSTALL "\\Game"
#define MANIFEST_SUFFIX "\\appmanifest_" PS_SCHOLAR_APP_TEXT ".acf"
static const char program[]=GUEST_DIRECTORY "\\DarkSoulsII.exe";
#define LAUNCHER_DIR "C:\\Program Files (x86)\\Steam"
static const char manifests[][PS_MODULE_NAME]={
    GUEST_DIRECTORY MANIFEST_SUFFIX, GUEST_INSTALL MANIFEST_SUFFIX, GUEST_PROGRAM_FILES MANIFEST_SUFFIX
};
_Static_assert(sizeof(GUEST_DIRECTORY MANIFEST_SUFFIX)<=PS_MODULE_NAME,"manifest name capacity");
_Static_assert(sizeof program+2<=128,"guest command line capacity");

static void quotedCommand(PSGuestState *cpu,const char *path,unsigned bytes) {
    cpu->command[0]='"';
    __builtin_memcpy(cpu->command+1,path,bytes-1);
    cpu->command[bytes]='"';
    cpu->command[bytes+1]=0;
    widenAscii(cpu->wideCommand,cpu->command,bytes+2);
}

void ps_guest_command(PSGuestState *cpu) {
    quotedCommand(cpu,program,sizeof program);
}

// The initial directory is independent of the mutable guest command line.
// Return the required WCHAR count including NUL for queries or short buffers.
static int guestDirectory(Machine *m,unsigned capacity,U64 dest,U64 *result) {
    const unsigned need=sizeof GUEST_DIRECTORY;
    if (capacity<need) {
        *result=need;
        return 1;
    }
    uint8_t *path=ps_writable(m,dest,2*need);
    if (!path) return stop(m,PS_ENTRY_WRITE);
    widenAscii(path,GUEST_DIRECTORY,need);
    *result=need-1;
    return 1;
}

#include "locale.inc"

static int byteFor(unsigned code,int best) {
    if (code<128) return (int)code;
    for (int i=128;i<256;i++) if (latin[i].code==code) return i;
    if (best) for (unsigned i=0;bestFit[i][0];i++)
        if (bestFit[i][0]==code) return bestFit[i][1];
    return -1;
}

enum { DECODE, ENCODE, CLASSIFY, LOWER, UPPER };
// Only the single-byte CP1252 alphabet and its one-to-one en-US case
// variants are supported. Validate every character before any guest write.
static int transform(Machine *m,unsigned operation,U64 src,unsigned count,U64 dest,unsigned capacity,U64 *result) {
    unsigned from=operation==DECODE ? 1 : 2,to=operation==ENCODE ? 1 : 2;
    if (!src || !count || (count!=UINT32_MAX && count>512) || capacity>INT32_MAX)
        return stop(m,PS_ENTRY_LOCALE);
    uint16_t converted[512];
    unsigned n=0;
    do {
        U64 code;
        if (n>=512) return stop(m,PS_ENTRY_LOCALE);
        if (!ps_load(m,src+n*from,from,&code)) return 0;
        int i=from==1 ? (int)code : byteFor((unsigned)code,operation==ENCODE);
        if (i<0) return stop(m,PS_ENTRY_LOCALE);
        converted[n++]=operation==DECODE ? latin[i].code : operation==ENCODE ? (unsigned)i :
            operation==CLASSIFY ? latin[i].kind : operation==LOWER ? latin[i].lower : latin[i].upper;
        if (count==UINT32_MAX && !code) break;
    } while (n<count);
    if (capacity) {
        if (capacity<n) return stop(m,PS_ENTRY_LOCALE);
        uint8_t *output=ps_writable(m,dest,n*to);
        if (!output) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<n;i++) {
            output[i*to]=(uint8_t)converted[i];
            if (to==2) output[i*2+1]=(uint8_t)(converted[i]>>8);
        }
    }
    *result=operation==CLASSIFY ? 1 : n;
    return 1;
}

// Support bounded, well-formed UTF-8 only. Stage all UTF-16 units
// before validating the destination so failure cannot leave a partial string.
static int utf8(Machine *m,U64 src,unsigned count,U64 dest,unsigned capacity,U64 *result) {
    if (!src || !count || (count>512 && count!=UINT32_MAX) || capacity>INT32_MAX ||
        (capacity && dest==src)) return stop(m,PS_ENTRY_LOCALE);
    uint16_t text[512];
    unsigned used=0,n=0,limit=count==UINT32_MAX ? 512 : count;
    while (used<limit) {
        U64 byte;
        if (!ps_load(m,src+used++,1,&byte)) return 0;
        unsigned cp=(unsigned)byte,extra=0;
        if (cp>=128) {
            if (cp<0xc2 || cp>0xf4) return stop(m,PS_ENTRY_LOCALE);
            extra=cp<0xe0 ? 1 : cp<0xf0 ? 2 : 3;
            cp&=0x3f>>extra;
            if (extra>limit-used) return stop(m,PS_ENTRY_LOCALE);
            for (unsigned j=0;j<extra;j++) {
                if (!ps_load(m,src+used++,1,&byte)) return 0;
                if ((byte&0xc0)!=0x80) return stop(m,PS_ENTRY_LOCALE);
                cp=(cp<<6)|(byte&63);
            }
            if ((extra==2 && cp<0x800) || (extra==3 && cp<0x10000) ||
                (cp>=0xd800 && cp<=0xdfff) || cp>0x10ffff) return stop(m,PS_ENTRY_LOCALE);
        }
        if (!cp && count==UINT32_MAX) { text[n++]=0; break; }
        if (cp>0xffff) {
            cp-=0x10000;
            text[n++]=(uint16_t)(0xd800+(cp>>10));
            cp=0xdc00+(cp&1023);
        }
        text[n++]=(uint16_t)cp;
    }
    if (count==UINT32_MAX && text[n-1]) return stop(m,PS_ENTRY_LOCALE);
    if (capacity) {
        if (capacity<n) return stop(m,PS_ENTRY_LOCALE);
        uint8_t *output=ps_writable(m,dest,2*n);
        if (!output) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<n;i++) {
            output[2*i]=(uint8_t)text[i];
            output[2*i+1]=(uint8_t)(text[i]>>8);
        }
    }
    *result=n;
    return 1;
}

// Stage the whole conversion before writing. Each UTF-16 unit needs at
// most three bytes, or four bytes for a pair. Count the NUL only if read.
static int encodeUtf8(Machine *m,U64 src,unsigned count,U64 dest,unsigned capacity,U64 *result) {
    if (!src || !count || (count>512 && count!=UINT32_MAX) || capacity>INT32_MAX ||
        (capacity && dest==src)) return stop(m,PS_ENTRY_LOCALE);
    uint8_t bytes[3*512];
    unsigned used=0,n=0,limit=count==UINT32_MAX ? 512 : count;
    while (used<limit) {
        U64 unit;
        if (!ps_load(m,src+2*used++,2,&unit)) return 0;
        unsigned cp=(unsigned)unit;
        if (cp>=0xd800 && cp<=0xdfff) {
            if (cp>=0xdc00 || used==limit) return stop(m,PS_ENTRY_LOCALE);
            if (!ps_load(m,src+2*used++,2,&unit)) return 0;
            if (unit<0xdc00 || unit>0xdfff) return stop(m,PS_ENTRY_LOCALE);
            cp=0x10000+((cp-0xd800)<<10)+(unsigned)unit-0xdc00;
        }
        if (cp<128) {
            bytes[n++]=(uint8_t)cp;
            if (!cp && count==UINT32_MAX) break;
        } else {
            unsigned extra=cp<0x800 ? 1 : cp<0x10000 ? 2 : 3;
            bytes[n++]=(uint8_t)((extra==1 ? 0xc0 : extra==2 ? 0xe0 : 0xf0)|(cp>>(6*extra)));
            while (extra) bytes[n++]=(uint8_t)(0x80|((cp>>(6*--extra))&63));
        }
    }
    if (count==UINT32_MAX && bytes[n-1]) return stop(m,PS_ENTRY_LOCALE);
    if (capacity) {
        if (capacity<n) return stop(m,PS_ENTRY_LOCALE);
        uint8_t *output=ps_writable(m,dest,n);
        if (!output) return stop(m,PS_ENTRY_WRITE);
        __builtin_memcpy(output,bytes,n);
    }
    *result=n;
    return 1;
}

// Arguments 5..9 follow the 32-byte Windows x64 home area. A tail jump
// retains its caller's return address, so moduleCall supplies the home base.
static int convertCall(Machine *m,int eid,U64 home,U64 *result) {
    U64 *r=m->cpu->regs,src=r[8],args[5]={0};
    unsigned count=(unsigned)r[9],flags=(unsigned)r[DX];
    int mapping=eid==EXP_LCMapStringEx;
    int encode=eid==EXP_WideCharToMultiByte;
    for (unsigned i=0;i<(mapping ? 5u : encode ? 4u : 2u);i++) {
        U64 at=home+32+8*i;
        if (!range(at,STACK_BASE,PS_ENTRY_STACK,8) || !ps_load(m,at,8,&args[i])) return stop(m,PS_ENTRY_ABI);
    }
    if (args[2] || args[3] || args[4]) return stop(m,PS_ENTRY_LOCALE);
    unsigned operation;
    if (mapping) {
        if (r[CX] || (flags!=256 && flags!=512)) return stop(m,PS_ENTRY_LOCALE);
        operation=flags==256 ? LOWER : UPPER;
    } else {
        unsigned page=(unsigned)r[CX];
        if (page==65001 && encode && !flags)
            return encodeUtf8(m,src,count,args[0],(unsigned)args[1],result);
        if (page==65001 && !encode && !flags)
            return utf8(m,src,count,args[0],(unsigned)args[1],result);
        if ((page && page!=1252) || flags>(encode ? 0u : 1u)) return stop(m,PS_ENTRY_LOCALE);
        operation=encode ? ENCODE : DECODE;
    }
    return transform(m,operation,src,count,args[0],(unsigned)args[1],result);
}

// Private filesystem names only. BCD paths and the host environment are
// outside the guest namespace. Include a second zero after the last string.
#define PRIVATE_ENV "SystemRoot=C:\\Windows\0TEMP=C:\\Temp\0TMP=C:\\Temp\0WINDIR=C:\\Windows\0"
static const char gameEnvironment[]="SteamAppId=" PS_SCHOLAR_APP_TEXT "\0" PRIVATE_ENV;
_Static_assert(sizeof gameEnvironment*2<=256,"guest environment slot capacity");

static U64 guestEnvironment(Machine *m) {
    unsigned i=m->envCopies;
    if (i>=4) return 0;
    widenAscii(m->cpu->environment[i],gameEnvironment,sizeof gameEnvironment);
    m->cpu->envLength[i]=sizeof gameEnvironment*2;
    m->envCopies++;
    return ENV_BASE+i*4096;
}

static int freeEnvironment(Machine *m,U64 at) {
    if (!range(at,ENV_BASE,4*4096,1) || (at&4095)) return stop(m,PS_ENTRY_ENV_BLOCK);
    unsigned i=(unsigned)(at-ENV_BASE)/4096;
    if (!m->cpu->envLength[i]) return stop(m,PS_ENTRY_ENV_BLOCK);
    m->cpu->envLength[i]=0;
    return 1;
}

static PSHeapBlock *liveBlock(Machine *m,U64 at) {
    unsigned i=ps_block_index(m,at);
    if (i>=m->blocks) return 0;
    PSHeapBlock *block=m->game->blocks+i;
    return block->size && at==PROCESS_DATA+block->offset ? block : 0;
}

static int newBlock(Machine *m,U64 size,U64 *result) {
    unsigned i=m->blocks,at=m->heapNext;
    unsigned limit=sizeof m->game->blocks/sizeof *m->game->blocks;
    if (i>=limit || !size || at>sizeof m->game->heap || size>sizeof m->game->heap-at)
        return stop(m,PS_ENTRY_HEAP);
    m->game->blocks[i]=(PSHeapBlock){at,(unsigned)size};
    ++m->blocks;
    m->heapNext=at+(((unsigned)size+15)&~15u);
    *result=PROCESS_DATA+at;
    return 1;
}

enum { CLOCK_COUNTER, CLOCK_WALL, CLOCK_TICK };
static U64 guestClock(Machine *m,unsigned kind) {
    U64 raw=m->cpu->sample ? m->cpu->sample(kind==CLOCK_WALL) : 0;
    // Scholar's SteamStub DRM checks GetTickCount() across ~2B interpreted
    // hash/RSA steps. Scale monotonic time so interpreted execution does not
    // trip the anti-debug timeout.
    if (raw && kind!=CLOCK_WALL) {
        if (!m->peer->clockEpoch) m->peer->clockEpoch=raw;
        U64 delta=raw>=m->peer->clockEpoch ? raw-m->peer->clockEpoch : 0;
        return 100000000000ULL+delta/100ULL;
    }
    return raw;
}

static int gameQuery(Machine *m,U64 home,U64 *result) {
    static const char *const keys[]={"steamclientdll","steamclientdll64","universe","pid","activeuser"};
    U64 *r=m->cpu->regs,at,size,capacity;
    char name[PS_MODULE_NAME];
    if (!m->activeKey || r[CX]!=m->activeKey || r[8] ||
        !range(home+32,STACK_BASE,PS_ENTRY_STACK,16) ||
        !ps_load(m,home+32,8,&at) || !ps_load(m,home+40,8,&size) ||
        !ps_writable(m,size,4) || !ps_load(m,size,4,&capacity) ||
        (r[9] && !ps_writable(m,r[9],4)) || !readName(m,r[DX],2,1,name))
        return stop(m,PS_ENTRY_REGISTRY);
    unsigned i=0;
    while (i<5 && !ps_streq(name,keys[i])) ++i;
    if (i==5) return stop(m,PS_ENTRY_REGISTRY);
    const uint8_t *src=m->peer->activeValues[i];
    unsigned n=4;
    if (i<3) {
        n=0;
        while (n<96 && little(src+n,2)) n+=2;
        if (!n || n==96) return stop(m,PS_ENTRY_REGISTRY);
        n+=2;
    }
    int copy=at && capacity>=n;
    uint8_t *dest=copy ? ps_writable(m,at,n) : 0;
    if (copy && !dest) return stop(m,PS_ENTRY_WRITE);
    if ((r[9] && !ps_store(m,r[9],4,i<3 ? 1 : 4)) || !ps_store(m,size,4,n)) return 0;
    if (copy) {
        __builtin_memcpy(dest,src,n);
        if (i==3) ++m->launch->pid;
        if (i==1) ++m->launch->path;
    }
    ++m->launch->reads;
    *result=at && capacity<n ? 234 : 0;
    return 1;
}

static int guestSteamKey(Machine *m,U64 home,int wide,U64 *result) {
    U64 *r=m->cpu->regs,slot;
    char name[PS_MODULE_NAME];
    if (!range(home+32,STACK_BASE,PS_ENTRY_STACK,8) || !ps_load(m,home+32,8,&slot))
        return stop(m,PS_ENTRY_ABI);
    U64 root=wide ? 0xffffffff80000001ULL : 0xffffffff80000002ULL;
    unsigned access=wide ? 0x20219 : 0x201;
    if (r[CX]!=root || (unsigned)r[8] || (unsigned)r[9]!=access ||
        !ps_writable(m,slot,8)) return stop(m,PS_ENTRY_REGISTRY);
    if (!readName(m,r[DX],wide ? 2 : 1,1,name)) return 0;
    if (!ps_streq(name,wide ? "software\\valve\\steam\\activeprocess" : "software\\valve\\steam"))
        return stop(m,PS_ENTRY_REGISTRY);
    if (wide) {
        if (m->activeKey) return stop(m,PS_ENTRY_REGISTRY);
        m->activeKey=0x79100100+8*m->launch->keys;
        if (!ps_store(m,slot,8,m->activeKey)) return 0;
        ++m->launch->keys;
        *result=0;
        return 1;
    }
    if (!ps_store(m,slot,8,0)) return 0;
    *result=2; // ERROR_FILE_NOT_FOUND
    return 1;
}

static int guestRelaunch(Machine *m,U64 home,U64 *result) {
    U64 *r=m->cpu->regs,folder,show;
    char verb[PS_MODULE_NAME],url[PS_MODULE_NAME];
    if (!range(home+32,STACK_BASE,PS_ENTRY_STACK,16) ||
        !ps_load(m,home+32,8,&folder) || !ps_load(m,home+40,8,&show)) return stop(m,PS_ENTRY_ABI);
    if (r[CX] || r[9] || folder || (unsigned)show!=1 || m->out->relaunchStep)
        return stop(m,PS_ENTRY_RELAUNCH);
    if (!readName(m,r[DX],1,0,verb) || !readName(m,r[8],1,0,url)) return 0;
    if (!ps_streq(verb,"open") || !ps_streq(url,"steam://run/" PS_SCHOLAR_APP_TEXT "//")) return stop(m,PS_ENTRY_RELAUNCH);
    m->out->relaunchStep=m->steps;
    m->lastError=1155; // ERROR_NO_ASSOCIATION
    *result=31; // SE_ERR_NOASSOC
    return 1;
}

// Recognize only the expected message. Never pass guest text to the OS,
// logs or clipboard. A changed diagnostic is a new stop.
static int steamDiagnostic(Machine *m,U64 at) {
    static const char expected[]=
        "[S_API] SteamAPI_Init(): Loaded 'C:\\Program Files (x86)\\Steam\\steamclient64.dll' OK.\n";
    if (m->steamMessages || !m->launch->library) return stop(m,PS_ENTRY_DIAGNOSTIC);
    for (unsigned i=0;;i++) {
        U64 ch;
        if (!ps_load(m,at+i,1,&ch)) return 0;
        if (ch!=(unsigned char)expected[i]) return stop(m,PS_ENTRY_DIAGNOSTIC);
        if (!ch) break;
    }
    m->steamMessages++;
    return 1;
}

// Recognize only the standard Steam load error. Keep arbitrary dialog text
// out of reports, and stop on anything requiring a decision.
static int loadErrorDialog(Machine *m,U64 at) {
    static const char prefix[]="application load error ";
    char text[PS_MODULE_NAME];
    if (!readName(m,at,1,1,text)) return 0;
    if (__builtin_memcmp(text,prefix,sizeof prefix-1)) return 0;
    const char *tag=text+sizeof prefix-1;
    if (tag[0]<'a' || tag[0]>'z' || tag[1]!=':') return 0;
    U64 code=0;
    for (unsigned j=2;j<12;j++) {
        if (tag[j]<'0' || tag[j]>'9') return 0;
        code=10*code+tag[j]-'0';
    }
    if (tag[12] || code>UINT32_MAX) return 0;
    m->launch->loadGroup=(unsigned)(tag[0]-'a'+'A');
    m->launch->loadCode=(unsigned)code;
    return 1;
}

static int runtimeCall(Machine *m,int id,U64 target,U64 home,U64 *result) {
    U64 *r=m->cpu->regs,a=r[CX],b=r[DX],c=r[8];
    *result=0;
    int eid=findExport(target);
    switch (eid) {
    case EXP_MessageBoxA:
        if (!a && (unsigned)r[9]==0x10 && loadErrorDialog(m,b)) {
            *result=1; // IDOK is the only button. Let the EXE report its actual exit.
            return 1;
        }
        return stop(m,PS_ENTRY_WINDOW);
    case EXP_GetForegroundWindow: case EXP_GetActiveWindow: case EXP_GetShellWindow:
        return 1;
    case EXP_LCMapStringEx: case EXP_MultiByteToWideChar: case EXP_WideCharToMultiByte:
        return convertCall(m,eid,home,result);
    case EXP_InitializeCriticalSectionEx:
        if (!critical(m,a,INIT_LOCK)) return 0;
        *result=1;
        return 1;
    case EXP_FlsAlloc: case EXP_TlsAlloc:
        if (m->slots>=15) return stop(m,PS_ENTRY_FIBER);
        *result=++m->slots;
        return 1;
    case EXP_FlsSetValue: case EXP_FlsGetValue: case EXP_TlsSetValue: case EXP_TlsGetValue: case EXP_TlsFree: {
        unsigned index=(unsigned)a;
        if (!index || index>m->slots) return stop(m,PS_ENTRY_FIBER);
        if (eid==EXP_FlsGetValue || eid==EXP_TlsGetValue) {
            *result=m->cpu->fls[index];
            m->lastError=0;
        } else {
            m->cpu->fls[index]=eid==EXP_TlsFree ? 0 : b;
            *result=1;
        }
        return 1;
    }
    case EXP_NtSetInformationThread:
        // This guest has no thread visibility control. Reject the observed
        // request explicitly. Leave debug state, last error and host untouched.
        if (a!=UINT64_MAX-1 || (unsigned)b!=17 || c || (unsigned)r[9])
            return stop(m,PS_ENTRY_THREAD_INFO);
        *result=0xc00000bbu; // STATUS_NOT_SUPPORTED
        return 1;
    case EXP_RegQueryValueExW: return gameQuery(m,home,result);
    case EXP_RegCloseKey:
        if (!m->activeKey || a!=m->activeKey) return stop(m,PS_ENTRY_REGISTRY);
        m->activeKey=0;
        ++m->launch->closed;
        return 1;
    case EXP_RegOpenKeyExW: return guestSteamKey(m,home,1,result);
    case EXP_RegOpenKeyExA: return guestSteamKey(m,home,0,result);
    case EXP_ShellExecuteA: return guestRelaunch(m,home,result);
    case EXP_free:
        if (!a) return 1;
        if (a!=HEAP_BASE || !m->heapSize) return stop(m,PS_ENTRY_HEAP);
        m->heapSize=0;
        return 1;
    case EXP_FreeLibrary: {
        if (m->launch->library && a==DIRECT_CLIENT_BASE) { *result=1; return 1; }
        int module=ps_module_range(m,a,1);
        if (module<0 || PSModuleBase(module)!=a || !m->refs[module])
            return stop(m,PS_ENTRY_LIBRARY);
        if ((module!=PS_K32 && module!=PS_NTDLL) || m->refs[module]>1) --m->refs[module];
        *result=1;
        return 1;
    }
    case EXP_DeleteCriticalSection:
        if ((a&7) || !ps_writable(m,a,40)) return stop(m,PS_ENTRY_LOCK);
        for (unsigned i=0;i<m->locks;i++) if (m->cpu->lockAddress[i]==a) {
            m->cpu->lockAddress[i]=0;
            return 1;
        }
        return stop(m,PS_ENTRY_LOCK);
    case EXP_InterlockedFlushSList: case EXP_InitializeSListHead:
        if ((a&15) || !ps_writable(m,a,16)) return stop(m,PS_ENTRY_ARGUMENT);
        return ps_store(m,a,8,0) && ps_store(m,a+8,8,0);
    case EXP_InitializeCriticalSectionAndSpinCount:
        if (!critical(m,a,INIT_SPIN)) return 0;
        *result=1;
        return 1;
    case EXP_InitializeCriticalSection: return critical(m,a,INIT_DEFAULT);
    case EXP_EnterCriticalSection: return critical(m,a,ENTER_LOCK);
    case EXP_LeaveCriticalSection: return critical(m,a,LEAVE_LOCK);
    case EXP_SetUnhandledExceptionFilter: case EXP_GetFileType: case EXP_GetConsoleMode: case EXP_IsDebuggerPresent:
        return 1;
    case EXP_EncodePointer:
        *result=a^0x5a5a5a5a5a5a5a5aULL;
        return 1;
    case EXP_GetSystemInfo: {
        static const U64 info[]={9ULL|(4096ULL<<32),65536,0x7ffffffeffffULL,1,1,65536ULL|(6ULL<<32)};
        if (!ps_writable(m,a,sizeof info)) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<6;i++) if (!ps_store(m,a+8*i,8,info[i])) return 0;
        return 1;
    }
    case EXP_VirtualQuery: {
        if (c<48 || !ps_writable(m,b,48)) return stop(m,PS_ENTRY_ARGUMENT);
        U64 baseAddr=a&~4095ULL,allocBase=0,regSize=4096;
        unsigned allocProt=4,state=0x10000,prot=1,type=0; // MEM_FREE default
        if (range(a,m->base,m->plan->imageBytes,1)) {
            allocBase=m->base; allocProt=0x20; state=0x1000; type=0x1000000; prot=2;
            unsigned rva=(unsigned)(baseAddr-m->base);
            regSize=m->plan->headers>rva ? ((m->plan->headers+4095)&~4095u)-rva : 4096;
            for (unsigned j=0;j<m->plan->count;j++) {
                const PSImageRegion *s=m->plan->region+j;
                unsigned vsize=(s->size+4095)&~4095u;
                if (rva>=s->address && rva<s->address+vsize) {
                    regSize=s->address+vsize-rva;
                    prot=(s->flags&0x20000000u) ? ((s->flags&0x80000000u) ? 0x40 : 0x20)
                                                : ((s->flags&0x80000000u) ? 4 : 2);
                    break;
                }
            }
            if (rva/4096<sizeof m->game->imgProt && m->game->imgProt[rva/4096])
                prot=m->game->imgProt[rva/4096];
        } else if (range(a,STACK_BASE,PS_ENTRY_STACK,1)) {
            allocBase=STACK_BASE; allocProt=4; state=0x1000; prot=4; type=0x20000;
            regSize=STACK_BASE+PS_ENTRY_STACK-baseAddr;
        } else if (range(a,PROCESS_DATA,sizeof m->game->heap,1)) {
            allocBase=PROCESS_DATA; allocProt=4; state=0x1000; prot=4; type=0x20000;
            regSize=PROCESS_DATA+sizeof m->game->heap-baseAddr;
        } else if (m->reserved && range(a,m->area,m->reserved,1)) {
            allocBase=m->area; allocProt=4; type=0x20000;
            unsigned p0=(unsigned)(baseAddr-m->area)/4096;
            unsigned pmode=m->cpu->permission[p0];
            state=pmode ? 0x1000 : 0x2000;
            prot=pmode ? pmode : 0;
            unsigned end=p0+1;
            while (end<m->reserved/4096 && m->cpu->permission[end]==pmode) ++end;
            regSize=(U64)(end-p0)*4096;
        }
        U64 mbi[6]={baseAddr,allocBase,(U64)allocProt,regSize,
                    (U64)state|((U64)prot<<32),(U64)type};
        for (unsigned i=0;i<6;i++) if (!ps_store(m,b+8*i,8,mbi[i])) return 0;
        *result=48;
        return 1;
    }
    case EXP_GetOEMCP: case EXP_GetConsoleCP: *result=437; return 1;
    case EXP_HeapSize: {
        PSHeapBlock *block=liveBlock(m,c);
        if (a!=PROCESS_HEAP || ((unsigned)b) || !block) return stop(m,PS_ENTRY_HEAP);
        *result=block->size;
        return 1;
    }
    case EXP_VirtualFree:
        if (!decommit(m)) return 0;
        *result=1;
        return 1;
    case EXP_LoadLibraryExW: {
        char name[PS_MODULE_NAME];
        if (!b && c==8 && exactWide(m,a,LAUNCHER_DIR "\\steamclient64.dll"))
            return loadPeer(m,result);
        if (!a || b || (unsigned)c!=0x800) return stop(m,PS_ENTRY_LIBRARY);
        if (!readName(m,a,2,1,name)) return 0;
        unsigned module=ps_library_id(name);
        if (module==PS_MODULE_COUNT) return stop(m,PS_ENTRY_LIBRARY);
        m->refs[module]++;
        *result=PSModuleBase(module);
        return 1;
    }
    case EXP_GetCurrentThreadId: *result=GUEST_TID; return 1;
    case EXP_GetCurrentProcessId: *result=GAME_PID; return 1;
    case EXP_GetTickCount: {
        U64 sample=guestClock(m,CLOCK_TICK);
        if (!sample) return stop(m,PS_ENTRY_CLOCK);
        *result=(unsigned)(sample/1000000ULL);
        return 1;
    }
    case EXP_GetSystemTimeAsFileTime: case EXP_QueryPerformanceCounter: {
        int wall=eid==EXP_GetSystemTimeAsFileTime;
        U64 sample=guestClock(m,wall ? CLOCK_WALL : CLOCK_COUNTER);
        if (!sample) return stop(m,PS_ENTRY_CLOCK);
        if (!ps_store(m,a,8,sample)) return 0;
        *result=!wall;
        return 1;
    }
    case EXP_GetLastError: *result=m->lastError; return 1;
    case EXP_SetLastError: m->lastError=(unsigned)a; return 1;
    case EXP_GetProcessHeap: *result=PROCESS_HEAP; return 1;
    case EXP_HeapAlloc:
        if (a!=PROCESS_HEAP || ((unsigned)b&~8u)) return stop(m,PS_ENTRY_HEAP);
        return newBlock(m,c,result);
    case EXP_HeapFree: {
        if (a!=PROCESS_HEAP || (unsigned)b) return stop(m,PS_ENTRY_HEAP);
        PSHeapBlock *block=liveBlock(m,c);
        if (!block) return stop(m,PS_ENTRY_HEAP);
        block->size=0;
        *result=1;
        return 1;
    }
    case EXP_GetStartupInfoW: {
        // GUI guest, no inherited handles or parent-supplied startup options.
        uint8_t *info=ps_writable(m,a,104);
        if (!info) return stop(m,PS_ENTRY_WRITE);
        __builtin_memset(info,0,104);
        info[0]=104;
        return 1;
    }
    case EXP_GetStdHandle:
        if ((unsigned)a<0xfffffff4u || (unsigned)a>0xfffffff6u) return stop(m,PS_ENTRY_ARGUMENT);
        return 1;
    case EXP_GetCommandLineA: *result=CMD_A; return 1;
    case EXP_GetCommandLineW: *result=CMD_W; return 1;
    case EXP_GetModuleFileNameW: {
        static const char client[]=LAUNCHER_DIR "\\steamclient64.dll";
        if (a && (!m->launch->library || a!=DIRECT_CLIENT_BASE))
            return stop(m,PS_ENTRY_ARGUMENT);
        const char *name=a ? client : program;
        unsigned length=a ? sizeof client : sizeof program;
        if ((unsigned)c<length) return stop(m,PS_ENTRY_ARGUMENT);
        uint8_t *path=ps_writable(m,b,2*length);
        if (!path) return stop(m,PS_ENTRY_WRITE);
        widenAscii(path,name,length);
        *result=length-1;
        return 1;
    }
    case EXP_GetACP: *result=1252; return 1;
    case EXP_AreFileApisANSI: *result=1; return 1;
    case EXP_IsValidCodePage:
        if ((unsigned)a!=1252) return stop(m,PS_ENTRY_LOCALE);
        *result=1;
        return 1;
    case EXP_GetCPInfo: {
        if ((unsigned)a!=1252 && (unsigned)a!=0) return stop(m,PS_ENTRY_LOCALE);
        uint8_t *info=ps_writable(m,b,20);
        if (!info) return stop(m,PS_ENTRY_WRITE);
        __builtin_memset(info,0,20);
        info[0]=1;
        info[4]='?';
        *result=1;
        return 1;
    }
    case EXP_GetStringTypeW:
        if ((unsigned)a!=1 || (unsigned)c>512) return stop(m,PS_ENTRY_LOCALE);
        return transform(m,CLASSIFY,b,(unsigned)c,r[9],(unsigned)c,result);
    case EXP_GetEnvironmentStringsW:
        *result=guestEnvironment(m);
        return *result ? 1 : stop(m,PS_ENTRY_ENV_BLOCK);
    case EXP_FreeEnvironmentStringsW:
        if (!freeEnvironment(m,a)) return 0;
        *result=1;
        return 1;
    case EXP_OpenProcess:
        if ((unsigned)a==0x400 && !(unsigned)b && (unsigned)c==GUEST_PID &&
            m->launch->pid && !m->steamProcess) {
            *result=m->steamProcess=0x79110100+8*m->launch->opened++;
            return 1;
        }
        if ((unsigned)a!=0x400 || (unsigned)b || (unsigned)c) return stop(m,PS_ENTRY_ARGUMENT);
        m->lastError=87; // ERROR_INVALID_PARAMETER for PID zero
        return 1;
    case EXP_GetExitCodeProcess:
        if (!a || a!=m->steamProcess) return stop(m,PS_ENTRY_SERVICE);
        if (!ps_store(m,b,4,259)) return 0;
        ++m->launch->alive;
        *result=1;
        return 1;
    case EXP_CloseHandle:
        if (a && a==m->steamProcess) {
            m->steamProcess=0;
            ++m->launch->released;
            *result=1;
            return 1;
        }
        if (m->clientFile && a==m->clientFile) {
            m->clientFile=0;
            ++m->launch->filesClosed;
            *result=1;
            return 1;
        }
        return stop(m,PS_ENTRY_SERVICE);
    case EXP_CreateFileW: {
        if (!m->launch->library) return stop(m,PS_ENTRY_SERVICE);
        U64 disposition,attributes,template;
        if (m->clientFile || !m->game->clientLength || m->game->clientLength>PS_CLIENT_MAX_BYTES ||
            !m->game->readClient ||
            (unsigned)b!=0x80000000u || (unsigned)c!=1 || r[9] ||
            !exactWide(m,a,LAUNCHER_DIR "\\steamclient64.dll") ||
            !range(home+32,STACK_BASE,PS_ENTRY_STACK,24) || !ps_load(m,home+32,4,&disposition) ||
            !ps_load(m,home+40,4,&attributes) || !ps_load(m,home+48,8,&template) ||
            disposition!=3 || attributes!=128 || template) return stop(m,PS_ENTRY_ARGUMENT);
        m->filePosition=0;
        *result=m->clientFile=0x79120100+8*m->launch->files++;
        return 1;
    }
    case EXP_GetFileSize:
        if (!m->clientFile || a!=m->clientFile) return stop(m,PS_ENTRY_SERVICE);
        if (b && !ps_store(m,b,4,0)) return 0;
        *result=m->game->clientLength;
        return 1;
    case EXP_ReadFile: {
        if (!m->clientFile || a!=m->clientFile) return stop(m,PS_ENTRY_SERVICE);
        U64 overlap;
        if (!ps_load(m,home+32,8,&overlap) || overlap || !ps_writable(m,r[9],4)) return stop(m,PS_ENTRY_ARGUMENT);
        unsigned left=m->game->clientLength-m->filePosition,n=(unsigned)c;
        if (n>left) n=left;
        if (n) {
            uint8_t *dest=ps_writable(m,b,n);
            if (!dest) return stop(m,PS_ENTRY_WRITE);
            if (!m->game->readClient(m->game->clientFd,m->filePosition,dest,n)) return stop(m,PS_ENTRY_READ);
        }
        if (!ps_store(m,r[9],4,n)) return 0;
        m->filePosition+=n;
        m->launch->bytes+=n;
        *result=1;
        return 1;
    }
    case EXP_GetModuleHandleExA:
        if (!m->peer->exports) return stop(m,PS_ENTRY_SERVICE);
        if ((unsigned)a!=6 || !range(b,DIRECT_CLIENT_BASE,0x10000,1)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!ps_store(m,c,8,DIRECT_CLIENT_BASE)) return 0;
        *result=1;
        return 1;
    case EXP_OutputDebugStringA: return steamDiagnostic(m,a);
    case EXP_GetCurrentDirectoryW: return guestDirectory(m,(unsigned)a,b,result);
    case EXP_GetFileAttributesExW: {
        // GetFileExInfoStandard uses a 36-byte WIN32_FILE_ATTRIBUTE_DATA.
        // All three directories exist in the guest. The manifest does not.
        // Check the search order without touching a host path or output byte.
        char path[PS_MODULE_NAME];
        if ((unsigned)b || !ps_writable(m,c,36)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!readName(m,a,2,0,path)) return 0;
        unsigned i=m->manifestRequests;
        if (i>=sizeof manifests/sizeof *manifests || !ps_streq(path,manifests[i]))
            return stop(m,PS_ENTRY_ARGUMENT);
        m->manifestRequests++;
        m->lastError=2; // ERROR_FILE_NOT_FOUND, return FALSE
        return 1;
    }
    case EXP_TerminateProcess:
        if (a!=UINT64_MAX) return stop(m,PS_ENTRY_ARGUMENT);
        m->out->exitCode=(unsigned)b;
        return stop(m,PS_ENTRY_TERMINATE);
    case EXP_GetCurrentThread:
        *result=UINT64_MAX-1; // Guest pseudo handle, never passed to the OS.
        return 1;
    default:
        return stop(m,id==PS_USER32 ? PS_ENTRY_WINDOW : PS_ENTRY_SERVICE);
    }
}

int ps_module_call(Machine *m,U64 target,U64 next,int tail) {
    unsigned kind=ps_call_kind(m,target);
    if (!kind) return stop(m,PS_ENTRY_IMPORT);
    U64 *regs=m->cpu->regs,sp=regs[SP],arg=regs[CX],value;
    U64 home=sp+(tail ? 8 : 0);
    if ((home&15) || !range(home,STACK_BASE,PS_ENTRY_STACK,32) ||
        !range(home-8,STACK_BASE,PS_ENTRY_STACK,8)) return stop(m,PS_ENTRY_ABI);
    char name[PS_MODULE_NAME];
    if (kind==CALL_PIPE) {
        if (!gamePipe(m,&value)) return 0;
    } else if (kind==CALL_CLIENT) {
        if (!gameClientMethod(m,target,home,&value)) return 0;
    } else if (kind==CALL_FACTORY) {
        if (!gameFactory(m,&value)) return 0;
    } else if (target==m->lookup && !arg && m->peer->factory) {
        if (!readName(m,regs[DX],1,0,name) || !ps_streq(name,"Steam_ReleaseThreadLocalMemory"))
            return stop(m,PS_ENTRY_ARGUMENT);
        m->lastError=127;
        value=0;
    } else if (target==m->lookup && m->launch->library && arg==DIRECT_CLIENT_BASE) {
        if (regs[DX]<=65535 || !readName(m,regs[DX],1,0,name) || !ps_streq(name,"CreateInterface"))
            return stop(m,PS_ENTRY_EXPORT);
        value=DIRECT_FACTORY;
        ++m->peer->exports;
    } else if (target==m->lookup) {
        int module=ps_module_range(m,arg,1);
        if (module<0 || PSModuleBase(module)!=arg || regs[DX]<=65535)
            return stop(m,PS_ENTRY_ARGUMENT);
        if (!readName(m,regs[DX],1,0,name)) return 0;
        value=PSModuleExport(module,name);
        if (!value && ps_streq(name,"FlsFree")) {
            m->lastError=127;
            value=0;
        } else if (!value) {
            return stop(m,PS_ENTRY_EXPORT);
        }
    } else if (target==m->wide || target==m->ansi || target==m->library) {
        value=m->base;
        if (arg) {
            if (!readName(m,arg,target==m->wide ? 2 : 1,1,name)) return 0;
            unsigned module=ps_library_id(name);
            if (m->launch->library && target!=m->library && ps_streq(name,"steamclient64.dll")) {
                value=DIRECT_CLIENT_BASE;
            } else if (target==m->ansi && ps_streq(name,"steamclient64.dll")) {
                m->lastError=126;
                value=0;
            } else {
                if (module==PS_MODULE_COUNT)
                    return stop(m,target==m->library ? PS_ENTRY_LIBRARY : PS_ENTRY_ARGUMENT);
                if (target==m->library) m->refs[module]++;
                else if (!m->refs[module]) return stop(m,PS_ENTRY_LIBRARY);
                value=PSModuleBase(module);
            }
        } else if (target==m->library) return stop(m,PS_ENTRY_ARGUMENT);
    } else if (target==exportAddrs[EXP_calloc]) {
        if (m->callocUsed || !arg || !regs[DX] || regs[DX]>PS_ENTRY_DATA/arg)
            return stop(m,PS_ENTRY_HEAP);
        m->callocUsed=1;
        m->heapSize=(unsigned)(arg*regs[DX]);
        value=HEAP_BASE;
    } else if (target==exportAddrs[EXP_VirtualAlloc]) {
        if (!allocate(m,&value)) return 0;
    } else if (target==exportAddrs[EXP_IsBadReadPtr]) {
        value=regs[DX]>UINT32_MAX || !ps_readable(m,arg,(unsigned)regs[DX]);
    } else if (target==exportAddrs[EXP_VirtualProtect]) {
        if (!protectPages(m)) return 0;
        value=1;
    } else if (!runtimeCall(m,ps_module_range(m,target,1),target,home,&value)) {
        return 0;
    }

    if (tail) {
        if (!ps_load(m,sp,8,&next)) return 0;
        regs[SP]=home;
    } else if (!ps_store(m,sp-8,8,next)) return 0;
    m->out->apiCalls++;
    m->cpu->ip=next;
    if (home-8<INITIAL_SP && INITIAL_SP-(home-8)>m->out->stackUsed)
        m->out->stackUsed=(unsigned)(INITIAL_SP-(home-8));
    regs[AX]=value;
    return 1;
}

static int loadPeer(Machine *m,U64 *result) {
    PeerRuntime *p=m->peer;
    if (p->started || !m->launch->path || !m->launch->alive ||
        m->activeKey || m->steamProcess) return stop(m,PS_ENTRY_LIBRARY);
    p->started=1;
    ++m->launch->library;
    *result=DIRECT_CLIENT_BASE;
    return 1;
}

static int gameFactory(Machine *m,U64 *result) {
    char name[PS_MODULE_NAME]={0};
    if (m->cpu->regs[DX] || !readName(m,m->cpu->regs[CX],1,0,name))
        return stop(m,PS_ENTRY_FACTORY);
    if (!ps_streq(name,"SteamClient014") && !ps_streq(name,"SteamClient017")) return stop(m,PS_ENTRY_FACTORY);
    *result=DIRECT_OBJ_BASE+(U64)GAME_CLIENT*16;
    if (ps_streq(name,"SteamClient014")) {
        m->peer->objects[GAME_CLIENT]=m->peer->client=*result;
        m->peer->method=DIRECT_THUNK_BASE+(U64)GAME_CLIENT*128;
    }
    ++m->peer->factory;
    return 1;
}

static int gamePipe(Machine *m,U64 *result) {
    PeerRuntime *p=m->peer;
    if (m->cpu->regs[CX]!=p->client || m->launch->pipeCalls) return stop(m,PS_ENTRY_ABI);
    ++m->launch->pipeCalls;
    *result=1;
    m->launch->pipeHandle=1;
    ++m->launch->pipeReturns;
    return 1;
}

static int gameClientMethod(Machine *m,U64 target,U64 home,U64 *result) {
    PeerRuntime *p=m->peer;
    PSLaunchResult *x=m->launch;
    U64 *r=m->cpu->regs,object=r[CX];
    unsigned kind=0,slot=0;
    while (kind<GAME_INTERFACES && p->objects[kind]!=object) ++kind;
    if (!object || kind==GAME_INTERFACES || !x->pipeHandle || x->pipeReleased)
        return stop(m,PS_ENTRY_ABI);
    U64 thunkBase=DIRECT_THUNK_BASE+(U64)kind*128;
    if (!range(target,thunkBase,16*8,8) || (target&7)) return stop(m,PS_ENTRY_ABI);
    slot=(unsigned)((target-thunkBase)/8);
    ++x->methodCalls;
    x->methodSlot=slot;
    x->methodKind=kind;
    const PSNativeSteamSession *s=p->direct;
    if (kind==GAME_CLIENT && slot==1) {
        if ((unsigned)r[DX]!=x->pipeHandle) return stop(m,PS_ENTRY_ARGUMENT);
        *result=1;
        x->pipeReleased=1;
        p->objects[GAME_UTILS]=0;
    } else if (kind==GAME_CLIENT && slot==2) {
        if ((unsigned)r[DX]!=x->pipeHandle || x->connectCalls) return stop(m,PS_ENTRY_ARGUMENT);
        ++x->connectCalls;
        ++x->connectReturns;
        p->localUser=1;
        *result=1;
    } else if (kind==GAME_CLIENT && slot==4) {
        if ((unsigned)r[DX]!=x->pipeHandle || !p->localUser || x->userReleased ||
            (unsigned)r[8]!=p->localUser) return stop(m,PS_ENTRY_ARGUMENT);
        x->userReleased=1;
        p->objects[GAME_USER]=p->objects[GAME_APPS]=p->objects[GAME_TICKET]=0;
        *result=0;
    } else if (kind==GAME_CLIENT && (slot==5 || slot==12 || slot==15)) {
        char name[PS_MODULE_NAME]={0};
        if (!p->localUser || x->userReleased || (unsigned)r[DX]!=p->localUser ||
            (unsigned)r[8]!=x->pipeHandle || !readName(m,r[9],1,0,name)) return stop(m,PS_ENTRY_ARGUMENT);
        unsigned requested=0,version=0;
        if (slot==5) {
            requested=GAME_USER;
            version=ps_streq(name,"SteamUser016") ? 16 : ps_streq(name,"SteamUser017") ? 17 : ps_streq(name,"SteamUser018") ? 18 : 0;
            x->userInterface=version;
        } else if (slot==12) {
            requested=GAME_TICKET;
            version=ps_streq(name,"STEAMAPPTICKET_INTERFACE_VERSION001") ? 1 : 0;
        } else {
            requested=GAME_APPS;
            version=ps_streq(name,"STEAMAPPS_INTERFACE_VERSION005") ? 5 :
                    ps_streq(name,"STEAMAPPS_INTERFACE_VERSION006") ? 6 :
                    ps_streq(name,"STEAMAPPS_INTERFACE_VERSION007") ? 7 : 0;
        }
        if (!version) return stop(m,PS_ENTRY_GAME_CLIENT);
        *result=DIRECT_OBJ_BASE+(U64)requested*16;
        p->objects[requested]=*result;
        ++x->interfaces;
    } else if (kind==GAME_CLIENT && slot==9) {
        char name[PS_MODULE_NAME]={0};
        if ((unsigned)r[DX]!=x->pipeHandle || !readName(m,r[8],1,0,name) || !ps_streq(name,"SteamUtils007"))
            return stop(m,PS_ENTRY_ARGUMENT);
        *result=DIRECT_OBJ_BASE+(U64)GAME_UTILS*16;
        p->objects[GAME_UTILS]=*result;
        ++x->interfaces;
    } else if (kind==GAME_UTILS && slot==2) {
        *result=1;
        x->universe=1;
    } else if (kind==GAME_UTILS && slot==9) {
        ++x->appQueries;
        *result=x->appID=s->appId;
    } else if (kind==GAME_USER && slot==0) {
        if (x->userReleased) return stop(m,PS_ENTRY_ARGUMENT);
        *result=p->localUser;
    } else if (kind==GAME_USER && slot==1) {
        if (x->userReleased) return stop(m,PS_ENTRY_ARGUMENT);
        *result=1;
    } else if (kind==GAME_USER && slot==2) {
        if (x->userReleased) return stop(m,PS_ENTRY_ARGUMENT);
        if (!ps_store(m,r[DX],8,s->steamId)) return 0;
        ++x->identityQueries;
        *result=r[DX];
    } else if (kind==GAME_APPS && (slot==0 || slot==6)) {
        if (x->userReleased || (slot==6 && (unsigned)r[DX]!=PS_SCHOLAR_APP_ID)) return stop(m,PS_ENTRY_ARGUMENT);
        *result=1;
    } else if (kind==GAME_TICKET && slot==0) {
        unsigned n=(unsigned)r[9];
        if (x->userReleased || !p->localUser || (unsigned)r[DX]!=PS_SCHOLAR_APP_ID ||
            !n || n>65536 || !range(home+32,STACK_BASE,PS_ENTRY_STACK,32))
            return stop(m,PS_ENTRY_ARGUMENT);
        uint8_t *buffer=ps_writable(m,r[8],n);
        if (!buffer) return stop(m,PS_ENTRY_WRITE);
        U64 at[4];
        uint8_t *outputs[4];
        for (unsigned j=0;j<4;j++) {
            if (!ps_load(m,home+32+j*8,8,at+j) || !(outputs[j]=ps_writable(m,at[j],4)) ||
                (at[j]<r[8]+n && r[8]<at[j]+4)) return stop(m,PS_ENTRY_ARGUMENT);
            for (unsigned k=0;k<j;k++)
                if (at[j]<at[k]+4 && at[k]<at[j]+4) return stop(m,PS_ENTRY_ARGUMENT);
        }
        ++x->ticketQueries;
        unsigned len=s->ticketLength;
        if (len<50 || len>sizeof s->ticket || len>n) return stop(m,PS_ENTRY_GAME_CLIENT);
        unsigned offSig=(unsigned)little(s->ticket,4);
        if (offSig<50 || offSig>=len) return stop(m,PS_ENTRY_GAME_CLIENT);
        __builtin_memcpy(buffer,s->ticket,len);
        unsigned vals[4]={16u,8u,offSig,len-offSig};
        for (unsigned j=0;j<4;j++) ps_put32(outputs[j],vals[j]);
        *result=len;
        x->ticketReturned=1;
    } else {
        return stop(m,PS_ENTRY_GAME_CLIENT);
    }
    ++x->methodReturns;
    return 1;
}

static void recordFaultOffset(Machine *m) {
    U64 ip=m->cpu->ip;
    if (range(ip,m->base,m->plan->imageBytes,1)) m->launch->address=(unsigned)(ip-m->base);
    else if (range(ip,m->area,m->reserved,1)) m->launch->address=(unsigned)(ip-m->area);
}

static int gameStart(PSLaunchImage *game, PSLaunchResult *launch, PeerRuntime *peer) {
    ensureExports();
    const PSImagePlan *p=&game->plan;
    const uint8_t *image=game->bytes;
    const PSImageResult *result=&game->image;
    PSGuestState *state=&game->cpu;
    PSEntryReport *out=&launch->entry;
    *out=(PSEntryReport){0};
    if (p->base!=0x140000000ULL || p->imageBytes!=PS_IMAGE_BYTES ||
        p->count!=PS_IMAGE_SECTIONS || result->sections!=p->count ||
        result->fixed!=95733 || result->imports!=408 || p->entry>=p->imageBytes) {
        out->stop=PS_ENTRY_LAYOUT;
        return 0;
    }
    U64 base=p->base+(1ULL<<32);
    Machine m={.plan=p,.image=image,.cpu=state,.out=out,.base=base,.imports=result,
        .game=game,.launch=launch,.peer=peer,
        .wide=exportAddrs[EXP_GetModuleHandleW],.ansi=exportAddrs[EXP_GetModuleHandleA],
        .lookup=exportAddrs[EXP_GetProcAddress],.library=exportAddrs[EXP_LoadLibraryA]};
    m.refs[PS_K32]=m.refs[PS_NTDLL]=1;
    m.fastGen=1;
    __builtin_memset(game->imgProt,0,sizeof game->imgProt);
    for (unsigned pg=0;pg<(p->headers+4095)/4096 && pg<sizeof game->imgProt;pg++)
        game->imgProt[pg]=READ_ONLY;
    for (unsigned j=0;j<p->count;j++) {
        const PSImageRegion *s=p->region+j;
        uint8_t prot=(s->flags&0x20000000u) ? ((s->flags&0x80000000u) ? 0x40 : 0x20)
                                            : ((s->flags&0x80000000u) ? 4 : 2);
        unsigned p0=s->address/4096,p1=(s->address+s->size+4095)/4096;
        for (unsigned pg=p0;pg<p1 && pg<sizeof game->imgProt;pg++) game->imgProt[pg]=prot;
    }
    if (!m.wide || !m.ansi || !m.lookup || !m.library || !exportAddrs[EXP_VirtualAlloc] ||
        !exportAddrs[EXP_IsBadReadPtr] || !exportAddrs[EXP_VirtualProtect] || !exportAddrs[EXP_calloc] ||
        !result->moduleSlot || !result->procSlot)
        return stop(&m,PS_ENTRY_LAYOUT);
    ps_guest_command(state);
    launch->started=1;
    state->ip=base+p->entry;
    state->flags=0x202;
    state->regs[SP]=INITIAL_SP;
    const unsigned budget=4000000000u;
    unsigned nextReport=0x400000u;
    int ok=0;
    while (m.steps<budget) {
        if (m.steps>=nextReport) {
            nextReport=m.steps+0x400000u;
            if (game->progress && !game->progress(game->observer,m.steps)) {
                stop(&m,PS_ENTRY_CANCELLED);
                goto done;
            }
        }
        if (range(state->ip,m.area,m.reserved,1)) {
            unsigned chunk=nextReport>m.steps ? nextReport-m.steps : 1u;
            if (budget-m.steps<chunk) chunk=budget-m.steps;
            int ran=ps_x64_fast_run(&m,chunk);
            if (ran<0) {
                recordFaultOffset(&m);
                goto done;
            }
            if (ran>0 && m.steps>=budget) break;
            if (ran>0 && m.steps>=nextReport) continue;
        }
#ifdef PS_AOT
        // Transfer only at the actual CRT boundary, after the game's own launch checks.
        if (game->compiledEntry && state->ip==base+game->compiledEntry &&
            launch->ticketReturned && launch->userReleased && launch->pipeReleased && !launch->loadGroup) {
            launch->address=game->compiledEntry;
            game->reachedEntry=1;
            ok=1;
            goto done;
        }
#endif
        if (!ps_x64_step(&m)) {
            recordFaultOffset(&m);
            goto done;
        }
        m.steps++;
        U64 sp=state->regs[SP];
        if (!range(sp,STACK_BASE,PS_ENTRY_STACK,1)) {
            stop(&m,PS_ENTRY_WRITE);
            goto done;
        }
        if (sp<INITIAL_SP && INITIAL_SP-sp>out->stackUsed) out->stackUsed=(unsigned)(INITIAL_SP-sp);
    }
    stop(&m,PS_ENTRY_LIMIT);
done:
    launch->instructions=m.steps;
    return ok;
}

static void writeWideReg(uint8_t dst[96],const char *text) {
    unsigned len=(unsigned)__builtin_strlen(text);
    if (len>47) len=47;
    widenAscii(dst,text,len);
    dst[2*len]=dst[2*len+1]=0;
}

int PSLaunchScholarDirect(PSLaunchImage *game,PSLaunchResult *result,const PSNativeSteamSession *steam) {
    if (!game || !result || !steam || !steam->steamId || steam->appId!=PS_SCHOLAR_APP_ID ||
        steam->ticketLength<50 || steam->ticketLength>sizeof steam->ticket ||
        !game->clientLength || game->clientLength>PS_CLIENT_MAX_BYTES || !game->readClient) return 0;
    *result=(PSLaunchResult){0};
    PeerRuntime peer={0};
    peer.direct=steam;
    writeWideReg(peer.activeValues[0],LAUNCHER_DIR "\\steamclient.dll");
    writeWideReg(peer.activeValues[1],LAUNCHER_DIR "\\steamclient64.dll");
    writeWideReg(peer.activeValues[2],"Public");
    ps_put32(peer.activeValues[3],GUEST_PID);
    ps_put32(peer.activeValues[4],(uint32_t)steam->steamId);
    result->ready=1;
    gameStart(game,result,&peer);
    PSClearPrivate(&peer,sizeof peer);
    return result->started;
}
