// Bounded Win32/CRT/SteamStub host API emulation and direct Scholar launcher.
#include "entry_internal.h"

static int loadPeer(Machine *, U64 *);
static int gameFactory(Machine *, U64 *);
static int gamePipe(Machine *, U64 *);
static int gameClientMethod(Machine *, U64, U64, U64 *);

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

static int same(const char *a,const char *b) {
    while (*a && *a==*b) { a++; b++; }
    return *a==*b;
}

// Test 73 exposes just three client DLLs. Both the IPC and HID threads
// try the same four SDL3 lookups. A miss never searches the host.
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
    if (same(name,"kernel32.dll") || same(name,"kernel32")) return PS_K32;
    if (same(name,"ntdll.dll") || same(name,"ntdll")) return PS_NTDLL;
    if (same(name,"msvcrt.dll") || same(name,"msvcrt")) return PS_CRT;
    if (same(name,"advapi32.dll") || same(name,"advapi32")) return PS_ADVAPI;
    if (same(name,"shell32.dll") || same(name,"shell32")) return PS_SHELL;
    if (same(name,"user32.dll") || same(name,"user32")) return PS_USER32;
    if (same(name,"api-ms-win-core-localization-l1-2-1") || same(name,"api-ms-win-core-localization-l1-2-1.dll") ||
        same(name,"kernelbase.dll") || same(name,"kernelbase") ||
        same(name,"api-ms-win-core-synch-l1-2-0") || same(name,"api-ms-win-core-synch-l1-2-0.dll") ||
        same(name,"api-ms-win-core-fibers-l1-1-1") || same(name,"api-ms-win-core-fibers-l1-1-1.dll") ||
        same(name,"api-ms-win-core-fibers-l1-1-2") || same(name,"api-ms-win-core-fibers-l1-1-2.dll"))
        return PS_KERNELBASE;
    return PS_MODULE_COUNT;
}

// A single, bounded private reservation. Deliberately exclude every host
// address and everything outside the guest's data allocation range. A
// repeated commit preserves existing bytes and counts only new pages.
static int allocate(Machine *m,U64 *result) {
    U64 *regs=m->cpu->regs,at=regs[CX],n=regs[DX];
    unsigned kind=(unsigned)regs[8],flags=(unsigned)regs[9];
    if (!n || n>PS_ENTRY_DATA || flags!=4) return stop(m,PS_ENTRY_ALLOC);
    if (kind==0x2000) {
        if (!at) at=0x74000000;
        U64 base=at&~65535ULL;
        if (m->out->reserved || base<0x74000000 || at>=0x200000000ULL ||
            at-base+n>PS_ENTRY_DATA) return stop(m,PS_ENTRY_ALLOC);
        m->area=base;
        m->out->reserved=(unsigned)((at-base+n+4095)&~4095ULL);
        *result=base;
        return 1;
    }
    if (kind!=0x1000 || !range(at,m->area,m->out->reserved,(unsigned)n))
        return stop(m,PS_ENTRY_ALLOC);
    unsigned first=(unsigned)(at-m->area)/4096;
    unsigned last=(unsigned)(at-m->area+n-1)/4096;
    for (unsigned i=first;i<=last;i++) {
        if (!m->cpu->permission[i]) {
            m->out->committed+=4096;
            m->cpu->permission[i]=READ_WRITE;
        }
    }
    m->out->commits++;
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
        if (!ps_store(m,output,4,old)) return 0;
        m->out->changes++;
        return 1;
    }
    if (!n || n>PS_ENTRY_DATA || !range(at,m->area,m->out->reserved,(unsigned)n) ||
        !ps_writable(m,output,4)) return stop(m,PS_ENTRY_ARGUMENT);
    unsigned first=(unsigned)(at-m->area)/4096;
    unsigned last=(unsigned)(at-m->area+n-1)/4096;
    unsigned old=m->cpu->permission[first];
    if (mode!=READ_WRITE && output<m->area+4096*(last+1) && output+4>m->area+4096*first)
        return stop(m,PS_ENTRY_ARGUMENT);
    if (!guestProtect(m->cpu,first,last,mode)) return stop(m,PS_ENTRY_PROTECT);
    if (++m->fastGen>=16384) {
        m->fastGen=1;
        __builtin_memset(m->game->fastCache,0,sizeof m->game->fastCache);
    }
    if (!ps_store(m,output,4,old)) return 0;
    if (!m->out->changes) {
        m->out->protectBytes=(unsigned)n;
        m->out->protection=mode;
    }
    m->out->changes++;
    return 1;
}

// A mapped DLL may narrow its own data permissions, then restore them.
static int decommit(Machine *m) {
    U64 *r=m->cpu->regs,at=r[CX],n=r[DX];
    if (m->game && (unsigned)r[8]==0x8000 && !n && at==m->area && m->out->reserved) {
        unsigned pages=m->out->reserved/4096;
        for (unsigned i=0;i<pages;i++) {
            if (m->cpu->permission[i]) {
                m->cpu->permission[i]=0;
                m->out->committed-=4096;
                for (unsigned j=0;j<4096;j++) m->cpu->pages[i*4096+j]=0;
            }
        }
        m->out->reserved=0;
        m->out->decommits++;
        if (++m->fastGen>=16384) {
            m->fastGen=1;
            __builtin_memset(m->game->fastCache,0,sizeof m->game->fastCache);
        }
        return 1;
    }
    if ((unsigned)r[8]!=0x4000 || !n || n>PS_ENTRY_DATA ||
        !range(at,m->area,m->out->reserved,(unsigned)n)) return stop(m,PS_ENTRY_ALLOC);
    unsigned first=(unsigned)(at-m->area)/4096,last=(unsigned)(at-m->area+n-1)/4096;
    for (unsigned i=first;i<=last;i++) {
        if (!m->cpu->permission[i]) continue;
        m->cpu->permission[i]=0;
        m->out->committed-=4096;
        for (unsigned j=0;j<4096;j++) m->cpu->pages[i*4096+j]=0;
    }
    if (m->game && ++m->fastGen>=16384) {
        m->fastGen=1;
        __builtin_memset(m->game->fastCache,0,sizeof m->game->fastCache);
    }
    m->out->decommits++;
    return 1;
}

