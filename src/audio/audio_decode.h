// FSB5 sample decoder (Vorbis, MP3, PCM16, PCM8, PCMFLOAT, IMA-ADPCM).
#ifndef PS_AUDIO_DECODE_H
#define PS_AUDIO_DECODE_H

#include "fsb5.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PsAudioDecoder PsAudioDecoder;

// Open a streaming decoder for sample_index inside bank. Retains bank until closed.
PsAudioDecoder *ps_dec_open(Fsb5Bank *bank, uint32_t sample_index);
void ps_dec_close(PsAudioDecoder *dec);

uint32_t ps_dec_sample_rate(const PsAudioDecoder *dec);
uint32_t ps_dec_channels(const PsAudioDecoder *dec);
uint32_t ps_dec_total_frames(const PsAudioDecoder *dec);
int ps_dec_has_loop(const PsAudioDecoder *dec, uint32_t *loop_start, uint32_t *loop_end);

// Decode up to max_frames interleaved float32 frames (channels samples per frame).
// Returns number of frames written; 0 means EOF (or decode error).
uint32_t ps_dec_read(PsAudioDecoder *dec, float *out_interleaved, uint32_t max_frames);

// Reset playback cursor to frame 0 (or target_frame for looping). Returns 1 on success.
int ps_dec_seek(PsAudioDecoder *dec, uint32_t target_frame);

// Lookup FSB5 Vorbis setup packet by CRC32 (for diagnostics/tests).
const uint8_t *ps_vorbis_find_codebook(uint32_t crc32, uint32_t *out_size);

#ifdef __cplusplus
}
#endif

#endif
