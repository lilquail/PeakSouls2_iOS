#pragma once
#include <stdint.h>

// Small, bounded protobuf subset for the Steam Authentication service.
// Schema: SteamDatabase/Protobufs, steam/steammessages_auth.steamclient.proto.
// Never retain response bodies, account names, codes or session credentials.
typedef struct { const uint8_t *p; unsigned n; } Input;
typedef struct { unsigned key, wire; uint64_t value; Input bytes; } Field;

static int varint(Input *in,uint64_t *v) {
    *v=0;
    for (unsigned shift=0;shift<64 && in->n;shift+=7) {
        unsigned b=*in->p++;
        --in->n;
        if (shift==63 && b>1) return 0;
        *v|=(uint64_t)(b&127)<<shift;
        if (!(b&128)) return 1;
    }
    return 0;
}

static int field(Input *in,Field *f) {
    uint64_t tag,n;
    *f=(Field){0};
    if (!varint(in,&tag) || tag<8 || tag>UINT32_MAX) return 0;
    f->key=(unsigned)(tag>>3);
    f->wire=tag&7;
    if (!f->wire) return varint(in,&f->value);
    if (f->wire==2) {
        if (!varint(in,&n)) return 0;
    } else if (f->wire==1 || f->wire==5) n=f->wire==1 ? 8 : 4;
    else return 0;
    if (n>in->n) return 0;
    f->bytes=(Input){in->p,(unsigned)n};
    in->p+=n;
    in->n-=(unsigned)n;
    return 1;
}
