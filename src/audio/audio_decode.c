// FSB5 audio decoders:
//   - FSB5 Vorbis (mode 15): synthetic OggS framer + external vgmstream table + stb_vorbis
//   - FSB5 MPEG   (mode 11): minimp3 (CC0)
//   - FSB5 PCM8/16/FLOAT (modes 1, 2, 5) & IMA-ADPCM (mode 7)

#include "audio_decode.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_MAX_CHANNELS 2
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "../../third_party/audio/stb_vorbis.c"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_FLOAT_OUTPUT
#define get_bits mp3_internal_get_bits
#include "../../third_party/audio/minimp3.h"
#undef get_bits

#include "../../third_party/audio/coding/libs/vorbis_codebooks_fsb.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// ---- OggS page serializer (standard Ogg CRC32 poly 0x04C11DB7, MSB-first) ----

static uint32_t g_ogg_crc_table[256];

static void ogg_crc_build(void) {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t r = i << 24;
        for (int b = 0; b < 8; ++b) {
            r = (r & 0x80000000u) ? ((r << 1) ^ 0x04C11DB7u) : (r << 1);
        }
        g_ogg_crc_table[i] = r;
    }
}

#ifdef _WIN32
static INIT_ONCE g_ogg_crc_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK ogg_crc_win_cb(PINIT_ONCE o, PVOID p, PVOID *ctx) {
    (void)o; (void)p; (void)ctx;
    ogg_crc_build();
    return TRUE;
}
static void ogg_crc_init(void) {
    InitOnceExecuteOnce(&g_ogg_crc_once, ogg_crc_win_cb, NULL, NULL);
}
#else
static pthread_once_t g_ogg_crc_once = PTHREAD_ONCE_INIT;
static void ogg_crc_init(void) {
    pthread_once(&g_ogg_crc_once, ogg_crc_build);
}
#endif

static uint32_t ogg_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0;
    for (size_t i = 0; i < len; ++i) {
        crc = (crc << 8) ^ g_ogg_crc_table[((crc >> 24) ^ data[i]) & 0xFFu];
    }
    return crc;
}

