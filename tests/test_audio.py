"""Unit tests for PeakSouls FSB5 parser, Vorbis/MP3/PCM decoders,
48 kHz stereo mixer, FMOD guest integration, and iOS ARM64 compilation."""
from __future__ import annotations

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools import config

ROOT = config.ROOT
CLANG = config.find_clang()
DARWIN_HDRS = config.DARWIN_HDRS
DEFAULT_GAME_SOUND = config.DEFAULT_GAME_DIR / "sound"


AUDIO_HARNESS_C = r"""
#include "fsb5.h"
#include "audio_decode.h"
#include "audio_mixer.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void wr32le(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void wr64le(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

// Build a valid in-memory FSB5 v1 bank containing 1 PCM16 sample with a sine wave.
static uint8_t *make_pcm16_fsb5(const char *name, uint32_t freq_code, uint32_t sample_rate,
                                uint32_t channels, uint32_t frames, double hz,
                                int with_loop, uint32_t loop_s, uint32_t loop_e,
                                size_t *out_size) {
    uint32_t shdr_size = with_loop ? (8 + 4 + 8) : 8;
    size_t nlen = strlen(name) + 1;
    uint32_t name_size = (uint32_t)(4 + nlen);
    // Align data_base to 16 bytes like FMOD.
    uint32_t meta_raw = 60 + shdr_size + name_size;
    uint32_t pad = (16 - (meta_raw & 15)) & 15;
    name_size += pad;
    uint32_t data_size = frames * channels * 2;
    size_t total = 60 + shdr_size + name_size + data_size;

    uint8_t *buf = (uint8_t *)calloc(1, total);
    assert(buf);
    memcpy(buf, "FSB5", 4);
    wr32le(buf + 4, 1);           // version
    wr32le(buf + 8, 1);           // num_samples
    wr32le(buf + 12, shdr_size);
    wr32le(buf + 16, name_size);
    wr32le(buf + 20, data_size);
    wr32le(buf + 24, FSB5_MODE_PCM16);

    uint64_t sh = (uint64_t)(with_loop ? 1 : 0)
                | ((uint64_t)(freq_code & 0xF) << 1)
                | ((uint64_t)(channels == 2 ? 1 : 0) << 5)
                | ((uint64_t)0 << 6)
                | ((uint64_t)frames << 34);
    wr64le(buf + 60, sh);
    if (with_loop) {
        uint32_t chdr = (0u) | (8u << 1) | (3u << 25); // last chunk, size=8, type=LOOP(3)
        wr32le(buf + 68, chdr);
        wr32le(buf + 72, loop_s);
        wr32le(buf + 76, loop_e);
    }

    uint8_t *ntab = buf + 60 + shdr_size;
    wr32le(ntab, 4);
    memcpy(ntab + 4, name, nlen);

    int16_t *pcm = (int16_t *)(buf + 60 + shdr_size + name_size);
    for (uint32_t i = 0; i < frames; ++i) {
        double t = (double)i / (double)sample_rate;
        int16_t v = (int16_t)(sin(2.0 * 3.141592653589793 * hz * t) * 20000.0);
        for (uint32_t c = 0; c < channels; ++c) {
            pcm[i * channels + c] = v;
        }
    }
    *out_size = total;
    return buf;
}

static void rms_lr(const float *lr, uint32_t frames, double *out_l, double *out_r) {
    double sl = 0.0, sr = 0.0;
    for (uint32_t i = 0; i < frames; ++i) {
        assert(isfinite(lr[i * 2]) && isfinite(lr[i * 2 + 1]));
        sl += (double)lr[i * 2] * (double)lr[i * 2];
        sr += (double)lr[i * 2 + 1] * (double)lr[i * 2 + 1];
    }
    *out_l = sqrt(sl / (double)frames);
    *out_r = sqrt(sr / (double)frames);
}

static void test_mixer_core(void) {
    ps_audio_init();

    // 1) One-shot 24 kHz mono sine wave -> resampled to 48 kHz stereo, drains cleanly to EOF.
    size_t sz = 0;
    uint8_t *raw = make_pcm16_fsb5("s000000001", 6, 24000, 1, 1200, 440.0, 0, 0, 0, &sz);
    Fsb5Bank *bank = fsb5_open_memory(raw, sz, 1);
    free(raw); // Verify FMOD_OPENMEMORY copy independence!
    assert(bank && fsb5_sample_count(bank) == 1 && fsb5_find_sample(bank, "S000000001") == 0);

    PsAudioPlayParams p = { .volume = 0.8f, .pitch = 1.0f, .looping = 0, .category = 2 };
    uint32_t vh = ps_audio_play(bank, 0, &p);
    assert(vh != 0 && ps_audio_voice_is_playing(vh) && !ps_audio_voice_is_finished(vh));

    float out[1024 * 2];
    ps_audio_mix(out, 1024);
    double rl = 0, rr = 0;
    rms_lr(out, 1024, &rl, &rr);
    assert(rl > 0.25 && rr > 0.25 && fabs(rl - rr) < 0.01);

    // 1200 frames @ 24 kHz = 2400 frames @ 48 kHz -> should finish after 3 more 1024-frame blocks.
    for (int i = 0; i < 4; ++i) ps_audio_mix(out, 1024);
    assert(ps_audio_voice_is_finished(vh) && !ps_audio_voice_is_playing(vh));

    // Category changes affect active voices and compose with master pitch.
    vh = ps_audio_play(bank, 0, &p);
    ps_audio_set_category_pitch(2, 0.5f);
    ps_audio_mix(out, 960);
    assert(ps_audio_voice_position_ms(vh) == 10);
    ps_audio_set_category_pitch(0, 2.0f);
    ps_audio_mix(out, 480);
    assert(ps_audio_voice_position_ms(vh) == 20);
    ps_audio_set_category_paused(0, 1);
    ps_audio_mix(out, 480);
    assert(ps_audio_voice_position_ms(vh) == 20);
    ps_audio_set_category_paused(0, 0);
    ps_audio_set_category_pitch(0, 1.0f);
    ps_audio_set_category_pitch(2, 1.0f);
    ps_audio_stop(vh);
    fsb5_release(bank);

    // 2) Looping sample stays alive past 5x its duration.
    raw = make_pcm16_fsb5("m000000001", 9, 48000, 2, 512, 330.0, 1, 64, 448, &sz);
    bank = fsb5_open_memory(raw, sz, 1);
    free(raw);
    assert(bank);
    PsAudioPlayParams lp = { .volume = 1.0f, .pitch = 1.0f, .looping = 1, .category = 1 };
    vh = ps_audio_play(bank, 0, &lp);
    assert(vh != 0);
    for (int i = 0; i < 8; ++i) ps_audio_mix(out, 1024);
    rms_lr(out, 1024, &rl, &rr);
    assert(rl > 0.3 && rr > 0.3 && ps_audio_voice_is_playing(vh));

    // Pause silences output without ending voice.
    ps_audio_voice_set_paused(vh, 1);
    ps_audio_mix(out, 1024);
    rms_lr(out, 1024, &rl, &rr);
    assert(rl == 0.0 && rr == 0.0 && ps_audio_voice_is_playing(vh));
    ps_audio_voice_set_paused(vh, 0);

    // Category mute silences output.
    ps_audio_set_category_mute(1, 1);
    ps_audio_mix(out, 1024); // ramp down
    ps_audio_mix(out, 1024); // settled at 0
    rms_lr(out, 1024, &rl, &rr);
    assert(rl < 0.001 && rr < 0.001);
    ps_audio_set_category_mute(1, 0);
    ps_audio_stop(vh);

    // A 20 ms event fade lasts 960 output frames, even across loops, rate
    // changes and a pause. Multiple stop requests must not prolong it.
    lp.fade_in_ms = 20;
    lp.pitch = 0.5f;
    vh = ps_audio_play(bank, 0, &lp);
    ps_audio_mix(out, 240);
    rms_lr(out, 240, &rl, &rr);
    assert(rl > 0.02 && rl < 0.15);
    ps_audio_voice_set_paused(vh, 1);
    ps_audio_mix(out, 1024);
    ps_audio_voice_set_paused(vh, 0);
    ps_audio_voice_set_pitch(vh, 2.0f);
    ps_audio_mix(out, 720);
    rms_lr(out + 480 * 2, 240, &rl, &rr);
    assert(rl > 0.3);
    ps_audio_fade_out(vh, 20);
    ps_audio_mix(out, 480);
    ps_audio_fade_out(vh, 20);
    ps_audio_mix(out, 479);
    assert(ps_audio_voice_is_playing(vh));
    rms_lr(out + 239 * 2, 240, &rl, &rr);
    assert(rl > 0.02 && rl < 0.15);
    ps_audio_mix(out, 1);
    assert(ps_audio_voice_is_finished(vh));

    // Releasing midway through an attack must not jump to full volume.
    vh = ps_audio_play(bank, 0, &lp);
    ps_audio_mix(out, 120);
    ps_audio_fade_out(vh, 10);
    ps_audio_mix(out, 1024);
    for (int i = 0; i < 480 * 2; ++i) assert(fabsf(out[i]) <= 0.126f);
    for (int i = 480 * 2; i < 1024 * 2; ++i) assert(out[i] == 0.0f);
    assert(ps_audio_voice_is_finished(vh));

    lp.fade_in_ms = 0;
    lp.volume = 0;
    vh = ps_audio_play(bank, 0, &lp);
    ps_audio_mix(out, 1024);
    rms_lr(out, 1024, &rl, &rr);
    assert(rl == 0.0 && rr == 0.0);
    ps_audio_fade_out(vh, 20);
    ps_audio_stop(vh);
    assert(ps_audio_voice_is_finished(vh));
    fsb5_release(bank);

    // 3) 3D panning & distance rolloff.
    const float lpos[3] = {0, 0, 0}, lfwd[3] = {0, 0, 1}, lup[3] = {0, 1, 0};
    ps_audio_set_listener(lpos, lfwd, lup);
    raw = make_pcm16_fsb5("s3d", 9, 48000, 1, 4096, 500.0, 1, 0, 0, &sz);
    bank = fsb5_open_memory(raw, sz, 1);
    free(raw);

    // Source to the right (+X = +2.0)
    PsAudioPlayParams p3d = {
        .volume = 1.0f, .pitch = 1.0f, .looping = 1, .is_3d = 1,
        .min_dist = 2.0f, .max_dist = 50.0f, .pos = {2.0f, 0.0f, 0.0f}, .category = 2
    };
    vh = ps_audio_play(bank, 0, &p3d);
    ps_audio_mix(out, 512);
    rms_lr(out, 512, &rl, &rr);
    assert(rr > rl * 5.0 && rr > 0.3);

    // Move source to the left (-X = -10.0) -> left dominates AND quieter than dist=2.
    double near_r = rr;
    const float far_left[3] = {-10.0f, 0.0f, 0.0f};
    ps_audio_voice_set_position(vh, far_left, 1);
    ps_audio_mix(out, 512); // ramp
    ps_audio_mix(out, 512); // settled
    rms_lr(out, 512, &rl, &rr);
    assert(rl > rr * 5.0 && rl < near_r * 0.4);

    ps_audio_stop(vh);

    // A custom distance envelope replaces inverse rolloff. Compare identical
    // PCM windows at 20% of the range, with a different destination shape.
    p3d.min_dist = 0;
    p3d.pos[0] = 10;
    p3d.distance_curve = (PsAudioDistanceCurve){2, {{0, 1, 1}, {1, 0, 1}}};
    vh = ps_audio_play(bank, 0, &p3d);
    ps_audio_mix(out, 512);
    rms_lr(out, 512, &rl, &rr);
    assert(fabs(rr / near_r - 0.896) < 0.001);
    const float beyond[3] = {51, 0, 0};
    ps_audio_voice_set_position(vh, beyond, 1);
    ps_audio_mix(out, 512);
    ps_audio_mix(out, 512);
    rms_lr(out, 512, &rl, &rr);
    assert(rl == 0 && rr == 0);
    ps_audio_stop(vh);
    p3d.distance_curve.points[1].shape = 2;
    vh = ps_audio_play(bank, 0, &p3d);
    ps_audio_mix(out, 512);
    rms_lr(out, 512, &rl, &rr);
    assert(fabs(rr / near_r - 0.8) < 0.001);
    // Same envelope on a 2D cue scales both channels without panning.
    ps_audio_voice_set_position(vh, far_left, 0);
    assert(fabsf(ps_audio_voice_gain_squared(vh) - 2 * 0.8f * 0.8f) < 0.0001f);
    ps_audio_voice_set_position(vh, beyond, 0);
    assert(ps_audio_voice_gain_squared(vh) == 0.0f);
    ps_audio_stop(vh);
    fsb5_release(bank);

    // 4) All 13 DS2 loose Vorbis setup CRC32s present in the external table.
    static const uint32_t ds2_crcs[13] = {
        0x1bbad506u, 0x2ba1a444u, 0x39e4f39au, 0x5949b893u, 0x6a5436bfu,
        0x6aad13bcu, 0x6d1cdf90u, 0x7d121031u, 0x8d00698du, 0xa4f666fcu,
        0xc55efa16u, 0xd7913109u, 0xf2781a42u
    };
    for (int i = 0; i < 13; ++i) {
        uint32_t cb_sz = 0;
        const uint8_t *cb = ps_vorbis_find_codebook(ds2_crcs[i], &cb_sz);
        assert(cb && cb_sz > 100);
    }

    // 5) Realtime feeder thread mode: SPSC ring feeds looping audio with zero callback I/O.
    ps_audio_set_realtime(1);
    raw = make_pcm16_fsb5("m_rt", 9, 48000, 2, 1024, 440.0, 1, 64, 960, &sz);
    bank = fsb5_open_memory(raw, sz, 1);
    free(raw);
    assert(bank);
    PsAudioPlayParams rtp = { .volume = 0.9f, .pitch = 1.0f, .looping = 1, .category = 1 };
    vh = ps_audio_play(bank, 0, &rtp);
    assert(vh != 0);
    for (int i = 0; i < 4; ++i) ps_audio_mix(out, 1024);
    rms_lr(out, 1024, &rl, &rr);
    assert(rl > 0.25 && rr > 0.25 && ps_audio_voice_is_playing(vh));
    ps_audio_stop(vh);
    fsb5_release(bank);
    ps_audio_shutdown();
    puts("PASS  FSB5 memory copy, resampler, looping, 3D panning/rolloff, categories, realtime feeder, 13 Vorbis codebooks");
}

static void test_real_sound_dir(const char *sound_dir) {
    char path[1024];
    // 1) Decode all 12 Vorbis samples in frpg2_smain.fsb through the mixer.
    snprintf(path, sizeof(path), "%s/frpg2_smain.fsb", sound_dir);
    Fsb5Bank *smain = fsb5_open_file(path);
    assert(smain && fsb5_mode(smain) == FSB5_MODE_VORBIS && fsb5_sample_count(smain) == 12);
    int m2 = fsb5_find_sample(smain, "m000000002");
    assert(m2 >= 0);

    PsAudioPlayParams mp = { .volume = 1.0f, .pitch = 1.0f, .looping = 1, .category = 1 };
    uint32_t vh = ps_audio_play(smain, (uint32_t)m2, &mp);
    assert(vh != 0);
    float out[1024 * 2];
    double max_rms = 0.0;
    for (int i = 0; i < 64; ++i) {
        ps_audio_mix(out, 1024);
        double rl = 0, rr = 0;
        rms_lr(out, 1024, &rl, &rr);
        if (rl > max_rms) max_rms = rl;
        if (rr > max_rms) max_rms = rr;
    }
    assert(max_rms > 0.01);
    ps_audio_stop(vh);
    fsb5_release(smain);

    // 2) Decode MP3 sample in frpg2_ps202140.fsb.
    snprintf(path, sizeof(path), "%s/frpg2_ps202140.fsb", sound_dir);
    Fsb5Bank *mp3b = fsb5_open_file(path);
    assert(mp3b && fsb5_mode(mp3b) == FSB5_MODE_MPEG && fsb5_sample_count(mp3b) == 1);
    vh = ps_audio_play(mp3b, 0, &mp);
    assert(vh != 0);
    max_rms = 0.0;
    for (int i = 0; i < 32; ++i) {
        ps_audio_mix(out, 1024);
        double rl = 0, rr = 0;
        rms_lr(out, 1024, &rl, &rr);
        if (rl > max_rms) max_rms = rl;
    }
    assert(max_rms > 0.01);
    ps_audio_stop(vh);
    fsb5_release(mp3b);
    puts("PASS  Real DS2 FSB5 Vorbis (frpg2_smain) and MP3 (frpg2_ps202140) live mix");
}

int main(int argc, char **argv) {
    test_mixer_core();
    if (argc >= 2 && argv[1][0]) {
        test_real_sound_dir(argv[1]);
    }
    return 0;
}
"""


