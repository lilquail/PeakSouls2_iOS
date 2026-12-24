#include "gamefiles.h"

static unsigned u16(const uint8_t *p) {
    return p[0] | ((unsigned)p[1]<<8);
}
static unsigned u32(const uint8_t *p) {
    return u16(p) | (u16(p+2)<<16);
}

// Convert only file-backed directories. Never use a section name as a key.
static unsigned directory(const uint8_t *sections, unsigned count, const uint8_t *entry,
                          unsigned expected, uint64_t fileSize) {
    unsigned rva=u32(entry), result=0;
    if (!rva || u32(entry+4)!=expected) return 0;
    for (unsigned i=0;i<count;++i) {
        const uint8_t *s=sections+40*i;
        unsigned base=u32(s+12);
        if (rva<base || rva-base>=u32(s+8)) continue;
        uint64_t end=(uint64_t)(rva-base)+expected;
        uint64_t offset=(uint64_t)u32(s+20)+(rva-base);
        if (result || end>u32(s+8) || end>u32(s+16) || offset<PS_GAME_PAGE ||
            offset+expected>fileSize) return 0;
        result=(unsigned)offset;
    }
    return result;
}

int PSGameHeader(PSGameLayout *layout, const uint8_t *p, unsigned n, uint64_t size) {
    if (n!=PS_GAME_PAGE || size!=28200992 || u16(p)!=0x5a4d) return 0;
    unsigned off=u32(p+60);
    if (off<64 || off>n-24-240-9*40) return 0;
    const uint8_t *pe=p+off, *opt=pe+24, *sections=opt+240, *dirs=opt+112;
    if (u32(pe)!=0x4550 || u16(pe+4)!=0x8664 || u16(pe+6)!=9 || u16(pe+20)!=240 ||
        u16(opt)!=0x20b || u32(opt+56)!=30892032 || u32(opt+108)!=16) return 0;
    if (!directory(sections,9,dirs+3*8,1145208,size)) return 0;
    unsigned reloc=directory(sections,9,dirs+5*8,PS_GAME_RELOCS,size);
    unsigned iat=directory(sections,9,dirs+12*8,PS_GAME_IAT,size);
    if (!reloc || !iat) return 0;
    layout->records=u32(dirs+3*8+4)/12;
    layout->relocOffset=reloc;
    layout->iatOffset=iat;
    return 1;
}

int PSGameTables(PSGameLayout *layout, const uint8_t *reloc, unsigned n,
                 const uint8_t *iat, unsigned bytes) {
    if (n!=PS_GAME_RELOCS || bytes!=PS_GAME_IAT) return 0;
    unsigned pointers=0, imports=0;
    for (unsigned pos=0;pos<n;) {
        if (n-pos<8) return 0;
        unsigned length=u32(reloc+pos+4);
        if (length<8 || (length&3) || length>n-pos) return 0;
        for (unsigned i=pos+8;i<pos+length;i+=2) {
            unsigned kind=u16(reloc+i)>>12;
            if (kind==10) ++pointers;
            else if (kind) return 0;
        }
        pos+=length;
    }
    for (unsigned i=0;i<bytes;i+=8)
        if (u32(iat+i) || u32(iat+i+4)) ++imports;
    layout->pointers=pointers;
    layout->imports=imports;
    return pointers==95733 && imports==408;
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