static void wr_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_u64_le(uint8_t *p, uint64_t v) {
    wr_u32_le(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr_u32_le(p + 4, (uint32_t)(v >> 32));
}

// Emit one OggS page containing 1 or 2 complete packets (each <= 64 KiB, total segments <= 255).
static size_t ogg_write_page(uint8_t *dst, size_t dst_cap, uint8_t flags, uint64_t granule,
                             uint32_t serial, uint32_t seq,
                             const uint8_t *pkt0, size_t len0,
                             const uint8_t *pkt1, size_t len1) {
    size_t seg0 = (len0 / 255) + 1;
    size_t seg1 = pkt1 ? ((len1 / 255) + 1) : 0;
    size_t nseg = seg0 + seg1;
    if (nseg > 255) return 0;
    size_t total = 27 + nseg + len0 + (pkt1 ? len1 : 0);
    if (total > dst_cap) return 0;

    memcpy(dst, "OggS", 4);
    dst[4] = 0; // version
    dst[5] = flags;
    wr_u64_le(dst + 6, granule);
    wr_u32_le(dst + 14, serial);
    wr_u32_le(dst + 18, seq);
    wr_u32_le(dst + 22, 0); // CRC placeholder
    dst[26] = (uint8_t)nseg;

    uint8_t *lacing = dst + 27;
    size_t rem = len0;
    while (rem >= 255) { *lacing++ = 255; rem -= 255; }
    *lacing++ = (uint8_t)rem;
    if (pkt1) {
        rem = len1;
        while (rem >= 255) { *lacing++ = 255; rem -= 255; }
        *lacing++ = (uint8_t)rem;
    }

    uint8_t *body = dst + 27 + nseg;
    if (len0) memcpy(body, pkt0, len0);
    if (pkt1 && len1) memcpy(body + len0, pkt1, len1);

    uint32_t crc = ogg_crc32(dst, total);
    wr_u32_le(dst + 22, crc);
    return total;
}

const uint8_t *ps_vorbis_find_codebook(uint32_t crc32, uint32_t *out_size) {
    for (int i = 0; i < vcb_list_count; ++i) {
        if (vcb_list[i].id == crc32) {
            if (out_size) *out_size = vcb_list[i].size;
            return vcb_list[i].data;
        }
    }
    if (out_size) *out_size = 0;
    return NULL;
}

// ---- IMA-ADPCM tables ----

static const int8_t g_ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int16_t g_ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static int16_t ima_decode_nibble(uint8_t nibble, int32_t *predictor, int32_t *step_idx) {
    int32_t step = g_ima_step_table[*step_idx];
    int32_t diff = step >> 3;
    if (nibble & 1) diff += step >> 2;
    if (nibble & 2) diff += step >> 1;
    if (nibble & 4) diff += step;
    if (nibble & 8) *predictor -= diff;
    else *predictor += diff;
    if (*predictor > 32767) *predictor = 32767;
    if (*predictor < -32768) *predictor = -32768;
    *step_idx += g_ima_index_table[nibble & 0xF];
    if (*step_idx < 0) *step_idx = 0;
    if (*step_idx > 88) *step_idx = 88;
    return (int16_t)*predictor;
}

// ---- Decoder struct ----

enum {
    PS_DEC_PCM_CAP = 2304,     // >= max Vorbis block (2048) and MP3 frame (1152)
    PS_DEC_VORB_PKT_MAX = 16384,
    PS_DEC_MP3_BUF_CAP = 8192,
    PS_DEC_IO_BUF = 4096,
};

struct PsAudioDecoder {
    Fsb5Bank *bank;
    uint32_t sample_index;
    Fsb5Sample info;
    uint32_t mode;
    uint32_t channels;

    uint64_t byte_pos;      // relative to info.data_offset
    uint32_t frame_pos;     // decoded PCM frames emitted so far
    int eof;

    // Read-ahead buffer for sequential packet reads (eliminates 2x pread per Vorbis packet)
    uint8_t  io_buf[PS_DEC_IO_BUF];
    uint64_t io_base;
    uint32_t io_len;

    // Staging PCM buffer (interleaved float32)
    float pcm[PS_DEC_PCM_CAP * 2];
    uint32_t pcm_head;
    uint32_t pcm_count;

    // Vorbis state
    stb_vorbis *vorb;
    uint32_t ogg_seq;
    uint8_t *vorb_pkt;      // PS_DEC_VORB_PKT_MAX
    uint8_t *ogg_page;      // PS_DEC_VORB_PKT_MAX + 512

    // MP3 state
    mp3dec_t mp3;
    uint8_t *mp3_buf;       // PS_DEC_MP3_BUF_CAP
    size_t mp3_len;
};

static int vorbis_init_decoder(PsAudioDecoder *dec) {
    ogg_crc_init();
    uint32_t setup_size = 0;
    const uint8_t *setup = ps_vorbis_find_codebook(dec->info.vorbis_crc32, &setup_size);
    if (!setup || setup_size == 0 || setup_size > 32768u) return 0;

    // 1) Vorbis Identification header (30 bytes)
    uint8_t id_pkt[30];
    memset(id_pkt, 0, sizeof(id_pkt));
    id_pkt[0] = 0x01;
    memcpy(id_pkt + 1, "vorbis", 6);
    wr_u32_le(id_pkt + 7, 0);                     // version
    id_pkt[11] = (uint8_t)dec->channels;
    wr_u32_le(id_pkt + 12, dec->info.sample_rate);
    // bitrates max/nom/min = 0
    id_pkt[28] = (uint8_t)((11u << 4) | 8u);      // blocksize_0 = 256, blocksize_1 = 2048
    id_pkt[29] = 0x01;                            // framing bit

    // 2) Minimal Vorbis Comment header (16 bytes)
    uint8_t cmt_pkt[16];
    memset(cmt_pkt, 0, sizeof(cmt_pkt));
    cmt_pkt[0] = 0x03;
    memcpy(cmt_pkt + 1, "vorbis", 6);
    // vendor_length = 0, user_comment_list_length = 0
    cmt_pkt[15] = 0x01;                           // framing bit

    size_t hdr_cap = 256 + 256 + setup_size + 512;
    uint8_t *hdr_buf = (uint8_t *)malloc(hdr_cap);
    if (!hdr_buf) return 0;

    const uint32_t serial = 0x50534653u; // "PSFS"
    size_t p0 = ogg_write_page(hdr_buf, hdr_cap, 0x02, 0, serial, 0,
                               id_pkt, sizeof(id_pkt), NULL, 0);
    size_t p1 = p0 ? ogg_write_page(hdr_buf + p0, hdr_cap - p0, 0x00, 0, serial, 1,
                                    cmt_pkt, sizeof(cmt_pkt), setup, setup_size) : 0;
    if (!p0 || !p1) {
        free(hdr_buf);
        return 0;
    }

    int consumed = 0, err = 0;
    stb_vorbis *v = stb_vorbis_open_pushdata(hdr_buf, (int)(p0 + p1), &consumed, &err, NULL);
    free(hdr_buf);
    if (!v) return 0;

    if (dec->vorb) stb_vorbis_close(dec->vorb);
    dec->vorb = v;
    dec->ogg_seq = 2;
    return 1;
}

static size_t dec_read_buffered(PsAudioDecoder *dec, uint64_t rel_off, uint8_t *dst, size_t n) {
    if (n == 0) return 0;
    if (rel_off >= dec->info.data_size) return 0;
    if (n > dec->info.data_size - rel_off) n = (size_t)(dec->info.data_size - rel_off);
    if (n > PS_DEC_IO_BUF) {
        return fsb5_read_bytes(dec->bank, dec->info.data_offset + rel_off, dst, n);
    }
    if (dec->io_len > 0 && rel_off >= dec->io_base &&
        (rel_off - dec->io_base) + n <= (uint64_t)dec->io_len) {
        memcpy(dst, dec->io_buf + (size_t)(rel_off - dec->io_base), n);
        return n;
    }
    size_t want = PS_DEC_IO_BUF;
    if ((uint64_t)want > dec->info.data_size - rel_off)
        want = (size_t)(dec->info.data_size - rel_off);
    size_t got = fsb5_read_bytes(dec->bank, dec->info.data_offset + rel_off, dec->io_buf, want);
    dec->io_base = rel_off;
    dec->io_len = (uint32_t)got;
    size_t take = got < n ? got : n;
    if (take) memcpy(dst, dec->io_buf, take);
    return take;
}

static int dec_refill_vorbis(PsAudioDecoder *dec) {
    if (!dec->vorb) return 0;
    const uint32_t serial = 0x50534653u;

    for (int tries = 0; tries < 64; ++tries) {
        if (dec->byte_pos + 2 > dec->info.data_size) {
            dec->eof = 1;
            return 0;
        }
        uint8_t len_raw[2];
        if (dec_read_buffered(dec, dec->byte_pos, len_raw, 2) != 2) {
            dec->eof = 1;
            return 0;
        }
        uint16_t pkt_len = (uint16_t)(len_raw[0] | ((uint16_t)len_raw[1] << 8));
        dec->byte_pos += 2;
        if (pkt_len == 0 || pkt_len == 0xFFFFu || pkt_len > PS_DEC_VORB_PKT_MAX ||
            dec->byte_pos + pkt_len > dec->info.data_size) {
            dec->eof = 1;
            return 0;
        }
        if (dec_read_buffered(dec, dec->byte_pos, dec->vorb_pkt, pkt_len) != pkt_len) {
            dec->eof = 1;
            return 0;
        }
        dec->byte_pos += pkt_len;

        size_t page_len = ogg_write_page(dec->ogg_page, PS_DEC_VORB_PKT_MAX + 512,
                                         0x00, (uint64_t)dec->ogg_seq * 1024ULL, serial, dec->ogg_seq,
                                         dec->vorb_pkt, pkt_len, NULL, 0);
        dec->ogg_seq++;
        if (!page_len) continue;

        int ch = 0, samples = 0;
        float **outputs = NULL;
        int used = stb_vorbis_decode_frame_pushdata(
            dec->vorb, dec->ogg_page, (int)page_len, &ch, &outputs, &samples);
        (void)used;
        if (samples > 0 && outputs) {
            uint32_t n = (uint32_t)samples;
            if (n > PS_DEC_PCM_CAP) n = PS_DEC_PCM_CAP;
            if (dec->channels == 1 || ch == 1) {
                for (uint32_t i = 0; i < n; ++i) {
                    dec->pcm[i] = outputs[0][i];
                }
            } else {
                for (uint32_t i = 0; i < n; ++i) {
                    dec->pcm[i * 2] = outputs[0][i];
                    dec->pcm[i * 2 + 1] = outputs[1][i];
                }
            }
            dec->pcm_head = 0;
            dec->pcm_count = n;
            return 1;
        }
        // First Vorbis packet always outputs 0 samples (overlap-add priming); keep looping.
    }
    dec->eof = 1;
    return 0;
}

static int dec_refill_mp3(PsAudioDecoder *dec) {
    for (int tries = 0; tries < 32; ++tries) {
        if (dec->mp3_len < PS_DEC_MP3_BUF_CAP && dec->byte_pos < dec->info.data_size) {
            size_t want = PS_DEC_MP3_BUF_CAP - dec->mp3_len;
            uint64_t rem = dec->info.data_size - dec->byte_pos;
            if (want > rem) want = (size_t)rem;
            size_t got = fsb5_read_bytes(dec->bank, dec->info.data_offset + dec->byte_pos,
                                         dec->mp3_buf + dec->mp3_len, want);
            dec->byte_pos += got;
            dec->mp3_len += got;
        }
        if (dec->mp3_len == 0) {
            dec->eof = 1;
            return 0;
        }

        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof(info));
        int samples = mp3dec_decode_frame(&dec->mp3, dec->mp3_buf, (int)dec->mp3_len, dec->pcm, &info);
        if (info.frame_bytes > 0 && (size_t)info.frame_bytes <= dec->mp3_len) {
            dec->mp3_len -= (size_t)info.frame_bytes;
            if (dec->mp3_len > 0) {
                memmove(dec->mp3_buf, dec->mp3_buf + info.frame_bytes, dec->mp3_len);
            }
        } else {
            dec->mp3_len = 0;
            dec->eof = 1;
            return 0;
        }
        if (samples > 0) {
            // Adjust channel mismatch defensively if MP3 header differs from FSB5 header.
            if (info.channels > 0 && (uint32_t)info.channels != dec->channels) {
                if (info.channels == 2 && dec->channels == 1) {
                    for (int i = 0; i < samples; ++i) {
                        dec->pcm[i] = 0.5f * (dec->pcm[i * 2] + dec->pcm[i * 2 + 1]);
                    }
                } else if (info.channels == 1 && dec->channels == 2) {
                    for (int i = samples - 1; i >= 0; --i) {
                        float v = dec->pcm[i];
                        dec->pcm[i * 2] = v;
                        dec->pcm[i * 2 + 1] = v;
                    }
                }
            }
            dec->pcm_head = 0;
            dec->pcm_count = (uint32_t)samples;
            return 1;
        }
    }
    dec->eof = 1;
    return 0;
}

