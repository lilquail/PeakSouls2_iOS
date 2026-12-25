#include "audio_mixer.h"
#include "audio_decode.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sys/time.h>
#include <time.h>
#ifdef __APPLE__
extern int pthread_set_qos_class_self_np(unsigned int qos_class, int relative_priority);
typedef struct { uint32_t _os_unfair_lock_opaque; } ps_mix_unfair_lock_t;
extern void os_unfair_lock_lock(ps_mix_unfair_lock_t *lock);
extern void os_unfair_lock_unlock(ps_mix_unfair_lock_t *lock);
#endif
#endif

enum {
    PS_AUDIO_CATS = 32,
    PS_VOICE_SRC_CAP = 1024,    // per-voice resampling staging frames (>= 1024-frame callback)
    PS_RING_FRAMES = 16384,     // power-of-two per-stream SPSC ring (~341 ms @ 48 kHz)
    PS_RING_MASK = PS_RING_FRAMES - 1,
    PS_RING_PREFILL = 4096,     // synchronous prefill on ps_audio_play() (~85 ms)
    PS_RING_HIGH_WATER = 12288, // feeder fills active streams up to ~256 ms
    PS_RING_LOW_WATER = 8192,   // mixer flags feeder when buffered frames drop below half
    PS_MAX_STREAMS = 128,       // active + pending-reap streams
    PS_STREAM_POOL_MAX = 32,    // reusable 128 KiB MixStream buffers
};

typedef struct MixStream {
    // Producer-owned (feeder thread, or caller before publish / after reap):
    PsAudioDecoder *dec;
    uint32_t src_ch;
    uint32_t loop_start;
    uint32_t loop_end;
    int has_loop_points;
    int looping;
    uint32_t dec_total_fed;

    // Lock-free SPSC ring between producer (feeder) and consumer (ps_audio_mix):
    _Atomic uint32_t wr_idx;
    _Atomic uint32_t rd_idx;
    _Atomic int dec_eof;
    _Atomic int retired; // set under mix_lock when consumer will no longer touch this stream
    float ring[PS_RING_FRAMES * 2];
} MixStream;

typedef struct {
    _Atomic uint32_t handle; // 0 = free (published with release after setup)
    MixStream *stream;
    uint32_t src_rate;
    uint32_t src_ch;
    uint32_t total_samples;
    uint32_t loop_start;
    uint32_t loop_end;
    int has_loop_points;
    int looping;

    float volume;
    float pitch;
    int muted;
    int paused;
    int is_3d;
    float min_dist;
    float max_dist;
    PsAudioDistanceCurve distance_curve;
    float pos[3];
    uint8_t category;

    // Resampling state (consumer-owned under mix_lock)
    float src_buf[PS_VOICE_SRC_CAP * 2];
    uint32_t src_avail;    // valid frames in src_buf[0..src_avail)
    double src_pos;        // fractional frame index inside src_buf
    uint64_t played_frames;// monotonic consumer frame counter for position_ms
    float prev_gain_l;
    float prev_gain_r;
    uint32_t fade_left;
    float fade_step; // positive for attack, negative for release
    uint64_t start_seq;
    _Atomic int eof;
} MixVoice;

_Static_assert(PS_AUDIO_MAX_VOICES <= 64, "g_active_mask width");
static MixVoice g_voices[PS_AUDIO_MAX_VOICES];
static uint64_t g_active_mask = 0; // bit i set while g_voices[i] is live & !eof (under mix_lock)
static uint32_t g_gen = 1;
static uint64_t g_start_seq = 1;

static float g_master_vol = 1.0f;
static float g_cat_vol[PS_AUDIO_CATS];
static float g_cat_pitch[PS_AUDIO_CATS];
static uint8_t g_cat_mute[PS_AUDIO_CATS];
static uint8_t g_cat_pause[PS_AUDIO_CATS];

static float g_lis_pos[3] = {0.0f, 0.0f, 0.0f};
static float g_lis_fwd[3] = {0.0f, 0.0f, 1.0f};
static float g_lis_up[3]  = {0.0f, 1.0f, 0.0f};

static atomic_int g_output_paused = 0;
static atomic_int g_realtime_mode = 0;
static atomic_int g_feed_needed = 0;
static atomic_uint g_active_count = 0;
static atomic_ullong g_mixed_frames = 0;

// Feeder thread state (disjoint from mix_lock so decoding never blocks ps_audio_mix).
static MixStream *g_streams[PS_MAX_STREAMS];
static int g_stream_count = 0;
static MixStream *g_stream_pool[PS_STREAM_POOL_MAX];
static int g_stream_pool_n = 0;
static atomic_int g_feeder_stop = 0;
static int g_feeder_started = 0;

static void init_categories(void) {
    for (int i = 0; i < PS_AUDIO_CATS; ++i) g_cat_vol[i] = g_cat_pitch[i] = 1.0f;
}

#ifdef _WIN32
static CRITICAL_SECTION g_mix_cs;
static CRITICAL_SECTION g_feed_cs;
static HANDLE g_feed_ev = NULL;
static HANDLE g_feeder_thread = NULL;
static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK win_init_cb(PINIT_ONCE o, PVOID p, PVOID *ctx) {
    (void)o; (void)p; (void)ctx;
    InitializeCriticalSection(&g_mix_cs);
    InitializeCriticalSection(&g_feed_cs);
    g_feed_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    init_categories();
    return TRUE;
}
static void mix_ensure_init(void) {
    InitOnceExecuteOnce(&g_init_once, win_init_cb, NULL, NULL);
}
static void mix_lock(void) { mix_ensure_init(); EnterCriticalSection(&g_mix_cs); }
static void mix_unlock(void) { LeaveCriticalSection(&g_mix_cs); }
static void feed_lock(void) { mix_ensure_init(); EnterCriticalSection(&g_feed_cs); }
static void feed_unlock(void) { LeaveCriticalSection(&g_feed_cs); }
static void feed_signal_nonrt(void) { if (g_feed_ev) SetEvent(g_feed_ev); }
#else
#ifdef __APPLE__
static ps_mix_unfair_lock_t g_mix_mu;
#else
static pthread_mutex_t g_mix_mu = PTHREAD_MUTEX_INITIALIZER;
#endif
static pthread_mutex_t g_feed_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_feed_cv = PTHREAD_COND_INITIALIZER;
static pthread_t g_feeder_thread;
static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;

