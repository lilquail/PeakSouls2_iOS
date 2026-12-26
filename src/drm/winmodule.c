#include "winmodule.h"
#include "steam_wire.h"

const uint8_t PSKernelImage[PS_MODULE_COUNT*PS_KERNEL_BYTES]={
#include "kernel32.inc"
};

uint64_t PSKernelExport(const char *name) {
    return PSModuleExport(PS_K32,name);
}

// Only the bundled guest images are eligible. Resolve a case-sensitive
// name through its name ordinal, independently of the interpreter handlers.
uint64_t PSModuleExport(unsigned id,const char *name) {
    if (id>=PS_MODULE_COUNT) return 0;
    const uint8_t *image=PSKernelImage+id*PS_KERNEL_BYTES;
    unsigned pe=ps_le32(image+60);
    if (pe>PS_KERNEL_BYTES-140 || ps_le16(image)!=0x5a4d ||
        ps_le32(image+pe)!=0x4550 || ps_le16(image+pe+24)!=0x20b) return 0;
    unsigned dir=ps_le32(image+pe+24+112);
    if (!dir || dir>PS_KERNEL_BYTES-40) return 0;
    unsigned count=ps_le32(image+dir+24),functions=ps_le32(image+dir+28);
    unsigned names=ps_le32(image+dir+32),ordinals=ps_le32(image+dir+36);
    if (!count || count>PS_KERNEL_BYTES/4 || ps_le32(image+dir+20)!=count ||
        functions>PS_KERNEL_BYTES-4*count || names>PS_KERNEL_BYTES-4*count ||
        ordinals>PS_KERNEL_BYTES-2*count) return 0;
    for (unsigned i=0;i<count;i++) {
        unsigned text=ps_le32(image+names+4*i);
        if (text>=PS_KERNEL_BYTES) continue;
        unsigned limit=PS_KERNEL_BYTES-text;
        if (limit>PS_MODULE_NAME) limit=PS_MODULE_NAME;
        if (!ps_streq_n(image+text,limit,name)) continue;
        unsigned index=ps_le16(image+ordinals+2*i);
        if (index>=count) return 0;
        unsigned address=ps_le32(image+functions+4*index);
        return address>=4096 && address<8192 ? PSModuleBase(id)+address : 0;
    }
    return 0;
}
