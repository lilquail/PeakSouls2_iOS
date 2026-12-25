#include "dxbc_msl.h"
#include "ps_mem.h"

#include <stdarg.h>

// ---- Freestanding string helpers (zero libc dependency) ----
static int ps_memeq(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    for (size_t i = 0; i < n; ++i) {
        if (x[i] != y[i]) return 0;
    }
    return 1;
}

static int ps_streq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

static int ps_strcontains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return 0;
    for (; *hay; ++hay) {
        const char *h = hay, *n = needle;
        while (*h && *n) {
            char hc = *h, nc = *n;
            if (hc >= 'A' && hc <= 'Z') hc = (char)(hc - 'A' + 'a');
            if (nc >= 'A' && nc <= 'Z') nc = (char)(nc - 'A' + 'a');
            if (hc != nc) break;
            ++h;
            ++n;
        }
        if (!*n) return 1;
    }
    return 0;
}

static int ps_rdef_str(const uint8_t *rdef, size_t rdef_len, uint32_t off, char *out, size_t cap) {
    if (!cap || off >= rdef_len) {
        if (cap) out[0] = '\0';
        return 0;
    }
    size_t n = 0;
    while (off + n < rdef_len && rdef[off + n] != '\0') {
        if (n + 1 < cap) out[n] = (char)rdef[off + n];
        ++n;
        if (n > 256u) break;
    }
    out[n < cap ? n : cap - 1] = '\0';
    return 1;
}

typedef struct RdefInfo {
    uint8_t  prev_clip_slot;
    uint32_t prev_clip_row;
    uint8_t  velocity_weight, other_pixel_uniform;
    uint8_t  is_filter;
    uint8_t  is_ui;
    uint8_t  is_tonemap;
    uint8_t  is_fxaa;
    uint8_t  is_world_cb;
    uint8_t  has_cur_to_prev;
    uint8_t  cur_to_prev_slot;
    uint16_t cur_to_prev_offset;
} RdefInfo;

static uint32_t rd_u32(const uint8_t *p);

static void parse_rdef(const uint8_t *rdef, size_t rdef_len, uint32_t stage, RdefInfo *out) {
    ps_zero(out, sizeof(*out));
    out->prev_clip_slot = 0xffu;
    out->cur_to_prev_slot = 0xffu;
    out->cur_to_prev_offset = 0xffffu;
    if (!rdef || rdef_len < 28u) return;

    uint32_t cb_cnt = rd_u32(rdef + 0);
    uint32_t cb_off = rd_u32(rdef + 4);
    uint32_t res_cnt = rd_u32(rdef + 8);
    uint32_t res_off = rd_u32(rdef + 12);

    uint32_t cb_stride = 24u;
    uint32_t res_stride = 32u;
    uint32_t var_stride = 24u;
    if (rdef_len >= 60u && ps_memeq(rdef + 28, "RD11", 4)) {
        uint32_t cs = rd_u32(rdef + 36);
        uint32_t rs = rd_u32(rdef + 40);
        uint32_t vs = rd_u32(rdef + 44);
        if (cs >= 24u && cs <= 64u) cb_stride = cs;
        if (rs >= 32u && rs <= 64u) res_stride = rs;
        if (vs >= 24u && vs <= 64u) var_stride = vs;
    }

    // Map constant buffer names to bind slots from the resource binding table.
    char res_cb_names[16][64];
    uint8_t res_cb_slots[16];
    uint32_t res_cb_cnt = 0;
    if (res_cnt <= 256u && res_off <= rdef_len) {
        for (uint32_t i = 0; i < res_cnt; ++i) {
            size_t ro = (size_t)res_off + (size_t)i * res_stride;
            if (ro + 32u > rdef_len) break;
            uint32_t name_off = rd_u32(rdef + ro + 0);
            uint32_t res_type = rd_u32(rdef + ro + 4);
            uint32_t bind_pt  = rd_u32(rdef + ro + 20);
            char name[64];
            if (!ps_rdef_str(rdef, rdef_len, name_off, name, sizeof(name))) continue;
            if (res_type == 0u && res_cb_cnt < 16u && bind_pt < 16u) {
                ps_copy(res_cb_names[res_cb_cnt], name, sizeof(res_cb_names[0]));
                res_cb_slots[res_cb_cnt] = (uint8_t)bind_pt;
                ++res_cb_cnt;
            } else if (stage == PS_DXBC_PIXEL) {
                // Scholar's font, GUI and unmasked FeShader variants can have
                // no pixel constant buffer at all. Their t0 names survive RDEF.
                if (res_type == 2u && bind_pt == 0u &&
                    (ps_streq(name, "g_DiffuseTexture") ||
                     ps_streq(name, "g_ColorTexSampler_texture") ||
                     ps_streq(name, "g_Texture0")))
                    out->is_ui = 1u;
                if (ps_strcontains_ci(name, "bloom") || ps_strcontains_ci(name, "tonemap") ||
                    ps_strcontains_ci(name, "colorgrading") || ps_strcontains_ci(name, "lumi"))
                    out->is_tonemap = 1u;
                if (ps_strcontains_ci(name, "fxaa") || ps_strcontains_ci(name, "lumihist") ||
                    ps_strcontains_ci(name, "prevtex1"))
                    out->is_fxaa = 1u;
            }
        }
    }

    if (cb_cnt > 32u || cb_off > rdef_len) return;
    for (uint32_t i = 0; i < cb_cnt; ++i) {
        size_t co = (size_t)cb_off + (size_t)i * cb_stride;
        if (co + 24u > rdef_len) break;
        uint32_t name_off = rd_u32(rdef + co + 0);
        uint32_t var_cnt  = rd_u32(rdef + co + 4);
        uint32_t var_off  = rd_u32(rdef + co + 8);
        char cname[64];
        if (!ps_rdef_str(rdef, rdef_len, name_off, cname, sizeof(cname))) continue;

        uint8_t slot = 0xffu;
        for (uint32_t k = 0; k < res_cb_cnt; ++k) {
            if (ps_streq(res_cb_names[k], cname)) { slot = res_cb_slots[k]; break; }
        }

        if (stage == PS_DXBC_PIXEL) {
            if (ps_streq(cname, "cbFilter")) out->is_filter = 1u;
            else if (ps_streq(cname, "cbFeShaderPS") || ps_streq(cname, "cbPixel") ||
                     ps_streq(cname, "cbParam"))
                out->is_ui = 1u;
            else if (ps_streq(cname, "cbBasePS") || ps_streq(cname, "cbDecal") ||
                     ps_strcontains_ci(cname, "flver") || ps_strcontains_ci(cname, "sfx") ||
                     ps_strcontains_ci(cname, "material"))
                out->is_world_cb = 1u;
        }

        if (var_cnt > 256u || var_off > rdef_len) continue;
        for (uint32_t v = 0; v < var_cnt; ++v) {
            size_t vo = (size_t)var_off + (size_t)v * var_stride;
            if (vo + 16u > rdef_len) break;
            uint32_t vname_off = rd_u32(rdef + vo + 0);
            uint32_t start_off = rd_u32(rdef + vo + 4);
            uint32_t vflags    = rd_u32(rdef + vo + 12);
            char vname[64];
            if (!ps_rdef_str(rdef, rdef_len, vname_off, vname, sizeof(vname))) continue;
            if (stage == PS_DXBC_VERTEX) {
                if (ps_streq(vname, "VC_PrevMatrixWVPT") && (vflags & 2u) &&
                    slot < 16u && start_off % 16u == 0 && rd_u32(rdef + vo + 8) == 64u) {
                    out->prev_clip_slot = slot;
                    out->prev_clip_row = start_off / 16u;
                }
            } else {
                // Both solid and cutout Velomap shaders use the diffuse alpha
                // multiplier. Only the cutout also uses tiling and alpha ref.
                if (vflags & 2u) {
                    if (slot == 0 && start_off == 0 && ps_streq(vname, "FC_DifColMul"))
                        out->velocity_weight = 1u;
                    else if (!ps_streq(vname, "FC_AlphaRef") && !ps_streq(vname, "FC_TextureTilingScale"))
                        out->other_pixel_uniform = 1u;
                }
                if (ps_streq(vname, "g_mCurToPrevScreen") && (vflags & 2u) != 0u &&
                    start_off < 0xffffu) {
                    out->has_cur_to_prev = 1u;
                    out->cur_to_prev_offset = (uint16_t)start_off;
                    out->cur_to_prev_slot = slot;
                }
                if (ps_strcontains_ci(vname, "tonemap") || ps_strcontains_ci(vname, "bloom"))
                    out->is_tonemap = 1u;
                if (ps_strcontains_ci(vname, "fxaa") || ps_strcontains_ci(vname, "rcpframe"))
                    out->is_fxaa = 1u;
            }
        }
    }
}