static void mix_ensure_init(void) {
    pthread_once(&g_init_once, init_categories);
}
#ifdef __APPLE__
static void mix_lock(void) { mix_ensure_init(); os_unfair_lock_lock(&g_mix_mu); }
static void mix_unlock(void) { os_unfair_lock_unlock(&g_mix_mu); }
#else
static void mix_lock(void) { mix_ensure_init(); pthread_mutex_lock(&g_mix_mu); }
static void mix_unlock(void) { pthread_mutex_unlock(&g_mix_mu); }
#endif
static void feed_lock(void) { mix_ensure_init(); pthread_mutex_lock(&g_feed_mu); }
static void feed_unlock(void) { pthread_mutex_unlock(&g_feed_mu); }
static void feed_signal_nonrt(void) {
    pthread_mutex_lock(&g_feed_mu);
    pthread_cond_signal(&g_feed_cv);
    pthread_mutex_unlock(&g_feed_mu);
}
#endif

static MixStream *stream_alloc(void) {
    MixStream *s = NULL;
    feed_lock();
    if (g_stream_pool_n > 0) s = g_stream_pool[--g_stream_pool_n];
    feed_unlock();
    if (!s) s = (MixStream *)malloc(sizeof(MixStream));
    if (!s) return NULL;
    // Only zero the control header; ring[] is written before wr_idx advances.
    memset(s, 0, offsetof(MixStream, ring));
    return s;
}

static void stream_destroy(MixStream *s) {
    if (!s) return;
    if (s->dec) {
        ps_dec_close(s->dec);
        s->dec = NULL;
    }
    int pooled = 0;
    feed_lock();
    if (g_stream_pool_n < PS_STREAM_POOL_MAX) {
        g_stream_pool[g_stream_pool_n++] = s;
        pooled = 1;
    }
    feed_unlock();
    if (!pooled) free(s);
}

static void stream_pool_drain(void) {
    MixStream *drop[PS_STREAM_POOL_MAX];
    int n = 0;
    feed_lock();
    while (g_stream_pool_n > 0) drop[n++] = g_stream_pool[--g_stream_pool_n];
    feed_unlock();
    for (int i = 0; i < n; ++i) free(drop[i]);
}

// Refill up to `max_frames` decoded source frames into stream's SPSC ring.
// Called ONLY by the producer (caller during prefill, feeder thread in realtime mode,
// or synchronous fallback when realtime mode is off). Never holds mix_lock.
static uint32_t stream_refill_producer(MixStream *s, uint32_t max_frames) {
    if (!s || !s->dec || atomic_load_explicit(&s->dec_eof, memory_order_relaxed)) return 0;

    uint32_t ch = s->src_ch;
    uint32_t wr = atomic_load_explicit(&s->wr_idx, memory_order_relaxed);
    uint32_t rd = atomic_load_explicit(&s->rd_idx, memory_order_acquire);
    uint32_t used = wr - rd;
    if (used >= PS_RING_FRAMES) return 0;

    uint32_t space = PS_RING_FRAMES - used;
    if (space > max_frames) space = max_frames;

    float tmp[512 * 2];
    uint32_t produced = 0;
    while (produced < space) {
        uint32_t want = space - produced;
        if (want > 512) want = 512;

        if (s->looping && s->has_loop_points && s->loop_end > s->loop_start) {
            if (s->dec_total_fed >= s->loop_end) {
                if (!ps_dec_seek(s->dec, s->loop_start)) {
                    atomic_store_explicit(&s->dec_eof, 1, memory_order_release);
                    break;
                }
                s->dec_total_fed = s->loop_start;
            }
            uint32_t until_loop = s->loop_end - s->dec_total_fed;
            if (want > until_loop) want = until_loop;
        }

        uint32_t got = ps_dec_read(s->dec, tmp, want);
        if (got == 0) {
            if (s->looping) {
                uint32_t target = (s->has_loop_points && s->loop_end > s->loop_start) ? s->loop_start : 0;
                if (!ps_dec_seek(s->dec, target)) {
                    atomic_store_explicit(&s->dec_eof, 1, memory_order_release);
                    break;
                }
                s->dec_total_fed = target;
                got = ps_dec_read(s->dec, tmp, want);
                if (got == 0) {
                    atomic_store_explicit(&s->dec_eof, 1, memory_order_release);
                    break;
                }
            } else {
                atomic_store_explicit(&s->dec_eof, 1, memory_order_release);
                break;
            }
        }

        uint32_t pos = wr & PS_RING_MASK;
        uint32_t first = PS_RING_FRAMES - pos;
        if (first > got) first = got;
        memcpy(s->ring + (size_t)pos * ch, tmp, (size_t)first * ch * sizeof(float));
        if (got > first) {
            memcpy(s->ring, tmp + (size_t)first * ch, (size_t)(got - first) * ch * sizeof(float));
        }

        wr += got;
        s->dec_total_fed += got;
        produced += got;
        atomic_store_explicit(&s->wr_idx, wr, memory_order_release);
    }
    return produced;
}

