// Read-only PE64 layout validation, relocation, import verification, and BDT
// archive sampling for Scholar build 9527516. All guest PE images are data.
#include "scholar.h"

static uint32_t word(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1]<<8);
}
static uint32_t dword(const uint8_t *p) {
    return word(p) | (word(p+2)<<16);
}
static void store32(uint8_t *p, uint32_t v) {
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(i*8));
}
static int inside(uint32_t address, uint32_t length, uint32_t start, uint32_t size) {
    return address>=start && length<=size && address-start<=size-length;
}
static int backed(const PSImagePlan *plan, uint32_t address, uint32_t length) {
    for (unsigned i=0;i<plan->count;i++) {
        const PSImageRegion *s=&plan->region[i];
        if (inside(address,length,s->address,s->bytes)) return 1;
    }
    return 0;
}

int PSGamePlan(PSImagePlan *plan, const uint8_t *p, unsigned bytes, uint64_t fileSize) {
    if (bytes!=PS_GAME_PAGE || fileSize!=28200992 || word(p)!=0x5a4d) return 0;
    unsigned off=dword(p+60);
    if (off<64 || !inside(off,24+240,0,bytes)) return 0;
    const uint8_t *pe=p+off, *opt=pe+24, *dirs=opt+112;
    unsigned count=word(pe+6), headers=dword(opt+60), imageBytes=dword(opt+56);
    if (dword(pe)!=0x4550 || word(pe+4)!=0x8664 || word(pe+20)!=240 ||
        word(opt)!=0x20b || dword(opt+108)!=16 || dword(opt+32)!=4096 ||
        count!=PS_IMAGE_SECTIONS || headers!=PS_IMAGE_HEADERS || imageBytes!=PS_IMAGE_BYTES ||
        !inside(off+24+240,40*count,0,headers)) return 0;
    unsigned lastFile=headers, lastEnd=headers, entry=dword(opt+16);
    int entryInCode=0;
    plan->base=dword(opt+24) | ((uint64_t)dword(opt+28)<<32);
    if (plan->base!=0x140000000ULL) return 0;
    plan->entry=entry;
    plan->headers=headers;
    plan->count=count;
    plan->imageBytes=imageBytes;
    plan->tail=0;
    for (unsigned i=0;i<count;i++) {
        const uint8_t *s=opt+240+40*i;
        uint32_t size=dword(s+8), address=dword(s+12), raw=dword(s+16), file=dword(s+20);
        if (!size || !raw || file<lastFile || (uint64_t)file+raw>fileSize ||
            address<lastEnd || (address&4095) || (uint64_t)address+size>imageBytes)
            return 0;
        lastFile=file+raw;
        lastEnd=address+size;
        unsigned n=raw<size ? raw : size;
        plan->region[i]=(PSImageRegion){file,address,n,size,dword(s+36)};
        plan->tail+=size-n;
        if ((dword(s+36)&0x20000000) && inside(entry,1,address,n)) entryInCode=1;
    }
    unsigned descriptors=dword(dirs+12);
    unsigned excRva=dword(dirs+3*8), excBytes=dword(dirs+3*8+4);
    plan->descriptors=descriptors ? descriptors/20-1 : 0;
    plan->reloc=dword(dirs+5*8);
    plan->relocBytes=dword(dirs+5*8+4);
    plan->iat=dword(dirs+12*8);
    plan->iatBytes=dword(dirs+12*8+4);
    plan->imports=dword(dirs+8);
    plan->records=excBytes/12;
    return entryInCode && plan->tail==2681328 &&
           descriptors==340u && plan->descriptors==16 &&
           excBytes==1145208u && backed(plan,excRva,excBytes) &&
           plan->relocBytes==PS_GAME_RELOCS && backed(plan,plan->reloc,plan->relocBytes) &&
           plan->iatBytes==PS_GAME_IAT && backed(plan,plan->imports,descriptors) &&
           backed(plan,plan->iat,plan->iatBytes);
}

int PSGameMap(const PSImagePlan *plan, uint8_t *image, unsigned capacity,
              PSImageResult *result, int fd, PSImageRead readAt) {
    if (capacity!=plan->imageBytes || !readAt(fd,0,image,plan->headers)) return 0;
    result->sections=0;
    for (unsigned i=0;i<plan->count;i++) {
        const PSImageRegion *s=&plan->region[i];
        if (s->bytes>s->size || !inside(s->address,s->size,0,capacity) ||
            !readAt(fd,s->file,image+s->address,s->bytes)) return 0;
        ++result->sections;
    }
    return 1;
}

