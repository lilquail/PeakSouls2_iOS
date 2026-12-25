// Pure-C11 SM4/SM5 DXBC bytecode to Metal Shading Language (MSL) translator.
// Designed for ahead-of-time validation on Windows and on-device runtime
// shader compilation via [MTLDevice newLibraryWithSource:] on iOS.
#ifndef PEAKSOULS_DXBC_MSL_H
#define PEAKSOULS_DXBC_MSL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PSDxbcStage {
    PS_DXBC_PIXEL  = 0,
    PS_DXBC_VERTEX = 1
} PSDxbcStage;

typedef enum PSDxbcCompType {
    PS_DXBC_COMP_UNKNOWN = 0,
    PS_DXBC_COMP_UINT32  = 1,
    PS_DXBC_COMP_SINT32  = 2,
    PS_DXBC_COMP_FLOAT32 = 3
} PSDxbcCompType;

typedef enum PSDxbcResDim {
    PS_DXBC_DIM_NONE           = 0,
    PS_DXBC_DIM_TEXTURE1D      = 2,
    PS_DXBC_DIM_TEXTURE2D      = 3,
    PS_DXBC_DIM_TEXTURE3D      = 5,
    PS_DXBC_DIM_TEXTURECUBE    = 6,
    PS_DXBC_DIM_TEXTURE1DARRAY = 7,
    PS_DXBC_DIM_TEXTURE2DARRAY = 8
} PSDxbcResDim;

typedef struct PSDxbcInputAttr {
    char name[32];
    uint32_t semantic_index;
    uint32_t reg;
    uint32_t sysval;
    uint32_t comp_type; // PSDxbcCompType
    uint8_t  mask;      // 4-bit xyzw mask
    uint8_t  rw_mask;   // 4-bit used mask
} PSDxbcInputAttr;

typedef enum PSDxbcShaderRole {
    PS_DXBC_ROLE_GENERIC    = 0,
    PS_DXBC_ROLE_WORLD_PS   = 1,
    PS_DXBC_ROLE_VELOMAP_VS = 2,
    PS_DXBC_ROLE_CMB_PS     = 3,
    PS_DXBC_ROLE_TONEMAP_PS = 4,
    PS_DXBC_ROLE_FXAA_PS    = 5,
    PS_DXBC_ROLE_UI_PS      = 6,
    PS_DXBC_ROLE_VELOMAP_PS = 7
} PSDxbcShaderRole;

typedef struct PSDxbcShaderInfo {
    uint32_t stage;              // PSDxbcStage
    uint32_t major;              // 4 or 5
    uint32_t minor;              // 0
    uint32_t cb_mask;            // bit i => b#i declared (0..15)
    uint32_t srv_mask;           // bit i => t#i declared (0..31)
    uint32_t depth_srv_mask;     // bit i => t#i used with sample_c (depth2d<float>)
    uint32_t ld_srv_mask;        // bit i => t#i used with ld (needs null-texture guard)
    uint8_t  srv_dim[32];        // PSDxbcResDim per t#
    uint32_t sampler_mask;       // bit i => s#i declared (0..15)
    uint32_t rtv_mask;           // PS: bit i => SV_Target#i output
    uint32_t vs_input_count;
    PSDxbcInputAttr vs_inputs[16];
    uint8_t  writes_depth;       // PS writes SV_Depth
    uint8_t  writes_clip_dist;   // VS writes SV_ClipDistance0
    uint8_t  uses_vertex_id;     // VS reads SV_VertexID
    uint8_t  uses_front_face;    // PS reads SV_IsFrontFace
    uint8_t  uses_position_in;   // PS reads SV_Position
    uint8_t  shader_role;        // PSDxbcShaderRole (derived from RDEF)
    uint8_t  has_mip_bias;       // PS binds constant float &ps_mip_bias [[buffer(15)]]
    uint8_t  cur_to_prev_slot;   // CB slot of g_mCurToPrevScreen (0xFF if absent)
    uint16_t cur_to_prev_offset; // Byte offset of g_mCurToPrevScreen (0xFFFF if absent)
} PSDxbcShaderInfo;

// Deterministic 128-bit content hash and entry-point naming ("vs_<16hex>" / "ps_<16hex>")
// so multi-shader batched MTLLibrary pre-warming produces identical MTLFunction names
// and AIR bitcode across sessions for MTLBinaryArchive hits.
static inline void PSDxbcHash128(const void *data, size_t len, uint8_t stage,
                                 uint64_t *h1_out, uint64_t *h2_out) {
    uint64_t h1 = 14695981039346656037ULL ^ (uint64_t)len;
    uint64_t h2 = 0x9e3779b97f4a7c15ULL ^ ((uint64_t)stage << 56);
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i) {
        uint64_t b = p[i];
        h1 = (h1 ^ b) * 1099511628211ULL;
        h2 = ((h2 << 7) | (h2 >> 57)) ^ (b * 0xbf58476d1ce4e5b9ULL);
    }
    if (!h1) h1 = 1;
    *h1_out = h1;
    *h2_out = h2;
}

static inline void PSDxbcFormatEntry(uint8_t stage, uint64_t h1, char out[24]) {
    static const char hex[] = "0123456789abcdef";
    out[0] = (stage == PS_DXBC_VERTEX) ? 'v' : 'p';
    out[1] = 's';
    out[2] = '_';
    for (unsigned i = 0; i < 16; ++i) {
        out[3 + i] = hex[(h1 >> ((15u - i) * 4u)) & 15u];
    }
    out[19] = '\0';
}

// Binding convention emitted in MSL:
//   Constant buffers b0..b13  -> [[buffer(0)]] .. [[buffer(13)]]
//   Vertex attributes         -> [[attribute(reg)]] (buffers live in [[buffer(16..30)]])
//   Shader resource views t#  -> [[texture(#)]]
//   Samplers s#               -> [[sampler(#)]]
//   VS->PS varyings at reg K  -> [[user(locnK)]] (SV_Position uses [[position]])
//
// Returns 0 on success. On failure returns non-zero and writes a message to err_out.
// If msl_out is NULL or too small, *msl_len_out receives the required byte count
// (excluding NUL) and the function returns -2 (buffer too small).
int PSDxbcToMsl(
    const void *dxbc,
    size_t dxbc_len,
    const char *entry_name,
    char *msl_out,
    size_t msl_cap,
    size_t *msl_len_out,
    PSDxbcShaderInfo *info_out,
    char *err_out,
    size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif
