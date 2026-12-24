#include "winmodule.h"

const uint8_t PSKernelImage[PS_MODULE_COUNT*PS_KERNEL_BYTES]={
#include "kernel32.inc"
};

static unsigned word(const uint8_t *image,unsigned at) {
    return image[at] | ((unsigned)image[at+1]<<8);
}

static unsigned dword(const uint8_t *image,unsigned at) {
    return word(image,at) | (word(image,at+2)<<16);
}

static int match(const uint8_t *image,unsigned at,const char *name) {
    for (unsigned i=0;i<PS_MODULE_NAME && i<PS_KERNEL_BYTES-at;i++) {
        if (image[at+i]!=(unsigned char)name[i]) return 0;
        if (!name[i]) return 1;
    }
    return 0;
}

uint64_t PSKernelExport(const char *name) {
    return PSModuleExport(PS_K32,name);
}

// Only the bundled guest images are eligible. Resolve a case-sensitive
// name through its name ordinal, independently of the interpreter handlers.
uint64_t PSModuleExport(unsigned id,const char *name) {
    if (id>=PS_MODULE_COUNT) return 0;
    const uint8_t *image=PSKernelImage+id*PS_KERNEL_BYTES;
    unsigned pe=dword(image,60);
    if (pe>PS_KERNEL_BYTES-140 || word(image,0)!=0x5a4d ||
        dword(image,pe)!=0x4550 || word(image,pe+24)!=0x20b) return 0;
    unsigned dir=dword(image,pe+24+112);
    if (!dir || dir>PS_KERNEL_BYTES-40) return 0;
    unsigned count=dword(image,dir+24),functions=dword(image,dir+28);
    unsigned names=dword(image,dir+32),ordinals=dword(image,dir+36);
    if (!count || count>PS_KERNEL_BYTES/4 || dword(image,dir+20)!=count ||
        functions>PS_KERNEL_BYTES-4*count || names>PS_KERNEL_BYTES-4*count ||
        ordinals>PS_KERNEL_BYTES-2*count) return 0;
    for (unsigned i=0;i<count;i++) {
        unsigned text=dword(image,names+4*i);
        if (text>=PS_KERNEL_BYTES || !match(image,text,name)) continue;
        unsigned index=word(image,ordinals+2*i);
        if (index>=count) return 0;
        unsigned address=dword(image,functions+4*index);
        return address>=4096 && address<8192 ? PSModuleBase(id)+address : 0;
    }
    return 0;
}