int PSGameRelocate(const PSImagePlan *plan, uint8_t *image, PSImageResult *result) {
    if (result->sections!=PS_IMAGE_SECTIONS || result->fixed) return 0;
    const uint8_t *table=image+plan->reloc;
    uint64_t delta=1ULL<<32;
    uint32_t next=0, section=0;
    // Validate the relocation stream before applying fixups.
    unsigned expected=0;
    for (unsigned pos=0;pos<plan->relocBytes;) {
        if (plan->relocBytes-pos<8) return 0;
        unsigned length=dword(table+pos+4);
        if (length<8 || (length&3) || length>plan->relocBytes-pos) return 0;
        for (unsigned i=pos+8;i<pos+length;i+=2) {
            unsigned kind=word(table+i)>>12;
            if (kind==10) ++expected;
            else if (kind) return 0;
        }
        pos+=length;
    }
    if (expected!=95733) return 0;
    for (unsigned pos=0;pos<plan->relocBytes;) {
        uint32_t page=dword(table+pos), size=dword(table+pos+4);
        if ((page&4095) || page>=plan->imageBytes) return 0;
        for (unsigned i=pos+8;i<pos+size;i+=2) {
            uint32_t item=word(table+i);
            if (!(item>>12)) continue;
            uint32_t slot=page+(item&4095);
            if (slot<next || (slot<plan->reloc+plan->relocBytes && slot+8>plan->reloc)) return 0;
            while (section<plan->count && slot>=plan->region[section].address+plan->region[section].size)
                ++section;
            if (section==plan->count ||
                !inside(slot,8,plan->region[section].address,plan->region[section].size)) return 0;
            uint64_t original=dword(image+slot) | ((uint64_t)dword(image+slot+4)<<32);
            uint64_t value=original+delta;
            store32(image+slot,(uint32_t)value);
            store32(image+slot+4,(uint32_t)(value>>32));
            ++result->fixed;
            next=slot+8;
        }
        pos+=size;
    }
    return result->fixed==95733;
}

static int stringLength(const PSImagePlan *plan,const uint8_t *image,unsigned rva,unsigned limit) {
    if (rva>=plan->imageBytes) return 0;
    for (unsigned i=0;i<limit && i<plan->imageBytes-rva;i++) {
        unsigned ch=image[rva+i];
        if (!ch) return backed(plan,rva,i+1) ? (int)i : 0;
        if (ch<32 || ch>126) break;
    }
    return 0;
}
static int equal(const uint8_t *value,const char *name,int fold) {
    for (unsigned i=0;;i++) {
        unsigned v=value[i];
        if (fold && v>='A' && v<='Z') v+='a'-'A';
        unsigned n=(unsigned)name[i];
        if (fold && n>='A' && n<='Z') n+='a'-'A';
        if (v!=n) return 0;
        if (!v) return 1;
    }
}

int PSGameImports(const PSImagePlan *plan, const uint8_t *image, PSImageResult *result) {
    if (result->sections!=plan->count || result->fixed!=95733 || result->imports) return 0;
    result->moduleSlot=result->ansiSlot=result->procSlot=result->librarySlot=0;
    const uint8_t *descriptors=image+plan->imports;
    unsigned starts[16], stops[16];
    if (plan->descriptors!=16) return 0;
    for (unsigned i=0;i<20;i++) if (descriptors[20*plan->descriptors+i]) return 0;
    for (unsigned i=0;i<plan->descriptors;++i) {
        const uint8_t *d=descriptors+i*20;
        unsigned lookup=dword(d), name=dword(d+12), slot=dword(d+16);
        if (!stringLength(plan,image,name,64) || !lookup || !inside(slot,8,plan->iat,plan->iatBytes) ||
            ((slot-plan->iat)&7)) return 0;
        int kernel=equal(image+name,"kernel32.dll",1);
        starts[i]=slot;
        for (;;lookup+=8,slot+=8) {
            if (!backed(plan,lookup,8) || !inside(slot,8,plan->iat,plan->iatBytes)) return 0;
            uint32_t lo=dword(image+lookup), hi=dword(image+lookup+4);
            if (lo!=dword(image+slot) || hi!=dword(image+slot+4)) return 0;
            if (!(lo|hi)) break;
            if (!(hi==0x80000000 && lo<=65535)) {
                if (hi || lo>=plan->imageBytes-2 || !stringLength(plan,image,lo+2,256)) return 0;
                if (kernel) {
                    const uint8_t *api=image+lo+2;
                    if (equal(api,"GetModuleHandleW",0)) result->moduleSlot=slot;
                    else if (equal(api,"GetModuleHandleA",0)) result->ansiSlot=slot;
                    else if (equal(api,"GetProcAddress",0)) result->procSlot=slot;
                    else if (equal(api,"LoadLibraryA",0)) result->librarySlot=slot;
                }
            }
            if (++result->imports>408) return 0;
        }
        stops[i]=slot+8;
        if (starts[i]==slot) return 0;
        for (unsigned j=0;j<i;j++)
            if (starts[i]<stops[j] && starts[j]<stops[i]) return 0;
    }
    return result->imports==408 && (result->imports+plan->descriptors)*8==plan->iatBytes;
}

uint64_t PSGameOffset(unsigned index, uint64_t length) {
    if (length!=PS_GAME_ARCHIVE_BYTES || index>=3) return 0;
    return index==2 ? length-PS_GAME_PAGE : ((uint64_t)(index+1)<<32)+PS_GAME_PAGE;
}

// Windows CRC32 references check for wrong or truncated seeks. They do not
// authenticate a file or establish integrity outside the three sample pages.
int PSGameSample(unsigned index, const uint8_t *data, unsigned n) {
    static const uint32_t expected[]={0x7d108f5e,0x474cc27a,0x21591357};
    if (index>=3 || n!=PS_GAME_PAGE) return 0;
    uint32_t crc=~0u;
    for (unsigned i=0;i<n;++i) {
        crc^=data[i];
        for (unsigned bit=0;bit<8;++bit)
            crc=(crc>>1)^(0xedb88320u & (0u-(crc&1)));
    }
    return ~crc==expected[index];
}