static int feeder_pump_once(void) {
    atomic_store_explicit(&g_feed_needed, 0, memory_order_relaxed);
    MixStream *to_free[PS_MAX_STREAMS];
    MixStream *work[PS_MAX_STREAMS];
    int free_n = 0, work_n = 0;

    // Hold feed_lock only long enough to compact and snapshot pointers so
    // ps_audio_play() never blocks behind background Vorbis/MP3 decoding or I/O.
    feed_lock();
    int w = 0;
    for (int i = 0; i < g_stream_count; ++i) {
        MixStream *s = g_streams[i];
        if (!s) continue;
        if (atomic_load_explicit(&s->retired, memory_order_acquire)) {
            to_free[free_n++] = s;
            continue;
        }
        g_streams[w++] = s;
        if (!atomic_load_explicit(&s->dec_eof, memory_order_relaxed)) {
            work[work_n++] = s;
        }
    }
    g_stream_count = w;
    feed_unlock();

    int active_work = 0;
    for (int i = 0; i < work_n; ++i) {
        MixStream *s = work[i];
        if (atomic_load_explicit(&s->retired, memory_order_acquire)) continue;
        uint32_t wr = atomic_load_explicit(&s->wr_idx, memory_order_relaxed);
        uint32_t rd = atomic_load_explicit(&s->rd_idx, memory_order_acquire);
        uint32_t used = wr - rd;
        if (used < PS_RING_HIGH_WATER) {
            stream_refill_producer(s, PS_RING_HIGH_WATER - used);
        }
        if (!atomic_load_explicit(&s->dec_eof, memory_order_relaxed) &&
            !atomic_load_explicit(&s->retired, memory_order_acquire)) {
            ++active_work;
        }
    }

    for (int i = 0; i < free_n; ++i) stream_destroy(to_free[i]);
    return active_work;
}

#ifdef _WIN32
static DWORD WINAPI feeder_thread_fn(LPVOID arg) {
    (void)arg;
    while (!atomic_load_explicit(&g_feeder_stop, memory_order_acquire)) {
        int active_work = feeder_pump_once();
        if (!atomic_load_explicit(&g_feed_needed, memory_order_acquire)) {
            int idle = (active_work == 0) ||
                       atomic_load_explicit(&g_output_paused, memory_order_acquire);
            WaitForSingleObject(g_feed_ev, idle ? INFINITE : 75);
        }
    }
    feeder_pump_once();
    return 0;
}
#else
static void *feeder_thread_fn(void *arg) {
    (void)arg;
#ifdef __APPLE__
    pthread_set_qos_class_self_np(0x11u, 0); // QOS_CLASS_UTILITY (E-cores)
#endif
    while (!atomic_load_explicit(&g_feeder_stop, memory_order_acquire)) {
        int active_work = feeder_pump_once();
        if (!atomic_load_explicit(&g_feed_needed, memory_order_acquire)) {
            pthread_mutex_lock(&g_feed_mu);
            if (!atomic_load_explicit(&g_feeder_stop, memory_order_acquire) &&
                !atomic_load_explicit(&g_feed_needed, memory_order_acquire)) {
                int has_work = active_work;
                if (!has_work) {
                    for (int i = 0; i < g_stream_count; ++i) {
                        MixStream *s = g_streams[i];
                        if (s && !atomic_load_explicit(&s->retired, memory_order_acquire) &&
                            !atomic_load_explicit(&s->dec_eof, memory_order_relaxed)) {
                            has_work = 1;
                            break;
                        }
                    }
                }
                int idle = (!has_work) ||
                           atomic_load_explicit(&g_output_paused, memory_order_acquire);
                if (idle) {
                    pthread_cond_wait(&g_feed_cv, &g_feed_mu);
                } else {
#ifdef __APPLE__
                    struct timespec rel = {0, 75000000L}; // 75 ms relative (~13 Hz)
                    pthread_cond_timedwait_relative_np(&g_feed_cv, &g_feed_mu, &rel);
#else
                    struct timeval tv;
                    gettimeofday(&tv, NULL);
                    struct timespec ts;
                    ts.tv_sec = tv.tv_sec;
                    ts.tv_nsec = (long)tv.tv_usec * 1000L + 75000000L;
                    if (ts.tv_nsec >= 1000000000L) {
                        ts.tv_sec += 1;
                        ts.tv_nsec -= 1000000000L;
                    }
                    pthread_cond_timedwait(&g_feed_cv, &g_feed_mu, &ts);
#endif
                }
            }
            pthread_mutex_unlock(&g_feed_mu);
        }
    }
    feeder_pump_once();
    return NULL;
}
#endif

static void feeder_ensure_started(void) {
    feed_lock();
    if (!g_feeder_started) {
        atomic_store_explicit(&g_feeder_stop, 0, memory_order_release);
#ifdef _WIN32
        g_feeder_thread = CreateThread(NULL, 0, feeder_thread_fn, NULL, 0, NULL);
        if (g_feeder_thread) g_feeder_started = 1;
#else
        if (pthread_create(&g_feeder_thread, NULL, feeder_thread_fn, NULL) == 0) {
            g_feeder_started = 1;
        }
#endif
    }
    feed_unlock();
}

static void feeder_stop_and_join(void) {
    int was_started = 0;
#ifdef _WIN32
    HANDLE th = NULL;
    feed_lock();
    was_started = g_feeder_started;
    g_feeder_started = 0;
    th = g_feeder_thread;
    g_feeder_thread = NULL;
    atomic_store_explicit(&g_feeder_stop, 1, memory_order_release);
    feed_unlock();
    if (was_started && th) {
        feed_signal_nonrt();
        WaitForSingleObject(th, 2000);
        CloseHandle(th);
    }
#else
    pthread_t th;
    feed_lock();
    was_started = g_feeder_started;
    g_feeder_started = 0;
    th = g_feeder_thread;
    atomic_store_explicit(&g_feeder_stop, 1, memory_order_release);
    pthread_cond_signal(&g_feed_cv);
    feed_unlock();
    if (was_started) {
        pthread_join(th, NULL);
    }
#endif
    // Reap any remaining retired streams synchronously now that the feeder has stopped.
    feeder_pump_once();
}

