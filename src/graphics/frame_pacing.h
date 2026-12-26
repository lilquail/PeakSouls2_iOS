#ifndef PEAKSOULS_FRAME_PACING_H
#define PEAKSOULS_FRAME_PACING_H
#include <stdint.h>

enum { PS_DEFAULT_FPS = 60 };
static const unsigned PSFrameRates[] = {30, 40, 45, PS_DEFAULT_FPS};
enum { PS_FPS_COUNT = sizeof PSFrameRates / sizeof PSFrameRates[0] };

static inline unsigned PSFrameRateIndex(unsigned fps) {
    for (unsigned i = 0; i < PS_FPS_COUNT; ++i)
        if (PSFrameRates[i] == fps) return i;
    return PS_FPS_COUNT - 1;
}

static inline unsigned PSFrameRateAt(unsigned index) {
    return index < PS_FPS_COUNT ? PSFrameRates[index] : PS_DEFAULT_FPS;
}

typedef struct {
    uint64_t deadline, interval;
    unsigned fps;
} PSFramePacer;

// Pace the return from Present. The next update starts after the wait, so
// input is sampled after sleeping and the GPU can finish the submitted work.
// Maintain an absolute schedule across wakeup jitter. A missed deadline or
// rate change starts a fresh interval without issuing catch-up frames.
static inline uint64_t PSFrameDeadline(PSFramePacer *p, unsigned fps, uint64_t now, double tickSeconds) {
    if (p->fps != fps || !p->deadline) {
        p->fps = fps;
        p->interval = (uint64_t)(1.0 / (tickSeconds * fps) + 0.5);
        p->deadline = now;
        return 0;
    }
    p->deadline += p->interval;
    if (p->deadline <= now) {
        p->deadline = now;
        return 0;
    }
    return p->deadline;
}
#endif