enum { INIT_LOCK, INIT_DEFAULT, INIT_SPIN, ENTER_LOCK, LEAVE_LOCK };
static int critical(Machine *m,U64 at,unsigned operation) {
    if ((at&7) || !ps_writable(m,at,40)) return stop(m,PS_ENTRY_LOCK);
    unsigned i=0;
    U64 *locks=m->cpu->lockAddress;
    while (i<m->out->locks && locks[i]!=at) i++;
    if (operation==INIT_LOCK || operation==INIT_DEFAULT || operation==INIT_SPIN) {
        if (i!=m->out->locks || (operation==INIT_LOCK && (unsigned)m->cpu->regs[8]) || i>=128u)
            return stop(m,PS_ENTRY_LOCK);
        locks[m->out->locks++]=at;
        return ps_store(m,at,8,UINT64_MAX) && ps_store(m,at+8,8,UINT32_MAX) &&
               ps_store(m,at+16,8,0) && ps_store(m,at+24,8,0) &&
               ps_store(m,at+32,8,operation==INIT_DEFAULT ? 0 : (unsigned)m->cpu->regs[DX]);
    }
    U64 depth,owner;
    if (i==m->out->locks || !ps_load(m,at+12,4,&depth) || !ps_load(m,at+16,8,&owner) ||
        owner!=(depth ? GUEST_TID : 0)) return stop(m,PS_ENTRY_LOCK);
    if (operation==ENTER_LOCK) {
        if (depth>=INT32_MAX) return stop(m,PS_ENTRY_LOCK);
        depth++;
        m->out->enters++;
    } else {
        if (!depth) return stop(m,PS_ENTRY_LOCK);
        depth--;
        m->out->leaves++;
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
    for (unsigned i=0;i<bytes-1;i++) cpu->command[i+1]=(uint8_t)path[i];
    cpu->command[bytes]='"';
    cpu->command[bytes+1]=0;
    for (unsigned i=0;i<bytes+2;i++) {
        cpu->wideCommand[2*i]=cpu->command[i];
        cpu->wideCommand[2*i+1]=0;
    }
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
    for (unsigned i=0;i<need;i++) {
        path[i*2]=(uint8_t)GUEST_DIRECTORY[i];
        path[i*2+1]=0;
    }
    m->out->directoryUnits=capacity;
    m->out->directoryLength=need-1;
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
        m->out->converted+=n;
    }
    *result=operation==CLASSIFY ? 1 : n;
    if (operation==DECODE) m->out->decode++;
    else if (operation==ENCODE) m->out->encode++;
    else if (operation==CLASSIFY) m->out->types++;
    else m->out->cases++;
    return 1;
}

// Support bounded, well-formed UTF-8 only. Leave malformed input and other
// flag combinations to a later compatibility test. Stage all UTF-16 units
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
        m->out->converted+=n;
    }
    m->out->decode++;
    m->out->utf8Calls++;
    if (capacity) m->out->utf16Units+=n;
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
        for (unsigned i=0;i<n;i++) output[i]=bytes[i];
        m->out->converted+=n;
        m->out->utf8Bytes+=n;
    }
    *result=n;
    m->out->encode++;
    return 1;
}

// Arguments 5..9 follow the 32-byte Windows x64 home area. A tail jump
// retains its caller's return address, so moduleCall supplies the home base.
static int convertCall(Machine *m,U64 target,U64 home,U64 *result) {
    U64 *r=m->cpu->regs,src=r[8],args[5]={0};
    unsigned count=(unsigned)r[9],flags=(unsigned)r[DX];
    int mapping=target==PSModuleExport(PS_KERNELBASE,"LCMapStringEx");
    int encode=target==PSKernelExport("WideCharToMultiByte");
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
    unsigned i=m->out->envCopies;
    if (i>=4) return 0;
    uint8_t *dest=m->cpu->environment[i];
    const char *block=gameEnvironment;
    unsigned bytes=sizeof gameEnvironment;
    for (unsigned j=0;j<bytes;j++) {
        dest[2*j]=(uint8_t)block[j];
        dest[2*j+1]=0;
        if (!block[j] && j) m->out->envEntries+=block[j-1]!=0;
    }
    m->cpu->envLength[i]=bytes*2;
    m->out->envCopies++;
    m->out->envBytes+=bytes*2;
    return ENV_BASE+i*4096;
}

static int freeEnvironment(Machine *m,U64 at) {
    if (!range(at,ENV_BASE,4*4096,1) || (at&4095)) return stop(m,PS_ENTRY_ENV_BLOCK);
    unsigned i=(unsigned)(at-ENV_BASE)/4096;
    if (!m->cpu->envLength[i]) return stop(m,PS_ENTRY_ENV_BLOCK);
    m->cpu->envLength[i]=0;
    m->out->envFrees++;
    return 1;
}

static PSHeapBlock *liveBlock(Machine *m,U64 at) {
    unsigned i=ps_block_index(m,at);
    if (i>=m->out->blocks) return 0;
    PSHeapBlock *block=m->game->blocks+i;
    return block->size && at==PROCESS_DATA+block->offset ? block : 0;
}

static void retireBlock(Machine *m,PSHeapBlock *block) {
    m->out->heapFreedBytes+=block->size;
    block->size=0;
    m->out->heapFrees++;
}

static int newBlock(Machine *m,U64 size,U64 *result) {
    unsigned i=m->out->blocks,at=m->heapNext;
    unsigned limit=sizeof m->game->blocks/sizeof *m->game->blocks;
    if (i>=limit || !size || at>sizeof m->game->heap || size>sizeof m->game->heap-at)
        return stop(m,PS_ENTRY_HEAP);
    m->game->blocks[i]=(PSHeapBlock){at,(unsigned)size};
    ++m->out->blocks;
    m->heapNext=at+(((unsigned)size+15)&~15u);
    m->out->processBytes+=(unsigned)size;
    *result=PROCESS_DATA+at;
    return 1;
}