static int feeder_register_stream(MixStream *s) {
    int ok = 0;
    MixStream *reap[PS_MAX_STREAMS];
    int reap_n = 0;
    feed_lock();
    // Opportunistically compact retired slots if full.
    if (g_stream_count >= PS_MAX_STREAMS && !g_feeder_started) {
        int w = 0;
        for (int i = 0; i < g_stream_count; ++i) {
            if (g_streams[i] && atomic_load_explicit(&g_streams[i]->retired, memory_order_acquire)) {
                reap[reap_n++] = g_streams[i];
            } else if (g_streams[i]) {
                g_streams[w++] = g_streams[i];
            }
        }
        g_stream_count = w;
    }
    if (g_stream_count < PS_MAX_STREAMS) {
        g_streams[g_stream_count++] = s;
        ok = 1;
    }
    feed_unlock();
    for (int i = 0; i < reap_n; ++i) stream_destroy(reap[i]);
    if (ok) feed_signal_nonrt();
    return ok;
}

static MixVoice *find_voice_locked(uint32_t handle) {
    if (!handle) return NULL;
    uint32_t slot = handle & 0xFFu;
    if (slot >= PS_AUDIO_MAX_VOICES) return NULL;
    return atomic_load_explicit(&g_voices[slot].handle, memory_order_relaxed) == handle ? &g_voices[slot] : NULL;
}

