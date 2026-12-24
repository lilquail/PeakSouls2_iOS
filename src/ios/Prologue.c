#include "Prologue.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// One player, owned by the New Game controller. The real-time consumers
// never wait for the worker and never borrow memory from the codec.
enum { AUDIO_RING = PS_MOVIE_RATE * 4, LUMA = PS_MOVIE_W * PS_MOVIE_H };
static pthread_t worker;
static int joinable;
static char path[1100];
static atomic_int running, cancel, paused, error;
static atomic_uint decoded, presented, mixed, underruns;
static pthread_mutex_t audioLock = PTHREAD_MUTEX_INITIALIZER;
static float samples[AUDIO_RING][2];
static unsigned written, readAt;
static pthread_mutex_t videoLock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t yuv[LUMA + LUMA / 2];
static unsigned pending;
static atomic_uint clockSamples;
static atomic_int started, draining;

static uint64_t nowNs(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static int cancelled(void) { return atomic_load(&cancel); }
static int active(void) { return atomic_load(&running) && !cancelled() && atomic_load(&started); }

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
        atomic_store(&clockSamples, cur);
        if (cur >= target + 2048) return 1;
        usleep(2000);
    }
    return 0;
}

static void queueAudio(const float *stereo, unsigned n) {
    pthread_mutex_lock(&audioLock);
    for (unsigned i = 0; i < n; ++i) {
        float *dst = samples[(written + i) % AUDIO_RING];
        dst[0] = stereo[2*i];
        dst[1] = stereo[2*i+1];
    }
    written += n;
    if (written - readAt > AUDIO_RING) readAt = written - AUDIO_RING;
    pthread_mutex_unlock(&audioLock);
}

void PSMovieMix(float *stereo, unsigned frames) {
    if (!active() || atomic_load(&paused) || pthread_mutex_trylock(&audioLock)) return;
    if (active()) {
        unsigned cur = atomic_load(&clockSamples);
        // Catch up after a device interruption. Never wait in the callback.
        if (cur > readAt + PS_MOVIE_RATE / 10) readAt = cur < written ? cur : written;
        unsigned n = written - readAt;
        if (n > frames) n = frames;
        if (n < frames && !atomic_load(&draining))
            atomic_fetch_add(&underruns, 1);
        for (unsigned i = 0; i < n; ++i) {
            const float *src = samples[(readAt + i) % AUDIO_RING];
            for (int c = 0; c < 2; c++) {
                float v = stereo[2*i+c] + src[c];
                stereo[2*i+c] = v < -1 ? -1 : v > 1 ? 1 : v;
            }
        }
        readAt += n;
        atomic_fetch_add(&mixed, n);
    }
    pthread_mutex_unlock(&audioLock);
}

static void queueVideo(const uint8_t *planes[3], const int strides[3], unsigned t) {
    if (!t) {
        epoch = nowNs();
        atomic_store(&started, 1);
    }
    if (!waitFor(t)) return;
    atomic_fetch_add(&decoded, 1);
    // Keep only the most recent image if the game drops a present.
    pthread_mutex_lock(&videoLock);
    uint8_t *dst = yuv;
    for (unsigned i = 0; i < 3; ++i) {
        int w = PS_MOVIE_W >> !!i, h = PS_MOVIE_H >> !!i;
        for (int j = 0; j < h; ++j, dst += w)
            memcpy(dst, planes[i] + j * strides[i], w);
    }
    pending = 1;
    pthread_mutex_unlock(&videoLock);
}

int PSMoviePresent(PSMovieUpload upload, void *context) {
    if (!active()) return 0;
    if (pthread_mutex_trylock(&videoLock)) return 1;
    if (pending && active()) {
        const uint8_t *planes[] = { yuv, yuv + LUMA, yuv + LUMA + LUMA / 4 };
        const int strides[] = { PS_MOVIE_W, PS_MOVIE_W / 2, PS_MOVIE_W / 2 };
        if (upload(context, planes, strides)) atomic_fetch_add(&presented, 1);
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
    atomic_store(&draining, 1);
    if (!cancelled()) {
        if (rc < 0) atomic_store(&error, rc);
        else waitFor(atomic_load(&decoded) * (PS_MOVIE_RATE / 24));
    }
    atomic_store(&running, 0);
    return NULL;
}

void PSMovieCancel(void) { atomic_store(&cancel, 1); }
void PSMoviePause(int pause) { atomic_store(&paused, !!pause); }
int PSMovieFinished(void) { return !atomic_load(&running); }

void PSMovieClose(void) {
    PSMovieCancel();
    if (joinable) {
        pthread_join(worker, NULL);
        joinable = 0;
    }
}

int PSMovieStart(const char *gameDir) {
    if (!gameDir || !PSMovieFinished()) return 0;
    PSMovieClose();
    int n = snprintf(path, sizeof path, "%s/movie/prologue.wmv", gameDir);
    if (n < 0 || (unsigned)n >= sizeof path) return 0;
    atomic_store(&started, 0);
    atomic_store(&draining, 0);
    atomic_store(&clockSamples, 0);
    atomic_store(&decoded, 0);
    atomic_store(&presented, 0);
    atomic_store(&mixed, 0);
    atomic_store(&underruns, 0);
    pthread_mutex_lock(&audioLock);
    written = readAt = 0;
    pthread_mutex_unlock(&audioLock);
    pthread_mutex_lock(&videoLock);
    pending = 0;
    pthread_mutex_unlock(&videoLock);
    atomic_store(&error, 0);
    atomic_store(&cancel, 0);
    atomic_store(&running, 1);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 2u << 20);
    int rc = pthread_create(&worker, &attr, play, NULL);
    pthread_attr_destroy(&attr);
    if (rc) {
        atomic_store(&error, 1); // worker creation failed
        atomic_store(&running, 0);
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
