// Optional host test. Decode into counters only, with no display or audio device.
#include "Prologue.h"
#include <assert.h>
#include <stdio.h>
static unsigned frames, samples, cancelAt, maxAhead;
static int cancelled(void) { return cancelAt && frames >= cancelAt; }
static void audio(const float *stereo, unsigned n) {
    assert(stereo && n);
    samples += n;
}
static void video(const uint8_t *planes[3], const int strides[3], unsigned t) {
    assert(t == frames * 2000);
    for (unsigned i = 0; i < 3; i++)
        assert(planes[i] && strides[i] >= (PS_MOVIE_W >> !!i));
    if (samples > t && samples - t > maxAhead) maxAhead = samples - t;
    assert(samples >= t || frames > 6000);
    frames++;
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    PSMovieSink sink = {cancelled, audio, video};
    assert(PSMovieDecode("no-such-movie.wmv", &sink) < 0);
    cancelAt = 12;
    assert(PSMovieDecode(argv[1], &sink) < 0 && frames == cancelAt);
    cancelAt = frames = samples = 0;
    int rc = PSMovieDecode(argv[1], &sink);
    printf("Decoder %d, frames %u, stereo samples %u, peak lead %u\n", rc, frames, samples, maxAhead);
    return rc || frames != 6030 || samples != frames * (PS_MOVIE_RATE / 24) || maxAhead >= 4 * PS_MOVIE_RATE;
}
