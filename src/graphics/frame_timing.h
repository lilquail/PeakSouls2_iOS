#ifndef PEAKSOULS_FRAME_TIMING_H
#define PEAKSOULS_FRAME_TIMING_H
#include <stdint.h>
#include "frame_pacing.h"
#include "metal_pass.h"

// Only sort a snapshot when formatting a report.
enum { PS_TIMING_WINDOW = 240, PS_HITCH_HISTORY = 4 };
typedef struct {
    float ms[PS_TIMING_WINDOW];
    unsigned next, count, fps;
    double previous;
} PSTimingSeries;

// Guest render encoders, excluding presentation and MetalFX internals.
// Only the first row counts encoders. Draw restores are a subset of standalone
// restores. Merged restores run inside guest color passes.
typedef struct {
    unsigned color, depthOnly, native, clearOnly, restores;
    unsigned drawRestores, mergedRestores;
    unsigned backgrounds, toneClears, replacedDepthClears;
} PSRenderPassCounts;

static inline unsigned PSRenderPassTotal(PSRenderPassCounts p) {
    return p.color + p.depthOnly + p.native + p.clearOnly + p.restores;
}

typedef struct {
    double d3d, pipelines, shaders, buffers, waits, drawable;
    double cpuThread, cpuWait, cpuCs, cpuIo, cpuFmod;
    double d3dLock, mainIo, archive, creation;
    uint64_t readBytes, archiveBytes;
    unsigned reads, writes, textures, newBuffers, scene, hasThreadTime, fps;
    unsigned draws, builds, evictions, allocations, reuses, fences;
    unsigned changed, unchanged, writeMaps;
    uint64_t unchangedBytes, stagedBytes;
    PSRenderPassCounts passes;
} PSFrameCost;

// Keep session totals even when title screens replace all the recent samples.
typedef struct {
    unsigned frames, threadSamples;
    double d3d, cpuThread, cpuCs, waits, drawable;
    uint64_t draws, changed, unchanged, writeMaps, unchangedBytes, stagedBytes;
    PSRenderPassCounts passes;
    PSMetalColorStats colors;
    PSMetalFirstUses firstUses;
} PSFrameTotals;

typedef struct {
    PSFrameCost peak;
    double gap;
    uint64_t priorBytes;
    unsigned frame, slowFrames, priorTextures;
} PSHitch;

typedef struct {
    PSTimingSeries displayed, submitted, drawable, gpuBatch;
    PSTimingSeries worldDisplay, worldGpuBatch;
    PSFrameTotals world, other;
    PSFrameCost costs[PS_TIMING_WINDOW];
    PSHitch hitches[PS_HITCH_HISTORY]; // most recent burst first
    PSHitch scenePeak;
    double lastSlow, activeSeconds, firstSerious;
    unsigned frame, recent, bursts, drawableMismatches;
    unsigned thermalSamples[4];
    unsigned capFrames[PS_FPS_COUNT];
} PSFrameTiming;

typedef struct {
    double mean, p95, max;
    unsigned longIntervals;
} PSTimingSummary;

static inline void PSTimingAdd(PSTimingSeries *s, double seconds) {
    if (!(seconds >= 0)) return;
    s->ms[s->next] = (float)(seconds * 1000.0);
    s->next = (s->next + 1) % PS_TIMING_WINDOW;
    if (s->count < PS_TIMING_WINDOW) ++s->count;
}

static inline void PSTimingTick(PSTimingSeries *s, double now) {
    if (!(now > s->previous)) return;
    if (s->previous > 0) PSTimingAdd(s, now - s->previous);
    s->previous = now;
}

// A display interval belongs to gameplay only if both endpoints are world
// frames. Use the same timestamp boundary as the all-frame series on resume.
static inline void PSTimingDisplay(PSFrameTiming *t, double shown, int world, unsigned fps) {
    if (!(shown > t->displayed.previous)) return;
    // Display callbacks may lag a settings change by several frames. Start
    // fresh windows when the first drawable at the new rate actually appears.
    if (t->displayed.fps != fps) {
        t->displayed = (PSTimingSeries){.fps = fps};
        t->worldDisplay = (PSTimingSeries){.fps = fps};
    }
    if (!t->displayed.previous || !world) t->worldDisplay.previous = 0;
    if (world) PSTimingTick(&t->worldDisplay, shown);
    PSTimingTick(&t->displayed, shown);
}

static inline void PSTimingGpuBatch(PSFrameTiming *t, double seconds, int world) {
    PSTimingAdd(&t->gpuBatch, seconds);
    if (world) PSTimingAdd(&t->worldGpuBatch, seconds);
}

// Sample at the compiler's existing cadence. Frame gaps exclude app pauses,
// so switching away from the game doesn't inflate time to thermal pressure.
static inline void PSTimingThermal(PSFrameTiming *t, unsigned state) {
    if (state >= 4) return;
    if (state >= 2 && !t->thermalSamples[2] && !t->thermalSamples[3])
        t->firstSerious = t->activeSeconds;
    ++t->thermalSamples[state];
}

