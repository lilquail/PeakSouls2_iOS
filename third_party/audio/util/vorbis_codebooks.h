#ifndef PS_VORBIS_CODEBOOKS_H
#define PS_VORBIS_CODEBOOKS_H

#include <stdint.h>

typedef struct {
    uint32_t id;
    uint32_t size;
    const uint8_t *data;
} vcb_info_t;

#endif
