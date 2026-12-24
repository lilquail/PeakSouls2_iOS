// CPU fallback for devices without Metal BC formats. Handles partial edge blocks.
#pragma once
#include <stdint.h>
static inline void PSExpand565(unsigned c, uint8_t out[4]) {
    out[0]=((c>>11)*255+15)/31;
    out[1]=(((c>>5)&63)*255+31)/63;
    out[2]=((c&31)*255+15)/31;
    out[3]=255;
}
static inline int PSDecodeBC(unsigned family, const uint8_t *src, unsigned pitch,
                            unsigned w, unsigned h, uint8_t *rgba) {
    unsigned bytes=family==1?8:16;
    if (!src || !rgba || family<1 || family>3 || !w || !h || w>16384 || h>16384 ||
        pitch<((w+3)/4)*bytes) return 0;
    for (unsigned y=0;y<h;y+=4) for (unsigned x=0;x<w;x+=4) {
        const uint8_t *p=src+(uint64_t)(y/4)*pitch+(x/4)*bytes;
        const uint8_t *c=p+bytes-8;
        unsigned a=c[0]+256*c[1],b=c[2]+256*c[3];
        uint8_t colors[4][4]={{0}},alpha[8]={p[0],p[1]};
        PSExpand565(a,colors[0]);
        PSExpand565(b,colors[1]);
        for (int j=0;j<4;j++) {
            int u=colors[0][j],v=colors[1][j];
            if (family==1 && a<=b) colors[2][j]=(u+v)/2;
            else { colors[2][j]=(2*u+v)/3; colors[3][j]=(u+2*v)/3; }
        }
        uint64_t bits=0;
        if (family==3) {
            unsigned k=p[0]>p[1]?7:5;
            alpha[7]=255;
            for (unsigned j=1;j<k;j++) alpha[j+1]=((k-j)*p[0]+j*p[1])/k;
            for (unsigned j=0;j<6;j++) bits|=(uint64_t)p[j+2]<<(8*j);
        }
        for (unsigned j=0;j<4 && y+j<h;j++) for (unsigned i=0;i<4 && x+i<w;i++) {
            unsigned n=j*4+i,index=(c[4+j]>>(i*2))&3;
            uint8_t *dest=rgba+4*((y+j)*w+x+i);
            for (int channel=0;channel<4;channel++) dest[channel]=colors[index][channel];
            if (family==2) dest[3]=17*((p[n/2]>>(4*(n%2)))&15);
            if (family==3) dest[3]=alpha[(bits>>(3*n))&7];
        }
    }
    return 1;
}