static int dec_refill_pcm(PsAudioDecoder *dec) {
    uint32_t ch = dec->channels;
    uint32_t bpf = (dec->mode == FSB5_MODE_PCM8) ? ch :
                   (dec->mode == FSB5_MODE_PCM16) ? (ch * 2u) : (ch * 4u);
    if (dec->byte_pos + bpf > dec->info.data_size) {
        dec->eof = 1;
        return 0;
    }
    uint32_t frames = 512;
    uint64_t avail_frames = (dec->info.data_size - dec->byte_pos) / bpf;
    if (frames > avail_frames) frames = (uint32_t)avail_frames;
    if (frames == 0) {
        dec->eof = 1;
        return 0;
    }

    uint8_t raw[512 * 8];
    size_t want = (size_t)frames * bpf;
    size_t got = fsb5_read_bytes(dec->bank, dec->info.data_offset + dec->byte_pos, raw, want);
    frames = (uint32_t)(got / bpf);
    if (frames == 0) {
        dec->eof = 1;
        return 0;
    }
    dec->byte_pos += (uint64_t)frames * bpf;

    uint32_t total_samples = frames * ch;
    if (dec->mode == FSB5_MODE_PCM16) {
        for (uint32_t i = 0; i < total_samples; ++i) {
            int16_t s = (int16_t)(raw[i * 2] | ((uint16_t)raw[i * 2 + 1] << 8));
            dec->pcm[i] = (float)s * (1.0f / 32768.0f);
        }
    } else if (dec->mode == FSB5_MODE_PCM8) {
        for (uint32_t i = 0; i < total_samples; ++i) {
            dec->pcm[i] = ((float)raw[i] - 128.0f) * (1.0f / 128.0f);
        }
    } else {
        memcpy(dec->pcm, raw, total_samples * sizeof(float));
    }
    dec->pcm_head = 0;
    dec->pcm_count = frames;
    return 1;
}

