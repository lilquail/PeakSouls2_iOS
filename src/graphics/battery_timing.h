#ifndef PEAKSOULS_BATTERY_TIMING_H
#define PEAKSOULS_BATTERY_TIMING_H

// Keep the launch reading and a bounded tail in the shareable startup report.
// The session log itself only retains its last 4 KiB in the report.
enum { PS_BATTERY_ROWS = 128 };
typedef enum {
    PS_BATTERY_START, PS_BATTERY_SAMPLE, PS_BATTERY_PAUSE, PS_BATTERY_RESUME, PS_BATTERY_STOP
} PSBatteryEvent;

typedef struct {
    unsigned elapsed, active, fps;
    int percent, power, thermal;
    PSBatteryEvent event;
} PSBatterySample;

typedef struct {
    PSBatterySample rows[PS_BATTERY_ROWS];
    unsigned count, omitted;
} PSBatteryHistory;

static inline int PSBatteryPercent(float level) {
    return level >= 0 && level <= 1 ? (int)(level * 100.0f + 0.5f) : -1;
}

static inline const PSBatterySample *PSBatteryAt(const PSBatteryHistory *h, unsigned index) {
    if (index >= h->count) return 0;
    if (!index) return &h->rows[0];
    return &h->rows[1 + (h->omitted + index - 1) % (PS_BATTERY_ROWS - 1)];
}

static inline int PSBatteryRecord(PSBatteryHistory *h, PSBatterySample sample) {
    if (sample.event == PS_BATTERY_START) {
        h->count = 1;
        h->omitted = 0;
        h->rows[0] = sample;
        return 1;
    }
    if (!h->count) return 0;
    const PSBatterySample *last = PSBatteryAt(h, h->count - 1);
    if (last->event == PS_BATTERY_STOP) return 0;
    // Level and power notifications can arrive together or alongside a poll.
    // Retain a once-per-minute checkpoint even if every reading is unchanged.
    if (sample.event == PS_BATTERY_SAMPLE && sample.elapsed < last->elapsed + 60 &&
        sample.percent == last->percent && sample.power == last->power &&
        sample.fps == last->fps && sample.thermal == last->thermal) return 0;
    if (h->count < PS_BATTERY_ROWS) h->rows[h->count++] = sample;
    else {
        h->rows[1 + h->omitted % (PS_BATTERY_ROWS - 1)] = sample;
        ++h->omitted;
    }
    return 1;
}
#endif
