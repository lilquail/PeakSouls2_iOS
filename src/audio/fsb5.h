// FSB5 v1 sound bank parser (memory-backed and disk-streaming).
#ifndef PS_AUDIO_FSB5_H
#define PS_AUDIO_FSB5_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    FSB5_MODE_NONE = 0,
    FSB5_MODE_PCM8 = 1,
    FSB5_MODE_PCM16 = 2,
    FSB5_MODE_PCM24 = 3,
    FSB5_MODE_PCM32 = 4,
    FSB5_MODE_PCMFLOAT = 5,
    FSB5_MODE_GCADPCM = 6,
    FSB5_MODE_IMAADPCM = 7,
    FSB5_MODE_VAG = 8,
    FSB5_MODE_HEVAG = 9,
    FSB5_MODE_XMA = 10,
    FSB5_MODE_MPEG = 11,
    FSB5_MODE_CELT = 12,
    FSB5_MODE_AT9 = 13,
    FSB5_MODE_XWMA = 14,
    FSB5_MODE_VORBIS = 15,
};

typedef struct {
    uint32_t pcm_sample;
    uint32_t data_offset; // relative to sample's data_offset
} Fsb5VorbisSeekEntry;

typedef struct {
    char name[96];
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t num_samples;     // total PCM frames
    uint64_t data_offset;     // byte offset from start of FSB5 file/buffer
    uint64_t data_size;       // byte length of compressed/raw payload
    uint32_t loop_start;      // PCM frames
    uint32_t loop_end;        // PCM frames (exclusive/inclusive per FMOD; 0 = none)
    uint8_t has_loop;
    uint32_t vorbis_crc32;    // FSB5_CHUNK_VORBISDATA setup codebook CRC32
    uint32_t vorbis_seek_count;
    Fsb5VorbisSeekEntry *vorbis_seek; // optional seek table entries
} Fsb5Sample;

typedef struct Fsb5Bank Fsb5Bank;

// Open an FSB5 bank from an in-memory buffer. If copy_data != 0, the bank owns
// a heap copy of data[0..size) (required for FMOD_OPENMEMORY).
Fsb5Bank *fsb5_open_memory(const uint8_t *data, size_t size, int copy_data);

// Open an FSB5 bank from disk without loading sample payloads into RAM.
// Only the header, sample table, chunks, and names are held in memory;
// sample data is read thread-safely on demand via pread / locked fseek+fread.
Fsb5Bank *fsb5_open_file(const char *path);

// Reference counting so active mixer voices can finish safely even if the game
// releases or unloads a bank while a cue is still fading/playing.
Fsb5Bank *fsb5_retain(Fsb5Bank *bank);
void fsb5_release(Fsb5Bank *bank);

uint32_t fsb5_mode(const Fsb5Bank *bank);
uint32_t fsb5_sample_count(const Fsb5Bank *bank);
const Fsb5Sample *fsb5_get_sample(const Fsb5Bank *bank, uint32_t index);
int fsb5_find_sample(const Fsb5Bank *bank, const char *name);

// Thread-safe random-access read of raw bank bytes at absolute file/buffer offset.
size_t fsb5_read_bytes(const Fsb5Bank *bank, uint64_t offset, void *dst, size_t len);

#ifdef __cplusplus
}
#endif

#endif
