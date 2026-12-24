#include "steam_depot.h"
#include "LzmaDec.h"

extern void *malloc(size_t);
extern void free(void *);

static void *allocate(ISzAllocPtr self,size_t bytes) {
    (void)self;
    return bytes<=2*PS_CHUNK_SIZE ? malloc(bytes) : NULL;
}
static void release(ISzAllocPtr self,void *p) {
    (void)self;
    free(p);
}

int PSDepotVZip(PSBytes chunk,uint8_t *out,unsigned size) {
    if (!out || !size || size>PS_CHUNK_SIZE || !chunk.p || chunk.n<27 ||
        __builtin_memcmp(chunk.p,"VZa",3) || __builtin_memcmp(chunk.p+chunk.n-2,"zv",2)) return 0;
    uint32_t expected;
    __builtin_memcpy(&expected,chunk.p+chunk.n-6,4);
    if (expected!=size) return 0;
    const ISzAlloc alloc={allocate,release};
    SizeT packed=chunk.n-22,written=size;
    ELzmaStatus status;
    // Steam also writes streams without an end marker. The caller verifies
    // the SHA-1 of all output against the pinned plan before writing a byte.
    return LzmaDecode(out,&written,chunk.p+12,&packed,chunk.p+7,5,LZMA_FINISH_ANY,
                      &status,&alloc)==SZ_OK && written==size;
}