static float clampf(float x, float lo, float hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

static float soft_limit(float x) {
    float a = fabsf(x);
    if (a <= 0.90f) return x;
    float excess = a - 0.90f;
    float y = 0.90f + 0.10f * tanhf(excess * 10.0f);
    return x < 0.0f ? -y : y;
}

static float distance_gain(const PsAudioDistanceCurve *curve, float x) {
    const PsAudioCurvePoint *a = curve->points;
    if (x <= a->distance) return a->gain;
    for (uint32_t i = 1; i < curve->count; ++i) {
        const PsAudioCurvePoint *b = &curve->points[i];
        if (x < b->distance) {
            float t = (x - a->distance) / (b->distance - a->distance);
            // FMOD Designer shape 1 uses smoothstep. Shape 2 is linear.
            if (b->shape == 1) t = t * t * (3.0f - 2.0f * t);
            return a->gain + (b->gain - a->gain) * t;
        }
        a = b;
    }
    return a->gain;
}

static int voice_paused(const MixVoice *v) {
    return v->paused || g_cat_pause[0] || g_cat_pause[v->category];
}

static void compute_voice_gains(const MixVoice *v, float *out_l, float *out_r) {
    uint8_t cat = v->category < PS_AUDIO_CATS ? v->category : 0;
    if (v->muted || g_cat_mute[0] || g_cat_mute[cat] || voice_paused(v)) {
        *out_l = 0.0f;
        *out_r = 0.0f;
        return;
    }
    float gain = v->volume * g_cat_vol[cat] * g_master_vol;
    if (gain <= 0.00001f) {
        *out_l = 0.0f;
        *out_r = 0.0f;
        return;
    }

    if (!v->is_3d && !v->distance_curve.count) {
        *out_l = gain;
        *out_r = gain;
        return;
    }

    float dx = v->pos[0] - g_lis_pos[0];
    float dy = v->pos[1] - g_lis_pos[1];
    float dz = v->pos[2] - g_lis_pos[2];
    float dist = sqrtf(dx * dx + dy * dy + dz * dz);

    float min_d = v->min_dist;
    float max_d = v->max_dist > min_d ? v->max_dist : 10000.0f;
    float atten = 1.0f;
    if (v->distance_curve.count) {
        atten = distance_gain(&v->distance_curve, (dist - min_d) / (max_d - min_d));
        if (!v->is_3d) {
            *out_l = *out_r = gain * atten;
            return;
        }
    } else if (dist > min_d) {
        float clamped = dist < max_d ? dist : max_d;
        atten = min_d / clamped;
        if (dist > max_d) atten *= clampf(1.0f - (dist - max_d) / (max_d * 0.25f + 1.0f), 0.0f, 1.0f);
    }

    // FMOD left-handed basis: right = normalize(cross(up, forward))
    float rx = g_lis_up[1] * g_lis_fwd[2] - g_lis_up[2] * g_lis_fwd[1];
    float ry = g_lis_up[2] * g_lis_fwd[0] - g_lis_up[0] * g_lis_fwd[2];
    float rz = g_lis_up[0] * g_lis_fwd[1] - g_lis_up[1] * g_lis_fwd[0];
    float rlen = sqrtf(rx * rx + ry * ry + rz * rz);

    float pan = 0.0f;
    if (dist > 0.001f && rlen > 0.001f) {
        pan = (dx * rx + dy * ry + dz * rz) / (dist * rlen);
        pan = clampf(pan, -1.0f, 1.0f);
    }

    float angle = (pan + 1.0f) * 0.78539816339f; // [0 .. pi/2]
    float g = gain * atten;
    *out_l = g * cosf(angle);
    *out_r = g * sinf(angle);
}

// Pull pre-decoded PCM from the voice's lock-free SPSC ring into src_buf.
// In realtime mode: ZERO I/O, ZERO decoder calls, ZERO allocations.
static uint32_t voice_refill_src(MixVoice *v, int realtime) {
    MixStream *s = v->stream;
    if (!s) return 0;

    uint32_t ch = v->src_ch;
    uint32_t drop = (uint32_t)v->src_pos;
    if (drop > 0) {
        uint32_t consumed = drop >= v->src_avail ? v->src_avail : drop;
        v->played_frames += consumed;
        if (v->looping && v->has_loop_points && v->loop_end > v->loop_start) {
            if (v->played_frames >= v->loop_end) {
                uint64_t span = (uint64_t)(v->loop_end - v->loop_start);
                v->played_frames = v->loop_start + ((v->played_frames - v->loop_start) % span);
            }
        } else if (v->looping && v->total_samples > 0 && v->played_frames >= v->total_samples) {
            v->played_frames %= v->total_samples;
        }
        if (drop >= v->src_avail) {
            v->src_pos -= (double)v->src_avail;
            v->src_avail = 0;
        } else {
            uint32_t rem = v->src_avail - drop;
            memmove(v->src_buf, v->src_buf + (size_t)drop * ch, (size_t)rem * ch * sizeof(float));
            v->src_avail = rem;
            v->src_pos -= (double)drop;
        }
    }

    uint32_t space = PS_VOICE_SRC_CAP - v->src_avail;
    if (space == 0) return v->src_avail;

    uint32_t wr = atomic_load_explicit(&s->wr_idx, memory_order_acquire);
    uint32_t rd = atomic_load_explicit(&s->rd_idx, memory_order_relaxed);
    uint32_t avail = wr - rd;

    if (!realtime && avail < space && !atomic_load_explicit(&s->dec_eof, memory_order_acquire)) {
        // Offline / unit-test mode: refill synchronously on demand.
        stream_refill_producer(s, PS_RING_PREFILL);
        wr = atomic_load_explicit(&s->wr_idx, memory_order_acquire);
        avail = wr - rd;
    }

    uint32_t take = avail < space ? avail : space;
    if (take > 0) {
        uint32_t pos = rd & PS_RING_MASK;
        uint32_t first = PS_RING_FRAMES - pos;
        if (first > take) first = take;
        memcpy(v->src_buf + (size_t)v->src_avail * ch, s->ring + (size_t)pos * ch, (size_t)first * ch * sizeof(float));
        if (take > first) {
            memcpy(v->src_buf + (size_t)(v->src_avail + first) * ch, s->ring, (size_t)(take - first) * ch * sizeof(float));
        }
        rd += take;
        v->src_avail += take;
        atomic_store_explicit(&s->rd_idx, rd, memory_order_release);
        avail -= take;
    }

    if (realtime && avail < PS_RING_LOW_WATER && !atomic_load_explicit(&s->dec_eof, memory_order_acquire)) {
        atomic_store_explicit(&g_feed_needed, 1, memory_order_release);
    }

    if (v->src_avail == 0 && avail == 0 && atomic_load_explicit(&s->dec_eof, memory_order_acquire)) {
        atomic_store_explicit(&v->eof, 1, memory_order_release);
    }
    return v->src_avail;
}

void ps_audio_init(void) {
    mix_ensure_init();
}

void ps_audio_set_realtime(int enabled) {
    mix_ensure_init();
    atomic_store_explicit(&g_realtime_mode, enabled != 0, memory_order_release);
    if (enabled) {
        feeder_ensure_started();
    } else {
        feeder_stop_and_join();
    }
}

void ps_audio_shutdown(void) {
    ps_audio_stop_all();
    atomic_store_explicit(&g_realtime_mode, 0, memory_order_release);
    feeder_stop_and_join();
    stream_pool_drain();
}

static uint32_t fade_frames(uint32_t ms) {
    uint64_t frames = (uint64_t)ms * PS_AUDIO_SAMPLE_RATE / 1000;
    return frames > UINT32_MAX ? UINT32_MAX : (uint32_t)frames;
}

static float fade_gain(const MixVoice *v, uint32_t offset) {
    float remaining = v->fade_step * (float)(v->fade_left - offset);
    return v->fade_step < 0.0f ? -remaining : 1.0f - remaining;
}

uint32_t ps_audio_play(Fsb5Bank *bank, uint32_t sample_index, const PsAudioPlayParams *params) {
    if (!bank) return 0;
    mix_ensure_init();

    // Open decoder and prefill SPSC ring completely outside mix_lock so the
    // real-time audio callback never stalls on file opens, Vorbis setup, or I/O.
    PsAudioDecoder *dec = ps_dec_open(bank, sample_index);
    if (!dec) return 0;

    uint32_t ls = 0, le = 0;
    int has_loop = ps_dec_has_loop(dec, &ls, &le);
    const Fsb5Sample *samp_info = fsb5_get_sample(bank, sample_index);
    uint32_t total_samples = samp_info ? samp_info->num_samples : 0;
    int looping = params ? (params->looping != 0) : has_loop;

    MixStream *stream = stream_alloc();
    if (!stream) {
        ps_dec_close(dec);
        return 0;
    }
    stream->dec = dec;
    stream->src_ch = ps_dec_channels(dec);
    stream->loop_start = ls;
    stream->loop_end = le;
    stream->has_loop_points = has_loop;
    stream->looping = looping;

    // Synchronously prefill ~85 ms so playback begins immediately with zero glitch.
    stream_refill_producer(stream, PS_RING_PREFILL);

    int realtime = atomic_load_explicit(&g_realtime_mode, memory_order_acquire);
    if (realtime) {
        feeder_ensure_started();
        if (!feeder_register_stream(stream)) {
            stream_destroy(stream);
            return 0;
        }
    }

    MixStream *evicted = NULL;
    uint32_t handle = 0;

    mix_lock();
    int slot = -1;
    // 1) Prefer an empty or already-EOF slot.
    for (int i = 0; i < PS_AUDIO_MAX_VOICES; ++i) {
        if (!atomic_load_explicit(&g_voices[i].handle, memory_order_relaxed) ||
            atomic_load_explicit(&g_voices[i].eof, memory_order_relaxed)) {
            slot = i;
            break;
        }
    }
    // 2) Otherwise steal the oldest non-looping voice.
    if (slot < 0) {
        uint64_t best_seq = ~0ULL;
        for (int i = 0; i < PS_AUDIO_MAX_VOICES; ++i) {
            if (!g_voices[i].looping && g_voices[i].start_seq < best_seq) {
                best_seq = g_voices[i].start_seq;
                slot = i;
            }
        }
    }
    // 3) Last resort: steal oldest slot 0..N.
    if (slot < 0) {
        uint64_t best_seq = ~0ULL;
        for (int i = 0; i < PS_AUDIO_MAX_VOICES; ++i) {
            if (g_voices[i].start_seq < best_seq) {
                best_seq = g_voices[i].start_seq;
                slot = i;
            }
        }
    }

    if (slot >= 0) {
        evicted = g_voices[slot].stream;
        uint32_t gen = g_gen++;
        if (gen == 0 || gen > 0x00FFFFFFu) { gen = 1; g_gen = 2; }
        handle = (gen << 8) | (uint32_t)slot;

        MixVoice *v = &g_voices[slot];
        atomic_store_explicit(&v->handle, 0, memory_order_release);
        memset(v, 0, sizeof(*v));
        v->stream = stream;
        v->src_rate = ps_dec_sample_rate(dec);
        v->src_ch = stream->src_ch;
        v->total_samples = total_samples;
        v->loop_start = ls;
        v->loop_end = le;
        v->has_loop_points = has_loop;
        v->looping = looping;
        v->volume = params && params->volume >= 0.0f ? params->volume : 1.0f;
        v->pitch = params && params->pitch > 0.01f ? clampf(params->pitch, 0.125f, 4.0f) : 1.0f;
        v->is_3d = params ? params->is_3d : 0;
        if (params && params->distance_curve.count <= PS_AUDIO_MAX_CURVE_POINTS)
            v->distance_curve = params->distance_curve;
        v->min_dist = params && params->min_dist > 0.0f ? params->min_dist : 1.0f;
        if (params && v->distance_curve.count && params->min_dist == 0.0f) v->min_dist = 0.0f;
        v->max_dist = (params && params->max_dist > 0.0f) ? params->max_dist : 10000.0f;
        if (params) memcpy(v->pos, params->pos, sizeof(v->pos));
        v->category = (params && params->category < PS_AUDIO_CATS) ? params->category : 0;
        v->start_seq = g_start_seq++;
        v->fade_left = params ? fade_frames(params->fade_in_ms) : 0;
        if (v->fade_left) v->fade_step = 1.0f / (float)v->fade_left;
        compute_voice_gains(v, &v->prev_gain_l, &v->prev_gain_r);
        atomic_store_explicit(&v->eof, 0, memory_order_relaxed);
        // Release-publish handle LAST so lock-free readers observe initialized eof == 0.
        atomic_store_explicit(&v->handle, handle, memory_order_release);
        g_active_mask |= (1ULL << (uint32_t)slot);
        atomic_store_explicit(&g_active_count, (uint32_t)__builtin_popcountll(g_active_mask), memory_order_relaxed);
        stream = NULL; // ownership transferred
    }
    mix_unlock();

    if (evicted) {
        if (realtime) {
            atomic_store_explicit(&evicted->retired, 1, memory_order_release);
            feed_signal_nonrt();
        } else {
            stream_destroy(evicted);
        }
    }
    if (stream) {
        if (realtime) {
            atomic_store_explicit(&stream->retired, 1, memory_order_release);
            feed_signal_nonrt();
        } else {
            stream_destroy(stream);
        }
    }
    return handle;
}

void ps_audio_stop(uint32_t handle) {
    ps_audio_fade_out(handle, 0);
}

void ps_audio_fade_out(uint32_t handle, uint32_t ms) {
    if (!handle) return;
    MixStream *to_retire = NULL;
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v) {
        // A release can interrupt an attack. Repeated stop(false) calls must
        // leave its original deadline intact, even for looping samples.
        float current = fade_gain(v, 0);
        if (ms && v->stream && !voice_paused(v) && current > 0.0f) {
            if (v->fade_step >= 0.0f) {
                v->fade_left = fade_frames(ms);
                v->fade_step = -current / (float)v->fade_left;
            }
            mix_unlock();
            return;
        }
        to_retire = v->stream;
        atomic_store_explicit(&v->handle, 0, memory_order_release);
        memset(v, 0, sizeof(*v));
        g_active_mask &= ~(1ULL << (handle & 0xFFu));
        atomic_store_explicit(&g_active_count, (uint32_t)__builtin_popcountll(g_active_mask), memory_order_relaxed);
    }
    mix_unlock();

    if (to_retire) {
        if (atomic_load_explicit(&g_realtime_mode, memory_order_acquire)) {
            atomic_store_explicit(&to_retire->retired, 1, memory_order_release);
            feed_signal_nonrt();
        } else {
            stream_destroy(to_retire);
        }
    }
}