static int dec_refill_imaadpcm(PsAudioDecoder *dec) {
    // Standard FMOD interleaved IMA-ADPCM block: 36 bytes per channel -> 64 frames.
    uint32_t ch = dec->channels;
    uint32_t block_bytes = 36u * ch;
    if (dec->byte_pos + block_bytes > dec->info.data_size) {
        dec->eof = 1;
        return 0;
    }
    uint8_t blk[72];
    if (fsb5_read_bytes(dec->bank, dec->info.data_offset + dec->byte_pos, blk, block_bytes) != block_bytes) {
        dec->eof = 1;
        return 0;
    }
    dec->byte_pos += block_bytes;

    int32_t pred[2] = {0, 0}, idx[2] = {0, 0};
    for (uint32_t c = 0; c < ch; ++c) {
        pred[c] = (int16_t)(blk[c * 4] | ((uint16_t)blk[c * 4 + 1] << 8));
        idx[c] = blk[c * 4 + 2];
        if (idx[c] < 0) idx[c] = 0;
        if (idx[c] > 88) idx[c] = 88;
        dec->pcm[c] = (float)pred[c] * (1.0f / 32768.0f);
    }

    // Remaining 32 bytes per channel = 64 nibbles -> 63 or 64 samples depending on FMOD packing.
    // FMOD IMA-ADPCM interleaves 4-byte (8-nibble) chunks per channel across 8 groups -> 64 samples total.
    uint32_t out_frame = 1;
    const uint8_t *p = blk + ch * 4;
    for (uint32_t grp = 0; grp < 8 && out_frame < 64; ++grp) {
        for (uint32_t c = 0; c < ch; ++c) {
            const uint8_t *cp = p + (grp * ch + c) * 4;
            uint32_t f = out_frame;
            for (int b = 0; b < 4 && f < 64; ++b) {
                int16_t s0 = ima_decode_nibble(cp[b] & 0xFu, &pred[c], &idx[c]);
                dec->pcm[f * ch + c] = (float)s0 * (1.0f / 32768.0f);
                ++f;
                if (f < 64) {
                    int16_t s1 = ima_decode_nibble((cp[b] >> 4) & 0xFu, &pred[c], &idx[c]);
                    dec->pcm[f * ch + c] = (float)s1 * (1.0f / 32768.0f);
                    ++f;
                }
            }
        }
        out_frame += 8;
    }
    dec->pcm_head = 0;
    dec->pcm_count = 64;
    return 1;
}