// ---- Opcode IDs (D3D10/11 SM4/SM5) ----
enum {
    OP_ADD              = 0,
    OP_AND              = 1,
    OP_BREAK            = 2,
    OP_BREAKC           = 3,
    OP_CONTINUE         = 7,
    OP_CONTINUEC        = 8,
    OP_DERIV_RTX        = 11,
    OP_DERIV_RTY        = 12,
    OP_DISCARD          = 13,
    OP_DIV              = 14,
    OP_DP2              = 15,
    OP_DP3              = 16,
    OP_DP4              = 17,
    OP_ELSE             = 18,
    OP_ENDIF            = 21,
    OP_ENDLOOP          = 22,
    OP_EQ               = 24,
    OP_EXP              = 25,
    OP_FRC              = 26,
    OP_FTOI             = 27,
    OP_FTOU             = 28,
    OP_GE               = 29,
    OP_IADD             = 30,
    OP_IF               = 31,
    OP_IEQ              = 32,
    OP_IGE              = 33,
    OP_ILT              = 34,
    OP_IMAD             = 35,
    OP_IMAX             = 36,
    OP_IMIN             = 37,
    OP_IMUL             = 38,
    OP_INE              = 39,
    OP_INEG             = 40,
    OP_ISHL             = 41,
    OP_ISHR             = 42,
    OP_ITOF             = 43,
    OP_LD               = 45,
    OP_LOG              = 47,
    OP_LOOP             = 48,
    OP_LT               = 49,
    OP_MAD              = 50,
    OP_MIN              = 51,
    OP_MAX              = 52,
    OP_CUSTOMDATA       = 53,
    OP_MOV              = 54,
    OP_MOVC             = 55,
    OP_MUL              = 56,
    OP_NE               = 57,
    OP_NOP              = 58,
    OP_NOT              = 59,
    OP_OR               = 60,
    OP_RET              = 62,
    OP_ROUND_NE         = 64,
    OP_ROUND_NI         = 65,
    OP_ROUND_PI         = 66,
    OP_ROUND_Z          = 67,
    OP_RSQ              = 68,
    OP_SAMPLE           = 69,
    OP_SAMPLE_C         = 70,
    OP_SAMPLE_C_LZ      = 71,
    OP_SAMPLE_L         = 72,
    OP_SAMPLE_B         = 74,
    OP_SQRT             = 75,
    OP_SINCOS           = 77,
    OP_ULT              = 79,
    OP_UGE              = 80,
    OP_UMUL             = 81,
    OP_UMAD             = 82,
    OP_UMAX             = 83,
    OP_UMIN             = 84,
    OP_USHR             = 85,
    OP_UTOF             = 86,
    OP_XOR              = 87,
    OP_DCL_RESOURCE     = 88,
    OP_DCL_CONSTANTBUF  = 89,
    OP_DCL_SAMPLER      = 90,
    OP_DCL_INPUT        = 95,
    OP_DCL_INPUT_SGV    = 96,
    OP_DCL_INPUT_SIV    = 97,
    OP_DCL_INPUT_PS     = 98,
    OP_DCL_INPUT_PS_SGV = 99,
    OP_DCL_INPUT_PS_SIV = 100,
    OP_DCL_OUTPUT       = 101,
    OP_DCL_OUTPUT_SGV   = 102,
    OP_DCL_OUTPUT_SIV   = 103,
    OP_DCL_TEMPS        = 104,
    OP_DCL_GLOBAL_FLAGS = 106,
    OP_DERIV_RTX_COARSE = 122,
    OP_DERIV_RTX_FINE   = 123,
    OP_DERIV_RTY_COARSE = 124,
    OP_DERIV_RTY_FINE   = 125,
    OP_RCP              = 129,
    OP_BFI              = 140
};

enum {
    OPER_TEMP       = 0,
    OPER_INPUT      = 1,
    OPER_OUTPUT     = 2,
    OPER_IMM32      = 4,
    OPER_SAMPLER    = 6,
    OPER_RESOURCE   = 7,
    OPER_CBUFFER    = 8,
    OPER_ODEPTH     = 12,
    OPER_NULL       = 13
};

enum {
    SV_NONE          = 0,
    SV_POSITION      = 1,
    SV_CLIP_DISTANCE = 2,
    SV_VERTEX_ID     = 6,
    SV_IS_FRONT_FACE = 9
};

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// ---- Freestanding string builder (supports %s, %c, %d, %u, %x, %08x, %zu, %%) ----
typedef struct StrBuf {
    char  *data;
    size_t cap;
    size_t len;
    int    overflow;
} StrBuf;

static void sb_init(StrBuf *sb, char *buf, size_t cap) {
    sb->data = buf;
    sb->cap = cap;
    sb->len = 0;
    sb->overflow = 0;
    if (buf && cap) buf[0] = '\0';
}

static void sb_finish(StrBuf *sb) {
    if (!sb->data || !sb->cap) return;
    size_t term = (sb->len < sb->cap) ? sb->len : (sb->cap - 1u);
    sb->data[term] = '\0';
}

static inline void sb_putc(StrBuf *sb, char c) {
    if (sb->data && sb->len + 1 < sb->cap) {
        sb->data[sb->len] = c;
    } else {
        sb->overflow = 1;
    }
    sb->len++;
}

static void sb_putn(StrBuf *sb, const char *s, size_t n) {
    if (!s || !n) return;
    if (sb->data && sb->len + 1 < sb->cap) {
        size_t avail = sb->cap - 1u - sb->len;
        size_t copy = n <= avail ? n : avail;
        ps_copy(sb->data + sb->len, s, copy);
        if (copy < n) sb->overflow = 1;
    } else {
        sb->overflow = 1;
    }
    sb->len += n;
}

static void sb_puts(StrBuf *sb, const char *s) {
    if (!s) return;
    size_t n = 0;
    while (s[n]) ++n;
    sb_putn(sb, s, n);
}

static void sb_putu64(StrBuf *sb, uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0) { sb_putc(sb, '0'); return; }
    while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) sb_putc(sb, tmp[--n]);
}

static void sb_puti32(StrBuf *sb, int32_t v) {
    if (v < 0) {
        sb_putc(sb, '-');
        uint64_t uv = (uint64_t)(-(int64_t)v);
        sb_putu64(sb, uv);
    } else {
        sb_putu64(sb, (uint64_t)v);
    }
}

static void sb_puthex(StrBuf *sb, uint32_t v, int width) {
    static const char HEX[] = "0123456789abcdef";
    char tmp[8];
    int n = 0;
    if (v == 0 && width == 0) { sb_putc(sb, '0'); return; }
    while (v || n < width) {
        tmp[n++] = HEX[v & 0xfu];
        v >>= 4;
    }
    while (n > 0) sb_putc(sb, tmp[--n]);
}

static void sb_vappendf(StrBuf *sb, const char *fmt, va_list ap) {
    while (*fmt) {
        if (*fmt != '%') {
            const char *start = fmt;
            while (*fmt && *fmt != '%') ++fmt;
            sb_putn(sb, start, (size_t)(fmt - start));
            continue;
        }
        ++fmt;
        int pad_hex = 0;
        if (fmt[0] == '0' && fmt[1] == '8' && fmt[2] == 'x') {
            pad_hex = 8;
            fmt += 2;
        }
        if (*fmt == '%') {
            sb_putc(sb, '%');
        } else if (*fmt == 's') {
            sb_puts(sb, va_arg(ap, const char *));
        } else if (*fmt == 'c') {
            sb_putc(sb, (char)va_arg(ap, int));
        } else if (*fmt == 'd') {
            sb_puti32(sb, va_arg(ap, int32_t));
        } else if (*fmt == 'u') {
            sb_putu64(sb, (uint64_t)va_arg(ap, uint32_t));
        } else if (*fmt == 'x') {
            sb_puthex(sb, va_arg(ap, uint32_t), pad_hex);
        } else if (*fmt == 'z' && fmt[1] == 'u') {
            ++fmt;
            sb_putu64(sb, (uint64_t)va_arg(ap, size_t));
        }
        if (*fmt) ++fmt;
    }
}

static void sb_appendf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    sb_vappendf(sb, fmt, ap);
    va_end(ap);
}

static void buf_fmt(char *dst, size_t cap, const char *fmt, ...) {
    StrBuf sb;
    sb_init(&sb, dst, cap);
    va_list ap;
    va_start(ap, fmt);
    sb_vappendf(&sb, fmt, ap);
    va_end(ap);
    sb_finish(&sb);
}

static void set_err(char *err, size_t cap, const char *fmt, ...) {
    if (!err || !cap) return;
    StrBuf sb;
    sb_init(&sb, err, cap);
    va_list ap;
    va_start(ap, fmt);
    sb_vappendf(&sb, fmt, ap);
    va_end(ap);
    sb_finish(&sb);
}

// ---- Decoded operand ----
typedef struct Operand {
    uint32_t type;
    uint32_t num_comp;
    uint32_t sel_mode;
    uint8_t  mask;
    uint8_t  swz[4];
    uint8_t  neg;
    uint8_t  abs_mod;
    uint32_t idx_dim;
    uint32_t idx_val[2];
    uint8_t  has_rel[2];
    uint32_t rel_reg[2];
    uint8_t  rel_lane[2];
    uint32_t imm[4];
} Operand;

static inline uint32_t shex_word(const uint8_t *shex, size_t idx) {
    return rd_u32(shex + idx * 4u);
}

static int decode_operand(const uint8_t *shex, size_t total, size_t *pos, Operand *out) {
    if (*pos >= total) return -1;
    ps_zero(out, sizeof(*out));
    uint32_t tok = shex_word(shex, (*pos)++);
    out->num_comp = tok & 3u;
    out->sel_mode = (tok >> 2) & 3u;
    out->type = (tok >> 12) & 0xffu;
    out->idx_dim = (tok >> 20) & 3u;

    if (out->num_comp == 2u) {
        if (out->sel_mode == 0u) {
            out->mask = (uint8_t)((tok >> 4) & 0xfu);
            for (int i = 0; i < 4; ++i) out->swz[i] = (uint8_t)i;
        } else if (out->sel_mode == 1u) {
            for (int i = 0; i < 4; ++i) out->swz[i] = (uint8_t)((tok >> (4 + 2 * i)) & 3u);
        } else if (out->sel_mode == 2u) {
            uint8_t c = (uint8_t)((tok >> 4) & 3u);
            for (int i = 0; i < 4; ++i) out->swz[i] = c;
        }
    } else if (out->num_comp == 1u || out->type == OPER_ODEPTH) {
        out->mask = 1u;
    }

    uint32_t ext = (tok >> 31) & 1u;
    while (ext) {
        if (*pos >= total) return -1;
        uint32_t et = shex_word(shex, (*pos)++);
        if ((et & 0x3fu) == 1u) {
            uint32_t mod = (et >> 6) & 0xffu;
            if (mod & 1u) out->neg = 1;
            if (mod & 2u) out->abs_mod = 1;
        }
        ext = (et >> 31) & 1u;
    }

    if (out->type == OPER_IMM32) {
        uint32_t n = (out->num_comp == 1u) ? 1u : ((out->num_comp == 2u) ? 4u : 0u);
        if (*pos + n > total) return -1;
        for (uint32_t i = 0; i < n; ++i) out->imm[i] = shex_word(shex, (*pos)++);
        if (n == 1u) out->imm[1] = out->imm[2] = out->imm[3] = out->imm[0];
        return 0;
    }

    if (out->idx_dim > 2u) return -1;
    for (uint32_t d = 0; d < out->idx_dim; ++d) {
        uint32_t rep = (tok >> (22u + 3u * d)) & 7u;
        if (rep == 0u) {
            if (*pos >= total) return -1;
            out->idx_val[d] = shex_word(shex, (*pos)++);
        } else if (rep == 2u || rep == 3u) {
            if (rep == 3u) {
                if (*pos >= total) return -1;
                out->idx_val[d] = shex_word(shex, (*pos)++);
            }
            Operand rel;
            if (decode_operand(shex, total, pos, &rel) != 0) return -1;
            if (rel.type != OPER_TEMP) return -1;
            out->has_rel[d] = 1;
            out->rel_reg[d] = rel.idx_val[0];
            out->rel_lane[d] = rel.swz[0];
        } else {
            return -1;
        }
    }
    return 0;
}

