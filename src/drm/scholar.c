// Read-only PE64 layout validation, relocation, import verification, and BDT
// archive sampling for Scholar build 9527516. All guest PE images are data.
#include "scholar.h"
#include "steam_wire.h"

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
    if (bytes!=PS_GAME_PAGE || fileSize!=28200992 || ps_le16(p)!=0x5a4d) return 0;
    unsigned off=ps_le32(p+60);
    if (off<64 || !inside(off,24+240,0,bytes)) return 0;
    const uint8_t *pe=p+off, *opt=pe+24, *dirs=opt+112;
    unsigned count=ps_le16(pe+6), headers=ps_le32(opt+60), imageBytes=ps_le32(opt+56);
    if (ps_le32(pe)!=0x4550 || ps_le16(pe+4)!=0x8664 || ps_le16(pe+20)!=240 ||
        ps_le16(opt)!=0x20b || ps_le32(opt+108)!=16 || ps_le32(opt+32)!=4096 ||
        count!=PS_IMAGE_SECTIONS || headers!=PS_IMAGE_HEADERS || imageBytes!=PS_IMAGE_BYTES ||
        !inside(off+24+240,40*count,0,headers)) return 0;
    unsigned lastFile=headers, lastEnd=headers, entry=ps_le32(opt+16);
    uint32_t tail=0;
    int entryInCode=0;
    plan->base=ps_le64(opt+24);
    if (plan->base!=0x140000000ULL) return 0;
    plan->entry=entry;
    plan->headers=headers;
    plan->count=count;
    plan->imageBytes=imageBytes;
    for (unsigned i=0;i<count;i++) {
        const uint8_t *s=opt+240+40*i;
        uint32_t size=ps_le32(s+8), address=ps_le32(s+12), raw=ps_le32(s+16), file=ps_le32(s+20);
        if (!size || !raw || file<lastFile || (uint64_t)file+raw>fileSize ||
            address<lastEnd || (address&4095) || (uint64_t)address+size>imageBytes)
            return 0;
        lastFile=file+raw;
        lastEnd=address+size;
        unsigned n=raw<size ? raw : size;
        uint32_t flags=ps_le32(s+36);
        plan->region[i]=(PSImageRegion){file,address,n,size,flags};
        tail+=size-n;
        if ((flags&0x20000000) && inside(entry,1,address,n)) entryInCode=1;
    }
    unsigned descriptors=ps_le32(dirs+12);
    unsigned excRva=ps_le32(dirs+3*8), excBytes=ps_le32(dirs+3*8+4);
    plan->descriptors=descriptors ? descriptors/20-1 : 0;
    plan->reloc=ps_le32(dirs+5*8);
    plan->relocBytes=ps_le32(dirs+5*8+4);
    plan->iat=ps_le32(dirs+12*8);
    plan->iatBytes=ps_le32(dirs+12*8+4);
    plan->imports=ps_le32(dirs+8);
    return entryInCode && tail==2681328 &&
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
        unsigned length=ps_le32(table+pos+4);
        if (length<8 || (length&3) || length>plan->relocBytes-pos) return 0;
        for (unsigned i=pos+8;i<pos+length;i+=2) {
            unsigned kind=ps_le16(table+i)>>12;
            if (kind==10) ++expected;
            else if (kind) return 0;
        }
        pos+=length;
    }
    if (expected!=95733) return 0;
    for (unsigned pos=0;pos<plan->relocBytes;) {
        uint32_t page=ps_le32(table+pos), size=ps_le32(table+pos+4);
        if ((page&4095) || page>=plan->imageBytes) return 0;
        for (unsigned i=pos+8;i<pos+size;i+=2) {
            uint32_t item=ps_le16(table+i);
            if (!(item>>12)) continue;
            uint32_t slot=page+(item&4095);
            if (slot<next || (slot<plan->reloc+plan->relocBytes && slot+8>plan->reloc)) return 0;
            while (section<plan->count && slot>=plan->region[section].address+plan->region[section].size)
                ++section;
            if (section==plan->count ||
                !inside(slot,8,plan->region[section].address,plan->region[section].size)) return 0;
            ps_put64(image+slot,ps_le64(image+slot)+delta);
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

int PSGameImports(const PSImagePlan *plan, const uint8_t *image, PSImageResult *result) {
    if (result->sections!=plan->count || result->fixed!=95733 || result->imports) return 0;
    result->moduleSlot=result->ansiSlot=result->procSlot=result->librarySlot=0;
    const uint8_t *descriptors=image+plan->imports;
    unsigned starts[16], stops[16];
    if (plan->descriptors!=16) return 0;
    for (unsigned i=0;i<20;i++) if (descriptors[20*plan->descriptors+i]) return 0;
    for (unsigned i=0;i<plan->descriptors;++i) {
        const uint8_t *d=descriptors+i*20;
        unsigned lookup=ps_le32(d), name=ps_le32(d+12), slot=ps_le32(d+16);
        if (!stringLength(plan,image,name,64) || !lookup || !inside(slot,8,plan->iat,plan->iatBytes) ||
            ((slot-plan->iat)&7)) return 0;
        int kernel=ps_streq_ci(image+name,"kernel32.dll");
        starts[i]=slot;
        for (;;lookup+=8,slot+=8) {
            if (!backed(plan,lookup,8) || !inside(slot,8,plan->iat,plan->iatBytes)) return 0;
            uint32_t lo=ps_le32(image+lookup), hi=ps_le32(image+lookup+4);
            if (lo!=ps_le32(image+slot) || hi!=ps_le32(image+slot+4)) return 0;
            if (!(lo|hi)) break;
            if (!(hi==0x80000000 && lo<=65535)) {
                if (hi || lo>=plan->imageBytes-2 || !stringLength(plan,image,lo+2,256)) return 0;
                if (kernel) {
                    const char *api=(const char *)(image+lo+2);
                    if (ps_streq(api,"GetModuleHandleW")) result->moduleSlot=slot;
                    else if (ps_streq(api,"GetModuleHandleA")) result->ansiSlot=slot;
                    else if (ps_streq(api,"GetProcAddress")) result->procSlot=slot;
                    else if (ps_streq(api,"LoadLibraryA")) result->librarySlot=slot;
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
