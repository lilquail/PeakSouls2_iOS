// 48 kHz stereo float32 software mixer for PeakSouls (platform-neutral C11).
#ifndef PS_AUDIO_MIXER_H
#define PS_AUDIO_MIXER_H

#include "fsb5.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PS_AUDIO_SAMPLE_RATE = 48000,
    PS_AUDIO_CHANNELS = 2,
    PS_AUDIO_MAX_VOICES = 64,
    PS_AUDIO_MAX_CURVE_POINTS = 12,
};

typedef struct {
    float distance; // normalized between min_dist and max_dist
    float gain;
    uint32_t shape; // interpolation leading into this point
} PsAudioCurvePoint;

typedef struct {
    uint32_t count;
    PsAudioCurvePoint points[PS_AUDIO_MAX_CURVE_POINTS];
} PsAudioDistanceCurve;

typedef struct {
    float volume;      // 0..1+ (default 1.0)
    float pitch;       // frequency multiplier (default 1.0)
    int looping;       // 1 = loop sample (uses FSB5 loop chunk if present, else full sample)
    int is_3d;         // stereo pan and default rolloff, independent of custom curves
    float min_dist;    // 3D min distance (default 1.0)
    float max_dist;    // 3D max distance (default 10000.0)
    float pos[3];      // 3D world position
    uint8_t category;  // 0 = master, 1..31 = child categories
    uint32_t fade_in_ms;
    PsAudioDistanceCurve distance_curve;
} PsAudioPlayParams;

void ps_audio_init(void);
void ps_audio_shutdown(void);

// Start playing sample_index from bank. Returns opaque non-zero handle, or 0 on failure.
uint32_t ps_audio_play(Fsb5Bank *bank, uint32_t sample_index, const PsAudioPlayParams *params);
void ps_audio_stop(uint32_t handle);
void ps_audio_fade_out(uint32_t handle, uint32_t ms);
void ps_audio_stop_all(void);

void ps_audio_voice_set_paused(uint32_t handle, int paused);
void ps_audio_voice_set_volume(uint32_t handle, float volume);
void ps_audio_voice_set_pitch(uint32_t handle, float pitch);
void ps_audio_voice_set_mute(uint32_t handle, int muted);
void ps_audio_voice_set_position(uint32_t handle, const float pos[3], int is_3d);
void ps_audio_voice_set_category(uint32_t handle, uint8_t category);

// Returns 1 if the voice has naturally reached EOF (or was stopped/invalidated).
int ps_audio_voice_is_finished(uint32_t handle);
int ps_audio_voice_is_playing(uint32_t handle);
float ps_audio_voice_gain_squared(uint32_t handle);
uint32_t ps_audio_voice_position_ms(uint32_t handle);

// Global listener & category/master controls.
void ps_audio_set_listener(const float pos[3], const float forward[3], const float up[3]);
void ps_audio_set_master_volume(float volume);
void ps_audio_set_category_volume(uint8_t category, float volume);
void ps_audio_set_category_pitch(uint8_t category, float ratio);
void ps_audio_set_category_mute(uint8_t category, int muted);
void ps_audio_set_category_paused(uint8_t category, int paused);

// Global output pause (for iOS backgrounding / interruptions).
void ps_audio_set_output_paused(int paused);

// Enable dedicated background decoder feeder thread so ps_audio_mix() performs
// zero disk I/O, zero decoder seeks, and zero heap allocations on real-time callbacks.
void ps_audio_set_realtime(int enabled);

// Render `frames` stereo float32 frames (2 * frames floats) at 48,000 Hz.
// Safe to call from an iOS AudioQueue callback or a Windows audio thread / unit test.
void ps_audio_mix(float *out_lr, uint32_t frames);

// Diagnostic stats (lock-free approximate counters).
uint32_t ps_audio_active_voice_count(void);
uint64_t ps_audio_mixed_frames(void);

#ifdef __cplusplus
}
#endif

#endif