static unsigned guestTick(U64 nanos) {
    return (unsigned)(nanos/1000000ULL);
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
    if (!m->activeKey || !m->peer || r[CX]!=m->activeKey || r[8] ||
        !range(home+32,STACK_BASE,PS_ENTRY_STACK,16) ||
        !ps_load(m,home+32,8,&at) || !ps_load(m,home+40,8,&size) ||
        !ps_writable(m,size,4) || !ps_load(m,size,4,&capacity) ||
        (r[9] && !ps_writable(m,r[9],4)) || !readName(m,r[DX],2,1,name))
        return stop(m,PS_ENTRY_REGISTRY);
    unsigned i=0;
    while (i<5 && !same(name,keys[i])) ++i;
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
    if (!same(name,wide ? "software\\valve\\steam\\activeprocess" : "software\\valve\\steam"))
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
    m->out->installKeyMiss++;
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
    if (!same(verb,"open") || !same(url,"steam://run/" PS_SCHOLAR_APP_TEXT "//")) return stop(m,PS_ENTRY_RELAUNCH);
    m->out->relaunchStep=m->out->steps;
    m->lastError=1155; // ERROR_NO_ASSOCIATION
    *result=31; // SE_ERR_NOASSOC
    return 1;
}

// Recognize only the expected messages for each path. Never pass guest
// text to the OS, logs or clipboard. A changed diagnostic is a new stop.
static int steamDiagnostic(Machine *m,U64 at) {
    static const char messages[][96]={
        "[S_API] SteamAPI_Init(): SteamAPI_IsSteamRunning() did not locate a running instance of Steam.\n",
        "[S_API] SteamAPI_Init(): Could not determine Steam client install directory.\n"
    };
    unsigned next=m->out->steamMessages;
    if (next>=2) return stop(m,PS_ENTRY_DIAGNOSTIC);
    const char *expected=messages[next];
    if (m->peer) {
        if (next || !m->launch->library) return stop(m,PS_ENTRY_DIAGNOSTIC);
        expected="[S_API] SteamAPI_Init(): Loaded 'C:\\Program Files (x86)\\Steam\\steamclient64.dll' OK.\n";
    }
    for (unsigned i=0;;i++) {
        U64 ch;
        if (!ps_load(m,at+i,1,&ch)) return 0;
        if (ch!=(unsigned char)expected[i]) return stop(m,PS_ENTRY_DIAGNOSTIC);
        if (!ch) break;
    }
    m->out->steamMessages++;
    return 1;
}

