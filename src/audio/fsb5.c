#include "fsb5.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

struct Fsb5Bank {
    atomic_int refcount;
    uint32_t version;
    uint32_t mode;
    uint32_t num_samples;
    uint64_t data_base;
    uint64_t total_size;
    Fsb5Sample *samples;

    // Memory-backed storage (when fd/handle not used)
    uint8_t *owned_buf;
    const uint8_t *mem_buf;
    size_t mem_size;

    // Disk-backed storage
#ifdef _WIN32
    HANDLE file_handle;
    CRITICAL_SECTION file_lock;
    int has_file_lock;
#else
    int fd;
#endif
};

static uint32_t rd_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static uint64_t rd_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static uint32_t fsb5_freq_from_code(uint32_t code) {
    static const uint32_t table[10] = {
        0, 8000, 11000, 11025, 16000, 22050, 24000, 32000, 44100, 48000
    };
    return code < 10 ? table[code] : 48000;
}

static int ascii_strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static void fsb5_free_bank(Fsb5Bank *bank) {
    if (!bank) return;
    if (bank->samples) {
        for (uint32_t i = 0; i < bank->num_samples; ++i) {
            free(bank->samples[i].vorbis_seek);
        }
        free(bank->samples);
    }
    free(bank->owned_buf);
#ifdef _WIN32
    if (bank->file_handle && bank->file_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(bank->file_handle);
    }
    if (bank->has_file_lock) {
        DeleteCriticalSection(&bank->file_lock);
    }
#else
    if (bank->fd >= 0) {
        close(bank->fd);
    }
#endif
    free(bank);
}

static int fsb5_parse_metadata(Fsb5Bank *bank, const uint8_t *meta, size_t meta_size,
                               uint32_t shdr_size, uint32_t name_size, uint32_t data_size) {
    if (meta_size < 60 + (size_t)shdr_size + (size_t)name_size) return 0;

    bank->data_base = 60ULL + shdr_size + name_size;
    if (bank->num_samples == 0) return 1;

    bank->samples = (Fsb5Sample *)calloc(bank->num_samples, sizeof(Fsb5Sample));
    if (!bank->samples) return 0;

    const uint8_t *shdr = meta + 60;
    size_t pos = 0;

    for (uint32_t i = 0; i < bank->num_samples; ++i) {
        if (pos + 8 > shdr_size) return 0;
        uint64_t hdr = rd_u64(shdr + pos);
        pos += 8;

        Fsb5Sample *s = &bank->samples[i];
        int has_chunks = (int)(hdr & 1ULL);
        uint32_t freq_code = (uint32_t)((hdr >> 1) & 0xFULL);
        uint32_t ch_bit = (uint32_t)((hdr >> 5) & 1ULL);
        uint64_t rel_off = ((hdr >> 6) & 0xFFFFFFFULL) * 16ULL;
        uint32_t num_pcm = (uint32_t)((hdr >> 34) & 0x3FFFFFFFULL);

        s->sample_rate = fsb5_freq_from_code(freq_code);
        s->channels = ch_bit ? 2u : 1u;
        s->num_samples = num_pcm;
        s->data_offset = bank->data_base + rel_off;

        while (has_chunks) {
            if (pos + 4 > shdr_size) return 0;
            uint32_t chdr = rd_u32(shdr + pos);
            pos += 4;
            has_chunks = (int)(chdr & 1u);
            uint32_t csize = (chdr >> 1) & 0xFFFFFFu;
            uint32_t ctype = (chdr >> 25) & 0x7Fu;
            if (pos + csize > shdr_size) return 0;
            const uint8_t *cp = shdr + pos;
            pos += csize;

            switch (ctype) {
                case 1: // CHANNELS
                    if (csize >= 1) s->channels = cp[0];
                    break;
                case 2: // FREQUENCY
                    if (csize >= 4) s->sample_rate = rd_u32(cp);
                    break;
                case 3: // LOOP
                    if (csize >= 8) {
                        s->loop_start = rd_u32(cp);
                        s->loop_end = rd_u32(cp + 4);
                        s->has_loop = 1;
                    }
                    break;
                case 11: // VORBISDATA
                    if (csize >= 4) {
                        s->vorbis_crc32 = rd_u32(cp);
                        if (csize >= 8) {
                            uint32_t seek_bytes = rd_u32(cp + 4);
                            uint32_t avail = csize - 8;
                            if (seek_bytes > avail) seek_bytes = avail;
                            uint32_t count = seek_bytes / 8u;
                            if (count > 0 && count <= 65536u) {
                                s->vorbis_seek = (Fsb5VorbisSeekEntry *)malloc(count * sizeof(Fsb5VorbisSeekEntry));
                                if (s->vorbis_seek) {
                                    for (uint32_t k = 0; k < count; ++k) {
                                        s->vorbis_seek[k].pcm_sample = rd_u32(cp + 8 + k * 8);
                                        s->vorbis_seek[k].data_offset = rd_u32(cp + 12 + k * 8);
                                    }
                                    s->vorbis_seek_count = count;
                                }
                            }
                        }
                    }
                    break;
                default:
                    break;
            }
        }
        if (s->sample_rate == 0) s->sample_rate = 48000;
        if (s->channels == 0) s->channels = 1;
    }

    // Compute per-sample compressed/raw byte lengths from consecutive offsets.
    uint64_t data_end = bank->data_base + data_size;
    if (data_end > bank->total_size) data_end = bank->total_size;
    for (uint32_t i = 0; i < bank->num_samples; ++i) {
        uint64_t next_off = (i + 1 < bank->num_samples) ? bank->samples[i + 1].data_offset : data_end;
        if (next_off > bank->samples[i].data_offset && next_off <= data_end) {
            bank->samples[i].data_size = next_off - bank->samples[i].data_offset;
        } else if (data_end > bank->samples[i].data_offset) {
            bank->samples[i].data_size = data_end - bank->samples[i].data_offset;
        }
    }

    // Parse optional sample name table.
    if (name_size >= 4ULL * bank->num_samples) {
        const uint8_t *ntab = meta + 60 + shdr_size;
        for (uint32_t i = 0; i < bank->num_samples; ++i) {
            uint32_t noff = rd_u32(ntab + (size_t)i * 4);
            if (noff < name_size) {
                size_t max_len = name_size - noff;
                const char *src = (const char *)(ntab + noff);
                size_t n = 0;
                while (n < max_len && n + 1 < sizeof(bank->samples[i].name) && src[n] != '\0') {
                    bank->samples[i].name[n] = src[n];
                    ++n;
                }
                bank->samples[i].name[n] = '\0';
            }
        }
    }

    return 1;
}