// Advance *p to the next non-customdata instruction, skipping extended opcode tokens.
// Returns 1 if an instruction was yielded, 0 at end of stream, -1 on malformed length.
static int next_shex_inst(const uint8_t *shex, size_t word_cnt, size_t *p,
                          uint32_t *tok_out, size_t *q_out, size_t *end_out,
                          char *err_out, size_t err_cap) {
    while (*p < word_cnt) {
        uint32_t tok = shex_word(shex, *p);
        uint32_t op = tok & 0x7ffu;
        if (op == OP_CUSTOMDATA) {
            if (*p + 1 >= word_cnt) { set_err(err_out, err_cap, "Truncated customdata"); return -1; }
            uint32_t len = shex_word(shex, *p + 1);
            if (len < 2 || *p + len > word_cnt) { set_err(err_out, err_cap, "Invalid customdata length"); return -1; }
            *p += len;
            continue;
        }
        uint32_t len = (tok >> 24) & 0x7fu;
        if (len == 0 || *p + len > word_cnt) {
            set_err(err_out, err_cap, "Invalid instruction length at word %zu", *p);
            return -1;
        }
        size_t end_p = *p + len;
        size_t q = *p + 1;
        if (tok & 0x80000000u) {
            while (q < end_p) {
                uint32_t et = shex_word(shex, q++);
                if (!(et & 0x80000000u)) break;
            }
        }
        *p = end_p;
        *tok_out = tok;
        *q_out = q;
        *end_out = end_p;
        return 1;
    }
    return 0;
}

// ---- Signature parsing ----
typedef struct SigEntry {
    char     name[32];
    uint32_t sem_idx;
    uint32_t sysval;
    uint32_t comp_type;
    uint32_t reg;
    uint8_t  mask;
    uint8_t  rw_mask;
} SigEntry;

static int parse_sig(const uint8_t *sig, size_t len, SigEntry *out, uint32_t max_out, uint32_t *count_out) {
    if (!sig || len < 8) return -1;
    uint32_t cnt = rd_u32(sig);
    uint32_t start = rd_u32(sig + 4);
    if (start != 8 || cnt > max_out || start + (size_t)cnt * 24u > len) return -1;
    for (uint32_t i = 0; i < cnt; ++i) {
        const uint8_t *e = sig + start + (size_t)i * 24u;
        uint32_t noff = rd_u32(e);
        if (noff >= len) return -1;
        SigEntry *s = &out[i];
        ps_zero(s, sizeof(*s));
        size_t j = 0;
        while (noff + j < len && sig[noff + j] != 0 && j + 1 < sizeof(s->name)) {
            s->name[j] = (char)sig[noff + j];
            ++j;
        }
        s->name[j] = '\0';
        s->sem_idx   = rd_u32(e + 4);
        s->sysval    = rd_u32(e + 8);
        s->comp_type = rd_u32(e + 12);
        s->reg       = rd_u32(e + 16);
        uint32_t mrw = rd_u32(e + 20);
        s->mask      = (uint8_t)(mrw & 0xfu);
        s->rw_mask   = (uint8_t)((mrw >> 8) & 0xfu);
    }
    *count_out = cnt;
    return 0;
}

static const char LANES[4] = { 'x', 'y', 'z', 'w' };

static int mask_to_lanes(uint8_t mask, char *out) {
    int n = 0;
    for (int i = 0; i < 4; ++i) {
        if (mask & (1u << i)) out[n++] = LANES[i];
    }
    out[n] = '\0';
    return n;
}

static const char *vec_type(const char *base, int n) {
    if (n <= 1) return base;
    if (ps_streq(base, "float")) return n == 2 ? "float2" : (n == 3 ? "float3" : "float4");
    if (ps_streq(base, "int"))   return n == 2 ? "int2"   : (n == 3 ? "int3"   : "int4");
    if (ps_streq(base, "uint"))  return n == 2 ? "uint2"  : (n == 3 ? "uint3"  : "uint4");
    return base;
}

static void fmt_float_word(uint32_t word, char *buf, size_t cap) {
    // Readable literals for the most common exact values; bit-exact hex cast for all others.
    switch (word) {
        case 0x00000000u: buf_fmt(buf, cap, "0.0f");  return;
        case 0x3f800000u: buf_fmt(buf, cap, "1.0f");  return;
        case 0xbf800000u: buf_fmt(buf, cap, "-1.0f"); return;
        case 0x3f000000u: buf_fmt(buf, cap, "0.5f");  return;
        case 0xbf000000u: buf_fmt(buf, cap, "-0.5f"); return;
        case 0x40000000u: buf_fmt(buf, cap, "2.0f");  return;
        case 0xc0000000u: buf_fmt(buf, cap, "-2.0f"); return;
        default:
            buf_fmt(buf, cap, "as_type<float>(0x%08xu)", word);
            return;
    }
}

typedef enum ValKind {
    VAL_FLOAT = 0,
    VAL_INT   = 1,
    VAL_UINT  = 2
} ValKind;

static void fmt_src(const Operand *op, uint8_t active_mask, ValKind kind,
                    char *out, size_t cap) {
    int lanes_idx[4];
    int n = 0;
    for (int i = 0; i < 4; ++i) {
        if (active_mask & (1u << i)) lanes_idx[n++] = i;
    }
    if (n == 0) { buf_fmt(out, cap, "0"); return; }

    if (op->type == OPER_IMM32) {
        char parts[4][40];
        for (int k = 0; k < n; ++k) {
            uint32_t w = op->imm[lanes_idx[k]];
            if (kind == VAL_FLOAT) {
                if (op->abs_mod) w &= 0x7fffffffu;
                if (op->neg) w ^= 0x80000000u;
                fmt_float_word(w, parts[k], sizeof(parts[k]));
            } else if (kind == VAL_INT) {
                int32_t iv = (int32_t)w;
                if (op->neg) iv = (int32_t)(0u - (uint32_t)iv);
                if ((uint32_t)iv == 0x80000000u) buf_fmt(parts[k], sizeof(parts[k]), "int(0x80000000u)");
                else buf_fmt(parts[k], sizeof(parts[k]), "%d", iv);
            } else {
                buf_fmt(parts[k], sizeof(parts[k]), "0x%xu", w);
            }
        }
        if (n == 1) {
            buf_fmt(out, cap, "%s", parts[0]);
        } else {
            const char *vt = vec_type(kind == VAL_FLOAT ? "float" : (kind == VAL_INT ? "int" : "uint"), n);
            if (n == 2) buf_fmt(out, cap, "%s(%s, %s)", vt, parts[0], parts[1]);
            else if (n == 3) buf_fmt(out, cap, "%s(%s, %s, %s)", vt, parts[0], parts[1], parts[2]);
            else buf_fmt(out, cap, "%s(%s, %s, %s, %s)", vt, parts[0], parts[1], parts[2], parts[3]);
        }
        return;
    }

    char base[96];
    if (op->type == OPER_TEMP) {
        buf_fmt(base, sizeof(base), "r%u", op->idx_val[0]);
    } else if (op->type == OPER_INPUT) {
        buf_fmt(base, sizeof(base), "v%u", op->idx_val[0]);
    } else if (op->type == OPER_OUTPUT) {
        buf_fmt(base, sizeof(base), "o%u", op->idx_val[0]);
    } else if (op->type == OPER_CBUFFER) {
        if (op->has_rel[1]) {
            if (op->idx_val[1] != 0) {
                buf_fmt(base, sizeof(base), "cb%u[as_type<int>(r%u.%c) + %u]",
                        op->idx_val[0], op->rel_reg[1], LANES[op->rel_lane[1]], op->idx_val[1]);
            } else {
                buf_fmt(base, sizeof(base), "cb%u[as_type<int>(r%u.%c)]",
                        op->idx_val[0], op->rel_reg[1], LANES[op->rel_lane[1]]);
            }
        } else {
            buf_fmt(base, sizeof(base), "cb%u[%u]", op->idx_val[0], op->idx_val[1]);
        }
    } else {
        buf_fmt(base, sizeof(base), "float4(0.0f)");
    }

    char swz[5];
    for (int k = 0; k < n; ++k) swz[k] = LANES[op->swz[lanes_idx[k]]];
    swz[n] = '\0';

    char raw[128];
    buf_fmt(raw, sizeof(raw), "%s.%s", base, swz);

    if (kind == VAL_FLOAT) {
        if (op->abs_mod && op->neg) buf_fmt(out, cap, "(-abs(%s))", raw);
        else if (op->abs_mod) buf_fmt(out, cap, "abs(%s)", raw);
        else if (op->neg) buf_fmt(out, cap, "(-%s)", raw);
        else buf_fmt(out, cap, "%s", raw);
    } else if (kind == VAL_INT) {
        const char *vt = vec_type("int", n);
        if (op->neg) buf_fmt(out, cap, "(-as_type<%s>(%s))", vt, raw);
        else buf_fmt(out, cap, "as_type<%s>(%s)", vt, raw);
    } else {
        const char *vt = vec_type("uint", n);
        buf_fmt(out, cap, "as_type<%s>(%s)", vt, raw);
    }
}

static void fmt_dest(const Operand *op, char *out, size_t cap) {
    if (op->type == OPER_ODEPTH) {
        buf_fmt(out, cap, "oDepth");
        return;
    }
    char lanes[5];
    mask_to_lanes(op->mask, lanes);
    if (op->type == OPER_TEMP) buf_fmt(out, cap, "r%u.%s", op->idx_val[0], lanes);
    else if (op->type == OPER_OUTPUT) buf_fmt(out, cap, "o%u.%s", op->idx_val[0], lanes);
    else buf_fmt(out, cap, "_invalid");
}

// Recognize the four dot products that project the previous skinned position.
// The register allocation and row order differ between velocity programs.
static int previous_clip_lane(const RdefInfo *rdi, const Operand *args) {
    uint8_t mask = args[0].mask;
    if (!mask || (mask & (mask - 1u)) || rdi->prev_clip_slot == 0xffu) return -1;
    for (unsigned i = 1; i <= 2; ++i) {
        const Operand *src = &args[i];
        if (src->type != OPER_CBUFFER || src->idx_val[0] != rdi->prev_clip_slot ||
            src->has_rel[1]) continue;
        uint32_t row = src->idx_val[1] - rdi->prev_clip_row;
        if (row < 4u) return (int)row;
    }
    return -1;
}

