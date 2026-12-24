// Small x86-64 interpreter for the initial PE entry path.
// Guest code is fetched as data. Stores are limited to the guest stack,
// heap and committed data. No JIT, host API dispatch or writable code.
#include "entry.h"
#include "winmodule.h"
#ifdef PS_WINDOWS_STEAM
#include "WindowsSteam.h"
#include <stdio.h>
#endif

typedef uint64_t U64;
enum { AX=0, CX=1, DX=2, SP=4, CF=1, PF=4, AF=16, ZF=64, SF=128, OF=2048 };
#define STACK_BASE (0x70010000ULL-PS_ENTRY_STACK)
#define TEB_BASE 0x71000000ULL
#define PEB_BASE 0x71010000ULL
#define HEAP_BASE 0x72000000ULL
#define IMPORT_BASE 0x600000000000ULL
#define INITIAL_SP (STACK_BASE+PS_ENTRY_STACK-136)

typedef struct { uint8_t *data; U64 before,at; unsigned size; } SavedWrite;

// Six DLL writes per layout. Keep the originals outside guest memory.
// Unwind in reverse order even for repeated stores to the same address.
typedef struct {
    const PSFmodTargets *targets;
    SavedWrite undo[6];
    unsigned writes, crossed, boundary;
} FmodTrace;

enum { GAME_CLIENT, GAME_UTILS, GAME_USER, GAME_APPS, GAME_TICKET, GAME_INTERFACES };
#define DIRECT_CLIENT_BASE 0x7d0f0000ULL
#define DIRECT_FACTORY     (DIRECT_CLIENT_BASE+0x1000ULL)
#define DIRECT_OBJ_BASE    (DIRECT_CLIENT_BASE+0x2000ULL)
#define DIRECT_VTBL_BASE   (DIRECT_CLIENT_BASE+0x3000ULL)
#define DIRECT_THUNK_BASE  (DIRECT_CLIENT_BASE+0x4000ULL)
typedef struct PeerRuntime {
    const PSNativeSteamSession *direct;
    U64 clockEpoch;
    U64 client, method, objects[GAME_INTERFACES];
    uint8_t activeValues[5][96];
    unsigned started;
} PeerRuntime;

typedef struct {
    const PSImagePlan *plan;
    const uint8_t *image;
    PSGuestState *cpu;
    PSEntryReport *out;
    U64 base, wide, ansi, lookup, library, alloc, probe, protect, callocAddress;
    U64 area;
    unsigned heapNext, lastError, mxcsr, x87;
    unsigned refs[PS_MODULE_COUNT], heapSize;
    const PSImageResult *imports;
    const PSImageMemory *pair;
    FmodTrace *fmod;
    const PSPresenceSlots *presence;
    PSLaunchImage *game;
    PeerRuntime *peer;
    PSLaunchResult *launch;
    U64 activeKey, steamProcess, clientFile;
    unsigned filePosition;
    unsigned fastGen;
} Machine;

static int loadPeer(Machine *,U64 *);
static int gameFactory(Machine *,U64 *);
static int gamePipe(Machine *,U64 *);
static int gameClientMethod(Machine *,U64,U64,U64 *);
static int exactWide(Machine *,U64,const char *);
static unsigned libraryId(const char *);

static unsigned stackBytes(const Machine *m) { (void)m; return PS_ENTRY_STACK; }
static U64 stackBase(const Machine *m) { (void)m; return STACK_BASE; }

typedef struct {
    const uint8_t *code;
    unsigned length, pos, rex;
} Decoder;

typedef struct {
    int reg;
    unsigned relative;
    U64 address;
} Operand;

static U64 mask(unsigned n) {
    return UINT64_MAX >> (64-8*n);
}

static U64 extend(U64 x,unsigned n) {
    U64 sign=1ULL<<(8*n-1);
    return (x^sign)-sign;
}

static inline U64 little(const uint8_t *p,unsigned n) {
    if (n==4) { uint32_t v; __builtin_memcpy(&v,p,4); return v; }
    if (n==8) { uint64_t v; __builtin_memcpy(&v,p,8); return v; }
    if (n==1) return p[0];
    if (n==2) { uint16_t v; __builtin_memcpy(&v,p,2); return v; }
    U64 v=0;
    for (unsigned i=0;i<n;++i) v|=(U64)p[i]<<(8*i);
    return v;
}

static int range(U64 at,U64 base,unsigned size,unsigned n) {
    return at>=base && n<=size && at-base<=size-n;
}

static int stop(Machine *m,unsigned why) {
    m->out->stop=why;
    return 0;
}

#if defined(PS_CLIENT_LIVE) || defined(PS_CLIENT_SESSION_TEST)
#include <stdio.h>
// Report the failing runtime check without logging arguments or guest bytes.
const char *PSLastFile;
unsigned PSLastLine;
#define stop(machine,why) (PSLastFile=__FILE_NAME__,PSLastLine=__LINE__,stop((machine),(why)))
#endif

// Permissions are guest metadata only. The underlying allocation is always
// ordinary data. A whole operand must be accessible before a write begins.
enum { NO_ACCESS=1, READ_ONLY=2, READ_WRITE=4, EXEC_READ=32 };
enum { GUEST_PID=4, GAME_PID=8, GUEST_TID=1 };
static U64 processHeap(const Machine *m) {
    return m->game ? 0x60000000ULL : 0x73000000ULL;
}

static U64 processData(const Machine *m) {
    return processHeap(m)+4096;
}
#define CMD_A 0x73010000ULL
#define CMD_W 0x73011000ULL
#define ENV_BASE 0x73020000ULL

static int pagesAllow(Machine *m,U64 at,unsigned n,unsigned access) {
    if (!n || !range(at,m->area,m->out->reserved,n)) return 0;
    unsigned offset=(unsigned)(at-m->area);
    for (unsigned i=offset/4096;i<=(offset+n-1)/4096;i++) {
        unsigned mode=m->cpu->permission[i];
        if (!mode || (access && !(mode&access))) return 0;
    }
    return 1;
}

static PSHeapBlock *processBlocks(Machine *m) {
    return m->game ? m->game->blocks : m->cpu->blocks;
}

static unsigned processCapacity(Machine *m) {
    return m->game ? sizeof m->game->heap : sizeof m->cpu->processHeap;
}

static unsigned blockIndex(Machine *m,U64 at) {
    unsigned lo=0,hi=m->out->blocks;
    PSHeapBlock *blocks=processBlocks(m);
    while (lo<hi) {
        unsigned i=lo+(hi-lo)/2;
        if (processData(m)+blocks[i].offset<=at) lo=i+1;
        else hi=i;
    }
    return lo ? lo-1 : m->out->blocks;
}

static uint8_t *guestData(Machine *m,U64 at,unsigned n,int writing) {
    if (range(at,STACK_BASE,PS_ENTRY_STACK,n)) return m->cpu->stack+(at-STACK_BASE);
    if (!m->pair && range(at,processData(m),processCapacity(m),n)) {
        uint8_t *heap=m->game ? m->game->heap : m->cpu->processHeap;
        unsigned i=blockIndex(m,at);
        if (i<m->out->blocks) {
            PSHeapBlock *b=processBlocks(m)+i;
            if (b->size && range(at,processData(m)+b->offset,b->size,n))
                return heap+(at-processData(m));
        }
        return 0;
    }
    if (m->pair) {
        for (unsigned i=0;i<2u;i++) {
            const PSImageMemory *view=m->pair+i;
            if (!range(at,view->base,view->capacity,n)) continue;
            const PSImagePlan *p=view->plan;
            U64 slot=view->base+p->iat;
            if (writing && p->iatBytes && at<slot+p->iatBytes && at+n>slot) return 0;
            return PSImageAccess(view,at,n,writing ? PS_IMAGE_WRITE : PS_IMAGE_READ);
        }
        return 0;
    }
    if (range(at,HEAP_BASE,m->heapSize,n)) return m->cpu->heap+(at-HEAP_BASE);
    if (!writing && range(at,ENV_BASE,4*4096,n)) {
        unsigned i=(unsigned)(at-ENV_BASE)/4096;
        if (range(at,ENV_BASE+i*4096,m->cpu->envLength[i],n))
            return m->cpu->environment[i]+(at&4095);
        return 0;
    }
    if (range(at,CMD_A,sizeof m->cpu->command,n)) return m->cpu->command+(at-CMD_A);
    if (range(at,CMD_W,sizeof m->cpu->wideCommand,n)) return m->cpu->wideCommand+(at-CMD_W);
    if (pagesAllow(m,at,n,writing ? READ_WRITE : READ_ONLY|READ_WRITE|EXEC_READ))
        return m->cpu->pages+(at-m->area);
    if (writing && m->game && !m->pair && range(at,m->base,m->plan->imageBytes,n)) {
        unsigned rva=(unsigned)(at-m->base);
        for (unsigned pg=rva/4096;pg<=(rva+n-1)/4096;pg++) {
            unsigned pm=m->game->imgProt[pg];
            if (pm!=4 && pm!=8 && pm!=0x40 && pm!=0x80) return 0;
        }
        return m->game->bytes+rva;
    }
    return 0;
}

static uint8_t *writable(Machine *m,U64 at,unsigned n) {
    return guestData(m,at,n,1);
}

static int moduleRange(Machine *m,U64 at,unsigned n) {
    if (at<PS_KERNEL_BASE || at>=PSModuleBase(PS_MODULE_COUNT)) return -1;
    unsigned i=(unsigned)((at-PS_KERNEL_BASE)/PS_MODULE_STRIDE);
    return m->refs[i] && range(at,PSModuleBase(i),PS_KERNEL_BYTES,n) ? (int)i : -1;
}

static int readable(Machine *m,U64 at,unsigned n) {
    if (!n || guestData(m,at,n,0) || moduleRange(m,at,n)>=0) return 1;
    if (m->peer && m->peer->direct &&
        (range(at,DIRECT_CLIENT_BASE,4096,n) ||
         range(at,DIRECT_OBJ_BASE,GAME_INTERFACES*16,n) ||
         range(at,DIRECT_VTBL_BASE,GAME_INTERFACES*256,n))) return 1;
    if (m->pair) return 0;
    if (!range(at,m->base,m->plan->imageBytes,n)) return 0;
    unsigned rva=(unsigned)(at-m->base);
    if (range(rva,0,m->plan->headers,n)) return 1;
    for (unsigned i=0;i<m->plan->count;i++) {
        const PSImageRegion *s=m->plan->region+i;
        if ((s->flags&0x40000000u) && range(rva,s->address,s->size,n)) return 1;
    }
    return 0;
}

static U64 resolveGameIAT(Machine *m,unsigned rva) {
    const PSImagePlan *p=m->plan;
    const uint8_t *img=m->image;
    for (unsigned d=0;d<p->descriptors;d++) {
        unsigned off=p->imports+d*20;
        unsigned oft=(unsigned)little(img+off,4);
        unsigned nameRva=(unsigned)little(img+off+12,4);
        unsigned ft=(unsigned)little(img+off+16,4);
        if (!ft || rva<ft || ((rva-ft)&7)) continue;
        unsigned idx=(rva-ft)/8;
        unsigned tbl=(oft ? oft : ft)+idx*8;
        if (tbl+8>p->imageBytes) continue;
        // Verify no null terminator before idx
        int valid=1;
        for (unsigned k=0;k<=idx;k++) {
            if (ft+k*8+8>p->imageBytes || !little(img+ft+k*8,8)) { valid=0; break; }
        }
        if (!valid) continue;
        U64 thunk=little(img+tbl,8);
        if (thunk>>63) return IMPORT_BASE+rva;
        unsigned fnRva=(unsigned)thunk+2;
        if (nameRva>=p->imageBytes || fnRva>=p->imageBytes) return IMPORT_BASE+rva;
        char dll[PS_MODULE_NAME]={0};
        for (unsigned i=0;i+1<PS_MODULE_NAME && nameRva+i<p->imageBytes;i++) {
            uint8_t ch=img[nameRva+i];
            if (!ch) break;
            dll[i]=(char)(ch>='A' && ch<='Z' ? ch+32 : ch);
        }
        unsigned mod=libraryId(dll);
        if (mod<PS_MODULE_COUNT) {
            U64 addr=PSModuleExport(mod,(const char *)(img+fnRva));
            if (addr) {
                if (!m->refs[mod]) m->refs[mod]=1;
                return addr;
            }
        }
        return IMPORT_BASE+rva;
    }
    return IMPORT_BASE+rva;
}

static int load(Machine *m,U64 at,unsigned n,U64 *value) {
    if (m->peer && m->peer->direct) {
        if (m->game && m->game->clientLength>=4096 && range(at,DIRECT_CLIENT_BASE,4096,n)) {
            *value=little(m->game->clientFile+(at-DIRECT_CLIENT_BASE),n);
            return 1;
        }
        if (n==8 && !(at&7)) {
            if (range(at,DIRECT_OBJ_BASE,GAME_INTERFACES*16,8) && !((at-DIRECT_OBJ_BASE)&15)) {
                unsigned kind=(unsigned)((at-DIRECT_OBJ_BASE)/16);
                *value=DIRECT_VTBL_BASE+(U64)kind*256;
                return 1;
            }
            if (range(at,DIRECT_VTBL_BASE,GAME_INTERFACES*256,8)) {
                unsigned off=(unsigned)(at-DIRECT_VTBL_BASE);
                unsigned kind=off/256,slot=(off%256)/8;
                if (slot<16) {
                    *value=DIRECT_THUNK_BASE+(U64)kind*128+(U64)slot*8;
                    return 1;
                }
            }
        }
    }
    uint8_t *data=guestData(m,at,n,0);
    if (data) {
        *value=little(data,n);
        return 1;
    }
    if (m->pair) return stop(m,PS_ENTRY_READ);
    if (range(at,TEB_BASE,4096,n)) {
        if (n!=8) return stop(m,PS_ENTRY_CONTEXT);
        switch (at-TEB_BASE) {
        case 8: *value=STACK_BASE+PS_ENTRY_STACK; break;
        case 16: *value=STACK_BASE; break;
        case 48: *value=TEB_BASE; break;
        case 96: *value=PEB_BASE; break;
        default: return stop(m,PS_ENTRY_CONTEXT);
        }
        m->out->threadReads++;
        return 1;
    }
    if (range(at,PEB_BASE,4096,n)) {
        if (at==PEB_BASE+2 && n==1) *value=m->cpu->debuggerAttached;
        else if (at==PEB_BASE+16 && n==8) *value=m->base;
        else return stop(m,PS_ENTRY_CONTEXT);
        m->out->processReads++;
        return 1;
    }
    int id=moduleRange(m,at,n);
    if (id>=0) {
        *value=little(PSKernelImage+id*PS_KERNEL_BYTES+(at-PSModuleBase(id)),n);
        return 1;
    }
    const PSImagePlan *p=m->plan;
    if (range(at,m->base,p->imageBytes,n)) {
        unsigned rva=(unsigned)(at-m->base);
        // Resolve supported slots to exports in the read-only guest module.
        // Everything else retains a distinct non-callable identity.
        if (rva<p->iat+p->iatBytes && rva+n>p->iat) {
            if (m->game && n<8) {
                *value=little(m->image+rva,n);
                return 1;
            }
            if (n!=8 || !range(rva,p->iat,p->iatBytes,n) || ((rva-p->iat)&7))
                return stop(m,PS_ENTRY_READ);
            if (m->presence) {
                if (rva==m->presence->key) *value=PSModuleExport(PS_ADVAPI,"RegOpenKeyExA");
                else if (rva==m->presence->process) *value=PSKernelExport("OpenProcess");
                else return stop(m,PS_ENTRY_IMPORT);
            } else if (rva==m->imports->moduleSlot) *value=m->wide;
            else if (rva==m->imports->ansiSlot) *value=m->ansi;
            else if (rva==m->imports->procSlot) *value=m->lookup;
            else if (rva==m->imports->librarySlot) *value=m->library;
            else if (m->game && little(m->image+rva,8)) *value=resolveGameIAT(m,rva);
            else *value=little(m->image+rva,8) ? IMPORT_BASE+rva : 0;
            return 1;
        }
        if (range(rva,0,p->headers,n)) {
            *value=little(m->image+rva,n);
            return 1;
        }
        for (unsigned j=0;j<p->count;j++) {
            const PSImageRegion *s=p->region+j;
            if ((s->flags&0x40000000u) && range(rva,s->address,s->size,n)) {
                *value=little(m->image+rva,n);
                return 1;
            }
        }
    }
    return stop(m,PS_ENTRY_READ);
}

static int store(Machine *m,U64 at,unsigned n,U64 value) {
    uint8_t *p=writable(m,at,n);
    if (!p) return stop(m,PS_ENTRY_WRITE);
    if (m->fmod && !range(at,STACK_BASE,PS_ENTRY_STACK,n)) {
        SavedWrite *log=m->fmod->undo;
        unsigned *used=&m->fmod->writes;
        unsigned bytes=sizeof m->fmod->undo;
        if (n>8 || *used>=bytes/sizeof *log) return stop(m,PS_ENTRY_WRITE);
        log[(*used)++]=(SavedWrite){p,little(p,n),at,n};
    }
    if (n==4) { uint32_t v=(uint32_t)value; __builtin_memcpy(p,&v,4); }
    else if (n==8) { __builtin_memcpy(p,&value,8); }
    else if (n==1) { p[0]=(uint8_t)value; }
    else if (n==2) { uint16_t v=(uint16_t)value; __builtin_memcpy(p,&v,2); }
    else for (unsigned j=0;j<n;j++) p[j]=(uint8_t)(value>>(8*j));
    return 1;
}

static int fetch(Machine *m,Decoder *d) {
    const PSImagePlan *p=m->plan;
    const uint8_t *image=m->image;
    U64 ip=m->cpu->ip;
    if (pagesAllow(m,ip,1,EXEC_READ)) {
        unsigned offset=(unsigned)(ip-m->area);
        unsigned left=4096-(offset&4095);
        if (left<15 && pagesAllow(m,ip,15,EXEC_READ)) left=15;
        d->code=m->cpu->pages+offset;
        d->length=left<15 ? left : 15;
        d->pos=d->rex=0;
        return 1;
    }
    U64 rva=ip-m->base;
    if (m->pair && rva>=p->imageBytes && range(ip,m->pair[1].base,m->pair[1].capacity,1)) {
        p=m->pair[1].plan;
        image=m->pair[1].data;
        rva=ip-m->pair[1].base;
    }
    if (rva<p->imageBytes) {
        for (unsigned i=0;i<p->count;i++) {
            const PSImageRegion *s=p->region+i;
            if (!(s->flags&0x20000000u) || !range(rva,s->address,s->bytes,1)) continue;
            unsigned left=s->bytes-(unsigned)(rva-s->address);
            d->code=image+rva;
            d->length=left<15 ? left : 15;
            d->pos=d->rex=0;
            return 1;
        }
    }
    return stop(m,PS_ENTRY_FETCH);
}

