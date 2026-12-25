// Bounded x86-64 interpreter (memory, integer/SSE ALU, fast-path cache) for PE entry.
#include "entry_internal.h"

int ps_pages_allow(Machine *m,U64 at,unsigned n,unsigned access) {
    if (!n || !range(at,m->area,m->out->reserved,n)) return 0;
    unsigned offset=(unsigned)(at-m->area);
    for (unsigned i=offset/4096;i<=(offset+n-1)/4096;i++) {
        unsigned mode=m->cpu->permission[i];
        if (!mode || (access && !(mode&access))) return 0;
    }
    return 1;
}

unsigned ps_block_index(Machine *m,U64 at) {
    unsigned lo=0,hi=m->out->blocks;
    PSHeapBlock *blocks=m->game->blocks;
    while (lo<hi) {
        unsigned i=lo+(hi-lo)/2;
        if (PROCESS_DATA+blocks[i].offset<=at) lo=i+1;
        else hi=i;
    }
    return lo ? lo-1 : m->out->blocks;
}

static uint8_t *guestData(Machine *m,U64 at,unsigned n,int writing) {
    if (range(at,STACK_BASE,PS_ENTRY_STACK,n)) return m->cpu->stack+(at-STACK_BASE);
    if (range(at,PROCESS_DATA,sizeof m->game->heap,n)) {
        unsigned i=ps_block_index(m,at);
        if (i<m->out->blocks) {
            PSHeapBlock *b=m->game->blocks+i;
            if (b->size && range(at,PROCESS_DATA+b->offset,b->size,n))
                return m->game->heap+(at-PROCESS_DATA);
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
    if (ps_pages_allow(m,at,n,writing ? READ_WRITE : READ_ONLY|READ_WRITE|EXEC_READ))
        return m->cpu->pages+(at-m->area);
    if (writing && range(at,m->base,m->plan->imageBytes,n)) {
        unsigned rva=(unsigned)(at-m->base);
        for (unsigned pg=rva/4096;pg<=(rva+n-1)/4096;pg++) {
            unsigned pm=m->game->imgProt[pg];
            if (pm!=4 && pm!=8 && pm!=0x40 && pm!=0x80) return 0;
        }
        return m->game->bytes+rva;
    }
    return 0;
}

uint8_t *ps_writable(Machine *m,U64 at,unsigned n) {
    return guestData(m,at,n,1);
}

int ps_module_range(Machine *m,U64 at,unsigned n) {
    if (at<PS_KERNEL_BASE || at>=PSModuleBase(PS_MODULE_COUNT)) return -1;
    unsigned i=(unsigned)((at-PS_KERNEL_BASE)/PS_MODULE_STRIDE);
    return m->refs[i] && range(at,PSModuleBase(i),PS_KERNEL_BYTES,n) ? (int)i : -1;
}

int ps_readable(Machine *m,U64 at,unsigned n) {
    if (!n || guestData(m,at,n,0) || ps_module_range(m,at,n)>=0) return 1;
    if (range(at,DIRECT_CLIENT_BASE,4096,n) ||
        range(at,DIRECT_OBJ_BASE,GAME_INTERFACES*16,n) ||
        range(at,DIRECT_VTBL_BASE,GAME_INTERFACES*256,n)) return 1;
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
        unsigned mod=ps_library_id(dll);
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

int ps_load(Machine *m,U64 at,unsigned n,U64 *value) {
    if (m->game->clientLength>=4096 && range(at,DIRECT_CLIENT_BASE,4096,n)) {
        *value=little(m->game->clientHeader+(at-DIRECT_CLIENT_BASE),n);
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
    uint8_t *data=guestData(m,at,n,0);
    if (data) {
        *value=little(data,n);
        return 1;
    }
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
        if (at==PEB_BASE+2 && n==1) *value=0;
        else if (at==PEB_BASE+16 && n==8) *value=m->base;
        else return stop(m,PS_ENTRY_CONTEXT);
        m->out->processReads++;
        return 1;
    }
    int id=ps_module_range(m,at,n);
    if (id>=0) {
        *value=little(PSKernelImage+id*PS_KERNEL_BYTES+(at-PSModuleBase(id)),n);
        return 1;
    }
    const PSImagePlan *p=m->plan;
    if (range(at,m->base,p->imageBytes,n)) {
        unsigned rva=(unsigned)(at-m->base);
        if (rva<p->iat+p->iatBytes && rva+n>p->iat) {
            if (n<8) {
                *value=little(m->image+rva,n);
                return 1;
            }
            if (n!=8 || !range(rva,p->iat,p->iatBytes,n) || ((rva-p->iat)&7))
                return stop(m,PS_ENTRY_READ);
            if (rva==m->imports->moduleSlot) *value=m->wide;
            else if (rva==m->imports->ansiSlot) *value=m->ansi;
            else if (rva==m->imports->procSlot) *value=m->lookup;
            else if (rva==m->imports->librarySlot) *value=m->library;
            else if (little(m->image+rva,8)) *value=resolveGameIAT(m,rva);
            else *value=0;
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

int ps_store(Machine *m,U64 at,unsigned n,U64 value) {
    uint8_t *p=ps_writable(m,at,n);
    if (!p) return stop(m,PS_ENTRY_WRITE);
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
    if (ps_pages_allow(m,ip,1,EXEC_READ)) {
        unsigned offset=(unsigned)(ip-m->area);
        unsigned left=4096-(offset&4095);
        if (left<15 && ps_pages_allow(m,ip,15,EXEC_READ)) left=15;
        d->code=m->cpu->pages+offset;
        d->length=left<15 ? left : 15;
        d->pos=d->rex=0;
        return 1;
    }
    U64 rva=ip-m->base;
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
    if (x.reg<0) return ps_load(m,x.address,n,v);
    *v=readReg(m->cpu->regs,(unsigned)x.reg,n,rex);
    return 1;
}

static int writeOperand(Machine *m,Operand x,unsigned n,unsigned rex,U64 value) {
    if (x.reg<0) return ps_store(m,x.address,n,value);
    writeReg(m->cpu->regs,(unsigned)x.reg,n,rex,value);
    return 1;
}

static int push(Machine *m,U64 value) {
    U64 sp=m->cpu->regs[SP]-8;
    if (!ps_store(m,sp,8,value)) return 0;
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
    return ps_load(m,at,8,lo) && ps_load(m,at+8,8,hi);
}

static int vectorOp(Machine *m,unsigned op,unsigned word,unsigned repeat,
                    unsigned rex,unsigned r,Operand rm,unsigned imm) {
    U64 *v=m->cpu->xmm[r],lo,hi;
    if (op==0x151) { // SQRTSS / SQRTSD leave the upper destination bits intact.
        if (word || (repeat!=1 && repeat!=2)) return stop(m,PS_ENTRY_OPCODE);
        if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][0];
        else if (!ps_load(m,rm.address,repeat==1 ? 4 : 8,&lo)) return 0;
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
            if (!ps_load(m,rm.address,8,src) || !ps_load(m,rm.address+8,8,src+1)) return 0;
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
            if (!ps_load(m,rm.address,4,&lo)) return 0;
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
            if (!other) return ps_store(m,rm.address,4,v[0]);
            other[0]=(other[0]&~(U64)UINT32_MAX)|(uint32_t)v[0];
        } else if (other) v[0]=(v[0]&~(U64)UINT32_MAX)|(uint32_t)other[0];
        else {
            if (!ps_load(m,rm.address,4,&lo)) return 0;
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
            else if (!ps_load(m,rm.address,4,&lo)) return 0;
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
        else if (!ps_load(m,rm.address,word ? 8 : 4,&lo)) return 0;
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
            if (!ps_load(m,rm.address,8,&lo)) return 0;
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
            if (rm.reg<0) return ps_store(m,rm.address,8,v[0]);
            m->cpu->xmm[rm.reg][0]=v[0];
        } else if (op==0x110) {
            if (rm.reg>=0) v[0]=m->cpu->xmm[rm.reg][0];
            else {
                if (!ps_load(m,rm.address,8,&lo)) return 0;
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
                    if (!ps_load(m,rm.address,8,&lo)) return 0;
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
        if (rm.reg<0) return ps_store(m,rm.address,8,v[0]);
        m->cpu->xmm[rm.reg][0]=v[0];
        m->cpu->xmm[rm.reg][1]=0;
        return 1;
    }
    if (op==0x112 || op==0x113 || op==0x116 || op==0x117) {
        // MOVLPS/MOVLPD and MOVHPS/MOVHPD touch exactly one 64-bit lane.
        unsigned lane=(op>>2)&1;
        if (repeat || (rm.reg>=0 && (word || (op&1)))) return stop(m,PS_ENTRY_OPCODE);
        if (op&1) return ps_store(m,rm.address,8,v[lane]);
        if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][1-lane]; // MOVHLPS / MOVLHPS
        else if (!ps_load(m,rm.address,8,&lo)) return 0;
        v[lane]=lo;
        return 1;
    }
    if (op==0x17e && repeat==1 && !word) { // F3 MOVQ xmm, xmm/m64
        if (rm.reg>=0) lo=m->cpu->xmm[rm.reg][0];
        else if (!ps_load(m,rm.address,8,&lo)) return 0;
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
        if (!ps_writable(m,rm.address,16)) return stop(m,PS_ENTRY_WRITE);
        return ps_store(m,rm.address,8,v[0]) && ps_store(m,rm.address+8,8,v[1]);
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

int ps_x64_fast_run(Machine *m,unsigned maxSteps) {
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
#define FAST_MEM(ea_, w_, wr_) ({ \
    uint8_t *_p = 0; \
    if ((ea_) >= STACK_BASE && (ea_) - STACK_BASE <= PS_ENTRY_STACK - (w_)) \
        _p = stack + ((ea_) - STACK_BASE); \
    else if (heapLen >= (w_) && (ea_) >= heapLo && (ea_) - heapLo <= heapLen - (w_)) \
        _p = heapPtr + ((ea_) - heapLo); \
    else { \
        _p = guestData(m, (ea_), (w_), (wr_)); \
        if (_p && range((ea_), PROCESS_DATA, sizeof m->game->heap, (w_))) { \
            unsigned _bi = ps_block_index(m, (ea_)); \
            if (_bi < m->out->blocks) { \
                PSHeapBlock *_blk = m->game->blocks + _bi; \
                heapLo = PROCESS_DATA + _blk->offset; \
                heapLen = _blk->size; \
                heapPtr = m->game->heap + _blk->offset; \
            } \
        } \
    } \
    _p; \
})
    L_MOV_R_RM: {
        unsigned wcode=(fo->scale_w>>2)&3;
        width=wcode==3 ? 8u : 4u;
        U64 val;
        if (fo->src!=0xff) {
            val=regs[fo->src];
        } else {
            U64 ea=fastEA(fo,regs,nextIP);
            uint8_t *ptr=FAST_MEM(ea,width,0);
            if (ptr) {
                if (width==4) { uint32_t v; __builtin_memcpy(&v,ptr,4); val=v; }
                else { __builtin_memcpy(&val,ptr,8); }
            } else {
                if (!ps_load(m,ea,width,&val)) { fault=1; goto leave; }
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
            uint8_t *ptr=FAST_MEM(ea,1u,0);
            if (ptr) val=*ptr;
            else if (!ps_load(m,ea,1,&val)) { fault=1; goto leave; }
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
            uint8_t *ptr=FAST_MEM(ea,width,1);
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
            uint8_t *ptr=FAST_MEM(ea,width,0);
            if (ptr) {
                if (width==4) { uint32_t v; __builtin_memcpy(&v,ptr,4); rhs=v; }
                else { __builtin_memcpy(&rhs,ptr,8); }
            } else if (!ps_load(m,ea,width,&rhs)) { fault=1; goto leave; }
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
            uint8_t *ptr=FAST_MEM(ea,width,!isCmp);
            U64 a;
            if (ptr) {
                if (width==4) { uint32_t v; __builtin_memcpy(&v,ptr,4); a=v; }
                else { __builtin_memcpy(&a,ptr,8); }
            } else if (isCmp) {
                if (!ps_load(m,ea,width,&a)) { fault=1; goto leave; }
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
#undef FAST_MEM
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


int ps_x64_step(Machine *m) {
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
                if (!ps_load(m,rm.address,4,&state)) return 0;
                if (state>65535 || (state&0x1f80)!=0x1f80) return stop(m,PS_ENTRY_ARGUMENT);
                m->mxcsr=(unsigned)state;
            } else if (!ps_store(m,rm.address,4,m->mxcsr ? m->mxcsr : 0x1f80)) return 0;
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
            if (!ps_load(m,regs[7],1,&byte)) return 0;
            arithmetic(cpu,SUB,regs[AX],byte,1,0);
            ++regs[7];
            --regs[CX];
            if (cpu->flags&ZF) break;
        }
    } else if (op==0xa5 && repeat && n==8) { // Forward REP MOVSQ
        if (cpu->flags&1024 || regs[CX]>PS_ENTRY_DATA/8) return stop(m,PS_ENTRY_OPCODE);
        unsigned length=(unsigned)regs[CX]*8;
        if (length && !guestData(m,regs[6],length,0)) return stop(m,PS_ENTRY_READ);
        if (length && !ps_writable(m,regs[7],length)) return stop(m,PS_ENTRY_WRITE);
        while (regs[CX]) {
            U64 qword;
            if (!ps_load(m,regs[6],8,&qword) || !ps_store(m,regs[7],8,qword)) return 0;
            regs[6]+=8;
            regs[7]+=8;
            --regs[CX];
        }
    } else if ((op==0xaa || op==0xab) && repeat) { // REP STOSB/W/D/Q
        if (op==0xaa) n=1;
        if (cpu->flags&1024 || regs[CX]>PS_ENTRY_DATA/n) return stop(m,PS_ENTRY_OPCODE);
        unsigned length=(unsigned)regs[CX]*n;
        if (length && !ps_writable(m,regs[7],length)) return stop(m,PS_ENTRY_WRITE);
        while (regs[CX]) {
            if (!ps_store(m,regs[7],n,regs[AX])) return 0;
            regs[7]+=n;
            regs[CX]--;
        }
    } else if (op==0xc3 || op==0xc2 || (op>=0x58 && op<=0x5f)) {
        if (op==0xc2 && take(&d,2)) return stop(m,PS_ENTRY_OPCODE);
        if (d.pos>d.length) return stop(m,PS_ENTRY_FETCH);
        U64 value;
        if (!range(regs[SP],STACK_BASE,PS_ENTRY_STACK,8) ||
            !ps_load(m,regs[SP],8,&value)) return stop(m,PS_ENTRY_READ);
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
                if (!ps_load(m,rm.address,2,&value)) return 0;
                m->x87=0x10000u|(unsigned)value;
            } else if (!ps_store(m,rm.address,2,m->x87 ? m->x87&65535 : 0x027f)) return 0;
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
                if (ps_module_range(m,value,1)>=0 ||
                    (m->launch->exports && (value==DIRECT_FACTORY ||
                    (value && value==m->peer->method) || (m->launch->pipeHandle &&
                    range(value,DIRECT_CLIENT_BASE,0x10000,1)))))
                    return ps_module_call(m,value,ip+d.pos,group==4);
                if (!ps_pages_allow(m,value,1,EXEC_READ) && !range(value,m->base,m->plan->imageBytes,1))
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