// Recognize only the standard Steam load error. Keep arbitrary dialog text
// out of reports, and stop on anything requiring a decision.
static int loadErrorDialog(Machine *m,U64 at) {
    static const char prefix[]="application load error ";
    char text[PS_MODULE_NAME];
    if (!readName(m,at,1,1,text)) return 0;
    for (unsigned j=0;j<sizeof prefix-1;j++) if (text[j]!=prefix[j]) return 0;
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
// No guest windows exist prior to game window creation. Never forward a
// guest request to the host window station or display guest dialog text.
__attribute__((noinline)) static int guestWindowCall(Machine *m,U64 target,U64 *result) {
    if (target==PSModuleExport(PS_USER32,"MessageBoxA")) {
        if (!m->cpu->regs[CX] && (unsigned)m->cpu->regs[9]==0x10 && loadErrorDialog(m,m->cpu->regs[DX])) {
            *result=1; // IDOK is the only button. Let the EXE report its actual exit.
            return 1;
        }
        return stop(m,PS_ENTRY_WINDOW);
    }
    if (target==PSModuleExport(PS_USER32,"GetForegroundWindow") ||
        target==PSModuleExport(PS_USER32,"GetActiveWindow") ||
        target==PSModuleExport(PS_USER32,"GetShellWindow")) {
        *result=0;
        return 1;
    }
    return stop(m,PS_ENTRY_WINDOW);
}

static int runtimeCall(Machine *m,int id,U64 target,U64 home,U64 *result) {
    if (m->game && id==PS_USER32) return guestWindowCall(m,target,result);
    U64 *r=m->cpu->regs,a=r[CX],b=r[DX],c=r[8];
    *result=0;
    if (id==PS_KERNELBASE) {
        if (target==PSModuleExport(id,"LCMapStringEx")) return convertCall(m,target,home,result);
        if (target==PSModuleExport(id,"InitializeCriticalSectionEx")) {
            if (!critical(m,a,INIT_LOCK)) return 0;
            *result=1;
        } else if (target==PSModuleExport(id,"FlsAlloc")) {
            if (m->out->slots>=15) return stop(m,PS_ENTRY_FIBER);
            *result=++m->out->slots;
        } else {
            unsigned index=(unsigned)a;
            if (!index || index>m->out->slots) return stop(m,PS_ENTRY_FIBER);
            if (target==PSModuleExport(id,"FlsSetValue")) {
                m->cpu->fls[index]=b;
                m->out->sets++;
                *result=1;
            } else if (target==PSModuleExport(id,"FlsGetValue")) {
                *result=m->cpu->fls[index];
                m->out->gets++;
                m->lastError=0;
            } else return stop(m,PS_ENTRY_SERVICE);
        }
        return 1;
    }
    if (id==PS_NTDLL && target==PSModuleExport(id,"NtSetInformationThread")) {
        // This guest has no thread visibility control. Reject the observed
        // request explicitly. Leave debug state, last error and host untouched.
        if (a!=UINT64_MAX-1 || (unsigned)b!=17 || c || (unsigned)r[9])
            return stop(m,PS_ENTRY_THREAD_INFO);
        m->out->threadUnsupported++;
        *result=0xc00000bbu; // STATUS_NOT_SUPPORTED
        return 1;
    }
    if (id==PS_ADVAPI) {
        if (m->peer && target==PSModuleExport(id,"RegQueryValueExW")) return gameQuery(m,home,result);
        if (m->peer && target==PSModuleExport(id,"RegCloseKey")) {
            if (!m->activeKey || a!=m->activeKey) return stop(m,PS_ENTRY_REGISTRY);
            m->activeKey=0;
            ++m->launch->closed;
            return 1;
        }
        if (target==PSModuleExport(id,"RegOpenKeyExW")) return guestSteamKey(m,home,1,result);
        if (target==PSModuleExport(id,"RegOpenKeyExA")) return guestSteamKey(m,home,0,result);
    }
    if (id==PS_SHELL && target==PSModuleExport(id,"ShellExecuteA"))
        return guestRelaunch(m,home,result);
    if (id==PS_CRT && target==PSModuleExport(id,"free")) {
        if (!a) return 1;
        if (a!=HEAP_BASE || !m->heapSize) return stop(m,PS_ENTRY_HEAP);
        m->heapSize=0;
        m->out->crtFrees++;
        return 1;
    }
    if (id!=PS_K32) return stop(m,PS_ENTRY_SERVICE);
    if (m->game && target==PSKernelExport("FreeLibrary")) {
        if (m->launch->library && a==DIRECT_CLIENT_BASE) {
            *result=1;
            return 1;
        }
        int module=ps_module_range(m,a,1);
        if (module<0 || PSModuleBase(module)!=a || !m->refs[module])
            return stop(m,PS_ENTRY_LIBRARY);
        if ((module!=PS_K32 && module!=PS_NTDLL) || m->refs[module]>1) --m->refs[module];
        *result=1;
    } else if (m->game && target==PSKernelExport("DeleteCriticalSection")) {
        if ((a&7) || !ps_writable(m,a,40)) return stop(m,PS_ENTRY_LOCK);
        for (unsigned i=0;i<m->out->locks;i++) if (m->cpu->lockAddress[i]==a) {
            m->cpu->lockAddress[i]=0;
            return 1;
        }
        return stop(m,PS_ENTRY_LOCK);
    } else if (m->game && target==PSKernelExport("InterlockedFlushSList")) {
        if ((a&15) || !ps_writable(m,a,16)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!ps_store(m,a,8,0) || !ps_store(m,a+8,8,0)) return 0;
        *result=0;
    } else if (m->game && target==PSKernelExport("InitializeCriticalSectionAndSpinCount")) {
        if (!critical(m,a,INIT_SPIN)) return 0;
        *result=1;
    } else if (m->game && target==PSKernelExport("SetUnhandledExceptionFilter")) {
        *result=0;
    } else if (m->game && target==PSKernelExport("EncodePointer")) {
        *result=a^0x5a5a5a5a5a5a5a5aULL;
    } else if (m->game && target==PSKernelExport("GetSystemInfo")) {
        static const U64 info[]={9ULL|(4096ULL<<32),65536,0x7ffffffeffffULL,1,1,65536ULL|(6ULL<<32)};
        if (!ps_writable(m,a,sizeof info)) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<6;i++) if (!ps_store(m,a+8*i,8,info[i])) return 0;
    } else if (m->game && target==PSKernelExport("VirtualQuery")) {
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
            if (m->game && rva/4096<sizeof m->game->imgProt && m->game->imgProt[rva/4096])
                prot=m->game->imgProt[rva/4096];
        } else if (range(a,STACK_BASE,PS_ENTRY_STACK,1)) {
            allocBase=STACK_BASE; allocProt=4; state=0x1000; prot=4; type=0x20000;
            regSize=STACK_BASE+PS_ENTRY_STACK-baseAddr;
        } else if (range(a,PROCESS_DATA,sizeof m->game->heap,1)) {
            allocBase=PROCESS_DATA; allocProt=4; state=0x1000; prot=4; type=0x20000;
            regSize=PROCESS_DATA+sizeof m->game->heap-baseAddr;
        } else if (m->out->reserved && range(a,m->area,m->out->reserved,1)) {
            allocBase=m->area; allocProt=4; type=0x20000;
            unsigned p0=(unsigned)(baseAddr-m->area)/4096;
            unsigned pmode=m->cpu->permission[p0];
            state=pmode ? 0x1000 : 0x2000;
            prot=pmode ? pmode : 0;
            unsigned end=p0+1;
            while (end<m->out->reserved/4096 && m->cpu->permission[end]==pmode) ++end;
            regSize=(U64)(end-p0)*4096;
        }
        U64 mbi[6]={baseAddr,allocBase,(U64)allocProt,regSize,
                    (U64)state|((U64)prot<<32),(U64)type};
        for (unsigned i=0;i<6;i++) if (!ps_store(m,b+8*i,8,mbi[i])) return 0;
        *result=48;
    } else if (m->game && target==PSKernelExport("GetOEMCP")) {
        *result=437;
    } else if (m->game && target==PSKernelExport("GetConsoleCP")) {
        *result=437;
    } else if (m->game && target==PSKernelExport("GetFileType")) {
        *result=0; // FILE_TYPE_UNKNOWN
    } else if (m->game && target==PSKernelExport("GetConsoleMode")) {
        *result=0;
    } else if (m->game && target==PSKernelExport("HeapSize")) {
        PSHeapBlock *block=liveBlock(m,c);
        if (a!=PROCESS_HEAP || ((unsigned)b) || !block) return stop(m,PS_ENTRY_HEAP);
        *result=block->size;
    } else if (m->game && target==PSKernelExport("TlsAlloc")) {
        if (m->out->slots>=15) return stop(m,PS_ENTRY_FIBER);
        *result=++m->out->slots;
    } else if (m->game && (target==PSKernelExport("TlsGetValue") || target==PSKernelExport("TlsSetValue") || target==PSKernelExport("TlsFree"))) {
        unsigned index=(unsigned)a;
        if (!index || index>m->out->slots) return stop(m,PS_ENTRY_FIBER);
        if (target==PSKernelExport("TlsGetValue")) {
            m->lastError=0;
            *result=m->cpu->fls[index];
        } else if (target==PSKernelExport("TlsSetValue")) {
            m->cpu->fls[index]=b;
            *result=1;
        } else {
            m->cpu->fls[index]=0;
            *result=1;
        }
    } else if (target==PSKernelExport("VirtualFree")) {
        if (!decommit(m)) return 0;
        *result=1;
    } else if (target==PSKernelExport("LoadLibraryExW")) {
        char name[PS_MODULE_NAME];
        if (m->peer && !b && c==8 && exactWide(m,a,LAUNCHER_DIR "\\steamclient64.dll"))
            return loadPeer(m,result);
        if (!a || b || (unsigned)c!=0x800) return stop(m,PS_ENTRY_LIBRARY);
        if (!readName(m,a,2,1,name)) return 0;
        unsigned module=ps_library_id(name);
        if (module==PS_MODULE_COUNT) return stop(m,PS_ENTRY_LIBRARY);
        m->refs[module]++;
        m->out->extended++;
        *result=PSModuleBase(module);
    } else if (target==PSKernelExport("GetCurrentThreadId")) *result=GUEST_TID;
    else if (target==PSKernelExport("GetCurrentProcessId")) *result=GAME_PID;
    else if (target==PSKernelExport("GetTickCount")) {
        U64 sample=guestClock(m,CLOCK_TICK);
        if (!sample) return stop(m,PS_ENTRY_CLOCK);
        *result=guestTick(sample);
        m->out->ticks++;
    }
    else if (target==PSKernelExport("GetSystemTimeAsFileTime") ||
             target==PSKernelExport("QueryPerformanceCounter")) {
        int wall=target==PSKernelExport("GetSystemTimeAsFileTime");
        U64 sample=guestClock(m,wall ? CLOCK_WALL : CLOCK_COUNTER);
        if (!sample) return stop(m,PS_ENTRY_CLOCK);
        if (!ps_store(m,a,8,sample)) return 0;
        m->out->clocks++;
        *result=!wall;
    } else if (target==PSKernelExport("GetLastError")) {
        if (m->out->relaunchStep) m->out->relaunchError=m->lastError;
        *result=m->lastError;
    }
    else if (target==PSKernelExport("SetLastError")) m->lastError=(unsigned)a;
    else if (target==PSKernelExport("GetProcessHeap")) *result=PROCESS_HEAP;
    else if (target==PSKernelExport("HeapAlloc")) {
        if (a!=PROCESS_HEAP || ((unsigned)b&~8u)) return stop(m,PS_ENTRY_HEAP);
        return newBlock(m,c,result);
    } else if (target==PSKernelExport("EnterCriticalSection")) return critical(m,a,ENTER_LOCK);
    else if (target==PSKernelExport("LeaveCriticalSection")) return critical(m,a,LEAVE_LOCK);
    else if (target==PSKernelExport("GetStartupInfoW")) {
        // GUI guest, no inherited handles or parent-supplied startup options.
        uint8_t *info=ps_writable(m,a,104);
        if (!info) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<104;i++) info[i]=0;
        info[0]=104;
    } else if (target==PSKernelExport("GetStdHandle")) {
        if ((unsigned)a<0xfffffff4u || (unsigned)a>0xfffffff6u) return stop(m,PS_ENTRY_ARGUMENT);
        m->out->standard++;
    } else if (target==PSKernelExport("GetCommandLineA")) {
        m->out->commandA++;
        *result=CMD_A;
    } else if (target==PSKernelExport("GetCommandLineW")) {
        m->out->commandW++;
        *result=CMD_W;
    } else if (target==PSKernelExport("GetModuleFileNameW")) {
        static const char client[]=LAUNCHER_DIR "\\steamclient64.dll";
        if (a && (!m->game || !m->launch->library || a!=DIRECT_CLIENT_BASE))
            return stop(m,PS_ENTRY_ARGUMENT);
        const char *name=a ? client : program;
        unsigned length=a ? sizeof client : sizeof program;
        if ((unsigned)c<length) return stop(m,PS_ENTRY_ARGUMENT);
        uint8_t *path=ps_writable(m,b,2*length);
        if (!path) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<length;i++) {
            path[2*i]=(uint8_t)name[i];
            path[2*i+1]=0;
        }
        m->out->fileNames++;
        *result=length-1;
    } else if (target==PSKernelExport("GetACP")) *result=1252;
    else if (target==PSKernelExport("AreFileApisANSI")) *result=1;
    else if (target==PSKernelExport("IsValidCodePage")) {
        if ((unsigned)a!=1252) return stop(m,PS_ENTRY_LOCALE);
        *result=1;
    } else if (target==PSKernelExport("GetCPInfo")) {
        if ((unsigned)a!=1252 && (unsigned)a!=0) return stop(m,PS_ENTRY_LOCALE);
        uint8_t *info=ps_writable(m,b,20);
        if (!info) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<20;i++) info[i]=0;
        info[0]=1;
        info[4]='?';
        m->out->cpInfo++;
        *result=1;
    } else if (target==PSKernelExport("GetStringTypeW")) {
        if ((unsigned)a!=1 || (unsigned)c>512) return stop(m,PS_ENTRY_LOCALE);
        return transform(m,CLASSIFY,b,(unsigned)c,r[9],(unsigned)c,result);
    } else if (target==PSKernelExport("MultiByteToWideChar") ||
               target==PSKernelExport("WideCharToMultiByte")) return convertCall(m,target,home,result);
    else if (target==PSKernelExport("InitializeSListHead")) {
        if ((a&15) || !ps_writable(m,a,16)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!ps_store(m,a,8,0) || !ps_store(m,a+8,8,0)) return 0;
        m->out->lists++;
    } else if (target==PSKernelExport("GetEnvironmentStringsW")) {
        *result=guestEnvironment(m);
        if (!*result) return stop(m,PS_ENTRY_ENV_BLOCK);
    } else if (target==PSKernelExport("FreeEnvironmentStringsW")) {
        if (!freeEnvironment(m,a)) return 0;
        *result=1;
    } else if (target==PSKernelExport("HeapFree")) {
        if (a!=PROCESS_HEAP || (unsigned)b) return stop(m,PS_ENTRY_HEAP);
        PSHeapBlock *block=liveBlock(m,c);
        if (!block) return stop(m,PS_ENTRY_HEAP);
        retireBlock(m,block);
        *result=1;
    } else if (target==PSKernelExport("InitializeCriticalSection")) return critical(m,a,INIT_DEFAULT);
    else if (target==PSKernelExport("IsDebuggerPresent")) *result=0;
    else if (target==PSKernelExport("OpenProcess")) {
        if ((unsigned)a==0x400 && !(unsigned)b && (unsigned)c==GUEST_PID &&
            m->launch->pid && !m->steamProcess) {
            *result=m->steamProcess=0x79110100+8*m->launch->opened++;
            return 1;
        }
        if ((unsigned)a!=0x400 || (unsigned)b || (unsigned)c) return stop(m,PS_ENTRY_ARGUMENT);
        m->lastError=87; // ERROR_INVALID_PARAMETER for PID zero
        m->out->idleRejected++;
    } else if (target==PSKernelExport("GetExitCodeProcess") && a && a==m->steamProcess) {
        if (!ps_store(m,b,4,259)) return 0;
        ++m->launch->alive;
        *result=1;
    } else if (target==PSKernelExport("CloseHandle") && a && a==m->steamProcess) {
        m->steamProcess=0;
        ++m->launch->released;
        *result=1;
    } else if (m->launch->library && target==PSKernelExport("CreateFileW")) {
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
    } else if (m->clientFile && a==m->clientFile && target==PSKernelExport("CloseHandle")) {
        m->clientFile=0;
        ++m->launch->filesClosed;
        *result=1;
    } else if (m->clientFile && a==m->clientFile && target==PSKernelExport("GetFileSize")) {
        if (b && !ps_store(m,b,4,0)) return 0;
        *result=m->game->clientLength;
    } else if (m->clientFile && a==m->clientFile && target==PSKernelExport("ReadFile")) {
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
    } else if (m->launch->exports && target==PSKernelExport("GetModuleHandleExA")) {
        if ((unsigned)a!=6 || !range(b,DIRECT_CLIENT_BASE,0x10000,1)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!ps_store(m,c,8,DIRECT_CLIENT_BASE)) return 0;
        *result=1;
    } else if (target==PSKernelExport("OutputDebugStringA")) return steamDiagnostic(m,a);
    else if (target==PSKernelExport("GetCurrentDirectoryW"))
        return guestDirectory(m,(unsigned)a,b,result);
    else if (target==PSKernelExport("GetFileAttributesExW")) {
        // GetFileExInfoStandard uses a 36-byte WIN32_FILE_ATTRIBUTE_DATA.
        // All three directories exist in the guest. The manifest does not.
        // Check the search order without touching a host path or output byte.
        char path[PS_MODULE_NAME];
        if ((unsigned)b || !ps_writable(m,c,36)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!readName(m,a,2,0,path)) return 0;
        unsigned i=m->out->manifestRequests;
        if (i>=sizeof manifests/sizeof *manifests || !same(path,manifests[i]))
            return stop(m,PS_ENTRY_ARGUMENT);
        m->out->manifestRequests++;
        m->lastError=2; // ERROR_FILE_NOT_FOUND, return FALSE
    } else if (target==PSKernelExport("TerminateProcess")) {
        if (a!=UINT64_MAX) return stop(m,PS_ENTRY_ARGUMENT);
        m->out->exitCode=(unsigned)b;
        return stop(m,PS_ENTRY_TERMINATE);
    } else if (target==PSKernelExport("GetCurrentThread")) {
        *result=UINT64_MAX-1; // Guest pseudo handle, never passed to the OS.
        m->out->threadHandles++;
    }
    else return stop(m,PS_ENTRY_SERVICE);
    return 1;
}

