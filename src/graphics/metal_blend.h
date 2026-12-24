#pragma once

// D3D11_BLEND -> MTLBlendFactor. Metal puts destination RGB before alpha.
static inline unsigned PSMetalBlendFactor(unsigned factor, int alpha) {
    static const unsigned char values[] = {
        0, 0, 1, 2, 3, 4, 5, 8, 9, 6, 7, 10, 0, 0, 11, 12, 15, 16, 17, 18
    };
    if (alpha && (factor == 14 || factor == 15)) return factor - 1;
    return factor < sizeof values ? values[factor] : 0;
}