@unittest.skipUnless(os.name == "nt" and CLANG is not None, "Windows LLVM required")
class AudioPipelineTests(unittest.TestCase):
    def test_decoder_and_mixer(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            src = p / "audio_test.c"
            exe = p / "audio_test.exe"
            src.write_text(AUDIO_HARNESS_C, encoding="ascii")
            subprocess.run(
                [
                    CLANG, "-std=gnu11", "-O2", "-Wall", "-Wextra",
                    "-D_CRT_SECURE_NO_WARNINGS",
                    "-Isrc/audio",
                    str(src),
                    *(str(s) for s in config.AUDIO_SRCS),
                    "-o", str(exe),
                ],
                cwd=ROOT,
                check=True,
            )
            args = [str(exe)]
            game_sound = os.environ.get("PEAKSOULS_TEST_GAME")
            sound_dir = (Path(game_sound) / "sound") if game_sound else DEFAULT_GAME_SOUND
            if (sound_dir / "frpg2_smain.fsb").is_file():
                args.append(str(sound_dir))
            subprocess.run(args, cwd=td, check=True, timeout=30)

    @unittest.skipUnless(DARWIN_HDRS.is_dir(), "Darwin libc headers required")
    def test_arm64_ios_compile(self):
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            for s in config.AUDIO_SRCS:
                subprocess.run(
                    [
                        CLANG, "-target", config.TARGET_IOS,
                        "-isystem", str(DARWIN_HDRS),
                        "-std=gnu11", "-O2", "-DNDEBUG",
                        "-Isrc/audio",
                        "-c", str(s),
                        "-o", str(tdp / f"{s.stem}.o"),
                    ],
                    cwd=ROOT,
                    check=True,
                )
            subprocess.run(
                [
                    CLANG, "-target", config.TARGET_IOS,
                    "-ffreestanding", "-fblocks", "-Oz", "-Wall", "-Wextra", "-Werror",
                    "-std=gnu11", "-fobjc-arc", "-DPS_AOT=1",
                    "-Isrc/ios", "-Isrc/drm", "-Isrc/graphics", "-Isrc/recomp", "-Isrc/audio",
                    "-c", str(config.AUDIO_OUT_SRC),
                    "-o", str(tdp / "AudioOut.o"),
                ],
                cwd=ROOT,
                check=True,
            )


if __name__ == "__main__":
    unittest.main()