#define PS_MOTION_VARYINGS "#ifdef PS_CAPTURE_MOTION\n" \
    "    float3 motionCurrent [[user(ps_curr_clip)]];\n" \
    "    float4 motionPrevious [[user(ps_prev_clip)]];\n#endif\n"

static void fmt_indent(StrBuf *sb, int depth) {
    for (int i = 0; i < depth; ++i) sb_puts(sb, "    ");
}

static void emit_assign(StrBuf *sb, int indent, const Operand *dst, int sat, const char *expr) {
    char dstr[32];
    fmt_dest(dst, dstr, sizeof(dstr));
    fmt_indent(sb, indent);
    if (sat) sb_appendf(sb, "%s = saturate(%s);\n", dstr, expr);
    else     sb_appendf(sb, "%s = %s;\n", dstr, expr);
}

int PSDxbcToMsl(
    const void *dxbc,
    size_t dxbc_len,
    const char *entry_name,
    char *msl_out,
    size_t msl_cap,
    size_t *msl_len_out,
    PSDxbcShaderInfo *info_out,
    char *err_out,
    size_t err_cap)
{
    if (!dxbc || dxbc_len < 32) {
        set_err(err_out, err_cap, "Invalid DXBC buffer");
        return -1;
    }
    const uint8_t *b = (const uint8_t *)dxbc;
    if (!ps_memeq(b, "DXBC", 4)) {
        set_err(err_out, err_cap, "Missing DXBC magic");
        return -1;
    }
    uint32_t version = rd_u32(b + 20);
    uint32_t total_sz = rd_u32(b + 24);
    uint32_t chunk_cnt = rd_u32(b + 28);
    if (version != 1u || total_sz > dxbc_len || chunk_cnt == 0u || chunk_cnt > 64u ||
        32u + (size_t)chunk_cnt * 4u > total_sz) {
        set_err(err_out, err_cap, "Corrupt DXBC header");
        return -1;
    }

    const uint8_t *isgn = NULL, *osgn = NULL, *shex = NULL, *rdef = NULL;
    size_t isgn_len = 0, osgn_len = 0, shex_len = 0, rdef_len = 0;

    for (uint32_t i = 0; i < chunk_cnt; ++i) {
        uint32_t off = rd_u32(b + 32u + (size_t)i * 4u);
        if (off + 8u > total_sz) {
            set_err(err_out, err_cap, "Truncated DXBC chunk");
            return -1;
        }
        uint32_t clen = rd_u32(b + off + 4u);
        if ((size_t)off + 8u + clen > total_sz) {
            set_err(err_out, err_cap, "DXBC chunk exceeds container size");
            return -1;
        }
        if (ps_memeq(b + off, "ISGN", 4)) { isgn = b + off + 8u; isgn_len = clen; }
        else if (ps_memeq(b + off, "OSGN", 4)) { osgn = b + off + 8u; osgn_len = clen; }
        else if (ps_memeq(b + off, "RDEF", 4)) { rdef = b + off + 8u; rdef_len = clen; }
        else if (ps_memeq(b + off, "SHEX", 4) || ps_memeq(b + off, "SHDR", 4)) {
            shex = b + off + 8u; shex_len = clen;
        }
    }

    if (!isgn || !osgn || !shex || shex_len < 8 || (shex_len & 3u) != 0) {
        set_err(err_out, err_cap, "Missing ISGN/OSGN/SHEX chunk");
        return -1;
    }

    size_t word_cnt = shex_len / 4u;
    uint32_t ver_tok = rd_u32(shex);
    uint32_t prog_words = rd_u32(shex + 4);
    if (prog_words != word_cnt) {
        set_err(err_out, err_cap, "SHEX word count mismatch");
        return -1;
    }
    uint32_t stage = ver_tok >> 16;
    uint32_t major = (ver_tok >> 4) & 0xfu;
    uint32_t minor = ver_tok & 0xfu;
    if (stage != PS_DXBC_PIXEL && stage != PS_DXBC_VERTEX) {
        set_err(err_out, err_cap, "Unsupported shader stage %u", stage);
        return -1;
    }

    SigEntry in_sig[32], out_sig[32];
    uint32_t in_cnt = 0, out_cnt = 0;
    if (parse_sig(isgn, isgn_len, in_sig, 32, &in_cnt) != 0 ||
        parse_sig(osgn, osgn_len, out_sig, 32, &out_cnt) != 0) {
        set_err(err_out, err_cap, "Failed to parse ISGN/OSGN");
        return -1;
    }

    PSDxbcShaderInfo info;
    ps_zero(&info, sizeof(info));
    info.stage = stage;
    info.major = major;
    info.minor = minor;
    info.cur_to_prev_slot = 0xffu;
    info.cur_to_prev_offset = 0xffffu;

    uint32_t temp_count = 0;
    int uses_bfi = 0;
    int has_implicit_2d_sample = 0;
    uint32_t in_reg_mask = 0;
    uint32_t out_reg_mask = 0;
    uint32_t ps_sig_seen = 0;
    uint32_t ps_sig_live = 0;
    uint8_t  ps_interp[32];
    ps_zero(ps_interp, sizeof(ps_interp));
    int pos_in_reg = -1;
    int ff_in_reg = -1;
    int vid_in_reg = -1;
    int pos_out_reg = -1;
    int clip_out_reg = -1;
    int single_uv_reg = -1;
    uint32_t occupied_zw = 0;

    for (uint32_t i = 0; i < in_cnt; ++i) {
        uint32_t r = in_sig[i].reg;
        if (stage == PS_DXBC_PIXEL && r < 32) {
            ps_sig_seen |= (1u << r);
            if (in_sig[i].rw_mask) ps_sig_live |= (1u << r);
        }
        // Skip dead inputs (rw_mask == 0) in both VS and PS so Metal doesn't
        // fetch unused vertex attributes or interpolate unused PSIn varyings / SV_Position.
        if (!in_sig[i].rw_mask) continue;
        if (r < 32) {
            if (in_sig[i].sysval == SV_POSITION) {
                pos_in_reg = (int)r;
                info.uses_position_in = 1;
            } else if (in_sig[i].sysval == SV_IS_FRONT_FACE) {
                ff_in_reg = (int)r;
                info.uses_front_face = 1;
            } else if (in_sig[i].sysval == SV_VERTEX_ID) {
                vid_in_reg = (int)r;
                info.uses_vertex_id = 1;
            } else if (in_sig[i].sysval == SV_CLIP_DISTANCE) {
                set_err(err_out, err_cap, "PS reading SV_ClipDistance is not supported");
                return -1;
            } else {
                in_reg_mask |= (1u << r);
                if (stage == PS_DXBC_VERTEX && info.vs_input_count < 16) {
                    PSDxbcInputAttr *a = &info.vs_inputs[info.vs_input_count++];
                    ps_copy(a->name, in_sig[i].name, sizeof(a->name));
                    a->semantic_index = in_sig[i].sem_idx;
                    a->reg = r;
                    a->sysval = in_sig[i].sysval;
                    a->comp_type = in_sig[i].comp_type;
                    a->mask = in_sig[i].mask;
                    a->rw_mask = in_sig[i].rw_mask;
                }
            }
        }
    }

    for (uint32_t i = 0; i < out_cnt; ++i) {
        uint32_t r = out_sig[i].reg;
        if (stage == PS_DXBC_VERTEX) {
            if (r < 32) {
                out_reg_mask |= (1u << r);
                // Scholar packs a pair of diffuse UVs in TEXCOORD4. The
                // single-UV variant used with SkyDomeMul exports only xy.
                // Only fill lanes absent from the entire packed signature.
                if (out_sig[i].mask & 12u) occupied_zw |= 1u << r;
                if (r == 5 && out_sig[i].sem_idx == 4 && out_sig[i].mask == 3 &&
                    !(out_sig[i].rw_mask & 3u) && ps_streq(out_sig[i].name, "TEXCOORD"))
                    single_uv_reg = (int)r;
                if (out_sig[i].sysval == SV_POSITION) pos_out_reg = (int)r;
                else if (out_sig[i].sysval == SV_CLIP_DISTANCE) {
                    clip_out_reg = (int)r;
                    info.writes_clip_dist = 1;
                }
            }
        } else {
            if (r == 0xffffffffu || ps_streq(out_sig[i].name, "SV_Depth") ||
                ps_streq(out_sig[i].name, "SV_DEPTH")) {
                info.writes_depth = 1;
            } else if (r < 8) {
                info.rtv_mask |= (1u << r);
                out_reg_mask |= (1u << r);
            }
        }
    }

    RdefInfo rdi;
    parse_rdef(rdef, rdef_len, stage, &rdi);
    uint32_t prev_clip_mask = 0;
    // Pass 1: Scan declarations, projection rows, sample_c and bfi.
    size_t p = 2;
    uint32_t tok = 0;
    size_t q = 0, end_p = 0;
    int step;
    while ((step = next_shex_inst(shex, word_cnt, &p, &tok, &q, &end_p, err_out, err_cap)) > 0) {
        uint32_t op = tok & 0x7ffu;
        if (op == OP_DCL_TEMPS) {
            if (q < end_p) temp_count = shex_word(shex, q);
        } else if (op == OP_DP4 && rdi.prev_clip_slot != 0xffu) {
            Operand args[3];
            if (decode_operand(shex, end_p, &q, &args[0]) == 0 &&
                decode_operand(shex, end_p, &q, &args[1]) == 0 &&
                decode_operand(shex, end_p, &q, &args[2]) == 0) {
                int lane = previous_clip_lane(&rdi, args);
                if (lane >= 0) prev_clip_mask |= 1u << lane;
            }
        } else if (op == OP_DCL_CONSTANTBUF) {
            Operand cb;
            if (decode_operand(shex, end_p, &q, &cb) == 0 && cb.type == OPER_CBUFFER && cb.idx_val[0] < 16) {
                info.cb_mask |= (1u << cb.idx_val[0]);
            }
        } else if (op == OP_DCL_RESOURCE) {
            uint32_t dim = (tok >> 11) & 0x1fu;
            Operand t;
            if (decode_operand(shex, end_p, &q, &t) == 0 && t.type == OPER_RESOURCE && t.idx_val[0] < 32) {
                info.srv_mask |= (1u << t.idx_val[0]);
                info.srv_dim[t.idx_val[0]] = (uint8_t)dim;
            }
        } else if (op == OP_DCL_SAMPLER) {
            Operand s;
            if (decode_operand(shex, end_p, &q, &s) == 0 && s.type == OPER_SAMPLER && s.idx_val[0] < 16) {
                info.sampler_mask |= (1u << s.idx_val[0]);
            }
        } else if (op == OP_DCL_INPUT_PS) {
            uint32_t interp = (tok >> 11) & 0xfu;
            Operand inp;
            if (decode_operand(shex, end_p, &q, &inp) == 0 && inp.type == OPER_INPUT && inp.idx_val[0] < 32) {
                ps_interp[inp.idx_val[0]] = (uint8_t)interp;
            }
        } else if (op == OP_DCL_INPUT_PS_SGV) {
            Operand inp;
            if (decode_operand(shex, end_p, &q, &inp) == 0 && q < end_p && shex_word(shex, q) == SV_IS_FRONT_FACE) {
                uint32_t r = inp.idx_val[0];
                if (r < 32 && (!(ps_sig_seen & (1u << r)) || (ps_sig_live & (1u << r)))) {
                    ff_in_reg = (int)r;
                    info.uses_front_face = 1;
                }
            }
        } else if (op == OP_DCL_INPUT_PS_SIV) {
            Operand inp;
            if (decode_operand(shex, end_p, &q, &inp) == 0 && q < end_p && shex_word(shex, q) == SV_POSITION) {
                uint32_t r = inp.idx_val[0];
                if (r < 32 && (!(ps_sig_seen & (1u << r)) || (ps_sig_live & (1u << r)))) {
                    pos_in_reg = (int)r;
                    info.uses_position_in = 1;
                }
            }
        } else if (op == OP_DCL_INPUT_SGV) {
            Operand inp;
            if (decode_operand(shex, end_p, &q, &inp) == 0 && q < end_p && shex_word(shex, q) == SV_VERTEX_ID) {
                vid_in_reg = (int)inp.idx_val[0];
                info.uses_vertex_id = 1;
            }
        } else if (op == OP_SAMPLE_C || op == OP_SAMPLE_C_LZ) {
            Operand dst, coord, res;
            if (decode_operand(shex, end_p, &q, &dst) == 0 &&
                decode_operand(shex, end_p, &q, &coord) == 0 &&
                decode_operand(shex, end_p, &q, &res) == 0 &&
                res.type == OPER_RESOURCE && res.idx_val[0] < 32) {
                info.depth_srv_mask |= (1u << res.idx_val[0]);
            }
        } else if (op == OP_LD) {
            Operand dst, coord, res;
            if (decode_operand(shex, end_p, &q, &dst) == 0 &&
                decode_operand(shex, end_p, &q, &coord) == 0 &&
                decode_operand(shex, end_p, &q, &res) == 0 &&
                res.type == OPER_RESOURCE && res.idx_val[0] < 32) {
                info.ld_srv_mask |= (1u << res.idx_val[0]);
            }
        } else if (op == OP_SAMPLE) {
            Operand dst, coord, res;
            if (decode_operand(shex, end_p, &q, &dst) == 0 &&
                decode_operand(shex, end_p, &q, &coord) == 0 &&
                decode_operand(shex, end_p, &q, &res) == 0 &&
                res.type == OPER_RESOURCE && res.idx_val[0] < 32 &&
                info.srv_dim[res.idx_val[0]] == PS_DXBC_DIM_TEXTURE2D) {
                has_implicit_2d_sample = 1;
            }
        } else if (op == OP_BFI) {
            uses_bfi = 1;
        }
    }
    if (step < 0) return -1;

    // Classify shader role from live RDEF reflection (no magic shader hashes).
    info.cur_to_prev_slot = rdi.cur_to_prev_slot;
    info.cur_to_prev_offset = rdi.cur_to_prev_offset;
    if (stage == PS_DXBC_VERTEX) {
        if (pos_out_reg >= 0 && prev_clip_mask == 15u) info.shader_role = PS_DXBC_ROLE_VELOMAP_VS;
    } else {
        int has_tex3d = 0, has_tex1d_arr = 0;
        for (uint32_t i = 0; i < 32; ++i) {
            if (!(info.srv_mask & (1u << i))) continue;
            if (info.srv_dim[i] == PS_DXBC_DIM_TEXTURE3D) has_tex3d = 1;
            if (info.srv_dim[i] == PS_DXBC_DIM_TEXTURE1DARRAY) has_tex1d_arr = 1;
        }
        if (rdi.is_fxaa) {
            info.shader_role = PS_DXBC_ROLE_FXAA_PS;
        } else if (rdi.has_cur_to_prev) {
            info.shader_role = PS_DXBC_ROLE_CMB_PS;
        } else if ((has_tex3d && !rdi.is_world_cb && !rdi.is_ui) ||
                   (rdi.is_filter && rdi.is_tonemap)) {
            info.shader_role = PS_DXBC_ROLE_TONEMAP_PS;
        } else if (rdi.is_ui && !rdi.is_filter && !rdi.is_world_cb) {
            info.shader_role = PS_DXBC_ROLE_UI_PS;
        } else if (!rdi.is_filter && !rdi.is_ui && !has_tex1d_arr && !info.depth_srv_mask &&
                   has_implicit_2d_sample && rdi.is_world_cb && !(info.cb_mask & (1u << 15))) {
            info.shader_role = PS_DXBC_ROLE_WORLD_PS;
            info.has_mip_bias = 1u;
        }
        if (rdi.velocity_weight && !rdi.other_pixel_uniform && (in_reg_mask & 6u) == 6u &&
            info.rtv_mask == 1u && !info.writes_depth && !(info.cb_mask & (1u << 14)))
            info.shader_role = PS_DXBC_ROLE_VELOMAP_PS;
    }

    const char *fn_name = (entry_name && entry_name[0]) ? entry_name :
                          (stage == PS_DXBC_VERTEX ? "vsMain" : "psMain");

    StrBuf sb;
    sb_init(&sb, msl_out, msl_cap);

    sb_puts(&sb, "#include <metal_stdlib>\nusing namespace metal;\n\n");
    if (uses_bfi) {
        sb_puts(&sb,
            "#ifndef PS_BFI_DEFINED\n"
            "#define PS_BFI_DEFINED\n"
            "static inline uint ps_bfi(uint width, uint offset, uint ins, uint base) {\n"
            "    uint w = width & 31u;\n"
            "    uint o = offset & 31u;\n"
            "    if (w == 0u) return base;\n"
            "    uint mask = ((1u << w) - 1u) << o;\n"
            "    return ((ins << o) & mask) | (base & ~mask);\n"
            "}\n"
            "#endif\n\n");
    }

    if (stage == PS_DXBC_VERTEX) {
        if (info.vs_input_count > 0) {
            sb_appendf(&sb, "struct %s_In {\n", fn_name);
            for (uint32_t i = 0; i < info.vs_input_count; ++i) {
                const PSDxbcInputAttr *a = &info.vs_inputs[i];
                const char *t = (a->comp_type == PS_DXBC_COMP_UINT32) ? "uint4" :
                                (a->comp_type == PS_DXBC_COMP_SINT32) ? "int4" : "float4";
                sb_appendf(&sb, "    %s a%u [[attribute(%u)]];\n", t, a->reg, a->reg);
            }
            sb_puts(&sb, "};\n\n");
        }
        sb_appendf(&sb, "struct %s_Out {\n", fn_name);
        for (uint32_t r = 0; r < 32; ++r) {
            if (!(out_reg_mask & (1u << r))) continue;
            if ((int)r == pos_out_reg) {
                sb_appendf(&sb, "    float4 o%u [[position]];\n", r);
            } else if ((int)r == clip_out_reg) {
                sb_appendf(&sb, "    float clip%u [[clip_distance]];\n", r);
            } else {
                sb_appendf(&sb, "    float4 o%u [[user(locn%u)]];\n", r, r);
            }
        }
        if (info.shader_role == PS_DXBC_ROLE_VELOMAP_VS) sb_puts(&sb, PS_MOTION_VARYINGS);
        sb_puts(&sb, "};\n\n");
    } else {
        int has_stage_in = (in_reg_mask != 0) || (pos_in_reg >= 0);
        if (has_stage_in) {
            sb_appendf(&sb, "struct %s_In {\n", fn_name);
            if (pos_in_reg >= 0) {
                sb_appendf(&sb, "    float4 v%d [[position]];\n", pos_in_reg);
            }
            for (uint32_t r = 0; r < 32; ++r) {
                if (!(in_reg_mask & (1u << r))) continue;
                const char *iq = "";
                switch (ps_interp[r]) {
                    case 1u: iq = " [[flat]]"; break;
                    case 3u: iq = " [[centroid_perspective]]"; break;
                    case 4u: iq = " [[center_no_perspective]]"; break;
                    case 5u: iq = " [[centroid_no_perspective]]"; break;
                    case 6u: iq = " [[sample_perspective]]"; break;
                    case 7u: iq = " [[sample_no_perspective]]"; break;
                    default: break;
                }
                sb_appendf(&sb, "    float4 v%u [[user(locn%u)]]%s;\n", r, r, iq);
            }
            if (info.shader_role == PS_DXBC_ROLE_VELOMAP_PS) sb_puts(&sb, PS_MOTION_VARYINGS);
            sb_puts(&sb, "};\n\n");
        }
        sb_appendf(&sb, "struct %s_Out {\n", fn_name);
        for (uint32_t r = 0; r < 8; ++r) {
            if (info.rtv_mask & (1u << r)) {
                sb_appendf(&sb, "    float4 o%u [[color(%u)]];\n", r, r);
            }
        }
        if (info.writes_depth) {
            sb_puts(&sb, "    float depth [[depth(any)]];\n");
        }
        if (info.shader_role == PS_DXBC_ROLE_VELOMAP_PS)
            sb_puts(&sb, "#ifdef PS_CAPTURE_MOTION\n    float4 motion [[color(1)]];\n#endif\n");
        sb_puts(&sb, "};\n\n");
    }

    sb_appendf(&sb, "%s %s_Out %s(",
               stage == PS_DXBC_VERTEX ? "vertex" : "fragment",
               fn_name,
               fn_name);
    int arg_n = 0;
    if (stage == PS_DXBC_VERTEX) {
        if (info.vs_input_count > 0) {
            sb_appendf(&sb, "\n    %s_In stage [[stage_in]]", fn_name);
            arg_n++;
        }
        if (info.uses_vertex_id) {
            sb_appendf(&sb, "%s\n    uint sv_vid [[vertex_id]]", arg_n ? "," : "");
            arg_n++;
        }
    } else {
        if (in_reg_mask != 0 || pos_in_reg >= 0) {
            sb_appendf(&sb, "\n    %s_In stage [[stage_in]]", fn_name);
            arg_n++;
        }
        if (info.uses_front_face) {
            sb_appendf(&sb, "%s\n    bool sv_ff [[front_facing]]", arg_n ? "," : "");
            arg_n++;
        }
    }

    for (uint32_t i = 0; i < 16; ++i) {
        if (info.cb_mask & (1u << i)) {
            sb_appendf(&sb, "%s\n    constant float4 *cb%u [[buffer(%u)]]", arg_n ? "," : "", i, i);
            arg_n++;
        }
    }
    if (stage == PS_DXBC_PIXEL && info.has_mip_bias) {
        sb_appendf(&sb, "%s\n    constant float &ps_mip_bias [[buffer(15)]]", arg_n ? "," : "");
        arg_n++;
    }
    if (info.shader_role == PS_DXBC_ROLE_VELOMAP_PS)
        sb_puts(&sb, "\n#ifdef PS_CAPTURE_MOTION\n    , constant float &ps_mesh_sign [[buffer(14)]]\n#endif\n");
    for (uint32_t i = 0; i < 32; ++i) {
        if (!(info.srv_mask & (1u << i))) continue;
        const char *tt = "texture2d<float>";
        if (info.depth_srv_mask & (1u << i)) {
            tt = "depth2d<float>";
        } else {
            switch (info.srv_dim[i]) {
                case PS_DXBC_DIM_TEXTURE2D:      tt = "texture2d<float>"; break;
                case PS_DXBC_DIM_TEXTURECUBE:    tt = "texturecube<float>"; break;
                case PS_DXBC_DIM_TEXTURE3D:      tt = "texture3d<float>"; break;
                case PS_DXBC_DIM_TEXTURE1DARRAY: tt = "texture1d_array<float>"; break;
                case PS_DXBC_DIM_TEXTURE1D:      tt = "texture1d<float>"; break;
                case PS_DXBC_DIM_TEXTURE2DARRAY: tt = "texture2d_array<float>"; break;
                default:
                    set_err(err_out, err_cap, "Unsupported resource dim %u on t%u", info.srv_dim[i], i);
                    return -1;
            }
        }
        sb_appendf(&sb, "%s\n    %s t%u [[texture(%u)]]", arg_n ? "," : "", tt, i, i);
        arg_n++;
    }
    for (uint32_t i = 0; i < 16; ++i) {
        if (info.sampler_mask & (1u << i)) {
            sb_appendf(&sb, "%s\n    sampler s%u [[sampler(%u)]]", arg_n ? "," : "", i, i);
            arg_n++;
        }
    }
    sb_puts(&sb, ") {\n");
    if (info.shader_role == PS_DXBC_ROLE_VELOMAP_VS)
        sb_puts(&sb, "#ifdef PS_CAPTURE_MOTION\n    float4 ps_prev_clip = float4(0.0f);\n#endif\n");
    if (info.shader_role == PS_DXBC_ROLE_VELOMAP_PS)
        sb_puts(&sb, "#ifdef PS_CAPTURE_MOTION\n"
                     "    float ps_view_z = stage.motionCurrent.z;\n"
                     "    float ps_footprint = 0.5f * fwidth(ps_view_z) + abs(ps_view_z) / 1024.0f;\n"
                     "#endif\n");

    for (uint32_t i = 0; i < temp_count; ++i) {
        sb_appendf(&sb, "    float4 r%u = float4(0.0f);\n", i);
    }
    if (stage == PS_DXBC_VERTEX) {
        for (uint32_t i = 0; i < info.vs_input_count; ++i) {
            const PSDxbcInputAttr *a = &info.vs_inputs[i];
            if (a->comp_type == PS_DXBC_COMP_UINT32 || a->comp_type == PS_DXBC_COMP_SINT32) {
                sb_appendf(&sb, "    float4 v%u = as_type<float4>(stage.a%u);\n", a->reg, a->reg);
            } else {
                sb_appendf(&sb, "    float4 v%u = stage.a%u;\n", a->reg, a->reg);
            }
        }
        if (info.uses_vertex_id && vid_in_reg >= 0) {
            sb_appendf(&sb, "    float4 v%d = as_type<float4>(uint4(sv_vid, 0u, 0u, 0u));\n", vid_in_reg);
        }
        for (uint32_t r = 0; r < 32; ++r) {
            if (out_reg_mask & (1u << r)) {
                sb_appendf(&sb, "    float4 o%u = float4(0.0f);\n", r);
            }
        }
    } else {
        if (pos_in_reg >= 0) {
            sb_appendf(&sb, "    float4 v%d = stage.v%d;\n", pos_in_reg, pos_in_reg);
        }
        for (uint32_t r = 0; r < 32; ++r) {
            if (in_reg_mask & (1u << r)) {
                sb_appendf(&sb, "    float4 v%u = stage.v%u;\n", r, r);
            }
        }
        if (info.uses_front_face && ff_in_reg >= 0) {
            sb_appendf(&sb, "    float4 v%d = as_type<float4>(uint4(sv_ff ? 0xffffffffu : 0u));\n", ff_in_reg);
        }
        for (uint32_t r = 0; r < 8; ++r) {
            if (info.rtv_mask & (1u << r)) {
                sb_appendf(&sb, "    float4 o%u = float4(0.0f);\n", r);
            }
        }
        if (info.writes_depth) {
            sb_puts(&sb, "    float oDepth = 0.0f;\n");
        }
    }

    // Pass 2: Emit Body
    int indent = 1;
    p = 2;
    while (next_shex_inst(shex, word_cnt, &p, &tok, &q, &end_p, err_out, err_cap) > 0) {
        uint32_t op = tok & 0x7ffu;
        if (op == OP_NOP || (op >= 88u && op <= 106u)) continue;

        int sat = (tok & 0x2000u) != 0;
        int test_nz = ((tok >> 18) & 1u) != 0;

        Operand a[6];
        int argc = 0;
        while (q < end_p) {
            if (argc >= 6 || decode_operand(shex, end_p, &q, &a[argc]) != 0) {
                set_err(err_out, err_cap, "Operand decode failed on op %u", op);
                return -1;
            }
            argc++;
        }

        char s0[160], s1[160], s2[160], s3[160], expr[512];

        switch (op) {
            case OP_RET: {
                if (stage == PS_DXBC_VERTEX) {
                    fmt_indent(&sb, indent); sb_appendf(&sb, "%s_Out _res;\n", fn_name);
                    for (uint32_t r = 0; r < 32; ++r) {
                        if (!(out_reg_mask & (1u << r))) continue;
                        fmt_indent(&sb, indent);
                        if ((int)r == clip_out_reg)
                            sb_appendf(&sb, "_res.clip%u = o%u.x;\n", r, r);
                        else if ((int)r == single_uv_reg && !(occupied_zw & (1u << r)))
                            sb_appendf(&sb, "_res.o%u = o%u.xyxy;\n", r, r);
                        else
                            sb_appendf(&sb, "_res.o%u = o%u;\n", r, r);
                    }
                    if (info.shader_role == PS_DXBC_ROLE_VELOMAP_VS)
                        sb_appendf(&sb, "#ifdef PS_CAPTURE_MOTION\n"
                                       "    _res.motionCurrent = o%d.xyw;\n"
                                       "    _res.motionPrevious = ps_prev_clip;\n#endif\n", pos_out_reg);
                    fmt_indent(&sb, indent); sb_puts(&sb, "return _res;\n");
                } else {
                    fmt_indent(&sb, indent); sb_appendf(&sb, "%s_Out _res;\n", fn_name);
                    for (uint32_t r = 0; r < 8; ++r) {
                        if (info.rtv_mask & (1u << r)) {
                            fmt_indent(&sb, indent);
                            sb_appendf(&sb, "_res.o%u = o%u;\n", r, r);
                        }
                    }
                    if (info.writes_depth) {
                        fmt_indent(&sb, indent);
                        sb_puts(&sb, "_res.depth = oDepth;\n");
                    }
                    // Interpolate both homogeneous positions before dividing.
                    // Keep the original blur output, alpha test and depth test.
                    if (info.shader_role == PS_DXBC_ROLE_VELOMAP_PS)
                        sb_puts(&sb, "#ifdef PS_CAPTURE_MOTION\n"
                                     "    float4 prev = stage.motionPrevious;\n"
                                     "    _res.motion = float4(0.0f);\n"
                                     "    if (ps_view_z > 0.0f && prev.w > 0.0f && prev.z >= 0.0f) {\n"
                                     "        float2 delta = stage.motionCurrent.xy / ps_view_z - prev.xy / prev.w;\n"
                                     "        _res.motion = float4(delta.x, delta.y, ps_view_z, ps_mesh_sign * ps_footprint);\n"
                                     "    }\n#endif\n");
                    fmt_indent(&sb, indent); sb_puts(&sb, "return _res;\n");
                }
                break;
            }

            case OP_MOV: {
                fmt_src(&a[1], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                emit_assign(&sb, indent, &a[0], sat, s0);
                break;
            }

            case OP_MOVC: {
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, VAL_UINT,  s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, VAL_FLOAT, s1, sizeof(s1));
                fmt_src(&a[3], a[0].mask, VAL_FLOAT, s2, sizeof(s2));
                if (n == 1) buf_fmt(expr, sizeof(expr), "((%s != 0u) ? %s : %s)", s0, s1, s2);
                else buf_fmt(expr, sizeof(expr), "select(%s, %s, %s != %s(0u))", s2, s1, s0, vec_type("uint", n));
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            case OP_ADD:
            case OP_MUL:
            case OP_DIV: {
                const char *sym = (op == OP_ADD) ? "+" : (op == OP_MUL ? "*" : "/");
                fmt_src(&a[1], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, VAL_FLOAT, s1, sizeof(s1));
                buf_fmt(expr, sizeof(expr), "(%s %s %s)", s0, sym, s1);
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            case OP_MAD: {
                fmt_src(&a[1], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, VAL_FLOAT, s1, sizeof(s1));
                fmt_src(&a[3], a[0].mask, VAL_FLOAT, s2, sizeof(s2));
                buf_fmt(expr, sizeof(expr), "fma(%s, %s, %s)", s0, s1, s2);
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            case OP_MIN:
            case OP_MAX: {
                const char *fn = (op == OP_MIN) ? "min" : "max";
                fmt_src(&a[1], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, VAL_FLOAT, s1, sizeof(s1));
                buf_fmt(expr, sizeof(expr), "%s(%s, %s)", fn, s0, s1);
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            case OP_DP2:
            case OP_DP3:
            case OP_DP4: {
                uint8_t dmask = (op == OP_DP2) ? 0x3u : (op == OP_DP3 ? 0x7u : 0xfu);
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], dmask, VAL_FLOAT, s0, sizeof(s0));
                fmt_src(&a[2], dmask, VAL_FLOAT, s1, sizeof(s1));
                if (n == 1) buf_fmt(expr, sizeof(expr), "dot(%s, %s)", s0, s1);
                else buf_fmt(expr, sizeof(expr), "%s(dot(%s, %s))", vec_type("float", n), s0, s1);
                emit_assign(&sb, indent, &a[0], sat, expr);
                if (op == OP_DP4 && info.shader_role == PS_DXBC_ROLE_VELOMAP_VS) {
                    int lane = previous_clip_lane(&rdi, a);
                    if (lane >= 0) {
                        char dest[32];
                        fmt_dest(&a[0], dest, sizeof dest);
                        sb_appendf(&sb, "#ifdef PS_CAPTURE_MOTION\n    ps_prev_clip.%c = %s;\n#endif\n",
                                   LANES[lane], dest);
                    }
                }
                break;
            }

            case OP_RSQ:
            case OP_SQRT:
            case OP_LOG:
            case OP_EXP:
            case OP_FRC:
            case OP_ROUND_NE:
            case OP_ROUND_NI:
            case OP_ROUND_PI:
            case OP_ROUND_Z:
            case OP_DERIV_RTX:
            case OP_DERIV_RTX_COARSE:
            case OP_DERIV_RTX_FINE:
            case OP_DERIV_RTY:
            case OP_DERIV_RTY_COARSE:
            case OP_DERIV_RTY_FINE:
            case OP_RCP: {
                const char *fn = "rsqrt";
                switch (op) {
                    case OP_RSQ: fn = "rsqrt"; break;
                    case OP_SQRT: fn = "sqrt"; break;
                    case OP_LOG: fn = "log2"; break;
                    case OP_EXP: fn = "exp2"; break;
                    case OP_FRC: fn = "fract"; break;
                    case OP_ROUND_NE: fn = "rint"; break;
                    case OP_ROUND_NI: fn = "floor"; break;
                    case OP_ROUND_PI: fn = "ceil"; break;
                    case OP_ROUND_Z: fn = "trunc"; break;
                    case OP_DERIV_RTX:
                    case OP_DERIV_RTX_COARSE:
                    case OP_DERIV_RTX_FINE: fn = "dfdx"; break;
                    case OP_DERIV_RTY:
                    case OP_DERIV_RTY_COARSE:
                    case OP_DERIV_RTY_FINE: fn = "dfdy"; break;
                    case OP_RCP: fn = NULL; break;
                }
                fmt_src(&a[1], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                if (fn) buf_fmt(expr, sizeof(expr), "%s(%s)", fn, s0);
                else buf_fmt(expr, sizeof(expr), "(1.0f / %s)", s0);
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            case OP_SINCOS: {
                int has_sin = (a[0].type != OPER_NULL);
                int has_cos = (a[1].type != OPER_NULL);
                if (has_sin && has_cos && a[0].mask == a[1].mask) {
                    char lanes[5];
                    int n = mask_to_lanes(a[0].mask, lanes);
                    const char *vt = vec_type("float", n);
                    fmt_src(&a[2], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                    fmt_indent(&sb, indent);
                    sb_appendf(&sb, "{ %s _cos; %s _sin = sincos(%s, _cos);\n", vt, vt, s0);
                    emit_assign(&sb, indent + 1, &a[0], sat, "_sin");
                    emit_assign(&sb, indent + 1, &a[1], sat, "_cos");
                    fmt_indent(&sb, indent); sb_puts(&sb, "}\n");
                } else if (has_sin && has_cos) {
                    char lanes0[5], lanes1[5];
                    int n0 = mask_to_lanes(a[0].mask, lanes0);
                    int n1 = mask_to_lanes(a[1].mask, lanes1);
                    fmt_src(&a[2], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                    fmt_src(&a[2], a[1].mask, VAL_FLOAT, s1, sizeof(s1));
                    fmt_indent(&sb, indent);
                    sb_appendf(&sb, "{ %s _sa = %s; %s _sb = %s;\n",
                               vec_type("float", n0), s0, vec_type("float", n1), s1);
                    emit_assign(&sb, indent + 1, &a[0], sat, "sin(_sa)");
                    emit_assign(&sb, indent + 1, &a[1], sat, "cos(_sb)");
                    fmt_indent(&sb, indent); sb_puts(&sb, "}\n");
                } else if (has_sin) {
                    fmt_src(&a[2], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                    buf_fmt(expr, sizeof(expr), "sin(%s)", s0);
                    emit_assign(&sb, indent, &a[0], sat, expr);
                } else if (has_cos) {
                    fmt_src(&a[2], a[1].mask, VAL_FLOAT, s0, sizeof(s0));
                    buf_fmt(expr, sizeof(expr), "cos(%s)", s0);
                    emit_assign(&sb, indent, &a[1], sat, expr);
                }
                break;
            }

            case OP_LT:
            case OP_GE:
            case OP_EQ:
            case OP_NE: {
                const char *cmp = (op == OP_LT) ? "<" : (op == OP_GE ? ">=" : (op == OP_EQ ? "==" : "!="));
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, VAL_FLOAT, s1, sizeof(s1));
                if (n == 1)
                    buf_fmt(expr, sizeof(expr), "as_type<float>((%s %s %s) ? 0xffffffffu : 0u)", s0, cmp, s1);
                else
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(select(%s(0u), %s(0xffffffffu), %s %s %s))",
                            vec_type("float", n), vec_type("uint", n), vec_type("uint", n), s0, cmp, s1);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_IEQ:
            case OP_IGE:
            case OP_ILT:
            case OP_INE:
            case OP_ULT:
            case OP_UGE: {
                int uns = (op == OP_ULT || op == OP_UGE);
                const char *cmp = (op == OP_IEQ) ? "==" :
                                  (op == OP_INE) ? "!=" :
                                  (op == OP_ILT || op == OP_ULT) ? "<" : ">=";
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, uns ? VAL_UINT : VAL_INT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, uns ? VAL_UINT : VAL_INT, s1, sizeof(s1));
                if (n == 1)
                    buf_fmt(expr, sizeof(expr), "as_type<float>((%s %s %s) ? 0xffffffffu : 0u)", s0, cmp, s1);
                else
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(select(%s(0u), %s(0xffffffffu), %s %s %s))",
                            vec_type("float", n), vec_type("uint", n), vec_type("uint", n), s0, cmp, s1);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_FTOI:
            case OP_FTOU: {
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, VAL_FLOAT, s0, sizeof(s0));
                buf_fmt(expr, sizeof(expr), "as_type<%s>(%s(%s))",
                        vec_type("float", n),
                        vec_type(op == OP_FTOI ? "int" : "uint", n), s0);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_ITOF:
            case OP_UTOF: {
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, op == OP_ITOF ? VAL_INT : VAL_UINT, s0, sizeof(s0));
                buf_fmt(expr, sizeof(expr), "%s(%s)", vec_type("float", n), s0);
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            case OP_IADD:
            case OP_IMAX:
            case OP_IMIN:
            case OP_UMAX:
            case OP_UMIN: {
                int uns = (op == OP_UMAX || op == OP_UMIN);
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, uns ? VAL_UINT : VAL_INT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, uns ? VAL_UINT : VAL_INT, s1, sizeof(s1));
                if (op == OP_IADD)
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(%s + %s)", vec_type("float", n), s0, s1);
                else
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(%s(%s, %s))",
                            vec_type("float", n), (op == OP_IMAX || op == OP_UMAX) ? "max" : "min", s0, s1);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_INEG: {
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, VAL_INT, s0, sizeof(s0));
                buf_fmt(expr, sizeof(expr), "as_type<%s>(-%s)", vec_type("float", n), s0);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_IMAD:
            case OP_UMAD: {
                ValKind vk = (op == OP_UMAD) ? VAL_UINT : VAL_INT;
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, vk, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, vk, s1, sizeof(s1));
                fmt_src(&a[3], a[0].mask, vk, s2, sizeof(s2));
                buf_fmt(expr, sizeof(expr), "as_type<%s>(%s * %s + %s)", vec_type("float", n), s0, s1, s2);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_IMUL:
            case OP_UMUL: {
                ValKind vk = (op == OP_UMUL) ? VAL_UINT : VAL_INT;
                int has_hi = (a[0].type != OPER_NULL);
                int has_lo = (a[1].type != OPER_NULL);
                uint8_t m = has_lo ? a[1].mask : a[0].mask;
                char lanes[5];
                int n = mask_to_lanes(m, lanes);
                fmt_src(&a[2], m, vk, s0, sizeof(s0));
                fmt_src(&a[3], m, vk, s1, sizeof(s1));
                if (has_hi && has_lo) {
                    const char *it = vec_type(vk == VAL_UINT ? "uint" : "int", n);
                    fmt_indent(&sb, indent);
                    sb_appendf(&sb, "{ %s _ma = %s; %s _mb = %s;\n", it, s0, it, s1);
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(mulhi(_ma, _mb))", vec_type("float", n));
                    emit_assign(&sb, indent + 1, &a[0], 0, expr);
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(_ma * _mb)", vec_type("float", n));
                    emit_assign(&sb, indent + 1, &a[1], 0, expr);
                    fmt_indent(&sb, indent); sb_puts(&sb, "}\n");
                } else if (has_lo) {
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(%s * %s)", vec_type("float", n), s0, s1);
                    emit_assign(&sb, indent, &a[1], 0, expr);
                } else if (has_hi) {
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(mulhi(%s, %s))", vec_type("float", n), s0, s1);
                    emit_assign(&sb, indent, &a[0], 0, expr);
                }
                break;
            }

            case OP_AND:
            case OP_OR:
            case OP_XOR: {
                const char *sym = (op == OP_AND) ? "&" : (op == OP_OR ? "|" : "^");
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, VAL_UINT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, VAL_UINT, s1, sizeof(s1));
                buf_fmt(expr, sizeof(expr), "as_type<%s>(%s %s %s)", vec_type("float", n), s0, sym, s1);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_NOT: {
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, VAL_UINT, s0, sizeof(s0));
                buf_fmt(expr, sizeof(expr), "as_type<%s>(~%s)", vec_type("float", n), s0);
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_ISHL:
            case OP_ISHR:
            case OP_USHR: {
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                fmt_src(&a[1], a[0].mask, op == OP_ISHR ? VAL_INT : VAL_UINT, s0, sizeof(s0));
                fmt_src(&a[2], a[0].mask, VAL_UINT, s1, sizeof(s1));
                if (op == OP_ISHL)
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(%s << (%s & %s(31u)))",
                            vec_type("float", n), s0, s1, vec_type("uint", n));
                else
                    buf_fmt(expr, sizeof(expr), "as_type<%s>(%s >> (%s & %s(31u)))",
                            vec_type("float", n), s0, s1, vec_type("uint", n));
                emit_assign(&sb, indent, &a[0], 0, expr);
                break;
            }

            case OP_BFI: {
                char lanes[5];
                int n = mask_to_lanes(a[0].mask, lanes);
                if (n == 1) {
                    fmt_src(&a[1], a[0].mask, VAL_UINT, s0, sizeof(s0));
                    fmt_src(&a[2], a[0].mask, VAL_UINT, s1, sizeof(s1));
                    fmt_src(&a[3], a[0].mask, VAL_UINT, s2, sizeof(s2));
                    fmt_src(&a[4], a[0].mask, VAL_UINT, s3, sizeof(s3));
                    buf_fmt(expr, sizeof(expr), "as_type<float>(ps_bfi(%s, %s, %s, %s))", s0, s1, s2, s3);
                    emit_assign(&sb, indent, &a[0], 0, expr);
                } else {
                    for (int lane = 0; lane < 4; ++lane) {
                        uint8_t lm = (uint8_t)(1u << lane);
                        if (!(a[0].mask & lm)) continue;
                        Operand d = a[0]; d.mask = lm;
                        fmt_src(&a[1], lm, VAL_UINT, s0, sizeof(s0));
                        fmt_src(&a[2], lm, VAL_UINT, s1, sizeof(s1));
                        fmt_src(&a[3], lm, VAL_UINT, s2, sizeof(s2));
                        fmt_src(&a[4], lm, VAL_UINT, s3, sizeof(s3));
                        buf_fmt(expr, sizeof(expr), "as_type<float>(ps_bfi(%s, %s, %s, %s))", s0, s1, s2, s3);
                        emit_assign(&sb, indent, &d, 0, expr);
                    }
                }
                break;
            }

            case OP_DISCARD: {
                fmt_src(&a[0], 1u, VAL_UINT, s0, sizeof(s0));
                fmt_indent(&sb, indent);
                sb_appendf(&sb, "if (%s %s 0u) discard_fragment();\n", s0, test_nz ? "!=" : "==");
                break;
            }

            case OP_IF: {
                fmt_src(&a[0], 1u, VAL_UINT, s0, sizeof(s0));
                fmt_indent(&sb, indent);
                sb_appendf(&sb, "if (%s %s 0u) {\n", s0, test_nz ? "!=" : "==");
                indent++;
                break;
            }
            case OP_ELSE: {
                if (indent > 1) indent--;
                fmt_indent(&sb, indent);
                sb_puts(&sb, "} else {\n");
                indent++;
                break;
            }
            case OP_ENDIF: {
                if (indent > 1) indent--;
                fmt_indent(&sb, indent);
                sb_puts(&sb, "}\n");
                break;
            }
            case OP_LOOP: {
                fmt_indent(&sb, indent);
                sb_puts(&sb, "while (true) {\n");
                indent++;
                break;
            }
            case OP_ENDLOOP: {
                if (indent > 1) indent--;
                fmt_indent(&sb, indent);
                sb_puts(&sb, "}\n");
                break;
            }
            case OP_BREAK: {
                fmt_indent(&sb, indent);
                sb_puts(&sb, "break;\n");
                break;
            }
            case OP_BREAKC: {
                fmt_src(&a[0], 1u, VAL_UINT, s0, sizeof(s0));
                fmt_indent(&sb, indent);
                sb_appendf(&sb, "if (%s %s 0u) break;\n", s0, test_nz ? "!=" : "==");
                break;
            }
            case OP_CONTINUE: {
                fmt_indent(&sb, indent);
                sb_puts(&sb, "continue;\n");
                break;
            }
            case OP_CONTINUEC: {
                fmt_src(&a[0], 1u, VAL_UINT, s0, sizeof(s0));
                fmt_indent(&sb, indent);
                sb_appendf(&sb, "if (%s %s 0u) continue;\n", s0, test_nz ? "!=" : "==");
                break;
            }

            case OP_SAMPLE:
            case OP_SAMPLE_L:
            case OP_SAMPLE_B:
            case OP_SAMPLE_C:
            case OP_SAMPLE_C_LZ: {
                uint32_t tid = a[2].idx_val[0];
                uint32_t sid = a[3].idx_val[0];
                uint8_t dim = (tid < 32) ? info.srv_dim[tid] : PS_DXBC_DIM_TEXTURE2D;
                int is_cmp = (op == OP_SAMPLE_C || op == OP_SAMPLE_C_LZ);
                int has_lod = (op == OP_SAMPLE_L);
                int has_bias = (op == OP_SAMPLE_B);

                char rswz[5];
                int rn = 0;
                for (int lane = 0; lane < 4; ++lane) {
                    if (a[0].mask & (1u << lane)) rswz[rn++] = LANES[a[2].swz[lane]];
                }
                rswz[rn] = '\0';

                char call[320];
                if (is_cmp) {
                    fmt_src(&a[1], 0x3u, VAL_FLOAT, s0, sizeof(s0));
                    fmt_src(&a[4], 0x1u, VAL_FLOAT, s1, sizeof(s1));
                    if (op == OP_SAMPLE_C_LZ)
                        buf_fmt(call, sizeof(call), "t%u.sample_compare(s%u, %s, %s, level(0))", tid, sid, s0, s1);
                    else
                        buf_fmt(call, sizeof(call), "t%u.sample_compare(s%u, %s, %s)", tid, sid, s0, s1);
                    if (rn <= 1)
                        buf_fmt(expr, sizeof(expr), "(is_null_texture(t%u) ? 0.0f : %s)", tid, call);
                    else
                        buf_fmt(expr, sizeof(expr), "%s(is_null_texture(t%u) ? 0.0f : %s)",
                                vec_type("float", rn), tid, call);
                    emit_assign(&sb, indent, &a[0], sat, expr);
                    break;
                } else if (dim == PS_DXBC_DIM_TEXTURE1DARRAY) {
                    fmt_src(&a[1], 0x1u, VAL_FLOAT, s0, sizeof(s0));
                    fmt_src(&a[1], 0x2u, VAL_FLOAT, s1, sizeof(s1));
                    buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s, uint(rint(%s)))", tid, sid, s0, s1);
                } else if (dim == PS_DXBC_DIM_TEXTURECUBE || dim == PS_DXBC_DIM_TEXTURE3D) {
                    fmt_src(&a[1], 0x7u, VAL_FLOAT, s0, sizeof(s0));
                    if (has_lod) {
                        fmt_src(&a[4], 0x1u, VAL_FLOAT, s1, sizeof(s1));
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s, level(%s))", tid, sid, s0, s1);
                    } else if (has_bias) {
                        fmt_src(&a[4], 0x1u, VAL_FLOAT, s1, sizeof(s1));
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s, bias(%s))", tid, sid, s0, s1);
                    } else {
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s)", tid, sid, s0);
                    }
                } else {
                    fmt_src(&a[1], 0x3u, VAL_FLOAT, s0, sizeof(s0));
                    if (has_lod) {
                        fmt_src(&a[4], 0x1u, VAL_FLOAT, s1, sizeof(s1));
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s, level(%s))", tid, sid, s0, s1);
                    } else if (has_bias) {
                        fmt_src(&a[4], 0x1u, VAL_FLOAT, s1, sizeof(s1));
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s, bias(%s))", tid, sid, s0, s1);
                    } else if (stage == PS_DXBC_VERTEX) {
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s, level(0.0f))", tid, sid, s0);
                    } else if (info.has_mip_bias && dim == PS_DXBC_DIM_TEXTURE2D) {
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s, bias(ps_mip_bias))", tid, sid, s0);
                    } else {
                        buf_fmt(call, sizeof(call), "t%u.sample(s%u, %s)", tid, sid, s0);
                    }
                }

                // Regular color samples rely on the Metal backend binding a 1x1 zero
                // dummy texture for NULL SRVs, avoiding a per-sample branch on the GPU.
                // Keep is_null_texture() for depth sample_c (where sample_compare on a
                // dummy could return 1.0) and for any slot also accessed with OP_LD.
                int need_null = tid >= 32 ||
                                (((info.depth_srv_mask | info.ld_srv_mask) & (1u << tid)) != 0);
                if (need_null) {
                    if (rn <= 1)
                        buf_fmt(expr, sizeof(expr), "(is_null_texture(t%u) ? 0.0f : (%s).%s)", tid, call, rswz);
                    else
                        buf_fmt(expr, sizeof(expr), "(is_null_texture(t%u) ? %s(0.0f) : (%s).%s)",
                                tid, vec_type("float", rn), call, rswz);
                } else {
                    buf_fmt(expr, sizeof(expr), "(%s).%s", call, rswz);
                }
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            case OP_LD: {
                uint32_t tid = a[2].idx_val[0];
                char rswz[5];
                int rn = 0;
                for (int lane = 0; lane < 4; ++lane) {
                    if (a[0].mask & (1u << lane)) rswz[rn++] = LANES[a[2].swz[lane]];
                }
                rswz[rn] = '\0';
                fmt_src(&a[1], 0x3u, VAL_INT, s0, sizeof(s0));
                fmt_src(&a[1], 0x8u, VAL_INT, s1, sizeof(s1));
                char call[320];
                buf_fmt(call, sizeof(call), "t%u.read(uint2(%s), uint(%s))", tid, s0, s1);
                if (rn <= 1)
                    buf_fmt(expr, sizeof(expr), "(is_null_texture(t%u) ? 0.0f : (%s).%s)", tid, call, rswz);
                else
                    buf_fmt(expr, sizeof(expr), "(is_null_texture(t%u) ? %s(0.0f) : (%s).%s)",
                            tid, vec_type("float", rn), call, rswz);
                emit_assign(&sb, indent, &a[0], sat, expr);
                break;
            }

            default:
                set_err(err_out, err_cap, "Unsupported DXBC opcode %u", op);
                return -1;
        }
    }

    sb_puts(&sb, "}\n");
    sb_finish(&sb);

    if (info_out) *info_out = info;
    if (msl_len_out) *msl_len_out = sb.len;
    if (sb.overflow) {
        set_err(err_out, err_cap, "MSL output buffer too small (need %zu bytes)", sb.len + 1);
        return -2;
    }
    return 0;
}