// One loading burst can stall several consecutive frames. Retain its worst
// frame plus up to half a second of preceding traffic, even after the rolling
// series wraps. Only scan history when replacing a peak.
static inline void PSTimingHitch(PSFrameTiming *t, double now, PSFrameCost cost) {
    const PSTimingSeries *s = &t->submitted;
    double gap = now - s->previous;
    if (gap < 1.8 / (cost.fps ? cost.fps : PS_DEFAULT_FPS)) return;
    if (!t->lastSlow || s->previous - t->lastSlow >= 1.0) {
        for (unsigned i = PS_HITCH_HISTORY - 1; i; --i) t->hitches[i] = t->hitches[i-1];
        t->hitches[0] = (PSHitch){0};
        ++t->bursts;
    }
    t->lastSlow = now;
    PSHitch *h = t->hitches;
    ++h->slowFrames;
    // Only track archive activity near frames with a world camera.
    // Preserve the worst gap near archive reads even if the history fills.
    int candidate = cost.scene && gap > t->scenePeak.gap;
    if (!candidate && gap <= h->gap) return;
    PSHitch sample = {.gap=gap, .peak=cost, .frame=t->frame, .slowFrames=h->slowFrames};
    double age = 0;
    for (unsigned i=1; i<=t->recent && age<500; ++i) {
        unsigned j = (s->next + PS_TIMING_WINDOW - i) % PS_TIMING_WINDOW;
        sample.priorBytes += t->costs[j].archiveBytes;
        sample.priorTextures += t->costs[j].textures;
        age += s->ms[j];
    }
    if (candidate && (sample.priorBytes || cost.archiveBytes)) t->scenePeak = sample;
    if (gap > h->gap) *h = sample;
}

// Store work with the gap it belongs to. Other series can advance at different
// rates, especially when the GPU executes several batches per present.
// Return the accepted interval's totals for attachment statistics. Keep the
// breakdown out of the rolling cost history and hitch snapshots.
static inline PSFrameTotals *PSTimingSubmit(PSFrameTiming *t, double now, PSFrameCost cost) {
    PSTimingSeries *s = &t->submitted;
    if (!(now > s->previous)) return NULL;
    PSFrameTotals *sum = NULL;
    ++t->frame;
    ++t->capFrames[PSFrameRateIndex(cost.fps)];
    if (s->previous > 0) {
        sum = cost.scene ? &t->world : &t->other;
        ++sum->frames;
        sum->draws += cost.draws;
        sum->passes.color += cost.passes.color;
        sum->passes.depthOnly += cost.passes.depthOnly;
        sum->passes.native += cost.passes.native;
        sum->passes.clearOnly += cost.passes.clearOnly;
        sum->passes.restores += cost.passes.restores;
        sum->passes.drawRestores += cost.passes.drawRestores;
        sum->passes.mergedRestores += cost.passes.mergedRestores;
        sum->passes.backgrounds += cost.passes.backgrounds;
        sum->passes.toneClears += cost.passes.toneClears;
        sum->passes.replacedDepthClears += cost.passes.replacedDepthClears;
        sum->d3d += cost.d3d;
        sum->cpuCs += cost.cpuCs;
        sum->waits += cost.waits;
        sum->drawable += cost.drawable;
        if (cost.hasThreadTime) {
            ++sum->threadSamples;
            sum->cpuThread += cost.cpuThread;
        }
        sum->changed += cost.changed;
        sum->unchanged += cost.unchanged;
        sum->writeMaps += cost.writeMaps;
        sum->unchangedBytes += cost.unchangedBytes;
        sum->stagedBytes += cost.stagedBytes;
        t->activeSeconds += now - s->previous;
        PSTimingHitch(t, now, cost);
        t->costs[s->next] = cost;
        if (t->recent < PS_TIMING_WINDOW) ++t->recent;
    } else {
        t->lastSlow = 0;
        t->recent = 0;
    }
    PSTimingTick(s, now);
    return sum;
}

static inline PSFrameCost PSTimingWorst(const PSFrameTiming *t) {
    unsigned worst = 0;
    for (unsigned i = 1; i < t->submitted.count; ++i)
        if (t->submitted.ms[i] > t->submitted.ms[worst]) worst = i;
    return t->costs[worst];
}

static inline double PSLongFrameMs(unsigned fps) {
    return 1500.0 / (fps ? fps : PS_DEFAULT_FPS);
}

static inline PSTimingSummary PSTimingSummarize(const PSTimingSeries *s) {
    PSTimingSummary out = {0};
    if (!s->count) return out;
    double longFrameMs = PSLongFrameMs(s->fps);
    float sorted[PS_TIMING_WINDOW];
    for (unsigned i = 0; i < s->count; ++i) {
        float value = s->ms[i];
        out.mean += value;
        out.longIntervals += value > longFrameMs;
        unsigned j = i;
        while (j && sorted[j - 1] > value) {
            sorted[j] = sorted[j - 1];
            --j;
        }
        sorted[j] = value;
    }
    out.mean /= s->count;
    out.p95 = sorted[(95 * s->count - 1) / 100];
    out.max = sorted[s->count - 1];
    return out;
}

#endif