void ps_audio_stop_all(void) {
    MixStream *to_retire[PS_AUDIO_MAX_VOICES];
    int n = 0;
    mix_lock();
    for (int i = 0; i < PS_AUDIO_MAX_VOICES; ++i) {
        if (g_voices[i].stream) to_retire[n++] = g_voices[i].stream;
        atomic_store_explicit(&g_voices[i].handle, 0, memory_order_release);
        memset(&g_voices[i], 0, sizeof(g_voices[i]));
    }
    g_active_mask = 0;
    atomic_store_explicit(&g_active_count, 0, memory_order_relaxed);
    mix_unlock();

    int realtime = atomic_load_explicit(&g_realtime_mode, memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        if (realtime) {
            atomic_store_explicit(&to_retire[i]->retired, 1, memory_order_release);
        } else {
            stream_destroy(to_retire[i]);
        }
    }
    if (realtime && n > 0) feed_signal_nonrt();
}

void ps_audio_voice_set_paused(uint32_t handle, int paused) {
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v) v->paused = paused != 0;
    mix_unlock();
}

void ps_audio_voice_set_volume(uint32_t handle, float volume) {
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v) v->volume = clampf(volume, 0.0f, 4.0f);
    mix_unlock();
}

void ps_audio_voice_set_pitch(uint32_t handle, float pitch) {
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v) v->pitch = clampf(pitch, 0.125f, 4.0f);
    mix_unlock();
}