static int dec_refill(PsAudioDecoder *dec) {
    if (dec->eof) return 0;
    switch (dec->mode) {
        case FSB5_MODE_VORBIS:   return dec_refill_vorbis(dec);
        case FSB5_MODE_MPEG:     return dec_refill_mp3(dec);
        case FSB5_MODE_PCM8:
        case FSB5_MODE_PCM16:
        case FSB5_MODE_PCMFLOAT: return dec_refill_pcm(dec);
        case FSB5_MODE_IMAADPCM: return dec_refill_imaadpcm(dec);
        default:
            dec->eof = 1;
            return 0;
    }
}

PsAudioDecoder *ps_dec_open(Fsb5Bank *bank, uint32_t sample_index) {
    const Fsb5Sample *s = fsb5_get_sample(bank, sample_index);
    if (!s || s->channels < 1 || s->channels > 2) return NULL;

    PsAudioDecoder *dec = (PsAudioDecoder *)calloc(1, sizeof(PsAudioDecoder));
    if (!dec) return NULL;

    dec->bank = fsb5_retain(bank);
    dec->sample_index = sample_index;
    dec->info = *s;
    dec->info.vorbis_seek = NULL; // owned by bank->samples[sample_index]
    dec->mode = fsb5_mode(bank);
    dec->channels = s->channels;

    if (dec->mode == FSB5_MODE_VORBIS) {
        dec->vorb_pkt = (uint8_t *)malloc(PS_DEC_VORB_PKT_MAX);
        dec->ogg_page = (uint8_t *)malloc(PS_DEC_VORB_PKT_MAX + 512);
        if (!dec->vorb_pkt || !dec->ogg_page || !vorbis_init_decoder(dec)) {
            ps_dec_close(dec);
            return NULL;
        }
    } else if (dec->mode == FSB5_MODE_MPEG) {
        dec->mp3_buf = (uint8_t *)malloc(PS_DEC_MP3_BUF_CAP);
        if (!dec->mp3_buf) {
            ps_dec_close(dec);
            return NULL;
        }
        mp3dec_init(&dec->mp3);
    } else if (dec->mode != FSB5_MODE_PCM8 && dec->mode != FSB5_MODE_PCM16 &&
               dec->mode != FSB5_MODE_PCMFLOAT && dec->mode != FSB5_MODE_IMAADPCM) {
        ps_dec_close(dec);
        return NULL;
    }

    return dec;
}