int ps_module_call(Machine *m,U64 target,U64 next,int tail) {
    int id=ps_module_range(m,target,1);
    int factory=m->game && m->launch->exports && target==DIRECT_FACTORY;
    int pipe=m->peer && m->peer->method && target==m->peer->method;
    int client=m->peer && m->launch->pipeHandle && range(target,DIRECT_CLIENT_BASE,0x10000,1);
    if (id<0 && !factory && !pipe && !client) return stop(m,PS_ENTRY_IMPORT);
    U64 *regs=m->cpu->regs,sp=regs[SP],arg=regs[CX],value;
    U64 home=sp+(tail ? 8 : 0);
    if ((home&15) || !range(home,STACK_BASE,PS_ENTRY_STACK,32) ||
        !range(home-8,STACK_BASE,PS_ENTRY_STACK,8)) return stop(m,PS_ENTRY_ABI);
    char name[PS_MODULE_NAME];
    if (pipe) {
        if (!gamePipe(m,&value)) return 0;
    } else if (client) {
        if (!gameClientMethod(m,target,home,&value)) return 0;
    } else if (factory) {
        if (!gameFactory(m,&value)) return 0;
    } else if (target==m->lookup && !arg && m->launch->factory) {
        if (!readName(m,regs[DX],1,0,name) || !same(name,"Steam_ReleaseThreadLocalMemory"))
            return stop(m,PS_ENTRY_ARGUMENT);
        m->lastError=127;
        value=0;
    } else if (target==m->lookup && m->launch->library && arg==DIRECT_CLIENT_BASE) {
        if (regs[DX]<=65535 || !readName(m,regs[DX],1,0,name) || !same(name,"CreateInterface"))
            return stop(m,PS_ENTRY_EXPORT);
        value=DIRECT_FACTORY;
        ++m->launch->exports;
        ++m->out->lookups;
    } else if (target==m->lookup) {
        int module=ps_module_range(m,arg,1);
        if (module<0 || PSModuleBase(module)!=arg || regs[DX]<=65535)
            return stop(m,PS_ENTRY_ARGUMENT);
        if (!readName(m,regs[DX],1,0,name)) return 0;
        value=PSModuleExport(module,name);
        if (!value && same(name,"FlsFree")) {
            m->lastError=127;
            value=0;
        } else if (!value) {
            return stop(m,PS_ENTRY_EXPORT);
        }
        m->out->lookups++;
        if (module==PS_CRT) m->out->crtLookups++;
        if (value==m->ansi && m->out->moduleCalls) m->out->foundAnsi=1;
    } else if (target==m->wide || target==m->ansi || target==m->library) {
        value=m->base;
        if (arg) {
            if (!readName(m,arg,target==m->wide ? 2 : 1,1,name)) return 0;
            unsigned module=ps_library_id(name);
            if (m->launch->library && target!=m->library && same(name,"steamclient64.dll")) {
                value=DIRECT_CLIENT_BASE;
            } else if (target==m->ansi && same(name,"steamclient64.dll")) {
                if (!m->out->steamModuleMiss) m->out->steamModuleStep=m->out->steps;
                m->out->steamModuleMiss++;
                m->lastError=126;
                value=0;
            } else {
                if (module==PS_MODULE_COUNT) {
                    return stop(m,target==m->library ? PS_ENTRY_LIBRARY : PS_ENTRY_ARGUMENT);
                }
                if (target==m->library) {
                    m->refs[module]++;
                    m->out->loads++;
                } else if (!m->refs[module]) return stop(m,PS_ENTRY_LIBRARY);
                value=PSModuleBase(module);
            }
            if (!m->out->moduleCalls && target==m->wide && module==PS_K32) m->out->firstStep=m->out->steps;
        } else if (target==m->library) return stop(m,PS_ENTRY_ARGUMENT);
        if (target!=m->library) m->out->moduleCalls++;
    } else if (target==m->callocAddress) {
        if (m->out->heapBytes || !arg || !regs[DX] || regs[DX]>PS_ENTRY_DATA/arg)
            return stop(m,PS_ENTRY_HEAP);
        m->out->heapBytes=m->heapSize=(unsigned)(arg*regs[DX]);
        value=HEAP_BASE;
    } else if (target==m->alloc) {
        if (!allocate(m,&value)) return 0;
    } else if (target==m->probe) {
        value=regs[DX]>UINT32_MAX || !ps_readable(m,arg,(unsigned)regs[DX]);
        m->out->probes++;
    } else if (target==m->protect) {
        if (!protectPages(m)) return 0;
        value=1;
    } else if (!runtimeCall(m,id,target,home,&value)) {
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
    if (!p || !p->direct || p->started || !m->game || !m->launch->path || !m->launch->alive ||
        m->activeKey || m->steamProcess) return stop(m,PS_ENTRY_LIBRARY);
    p->started=1;
    m->launch->attached=3;
    ++m->launch->library;
    *result=DIRECT_CLIENT_BASE;
    return 1;
}

static int gameFactory(Machine *m,U64 *result) {
    char name[PS_MODULE_NAME]={0};
    if (!m->peer || !m->peer->direct || m->cpu->regs[DX] || !readName(m,m->cpu->regs[CX],1,0,name))
        return stop(m,PS_ENTRY_FACTORY);
    if (!same(name,"SteamClient014") && !same(name,"SteamClient017")) return stop(m,PS_ENTRY_FACTORY);
    *result=DIRECT_OBJ_BASE+(U64)GAME_CLIENT*16;
    if (same(name,"SteamClient014")) {
        m->peer->objects[GAME_CLIENT]=m->peer->client=*result;
        m->peer->method=DIRECT_THUNK_BASE+(U64)GAME_CLIENT*128;
    }
    ++m->launch->factory;
    return 1;
}

static int gamePipe(Machine *m,U64 *result) {
    PeerRuntime *p=m->peer;
    if (!p || !p->direct || m->cpu->regs[CX]!=p->client || m->launch->pipeCalls) return stop(m,PS_ENTRY_ABI);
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
    if (!p || !p->direct || !object || kind==GAME_INTERFACES || !x->pipeHandle || x->pipeReleased)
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
        x->localUser=1;
        *result=1;
    } else if (kind==GAME_CLIENT && slot==4) {
        if ((unsigned)r[DX]!=x->pipeHandle || !x->localUser || x->userReleased ||
            (unsigned)r[8]!=x->localUser) return stop(m,PS_ENTRY_ARGUMENT);
        x->userReleased=1;
        p->objects[GAME_USER]=p->objects[GAME_APPS]=p->objects[GAME_TICKET]=0;
        *result=0;
    } else if (kind==GAME_CLIENT && (slot==5 || slot==12 || slot==15)) {
        char name[PS_MODULE_NAME]={0};
        if (!x->localUser || x->userReleased || (unsigned)r[DX]!=x->localUser ||
            (unsigned)r[8]!=x->pipeHandle || !readName(m,r[9],1,0,name)) return stop(m,PS_ENTRY_ARGUMENT);
        unsigned requested=0,version=0;
        if (slot==5) {
            requested=GAME_USER;
            version=same(name,"SteamUser016") ? 16 : same(name,"SteamUser017") ? 17 : same(name,"SteamUser018") ? 18 : 0;
            x->userInterface=version;
        } else if (slot==12) {
            requested=GAME_TICKET;
            version=same(name,"STEAMAPPTICKET_INTERFACE_VERSION001") ? 1 : 0;
            x->ticketInterface=version;
        } else {
            requested=GAME_APPS;
            version=same(name,"STEAMAPPS_INTERFACE_VERSION005") ? 5 :
                    same(name,"STEAMAPPS_INTERFACE_VERSION006") ? 6 :
                    same(name,"STEAMAPPS_INTERFACE_VERSION007") ? 7 : 0;
            x->appsInterface=version;
        }
        if (!version) return stop(m,PS_ENTRY_GAME_CLIENT);
        *result=DIRECT_OBJ_BASE+(U64)requested*16;
        p->objects[requested]=*result;
        ++x->interfaces;
    } else if (kind==GAME_CLIENT && slot==9) {
        char name[PS_MODULE_NAME]={0};
        if ((unsigned)r[DX]!=x->pipeHandle || !readName(m,r[8],1,0,name) || !same(name,"SteamUtils007"))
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
        *result=x->localUser;
    } else if (kind==GAME_USER && slot==1) {
        if (x->userReleased) return stop(m,PS_ENTRY_ARGUMENT);
        ++x->loginQueries;
        *result=x->loggedOn=1;
    } else if (kind==GAME_USER && slot==2) {
        if (x->userReleased) return stop(m,PS_ENTRY_ARGUMENT);
        if (!ps_store(m,r[DX],8,s->steamId)) return 0;
        ++x->identityQueries;
        *result=r[DX];
    } else if (kind==GAME_APPS && (slot==0 || slot==6)) {
        if (x->userReleased || (slot==6 && (unsigned)r[DX]!=PS_SCHOLAR_APP_ID)) return stop(m,PS_ENTRY_ARGUMENT);
        ++x->licenseQueries;
        *result=x->subscribed=1;
    } else if (kind==GAME_TICKET && slot==0) {
        unsigned n=(unsigned)r[9];
        if (x->userReleased || !x->localUser || (unsigned)r[DX]!=PS_SCHOLAR_APP_ID ||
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
        for (unsigned j=0;j<4;j++)
            for (unsigned b=0;b<4;b++) outputs[j][b]=(uint8_t)(vals[j]>>(8*b));
        *result=len;
        x->ticketReturned=1;
    } else {
        return stop(m,PS_ENTRY_GAME_CLIENT);
    }
    ++x->methodReturns;
    return 1;
}

static int gameStart(PSLaunchImage *game, PSLaunchResult *launch, PeerRuntime *peer) {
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
        .wide=PSKernelExport("GetModuleHandleW"),.ansi=PSKernelExport("GetModuleHandleA"),
        .lookup=PSKernelExport("GetProcAddress"),.library=PSKernelExport("LoadLibraryA"),
        .alloc=PSKernelExport("VirtualAlloc"),.probe=PSKernelExport("IsBadReadPtr"),
        .protect=PSKernelExport("VirtualProtect"),.callocAddress=PSModuleExport(PS_CRT,"calloc")};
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
    if (!m.wide || !m.ansi || !m.lookup || !m.library || !m.alloc || !m.probe || !m.protect ||
        !m.callocAddress || !result->moduleSlot || !result->procSlot)
        return stop(&m,PS_ENTRY_LAYOUT);
    ps_guest_command(state);
    launch->started=1;
    state->ip=base+p->entry;
    state->flags=0x202;
    state->regs[SP]=INITIAL_SP;
    const unsigned budget=4000000000u;
    unsigned nextReport=0x400000u;
    while (out->steps<budget) {
        if (out->steps>=nextReport) {
            nextReport=out->steps+0x400000u;
            if (game->progress && !game->progress(game->observer,out->steps))
                return stop(&m,PS_ENTRY_CANCELLED);
        }
        int page=range(state->ip,m.area,out->reserved,1);
        if (page) {
            unsigned chunk=nextReport>out->steps ? nextReport-out->steps : 1u;
            if (budget-out->steps<chunk) chunk=budget-out->steps;
            int ran=ps_x64_fast_run(&m,chunk);
            if (ran<0) {
                if (range(state->ip,base,p->imageBytes,1)) launch->address=(unsigned)(state->ip-base);
                else if (range(state->ip,m.area,out->reserved,1)) launch->address=(unsigned)(state->ip-m.area);
                return 0;
            }
            if (ran>0 && out->steps>=budget) break;
            if (ran>0 && out->steps>=nextReport) continue;
            page=range(state->ip,m.area,out->reserved,1);
        }
#ifdef PS_AOT
        // Transfer only at the actual CRT boundary, after the game's own launch checks.
        if (game->compiledEntry && state->ip==base+game->compiledEntry &&
            launch->ticketReturned && launch->userReleased && launch->pipeReleased && !launch->loadGroup) {
            launch->address=game->compiledEntry;
            game->reachedEntry=1;
            return 1;
        }
#endif
        if (!ps_x64_step(&m)) {
            if (range(state->ip,base,p->imageBytes,1)) launch->address=(unsigned)(state->ip-base);
            else if (range(state->ip,m.area,out->reserved,1)) launch->address=(unsigned)(state->ip-m.area);
            return 0;
        }
        out->pageSteps+=page;
        out->steps++;
        U64 sp=state->regs[SP];
        if (!range(sp,STACK_BASE,PS_ENTRY_STACK,1)) return stop(&m,PS_ENTRY_WRITE);
        if (sp<INITIAL_SP && INITIAL_SP-sp>out->stackUsed) out->stackUsed=(unsigned)(INITIAL_SP-sp);
    }
    return stop(&m,PS_ENTRY_LIMIT);
}

static void writeWideReg(uint8_t dst[96],const char *text) {
    unsigned i=0;
    for (;text[i] && i<47;i++) {
        dst[2*i]=(uint8_t)text[i];
        dst[2*i+1]=0;
    }
    dst[2*i]=dst[2*i+1]=0;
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
    uint32_t pid=GUEST_PID,user=(uint32_t)steam->steamId;
    __builtin_memcpy(peer.activeValues[3],&pid,4);
    __builtin_memcpy(peer.activeValues[4],&user,4);
    result->ready=1;
    gameStart(game,result,&peer);
    result->instructions=result->entry.steps;
    PSClearPrivate(&peer,sizeof peer);
    return result->started;
}