static U64 take(Decoder *d,unsigned n) {
    if (d->pos+n>d->length) {
        d->pos=16; // sticky truncated-instruction marker
        return 0;
    }
    unsigned start=d->pos;
    d->pos+=n;
    return little(d->code+start,n);
}

// Standard ModR/M and SIB addressing. Add RIP after the entire instruction,
// including any trailing immediate, has been consumed.
static Operand operand(Decoder *d,unsigned modrm,const U64 *regs) {
    unsigned mod=modrm>>6,rm=modrm&7,b=(d->rex&1)<<3;
    if (mod==3) return (Operand){(int)(rm+b),0,0};
    Operand result={-1,0,0};
    if (rm==4) {
        unsigned sib=(unsigned)take(d,1);
        unsigned index=((sib>>3)&7)+((d->rex&2)<<2);
        if (index!=4) result.address=regs[index]<<(sib>>6);
        rm=sib&7;
    } else if (mod==0 && rm==5) result.relative=1;
    if (mod || rm!=5) result.address+=regs[rm+b];
    if (mod==1) result.address+=extend(take(d,1),1);
    if (mod==2 || (!mod && rm==5)) result.address+=extend(take(d,4),4);
    return result;
}

static U64 readReg(const U64 *regs,unsigned r,unsigned n,unsigned rex) {
    if (n==1 && !rex && r>=4) return (regs[r-4]>>8)&255;
    return regs[r]&mask(n);
}

static void writeReg(U64 *regs,unsigned r,unsigned n,unsigned rex,U64 v) {
    if (n==1 && !rex && r>=4) regs[r-4]=(regs[r-4]&~0xff00ULL)|((v&255)<<8);
    else if (n<4) regs[r]=(regs[r]&~mask(n))|(v&mask(n));
    else regs[r]=v&mask(n); // dword writes zero the high half
}

static int readOperand(Machine *m,Operand x,unsigned n,unsigned rex,U64 *v) {
    if (x.reg<0) return load(m,x.address,n,v);
    *v=readReg(m->cpu->regs,(unsigned)x.reg,n,rex);
    return 1;
}

static int writeOperand(Machine *m,Operand x,unsigned n,unsigned rex,U64 value) {
    if (x.reg<0) return store(m,x.address,n,value);
    writeReg(m->cpu->regs,(unsigned)x.reg,n,rex,value);
    return 1;
}

static int push(Machine *m,U64 value) {
    U64 sp=m->cpu->regs[SP]-8;
    if (!store(m,sp,8,value)) return 0;
    m->cpu->regs[SP]=sp;
    return 1;
}

enum { ADD, SUB, AND, OR, XOR };
static U64 arithmetic(PSGuestState *cpu,unsigned kind,U64 a,U64 b,unsigned n,int keepCarry) {
    U64 sign=1ULL<<(8*n-1),limit=mask(n);
    a&=limit;
    b&=limit;
    U64 r=kind==ADD ? a+b : kind==SUB ? a-b : kind==AND ? a&b : kind==OR ? a|b : a^b;
    r&=limit;
    U64 flags=cpu->flags&~(U64)(CF|PF|AF|ZF|SF|OF);
    if (!r) flags|=ZF;
    if (r&sign) flags|=SF;
    if (!__builtin_parity((unsigned)r&255)) flags|=PF;
    if (kind==ADD || kind==SUB) {
        if (keepCarry ? (cpu->flags&CF)!=0 : kind==ADD ? r<a : a<b) flags|=CF;
        if ((a^b^r)&16) flags|=AF;
        if ((kind==ADD ? ~(a^b) : (a^b))&(a^r)&sign) flags|=OF;
    }
    cpu->flags=flags;
    return r;
}

// DIV consumes the double-width dividend DX:AX. Avoid a dependency on
// compiler-specific 128-bit division helpers in the freestanding iOS link.
static int divide(Machine *m,U64 divisor,unsigned n,int isSigned) {
    U64 *regs=m->cpu->regs,hi=regs[DX]&mask(n),lo=regs[AX]&mask(n),q=0;
    U64 sign=1ULL<<(8*n-1);
    int negative=isSigned && (hi&sign),negativeDivisor=isSigned && (divisor&sign);
    if (negative) {
        hi=(~hi+!lo)&mask(n);
        lo=-lo&mask(n);
    }
    if (negativeDivisor) divisor=-divisor&mask(n);
    if (!divisor || hi>=divisor) return stop(m,PS_ENTRY_DIVIDE);
    for (unsigned bit=8*n;bit>0;bit--) {
        U64 carry=hi>>63;
        hi=(hi<<1)|((lo>>(bit-1))&1);
        q<<=1;
        if (carry || hi>=divisor) {
            hi-=divisor;
            q|=1;
        }
    }
    if (isSigned) {
        int minus=negative!=negativeDivisor;
        if (q>sign || (!minus && q==sign)) return stop(m,PS_ENTRY_DIVIDE);
        if (minus) q=-q;
        if (negative) hi=-hi;
    }
    writeReg(regs,AX,n,0,q);
    writeReg(regs,DX,n,0,hi);
    return 1;
}

// Only accept bounded ASCII or its UTF-16 equivalent for module and export names.
// Nothing read here escapes to a host loader or the device report.
static int readName(Machine *m,U64 at,unsigned width,int fold,char *name) {
    for (unsigned i=0;i<PS_MODULE_NAME;i++) {
        U64 ch;
        if (!load(m,at+i*width,width,&ch)) return 0;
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
        if (!load(m,at+2*i,2,&ch)) return 0;
        unsigned c=(unsigned char)expected[i];
        if (ch!=c) return 0;
        if (!c) return 1;
    }
}