void ps_dec_close(PsAudioDecoder *dec) {
    if (!dec) return;
    if (dec->vorb) stb_vorbis_close(dec->vorb);
    free(dec->vorb_pkt);
    free(dec->ogg_page);
    free(dec->mp3_buf);
    fsb5_release(dec->bank);
    free(dec);
}

uint32_t ps_dec_sample_rate(const PsAudioDecoder *dec) {
    return dec ? dec->info.sample_rate : 0;
}

uint32_t ps_dec_channels(const PsAudioDecoder *dec) {
    return dec ? dec->channels : 0;
}

uint32_t ps_dec_total_frames(const PsAudioDecoder *dec) {
    return dec ? dec->info.num_samples : 0;
}

int ps_dec_has_loop(const PsAudioDecoder *dec, uint32_t *loop_start, uint32_t *loop_end) {
    if (!dec || !dec->info.has_loop) return 0;
    if (loop_start) *loop_start = dec->info.loop_start;
    if (loop_end) *loop_end = dec->info.loop_end;
    return 1;
}

uint32_t ps_dec_read(PsAudioDecoder *dec, float *out_interleaved, uint32_t max_frames) {
    if (!dec || !out_interleaved || max_frames == 0) return 0;
    uint32_t ch = dec->channels;
    uint32_t written = 0;

    while (written < max_frames) {
        if (dec->pcm_head >= dec->pcm_count) {
            if (!dec_refill(dec)) break;
        }
        uint32_t avail = dec->pcm_count - dec->pcm_head;
        uint32_t take = max_frames - written;
        if (take > avail) take = avail;
        // Clamp to declared sample count when known (prevents trailing Vorbis/MP3 padding clicks).
        if (dec->info.num_samples > 0 && dec->frame_pos + take > dec->info.num_samples) {
            if (dec->frame_pos >= dec->info.num_samples) {
                dec->eof = 1;
                break;
            }
            take = dec->info.num_samples - dec->frame_pos;
        }
        memcpy(out_interleaved + (size_t)written * ch,
               dec->pcm + (size_t)dec->pcm_head * ch,
               (size_t)take * ch * sizeof(float));
        dec->pcm_head += take;
        dec->frame_pos += take;
        written += take;
        if (dec->info.num_samples > 0 && dec->frame_pos >= dec->info.num_samples) {
            dec->eof = 1;
            break;
        }
    }
    return written;
}