static int fsb5_parse_header(const uint8_t hdr[60], uint64_t total_size,
                             uint32_t *ver, uint32_t *num, uint32_t *shdr_size,
                             uint32_t *name_size, uint32_t *data_size, uint32_t *mode,
                             uint64_t *meta_total) {
    if (memcmp(hdr, "FSB5", 4) != 0) return 0;
    *ver = rd_u32(hdr + 4);
    *num = rd_u32(hdr + 8);
    *shdr_size = rd_u32(hdr + 12);
    *name_size = rd_u32(hdr + 16);
    *data_size = rd_u32(hdr + 20);
    *mode = rd_u32(hdr + 24);
    if (*ver != 1 || *num > 65536u) return 0;
    *meta_total = 60ULL + *shdr_size + *name_size;
    return *meta_total <= total_size && *meta_total <= (32ULL << 20);
}

Fsb5Bank *fsb5_open_memory(const uint8_t *data, size_t size, int copy_data) {
    uint32_t ver, num, shdr_size, name_size, data_size, mode;
    uint64_t meta_total;
    if (!data || size < 60 ||
        !fsb5_parse_header(data, size, &ver, &num, &shdr_size, &name_size, &data_size, &mode, &meta_total)) {
        return NULL;
    }

    Fsb5Bank *bank = (Fsb5Bank *)calloc(1, sizeof(Fsb5Bank));
    if (!bank) return NULL;
    atomic_init(&bank->refcount, 1);
#ifndef _WIN32
    bank->fd = -1;
#else
    bank->file_handle = INVALID_HANDLE_VALUE;
#endif
    bank->version = ver;
    bank->mode = mode;
    bank->num_samples = num;
    bank->total_size = size;

    if (copy_data) {
        bank->owned_buf = (uint8_t *)malloc(size);
        if (!bank->owned_buf) {
            fsb5_free_bank(bank);
            return NULL;
        }
        memcpy(bank->owned_buf, data, size);
        bank->mem_buf = bank->owned_buf;
    } else {
        bank->mem_buf = data;
    }
    bank->mem_size = size;

    if (!fsb5_parse_metadata(bank, bank->mem_buf, size, shdr_size, name_size, data_size)) {
        fsb5_free_bank(bank);
        return NULL;
    }
    return bank;
}