#ifdef PS_WINDOWS_STEAM
static const char *guestFilename(const char *name) {
    const char *file=name;
    for (;*name;++name) if (*name=='\\' || *name=='/') file=name+1;
    return file;
}
static void reportLibrary(const char *name) {
    static const char *const known[]={
        "steam_api64.dll","steamclient64.dll","tier0_s64.dll","vstdlib_s64.dll","gameoverlayrenderer64.dll",
        "kernel32.dll","ntdll.dll","advapi32.dll","msvcrt.dll","kernelbase.dll","shell32.dll","user32.dll",
        "psapi.dll","ws2_32.dll","winmm.dll","version.dll","ole32.dll","gdi32.dll","shlwapi.dll","imm32.dll",
        "d3d11.dll","dxgi.dll","xinput1_3.dll","dinput8.dll","fmod_event64.dll","fmodex64.dll","bink2w64.dll",
        "binkw64.dll","dbghelp.dll","crypt32.dll","wintrust.dll","bcrypt.dll","secur32.dll","iphlpapi.dll"
    };
    const char *file=guestFilename(name);
    for (unsigned j=0;j<sizeof known/sizeof *known;j++) if (same(file,known[j])) {
        fprintf(stderr,"PS_LINK Guest stop on library %s\n",known[j]);
        return;
    }
    fprintf(stderr,"PS_LINK Guest stop on unrecognized library\n");
}
#endif
static unsigned libraryId(const char *name) {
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
__attribute__((noinline))
int PSGuestProtect(PSGuestState *cpu,unsigned first,unsigned last,unsigned mode) {
    if (first>last || last>=sizeof cpu->permission ||
        (mode!=READ_ONLY && mode!=READ_WRITE && mode!=NO_ACCESS && mode!=EXEC_READ)) return 0;
    for (unsigned i=first;i<=last;i++) if (!cpu->permission[i]) return 0;
    for (unsigned i=first;i<=last;i++) cpu->permission[i]=(uint8_t)mode;
    return 1;
}

static int protectPages(Machine *m) {
    U64 *r=m->cpu->regs,at=r[CX],n=r[DX],output=r[9];
    unsigned mode=(unsigned)r[8];
    if (m->game && n && range(at,m->base,m->plan->imageBytes,(unsigned)n) && writable(m,output,4)) {
        unsigned first=(unsigned)(at-m->base)/4096;
        unsigned last=(unsigned)(at-m->base+n-1)/4096;
        unsigned old=m->game->imgProt[first];
        for (unsigned pg=first;pg<=last;pg++) m->game->imgProt[pg]=(uint8_t)mode;
        if (!store(m,output,4,old)) return 0;
        m->out->changes++;
        return 1;
    }
    if (!n || n>PS_ENTRY_DATA || !range(at,m->area,m->out->reserved,(unsigned)n) ||
        !writable(m,output,4)) return stop(m,PS_ENTRY_ARGUMENT);
    unsigned first=(unsigned)(at-m->area)/4096;
    unsigned last=(unsigned)(at-m->area+n-1)/4096;
    unsigned old=m->cpu->permission[first];
    if (mode!=READ_WRITE && output<m->area+4096*(last+1) && output+4>m->area+4096*first)
        return stop(m,PS_ENTRY_ARGUMENT);
    if (!PSGuestProtect(m->cpu,first,last,mode)) return stop(m,PS_ENTRY_PROTECT);
    if (m->game && ++m->fastGen>=16384) {
        m->fastGen=1;
        __builtin_memset(m->game->fastCache,0,sizeof m->game->fastCache);
    }
    if (!store(m,output,4,old)) return 0;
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
    if ((at&7) || !writable(m,at,40)) return stop(m,PS_ENTRY_LOCK);
    unsigned i=0;
    U64 *locks=m->cpu->lockAddress;
    while (i<m->out->locks && locks[i]!=at) i++;
    if (operation==INIT_LOCK || operation==INIT_DEFAULT || operation==INIT_SPIN) {
        if (i!=m->out->locks || (operation==INIT_LOCK && (unsigned)m->cpu->regs[8]) || i>=128u)
            return stop(m,PS_ENTRY_LOCK);
        locks[m->out->locks++]=at;
        return store(m,at,8,UINT64_MAX) && store(m,at+8,8,UINT32_MAX) &&
               store(m,at+16,8,0) && store(m,at+24,8,0) &&
               store(m,at+32,8,operation==INIT_DEFAULT ? 0 : (unsigned)m->cpu->regs[DX]);
    }
    U64 depth,owner;
    if (i==m->out->locks || !load(m,at+12,4,&depth) || !load(m,at+16,8,&owner) ||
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
    return store(m,at+8,4,depth ? UINT32_MAX-1 : UINT32_MAX) && store(m,at+12,4,depth) &&
           store(m,at+16,8,depth ? GUEST_TID : 0);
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

__attribute__((noinline))
void PSGuestCommand(PSGuestState *cpu) {
    quotedCommand(cpu,program,sizeof program);
}

// The initial directory is independent of the mutable guest command line.
// Return the required WCHAR count including NUL for queries or short buffers.
__attribute__((noinline))
int PSGuestDirectory(Machine *m,unsigned capacity,U64 dest,U64 *result) {
    const unsigned need=sizeof GUEST_DIRECTORY;
    if (capacity<need) {
        *result=need;
        return 1;
    }
    uint8_t *path=writable(m,dest,2*need);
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
        if (!load(m,src+n*from,from,&code)) return 0;
        int i=from==1 ? (int)code : byteFor((unsigned)code,operation==ENCODE);
        if (i<0) return stop(m,PS_ENTRY_LOCALE);
        converted[n++]=operation==DECODE ? latin[i].code : operation==ENCODE ? (unsigned)i :
            operation==CLASSIFY ? latin[i].kind : operation==LOWER ? latin[i].lower : latin[i].upper;
        if (count==UINT32_MAX && !code) break;
    } while (n<count);
    if (capacity) {
        if (capacity<n) return stop(m,PS_ENTRY_LOCALE);
        uint8_t *output=writable(m,dest,n*to);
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
        if (!load(m,src+used++,1,&byte)) return 0;
        unsigned cp=(unsigned)byte,extra=0;
        if (cp>=128) {
            if (cp<0xc2 || cp>0xf4) return stop(m,PS_ENTRY_LOCALE);
            extra=cp<0xe0 ? 1 : cp<0xf0 ? 2 : 3;
            cp&=0x3f>>extra;
            if (extra>limit-used) return stop(m,PS_ENTRY_LOCALE);
            for (unsigned j=0;j<extra;j++) {
                if (!load(m,src+used++,1,&byte)) return 0;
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
        uint8_t *output=writable(m,dest,2*n);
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
        if (!load(m,src+2*used++,2,&unit)) return 0;
        unsigned cp=(unsigned)unit;
        if (cp>=0xd800 && cp<=0xdfff) {
            if (cp>=0xdc00 || used==limit) return stop(m,PS_ENTRY_LOCALE);
            if (!load(m,src+2*used++,2,&unit)) return 0;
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
        uint8_t *output=writable(m,dest,n);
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
        if (!range(at,stackBase(m),stackBytes(m),8) || !load(m,at,8,&args[i])) return stop(m,PS_ENTRY_ABI);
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
static const char environment[]=PRIVATE_ENV;
static const char gameEnvironment[]="SteamAppId=" PS_SCHOLAR_APP_TEXT "\0" PRIVATE_ENV;
_Static_assert(sizeof gameEnvironment*2<=256,"guest environment slot capacity");

__attribute__((noinline))
U64 PSGuestEnvironment(Machine *m) {
    unsigned i=m->out->envCopies;
    if (i>=4) return 0;
    uint8_t *dest=m->cpu->environment[i];
    const char *block=m->launch ? gameEnvironment : environment;
    unsigned bytes=m->launch ? sizeof gameEnvironment : sizeof environment;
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
    unsigned i=blockIndex(m,at);
    if (i>=m->out->blocks) return 0;
    PSHeapBlock *block=processBlocks(m)+i;
    return block->size && at==processData(m)+block->offset ? block : 0;
}

static void retireBlock(Machine *m,PSHeapBlock *block) {
    m->out->heapFreedBytes+=block->size;
    block->size=0;
    m->out->heapFrees++;
}

static int newBlock(Machine *m,U64 size,PSHeapBlock *old,U64 *result) {
    (void)old;
    unsigned i=m->out->blocks,at=m->heapNext;
    unsigned limit=m->game ? sizeof m->game->blocks/sizeof *m->game->blocks : 16u;
    if (i>=limit || !size || at>processCapacity(m) || size>processCapacity(m)-at)
        return stop(m,PS_ENTRY_HEAP);
    processBlocks(m)[i]=(PSHeapBlock){at,(unsigned)size};
    ++m->out->blocks;
    m->heapNext=at+(((unsigned)size+15)&~15u);
    m->out->processBytes+=(unsigned)size;
    *result=processData(m)+at;
    return 1;
}

// Our monotonic counter is in nanoseconds. The low DWORD of milliseconds
// wraps naturally, including a valid zero exactly at rollover.
__attribute__((noinline))
unsigned PSGuestTick(U64 nanos) {
    return (unsigned)(nanos/1000000ULL);
}

// GetTickCount and QPC share a source but must remain distinct in a replay.
enum { CLOCK_COUNTER, CLOCK_WALL, CLOCK_TICK };
__attribute__((noinline)) static U64 clockSample(PSGuestState *cpu,unsigned kind) {
    PSClockTrace *t=cpu->clockTrace;
    if (t && t->replay) {
        if (t->next>=t->count || t->kind[t->next]!=kind) return 0;
        return t->value[t->next++];
    }
    if (t && t->count>=PS_CLOCK_SAMPLES) return 0;
    unsigned wall=kind==CLOCK_WALL;
    U64 sample=cpu->sample ? cpu->sample(wall) : wall ? cpu->fileTime : cpu->counter;
    if (t && sample) {
        U64 paused=wall ? t->pausedNS/100 : t->pausedNS;
        if (sample<=paused) return 0;
        sample-=paused;
        t->kind[t->count]=(uint8_t)kind;
        t->value[t->count++]=sample;
    }
    return sample;
}

// The updater pool runs cooperatively. Host callbacks suspend all guests,
// so DNS, socket setup and host scheduling must not create guest timer ticks.
// Keep recording and validating the source samples for exact replay. Advance
// the two clock domains together on delivery of each 20 ms WM_TIMER message.
static U64 guestClock(Machine *m,unsigned kind) {
    U64 raw=clockSample(m->cpu,kind);
    // Scholar's SteamStub DRM checks GetTickCount() across ~2B interpreted
    // hash/RSA steps. Scale monotonic time for launched peers so interpreted
    // execution time does not trip the anti-debug timeout.
    if (raw && kind!=CLOCK_WALL && m->launch && m->peer) {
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
        !load(m,home+32,8,&at) || !load(m,home+40,8,&size) ||
        !writable(m,size,4) || !load(m,size,4,&capacity) ||
        (r[9] && !writable(m,r[9],4)) || !readName(m,r[DX],2,1,name))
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
    uint8_t *dest=copy ? guestData(m,at,n,1) : 0;
    if (copy && !dest) return stop(m,PS_ENTRY_WRITE);
    if ((r[9] && !store(m,r[9],4,i<3 ? 1 : 4)) || !store(m,size,4,n)) return 0;
    if (copy) {
        __builtin_memcpy(dest,src,n);
        if (i==3) ++m->launch->pid;
        if (i==1) ++m->launch->path;
    }
    ++m->launch->reads;
    *result=at && capacity<n ? 234 : 0;
    return 1;
}

__attribute__((noinline))
int PSGuestSteamKey(Machine *m,U64 home,int wide,U64 *result) {
    U64 *r=m->cpu->regs,slot;
    char name[PS_MODULE_NAME];
    if (!range(home+32,STACK_BASE,PS_ENTRY_STACK,8) || !load(m,home+32,8,&slot))
        return stop(m,PS_ENTRY_ABI);
    int active=wide || m->presence;
    U64 root=active ? 0xffffffff80000001ULL : 0xffffffff80000002ULL;
    unsigned access=active ? 0x20219 : 0x201;
    if (r[CX]!=root || (unsigned)r[8] || (unsigned)r[9]!=access ||
        !writable(m,slot,8)) return stop(m,PS_ENTRY_REGISTRY);
    if (!readName(m,r[DX],wide ? 2 : 1,1,name)) return 0;
    if (!same(name,active ? "software\\valve\\steam\\activeprocess" : "software\\valve\\steam"))
        return stop(m,PS_ENTRY_REGISTRY);
    if (m->peer && active) {
        if (m->activeKey) return stop(m,PS_ENTRY_REGISTRY);
        m->activeKey=0x79100100+8*m->launch->keys;
        if (!store(m,slot,8,m->activeKey)) return 0;
        ++m->launch->keys;
        *result=0;
        return 1;
    }
    if (!store(m,slot,8,0)) return 0;
    if (active) m->out->steamKey++;
    else m->out->installKeyMiss++;
    *result=2; // ERROR_FILE_NOT_FOUND
    return 1;
}

// No host shell, URL handler or process. Recognize only the observed six
// arguments and return a missing association in this private environment.
__attribute__((noinline))
int PSGuestRelaunch(Machine *m,U64 home,U64 *result) {
    U64 *r=m->cpu->regs,folder,show;
    char verb[PS_MODULE_NAME],url[PS_MODULE_NAME];
    if (!range(home+32,STACK_BASE,PS_ENTRY_STACK,16) ||
        !load(m,home+32,8,&folder) || !load(m,home+40,8,&show)) return stop(m,PS_ENTRY_ABI);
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
        if (!load(m,at+i,1,&ch)) return 0;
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
            m->cpu->cleanup[*result]=a;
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
        if (target==PSModuleExport(id,"RegOpenKeyExW")) return PSGuestSteamKey(m,home,1,result);
        if (target==PSModuleExport(id,"RegOpenKeyExA")) return PSGuestSteamKey(m,home,0,result);
    }
    if (id==PS_SHELL && target==PSModuleExport(id,"ShellExecuteA"))
        return PSGuestRelaunch(m,home,result);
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
        int module=moduleRange(m,a,1);
        if (module<0 || PSModuleBase(module)!=a || !m->refs[module])
            return stop(m,PS_ENTRY_LIBRARY);
        if ((module!=PS_K32 && module!=PS_NTDLL) || m->refs[module]>1) --m->refs[module];
        *result=1;
    } else if (m->game && target==PSKernelExport("DeleteCriticalSection")) {
        if ((a&7) || !writable(m,a,40)) return stop(m,PS_ENTRY_LOCK);
        for (unsigned i=0;i<m->out->locks;i++) if (m->cpu->lockAddress[i]==a) {
            m->cpu->lockAddress[i]=0;
            return 1;
        }
        return stop(m,PS_ENTRY_LOCK);
    } else if (m->game && target==PSKernelExport("InterlockedFlushSList")) {
        if ((a&15) || !writable(m,a,16)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!store(m,a,8,0) || !store(m,a+8,8,0)) return 0;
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
        if (!writable(m,a,sizeof info)) return stop(m,PS_ENTRY_WRITE);
        for (unsigned i=0;i<6;i++) if (!store(m,a+8*i,8,info[i])) return 0;
    } else if (m->game && target==PSKernelExport("VirtualQuery")) {
        if (c<48 || !writable(m,b,48)) return stop(m,PS_ENTRY_ARGUMENT);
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
        } else if (range(a,processData(m),processCapacity(m),1)) {
            allocBase=processData(m); allocProt=4; state=0x1000; prot=4; type=0x20000;
            regSize=processData(m)+processCapacity(m)-baseAddr;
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
        for (unsigned i=0;i<6;i++) if (!store(m,b+8*i,8,mbi[i])) return 0;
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
        if (a!=processHeap(m) || ((unsigned)b) || !block) return stop(m,PS_ENTRY_HEAP);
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
        unsigned module=libraryId(name);
        if (module==PS_MODULE_COUNT) return stop(m,PS_ENTRY_LIBRARY);
        m->refs[module]++;
        m->out->extended++;
        *result=PSModuleBase(module);
    } else if (target==PSKernelExport("GetCurrentThreadId")) *result=GUEST_TID;
    else if (target==PSKernelExport("GetCurrentProcessId")) *result=m->launch ? GAME_PID : GUEST_PID;
    else if (target==PSKernelExport("GetTickCount")) {
        U64 sample=guestClock(m,CLOCK_TICK);
        if (!sample) return stop(m,PS_ENTRY_CLOCK);
        *result=PSGuestTick(sample);
        m->out->ticks++;
    }
    else if (target==PSKernelExport("GetSystemTimeAsFileTime") ||
             target==PSKernelExport("QueryPerformanceCounter")) {
        int wall=target==PSKernelExport("GetSystemTimeAsFileTime");
        U64 sample=guestClock(m,wall ? CLOCK_WALL : CLOCK_COUNTER);
        if (!sample) return stop(m,PS_ENTRY_CLOCK);
        if (!store(m,a,8,sample)) return 0;
        m->out->clocks++;
        *result=!wall;
    } else if (target==PSKernelExport("GetLastError")) {
        if (m->out->relaunchStep) m->out->relaunchError=m->lastError;
        *result=m->lastError;
    }
    else if (target==PSKernelExport("SetLastError")) m->lastError=(unsigned)a;
    else if (target==PSKernelExport("GetProcessHeap")) *result=processHeap(m);
    else if (target==PSKernelExport("HeapAlloc")) {
        if (a!=processHeap(m) || ((unsigned)b&~8u)) return stop(m,PS_ENTRY_HEAP);
        return newBlock(m,c,0,result);
    } else if (target==PSKernelExport("EnterCriticalSection")) return critical(m,a,ENTER_LOCK);
    else if (target==PSKernelExport("LeaveCriticalSection")) return critical(m,a,LEAVE_LOCK);
    else if (target==PSKernelExport("GetStartupInfoW")) {
        // GUI guest, no inherited handles or parent-supplied startup options.
        uint8_t *info=writable(m,a,104);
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
        uint8_t *path=writable(m,b,2*length);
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
        uint8_t *info=writable(m,b,20);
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
        if ((a&15) || !writable(m,a,16)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!store(m,a,8,0) || !store(m,a+8,8,0)) return 0;
        m->out->lists++;
    } else if (target==PSKernelExport("GetEnvironmentStringsW")) {
        *result=PSGuestEnvironment(m);
        if (!*result) return stop(m,PS_ENTRY_ENV_BLOCK);
    } else if (target==PSKernelExport("FreeEnvironmentStringsW")) {
        if (!freeEnvironment(m,a)) return 0;
        *result=1;
    } else if (target==PSKernelExport("HeapFree")) {
        if (a!=processHeap(m) || (unsigned)b) return stop(m,PS_ENTRY_HEAP);
        PSHeapBlock *block=liveBlock(m,c);
        if (!block) return stop(m,PS_ENTRY_HEAP);
        retireBlock(m,block);
        *result=1;
    } else if (target==PSKernelExport("InitializeCriticalSection")) return critical(m,a,INIT_DEFAULT);
    else if (target==PSKernelExport("IsDebuggerPresent")) *result=m->cpu->debuggerAttached;
    else if (target==PSKernelExport("OpenProcess")) {
        if (m->peer && (unsigned)a==0x400 && !(unsigned)b && (unsigned)c==GUEST_PID &&
            m->launch->pid && !m->steamProcess) {
            *result=m->steamProcess=0x79110100+8*m->launch->opened++;
            return 1;
        }
        if ((unsigned)a!=0x400 || (unsigned)b || (unsigned)c) return stop(m,PS_ENTRY_ARGUMENT);
        m->lastError=87; // ERROR_INVALID_PARAMETER for PID zero
        m->out->idleRejected++;
    } else if (m->peer && target==PSKernelExport("GetExitCodeProcess") && a && a==m->steamProcess) {
        if (!store(m,b,4,259)) return 0;
        ++m->launch->alive;
        *result=1;
    } else if (m->peer && target==PSKernelExport("CloseHandle") && a && a==m->steamProcess) {
        m->steamProcess=0;
        ++m->launch->released;
        *result=1;
    } else if (m->game && m->launch->library && target==PSKernelExport("CreateFileW")) {
        U64 disposition,attributes,template;
        if (m->clientFile || !m->game->clientLength || m->game->clientLength>sizeof m->game->clientFile ||
            (unsigned)b!=0x80000000u || (unsigned)c!=1 || r[9] ||
            !exactWide(m,a,LAUNCHER_DIR "\\steamclient64.dll") ||
            !range(home+32,STACK_BASE,PS_ENTRY_STACK,24) || !load(m,home+32,4,&disposition) ||
            !load(m,home+40,4,&attributes) || !load(m,home+48,8,&template) ||
            disposition!=3 || attributes!=128 || template) return stop(m,PS_ENTRY_ARGUMENT);
        m->filePosition=0;
        *result=m->clientFile=0x79120100+8*m->launch->files++;
    } else if (m->clientFile && a==m->clientFile && target==PSKernelExport("CloseHandle")) {
        m->clientFile=0;
        ++m->launch->filesClosed;
        *result=1;
    } else if (m->clientFile && a==m->clientFile && target==PSKernelExport("GetFileSize")) {
        if (b && !store(m,b,4,0)) return 0;
        *result=m->game->clientLength;
    } else if (m->clientFile && a==m->clientFile && target==PSKernelExport("ReadFile")) {
        U64 overlap;
        if (!load(m,home+32,8,&overlap) || overlap || !writable(m,r[9],4)) return stop(m,PS_ENTRY_ARGUMENT);
        unsigned left=m->game->clientLength-m->filePosition,n=(unsigned)c;
        if (n>left) n=left;
        if (n) {
            uint8_t *dest=writable(m,b,n);
            if (!dest) return stop(m,PS_ENTRY_WRITE);
            __builtin_memcpy(dest,m->game->clientFile+m->filePosition,n);
        }
        if (!store(m,r[9],4,n)) return 0;
        m->filePosition+=n;
        m->launch->bytes+=n;
        *result=1;
    } else if (m->game && m->launch->exports && target==PSKernelExport("GetModuleHandleExA")) {
        if ((unsigned)a!=6 || !range(b,DIRECT_CLIENT_BASE,0x10000,1)) return stop(m,PS_ENTRY_ARGUMENT);
        if (!store(m,c,8,DIRECT_CLIENT_BASE)) return 0;
        *result=1;
    } else if (target==PSKernelExport("OutputDebugStringA")) return steamDiagnostic(m,a);
    else if (target==PSKernelExport("GetCurrentDirectoryW"))
        return PSGuestDirectory(m,(unsigned)a,b,result);
    else if (target==PSKernelExport("GetFileAttributesExW")) {
        // GetFileExInfoStandard uses a 36-byte WIN32_FILE_ATTRIBUTE_DATA.
        // All three directories exist in the guest. The manifest does not.
        // Check the search order without touching a host path or output byte.
        char path[PS_MODULE_NAME];
        if ((unsigned)b || !writable(m,c,36)) return stop(m,PS_ENTRY_ARGUMENT);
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

static int moduleCall(Machine *m,U64 target,U64 next,int tail) {
    int id=moduleRange(m,target,1);
    int factory=m->game && m->launch->exports && target==DIRECT_FACTORY;
    int pipe=m->peer && m->peer->method && target==m->peer->method;
    int client=m->peer && m->launch->pipeHandle && range(target,DIRECT_CLIENT_BASE,0x10000,1);
    if (id<0 && !factory && !pipe && !client) return stop(m,PS_ENTRY_IMPORT);
    U64 *regs=m->cpu->regs,sp=regs[SP],arg=regs[CX],value;
    U64 home=sp+(tail ? 8 : 0);
    if ((home&15) || !range(home,STACK_BASE,PS_ENTRY_STACK,32) ||
        !range(home-8,STACK_BASE,PS_ENTRY_STACK,8)) return stop(m,PS_ENTRY_ABI);
    char name[PS_MODULE_NAME];
    if (m->presence) {
        unsigned call=m->out->apiCalls;
        if (tail || call>1 || (call==0 ? id!=PS_ADVAPI || target!=PSModuleExport(PS_ADVAPI,"RegOpenKeyExA")
                                       : id!=PS_K32 || target!=PSKernelExport("OpenProcess")))
            return stop(m,PS_ENTRY_SERVICE);
        if (!runtimeCall(m,id,target,home,&value)) return 0;
    } else if (m->pair) {
        return stop(m,PS_ENTRY_SERVICE);
    } else if (pipe) {
        if (!gamePipe(m,&value)) return 0;
    } else if (client) {
        if (!gameClientMethod(m,target,home,&value)) return 0;
    } else if (factory) {
        if (!gameFactory(m,&value)) return 0;
    } else if (target==m->lookup && m->game && !arg && m->launch->factory) {
        if (!readName(m,regs[DX],1,0,name) || !same(name,"Steam_ReleaseThreadLocalMemory"))
            return stop(m,PS_ENTRY_ARGUMENT);
        m->lastError=127;
        value=0;
    } else if (target==m->lookup && m->game && m->launch->library && arg==DIRECT_CLIENT_BASE) {
        if (regs[DX]<=65535 || !readName(m,regs[DX],1,0,name) || !same(name,"CreateInterface"))
            return stop(m,PS_ENTRY_EXPORT);
        value=DIRECT_FACTORY;
        ++m->launch->exports;
        ++m->out->lookups;
    } else if (target==m->lookup) {
        int module=moduleRange(m,arg,1);
        if (module<0 || PSModuleBase(module)!=arg || regs[DX]<=65535)
            return stop(m,PS_ENTRY_ARGUMENT);
        if (!readName(m,regs[DX],1,0,name)) return 0;
        value=PSModuleExport(module,name);
        if (!value && m->game && same(name,"FlsFree")) {
            m->lastError=127;
            value=0;
        } else if (!value) {
#ifdef PS_WINDOWS_STEAM
            if (m->game) {
                fprintf(stdout,"PS_LINK Missing export module=%d name=%s\n",module,name);
                fflush(stdout);
            }
#endif
            return stop(m,PS_ENTRY_EXPORT);
        }
        m->out->lookups++;
        if (module==PS_CRT) m->out->crtLookups++;
        if (value==m->ansi && m->out->moduleCalls) m->out->foundAnsi=1;
    } else if (target==m->wide || target==m->ansi || target==m->library) {
        value=m->base;
        if (arg) {
            if (!readName(m,arg,target==m->wide ? 2 : 1,1,name)) return 0;
            unsigned module=libraryId(name);
            if (m->game && m->launch->library && target!=m->library && same(name,"steamclient64.dll")) {
                value=DIRECT_CLIENT_BASE;
            } else if (target==m->ansi && same(name,"steamclient64.dll")) {
                if (!m->out->steamModuleMiss) m->out->steamModuleStep=m->out->steps;
                m->out->steamModuleMiss++;
                m->lastError=126;
                value=0;
            } else {
                if (module==PS_MODULE_COUNT) {
#ifdef PS_WINDOWS_STEAM
                    if (m->game) reportLibrary(name);
#endif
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
        value=regs[DX]>UINT32_MAX || !readable(m,arg,(unsigned)regs[DX]);
        m->out->probes++;
    } else if (target==m->protect) {
        if (!protectPages(m)) return 0;
        value=1;
    } else if (!runtimeCall(m,id,target,home,&value)) {
#ifdef PS_WINDOWS_STEAM
        if (m->game && id>=0 && m->out->stop!=PS_ENTRY_TERMINATE)
            fprintf(stderr,"PS_LINK Guest stop %u on module %d, export RVA 0x%x\n",
                m->out->stop,id,(unsigned)(target-PSModuleBase(id)));
#endif
        return 0;
    }

    if (tail) {
        if (!load(m,sp,8,&next)) return 0;
        regs[SP]=home;
    } else if (!store(m,sp-8,8,next)) return 0;
    m->out->apiCalls++;
    m->cpu->ip=next;
    if (home-8<INITIAL_SP && INITIAL_SP-(home-8)>m->out->stackUsed)
        m->out->stackUsed=(unsigned)(INITIAL_SP-(home-8));
    regs[AX]=value;
    return 1;
}

// Masked invalid conversions yield integer indefinite. Model the guest's
// rounding control locally, without changing the host floating-point mode.
static U64 sseInteger(double x,unsigned width,unsigned mode) {
    double bound=width==8 ? 0x1p63 : 0x1p31;
    if (!(x>=-bound-1 && x<bound) || x < -0x1p63) return 1ULL<<(8*width-1);
    int64_t n=(int64_t)x;
    double tail=x-(double)n;
    if (!mode) {
        if (tail>0.5 || (tail==0.5 && (n&1))) n++;
        if (tail< -0.5 || (tail== -0.5 && (n&1))) n--;
    } else if (mode==1 && tail<0) n--;
    else if (mode==2 && tail>0) n++;
    return width==4 && (n>INT32_MAX || n<INT32_MIN) ? 0x80000000u : (U64)n;
}

// The CRT uses legacy SSE moves and byte interleaving. Keep the low and
// high lanes private, checking both halves before changing the destination.
// MSVC's string routines can read into the zero padding of one live
// allocation. For a full SIMD load, validate both halves as one lane.
// No reads starting in padding, from a retired block or across its end.
static int readLane(Machine *m,U64 at,U64 *lo,U64 *hi) {
    return load(m,at,8,lo) && load(m,at+8,8,hi);
}

static int vectorOp(Machine *m,unsigned op,unsigned word,unsigned repeat,
                    unsigned rex,unsigned r,Operand rm,unsigned imm) {
    U64 *v=m->cpu->xmm[r],lo,hi;
    if (op==0x151) { // SQRTSS / SQRTSD leave the upper destination bits intact.
        if (word || (repeat!=1 && repeat!=2)) return stop(m,PS_ENTRY_OPCODE);
        if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][0];
        else if (!load(m,rm.address,repeat==1 ? 4 : 8,&lo)) return 0;
        if (repeat==1) {
            float value;
            __builtin_memcpy(&value,&lo,4);
            value=__builtin_sqrtf(value);
            __builtin_memcpy(v,&value,4);
        } else {
            double value;
            __builtin_memcpy(&value,&lo,8);
            value=__builtin_sqrt(value);
            __builtin_memcpy(v,&value,8);
        }
        return 1;
    }
    if (!repeat && (op==0x154 || op==0x155 || op==0x158 || op==0x159 || op==0x15c ||
            (word && (op==0x156 || op==0x1db || op==0x1df || op==0x1eb ||
            op==0x1ef || op==0x1d4 || op==0x1fe || op==0x1fa || op==0x1fb ||
            op==0x162 || op==0x114)))) {
        U64 src[2];
        if (rm.reg>=0) __builtin_memcpy(src,m->cpu->xmm[rm.reg],16);
        else {
            if (rm.address&15) return stop(m,PS_ENTRY_ARGUMENT);
            if (!load(m,rm.address,8,src) || !load(m,rm.address+8,8,src+1)) return 0;
        }
        if (!word && (op==0x158 || op==0x159 || op==0x15c)) { // ADDPS / MULPS / SUBPS
            float a[4],b[4];
            __builtin_memcpy(a,v,16);
            __builtin_memcpy(b,src,16);
            for (unsigned i=0;i<4;i++) a[i]=op==0x159 ? a[i]*b[i] : op==0x15c ? a[i]-b[i] : a[i]+b[i];
            __builtin_memcpy(v,a,16);
        } else if (op==0x162) { // PUNPCKLDQ
            v[1]=(v[0]>>32)|(src[0]&0xffffffff00000000ULL);
            v[0]=(uint32_t)v[0]|(src[0]<<32);
        } else if (op==0x114) v[1]=src[0];
        else for (unsigned i=0;i<2;i++) {
            if (op==0x154 || op==0x1db) v[i]&=src[i];
            else if (op==0x155 || op==0x1df) v[i]=~v[i]&src[i]; // ANDNPS / ANDNPD / PANDN
            else if (op==0x156 || op==0x1eb) v[i]|=src[i];
            else if (op==0x1ef) v[i]^=src[i];
            else if (op==0x1d4) v[i]+=src[i];
            else if (op==0x1fe) { // PADDD wraps independently within each 32-bit lane.
                U64 high=(v[i]>>32)+(src[i]>>32);
                v[i]=(high<<32)|(uint32_t)(v[i]+src[i]);
            } else if (op==0x1fa) { // PSUBD wraps in each 32-bit lane independently.
                U64 high=(v[i]>>32)-(src[i]>>32);
                v[i]=(high<<32)|(uint32_t)(v[i]-src[i]);
            } else if (op==0x1fb) v[i]-=src[i];
            else {
                double a,b;
                __builtin_memcpy(&a,v+i,8);
                __builtin_memcpy(&b,src+i,8);
                a=op==0x159 ? a*b : op==0x15c ? a-b : a+b;
                __builtin_memcpy(v+i,&a,8);
            }
        }
        return 1;
    }
    if (!word && !repeat && (op==0x15a || op==0x15b)) {
        if (rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
        if (op==0x15a) { // CVTPS2PD
            float pair[2];
            __builtin_memcpy(pair,m->cpu->xmm[rm.reg],8);
            double out[]={pair[0],pair[1]};
            __builtin_memcpy(v,out,16);
        } else { // CVTDQ2PS
            int32_t src[4];
            float out[4];
            __builtin_memcpy(src,m->cpu->xmm[rm.reg],16);
            for (unsigned i=0;i<4;i++) out[i]=(float)src[i];
            __builtin_memcpy(v,out,16);
        }
        return 1;
    }
    if (op==0x15b || op==0x162 || op==0x114 || op==0x154 || op==0x155 || op==0x156 ||
        op==0x1db || op==0x1df || op==0x1eb || op==0x1ef || op==0x1d4 || op==0x1fe || op==0x1fa || op==0x1fb) return stop(m,PS_ENTRY_OPCODE);
    if (!word && repeat==1 && (op==0x158 || op==0x159 || op==0x15c || op==0x15d || op==0x15f)) {
        float a,b;
        __builtin_memcpy(&a,v,4);
        if (rm.reg<0) {
            if (!load(m,rm.address,4,&lo)) return 0;
            __builtin_memcpy(&b,&lo,4);
        } else __builtin_memcpy(&b,m->cpu->xmm[rm.reg],4);
        // MINSS and MAXSS select the source bits on equality or unordered input.
        if (op==0x15d || op==0x15f) {
            if (!(op==0x15d ? a<b : a>b)) {
                U64 bits=rm.reg<0 ? lo : m->cpu->xmm[rm.reg][0];
                v[0]=(v[0]&~(U64)UINT32_MAX)|(uint32_t)bits;
            }
            return 1;
        }
        a=op==0x158 ? a+b : op==0x159 ? a*b : a-b;
        __builtin_memcpy(v,&a,4);
        return 1;
    }
    if (op==0x15d) return stop(m,PS_ENTRY_OPCODE);
    if (op==0x12d || (op==0x12c && repeat==2)) {
        if (word || !repeat || rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
        double x;
        if (repeat==2) __builtin_memcpy(&x,m->cpu->xmm[rm.reg],8);
        else {
            float f;
            __builtin_memcpy(&f,m->cpu->xmm[rm.reg],4);
            x=f;
        }
        unsigned width=rex&8 ? 8 : 4;
        writeReg(m->cpu->regs,r,width,rex,sseInteger(x,width,op==0x12c ? 3 : (m->mxcsr>>13)&3));
        return 1;
    }
    if (op==0x1c5) { // PEXTRW r32, xmm, imm8
        if (!word || repeat || rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
        m->cpu->regs[r]=(m->cpu->xmm[rm.reg][(imm>>2)&1]>>(16*(imm&3)))&65535;
        return 1;
    }
    if (op==0x170) { // PSHUFD or PSHUFLW. Snapshot the source for in-place shuffles.
        if (rm.reg<0 || (word ? repeat!=0 : repeat!=2)) return stop(m,PS_ENTRY_OPCODE);
        U64 *src=m->cpu->xmm[rm.reg];
        unsigned bits=word ? 32 : 16;
        U64 out[2]={0,word ? 0 : src[1]};
        for (unsigned i=0;i<4;i++) {
            unsigned from=((imm>>(2*i))&3)*bits,to=i*bits;
            U64 part=(src[from/64]>>(from%64))&((1ULL<<bits)-1);
            out[to/64]|=part<<(to%64);
        }
        v[0]=out[0]; v[1]=out[1];
        return 1;
    }
    if (op==0x174 || op==0x175 || op==0x176 || op==0x1d7) { // PCMPEQB/W/D and PMOVMSKB
        if (!word || repeat) return stop(m,PS_ENTRY_OPCODE);
        if (op==0x1d7) {
            if (rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
            unsigned mask=0;
            for (unsigned i=0;i<16;i++)
                mask|=((m->cpu->xmm[rm.reg][i/8]>>(8*(i%8)+7))&1)<<i;
            m->cpu->regs[r]=mask;
            return 1;
        }
        if (rm.reg>=0) {
            lo=m->cpu->xmm[rm.reg][0]; hi=m->cpu->xmm[rm.reg][1];
        } else {
            if (rm.address&15) return stop(m,PS_ENTRY_ARGUMENT);
            if (!readLane(m,rm.address,&lo,&hi)) return 0;
        }
        for (unsigned i=0;i<2;i++) {
            U64 diff=v[i]^(i ? hi : lo);
            v[i]=0;
            unsigned bits=op==0x176 ? 32 : op==0x175 ? 16 : 8;
            U64 lane=mask(bits/8);
            for (unsigned j=0;j<64;j+=bits) if (!((diff>>j)&lane)) v[i]|=lane<<j;
        }
        return 1;
    }
    if (repeat==1 && !word && (op==0x110 || op==0x111)) { // MOVSS
        U64 *other=rm.reg>=0 ? m->cpu->xmm[rm.reg] : 0;
        if (op==0x111) {
            if (!other) return store(m,rm.address,4,v[0]);
            other[0]=(other[0]&~(U64)UINT32_MAX)|(uint32_t)v[0];
        } else if (other) v[0]=(v[0]&~(U64)UINT32_MAX)|(uint32_t)other[0];
        else {
            if (!load(m,rm.address,4,&lo)) return 0;
            v[0]=lo; v[1]=0;
        }
        return 1;
    }
    if (!word && repeat==1 && (op==0x12a || op==0x15e || op==0x12c)) {
        float a,b;
        if (op==0x12a) { // CVTSI2SS
            if (!readOperand(m,rm,rex&8 ? 8 : 4,rex,&lo)) return 0;
            a=rex&8 ? (float)(int64_t)lo : (float)(int32_t)lo;
        } else {
            if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][0];
            else if (!load(m,rm.address,4,&lo)) return 0;
            __builtin_memcpy(&b,&lo,4);
            if (op==0x12c) { // CVTTSS2SI, masked invalid operations produce integer indefinite.
                unsigned bytes=rex&8 ? 8 : 4;
                float limit=bytes==8 ? 0x1p63f : 0x1p31f;
                U64 out=b>=-limit && b<limit ? (U64)(int64_t)b : 1ULL<<(8*bytes-1);
                writeReg(m->cpu->regs,r,bytes,rex,out);
                return 1;
            }
            if (b==0) return stop(m,PS_ENTRY_DIVIDE);
            __builtin_memcpy(&a,v,4);
            a/=b;
        }
        __builtin_memcpy(v,&a,4);
        return 1;
    }
    if (op==0x12f || op==0x12e) { // COMIS and UCOMIS with masked exceptions
        if (repeat) return stop(m,PS_ENTRY_OPCODE);
        if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][0];
        else if (!load(m,rm.address,word ? 8 : 4,&lo)) return 0;
        double a,b;
        if (word) {
            __builtin_memcpy(&a,v,8);
            __builtin_memcpy(&b,&lo,8);
        } else {
            float x,y;
            __builtin_memcpy(&x,v,4);
            __builtin_memcpy(&y,&lo,4);
            a=x; b=y;
        }
        m->cpu->flags&=~(U64)(OF|SF|AF|ZF|PF|CF);
        m->cpu->flags|=a<b ? CF : a==b ? ZF : a>b ? 0 : CF|PF|ZF;
        return 1;
    }
    if (op==0x15a && !word && (repeat==1 || repeat==2)) { // CVTSS2SD / CVTSD2SS
        if (rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
        float single;
        double pair;
        if (repeat==1) {
            __builtin_memcpy(&single,m->cpu->xmm[rm.reg],4);
            pair=single;
            __builtin_memcpy(v,&pair,8);
        } else {
            __builtin_memcpy(&pair,m->cpu->xmm[rm.reg],8);
            single=(float)pair;
            __builtin_memcpy(v,&single,4);
        }
        return 1;
    }
    if (op==0x1e6 || op==0x15a) { // CVTDQ2PD and CVTPD2PS
        if (rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
        double pair[2];
        if (op==0x1e6 && repeat==1 && !word) {
            int32_t src[2];
            __builtin_memcpy(src,m->cpu->xmm[rm.reg],8);
            pair[0]=src[0]; pair[1]=src[1];
            __builtin_memcpy(v,pair,16);
        } else if (op==0x1e6 && ((word && !repeat) || (!word && repeat==2))) { // CVT(T)PD2DQ
            __builtin_memcpy(pair,m->cpu->xmm[rm.reg],16);
            int32_t out[2];
            for (unsigned i=0;i<2;i++)
                out[i]=(int32_t)sseInteger(pair[i],4,word ? 3 : (m->mxcsr>>13)&3);
            __builtin_memcpy(v,out,8);
            v[1]=0;
        } else if (op==0x15a && word && !repeat) {
            __builtin_memcpy(pair,m->cpu->xmm[rm.reg],16);
            float out[]={(float)pair[0],(float)pair[1]};
            __builtin_memcpy(v,out,8);
            v[1]=0;
        } else return stop(m,PS_ENTRY_OPCODE);
        return 1;
    }
    if (op==0x159 || op==0x158 || op==0x15c || op==0x15f) {
        if (repeat!=2 || word) return stop(m,PS_ENTRY_OPCODE);
        double a,b;
        __builtin_memcpy(&a,v,8);
        if (rm.reg<0) {
            if (!load(m,rm.address,8,&lo)) return 0;
            __builtin_memcpy(&b,&lo,8);
        } else __builtin_memcpy(&b,m->cpu->xmm[rm.reg],8);
        // MAXSD takes the source on equality and unordered comparisons.
        // Copy its bits directly to preserve signed zero and NaN payloads.
        if (op==0x15f) {
            if (!(a>b)) v[0]=rm.reg<0 ? lo : m->cpu->xmm[rm.reg][0];
            return 1;
        }
        a=op==0x159 ? a*b : op==0x15c ? a-b : a+b;
        __builtin_memcpy(v,&a,8);
        return 1;
    }
    if (op==0x12c) return stop(m,PS_ENTRY_OPCODE);
    if (repeat==2) { // F2 scalar double operations
        if (word) return stop(m,PS_ENTRY_OPCODE);
        if (op==0x111) {
            if (rm.reg<0) return store(m,rm.address,8,v[0]);
            m->cpu->xmm[rm.reg][0]=v[0];
        } else if (op==0x110) {
            if (rm.reg>=0) v[0]=m->cpu->xmm[rm.reg][0];
            else {
                if (!load(m,rm.address,8,&lo)) return 0;
                v[0]=lo; v[1]=0;
            }
        } else if (op==0x12a || op==0x15e) {
            double a,b;
            if (op==0x12a) {
                if (!readOperand(m,rm,rex&8 ? 8 : 4,rex,&lo)) return 0;
                a=rex&8 ? (double)(int64_t)lo : (double)(int32_t)lo;
            } else {
                __builtin_memcpy(&a,v,8);
                if (rm.reg<0) {
                    if (!load(m,rm.address,8,&lo)) return 0;
                    __builtin_memcpy(&b,&lo,8);
                } else __builtin_memcpy(&b,m->cpu->xmm[rm.reg],8);
                if (b==0) return stop(m,PS_ENTRY_DIVIDE);
                a/=b;
            }
            __builtin_memcpy(v,&a,8);
        } else return stop(m,PS_ENTRY_OPCODE);
        return 1;
    }
    if (op==0x12a || op==0x15e) return stop(m,PS_ENTRY_OPCODE);
    if (op==0x1d6) { // MOVQ xmm/m64, xmm
        if (!word || repeat) return stop(m,PS_ENTRY_OPCODE);
        if (rm.reg<0) return store(m,rm.address,8,v[0]);
        m->cpu->xmm[rm.reg][0]=v[0];
        m->cpu->xmm[rm.reg][1]=0;
        return 1;
    }
    if (op==0x112 || op==0x113 || op==0x116 || op==0x117) {
        // MOVLPS/MOVLPD and MOVHPS/MOVHPD touch exactly one 64-bit lane.
        unsigned lane=(op>>2)&1;
        if (repeat || (rm.reg>=0 && (word || (op&1)))) return stop(m,PS_ENTRY_OPCODE);
        if (op&1) return store(m,rm.address,8,v[lane]);
        if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][1-lane]; // MOVHLPS / MOVLHPS
        else if (!load(m,rm.address,8,&lo)) return 0;
        v[lane]=lo;
        return 1;
    }
    if (op==0x17e && repeat==1 && !word) { // F3 MOVQ xmm, xmm/m64
        if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][0];
        else if (!load(m,rm.address,8,&lo)) return 0;
        v[0]=lo; v[1]=0;
        return 1;
    }
    if (op==0x17e) { // MOVD / MOVQ from XMM
        if (!word || repeat) return stop(m,PS_ENTRY_OPCODE);
        return writeOperand(m,rm,(rex&8) ? 8 : 4,rex,v[0]);
    }
    if (op==0x16e) { // MOVD / MOVQ into XMM
        if (!word || repeat) return stop(m,PS_ENTRY_OPCODE);
        if (!readOperand(m,rm,(rex&8) ? 8 : 4,rex,&lo)) return 0;
        v[0]=lo; v[1]=0;
        return 1;
    }
    if (op==0x16c) { // PUNPCKLQDQ xmm, xmm
        if (!word || repeat || rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
        v[1]=m->cpu->xmm[rm.reg][0];
        return 1;
    }
    if (op==0x160) { // PUNPCKLBW
        if (!word || repeat || rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
        U64 a=v[0],b=m->cpu->xmm[rm.reg][0];
        v[0]=v[1]=0;
        for (unsigned i=0;i<8;i++) {
            U64 pair=((a>>(8*i))&255)|(((b>>(8*i))&255)<<8);
            v[i/4]|=pair<<(16*(i&3));
        }
        return 1;
    }
    int aligned=op==0x128 || op==0x129 || ((op==0x16f || op==0x17f) && word);
    if ((op==0x16f || op==0x17f) ? word==repeat : repeat) return stop(m,PS_ENTRY_OPCODE);
    if (aligned && rm.reg<0 && (rm.address&15)) return stop(m,PS_ENTRY_ARGUMENT);
    if (op==0x111 || op==0x129 || op==0x17f) {
        if (rm.reg>=0) {
            m->cpu->xmm[rm.reg][0]=v[0];
            m->cpu->xmm[rm.reg][1]=v[1];
            return 1;
        }
        if (!writable(m,rm.address,16)) return stop(m,PS_ENTRY_WRITE);
        return store(m,rm.address,8,v[0]) && store(m,rm.address+8,8,v[1]);
    }
    if (rm.reg>=0) {
        lo=m->cpu->xmm[rm.reg][0];
        hi=m->cpu->xmm[rm.reg][1];
    } else if (!readLane(m,rm.address,&lo,&hi)) return 0;
    v[0]=lo; v[1]=hi;
    return 1;
}

// One guest thread retires a complete read/modify/write before the next
// instruction. A failed comparison still requires a writable memory operand.
__attribute__((noinline)) static int compareExchange(Machine *m,Operand dst,unsigned n,unsigned rex,U64 src) {
    U64 value,*regs=m->cpu->regs,expected=readReg(regs,AX,n,rex);
    if (!readOperand(m,dst,n,rex,&value)) return 0;
    if (expected==value || dst.reg<0) {
        if (!writeOperand(m,dst,n,rex,expected==value ? src : value)) return 0;
    }
    if (expected!=value) writeReg(regs,AX,n,rex,value);
    arithmetic(m->cpu,SUB,expected,value,n,0);
    return 1;
}

static U64 addCarry(PSGuestState *cpu,U64 a,U64 b,unsigned size) {
    U64 carry=cpu->flags&CF,sign=1ULL<<(8*size-1);
    U64 sum=arithmetic(cpu,ADD,a,b+carry,size,0);
    cpu->flags&=~(U64)(OF|AF);
    if (carry && sum==a) cpu->flags|=CF;
    if ((a^b^sum)&16) cpu->flags|=AF;
    if (~(a^b)&(a^sum)&sign) cpu->flags|=OF;
    return sum;
}

static U64 subtractBorrow(PSGuestState *cpu,U64 a,U64 b,unsigned n) {
    unsigned borrow=(unsigned)cpu->flags&CF;
    b&=mask(n);
    U64 result=arithmetic(cpu,SUB,a,b+borrow,n,0);
    cpu->flags&=~(U64)(OF|AF|CF);
    if (a<b || (borrow && a==b)) cpu->flags|=CF;
    if ((a^b^result)&16) cpu->flags|=AF;
    if (((a^b)&(a^result))>>(8*n-1)&1) cpu->flags|=OF;
    return result;
}

// Jcc, CMOVcc and SETcc use the same four-bit condition code.
static int condition(unsigned op,unsigned f) {
    int less=!!(f&SF)!=!!(f&OF);
    int conditions[]={!!(f&OF),!!(f&CF),!!(f&ZF),!!(f&(CF|ZF)),
                      !!(f&SF),!!(f&PF),less,less || (f&ZF)};
    return conditions[(op>>1)&7]!=(int)(op&1);
}

// Observe calls from Steam into SDL. The guest executes the export itself.
// A mapping must survive both conversions before we advance to the next one.
static U64 rotateValue(PSGuestState *cpu,U64 value,unsigned bits,unsigned by,int right) {
    U64 result=right ? (value>>by)|(value<<(bits-by)) : (value<<by)|(value>>(bits-by));
    U64 carry=right ? (value>>(by-1))&1 : result&1;
    cpu->flags=(cpu->flags&~(U64)CF)|carry;
    if (by==1) {
        cpu->flags&=~(U64)OF;
        U64 high=result>>(bits-1);
        if ((high^(right ? result>>(bits-2) : carry))&1) cpu->flags|=OF;
    }
    return result;
}

enum {
    FO_SLOW=0, FO_MOV_R_RM, FO_MOV_RM_R, FO_MOVZX_R_RM8, FO_LEA,
    FO_ALU_R_RM, FO_ALU_RM_R, FO_ALU_R_IMM, FO_TEST_RR,
    FO_INC_DEC, FO_ROT_SHF, FO_NOT, FO_BSWAP, FO_JCC, FO_JMP,
    FO_MOV32_RR, FO_ADD32_RR, FO_XOR32_RR, FO_AND32_RR, FO_OR32_RR, FO_SUB32_RR, FO_ROR32_I
};

static int decodeModRM(const uint8_t *code,unsigned maxLen,unsigned pos,unsigned rex,
                       unsigned mr,PSFastOp *fo) {
    unsigned mod=mr>>6,rm=mr&7;
    if (mod==3) {
        fo->src=(uint8_t)(rm+((rex&1)<<3));
        fo->base=0xff;
        fo->idx=0xff;
        fo->disp=0;
        return (int)pos;
    }
    fo->src=0xff;
    fo->idx=0xff;
    fo->scale_w&=~3u;
    if (rm==4) {
        if (pos>=maxLen) return -1;
        unsigned sib=code[pos++],scale=sib>>6,index=((sib>>3)&7)+((rex&2)<<2),base=(sib&7)+((rex&1)<<3);
        fo->scale_w|=(uint8_t)scale;
        if (index!=4) fo->idx=(uint8_t)index;
        if (mod==0 && (base&7)==5) {
            if (pos+4>maxLen) return -1;
            fo->base=0xff;
            int32_t d; __builtin_memcpy(&d,code+pos,4); fo->disp=d;
            return (int)(pos+4);
        }
        fo->base=(uint8_t)base;
    } else if (mod==0 && rm==5) {
        if (pos+4>maxLen) return -1;
        fo->base=0x10; // RIP-relative
        int32_t d; __builtin_memcpy(&d,code+pos,4); fo->disp=d;
        return (int)(pos+4);
    } else {
        fo->base=(uint8_t)(rm+((rex&1)<<3));
    }
    if (mod==1) {
        if (pos>=maxLen) return -1;
        fo->disp=(int8_t)code[pos++];
    } else if (mod==2) {
        if (pos+4>maxLen) return -1;
        int32_t d; __builtin_memcpy(&d,code+pos,4); fo->disp=d;
        pos+=4;
    } else {
        fo->disp=0;
    }
    return (int)pos;
}

static void decodeFast(const uint8_t *code,unsigned maxLen,uint32_t tag,PSFastOp *fo) {
    *fo=(PSFastOp){.tag=tag,.kind=FO_SLOW,.src=0xff,.base=0xff,.idx=0xff};
    if (maxLen<2) return;
    unsigned pos=0,rex=0;
    if ((code[0]&0xf0)==0x40) { rex=code[0]; pos=1; if (pos>=maxLen) return; }
    unsigned op=code[pos++],n=(rex&8) ? 8 : 4;
    if (op==0x0f) { if (pos>=maxLen) return; op=0x100+code[pos++]; }
    if (op>=0x70 && op<=0x7f) {
        if (pos>=maxLen) return;
        fo->kind=FO_JCC; fo->sub=(uint8_t)(op&15); fo->disp=(int8_t)code[pos++]; fo->len=(uint8_t)pos;
        return;
    }
    if (op>=0x180 && op<=0x18f) {
        if (pos+4>maxLen) return;
        int32_t d; __builtin_memcpy(&d,code+pos,4);
        fo->kind=FO_JCC; fo->sub=(uint8_t)(op&15); fo->disp=d; fo->len=(uint8_t)(pos+4);
        return;
    }
    if (op==0xeb || op==0xe9) {
        unsigned nb=op==0xeb ? 1 : 4;
        if (pos+nb>maxLen) return;
        int32_t d=nb==1 ? (int8_t)code[pos] : 0;
        if (nb==4) __builtin_memcpy(&d,code+pos,4);
        fo->kind=FO_JMP; fo->disp=d; fo->len=(uint8_t)(pos+nb);
        return;
    }
    if (op>=0x1c8 && op<=0x1cf) {
        unsigned reg=(op&7)+((rex&1)<<3);
        if (reg==SP) return;
        fo->kind=FO_BSWAP; fo->dst=(uint8_t)reg; fo->scale_w=(uint8_t)((n==8 ? 3 : 2)<<2); fo->len=(uint8_t)pos;
        return;
    }
    if (op==0x05 || op==0x0d || op==0x25 || op==0x2d || op==0x35 || op==0x3d) {
        if (pos+4>maxLen) return;
        int32_t d; __builtin_memcpy(&d,code+pos,4);
        fo->kind=FO_ALU_R_IMM;
        fo->sub=(uint8_t)(op==0x05 ? ADD : op==0x0d ? OR : op==0x25 ? AND : op==0x35 ? XOR : SUB);
        fo->dst=AX; fo->src=(uint8_t)(op==0x3d); // src=1 means CMP (no writeback)
        fo->scale_w=(uint8_t)((n==8 ? 3 : 2)<<2); fo->disp=d; fo->len=(uint8_t)(pos+4);
        return;
    }
    if (op==0x3c) {
        if (pos>=maxLen) return;
        fo->kind=FO_ALU_R_IMM; fo->sub=SUB; fo->dst=AX; fo->src=1;
        fo->scale_w=0; fo->disp=(uint8_t)code[pos++]; fo->len=(uint8_t)pos;
        return;
    }
    if (pos>=maxLen) return;
    unsigned mr=code[pos++],group=(mr>>3)&7,r=group+((rex&4)<<1),b=(mr&7)+((rex&1)<<3);
    if (op==0x85) {
        if (mr<192) return;
        fo->kind=FO_TEST_RR; fo->dst=(uint8_t)r; fo->src=(uint8_t)b;
        fo->scale_w=(uint8_t)((n==8 ? 3 : 2)<<2); fo->len=(uint8_t)pos;
        return;
    }
    if (op==0xf7) {
        if (mr<192 || group!=2 || b==SP) return;
        fo->kind=FO_NOT; fo->dst=(uint8_t)b;
        fo->scale_w=(uint8_t)((n==8 ? 3 : 2)<<2); fo->len=(uint8_t)pos;
        return;
    }
    if (op==0xfe || op==0xff) {
        if (mr<192 || group>1 || b==SP) return;
        if (op==0xfe && !rex && b>=4) return;
        fo->kind=FO_INC_DEC; fo->sub=(uint8_t)group; fo->dst=(uint8_t)b;
        fo->scale_w=(uint8_t)((op==0xfe ? 0 : (n==8 ? 3 : 2))<<2); fo->len=(uint8_t)pos;
        return;
    }
    if (op==0xc1 || op==0xd1) {
        if (mr<192 || b==SP || (group!=0 && group!=1 && group!=4 && group!=5 && group!=7)) return;
        unsigned by=1;
        if (op==0xc1) { if (pos>=maxLen) return; by=code[pos++]&(8*n-1); }
        if (n==4 && group==1 && by>1) {
            fo->kind=FO_ROR32_I; fo->dst=(uint8_t)b; fo->disp=(int32_t)by; fo->len=(uint8_t)pos;
            return;
        }
        fo->kind=FO_ROT_SHF; fo->sub=(uint8_t)group; fo->dst=(uint8_t)b;
        fo->scale_w=(uint8_t)((n==8 ? 3 : 2)<<2); fo->disp=(int32_t)by; fo->len=(uint8_t)pos;
        return;
    }
    if (op==0x80 || op==0x83 || op==0x81) {
        if (mr<192 || (group!=0 && group!=1 && group!=4 && group!=5 && group!=6 && group!=7)) return;
        if (group!=7 && b==SP) return;
        if (op==0x80 && !rex && b>=4) return;
        int32_t imm;
        if (op==0x81) { if (pos+4>maxLen) return; __builtin_memcpy(&imm,code+pos,4); pos+=4; }
        else { if (pos>=maxLen) return; imm=(int8_t)code[pos++]; }
        fo->kind=FO_ALU_R_IMM;
        fo->sub=(uint8_t)(group==0 ? ADD : group==1 ? OR : group==4 ? AND : group==6 ? XOR : SUB);
        fo->dst=(uint8_t)b; fo->src=(uint8_t)(group==7);
        fo->scale_w=(uint8_t)((op==0x80 ? 0 : (n==8 ? 3 : 2))<<2); fo->disp=imm; fo->len=(uint8_t)pos;
        return;
    }
    if (op==0x88 || op==0x89) {
        unsigned w=op==0x88 ? 0 : (n==8 ? 3 : 2);
        if (w==0 && !rex && r>=4) return;
        fo->scale_w=(uint8_t)(w<<2);
        int end=decodeModRM(code,maxLen,pos,rex,mr,fo);
        if (end<0) return;
        if (fo->src!=0xff) {
            if (fo->src==SP || (w==0 && !rex && fo->src>=4)) return;
            if (w==2) {
                fo->kind=FO_MOV32_RR; fo->dst=fo->src; fo->src=(uint8_t)r; fo->len=(uint8_t)end;
                return;
            }
        }
        fo->kind=FO_MOV_RM_R; fo->dst=(uint8_t)r; fo->len=(uint8_t)end;
        return;
    }
    if (op==0x8b || op==0x1b6 || op==0x8d) {
        if (r==SP) return;
        if (op==0x8d && mr>=192) return;
        unsigned w=op==0x1b6 ? 0 : (n==8 ? 3 : 2);
        fo->scale_w=(uint8_t)(w<<2);
        if (op==0x1b6 && n==8) fo->scale_w|=16;
        int end=decodeModRM(code,maxLen,pos,rex,mr,fo);
        if (end<0) return;
        if (op==0x1b6 && fo->src!=0xff && !rex && fo->src>=4) return;
        if (op==0x8b && w==2 && fo->src!=0xff) {
            fo->kind=FO_MOV32_RR; fo->dst=(uint8_t)r; fo->len=(uint8_t)end;
            return;
        }
        fo->kind=op==0x8d ? FO_LEA : op==0x1b6 ? FO_MOVZX_R_RM8 : FO_MOV_R_RM;
        fo->dst=(uint8_t)r; fo->len=(uint8_t)end;
        return;
    }
    if (op==0x03 || op==0x0b || op==0x23 || op==0x2b || op==0x33 || op==0x3b) {
        if (op!=0x3b && r==SP) return;
        fo->scale_w=(uint8_t)((n==8 ? 3 : 2)<<2);
        int end=decodeModRM(code,maxLen,pos,rex,mr,fo);
        if (end<0) return;
        if (n==4 && fo->src!=0xff && op!=0x3b) {
            fo->kind=(uint8_t)(op==0x03 ? FO_ADD32_RR : op==0x33 ? FO_XOR32_RR :
                               op==0x23 ? FO_AND32_RR : op==0x0b ? FO_OR32_RR : FO_SUB32_RR);
            fo->dst=(uint8_t)r; fo->len=(uint8_t)end;
            return;
        }
        fo->kind=FO_ALU_R_RM;
        fo->sub=(uint8_t)(op==0x03 ? ADD : op==0x0b ? OR : op==0x23 ? AND : op==0x33 ? XOR : SUB);
        if (op==0x3b) fo->scale_w|=16;
        fo->dst=(uint8_t)r; fo->len=(uint8_t)end;
        return;
    }
    if (op==0x01 || op==0x09 || op==0x21 || op==0x29 || op==0x31 || op==0x39) {
        fo->scale_w=(uint8_t)((n==8 ? 3 : 2)<<2);
        int end=decodeModRM(code,maxLen,pos,rex,mr,fo);
        if (end<0) return;
        if (fo->src!=0xff && op!=0x39 && fo->src==SP) return;
        if (n==4 && fo->src!=0xff && op!=0x39) {
            fo->kind=(uint8_t)(op==0x01 ? FO_ADD32_RR : op==0x31 ? FO_XOR32_RR :
                               op==0x21 ? FO_AND32_RR : op==0x09 ? FO_OR32_RR : FO_SUB32_RR);
            fo->dst=fo->src; fo->src=(uint8_t)r; fo->len=(uint8_t)end;
            return;
        }
        fo->kind=FO_ALU_RM_R;
        fo->sub=(uint8_t)(op==0x01 ? ADD : op==0x09 ? OR : op==0x21 ? AND : op==0x31 ? XOR : SUB);
        if (op==0x39) fo->scale_w|=16; // CMP (no writeback)
        fo->dst=(uint8_t)r; fo->len=(uint8_t)end;
        return;
    }
}

static inline void flushLazyFlags(PSGuestState *cpu,unsigned *lfKind,unsigned *lfN,
                                  U64 lfA,U64 lfB,U64 lfR,unsigned *lfMod,uint8_t lfRotCF) {
    if (*lfKind) {
        unsigned kind=*lfKind-1,n=*lfN;
        U64 sign=1ULL<<(8*n-1);
        U64 flags=cpu->flags&~(U64)(CF|PF|AF|ZF|SF|OF);
        if (!lfR) flags|=ZF;
        if (lfR&sign) flags|=SF;
        if (!__builtin_parity((unsigned)lfR&255)) flags|=PF;
        if (kind==ADD || kind==SUB) {
            if (kind==ADD ? lfR<lfA : lfA<lfB) flags|=CF;
            if ((lfA^lfB^lfR)&16) flags|=AF;
            if ((kind==ADD ? ~(lfA^lfB) : (lfA^lfB))&(lfA^lfR)&sign) flags|=OF;
        }
        cpu->flags=flags;
        *lfKind=0;
    }
    if (*lfMod) {
        cpu->flags=(cpu->flags&~(U64)CF)|lfRotCF;
        *lfMod=0;
    }
}

static inline U64 fastEA(const PSFastOp *fo,const U64 *regs,U64 nextIP) {
    U64 ea=(U64)(int64_t)fo->disp;
    if (fo->base==0x10) ea+=nextIP;
    else if (fo->base!=0xff) ea+=regs[fo->base];
    if (fo->idx!=0xff) ea+=regs[fo->idx]<<(fo->scale_w&3);
    return ea;
}

static int fastRun(Machine *m,unsigned maxSteps) {
    PSGuestState *cpu=m->cpu;
    U64 *regs=cpu->regs;
    U64 ip=cpu->ip;
    const U64 area=m->area;
    const unsigned reserved=m->out->reserved;
    const uint8_t *pages=cpu->pages;
    const uint8_t *perm=cpu->permission;
    uint8_t *stack=cpu->stack;
    PSFastOp *cache=m->game->fastCache;
    const uint32_t genShift=m->fastGen<<18;
    // Cached hot heap block (e.g. the 29.4 MB steamclient64.dll read buffer)
    U64 heapLo=0,heapLen=0;
    uint8_t *heapPtr=0;
    // Lazy flags state
    unsigned lfKind=0,lfN=4,lfMod=0;
    uint8_t lfRotCF=0;
    U64 lfA=0,lfB=0,lfR=0;
    unsigned done=0;
    uint32_t curPage=0xffffffffu;
    int fault=0;
    static const void *const table[]={
        [FO_SLOW]=&&L_SLOW,
        [FO_MOV_R_RM]=&&L_MOV_R_RM,
        [FO_MOV_RM_R]=&&L_MOV_RM_R,
        [FO_MOVZX_R_RM8]=&&L_MOVZX_R_RM8,
        [FO_LEA]=&&L_LEA,
        [FO_ALU_R_RM]=&&L_ALU_R_RM,
        [FO_ALU_RM_R]=&&L_ALU_RM_R,
        [FO_ALU_R_IMM]=&&L_ALU_R_IMM,
        [FO_TEST_RR]=&&L_TEST_RR,
        [FO_INC_DEC]=&&L_INC_DEC,
        [FO_ROT_SHF]=&&L_ROT_SHF,
        [FO_NOT]=&&L_NOT,
        [FO_BSWAP]=&&L_BSWAP,
        [FO_JCC]=&&L_JCC,
        [FO_JMP]=&&L_JMP,
        [FO_MOV32_RR]=&&L_MOV32_RR,
        [FO_ADD32_RR]=&&L_ADD32_RR,
        [FO_XOR32_RR]=&&L_XOR32_RR,
        [FO_AND32_RR]=&&L_AND32_RR,
        [FO_OR32_RR]=&&L_OR32_RR,
        [FO_SUB32_RR]=&&L_SUB32_RR,
        [FO_ROR32_I]=&&L_ROR32_I,
    };
    PSFastOp *fo;
    U64 nextIP;
    unsigned width;
#define DISPATCH() do { \
        if (__builtin_expect(done>=maxSteps || ip<area || ip-area>=reserved,0)) goto leave; \
        uint32_t _off=(uint32_t)(ip-area); \
        uint32_t _pg=_off>>12; \
        if (__builtin_expect(_pg!=curPage,0)) { \
            if (!(perm[_pg]&EXEC_READ)) goto leave; \
            curPage=_pg; \
        } \
        uint32_t _tag=genShift|_off; \
        fo=cache+(_off&4095u); \
        if (__builtin_expect(fo->tag!=_tag,0)) { \
            unsigned _left=4096u-(_off&4095u); \
            if (_left<15 && _off+15<=reserved && (perm[(_off+14)>>12]&EXEC_READ)) _left=15; \
            if (_left>15) _left=15; \
            decodeFast(pages+_off,_left,_tag,fo); \
        } \
        nextIP=ip+fo->len; \
        goto *table[fo->kind]; \
    } while (0)

    DISPATCH();

    L_SLOW:
        goto leave;
    L_MOV32_RR:
        regs[fo->dst]=(uint32_t)regs[fo->src];
        ip=nextIP; ++done; DISPATCH();
    L_ADD32_RR: {
        uint32_t a=(uint32_t)regs[fo->dst],b=(uint32_t)regs[fo->src],r=a+b;
        regs[fo->dst]=r;
        lfKind=ADD+1; lfN=4; lfA=a; lfB=b; lfR=r; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_XOR32_RR: {
        uint32_t a=(uint32_t)regs[fo->dst],b=(uint32_t)regs[fo->src],r=a^b;
        regs[fo->dst]=r;
        lfKind=XOR+1; lfN=4; lfA=a; lfB=b; lfR=r; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_AND32_RR: {
        uint32_t a=(uint32_t)regs[fo->dst],b=(uint32_t)regs[fo->src],r=a&b;
        regs[fo->dst]=r;
        lfKind=AND+1; lfN=4; lfA=a; lfB=b; lfR=r; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_OR32_RR: {
        uint32_t a=(uint32_t)regs[fo->dst],b=(uint32_t)regs[fo->src],r=a|b;
        regs[fo->dst]=r;
        lfKind=OR+1; lfN=4; lfA=a; lfB=b; lfR=r; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_SUB32_RR: {
        uint32_t a=(uint32_t)regs[fo->dst],b=(uint32_t)regs[fo->src],r=a-b;
        regs[fo->dst]=r;
        lfKind=SUB+1; lfN=4; lfA=a; lfB=b; lfR=r; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_ROR32_I: {
        unsigned by=(unsigned)fo->disp;
        uint32_t v=(uint32_t)regs[fo->dst];
        uint32_t r=(v>>by)|(v<<(32-by));
        regs[fo->dst]=r;
        lfRotCF=(uint8_t)((v>>(by-1))&1);
        lfMod=1;
        ip=nextIP; ++done; DISPATCH();
    }
    L_JMP:
        ip=nextIP+(U64)(int64_t)fo->disp;
        ++done; DISPATCH();
    L_JCC: {
        unsigned cc=fo->sub;
        int taken;
        if ((cc==4 || cc==5) && lfKind) {
            taken=(cc==4) ? (lfR==0) : (lfR!=0);
        } else {
            flushLazyFlags(cpu,&lfKind,&lfN,lfA,lfB,lfR,&lfMod,lfRotCF);
            taken=condition(0x70u+cc,(unsigned)cpu->flags);
        }
        ip=taken ? nextIP+(U64)(int64_t)fo->disp : nextIP;
        ++done; DISPATCH();
    }
    L_LEA: {
        unsigned wcode=(fo->scale_w>>2)&3;
        regs[fo->dst]=wcode==3 ? fastEA(fo,regs,nextIP) : (uint32_t)fastEA(fo,regs,nextIP);
        ip=nextIP; ++done; DISPATCH();
    }
    L_MOV_R_RM: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==3 ? 8u : 4u;
        U64 val;
        if (fo->src!=0xff) {
            val=regs[fo->src];
        } else {
            U64 ea=fastEA(fo,regs,nextIP);
            uint8_t *ptr=0;
            if (ea>=STACK_BASE && ea-STACK_BASE<=PS_ENTRY_STACK-width) ptr=stack+(ea-STACK_BASE);
            else if (heapLen>=width && ea>=heapLo && ea-heapLo<=heapLen-width) ptr=heapPtr+(ea-heapLo);
            else {
                ptr=guestData(m,ea,width,0);
                if (ptr && range(ea,processData(m),processCapacity(m),width)) {
                    unsigned bi=blockIndex(m,ea);
                    if (bi<m->out->blocks) {
                        PSHeapBlock *blk=processBlocks(m)+bi;
                        heapLo=processData(m)+blk->offset;
                        heapLen=blk->size;
                        heapPtr=m->game->heap+blk->offset;
                    }
                }
            }
            if (ptr) {
                if (width==4) { uint32_t v; __builtin_memcpy(&v,ptr,4); val=v; }
                else { __builtin_memcpy(&val,ptr,8); }
            } else {
                if (!load(m,ea,width,&val)) { fault=1; goto leave; }
            }
        }
        regs[fo->dst]=width==8 ? val : (uint32_t)val;
        ip=nextIP; ++done; DISPATCH();
    }
    L_MOVZX_R_RM8: {
        U64 val;
        if (fo->src!=0xff) {
            val=(uint8_t)regs[fo->src];
        } else {
            U64 ea=fastEA(fo,regs,nextIP);
            uint8_t *ptr=0;
            if (ea>=STACK_BASE && ea-STACK_BASE<=PS_ENTRY_STACK-1) ptr=stack+(ea-STACK_BASE);
            else if (ea>=heapLo && ea-heapLo<heapLen) ptr=heapPtr+(ea-heapLo);
            else {
                ptr=guestData(m,ea,1,0);
                if (ptr && range(ea,processData(m),processCapacity(m),1)) {
                    unsigned bi=blockIndex(m,ea);
                    if (bi<m->out->blocks) {
                        PSHeapBlock *blk=processBlocks(m)+bi;
                        heapLo=processData(m)+blk->offset;
                        heapLen=blk->size;
                        heapPtr=m->game->heap+blk->offset;
                    }
                }
            }
            if (ptr) val=*ptr;
            else if (!load(m,ea,1,&val)) { fault=1; goto leave; }
        }
        regs[fo->dst]=(uint8_t)val;
        ip=nextIP; ++done; DISPATCH();
    }
    L_MOV_RM_R: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==2 ? 4u : wcode==3 ? 8u : 1u;
        U64 val=regs[fo->dst];
        if (fo->src!=0xff) {
            if (width==8) regs[fo->src]=val;
            else if (width==4) regs[fo->src]=(uint32_t)val;
            else regs[fo->src]=(regs[fo->src]&~0xffULL)|(val&0xffULL);
        } else {
            U64 ea=fastEA(fo,regs,nextIP);
            uint8_t *ptr=0;
            if (ea>=STACK_BASE && ea-STACK_BASE<=PS_ENTRY_STACK-width) ptr=stack+(ea-STACK_BASE);
            else if (heapLen>=width && ea>=heapLo && ea-heapLo<=heapLen-width) ptr=heapPtr+(ea-heapLo);
            else {
                ptr=guestData(m,ea,width,1);
                if (ptr && range(ea,processData(m),processCapacity(m),width)) {
                    unsigned bi=blockIndex(m,ea);
                    if (bi<m->out->blocks) {
                        PSHeapBlock *blk=processBlocks(m)+bi;
                        heapLo=processData(m)+blk->offset;
                        heapLen=blk->size;
                        heapPtr=m->game->heap+blk->offset;
                    }
                }
            }
            if (!ptr) { fault=1; stop(m,PS_ENTRY_WRITE); goto leave; }
            if (width==4) { uint32_t v=(uint32_t)val; __builtin_memcpy(ptr,&v,4); }
            else if (width==8) { __builtin_memcpy(ptr,&val,8); }
            else { *ptr=(uint8_t)val; }
        }
        ip=nextIP; ++done; DISPATCH();
    }
    L_ALU_R_RM: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==3 ? 8u : 4u;
        U64 rhs;
        if (fo->src!=0xff) {
            rhs=regs[fo->src];
        } else {
            U64 ea=fastEA(fo,regs,nextIP);
            uint8_t *ptr=0;
            if (ea>=STACK_BASE && ea-STACK_BASE<=PS_ENTRY_STACK-width) ptr=stack+(ea-STACK_BASE);
            else if (heapLen>=width && ea>=heapLo && ea-heapLo<=heapLen-width) ptr=heapPtr+(ea-heapLo);
            else {
                ptr=guestData(m,ea,width,0);
                if (ptr && range(ea,processData(m),processCapacity(m),width)) {
                    unsigned bi=blockIndex(m,ea);
                    if (bi<m->out->blocks) {
                        PSHeapBlock *blk=processBlocks(m)+bi;
                        heapLo=processData(m)+blk->offset;
                        heapLen=blk->size;
                        heapPtr=m->game->heap+blk->offset;
                    }
                }
            }
            if (ptr) {
                if (width==4) { uint32_t v; __builtin_memcpy(&v,ptr,4); rhs=v; }
                else { __builtin_memcpy(&rhs,ptr,8); }
            } else if (!load(m,ea,width,&rhs)) { fault=1; goto leave; }
        }
        U64 a=width==8 ? regs[fo->dst] : (uint32_t)regs[fo->dst];
        U64 b=width==8 ? rhs : (uint32_t)rhs;
        unsigned opk=fo->sub;
        U64 res=opk==ADD ? a+b : opk==SUB ? a-b : opk==AND ? a&b : opk==OR ? a|b : a^b;
        if (width==4) res=(uint32_t)res;
        if (!(fo->scale_w&16)) regs[fo->dst]=res;
        lfKind=opk+1; lfN=width; lfA=a; lfB=b; lfR=res; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_ALU_RM_R: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==3 ? 8u : 4u;
        U64 rhs=width==8 ? regs[fo->dst] : (uint32_t)regs[fo->dst];
        unsigned opk=fo->sub;
        int isCmp=(fo->scale_w&16)!=0;
        if (fo->src!=0xff) {
            U64 a=width==8 ? regs[fo->src] : (uint32_t)regs[fo->src];
            U64 res=opk==ADD ? a+rhs : opk==SUB ? a-rhs : opk==AND ? a&rhs : opk==OR ? a|rhs : a^rhs;
            if (width==4) res=(uint32_t)res;
            if (!isCmp) regs[fo->src]=res;
            lfKind=opk+1; lfN=width; lfA=a; lfB=rhs; lfR=res; lfMod=0;
        } else {
            U64 ea=fastEA(fo,regs,nextIP);
            uint8_t *ptr=0;
            if (ea>=STACK_BASE && ea-STACK_BASE<=PS_ENTRY_STACK-width) ptr=stack+(ea-STACK_BASE);
            else if (heapLen>=width && ea>=heapLo && ea-heapLo<=heapLen-width) ptr=heapPtr+(ea-heapLo);
            else ptr=guestData(m,ea,width,!isCmp);
            U64 a;
            if (ptr) {
                if (width==4) { uint32_t v; __builtin_memcpy(&v,ptr,4); a=v; }
                else { __builtin_memcpy(&a,ptr,8); }
            } else if (isCmp) {
                if (!load(m,ea,width,&a)) { fault=1; goto leave; }
                if (width==4) a=(uint32_t)a;
            } else { fault=1; stop(m,PS_ENTRY_WRITE); goto leave; }
            U64 res=opk==ADD ? a+rhs : opk==SUB ? a-rhs : opk==AND ? a&rhs : opk==OR ? a|rhs : a^rhs;
            if (width==4) res=(uint32_t)res;
            if (!isCmp) {
                if (width==4) { uint32_t v=(uint32_t)res; __builtin_memcpy(ptr,&v,4); }
                else { __builtin_memcpy(ptr,&res,8); }
            }
            lfKind=opk+1; lfN=width; lfA=a; lfB=rhs; lfR=res; lfMod=0;
        }
        ip=nextIP; ++done; DISPATCH();
    }
    L_ALU_R_IMM: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==2 ? 4u : wcode==3 ? 8u : 1u;
        U64 lim=width==8 ? UINT64_MAX : width==4 ? 0xffffffffULL : 0xffULL;
        U64 a=regs[fo->dst]&lim;
        U64 b=((U64)(int64_t)fo->disp)&lim;
        unsigned opk=fo->sub;
        U64 res=(opk==ADD ? a+b : opk==SUB ? a-b : opk==AND ? a&b : opk==OR ? a|b : a^b)&lim;
        if (!fo->src) {
            if (width==1) regs[fo->dst]=(regs[fo->dst]&~0xffULL)|res;
            else regs[fo->dst]=res;
        }
        lfKind=opk+1; lfN=width; lfA=a; lfB=b; lfR=res; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_TEST_RR: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==3 ? 8u : 4u;
        U64 a=width==8 ? regs[fo->dst] : (uint32_t)regs[fo->dst];
        U64 b=width==8 ? regs[fo->src] : (uint32_t)regs[fo->src];
        lfKind=AND+1; lfN=width; lfA=a; lfB=b; lfR=a&b; lfMod=0;
        ip=nextIP; ++done; DISPATCH();
    }
    L_INC_DEC: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==2 ? 4u : wcode==3 ? 8u : 1u;
        flushLazyFlags(cpu,&lfKind,&lfN,lfA,lfB,lfR,&lfMod,lfRotCF);
        U64 lim=width==8 ? UINT64_MAX : width==4 ? 0xffffffffULL : 0xffULL;
        U64 val=regs[fo->dst]&lim;
        U64 res=arithmetic(cpu,fo->sub ? SUB : ADD,val,1,width,1);
        if (width==1) regs[fo->dst]=(regs[fo->dst]&~0xffULL)|res;
        else regs[fo->dst]=res;
        ip=nextIP; ++done; DISPATCH();
    }
    L_ROT_SHF: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==3 ? 8u : 4u;
        unsigned by=(unsigned)fo->disp;
        if (by) {
            unsigned bits=8*width;
            U64 val=width==8 ? regs[fo->dst] : (uint32_t)regs[fo->dst];
            if (fo->sub<2) {
                U64 res=fo->sub ? (val>>by)|(val<<(bits-by)) : (val<<by)|(val>>(bits-by));
                if (width==4) res=(uint32_t)res;
                regs[fo->dst]=res;
                uint8_t carry=(uint8_t)(fo->sub ? (val>>(by-1))&1 : res&1);
                if (by==1) {
                    flushLazyFlags(cpu,&lfKind,&lfN,lfA,lfB,lfR,&lfMod,lfRotCF);
                    cpu->flags=(cpu->flags&~(U64)(CF|OF))|carry;
                    U64 high=res>>(bits-1);
                    if ((high^(fo->sub ? res>>(bits-2) : carry))&1) cpu->flags|=OF;
                } else {
                    lfRotCF=carry;
                    lfMod=1;
                }
            } else {
                U64 res=fo->sub==4 ? (val<<by) : (val>>by);
                if (fo->sub==7 && (val>>(bits-1))) res|=UINT64_MAX<<(bits-by);
                if (width==4) res=(uint32_t)res;
                regs[fo->dst]=res;
                flushLazyFlags(cpu,&lfKind,&lfN,lfA,lfB,lfR,&lfMod,lfRotCF);
                arithmetic(cpu,AND,res,width==8 ? UINT64_MAX : 0xffffffffULL,width,0);
                if (by==1 && (((val^res)>>(bits-1))&1)) cpu->flags|=OF;
                if ((val>>(fo->sub==4 ? bits-by : by-1))&1) cpu->flags|=CF;
            }
        }
        ip=nextIP; ++done; DISPATCH();
    }
    L_NOT: {
        unsigned wcode=(fo->scale_w>>2)&3;
        regs[fo->dst]=wcode==3 ? ~regs[fo->dst] : (uint32_t)~regs[fo->dst];
        ip=nextIP; ++done; DISPATCH();
    }
    L_BSWAP: {
        unsigned wcode=(fo->scale_w>>2)&3;
        regs[fo->dst]=wcode==3 ? __builtin_bswap64(regs[fo->dst]) : (U64)__builtin_bswap32((uint32_t)regs[fo->dst]);
        ip=nextIP; ++done; DISPATCH();
    }
#undef DISPATCH
leave:
    flushLazyFlags(cpu,&lfKind,&lfN,lfA,lfB,lfR,&lfMod,lfRotCF);
    cpu->ip=ip;
    m->out->steps+=done;
    m->out->pageSteps+=done;
    return fault ? -1 : (int)done;
}


static int step(Machine *m) {
    Decoder d;
    if (!fetch(m,&d)) return 0;
    PSGuestState *cpu=m->cpu;
    U64 *regs=cpu->regs,ip=cpu->ip;
    unsigned op=(unsigned)take(&d,1),gs=op==0x65;
    if (gs) op=(unsigned)take(&d,1);
    unsigned address32=op==0x67;
    if (address32) op=(unsigned)take(&d,1);
    // Legacy prediction hints are inert on conditional branches only.
    unsigned hint=op==0x3e || op==0x2e;
    if (hint) op=(unsigned)take(&d,1);
    unsigned locked=op==0xf0,repeat=op==0xf2 ? 2 : op==0xf3;
    if (locked || repeat) op=(unsigned)take(&d,1);
    unsigned word=op==0x66;
    unsigned prefixes=0;
    while (op==0x66 && d.pos<15) { prefixes++; op=(unsigned)take(&d,1); }
    if (word && !locked && !repeat && op==0xf0) { locked=1; op=(unsigned)take(&d,1); }
    if (word && !repeat && op==0xf3) { repeat=1; op=(unsigned)take(&d,1); }
    // Some Windows context switches use two REX prefixes. The last wins.
    while ((op&0xf0)==0x40 && d.pos<15) {
        d.rex=op;
        op=(unsigned)take(&d,1);
    }
    unsigned n=(d.rex&8) ? 8 : word ? 2 : 4;
    if (op==0x0f) op=0x100+(unsigned)take(&d,1);
    if (repeat==1 && op==0x11e && take(&d,1)==0xfa) { // ENDBR64 in a guest without CET
        cpu->ip=ip+d.pos;
        return 1;
    }
    if (repeat==1 && op==0xc3) repeat=0;
    m->out->opcode=op;
    if (hint && !((op>=0x70 && op<=0x7f) || (op>=0x180 && op<=0x18f))) return stop(m,PS_ENTRY_OPCODE);
    if (address32 && op!=0x8d && op!=0xf7 && op!=0xc1 && op!=0x89) return stop(m,PS_ENTRY_OPCODE);
    if (gs && op!=0x8b) return stop(m,PS_ENTRY_OPCODE);
    int vector=op==0x12d || op==0x12e || op==0x151 || op==0x15b || op==0x15d || op==0x15f || op==0x162 || op==0x114 ||
               op==0x154 || op==0x155 || (word && op==0x156) || op==0x1db || op==0x1df || op==0x1eb || op==0x1ef ||
               op==0x1d4 || op==0x1fe || op==0x1fa || op==0x1fb || op==0x172 ||
               op==0x12c || op==0x12f || op==0x1e6 || op==0x15a || op==0x159 || op==0x158 || op==0x15c ||
               op==0x110 || op==0x111 || op==0x112 || op==0x113 || op==0x116 || op==0x117 || op==0x128 || op==0x129 ||
               op==0x160 || op==0x16c || op==0x16e || op==0x16f || op==0x17f || op==0x1d6 ||
               op==0x1c5 || op==0x170 || op==0x173 || op==0x174 || op==0x175 || op==0x176 || op==0x1d7 || op==0x12a || op==0x15e || op==0x17e;
    if (prefixes>1 && op!=0x11f && op!=0x90) return stop(m,PS_ENTRY_OPCODE);
    if (word && !vector && (op<0x140 || op>0x14f) && op!=0x157 && op!=0x03 && op!=0x31 && op!=0x33 && op!=0x0b && op!=0x2b && op!=0x85 && op!=0x89 && op!=0x8b && op!=0x39 &&
        op!=0x81 && op!=0x83 && op!=0xc7 && op!=0xf7 && op!=0xab && op!=0x11f && op!=0x90 &&
        op!=0xc1 && op!=0x3b && op!=0x1b && op!=0x1ba && op!=0x1b1 && op!=0xff && op!=0xd3 && op!=0x21 && op!=0x23 && (op<0xb8 || op>0xbf))
        return stop(m,PS_ENTRY_OPCODE);
    if (locked && op!=0x1b1 && op!=0x1b0 &&
        (word || (op!=0xff && op!=0x1c1 && op!=0x09 && op!=0x01 && op!=0x83 && op!=0x81)))
        return stop(m,PS_ENTRY_OPCODE);
    if (repeat && !vector && !(op==0xae && repeat==2) && ((op!=0xab && op!=0xaa && op!=0xa5) || repeat!=1)) return stop(m,PS_ENTRY_OPCODE);

    if (op>=0x1c8 && op<=0x1cf) {
        unsigned r=(op&7)|((d.rex&1)<<3);
        regs[r]=n==8 ? __builtin_bswap64(regs[r]) : __builtin_bswap32((unsigned)regs[r]);
    } else if (op==0x99 && n!=2) { // CDQ / CQO
        regs[DX]=(regs[AX]>>(n*8-1))&1 ? mask(n) : 0;
    } else if (op==0x98 && n==8) {
        regs[AX]=extend(regs[AX],4);
    } else if (op==0xa8 || op==0xa9 || op==0x0c || op==0x24 || op==0x34 || op==0x2c) {
        U64 immediate=op==0xa9 ? extend(take(&d,4),4) : take(&d,1);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        U64 value=arithmetic(cpu,op==0x0c ? OR : op==0x34 ? XOR : op==0x2c ? SUB : AND,regs[AX],immediate,op==0xa9 ? n : 1,0);
        if (op==0x0c || op==0x24 || op==0x34 || op==0x2c) writeReg(regs,AX,1,d.rex,value);
    } else if (op==0x1ae) {
        unsigned byte=(unsigned)take(&d,1);
        if (byte!=0xe8) { // LDMXCSR/STMXCSR. No sticky exception reporting.
            Operand rm=operand(&d,byte,regs);
            if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
            unsigned kind=(byte>>3)&7;
            if (rm.reg>=0 || (kind!=2 && kind!=3)) return stop(m,PS_ENTRY_OPCODE);
            if (rm.relative) rm.address+=ip+d.pos;
            if (kind==2) {
                U64 state;
                if (!load(m,rm.address,4,&state)) return 0;
                if (state>65535 || (state&0x1f80)!=0x1f80) return stop(m,PS_ENTRY_ARGUMENT);
                m->mxcsr=(unsigned)state;
            } else if (!store(m,rm.address,4,m->mxcsr ? m->mxcsr : 0x1f80)) return 0;
        } else if (d.rex) return stop(m,PS_ENTRY_OPCODE); // LFENCE
    } else if (op==0x90 && !(d.rex&1)) {
        // NOP
    } else if (op==0x1a2) {
        // A virtual CPU with a private vendor ID. Do not promise SIMD or
        // other instruction sets the interpreter cannot dispatch.
        unsigned leaf=(unsigned)regs[AX];
        regs[AX]=regs[3]=regs[CX]=regs[DX]=0;
        if (!leaf) {
            regs[AX]=1;
            regs[3]=0x6b616550; // Peak
            regs[DX]=0x6c756f53; // Soul
            regs[CX]=0x55504373; // sCPU
        }
        m->out->cpuIds++;
    } else if (op==0xae && repeat==2) { // REPNE SCASB, often starts at RCX = -1.
        if (cpu->flags&1024) return stop(m,PS_ENTRY_OPCODE);
        for (unsigned i=0;regs[CX];i++) {
            U64 byte;
            if (i>=PS_ENTRY_DATA) return stop(m,PS_ENTRY_LIMIT);
            if (!load(m,regs[7],1,&byte)) return 0;
            arithmetic(cpu,SUB,regs[AX],byte,1,0);
            ++regs[7];
            --regs[CX];
            if (cpu->flags&ZF) break;
        }
    } else if (op==0xa5 && repeat && n==8) { // Forward REP MOVSQ
        if (cpu->flags&1024 || regs[CX]>PS_ENTRY_DATA/8) return stop(m,PS_ENTRY_OPCODE);
        unsigned length=(unsigned)regs[CX]*8;
        if (length && !guestData(m,regs[6],length,0)) return stop(m,PS_ENTRY_READ);
        if (length && !writable(m,regs[7],length)) return stop(m,PS_ENTRY_WRITE);
        while (regs[CX]) {
            U64 qword;
            if (!load(m,regs[6],8,&qword) || !store(m,regs[7],8,qword)) return 0;
            regs[6]+=8;
            regs[7]+=8;
            --regs[CX];
        }
    } else if ((op==0xaa || op==0xab) && repeat) { // REP STOSB/W/D/Q
        if (op==0xaa) n=1;
        if (cpu->flags&1024 || regs[CX]>PS_ENTRY_DATA/n) return stop(m,PS_ENTRY_OPCODE);
        unsigned length=(unsigned)regs[CX]*n;
        if (length && !writable(m,regs[7],length)) return stop(m,PS_ENTRY_WRITE);
        while (regs[CX]) {
            if (!store(m,regs[7],n,regs[AX])) return 0;
            regs[7]+=n;
            regs[CX]--;
        }
    } else if (op==0xc3 || op==0xc2 || (op>=0x58 && op<=0x5f)) {
        if (op==0xc2 && take(&d,2)) return stop(m,PS_ENTRY_OPCODE);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        U64 value;
        if (!range(regs[SP],stackBase(m),stackBytes(m),8) ||
            !load(m,regs[SP],8,&value)) return stop(m,PS_ENTRY_READ);
        regs[SP]+=8;
        if (op==0xc3 || op==0xc2) {
            cpu->ip=value;
            return 1;
        }
        regs[(op&7)+((d.rex&1)<<3)]=value;
    } else if (op>=0xb0 && op<=0xb7) {
        U64 value=take(&d,1);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        writeReg(regs,(op&7)+((d.rex&1)<<3),1,d.rex,value);
    } else if (op>=0x50 && op<=0x57) {
        if (!push(m,regs[(op&7)+((d.rex&1)<<3)])) return 0;
    } else if (op==0x6a || op==0x68) {
        if (word) return stop(m,PS_ENTRY_OPCODE);
        unsigned bytes=op==0x6a ? 1 : 4;
        U64 imm=extend(take(&d,bytes),bytes);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        if (!push(m,imm)) return 0;
    } else if (op>=0xb8 && op<=0xbf) {
        U64 value=take(&d,n);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        writeReg(regs,(op&7)+((d.rex&1)<<3),n,d.rex,value);
    } else if (op==0x04 || op==0x3c) {
        U64 imm=take(&d,1);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        U64 result=arithmetic(cpu,op==0x04 ? ADD : SUB,regs[AX],imm,1,0);
        if (op==0x04) writeReg(regs,AX,1,d.rex,result);
    } else if (op==0x05 || op==0x0d || op==0x25 || op==0x35 || op==0x2d || op==0x3d) {
        U64 imm=extend(take(&d,4),4);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        unsigned kind=op==0x05 ? ADD : op==0x0d ? OR : op==0x25 ? AND : op==0x35 ? XOR : SUB;
        U64 result=arithmetic(cpu,kind,regs[AX],imm,n,0);
        if (op!=0x3d) writeReg(regs,AX,n,d.rex,result);
    } else if (op==0xe8 || op==0xe9 || op==0xeb ||
               (op>=0x70 && op<=0x7f) || (op>=0x180 && op<=0x18f)) {
        unsigned bytes=(op==0xeb || op<0x80) ? 1 : 4;
        U64 displacement=extend(take(&d,bytes),bytes);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        if (op==0xe8) {
            if (!push(m,ip+d.pos)) return 0;
            m->out->calls++;
        }
        int taken=(op>=0xe8 && op<=0xeb) || condition(op,(unsigned)cpu->flags);
        cpu->ip=ip+d.pos+(taken ? displacement : 0);
        return 1;
    } else {
        unsigned mr=(unsigned)take(&d,1),group=(mr>>3)&7;
        // 67 is inert on register forms. Do not silently use 64-bit addresses for memory operands.
        if (address32 && op!=0x8d && mr<0xc0) return stop(m,PS_ENTRY_OPCODE);
        unsigned r=group+((d.rex&4)<<1);
        Operand rm=operand(&d,mr,regs);
        unsigned size=op==0x88 || op==0x8a || op==0x80 || op==0x84 || op==0xc6 || op==0x38 ||
                      op==0x22 || op==0x32 || op==0x2a || op==0xf6 || op==0x0a || op==0x3a ||
                      op==0x20 || op==0x30 || op==0x08 || op==0x1a || op==0x1b0 || op==0 || op==2 || op==0x28 ? 1 : n;
        if (locked && ((op==0xff && group>1) || ((op==0x83 || op==0x81) && group!=0 && group!=1 && group!=4) || rm.reg>=0))
            return stop(m,PS_ENTRY_OPCODE);
        U64 imm=0;
        if (op==0x1c5 || op==0x170 || op==0x172 || op==0x173 || op==0x1a4 || op==0x1ac || op==0xc0) imm=take(&d,1);
        if (op==0x80 || op==0x1ba || op==0x83 || op==0x6b || op==0xc6 || op==0xc1) imm=extend(take(&d,1),1);
        if ((op==0xf6 || op==0xf7) && !group) imm=extend(take(&d,size==8 ? 4 : size),size==8 ? 4 : size);
        if (op==0x81 || op==0xc7 || op==0x69) imm=extend(take(&d,word ? 2 : 4),word ? 2 : 4);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        if (rm.relative) rm.address+=ip+d.pos;
        if (gs) {
            if (rm.reg>=0) return stop(m,PS_ENTRY_OPCODE);
            rm.address+=TEB_BASE;
        }
        U64 value,reg=readReg(regs,r,size,d.rex);
        if (op==0x118) { // PREFETCHh is a hint. Never dereference a guest address on the host.
            if (rm.reg>=0 || group>3) return stop(m,PS_ENTRY_OPCODE);
        } else if (op==0x172) { // PSRAD xmm, imm8
            if (!word || repeat || group!=4 || rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
            int32_t lanes[4];
            __builtin_memcpy(lanes,cpu->xmm[rm.reg],16);
            for (unsigned i=0;i<4;i++) lanes[i]>>=imm<32 ? imm : 31;
            __builtin_memcpy(cpu->xmm[rm.reg],lanes,16);
        } else if (op==0x173 && (group==2 || group==6)) { // PSRLQ / PSLLQ
            if (!word || repeat || rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
            U64 *v=cpu->xmm[rm.reg];
            for (unsigned i=0;i<2;i++) v[i]=imm>=64 ? 0 : group==2 ? v[i]>>imm : v[i]<<imm;
        } else if (op==0x173) { // PSRLDQ / PSLLDQ xmm, imm8
            if (!word || repeat || (group!=3 && group!=7) || rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
            uint8_t *p=(uint8_t *)cpu->xmm[rm.reg];
            if (group==3) {
                for (unsigned j=0;j<16;j++) p[j]=j+imm<16 ? p[j+imm] : 0;
            } else {
                for (unsigned j=16;j>0;j--) p[j-1]=j>imm ? p[j-1-imm] : 0;
            }
        } else if (vector) {
            if (!vectorOp(m,op,word,repeat,d.rex,r,rm,(unsigned)imm)) return 0;
        } else switch (op) {
        case 0x1b0: case 0x1b1:
            if (!compareExchange(m,rm,size,d.rex,reg)) return 0;
            break;
        case 0x156: // ORPS
            if (rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
            cpu->xmm[r][0]|=cpu->xmm[rm.reg][0];
            cpu->xmm[r][1]|=cpu->xmm[rm.reg][1];
            break;
        case 0x1bc: case 0x1bd: // BSF / BSR
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            if (!value) cpu->flags|=ZF;
            else {
                cpu->flags&=~(U64)ZF;
                writeReg(regs,r,n,d.rex,op==0x1bc ? __builtin_ctzll(value) : 63-__builtin_clzll(value));
            }
            break;
        case 0x0a: case 0x3a:
            if (!readOperand(m,rm,1,d.rex,&value)) return 0;
            if (op==0x3a) arithmetic(cpu,SUB,reg,value,1,0);
            else writeReg(regs,r,1,d.rex,arithmetic(cpu,OR,reg,value,1,0));
            break;
        case 0x157: // XORPS / XORPD, register source
            if (rm.reg<0) return stop(m,PS_ENTRY_OPCODE);
            cpu->xmm[r][0]^=cpu->xmm[rm.reg][0];
            cpu->xmm[r][1]^=cpu->xmm[rm.reg][1];
            break;
        case 0xd9: // FNSTCW / FLDCW. Zero-initialized threads use the Windows x64 control word.
            if (rm.reg>=0 || (group!=5 && group!=7)) return stop(m,PS_ENTRY_OPCODE);
            if (group==5) {
                if (!load(m,rm.address,2,&value)) return 0;
                m->x87=0x10000u|(unsigned)value;
            } else if (!store(m,rm.address,2,m->x87 ? m->x87&65535 : 0x027f)) return 0;
            break;
        case 0x10d: // PREFETCHW is a hint, with no architecturally visible load.
            if (group!=1 || rm.reg>=0) return stop(m,PS_ENTRY_OPCODE);
            break;
        case 0x11f:
            if (group) return stop(m,PS_ENTRY_OPCODE);
            break;
        case 0x8d: // LEA
            if (rm.reg>=0) return stop(m,PS_ENTRY_OPCODE);
            writeReg(regs,r,n,d.rex,address32 ? (uint32_t)rm.address : rm.address);
            break;
        case 0x88: case 0x89: case 0xc6: case 0xc7: {
            int immediate=op==0xc6 || op==0xc7;
            if (immediate && group) return stop(m,PS_ENTRY_OPCODE);
            if (!writeOperand(m,rm,size,d.rex,immediate ? imm : reg)) return 0;
            break;
        }
        case 0x8a:
            if (!readOperand(m,rm,1,d.rex,&value)) return 0;
            writeReg(regs,r,1,d.rex,value);
            break;
        case 0x8b: case 0x1b6: case 0x1b7: case 0x1be: case 0x1bf: case 0x63: {
            unsigned width=op==0x8b ? n : op==0x63 ? 4 : (op==0x1b7 || op==0x1bf) ? 2 : 1;
            if (!readOperand(m,rm,width,d.rex,&value)) return 0;
            writeReg(regs,r,n,d.rex,op==0x1be || op==0x1bf || op==0x63 ? extend(value,width) : value);
            break;
        }
        case 0xd0: case 0xd1: case 0xc0: case 0xc1: case 0xd2: case 0xd3: {
            if (op==0xc0 && (imm&31)>=8) return stop(m,PS_ENTRY_OPCODE);
            if (op==0xd2 && (regs[CX]&31)>=8) return stop(m,PS_ENTRY_OPCODE);
            if (op==0xd0 || op==0xc0 || op==0xd2) n=1;
            if (n==2 && ((op==0xd3 ? regs[CX] : imm)&16)) return stop(m,PS_ENTRY_OPCODE);
            if (group!=0 && group!=1 && group!=4 && group!=5 && group!=7) return stop(m,PS_ENTRY_OPCODE);
            unsigned bits=8*n,by=(op==0xd0 || op==0xd1) ? 1 : (unsigned)(op==0xd3 || op==0xd2 ? regs[CX] : imm)&(bits-1);
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            if (!by) break;
            if (group<2) {
                if (!writeOperand(m,rm,n,d.rex,rotateValue(cpu,value,bits,by,group))) return 0;
                break;
            }
            U64 shifted=group==4 ? value<<by : value>>by;
            if (group==7 && (value>>(bits-1))) shifted|=UINT64_MAX<<(bits-by);
            arithmetic(cpu,AND,shifted,mask(n),n,0);
            if (by==1 && ((value^shifted)>>(bits-1)&1)) cpu->flags|=OF;
            if ((value>>(group==4 ? bits-by : by-1))&1) cpu->flags|=CF;
            if (!writeOperand(m,rm,n,d.rex,shifted)) return 0;
            break;
        }
        case 0x00: case 0x02: case 0x20: case 0x28:
            if (!readOperand(m,rm,1,d.rex,&value)) return 0;
            if (op==2) writeReg(regs,r,1,d.rex,arithmetic(cpu,ADD,reg,value,1,0));
            else if (!writeOperand(m,rm,1,d.rex,arithmetic(cpu,op==0x28 ? SUB : op==0x20 ? AND : ADD,value,reg,1,0))) return 0;
            break;
        case 0x01: case 0x21: case 0x29: case 0x22: case 0x2a: case 0x32: case 0x38: case 0x1c1:
            if (!readOperand(m,rm,size,d.rex,&value)) return 0;
            if (op==0x38) arithmetic(cpu,SUB,value,reg,1,0);
            else if (op==0x22 || op==0x2a || op==0x32)
                writeReg(regs,r,1,d.rex,arithmetic(cpu,op==0x22 ? AND : op==0x2a ? SUB : XOR,reg,value,1,0));
            else {
                U64 result=arithmetic(cpu,op==0x21 ? AND : op==0x29 ? SUB : ADD,value,reg,n,0);
                if (op==0x1c1) writeReg(regs,r,n,d.rex,value);
                if (!writeOperand(m,rm,n,d.rex,result)) return 0;
            }
            break;
        case 0x1a4: case 0x1ac: { // SHLD or SHRD r/m32 or r/m64, reg, imm8
            unsigned bits=8*n,by=(unsigned)imm&(bits-1);
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            if (!by) break;
            int left=op==0x1a4;
            U64 shifted=left ? (value<<by)|(reg>>(bits-by)) : (value>>by)|(reg<<(bits-by));
            arithmetic(cpu,AND,shifted,mask(n),n,0);
            if ((value>>(left ? bits-by : by-1))&1) cpu->flags|=CF;
            if (by==1 && ((value^shifted)>>(bits-1)&1)) cpu->flags|=OF;
            if (!writeOperand(m,rm,n,d.rex,shifted)) return 0;
            break;
        }
        case 0x19: // SBB r/m32 or r/m64, register
            if (!readOperand(m,rm,n,d.rex,&value) ||
                !writeOperand(m,rm,n,d.rex,subtractBorrow(cpu,value,reg,n))) return 0;
            break;
        case 0x13: case 0x11:
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            if (op==0x13) writeReg(regs,r,n,d.rex,addCarry(cpu,reg,value,n));
            else if (!writeOperand(m,rm,n,d.rex,addCarry(cpu,value,reg,n))) return 0;
            break;
        case 0x03: case 0x23: case 0x2b: case 0x33: case 0x39: case 0x3b:
        case 0x85: case 0x84: case 0x0b: case 0x08: case 0x09: case 0x30: case 0x31: case 0x1a: case 0x1b:
            if (!readOperand(m,rm,size,d.rex,&value)) return 0;
            if (op==0x39 || op==0x85 || op==0x84)
                arithmetic(cpu,op==0x39 ? SUB : AND,value,reg,size,0);
            else if (op==0x3b) arithmetic(cpu,SUB,reg,value,n,0);
            else if (op==0x30 || op==0x31 || op==0x09 || op==0x08) {
                if (!writeOperand(m,rm,size,d.rex,arithmetic(cpu,op==0x30 || op==0x31 ? XOR : OR,value,reg,size,0))) return 0;
            } else if (op==0x1b || op==0x1a) {
                writeReg(regs,r,size,d.rex,subtractBorrow(cpu,reg,value,size));
            } else {
                unsigned kind=op==0x03 ? ADD : op==0x23 ? AND : op==0x2b ? SUB : op==0x0b ? OR : XOR;
                writeReg(regs,r,n,d.rex,arithmetic(cpu,kind,reg,value,n,0));
            }
            break;
        case 0x80: case 0x81: case 0x83: {
            if (!readOperand(m,rm,size,d.rex,&value)) return 0;
            if (group==2) { // ADC with an immediate
                U64 sum=addCarry(cpu,value,imm,size);
                if (!writeOperand(m,rm,size,d.rex,sum)) return 0;
                break;
            }
            unsigned kind=group==0 ? ADD : group==1 ? OR : group==4 ? AND : group==6 ? XOR : SUB;
            U64 result=group==3 ? subtractBorrow(cpu,value,imm,size) : arithmetic(cpu,kind,value,imm,size,0);
            if (group!=7 && !writeOperand(m,rm,size,d.rex,result)) return 0;
            break;
        }
        case 0x86: case 0x87:
            if (op==0x86) {
                n=1;
                reg=readReg(regs,r,n,d.rex);
            }
            if (!readOperand(m,rm,n,d.rex,&value) || !writeOperand(m,rm,n,d.rex,reg)) return 0;
            writeReg(regs,r,n,d.rex,value);
            break;
        case 0x140 ... 0x14f: // CMOVcc zero-extends 32-bit destinations on either path.
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            writeReg(regs,r,n,d.rex,condition(op,(unsigned)cpu->flags) ? value : reg);
            break;
        case 0x190 ... 0x19f:
            if (!writeOperand(m,rm,1,d.rex,condition(op,(unsigned)cpu->flags))) return 0;
            break;
        case 0x1ba: case 0x1a3: case 0x1ab: case 0x1b3: case 0x1bb: {
            if (op!=0x1ba) {
                imm=reg;
                group=op==0x1a3 ? 4 : op==0x1ab ? 5 : op==0x1b3 ? 6 : 7;
            }
            if (group<4 || (rm.reg<0 && op!=0x1ba)) return stop(m,PS_ENTRY_OPCODE);
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            U64 mask=1ULL<<(imm&(8*n-1));
            if (group!=4 && !writeOperand(m,rm,n,d.rex,
                    group==5 ? value|mask : group==6 ? value&~mask : value^mask)) return 0;
            cpu->flags=(cpu->flags&~(U64)CF)|!!(value&mask);
            break;
        }
        case 0xfe: case 0xff:
            if (word && group>1) return stop(m,PS_ENTRY_OPCODE);
            if (op==0xff && (group==2 || group==4)) {
                if (!readOperand(m,rm,8,d.rex,&value)) return 0;
                if (m->fmod && rm.reg<0) {
                    FmodTrace *f=m->fmod;
                    if (group==4 && rm.address==f->targets->globalsSlot && value==f->targets->globals &&
                        range(ip,m->base,m->plan->imageBytes,1)) ++f->crossed;
                    if (group==2 && rm.address==f->targets->lockSlot &&
                        range(ip,m->base,m->plan->imageBytes,1)) {
                        f->boundary=1;
                        return stop(m,PS_ENTRY_IMPORT);
                    }
                }
                if (moduleRange(m,value,1)>=0 ||
                    (m->game && m->launch->exports && (value==DIRECT_FACTORY ||
                    (value && value==m->peer->method) || (m->launch->pipeHandle &&
                    range(value,DIRECT_CLIENT_BASE,0x10000,1)))))
                    return moduleCall(m,value,ip+d.pos,group==4);
                if (!pagesAllow(m,value,1,EXEC_READ) && !range(value,m->base,m->plan->imageBytes,1) &&
                    !(m->pair && range(value,m->pair[1].base,m->pair[1].capacity,1)))
                    return stop(m,PS_ENTRY_IMPORT);
                if (group==2) {
                    if (!push(m,ip+d.pos)) return 0;
                    m->out->calls++;
                }
                cpu->ip=value;
                return 1;
            }
            if (group>1) return stop(m,PS_ENTRY_OPCODE);
            if (op==0xfe) n=1;
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            if (!writeOperand(m,rm,n,d.rex,arithmetic(cpu,group ? SUB : ADD,value,1,n,1))) return 0;
            break;
        case 0x69: case 0x6b: case 0x1af: {
            if (!readOperand(m,rm,n,d.rex,&value)) return 0;
            if (op==0x1af) imm=extend(reg,n);
            __int128 product=(__int128)(int64_t)extend(value,n)*(int64_t)imm;
            writeReg(regs,r,n,d.rex,(U64)product);
            cpu->flags&=~(U64)(OF|CF);
            if (product!=(int64_t)extend(regs[r],n)) cpu->flags|=OF|CF;
            break;
        }
        case 0xf6: case 0xf7:
            if (!group) {
                if (!readOperand(m,rm,size,d.rex,&value)) return 0;
                arithmetic(cpu,AND,value,imm,size,0);
                break;
            }
            if (group==2 || group==3) {
                if (!readOperand(m,rm,size,d.rex,&value)) return 0;
                value=group==2 ? ~value : arithmetic(cpu,SUB,0,value,size,0);
                if (!writeOperand(m,rm,size,d.rex,value)) return 0;
                break;
            }
            if (op==0xf7 && !word && group==4) { // MUL r/m32 or r/m64
                if (!readOperand(m,rm,n,d.rex,&value)) return 0;
                unsigned __int128 product=(unsigned __int128)readReg(regs,AX,n,d.rex)*value;
                writeReg(regs,AX,n,d.rex,(U64)product);
                writeReg(regs,DX,n,d.rex,(U64)(product>>(8*n)));
                cpu->flags&=~(U64)(OF|CF);
                if (regs[DX]) cpu->flags|=OF|CF;
                break;
            }
            if (op==0xf7 && !word && group==5) { // IMUL r/m32 or r/m64, product in DX:AX.
                if (!readOperand(m,rm,n,d.rex,&value)) return 0;
                __int128 product=(__int128)(int64_t)extend(readReg(regs,AX,n,d.rex),n)*
                                 (int64_t)extend(value,n);
                writeReg(regs,AX,n,d.rex,(U64)product);
                writeReg(regs,DX,n,d.rex,(U64)((unsigned __int128)product>>(8*n)));
                cpu->flags&=~(U64)(OF|CF);
                if (product!=(int64_t)extend(regs[AX],n)) cpu->flags|=OF|CF;
                break;
            }
            if (op==0xf6 || word || (group!=6 && group!=7)) return stop(m,PS_ENTRY_OPCODE);
            if (!readOperand(m,rm,n,d.rex,&value) || !divide(m,value,n,group==7)) return 0;
            break;
        default: return stop(m,PS_ENTRY_OPCODE);
        }
    }
    cpu->ip=ip+d.pos;
    return 1;
}

// The PC client, its workers and the post-launch IPC host share one
// instruction counter. Never reset that counter when switching threads.
enum { CLIENT_INITIAL_STEPS=120000000u, CLIENT_IDLE_STEPS=240000000u,
       CLIENT_PHASE_STEPS=1200000000u, CLIENT_CHECK_MASK=0x3fffffu };

static int continuePair(Machine *m) {
    PSGuestState *state=m->cpu;
    PSEntryReport *out=m->out;
    const U64 top=INITIAL_SP,done=UINT64_MAX;
    unsigned budget=m->presence ? 512u : 256u;
    while (out->steps<budget) {
        if (!step(m)) return 0;
        ++out->steps;
        U64 sp=state->regs[SP];
        if (state->ip==done && sp==top+8) {
            if (out->opcode!=0xc3 && out->opcode!=0xc2) return stop(m,PS_ENTRY_ABI);
            out->exitCode=(unsigned)state->regs[AX];
            return 1;
        }
        if (sp>top || sp<STACK_BASE) return stop(m,PS_ENTRY_ABI);
        if (top-sp>out->stackUsed) out->stackUsed=(unsigned)(top-sp);
    }
    return stop(m,PS_ENTRY_LIMIT);
}

__attribute__((noinline)) static int invokeFour(Machine *m,U64 target,U64 arg,U64 second,U64 third,U64 fourth) {
    PSGuestState *state=m->cpu;
    const U64 done=UINT64_MAX;
    __builtin_memset(state->regs,0,sizeof state->regs);
    __builtin_memset(state->stack,0,PS_ENTRY_STACK);
    state->ip=target;
    state->flags=0x202;
    state->regs[SP]=INITIAL_SP;
    state->regs[CX]=arg;
    state->regs[DX]=second;
    state->regs[8]=third;
    state->regs[9]=fourth;
    if (!store(m,INITIAL_SP,8,done)) return 0;
    if (m->fmod) {
        __builtin_memset(state->xmm,0,sizeof state->xmm);
        for (unsigned i=48;i<72;i+=8)
            if (!store(m,INITIAL_SP+i,8,UINT64_MAX)) return 0;
    }
    return continuePair(m);
}

static int invokePair(Machine *m,U64 target,U64 arg,U64 second) {
    return invokeFour(m,target,arg,second,0,0);
}

// Check the public client-presence query, never Init or a relaunch. Only
// stack writes and the same two missing-client OS results as Scholar.
int PSCheckPresence(const PSImageMemory *v,unsigned entry,const PSPresenceSlots *slots,
                    PSGuestState *cpu,PSPresence *s) {
    PSEntryReport out={0};
    Machine m={.plan=v->plan,.image=v->data,.base=v->base,.presence=slots,.cpu=cpu,.out=&out};
    m.refs[PS_ADVAPI]=m.refs[PS_K32]=1;
    int returned=invokePair(&m,v->base+entry,0,0);
    *s=(PSPresence){out.steps,out.apiCalls,out.exitCode&255,out.stop};
    __builtin_memset(cpu,0,sizeof *cpu);
    return returned && !s->running && out.steamKey==1 && out.idleRejected==1 && s->calls==2;
}

// Read the actual shared state reached by EventSystem_Create. The creation
// attempt stops BEFORE the first Windows lock. Discard its CPU context and
// use fresh calls on that private snapshot. No attach or audio device init.
#define FMOD_OUTPUT (INITIAL_SP+56)
static int fmodCall(Machine *m,PSGroupStats *s,U64 target,U64 arg,unsigned expected,int output) {
    PSEntryReport *out=m->out;
    *out=(PSEntryReport){0};
    FmodTrace *f=m->fmod;
    unsigned before=f->writes;
    f->boundary=f->crossed=0;
    ++s->call;
    int returned=invokePair(m,target,arg,0);
    s->instructions+=out->steps;
    s->stop=out->stop;
    const uint8_t *buffer=m->cpu->stack+(FMOD_OUTPUT-STACK_BASE);
    if (little(buffer-8,8)!=UINT64_MAX || little(buffer+8,8)!=UINT64_MAX) return 0;
    if (target==f->targets->create && arg) {
        // Ex supplied a pointer to its data in Event's global slot. In turn,
        // Event supplied its lock address in Ex's data. Require both writes.
        if (returned || !f->boundary || out->stop!=PS_ENTRY_IMPORT || f->crossed!=1 ||
            before || f->writes!=2 || f->undo[0].size!=8 || f->undo[1].size!=8 ||
            f->undo[0].before || f->undo[1].before || little(buffer,8)!=UINT64_MAX ||
            !PSImageAccess(m->pair,f->undo[0].at,8,PS_IMAGE_WRITE) ||
            !PSImageAccess(m->pair+1,little(f->undo[0].data,8),8,PS_IMAGE_WRITE) ||
            !PSImageAccess(m->pair+1,f->undo[1].at,8,PS_IMAGE_WRITE) ||
            little(f->undo[1].data,8)!=m->cpu->regs[CX] ||
            !PSImageAccess(m->pair,m->cpu->regs[CX],40,PS_IMAGE_WRITE)) return 0;
        s->stop=0;
        ++s->crossings;
        ++s->locks;
        return 1;
    }
    if (!returned || out->exitCode!=expected || f->boundary || f->crossed) return 0;
    if (target==f->targets->set[0] || target==f->targets->set[1]) {
        if (f->writes!=before+1 || f->undo[before].size!=4 ||
            f->undo[before].before!=1-arg || little(f->undo[before].data,4)!=arg ||
            f->undo[before].at!=f->undo[2].at ||
            !PSImageAccess(m->pair+1,f->undo[before].at,4,PS_IMAGE_WRITE)) return 0;
    } else if (f->writes!=before) return 0;
    if (output>=0) {
        if (little(buffer,8)!=(0xffffffff00000000ULL|(unsigned)output)) return 0;
        ++s->reads;
    } else if (little(buffer,8)!=UINT64_MAX) return 0;
    ++s->returns;
    return 1;
}

static int fmodSequence(Machine *m,PSGroupStats *s) {
    const PSFmodTargets *t=m->fmod->targets;
    if (!fmodCall(m,s,t->debug,0,80,-1) || !fmodCall(m,s,t->create,0,37,-1) ||
        !fmodCall(m,s,t->create,FMOD_OUTPUT,0,-1)) return 0;
    for (unsigned i=0;i<2;++i)
        if (!fmodCall(m,s,t->get[i],0,37,-1)) return 0;
    // Both readers must see 0,1,0,1,0 as each library takes a turn writing.
    for (unsigned phase=0;phase<=4;++phase) {
        unsigned value=phase&1;
        if (phase && !fmodCall(m,s,t->set[(phase-1)/2],value,0,-1)) return 0;
        for (unsigned i=0;i<2;++i)
            if (!fmodCall(m,s,t->get[i],FMOD_OUTPUT,0,(int)value)) return 0;
    }
    return m->fmod->writes==6;
}

static unsigned restoreWrites(SavedWrite *log,unsigned count) {
    unsigned restored=0;
    while (count) {
        SavedWrite *w=log+--count;
        for (unsigned j=0;j<w->size;j++) w->data[j]=(uint8_t)(w->before>>(8*j));
        if (little(w->data,w->size)==w->before) ++restored;
    }
    return restored;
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
        if (!store(m,r[DX],8,s->steamId)) return 0;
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
        uint8_t *buffer=writable(m,r[8],n);
        if (!buffer) return stop(m,PS_ENTRY_WRITE);
        U64 at[4];
        uint8_t *outputs[4];
        for (unsigned j=0;j<4;j++) {
            if (!load(m,home+32+j*8,8,at+j) || !(outputs[j]=writable(m,at[j],4)) ||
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

int PSCheckFmod(const PSImageMemory images[2],const PSFmodTargets *t,PSGuestState *cpu,PSGroupStats *s) {
    PSEntryReport result;
    FmodTrace trace={.targets=t};
    Machine m={.plan=images->plan,.image=images->data,.base=images->base,
               .cpu=cpu,.out=&result,.pair=images,.fmod=&trace};
    int ok=fmodSequence(&m,s);
    unsigned restored=restoreWrites(trace.undo,trace.writes);
    s->undone+=restored;
    if (restored!=trace.writes) ok=0;
    if (ok) s->call=0;
    return ok;
}

static int gameStart(const PSImagePlan *p,const uint8_t *image,const PSImageResult *result,
                     PSGuestState *state,PSEntryReport *out,unsigned budget,
                     PSLaunchImage *game,PSLaunchResult *launch,PeerRuntime *peer);

int PSGameStart(const PSImagePlan *p,const uint8_t *image,const PSImageResult *result,
                PSGuestState *state,PSEntryReport *out,unsigned budget) {
    return gameStart(p,image,result,state,out,budget,0,0,0);
}

static int gameStart(const PSImagePlan *p,const uint8_t *image,const PSImageResult *result,
                     PSGuestState *state,PSEntryReport *out,unsigned budget,
                     PSLaunchImage *game,PSLaunchResult *launch,PeerRuntime *peer) {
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
    if (game) {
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
    }
    if (!m.wide || !m.ansi || !m.lookup || !m.library || !m.alloc || !m.probe || !m.protect ||
        !m.callocAddress || !result->moduleSlot || !result->procSlot || budget>PS_ENTRY_BUDGET)
        return stop(&m,PS_ENTRY_LAYOUT);
    PSGuestCommand(state);
    if (launch) launch->started=1;
    state->ip=base+p->entry;
    state->flags=0x202;
    state->regs[SP]=INITIAL_SP;
    if (launch) budget=4000000000u;
    unsigned nextReport=0x400000u;
    while (out->steps<budget) {
        if (launch && out->steps>=nextReport) {
            nextReport=out->steps+0x400000u;
            if (m.game->progress && !m.game->progress(m.game->observer,out->steps))
                return stop(&m,PS_ENTRY_CANCELLED);
        }
        int page=range(state->ip,m.area,out->reserved,1);
        if (launch && page) {
            unsigned chunk=nextReport>out->steps ? nextReport-out->steps : 1u;
            if (budget-out->steps<chunk) chunk=budget-out->steps;
            int ran=fastRun(&m,chunk);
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
        if (launch && game && game->compiledEntry && state->ip==base+game->compiledEntry &&
            launch->ticketReturned && launch->userReleased && launch->pipeReleased && !launch->loadGroup) {
            launch->address=game->compiledEntry;
            game->reachedEntry=1;
            return 1;
        }
#endif
        if (!step(&m)) {
            if (launch) {
                if (range(state->ip,base,p->imageBytes,1)) launch->address=(unsigned)(state->ip-base);
                else if (range(state->ip,m.area,out->reserved,1)) launch->address=(unsigned)(state->ip-m.area);
                return 0;
            }
            return out->stop==PS_ENTRY_TERMINATE && out->exitCode==53 &&
                   out->manifestRequests==3 && out->installKeyMiss==1 &&
                   out->relaunchStep && out->relaunchError==1155 &&
                   out->directoryUnits==4096 && out->directoryLength==sizeof GUEST_DIRECTORY-1 &&
                   out->steamKey && out->steamModuleMiss && out->idleRejected &&
                   out->steamMessages==2 && out->utf8Bytes && out->threadUnsupported &&
                   out->ticks && out->utf8Calls && out->utf16Units &&
                   out->envCopies && out->envCopies==out->envFrees &&
                   out->heapFrees && out->crtFrees && out->threadHandles && out->commandA && out->commandW && out->fileNames &&
                   out->decode && out->encode && out->types && out->cases && out->firstStep && out->foundAnsi &&
                   out->changes && out->decommits && out->pageSteps && out->clocks>=2 &&
                   out->slots && out->blocks && out->enters && out->enters==out->leaves &&
                   out->standard>=3;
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
        !game->clientLength || game->clientLength>sizeof game->clientFile) return 0;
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
    gameStart(&game->plan,game->bytes,&game->image,&game->cpu,&result->entry,PS_ENTRY_BUDGET,game,result,&peer);
    result->instructions=result->entry.steps;
    PSClearPrivate(&peer,sizeof peer);
    return result->started;
}