int ps_dec_seek(PsAudioDecoder *dec, uint32_t target_frame) {
    if (!dec) return 0;
    dec->eof = 0;
    dec->pcm_head = 0;
    dec->pcm_count = 0;
    dec->mp3_len = 0;
    dec->io_len = 0;
    dec->byte_pos = 0;
    dec->frame_pos = 0;

    if (dec->mode == FSB5_MODE_VORBIS) {
        if (!vorbis_init_decoder(dec)) return 0;
        const Fsb5Sample *orig = fsb5_get_sample(dec->bank, dec->sample_index);
        if (target_frame > 0 && orig && orig->vorbis_seek && orig->vorbis_seek_count > 0) {
            // Jump to the latest seek-table entry <= target_frame (back up 1 entry for MDCT overlap).
            uint32_t best = 0;
            for (uint32_t i = 0; i < orig->vorbis_seek_count; ++i) {
                if (orig->vorbis_seek[i].pcm_sample <= target_frame) best = i;
                else break;
            }
            if (best > 0) --best;
            if (orig->vorbis_seek[best].data_offset < dec->info.data_size) {
                dec->byte_pos = orig->vorbis_seek[best].data_offset;
                dec->frame_pos = orig->vorbis_seek[best].pcm_sample;
            }
        }
    } else if (dec->mode == FSB5_MODE_MPEG) {
        mp3dec_init(&dec->mp3);
    } else if (dec->mode == FSB5_MODE_IMAADPCM) {
        // Each FMOD IMA-ADPCM block is 36 * ch bytes -> 64 frames; seek directly to block boundary.
        uint32_t blk_idx = target_frame / 64u;
        uint64_t off = (uint64_t)blk_idx * 36u * dec->channels;
        if (off < dec->info.data_size) {
            dec->byte_pos = off;
            dec->frame_pos = blk_idx * 64u;
        }
    } else if (dec->mode == FSB5_MODE_PCM8 || dec->mode == FSB5_MODE_PCM16 ||
               dec->mode == FSB5_MODE_PCMFLOAT) {
        uint32_t bpf = (dec->mode == FSB5_MODE_PCM8) ? dec->channels :
                       (dec->mode == FSB5_MODE_PCM16) ? (dec->channels * 2u) : (dec->channels * 4u);
        uint64_t off = (uint64_t)target_frame * bpf;
        if (off < dec->info.data_size) {
            dec->byte_pos = off;
            dec->frame_pos = target_frame;
        }
        return 1;
    }

    // Fine-skip any remaining frames up to target_frame.
    float discard[256 * 2];
    while (dec->frame_pos < target_frame && !dec->eof) {
        uint32_t rem = target_frame - dec->frame_pos;
        if (rem > 256) rem = 256;
        uint32_t got = ps_dec_read(dec, discard, rem);
        if (got == 0) break;
    }
    return 1;
}
