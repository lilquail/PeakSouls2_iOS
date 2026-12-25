#include "Prologue.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// One player, owned by the New Game controller. The real-time audio consumer
// uses a lock-free SPSC ring; buffers are allocated only while playing.
enum { AUDIO_RING = PS_MOVIE_RATE * 4, LUMA = PS_MOVIE_W * PS_MOVIE_H };
static pthread_t worker;
static int joinable;
static char path[1100];
static atomic_int running, cancel, paused, error;
static atomic_uint decoded, presented, mixed, underruns;
static float (*samples)[2];
static atomic_uint written, readAt;
static atomic_int mixBusy;
static pthread_mutex_t videoLock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *yuv;
static unsigned pending;
static atomic_uint clockSamples;
static atomic_int started, draining;

static uint64_t nowNs(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static int cancelled(void) { return atomic_load_explicit(&cancel, memory_order_acquire); }
static int active(void) {
    return atomic_load_explicit(&running, memory_order_acquire) &&
           !cancelled() &&
           atomic_load_explicit(&started, memory_order_acquire);
}

// Pace on a monotonic clock even when the audio device is unavailable.
// Only the worker advances it. Leave two queued AudioQueue buffers for output.
static uint64_t epoch;
static int waitFor(unsigned target) {
    while (!cancelled()) {
        uint64_t now = nowNs();
        if (atomic_load(&paused)) {
            while (atomic_load(&paused) && !cancelled()) usleep(10000);
            epoch += nowNs() - now;
            continue;
        }
        unsigned cur = (unsigned)((now - epoch) * PS_MOVIE_RATE / 1000000000);
        atomic_store_explicit(&clockSamples, cur, memory_order_relaxed);
        unsigned goal = target + 2u * PS_AQ_FRAMES;
        if (cur >= goal) return 1;
        unsigned rem_us = (unsigned)(((uint64_t)(goal - cur) * 1000000ULL) / PS_MOVIE_RATE);
        usleep(rem_us > 16000u ? 16000u : (rem_us < 2000u ? 2000u : rem_us));
    }
    return 0;
}

static void queueAudio(const float *stereo, unsigned n) {
    if (!samples || !n) return;
    unsigned w = atomic_load_explicit(&written, memory_order_relaxed);
    unsigned r = atomic_load_explicit(&readAt, memory_order_acquire);
    unsigned used = w - r;
    unsigned avail = used < AUDIO_RING ? AUDIO_RING - used : 0;
    if (n > avail) n = avail;
    for (unsigned i = 0; i < n; ++i) {
        float *dst = samples[(w + i) % AUDIO_RING];
        dst[0] = stereo[2*i];
        dst[1] = stereo[2*i+1];
    }
    atomic_store_explicit(&written, w + n, memory_order_release);
}

void PSMovieMix(float *stereo, unsigned frames) {
    if (!active() || atomic_load_explicit(&paused, memory_order_relaxed)) return;
    atomic_fetch_add_explicit(&mixBusy, 1, memory_order_acq_rel);
    if (active() && samples) {
        unsigned w = atomic_load_explicit(&written, memory_order_acquire);
        unsigned r = atomic_load_explicit(&readAt, memory_order_relaxed);
        unsigned cur = atomic_load_explicit(&clockSamples, memory_order_relaxed);
        // Catch up after a device interruption. Never wait in the callback.
        if (cur > r + PS_MOVIE_RATE / 10) r = cur < w ? cur : w;
        unsigned n = w - r;
        if (n > frames) n = frames;
        if (n < frames && !atomic_load_explicit(&draining, memory_order_acquire))
            atomic_fetch_add_explicit(&underruns, 1, memory_order_relaxed);
        for (unsigned i = 0; i < n; ++i) {
            const float *src = samples[(r + i) % AUDIO_RING];
            for (int c = 0; c < 2; c++) {
                float v = stereo[2*i+c] + src[c];
                stereo[2*i+c] = v < -1 ? -1 : v > 1 ? 1 : v;
            }
        }
        atomic_store_explicit(&readAt, r + n, memory_order_release);
        atomic_fetch_add_explicit(&mixed, n, memory_order_relaxed);
    }
    atomic_fetch_sub_explicit(&mixBusy, 1, memory_order_release);
}

static void queueVideo(const uint8_t *planes[3], const int strides[3], unsigned t) {
    if (!t) {
        epoch = nowNs();
        atomic_store_explicit(&started, 1, memory_order_release);
    }
    if (!waitFor(t)) return;
    atomic_fetch_add_explicit(&decoded, 1, memory_order_relaxed);
    // Keep only the most recent image if the game drops a present.
    pthread_mutex_lock(&videoLock);
    if (yuv) {
        uint8_t *dst = yuv;
        for (unsigned i = 0; i < 3; ++i) {
            int w = PS_MOVIE_W >> !!i, h = PS_MOVIE_H >> !!i;
            for (int j = 0; j < h; ++j, dst += w)
                memcpy(dst, planes[i] + j * strides[i], w);
        }
        pending = 1;
    }
    pthread_mutex_unlock(&videoLock);
}

int PSMoviePresent(PSMovieUpload upload, void *context) {
    if (!active()) return 0;
    if (pthread_mutex_trylock(&videoLock)) return 1;
    if (pending && yuv && active()) {
        const uint8_t *planes[] = { yuv, yuv + LUMA, yuv + LUMA + LUMA / 4 };
        const int strides[] = { PS_MOVIE_W, PS_MOVIE_W / 2, PS_MOVIE_W / 2 };
        if (upload(context, planes, strides)) atomic_fetch_add_explicit(&presented, 1, memory_order_relaxed);
        else {
            atomic_store(&error, 2); // local renderer failure, distinct from AVERROR(ENOENT)
            PSMovieCancel();
        }
        pending = 0;
    }
    pthread_mutex_unlock(&videoLock);
    return active();
}

static void *play(void *unused) {
    (void)unused;
    PSMovieSink sink = { cancelled, queueAudio, queueVideo };
    int rc = PSMovieDecode(path, &sink);
    atomic_store_explicit(&draining, 1, memory_order_release);
    if (!cancelled()) {
        if (rc < 0) atomic_store(&error, rc);
        else waitFor(atomic_load(&decoded) * (PS_MOVIE_RATE / 24));
    }
    atomic_store_explicit(&running, 0, memory_order_release);
    return NULL;
}

void PSMovieCancel(void) { atomic_store_explicit(&cancel, 1, memory_order_release); }
void PSMoviePause(int pause) { atomic_store_explicit(&paused, !!pause, memory_order_release); }
int PSMovieFinished(void) { return !atomic_load_explicit(&running, memory_order_acquire); }

void PSMovieClose(void) {
    PSMovieCancel();
    if (joinable) {
        pthread_join(worker, NULL);
        joinable = 0;
    }
    atomic_store_explicit(&running, 0, memory_order_release);
    while (atomic_load_explicit(&mixBusy, memory_order_acquire) != 0) usleep(1000);
    pthread_mutex_lock(&videoLock);
    free(yuv);
    yuv = NULL;
    pending = 0;
    pthread_mutex_unlock(&videoLock);
    free(samples);
    samples = NULL;
}

int PSMovieStart(const char *gameDir) {
    if (!gameDir || !PSMovieFinished()) return 0;
    PSMovieClose();
    int n = snprintf(path, sizeof path, "%s/movie/prologue.wmv", gameDir);
    if (n < 0 || (unsigned)n >= sizeof path) return 0;
    samples = malloc((size_t)AUDIO_RING * sizeof(*samples));
    yuv = malloc(LUMA + LUMA / 2);
    if (!samples || !yuv) {
        free(samples); samples = NULL;
        free(yuv); yuv = NULL;
        atomic_store(&error, 1);
        return 0;
    }
    atomic_store(&started, 0);
    atomic_store(&draining, 0);
    atomic_store(&clockSamples, 0);
    atomic_store(&decoded, 0);
    atomic_store(&presented, 0);
    atomic_store(&mixed, 0);
    atomic_store(&underruns, 0);
    atomic_store(&written, 0);
    atomic_store(&readAt, 0);
    pthread_mutex_lock(&videoLock);
    pending = 0;
    pthread_mutex_unlock(&videoLock);
    atomic_store(&error, 0);
    atomic_store(&cancel, 0);
    atomic_store_explicit(&running, 1, memory_order_release);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 2u << 20);
    int rc = pthread_create(&worker, &attr, play, NULL);
    pthread_attr_destroy(&attr);
    if (rc) {
        atomic_store(&error, 1); // worker creation failed
        atomic_store(&running, 0);
        PSMovieClose();
        return 0;
    }
    joinable = 1;
    return 1;
}

void PSMovieReport(char *out, unsigned capacity) {
    const char *state = !atomic_load(&running) ? "idle" : cancelled() ? "stopping" :
                        atomic_load(&paused) ? "paused" : atomic_load(&started) ? "playing" : "opening";
    snprintf(out, capacity, "\nPrologue decoded %u, uploaded %u, audio frames %u, underruns %u, error %d, %s",
             atomic_load(&decoded), atomic_load(&presented), atomic_load(&mixed),
             atomic_load(&underruns), atomic_load(&error), state);
}
