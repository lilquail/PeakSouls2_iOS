// Shared synthetic FSB5 v1 PCM16 bank builder for host audio and FMOD tests.
#ifndef PEAKSOULS_FSB5_TEST_HELPER_H
#define PEAKSOULS_FSB5_TEST_HELPER_H

#include "fsb5.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline void ps_fsb5_wr32le(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void ps_fsb5_wr64le(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

// Populate the 60-byte FSB5 v1 header + 8-byte primary sample header.
static inline void ps_fsb5_init_pcm16_header(
    uint8_t *buf, uint32_t freq_code, uint32_t channels, uint32_t frames,
    uint32_t shdr_size, uint32_t name_size, int with_loop)
{
    uint32_t data_size = frames * channels * 2u;
    memcpy(buf, "FSB5", 4);
    ps_fsb5_wr32le(buf + 4, 1u);
    ps_fsb5_wr32le(buf + 8, 1u);
    ps_fsb5_wr32le(buf + 12, shdr_size);
    ps_fsb5_wr32le(buf + 16, name_size);
    ps_fsb5_wr32le(buf + 20, data_size);
    ps_fsb5_wr32le(buf + 24, FSB5_MODE_PCM16);

    uint64_t sh = (uint64_t)(with_loop ? 1u : 0u)
                | ((uint64_t)(freq_code & 0xFu) << 1)
                | ((uint64_t)(channels == 2u ? 1u : 0u) << 5)
                | ((uint64_t)frames << 34);
    ps_fsb5_wr64le(buf + 60, sh);
}

// Fill a minimal 68-byte mono 48 kHz PCM16 FSB5 header (caller provides 68 + frames*2 bytes).
static inline void ps_fsb5_init_minimal_pcm16(uint8_t *buf, uint32_t frames) {
    ps_fsb5_init_pcm16_header(buf, 9u, 1u, frames, 8u, 0u, 0);
}

// Build a heap-allocated FSB5 v1 bank containing 1 named PCM16 sine-wave sample.
static inline uint8_t *ps_fsb5_make_pcm16_sine(
    const char *name, uint32_t freq_code, uint32_t sample_rate,
    uint32_t channels, uint32_t frames, double hz,
    int with_loop, uint32_t loop_s, uint32_t loop_e, size_t *out_size)
{
    uint32_t shdr_size = with_loop ? (8u + 4u + 8u) : 8u;
    size_t nlen = strlen(name) + 1;
    uint32_t name_size = (uint32_t)(4 + nlen);
    uint32_t meta_raw = 60u + shdr_size + name_size;
    uint32_t pad = (16u - (meta_raw & 15u)) & 15u;
    name_size += pad;
    uint32_t data_size = frames * channels * 2u;
    size_t total = 60u + shdr_size + name_size + data_size;

    uint8_t *buf = (uint8_t *)calloc(1, total);
    assert(buf);
    ps_fsb5_init_pcm16_header(buf, freq_code, channels, frames, shdr_size, name_size, with_loop);
    if (with_loop) {
        uint32_t chdr = (0u) | (8u << 1) | (3u << 25); // last chunk, size=8, type=LOOP(3)
        ps_fsb5_wr32le(buf + 68, chdr);
        ps_fsb5_wr32le(buf + 72, loop_s);
        ps_fsb5_wr32le(buf + 76, loop_e);
    }

    uint8_t *ntab = buf + 60u + shdr_size;
    ps_fsb5_wr32le(ntab, 4u);
    memcpy(ntab + 4, name, nlen);

    int16_t *pcm = (int16_t *)(buf + 60u + shdr_size + name_size);
    for (uint32_t i = 0; i < frames; ++i) {
        double t = (double)i / (double)sample_rate;
        int16_t v = (int16_t)(sin(2.0 * 3.141592653589793 * hz * t) * 20000.0);
        for (uint32_t c = 0; c < channels; ++c) {
            pcm[i * channels + c] = v;
        }
    }
    *out_size = total;
    return buf;
}

#endif