void ps_audio_voice_set_mute(uint32_t handle, int muted) {
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v) v->muted = muted != 0;
    mix_unlock();
}

void ps_audio_voice_set_position(uint32_t handle, const float pos[3], int is_3d) {
    if (!pos) return;
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v) {
        v->is_3d = is_3d;
        memcpy(v->pos, pos, 12);
    }
    mix_unlock();
}

void ps_audio_voice_set_category(uint32_t handle, uint8_t category) {
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v && category < PS_AUDIO_CATS) v->category = category;
    mix_unlock();
}

int ps_audio_voice_is_finished(uint32_t handle) {
    if (!handle) return 1;
    uint32_t slot = handle & 0xFFu;
    if (slot >= PS_AUDIO_MAX_VOICES) return 1;
    uint32_t h = atomic_load_explicit(&g_voices[slot].handle, memory_order_acquire);
    if (h != handle) return 1;
    return atomic_load_explicit(&g_voices[slot].eof, memory_order_acquire) != 0;
}

int ps_audio_voice_is_playing(uint32_t handle) {
    return !ps_audio_voice_is_finished(handle);
}

float ps_audio_voice_gain_squared(uint32_t handle) {
    float gain = 0.0f;
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v && v->stream) {
        float left, right, fade = fade_gain(v, 0);
        compute_voice_gains(v, &left, &right);
        gain = (left * left + right * right) * fade * fade;
    }
    mix_unlock();
    return gain;
}

void ps_audio_set_listener(const float pos[3], const float forward[3], const float up[3]) {
    mix_lock();
    if (pos) memcpy(g_lis_pos, pos, 12);
    if (forward) memcpy(g_lis_fwd, forward, 12);
    if (up) memcpy(g_lis_up, up, 12);
    mix_unlock();
}

void ps_audio_set_master_volume(float volume) {
    mix_lock();
    g_master_vol = clampf(volume, 0.0f, 4.0f);
    mix_unlock();
}

void ps_audio_set_category_volume(uint8_t category, float volume) {
    if (category >= PS_AUDIO_CATS) return;
    mix_lock();
    g_cat_vol[category] = clampf(volume, 0.0f, 4.0f);
    mix_unlock();
}

void ps_audio_set_category_pitch(uint8_t category, float ratio) {
    if (category >= PS_AUDIO_CATS || !(ratio > 0.0f)) return;
    mix_lock();
    g_cat_pitch[category] = ratio;
    mix_unlock();
}

void ps_audio_set_category_mute(uint8_t category, int muted) {
    if (category >= PS_AUDIO_CATS) return;
    mix_lock();
    g_cat_mute[category] = (uint8_t)(muted != 0);
    mix_unlock();
}

void ps_audio_set_category_paused(uint8_t category, int paused) {
    if (category >= PS_AUDIO_CATS) return;
    mix_lock();
    g_cat_pause[category] = (uint8_t)(paused != 0);
    mix_unlock();
}

void ps_audio_set_output_paused(int paused) {
    int p = paused != 0;
    int prev = atomic_exchange_explicit(&g_output_paused, p, memory_order_acq_rel);
    if (prev && !p) {
        feed_signal_nonrt();
    }
}