Fsb5Bank *fsb5_open_file(const char *path) {
    if (!path || !path[0]) return NULL;

    Fsb5Bank *bank = (Fsb5Bank *)calloc(1, sizeof(Fsb5Bank));
    if (!bank) return NULL;
    atomic_init(&bank->refcount, 1);

#ifdef _WIN32
    bank->file_handle = CreateFileA(
        path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (bank->file_handle == INVALID_HANDLE_VALUE) {
        fsb5_free_bank(bank);
        return NULL;
    }
    InitializeCriticalSection(&bank->file_lock);
    bank->has_file_lock = 1;
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(bank->file_handle, &fsz) || fsz.QuadPart < 60) {
        fsb5_free_bank(bank);
        return NULL;
    }
    bank->total_size = (uint64_t)fsz.QuadPart;
#else
    bank->fd = open(path, O_RDONLY);
    if (bank->fd < 0) {
        fsb5_free_bank(bank);
        return NULL;
    }
    off_t fsz = lseek(bank->fd, 0, SEEK_END);
    if (fsz < 60) {
        fsb5_free_bank(bank);
        return NULL;
    }
    bank->total_size = (uint64_t)fsz;
#endif

    uint8_t hdr[60];
    uint32_t ver, num, shdr_size, name_size, data_size, mode;
    uint64_t meta_total;
    if (fsb5_read_bytes(bank, 0, hdr, 60) != 60 ||
        !fsb5_parse_header(hdr, bank->total_size, &ver, &num, &shdr_size, &name_size, &data_size, &mode, &meta_total)) {
        fsb5_free_bank(bank);
        return NULL;
    }

    uint8_t *meta = (uint8_t *)malloc((size_t)meta_total);
    if (!meta) {
        fsb5_free_bank(bank);
        return NULL;
    }
    if (fsb5_read_bytes(bank, 0, meta, (size_t)meta_total) != (size_t)meta_total) {
        free(meta);
        fsb5_free_bank(bank);
        return NULL;
    }

    bank->version = ver;
    bank->mode = mode;
    bank->num_samples = num;
    int ok = fsb5_parse_metadata(bank, meta, (size_t)meta_total, shdr_size, name_size, data_size);
    free(meta);
    if (!ok) {
        fsb5_free_bank(bank);
        return NULL;
    }
    return bank;
}

Fsb5Bank *fsb5_retain(Fsb5Bank *bank) {
    if (bank) atomic_fetch_add_explicit(&bank->refcount, 1, memory_order_relaxed);
    return bank;
}

void fsb5_release(Fsb5Bank *bank) {
    if (!bank) return;
    if (atomic_fetch_sub_explicit(&bank->refcount, 1, memory_order_acq_rel) == 1) {
        fsb5_free_bank(bank);
    }
}

uint32_t fsb5_mode(const Fsb5Bank *bank) {
    return bank ? bank->mode : 0;
}

uint32_t fsb5_sample_count(const Fsb5Bank *bank) {
    return bank ? bank->num_samples : 0;
}

const Fsb5Sample *fsb5_get_sample(const Fsb5Bank *bank, uint32_t index) {
    if (!bank || index >= bank->num_samples) return NULL;
    return &bank->samples[index];
}

int fsb5_find_sample(const Fsb5Bank *bank, const char *name) {
    if (!bank || !name || !name[0]) return -1;
    for (uint32_t i = 0; i < bank->num_samples; ++i) {
        if (bank->samples[i].name[0] && ascii_strcasecmp(bank->samples[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

size_t fsb5_read_bytes(const Fsb5Bank *bank, uint64_t offset, void *dst, size_t len) {
    if (!bank || !dst || len == 0 || offset >= bank->total_size) return 0;
    if (len > bank->total_size - offset) len = (size_t)(bank->total_size - offset);

    if (bank->mem_buf) {
        memcpy(dst, bank->mem_buf + offset, len);
        return len;
    }

#ifdef _WIN32
    Fsb5Bank *mut = (Fsb5Bank *)bank;
    EnterCriticalSection(&mut->file_lock);
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)offset;
    DWORD got = 0;
    if (SetFilePointerEx(mut->file_handle, li, NULL, FILE_BEGIN)) {
        if (!ReadFile(mut->file_handle, dst, (DWORD)len, &got, NULL)) got = 0;
    }
    LeaveCriticalSection(&mut->file_lock);
    return (size_t)got;
#else
    uint8_t *out = (uint8_t *)dst;
    size_t total = 0;
    while (total < len) {
        ssize_t r = pread(bank->fd, out + total, len - total, (off_t)(offset + total));
        if (r <= 0) break;
        total += (size_t)r;
    }
    return total;
#endif
}