void ps_audio_mix(float *out_lr, uint32_t frames) {
    if (!out_lr || frames == 0) return;
    memset(out_lr, 0, (size_t)frames * 2u * sizeof(float));
    if (atomic_load_explicit(&g_output_paused, memory_order_acquire)) {
        return;
    }
    if (atomic_load_explicit(&g_active_count, memory_order_acquire) == 0) {
        atomic_fetch_add_explicit(&g_mixed_frames, frames, memory_order_relaxed);
        return;
    }

    int realtime = atomic_load_explicit(&g_realtime_mode, memory_order_acquire);
    MixStream *finished_streams[PS_AUDIO_MAX_VOICES];
    int finished_n = 0;

    mix_lock();
    int any_mixed = 0;
    const float inv_frames = 1.0f / (float)frames;

    uint64_t mask = g_active_mask;
    while (mask) {
        uint32_t i = (uint32_t)__builtin_ctzll(mask);
        mask &= mask - 1ULL;
        MixVoice *v = &g_voices[i];
        if (!atomic_load_explicit(&v->handle, memory_order_relaxed) ||
            !v->stream ||
            atomic_load_explicit(&v->eof, memory_order_relaxed)) {
            g_active_mask &= ~(1ULL << i);
            continue;
        }

        uint8_t cat = v->category < PS_AUDIO_CATS ? v->category : 0;
        if (voice_paused(v)) {
            continue;
        }

        float tgt_l = 0.0f, tgt_r = 0.0f;
        compute_voice_gains(v, &tgt_l, &tgt_r);
        float gl = v->prev_gain_l;
        float gr = v->prev_gain_r;
        float dgl = (tgt_l - gl) * inv_frames;
        float dgr = (tgt_r - gr) * inv_frames;

        double pitch = (double)v->pitch * g_cat_pitch[0];
        if (cat) pitch *= g_cat_pitch[cat];
        double step = (double)v->src_rate * pitch / PS_AUDIO_SAMPLE_RATE;
        if (step < 0.01) step = 0.01;
        if (step > 8.0) step = 8.0;

        uint32_t ch = v->src_ch;
        uint32_t count = v->fade_step < 0.0f && v->fade_left < frames ? v->fade_left : frames;
        int silent = (gl == 0.0f && gr == 0.0f && tgt_l == 0.0f && tgt_r == 0.0f);
        uint32_t pos_i = (uint32_t)v->src_pos;
        if (step == 1.0 && v->fade_left == 0 && (double)pos_i == v->src_pos) {
            // Unity-rate fast path (48 kHz @ pitch 1.0): zero fractional interpolation.
            uint32_t f = 0;
            while (f < count) {
                uint32_t idx = (uint32_t)v->src_pos;
                if (idx >= v->src_avail) {
                    voice_refill_src(v, realtime);
                    idx = (uint32_t)v->src_pos;
                    if (idx >= v->src_avail) break;
                }
                uint32_t avail = v->src_avail - idx;
                uint32_t n = (count - f) < avail ? (count - f) : avail;
                if (!silent) {
                    any_mixed = 1;
                    float *dst = out_lr + (size_t)f * 2u;
                    if (ch == 1) {
                        const float *src = v->src_buf + idx;
                        if (dgl == 0.0f && dgr == 0.0f) {
                            for (uint32_t k = 0; k < n; ++k) {
                                float s = src[k];
                                dst[k * 2]     += s * gl;
                                dst[k * 2 + 1] += s * gr;
                            }
                        } else {
                            for (uint32_t k = 0; k < n; ++k) {
                                float s = src[k];
                                dst[k * 2]     += s * gl;
                                dst[k * 2 + 1] += s * gr;
                                gl += dgl;
                                gr += dgr;
                            }
                        }
                    } else {
                        const float *src = v->src_buf + (size_t)idx * 2u;
                        if (dgl == 0.0f && dgr == 0.0f) {
                            for (uint32_t k = 0; k < n; ++k) {
                                dst[k * 2]     += src[k * 2]     * gl;
                                dst[k * 2 + 1] += src[k * 2 + 1] * gr;
                            }
                        } else {
                            for (uint32_t k = 0; k < n; ++k) {
                                dst[k * 2]     += src[k * 2]     * gl;
                                dst[k * 2 + 1] += src[k * 2 + 1] * gr;
                                gl += dgl;
                                gr += dgr;
                            }
                        }
                    }
                }
                v->src_pos += (double)n;
                f += n;
            }
        } else {
            for (uint32_t f = 0; f < count; ++f) {
                uint32_t idx = (uint32_t)v->src_pos;
                if (idx + 1 >= v->src_avail) {
                    voice_refill_src(v, realtime);
                    idx = (uint32_t)v->src_pos;
                    if (idx >= v->src_avail) {
                        // Either true EOF (v->eof already set) or brief realtime underrun (output silence).
                        break;
                    }
                }
                if (!silent) {
                    any_mixed = 1;
                    uint32_t idx1 = (idx + 1 < v->src_avail) ? (idx + 1) : idx;
                    float frac = (float)(v->src_pos - (double)idx);

                    float sl, sr;
                    if (ch == 1) {
                        float s0 = v->src_buf[idx];
                        float s1 = v->src_buf[idx1];
                        sl = sr = s0 + (s1 - s0) * frac;
                    } else {
                        float l0 = v->src_buf[idx * 2];
                        float r0 = v->src_buf[idx * 2 + 1];
                        float l1 = v->src_buf[idx1 * 2];
                        float r1 = v->src_buf[idx1 * 2 + 1];
                        sl = l0 + (l1 - l0) * frac;
                        sr = r0 + (r1 - r0) * frac;
                    }

                    // Count output frames so pitch, source rate and loop points
                    // cannot change the event's fade duration.
                    if (f < v->fade_left) {
                        float gain = fade_gain(v, f);
                        sl *= gain;
                        sr *= gain;
                    }
                    out_lr[f * 2]     += sl * gl;
                    out_lr[f * 2 + 1] += sr * gr;
                    gl += dgl;
                    gr += dgr;
                }
                v->src_pos += step;
            }
        }
        v->fade_left = v->fade_left > frames ? v->fade_left - frames : 0;
        if (!v->fade_left && v->fade_step < 0.0f)
            atomic_store_explicit(&v->eof, 1, memory_order_release);
        v->prev_gain_l = tgt_l;
        v->prev_gain_r = tgt_r;

        if (atomic_load_explicit(&v->eof, memory_order_relaxed)) {
            // Detach stream while keeping v->handle + v->eof = 1 so
            // ps_audio_voice_is_finished(handle) still reports true.
            finished_streams[finished_n++] = v->stream;
            v->stream = NULL;
            g_active_mask &= ~(1ULL << i);
        }
    }

    atomic_store_explicit(&g_active_count, (uint32_t)__builtin_popcountll(g_active_mask), memory_order_release);
    mix_unlock();

    // In realtime mode, only flag retired (zero free/close on audio callback thread);
    // feeder thread reaps them asynchronously. In non-realtime mode, destroy directly.
    for (int i = 0; i < finished_n; ++i) {
        if (realtime) {
            atomic_store_explicit(&finished_streams[i]->retired, 1, memory_order_release);
        } else {
            stream_destroy(finished_streams[i]);
        }
    }

    if (any_mixed) {
        for (uint32_t i = 0; i < frames * 2u; ++i) {
            out_lr[i] = soft_limit(out_lr[i]);
        }
    }
    atomic_fetch_add_explicit(&g_mixed_frames, frames, memory_order_relaxed);
}

uint32_t ps_audio_voice_position_ms(uint32_t handle) {
    if (!handle) return 0;
    uint32_t ms = 0;
    mix_lock();
    MixVoice *v = find_voice_locked(handle);
    if (v && v->src_rate > 0) {
        uint64_t played = v->played_frames + (uint64_t)(uint32_t)v->src_pos;
        if (v->looping && v->has_loop_points && v->loop_end > v->loop_start && played >= v->loop_end) {
            uint64_t span = (uint64_t)(v->loop_end - v->loop_start);
            played = v->loop_start + ((played - v->loop_start) % span);
        } else if (v->looping && v->total_samples > 0 && played >= v->total_samples) {
            played %= v->total_samples;
        }
        ms = (uint32_t)((played * 1000ULL) / v->src_rate);
    }
    mix_unlock();
    return ms;
}

uint32_t ps_audio_active_voice_count(void) {
    return atomic_load_explicit(&g_active_count, memory_order_relaxed);
}

uint64_t ps_audio_mixed_frames(void) {
    return atomic_load_explicit(&g_mixed_frames, memory_order_relaxed);
}
