// Input/windowing, render size, Steam keyboard, gamepad, Metal cache/timing, blend & BC decode tests.
#include <math.h>
#include "../src/recomp/recomp_input.c"
#include "recomp_test_common.h"
#include "../src/graphics/texture_bc.h"
#include "../src/graphics/metal_blend.h"
#include "../src/graphics/frame_timing.h"
#include "../src/graphics/battery_timing.h"
#include "../src/graphics/metal_cache.h"
#include "../src/graphics/metal_pass.h"
#include "../src/graphics/render_size.h"
#include "../src/graphics/cpu_timing.h"

static void test_metal_cache(void) {
    static PSPsoCache c;
    PSPsoKey k = {.vs = 1, .blend = 3, .rtv_fmt = {80}};
    uint32_t strides[15] = {32, 64, 16};
    PSPsoSetInputs(&k, 2, 5, strides);
    for (unsigned i = 1; i <= 512; ++i) {
        k.ps = 10 + i;
        assert(!PSPsoFind(&c, &k));
        assert(PSPsoInsert(&c, &k) == i);
    }
    strides[1] = 128; // stream 1 is left over from an unrelated layout
    PSPsoSetInputs(&k, 2, 5, strides);
    for (unsigned pass = 0; pass < 10; ++pass) {
        for (unsigned i = 1; i <= 512; ++i) {
            k.ps = 10 + i;
            assert(PSPsoFind(&c, &k) == i);
        }
    }
    assert(c.builds == 512 && !c.evictions && c.hits == 5120);
    PSPsoKey diffStride = k;
    diffStride.strides[2] = 48;
    assert(PSPsoBucket(&diffStride) != PSPsoBucket(&k) && !PSPsoFind(&c, &diffStride));
    // Construct a distinct key that collides in the same bucket to exercise chaining & removal.
    PSPsoKey other = k;
    other.ps = 50000;
    while (PSPsoBucket(&other) != PSPsoBucket(&k)) ++other.ps;
    assert(PSPsoBucket(&other) == PSPsoBucket(&k) && !PSPsoFind(&c, &other));
    unsigned collision = PSPsoInsert(&c, &other);
    assert(PSPsoFind(&c, &k) == 512 && PSPsoFind(&c, &other) == collision);
    PSPsoRemove(&c, 512);
    assert(!PSPsoFind(&c, &k) && PSPsoFind(&c, &other) == collision);
    assert(PSPsoInsert(&c, &k) == 512);
    for (unsigned i = c.count + 1; i <= PS_PSO_CACHE_MAX; ++i) {
        k.ps = 10 + i;
        assert(PSPsoInsert(&c, &k) == i);
    }
    k.ps = 11;
    assert(PSPsoFind(&c, &k) == 1);
    k.ps = 12345;
    assert(PSPsoInsert(&c, &k) == 2 && c.evictions == 1);
    k.ps = 12;
    assert(!PSPsoFind(&c, &k));
    k.ps = 11;
    assert(PSPsoFind(&c, &k) == 1 && c.count == PS_PSO_CACHE_MAX);
    for (unsigned i = 1; i <= c.used; ++i) PSPsoRemove(&c, i);
    assert(!c.count && !c.newest && !c.oldest && !PSPsoFind(&c, &k));

    // Canonical content deduplication for input layouts, blend states, active VS streams & stencil attachment
    static PSLayoutCache lc;
    static PSBlendCache bc;
    PSD3D11InputLayoutDesc il1 = {.Count = 2, .Elements = {
        {.SemanticName = "POSITION", .SemanticIndex = 0, .Format = 2, .InputSlot = 0},
        {.SemanticName = "TEXCOORD", .SemanticIndex = 0, .Format = 16, .InputSlot = 2},
    }};
    PSD3D11InputLayoutDesc il1_dup = il1;
    PSD3D11InputLayoutDesc il2 = il1;
    il2.Elements[1].InputSlot = 1;
    uint32_t lid1 = PSLayoutIntern(&lc, &il1);
    assert(lid1 == 1 && PSLayoutIntern(&lc, &il1_dup) == lid1);
    assert(PSLayoutIntern(&lc, &il2) == 2 && lc.count == 2);

    PSDxbcShaderInfo depthOnlyVs = {.vs_input_count = 1, .vs_inputs = {{.name = "position", .semantic_index = 0}}};
    PSDxbcShaderInfo texturedVs = {.vs_input_count = 2, .vs_inputs = {{.name = "Position"}, {.name = "texcoord"}}};
    PSVertexStreams depthStreams = {0}, texturedStreams = {0};
    assert(PSPsoActiveInputMask(&depthStreams, &lc, lid1, &depthOnlyVs) == 1u);
    assert(PSPsoActiveInputMask(&texturedStreams, &lc, lid1, &texturedVs) == 5u);
    assert(PSPsoActiveInputMask(&depthStreams, &lc, lid1, &depthOnlyVs) == 1u);
    // Keep shader matches across stride changes, then switch the same VS to a different layout.
    PSPsoKey vertexKey = {0};
    strides[2] = 48;
    PSPsoSetInputs(&vertexKey, lid1, PSPsoActiveInputMask(&texturedStreams, &lc, lid1, &texturedVs), strides);
    assert(vertexKey.strides[0] == 32 && !vertexKey.strides[1] && vertexKey.strides[2] == 48);
    PSPsoSetInputs(&vertexKey, 2, PSPsoActiveInputMask(&texturedStreams, &lc, 2, &texturedVs), strides);
    assert(vertexKey.strides[1] == 128 && !vertexKey.strides[2]);
    assert(!PSPsoActiveInputMask(&texturedStreams, &lc, 0, &texturedVs));
    assert(!PSPsoActiveInputMask(&texturedStreams, &lc, lc.count + 1, &texturedVs));
    assert(PSPsoActiveInputMask(&texturedStreams, &lc, lid1, &texturedVs) == 5u);

    PSD3D11BlendDesc bd1 = {.IndependentBlendEnable = 0, .RenderTarget = {{.BlendEnable = 1, .RenderTargetWriteMask = 15}}};
    PSD3D11BlendDesc bd1_noise = bd1;
    bd1_noise.RenderTarget[3].BlendEnable = 1; // ignored when IndependentBlendEnable == 0
    uint32_t bid1 = PSBlendIntern(&bc, &bd1);
    assert(bid1 == 1 && PSBlendIntern(&bc, &bd1_noise) == bid1 && bc.count == 1);

    PSPsoKey depthOnlyKey = {.vs = 1, .ps = 2, .dsv_fmt = 260, .stencil_fmt = 0};
    PSPsoKey stencilKey = depthOnlyKey;
    stencilKey.stencil_fmt = 260;
    assert(PSPsoBucket(&depthOnlyKey) != PSPsoBucket(&stencilKey));

    // Odd-sized uploads must leave the next constant snapshot aligned.
    // A failed allocation leaves both the cursor and the last offset intact.
    uint32_t used = 0, offset = 123;
    assert(PSStageReserve(&used, 17, &offset) && !offset && used == 32);
    assert(PSStageReserve(&used, 64, &offset) && offset == 32 && used == 96);
    assert(!PSStageReserve(&used, PS_STAGE_SLAB_BYTES - 95, &offset) && used == 96 && offset == 32);
    assert(PSStageReserve(&used, PS_STAGE_SLAB_BYTES - 96, &offset) && offset == 96);
    assert(used == PS_STAGE_SLAB_BYTES && !PSStageReserve(&used, 1, &offset));
    used = 0;
    assert(!PSStageReserve(&used, UINT32_MAX, &offset) && !PSStageReserve(&used, 0, &offset));
    assert(PSStageReserve(&used, 16, &offset) && !offset && used == 16);

    PSBufferPool p = {0};
    assert(!PSBufferReturn(&p, 0) && !PSBufferReturn(&p, PS_BUF_SINGLE_MAX + 1));
    for (unsigned i = 1; i <= PS_BUF_POOL_MAX; ++i) assert(PSBufferReturn(&p, ((i & 63u) + 1u) * 16u) == i);
    assert(!PSBufferReturn(&p, 16) && !PSBufferTake(&p, 15));
    for (unsigned i = 1; i <= PS_BUF_POOL_MAX; ++i) assert(PSBufferTake(&p, ((i & 63u) + 1u) * 16u) != 0);
    assert(!p.bytes && !PSBufferTake(&p, 16));
    for (unsigned i = 0; i < PS_BUF_POOL_BYTES / PS_BUF_SINGLE_MAX; ++i)
        assert(PSBufferReturn(&p, PS_BUF_SINGLE_MAX));
    assert(!PSBufferReturn(&p, 16) && PSBufferTake(&p, PS_BUF_SINGLE_MAX));
    assert(PSBufferReturn(&p, 16));

    PSEncoderBindings b = {0};
    assert(PSBindChanged(&b, &b.cb[0][1], 2) && !PSBindChanged(&b, &b.cb[0][1], 2));
    assert(PSBindChanged(&b, &b.cb[1][1], 2)); // other shader stage
    assert(PSBindChanged(&b, &b.cb[0][1], 3)); // renamed storage
    assert(PSBindChanged(&b, &b.cb[0][1], 1)); // restore default
    assert(PSCbNeedsBind(&b, 0, 2, 10));
    assert(PSCbRecordBind(&b, 0, 2, 10, 0x1000u) == PS_BIND_BUFFER);
    assert(!PSCbNeedsBind(&b, 0, 2, 10));
    assert(PSCbNeedsBind(&b, 0, 2, 11));
    assert(PSCbRecordBind(&b, 0, 2, 11, 0x1000u) == PS_BIND_OFFSET);
    assert(PSCbNeedsBind(&b, 0, 2, 12));
    assert(PSCbRecordBind(&b, 0, 2, 12, 0x2000u) == PS_BIND_BUFFER);
    assert(PSVertexBindChanged(&b, 0, 9, 16) == PS_BIND_BUFFER);
    assert(PSVertexBindChanged(&b, 0, 9, 16) == PS_BIND_UNCHANGED);
    assert(PSVertexBindChanged(&b, 0, 9, 32) == PS_BIND_OFFSET && b.skipped == 3);
    assert(PSVertexBindChanged(&b, 0, 10, 64) == PS_BIND_BUFFER); // renamed on discard
    b.vb[0] = 0; // unbound
    assert(PSVertexBindChanged(&b, 0, 10, 128) == PS_BIND_BUFFER);

    // Each encoder needs the first bind. Compare float bits, including signed zero.
    PSEncoderBindings state = {0};
    float blend[4] = {0};
    double vp[6] = {0, 0, 1311, 603, 0, 1};
    uint64_t scissor[4] = {0, 0, 1311, 603};
    assert(PSBindBytesChanged(&state, &state.hasBlend, state.blendFactor, blend, sizeof blend));
    assert(!PSBindBytesChanged(&state, &state.hasBlend, state.blendFactor, blend, sizeof blend));
    blend[3] = -0.0f;
    assert(PSBindBytesChanged(&state, &state.hasBlend, state.blendFactor, blend, sizeof blend));
    assert(!memcmp(state.blendFactor, blend, sizeof blend));
    assert(PSBindBytesChanged(&state, &state.hasVp, state.vp, vp, sizeof vp));
    assert(!PSBindBytesChanged(&state, &state.hasVp, state.vp, vp, sizeof vp));
    vp[5] = 0.5;
    assert(PSBindBytesChanged(&state, &state.hasVp, state.vp, vp, sizeof vp) && state.vp[5] == 0.5);
    assert(PSBindBytesChanged(&state, &state.hasScissor, state.scissor, scissor, sizeof scissor));
    assert(!PSBindBytesChanged(&state, &state.hasScissor, state.scissor, scissor, sizeof scissor));
    scissor[2] = 1312;
    assert(PSBindBytesChanged(&state, &state.hasScissor, state.scissor, scissor, sizeof scissor));
    assert(state.scissor[2] == 1312 && state.skipped == 3);

    // Per-thread guest CPU telemetry top-N accumulator
    assert(PSCPUDelta(0, 100) == 0 && PSCPUDelta(100, 90) == 0 && PSCPUDelta(100, 350) == 250);
    PSGuestCPUTotals cpu_tot = {0};
    PSAccumulateGuestCPU(&cpu_tot, (PSGuestCPU){.ns = 500, .tid = 1});
    PSAccumulateGuestCPU(&cpu_tot, (PSGuestCPU){.ns = 1500, .tid = 2});
    PSAccumulateGuestCPU(&cpu_tot, (PSGuestCPU){.ns = 200, .tid = 3});
    PSAccumulateGuestCPU(&cpu_tot, (PSGuestCPU){.ns = 1000, .tid = 4});
    assert(cpu_tot.finished == 4 && cpu_tot.ns == 3200);
    assert(cpu_tot.top[0].tid == 2 && cpu_tot.top[1].tid == 4 && cpu_tot.top[2].tid == 1);

    // PSPsoCache last-hit slot must update on insert/find and invalidate on PSPsoRemove
    assert(c.last == 0);
    PSPsoKey last_key = {.vs = 7, .ps = 99, .rtv_fmt = {80}};
    unsigned prev_last = PSPsoInsert(&c, &last_key);
    assert(prev_last != 0 && c.last == prev_last);
    assert(PSPsoFind(&c, &last_key) == prev_last);
    PSPsoRemove(&c, prev_last);
    assert(c.last == 0 && PSPsoFind(&c, &last_key) == 0);

    // Inline Wide UI layout resolution & stats
    g_ps_ui_wide = 0;
    assert(PSUIResolveInline(0) == 0 && PSRecompUILayoutStats().centered == 0);
    g_ps_ui_wide = 1;
    assert(PSUIResolveInline(0) == PS_UI_CENTER);
    assert(PSUIResolveInline(PS_UI_LEFT) == PS_UI_LEFT);
    assert(PSUIResolveInline(PS_UI_BLEED) == 0);
    assert(PSRecompUILayoutStats().centered == 1 && PSRecompUILayoutStats().left == 1 && PSRecompUILayoutStats().bleed == 1);
    g_ps_ui_wide = 0;
}

static void test_constant_updates(void) {
    // Unaligned partial updates, every mismatch position, and unequal guards.
    uint8_t src[128], dst[128];
    for (unsigned i = 0; i < sizeof src; ++i) src[i] = (uint8_t)(3 * i + 1);
    for (unsigned n = 0; n <= 120; ++n) {
        memset(dst, 0x5a, sizeof dst);
        memcpy(dst + 1, src + 3, n);
        assert(ps_bytes_equal(dst + 1, src + 3, n));
        assert(!ps_update_bytes(dst + 1, src + 3, n));
        for (unsigned i = 0; i < n; ++i) {
            dst[1 + i] ^= 0x80;
            assert(!ps_bytes_equal(dst + 1, src + 3, n));
            assert(ps_update_bytes(dst + 1, src + 3, n));
            assert(!memcmp(dst + 1, src + 3, n));
        }
        assert(dst[0] == 0x5a && dst[n + 1] == 0x5a);
    }
    // Equal bit differences in two words must not cancel. Copy the full suffix.
    dst[33] ^= 1;
    dst[41] ^= 1;
    dst[120] ^= 2;
    assert(ps_update_bytes(dst + 1, src + 3, 120));
    assert(!memcmp(dst + 1, src + 3, 120));
}

static void test_battery_history(void) {
    assert(PSBatteryPercent(-1) == -1 && PSBatteryPercent(NAN) == -1);
    assert(PSBatteryPercent(0) == 0 && PSBatteryPercent(1) == 100);
    assert(PSBatteryPercent(0.44999f) == 45 && PSBatteryPercent(1.1f) == -1);
    PSBatteryHistory h = {0};
    PSBatterySample s = {.percent=35, .power=2, .fps=30, .event=PS_BATTERY_START};
    assert(PSBatteryRecord(&h, s));
    s.event = PS_BATTERY_SAMPLE;
    s.elapsed = 15;
    s.active = 12;
    assert(!PSBatteryRecord(&h, s));
    s.elapsed = 60;
    s.active = 57;
    assert(PSBatteryRecord(&h, s));
    s.elapsed = 65;
    s.percent = 45;
    assert(PSBatteryRecord(&h, s));
    s.power = 1; // Unplugged without a level change.
    assert(PSBatteryRecord(&h, s) && !PSBatteryRecord(&h, s));
    s.fps = 40;
    assert(PSBatteryRecord(&h, s));
    s.thermal = 1;
    assert(PSBatteryRecord(&h, s));
    s.event = PS_BATTERY_PAUSE;
    assert(PSBatteryRecord(&h, s));
    s.elapsed += 240;
    s.event = PS_BATTERY_RESUME;
    assert(PSBatteryRecord(&h, s));
    assert(PSBatteryAt(&h, h.count - 1)->active == PSBatteryAt(&h, h.count - 2)->active);
    assert(PSBatteryAt(&h, 3)->power == 1 && PSBatteryAt(&h, 3)->percent == 45);
    s.event = PS_BATTERY_SAMPLE;
    for (unsigned i = 0; i < 3 * PS_BATTERY_ROWS; ++i) {
        s.elapsed += 60;
        s.active += 60;
        assert(PSBatteryRecord(&h, s));
    }
    s.event = PS_BATTERY_STOP;
    assert(PSBatteryRecord(&h, s) && !PSBatteryRecord(&h, s));
    assert(h.count == PS_BATTERY_ROWS && h.omitted == 2 * PS_BATTERY_ROWS + 9);
    assert(PSBatteryAt(&h, 0)->percent == 35 && PSBatteryAt(&h, 0)->event == PS_BATTERY_START);
    for (unsigned i = 1; i + 1 < h.count; ++i)
        assert(PSBatteryAt(&h, i)->elapsed == s.elapsed - 60 * (h.count - 2 - i));
    assert(PSBatteryAt(&h, h.count - 1)->event == PS_BATTERY_STOP && !PSBatteryAt(&h, h.count));
    s = (PSBatterySample){.event=PS_BATTERY_START, .percent=-1};
    assert(PSBatteryRecord(&h, s) && h.count == 1 && !h.omitted);
    assert(PSBatteryAt(&h, 0)->percent == -1 && !PSBatteryAt(&h, 1));
}

static void test_frame_pacing(void) {
    const unsigned rates[] = {30, 40, 45, 60};
    assert(PS_FPS_COUNT == sizeof rates / sizeof rates[0]);
    assert(PSFrameRateAt(PSFrameRateIndex(0)) == 60);
    assert(PSFrameRateAt(PSFrameRateIndex(120)) == 60 && PSFrameRateAt(~0u) == 60);
    PSFramePacer pacer = {0};
    PSFrameTiming timing = {0};
    uint64_t now = 1000000000;
    double shown = 1;
    for (unsigned i = 0; i < PS_FPS_COUNT; ++i) {
        unsigned fps = rates[i];
        assert(PSFrameRateAt(i) == fps && PSFrameRateIndex(fps) == i);
        assert(!PSFrameDeadline(&pacer, fps, now, 1.0 / 24000000));
        uint64_t start = now;
        // Alternating render costs and late wakes must not accumulate drift.
        for (unsigned j = 0; j < fps * 60; ++j) {
            uint64_t deadline = PSFrameDeadline(&pacer, fps, now + (j % 2 ? 300000 : 100000),
                                                1.0 / 24000000);
            assert(deadline > now && deadline - now <= pacer.interval);
            now = deadline + 1200;
        }
        assert(llabs((long long)(now - start) - 60LL * 24000000) < 3000);
        now += 24000000;
        assert(!PSFrameDeadline(&pacer, fps, now, 1.0 / 24000000));
        assert(PSFrameDeadline(&pacer, fps, now + 100, 1.0 / 24000000) == now + pacer.interval);
        shown += 1.0 / fps;
        PSTimingSubmit(&timing, shown, (PSFrameCost){.fps=fps, .scene=1});
        PSTimingDisplay(&timing, shown, 1, fps);
        assert(!timing.displayed.count && !timing.worldDisplay.count);
        for (unsigned j = 0; j < fps; ++j) {
            shown += 1.0 / fps;
            PSTimingSubmit(&timing, shown, (PSFrameCost){.fps=fps, .scene=1});
            PSTimingDisplay(&timing, shown, 1, fps);
        }
        assert(timing.capFrames[i] == fps + 1 && timing.worldDisplay.count == fps);
        assert(!timing.bursts && !PSTimingSummarize(&timing.worldDisplay).longIntervals);
    }
    PSFrameTiming slow = {0};
    PSTimingSubmit(&slow, 1, (PSFrameCost){.fps=30});
    PSTimingSubmit(&slow, 1.035, (PSFrameCost){.fps=30});
    assert(!slow.bursts);
    PSTimingSubmit(&slow, 1.105, (PSFrameCost){.fps=30});
    assert(slow.bursts == 1);
}

static void test_frame_timing(void) {
    PSTimingSeries t = {0};
    assert(!PSTimingSummarize(&t).mean);
    PSTimingTick(&t, 10.0);
    PSTimingTick(&t, 9.0);
    PSTimingTick(&t, 10.0);
    PSTimingTick(&t, 10.050);
    assert(t.count == 1 && PSTimingSummarize(&t).longIntervals == 1);
    for (unsigned i = 0; i < PS_TIMING_WINDOW; i++)
        PSTimingAdd(&t, i < 12 ? 0.033 : 0.016);
    PSTimingSummary s = PSTimingSummarize(&t);
    assert(t.count == 240 && s.longIntervals == 12 && s.p95 == 16 && s.max == 33);
    assert(s.mean > 16.84 && s.mean < 16.86);

    PSFrameTiming frames = {0};
    PSTimingSubmit(&frames, 1, (PSFrameCost){.draws = 1});
    PSTimingThermal(&frames, 0);
    PSTimingSubmit(&frames, 1.5, (PSFrameCost){.draws = 800});
    PSTimingSubmit(&frames, 1.5, (PSFrameCost){.draws = 5});
    assert(frames.submitted.count == 1 && PSTimingWorst(&frames).draws == 800);
    frames.submitted.previous = 0;
    PSTimingSubmit(&frames, 30, (PSFrameCost){.draws = 999});
    PSTimingThermal(&frames, 2);
    assert(frames.activeSeconds == 0.5 && frames.firstSerious == 0.5);
    assert(frames.submitted.count == 1 && PSTimingWorst(&frames).draws == 800);
    for (unsigned i = 1; i <= PS_TIMING_WINDOW; ++i)
        PSTimingSubmit(&frames, 30 + i * 0.016 + (i >= 20 ? 0.1 : 0), (PSFrameCost){.draws = i});
    assert(PSTimingWorst(&frames).draws == 20);
    assert(frames.bursts == 2 && frames.hitches[1].peak.draws == 800);
    PSTimingThermal(&frames, 3);
    PSTimingThermal(&frames, 4);
    assert(frames.thermalSamples[0] == 1 && !frames.thermalSamples[1]);
    assert(frames.thermalSamples[2] == 1 && frames.thermalSamples[3] == 1 && frames.firstSerious == 0.5);
    PSFrameTiming hotStart = {0};
    PSTimingThermal(&hotStart, 3);
    hotStart.activeSeconds = 10;
    PSTimingThermal(&hotStart, 2);
    assert(hotStart.firstSerious == 0);

    // Let a streaming burst straddle the ring wrap. Its longest frame has
    // no reads itself, but follows archive traffic and texture creation.
    PSFrameTiming travel = {0};
    double now = 1;
    PSTimingSubmit(&travel, now, (PSFrameCost){0});
    for (unsigned i = 1; i <= 240; ++i)
        PSTimingSubmit(&travel, now += 0.016, (PSFrameCost){
            .archiveBytes = i == 120 ? 999 : i == 240 ? 65536 : 0, .textures = i == 239 ? 3u : 0u});
    PSTimingSubmit(&travel, now += 0.04, (PSFrameCost){.scene = 1, .archiveBytes = 32});
    PSTimingSubmit(&travel, now += 0.08, (PSFrameCost){.scene = 1, .draws = 123, .newBuffers = 7});
    PSTimingSubmit(&travel, now += 0.05, (PSFrameCost){.scene = 1, .draws = 345});
    assert(travel.bursts == 1 && travel.hitches[0].slowFrames == 3);
    assert(travel.scenePeak.frame == 243 && travel.scenePeak.peak.draws == 123);
    assert(travel.scenePeak.priorBytes == 65568 && travel.scenePeak.priorTextures == 3);
    assert(!travel.scenePeak.peak.archiveBytes && travel.hitches[0].peak.newBuffers == 7);
    for (unsigned i = 0; i < 5; ++i) {
        for (unsigned j = 0; j < 70; ++j) PSTimingSubmit(&travel, now += 0.016, (PSFrameCost){0});
        PSTimingSubmit(&travel, now += 0.10, (PSFrameCost){.scene = 1, .draws = 500 + i});
    }
    assert(travel.bursts == 6 && travel.hitches[0].peak.draws == 504);
    assert(travel.hitches[3].peak.draws == 501 && travel.scenePeak.frame == 243);
    PSTimingSubmit(&travel, now += 0.016, (PSFrameCost){.archiveBytes = 1024});
    travel.submitted.previous = 0;
    PSTimingSubmit(&travel, now += 120, (PSFrameCost){.archiveBytes = 4096});
    PSTimingSubmit(&travel, now += 0.12, (PSFrameCost){.scene = 1});
    assert(travel.bursts == 7 && !travel.hitches[0].priorBytes && travel.scenePeak.frame == 243);
}

static PSMetalStoredColor *find_test_color(void *ctx, PSHandleId id) {
    PSMetalStoredColor *colors = ctx;
    assert(id < 130);
    return id == 129 ? NULL : &colors[id];
}

static void test_color_lifetime(void) {
    PSMetalColorTrace trace = {0};
    PSMetalStoredColor colors[130] = {0};
    PSD3D11Tex2DDesc desc = {.Width=1312, .Height=604, .MipLevels=1, .ArraySize=1,
                             .Format=PS_FMT_R8G8B8A8_UNORM};
    const unsigned area = desc.Width * desc.Height;
    // Two stored attachments have different first uses. A later clear must
    // not hide the shader read, even when both refer to the same texture.
    PSMetalTrackColor(&trace, &colors[1], 1, &desc, area, 0);
    PSMetalTrackColor(&trace, &colors[65], 65, &desc, area, 0);
    PSMetalObserveColor(&trace, &colors[1], PS_USE_SHADER);
    PSMetalObserveColor(&trace, &colors[1], PS_USE_CLEAR);
    PSMetalSubmitColors(&trace, PS_ORIGIN_WORLD, find_test_color, colors);
    PSMetalFirstUses *world = &trace.totals[PS_ORIGIN_WORLD];
    assert(world->pixels[PS_USE_SHADER] == area && !world->pixels[PS_USE_CLEAR]);
    assert(PSMetalUnresolvedColors(world, 2 * area) == area);
    assert(!trace.words && !trace.fresh[0] && !trace.fresh[1]);
    // First load after Present is attributed to the producing gameplay frame.
    PSMetalObserveColor(&trace, &colors[65], PS_USE_LOAD);
    PSMetalTrackColor(&trace, &colors[65], 65, &desc, area, 1);
    PSMetalObserveColor(&trace, &colors[65], PS_USE_CLEAR);
    PSMetalSubmitColors(&trace, PS_ORIGIN_OTHER, find_test_color, colors);
    assert(world->pixels[PS_USE_LOAD] == area && world->laterFrame == area);
    assert(!PSMetalUnresolvedColors(world, 2 * area));
    assert(trace.totals[PS_ORIGIN_OTHER].pixels[PS_USE_CLEAR] == area);
    assert(!trace.totals[PS_ORIGIN_OTHER].noLoadCandidates && !world->noLoadCandidates);
    // Release and reuse before Present, with and without a replacement.
    PSMetalTrackColor(&trace, &colors[63], 63, &desc, area, 0);
    PSMetalObserveColor(&trace, &colors[63], PS_USE_RELEASE);
    PSMetalTrackColor(&trace, &colors[63], 63, &desc, area, 0);
    PSMetalTrackColor(&trace, &colors[129], 129, &desc, area, 1);
    PSMetalObserveColor(&trace, &colors[129], PS_USE_RELEASE);
    PSMetalSubmitColors(&trace, PS_ORIGIN_WORLD, find_test_color, colors);
    PSMetalObserveColor(&trace, &colors[63], PS_USE_READ);
    assert(world->pixels[PS_USE_RELEASE] == 2 * area && world->pixels[PS_USE_READ] == area);
    assert(world->noLoadCandidates == area && world->largest.format == desc.Format);
    assert(world->largest.width == 1312 && world->largest.height == 604);
    PSMetalTrackColor(&trace, &colors[1], 1, &desc, area, 0);
    PSMetalSubmitColors(&trace, PS_ORIGIN_WORLD, find_test_color, colors);
    PSMetalObserveColor(&trace, &colors[1], PS_USE_REPLACE);
    assert(world->noLoadCandidates == 2 * area && world->pixels[PS_USE_REPLACE] == area);
    // Excluded start/resume frames must not leak into the next window.
    PSMetalTrackColor(&trace, &colors[1], 1, &desc, area, 0);
    PSMetalSubmitColors(&trace, PS_ORIGIN_CURRENT, find_test_color, colors);
    PSMetalObserveColor(&trace, &colors[1], PS_USE_CLEAR);
    assert(!colors[1].pixels && !world->pixels[PS_USE_CLEAR]);
    // Mips, array views and renderer-owned motion targets cannot establish
    // a full guest texture overwrite.
    desc.MipLevels = 2;
    PSMetalTrackColor(&trace, &colors[1], 1, &desc, area, 0);
    desc.MipLevels = 1;
    desc.ArraySize = 2;
    PSMetalTrackColor(&trace, &colors[1], 1, &desc, area, 0);
    PSMetalTrackColor(&trace, NULL, 0, NULL, area, 0);
    PSMetalSubmitColors(&trace, PS_ORIGIN_WORLD, find_test_color, colors);
    assert(world->pixels[PS_USE_UNTRACKED] == 3 * area && !colors[1].pixels);
    assert(PSMetalRegionUse(0,0,0, 1312,604,1, 1312,604,1) == PS_USE_REPLACE);
    assert(PSMetalRegionUse(0,0,0, 1311,603,1, 1312,604,1) == PS_USE_PARTIAL);
    assert(PSMetalRegionUse(1,0,0, 1311,604,1, 1312,604,1) == PS_USE_PARTIAL);
}

static void test_gameplay_timing(void) {
    PSFrameTiming t = {0};
    PSFrameCost game = {.scene=1, .draws=800, .d3d=0.005, .cpuCs=0.001,
        .hasThreadTime=1, .cpuThread=0.007, .waits=0.002, .drawable=0.003,
        .passes={.color=45, .depthOnly=9, .native=3, .clearOnly=4, .restores=1,
                 .drawRestores=1, .mergedRestores=2, .toneClears=1},
        .changed=4, .unchanged=10, .writeMaps=1, .unchangedBytes=4096, .stagedBytes=1024};
    PSFrameCost menu = {.draws=8, .unchangedBytes=16, .stagedBytes=128,
        .passes={.color=1, .native=2, .backgrounds=1, .replacedDepthClears=1}};
    // A guest encoder with two attachments and one clear. Discard only
    // the first at the end. Neither no-color encoders nor kept draws count.
    PSMetalGuestColors colors = {0};
    PSMetalColorStats frame = {0};
    PSMetalRecordGuestEnd(&frame, PS_PASS_CLEAR, &colors, 0);
    PSMetalGuestAttachment(&colors, 0, 1312, 604, 1);
    PSMetalGuestAttachment(&colors, 2, 656, 302, 0);
    PSMetalRecordGuestEnd(&frame, PS_PASS_KEEP, &colors, 0);
    PSMetalRecordGuestEnd(&frame, PS_PASS_CLEAR, &colors, 1u);
    assert(frame.ends[PS_PASS_CLEAR].passes == 1);
    assert(frame.ends[PS_PASS_CLEAR].loaded == 1312 * 604);
    assert(frame.ends[PS_PASS_CLEAR].stored == 656 * 302);
    PSMetalRecordGuestEnd(&frame, PS_PASS_COLOR_INPUT, &colors, 0);
    assert(frame.ends[PS_PASS_COLOR_INPUT].stored == 1312 * 604 + 656 * 302);
    assert(!PSTimingSubmit(&t, 1, game)); // no preceding interval
    PSFrameTotals *bucket = PSTimingSubmit(&t, 1.016, game);
    assert(bucket == &t.world);
    PSMetalAccumulateColors(&bucket->colors, &frame);
    assert(!PSTimingSubmit(&t, 1.016, game)); // duplicate
    PSTimingDisplay(&t, 1, 1, 60);
    PSTimingDisplay(&t, 1.016, 1, 60);
    PSTimingGpuBatch(&t, 0.003, 1);
    PSTimingGpuBatch(&t, 0.005, 1);

    // Let the menu evict every gameplay sample from the general windows.
    for (unsigned i = 0; i <= PS_TIMING_WINDOW; ++i) {
        double now = 2 + i * 0.010;
        assert(PSTimingSubmit(&t, now, menu) == &t.other);
        PSTimingDisplay(&t, now, 0, 60);
        PSTimingGpuBatch(&t, 0.001, 0);
    }
    assert(t.other.frames == PS_TIMING_WINDOW + 1 && t.other.draws == 8 * t.other.frames);
    assert(PSRenderPassTotal(t.other.passes) == 3 * t.other.frames);
    assert(t.other.passes.backgrounds == t.other.frames && !t.other.passes.toneClears);
    assert(t.other.passes.replacedDepthClears == t.other.frames);
    assert(!t.other.passes.drawRestores && !t.other.passes.mergedRestores);
    assert(t.other.stagedBytes == 128 * t.other.frames && t.other.unchangedBytes == 16 * t.other.frames);
    assert(PSTimingSummarize(&t.displayed).mean == 10 && PSTimingSummarize(&t.gpuBatch).mean == 1);
    assert(t.worldDisplay.count == 1 && PSTimingSummarize(&t.worldDisplay).mean == 16);
    assert(t.worldGpuBatch.count == 2 && PSTimingSummarize(&t.worldGpuBatch).mean == 4);

    // Neither a menu transition nor a background pause is a gameplay interval.
    PSTimingDisplay(&t, 5, 1, 60);
    t.displayed.previous = t.submitted.previous = 0;
    PSTimingDisplay(&t, 100, 1, 60);
    PSTimingDisplay(&t, 99, 0, 60); // stale callback
    PSTimingDisplay(&t, 100.020, 1, 60);
    assert(t.worldDisplay.count == 2 && PSTimingSummarize(&t.worldDisplay).mean == 18);
    assert(!PSTimingSubmit(&t, 100, game));
    game.hasThreadTime = 0;
    bucket = PSTimingSubmit(&t, 100.020, game);
    assert(bucket == &t.world);
    PSMetalAccumulateColors(&bucket->colors, &frame);
    assert(!t.other.colors.ends[PS_PASS_CLEAR].passes);
    assert(t.world.colors.ends[PS_PASS_CLEAR].passes == 2);
    assert(t.world.colors.ends[PS_PASS_CLEAR].stored == 2 * 656 * 302);
    assert(t.world.colors.ends[PS_PASS_COLOR_INPUT].loaded == 2 * 1312 * 604);
    assert(t.world.frames == 2 && t.world.draws == 1600 && t.world.d3d == 0.010);
    assert(PSRenderPassTotal(t.world.passes) == 124 && t.world.passes.clearOnly == 8);
    assert(t.world.passes.drawRestores == 2 && t.world.passes.mergedRestores == 4);
    assert(t.world.passes.toneClears == 2 && !t.world.passes.backgrounds);
    assert(!t.world.passes.replacedDepthClears);
    assert(t.world.threadSamples == 1 && t.world.cpuThread == 0.007 && t.world.cpuCs == 0.002);
    assert(t.world.waits == 0.004 && t.world.drawable == 0.006);
    assert(t.world.changed == 8 && t.world.unchanged == 20 && t.world.writeMaps == 2);
    assert(t.world.unchangedBytes == 8192 && t.world.stagedBytes == 2048);
}

static void test_cursor(void) {
    CPU c = {0};
    PSRecompThreadState state = {0};
    int32_t point[2] = {0};
    c.thread = &state;
    c.rcx = PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(c.rax && point[0] == 640 && point[1] == 360);
    point[0] = -9; point[1] = 900;
    c.rcx = MAIN_HWND; c.rdx = PTR(point);
    I_user32_dll_ClientToScreen(&c);
    assert(c.rax && point[0] == -9 && point[1] == 900);
    I_user32_dll_ScreenToClient(&c);
    assert(c.rax && point[0] == -9 && point[1] == 900);
    c.rcx = (uint32_t)point[0]; c.rdx = point[1];
    I_user32_dll_SetCursorPos(&c);
    assert(c.rax);
    c.rcx = PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(c.rax && point[0] == 0 && point[1] == 719);
    c.rcx = 101; c.rdx = 67;
    I_user32_dll_SetCursorPos(&c);
    c.rcx = PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(c.rax && point[0] == 101 && point[1] == 67);
    c.rcx = 0; c.rdx = PTR(point);
    I_user32_dll_ClientToScreen(&c);
    assert(!c.rax && state.last_error == 1400);
    c.rcx = MAIN_HWND; c.rdx = 0;
    I_user32_dll_ClientToScreen(&c);
    assert(!c.rax && state.last_error == 87);
    c.rcx = 640; c.rdx = 360;
    I_user32_dll_SetCursorPos(&c);
}

static void reject_window_resize(CPU *callback) {
    assert(callback->rcx == MAIN_HWND && callback->rdx == 5 && callback->r8 == 0);
    assert(callback->r9 == (1495u | (687u << 16)));
    uint32_t rect[4];
    callback->rdx = PTR(rect);
    I_user32_dll_GetClientRect(callback);
    assert(rect[2] == 1495 && rect[3] == 687);
    // The old frame remains valid until Scholar recreates the swapchain.
    assert(g_d3d_rt_ptr->display_width == 2622 && g_d3d_rt_ptr->display_height == 1206);
}

static void test_render_size(void) {
    PSRenderSize fit = PSNativeRenderSize(1206, 2622, 1, PS_FIT);
    PSRenderSize wide = PSNativeRenderSize(2622, 1206, 1, PS_WIDE);
    PSRenderSize half = PSChooseRenderSize(wide, PS_HALF, 0);
    PSRenderSize fill = PSNativeRenderSize(1206, 2622, 1, PS_FILL);
    PSRenderSize portraitNative = PSNativeRenderSize(2622, 1206, 0, PS_WIDE);
    PSRenderSize portrait = PSChooseRenderSize(portraitNative, PS_HALF, 0);
    assert(fit.width == 2144 && fit.height == 1206);
    assert(wide.width == 2622 && wide.height == 1206);
    assert(half.width == 1311 && half.height == 603);
    // Wide at 50% must retain odd physical pixel sizes after a view resize.
    assert(!PSMetalDrawableMatches(half.width, half.height, 2850, 1311));
    assert(!PSMetalDrawableMatches(half.width, half.height, 1312, 603));
    assert(!PSMetalDrawableMatches(half.width, half.height, 1311, 604));
    assert(PSMetalDrawableMatches(half.width, half.height, 1311, 603));
    assert(fill.width == 2622 && fill.height == 1475);
    assert(portrait.mode == PS_FIT && portrait.width == 800 && portrait.height == 450);
    assert(PSChooseRenderSize(fit, PS_TWO_THIRDS, 0).height == 804);
    assert(PSChooseRenderSize(wide, PS_THREE_QUARTERS, 0).width == 1967);
    assert(PSNativeRenderSize(0, 0, 1, PS_WIDE).height == 720);
    assert(PSChooseRenderSize(fit, 99, 0).width == 1280);
    assert(PSNativeRenderSize(2048, 1536, 1, PS_WIDE).mode == PS_FIT);
    assert(PSMinimumRenderPercent(wide) == 38 && PSMinimumRenderPercent(portraitNative) == 67);
    assert(PSRenderPercent(wide, 2) == 38 && PSRenderPercent(wide, 105) == 100);
    assert(PSSameRenderSize(PSChooseRenderSize(wide, PS_CUSTOM, 100), wide));
    assert(PSSameRenderSize(PSChooseRenderSize(wide, PS_CUSTOM, 50), half));
    PSRenderSize custom = PSChooseRenderSize(wide, PS_CUSTOM, 57);
    assert(custom.width == 1495 && custom.height == 687 && custom.mode == PS_WIDE);
    for (unsigned percent = 1; percent <= 100; ++percent) {
        PSRenderSize ps = PSChooseRenderSize(portraitNative, PS_CUSTOM, percent);
        assert(ps.width >= 800 && ps.height >= 450 && ps.mode == PS_FIT);
        assert(!PSUIWide(ps.width, ps.height));
        ps = PSChooseRenderSize(fit, PS_CUSTOM, percent);
        assert(!PSUIWide(ps.width, ps.height));
        ps = PSChooseRenderSize(wide, PS_CUSTOM, percent);
        assert(PSUIWide(ps.width, ps.height));
    }

    CPU c = {0};
    uint32_t rect[4] = {0}, point[2] = {0};
    uint8_t windowed = 0;
    g_d3d_rt_ptr->display_width = wide.width;
    g_d3d_rt_ptr->display_height = wide.height;
    ps_recomp_init_window();
    c.rcx = PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(point[0] == 1311 && point[1] == 603);
    c.rcx = MAIN_HWND; c.rdx = PTR(rect);
    I_user32_dll_GetClientRect(&c);
    assert(rect[2] == 2622 && rect[3] == 1206);
    c.rcx = 0; I_user32_dll_GetSystemMetrics(&c); assert(c.rax == 2622);
    c.rcx = 1; I_user32_dll_GetSystemMetrics(&c); assert(c.rax == 1206);
    c.rdx = PTR(point); c.r8 = PTR(point + 1); c.r9 = PTR(&windowed);
    scholar_window_size(&c);
    assert(c.rax && windowed && point[0] == 2622 && point[1] == 1206);
    // Only the window thread may deliver WM_SIZE. A rejected change must
    // restore the previous client area and leave the queue usable.
    uint64_t stack[64] = {0};
    PSRecompThreadState state = {.tid = 5};
    c.thread = &state;
    c.rsp = PTR(stack + 64);
    g_window_tid = 6;
    g_window_proc = PSRecompHostFn(reject_window_resize, "test WM_SIZE");
    g_d3d_rt_ptr->fixed_display = 1;
    assert(!PSD3D11RequestDisplaySize(g_d3d_rt_ptr, 799, 450));
    assert(PSD3D11RequestDisplaySize(g_d3d_rt_ptr, custom.width, custom.height));
    assert(!PSD3D11RequestDisplaySize(g_d3d_rt_ptr, 1280, 720));
    I_user32_dll_PeekMessageW(&c);
    assert(g_d3d_rt_ptr->display_request);
    state.tid = 6;
    I_user32_dll_PeekMessageW(&c);
    assert(!g_d3d_rt_ptr->display_request && c.rsp == PTR(stack + 64));
    c.rdx = PTR(rect);
    I_user32_dll_GetClientRect(&c);
    assert(rect[2] == 2622 && rect[3] == 1206);
    g_d3d_rt_ptr->fixed_display = 0;
    g_d3d_rt_ptr->display_width = 1280;
    g_d3d_rt_ptr->display_height = 720;
    ps_recomp_init_window();
}

static unsigned kb_show_calls, kb_cb_calls;
static int kb_last_pw;
static uint32_t kb_last_max;
static char kb_last_desc[64], kb_last_init[64];
static uint8_t kb_last_submitted;
static uint32_t kb_last_len;
static uint64_t kb_expected_cb;

static void test_kb_handler(const char *desc, const char *existing, uint32_t max_chars, int is_password) {
    ++kb_show_calls;
    kb_last_max = max_chars;
    kb_last_pw = is_password;
    snprintf(kb_last_desc, sizeof kb_last_desc, "%s", desc ? desc : "");
    snprintf(kb_last_init, sizeof kb_last_init, "%s", existing ? existing : "");
}

static void check_kb_dismissed(CPU *cb) {
    assert(cb->rcx == kb_expected_cb);
    uint8_t *payload = (uint8_t *)(uintptr_t)cb->rdx;
    assert(payload != NULL);
    kb_last_submitted = payload[0];
    kb_last_len = rd32(PTR(payload + 4));
    ++kb_cb_calls;
}

static void test_steam_keyboard(void) {
    uint64_t stack[128] = {0};
    CPU c = {0};
    c.rsp = PTR(stack + 128);
    I_steam_api64_dll_SteamUtils(&c);
    uint64_t utils = c.rax;
    assert(utils != 0);
    uint64_t vtbl = rd64(utils);

    // Without a native keyboard handler, IsSteamInBigPictureMode (slot 17) reports 0.
    uint64_t a1[1] = {utils};
    assert(!PSRecompGuestCall(&c, rd64(vtbl + 17 * 8), 1, a1));

    // Register native handler -> slot 17 reports 1.
    PSRecompSetKeyboardHandler(test_kb_handler);
    CPU q = c;
    q.rcx = utils;
    call_ind_slow(&q, rd64(vtbl + 17 * 8));
    assert(q.rax == 1);

    // Register synthetic Steam CCallback for ID 714 (GamepadTextInputDismissed_t).
    uint64_t cb_vtbl[2] = {PSRecompHostFn(check_kb_dismissed, "kb_cb"), 0};
    uint8_t cb_obj[32] = {0};
    wr64(PTR(cb_obj), PTR(cb_vtbl));
    kb_expected_cb = PTR(cb_obj);
    c.rcx = PTR(cb_obj); c.rdx = 714;
    I_steam_api64_dll_SteamAPI_RegisterCallback(&c);
    assert((cb_obj[8] & 1) && rd32(PTR(cb_obj + 12)) == 714);

    // ShowGamepadTextInput (slot 20): 6 args (this, mode, line_mode, desc, max_chars, existing)
    uint64_t show_args[6] = {utils, 1, 0, PTR("Character Name"), 14, PTR("Cursed")};
    assert(PSRecompGuestCall(&c, rd64(vtbl + 20 * 8), 6, show_args) == 1);
    assert(kb_show_calls == 1 && kb_last_pw == 1 && kb_last_max == 14);
    assert(!strcmp(kb_last_desc, "Character Name") && !strcmp(kb_last_init, "Cursed"));

    // Confirm with "Bearer" -> SteamAPI_RunCallbacks dispatches callback 714.
    PSRecompSubmitKeyboard(1, "Bearer");
    I_steam_api64_dll_SteamAPI_RunCallbacks(&c);
    assert(kb_cb_calls == 1 && kb_last_submitted == 1 && kb_last_len == 6);

    // GetEnteredGamepadTextLength (slot 21) returns strlen (DS2 adds +1 itself).
    q = c; q.rcx = utils;
    call_ind_slow(&q, rd64(vtbl + 21 * 8));
    assert(q.rax == 6);

    // GetEnteredGamepadTextInput (slot 22) writes NUL-terminated text into strlen+1 buffer.
    char out[16];
    memset(out, 0x55, sizeof out);
    q = c; q.rcx = utils; q.rdx = PTR(out); q.r8 = 7;
    call_ind_slow(&q, rd64(vtbl + 22 * 8));
    assert(q.rax == 1 && !strcmp(out, "Bearer"));

    // Cancel flow delivers m_bSubmitted == 0.
    PSRecompSubmitKeyboard(0, "");
    I_steam_api64_dll_SteamAPI_RunCallbacks(&c);
    assert(kb_cb_calls == 2 && kb_last_submitted == 0 && kb_last_len == 0);

    // Unregister clears registered bit and stops further callbacks.
    c.rcx = PTR(cb_obj);
    I_steam_api64_dll_SteamAPI_UnregisterCallback(&c);
    assert((cb_obj[8] & 1) == 0);
    PSRecompSubmitKeyboard(1, "Ignored");
    I_steam_api64_dll_SteamAPI_RunCallbacks(&c);
    assert(kb_cb_calls == 2);

    PSRecompSetKeyboardHandler(NULL);
    q = c; q.rcx = utils;
    call_ind_slow(&q, rd64(vtbl + 17 * 8));
    assert(q.rax == 0);
}

static uint32_t poll_pad(uint16_t buttons, uint8_t lt, uint8_t rt, int16_t lx) {
    CPU c = {0};
    uint8_t state[16] = {0}, repeat[16] = {0};
    I_user32_dll_PeekMessageW(&c); // Scholar begins its next game loop
    c.rcx = 0; c.rdx = PTR(state);
    I_xinput1_3_dll__2(&c);
    assert(!c.rax && rd16(PTR(state + 4)) == buttons);
    assert(state[6] == lt && state[7] == rt && (int16_t)rd16(PTR(state + 8)) == lx);
    // Device discovery and gameplay can both query player zero this frame.
    c.rdx = PTR(repeat);
    I_xinput1_3_dll__2(&c);
    assert(!c.rax && !memcmp(state, repeat, sizeof state));
    return rd32(PTR(state));
}

void test_recomp_misc_init_pad(void) {
    poll_pad(0x0200, 0, 0, 0);
}

static void test_gamepad_sampling(void) {
    enum { RB = 0x0200, LB = 0x0100, B = 0x2000 };
    PSRecompGamepadState pad = { .connected = 1 };
    PSRecompSetGamepad(&pad);
    uint32_t idle = poll_pad(0, 0, 0, 0);
    assert(poll_pad(0, 0, 0, 0) == idle);

    // A genuine chord stays together. The release gets its own packet.
    pad.buttons = B; pad.right_trigger = 255;
    PSRecompSetGamepad(&pad);
    pad.buttons = 0; pad.right_trigger = 0;
    PSRecompSetGamepad(&pad);
    uint32_t tapped = poll_pad(B, 0, 255, 0);
    assert(tapped != idle && poll_pad(0, 0, 0, 0) != tapped);

    // Two R1 taps finish between polls. Neither the second press nor the
    // intervening release can disappear. Analog movement stays live.
    for (unsigned i = 0; i < 2; ++i) {
        pad.buttons = RB; PSRecompSetGamepad(&pad);
        pad.buttons = 0; PSRecompSetGamepad(&pad);
    }
    uint32_t first = poll_pad(RB, 0, 0, 0);
    uint32_t gap = poll_pad(0, 0, 0, 0);
    uint32_t second = poll_pad(RB, 0, 0, 0);
    assert(first != gap && gap != second);
    pad.thumb_lx = 16000; PSRecompSetGamepad(&pad);
    assert(poll_pad(0, 0, 0, 16000) != second);
    pad.thumb_lx = 0;

    // R1 then L2 before one game frame must not become a single chord.
    pad.buttons = RB; PSRecompSetGamepad(&pad);
    pad.buttons = 0; PSRecompSetGamepad(&pad);
    for (unsigned i = 1; i <= 255; ++i) {
        pad.left_trigger = (uint8_t)i; PSRecompSetGamepad(&pad);
    }
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    poll_pad(RB, 0, 0, 0);
    poll_pad(0, 255, 0, 0);
    poll_pad(0, 0, 0, 0);

    // Both actions can start and finish before a poll with a brief overlap.
    pad.buttons = RB; PSRecompSetGamepad(&pad);
    pad.left_trigger = 255; PSRecompSetGamepad(&pad);
    pad.buttons = 0; PSRecompSetGamepad(&pad);
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    poll_pad(RB, 0, 0, 0);
    poll_pad(0, 255, 0, 0);
    poll_pad(0, 0, 0, 0);

    // A slight overlap followed by an R1 release leaves just L2. A held
    // shoulder must not generate extra edges when a stick or trigger moves.
    pad.buttons = RB; PSRecompSetGamepad(&pad);
    uint32_t held = poll_pad(RB, 0, 0, 0);
    assert(poll_pad(RB, 0, 0, 0) == held);
    pad.left_trigger = 190; PSRecompSetGamepad(&pad);
    pad.buttons = 0; PSRecompSetGamepad(&pad);
    poll_pad(0, 190, 0, 0);
    pad.left_trigger = 128; PSRecompSetGamepad(&pad);
    pad.thumb_lx = -2000; PSRecompSetGamepad(&pad);
    poll_pad(0, 128, 0, -2000);
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    pad.left_trigger = 225; PSRecompSetGamepad(&pad);
    poll_pad(0, 0, 0, -2000);
    poll_pad(0, 225, 0, -2000);
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    poll_pad(0, 0, 0, -2000);

    // Hold guard through a rapid R1 release/repress, with no manufactured L2.
    pad.buttons = LB | RB; PSRecompSetGamepad(&pad);
    poll_pad(LB | RB, 0, 0, -2000);
    pad.buttons = LB; PSRecompSetGamepad(&pad);
    pad.buttons = LB | RB; PSRecompSetGamepad(&pad);
    poll_pad(LB, 0, 0, -2000);
    poll_pad(LB | RB, 0, 0, -2000);

    // A disconnect cancels pending input immediately, even in the same frame.
    CPU c = {0};
    uint8_t state[16] = {0};
    pad.left_trigger = 255; PSRecompSetGamepad(&pad);
    PSRecompSetGamepad(NULL);
    c.rdx = PTR(state);
    I_xinput1_3_dll__2(&c);
    assert(c.rax == 1167);
    pad = (PSRecompGamepadState){.connected = 1};
    PSRecompSetGamepad(&pad);
    poll_pad(0, 0, 0, 0);

    // If more changes arrive than fit during a stall, synchronize to the
    // fresh input rather than replaying a burst of old attacks.
    for (unsigned i = 0; i < PAD_TRANSITIONS; ++i) {
        pad.buttons ^= RB;
        PSRecompSetGamepad(&pad);
    }
    pad.buttons = LB;
    PSRecompSetGamepad(&pad);
    poll_pad(LB, 0, 0, 0);
    poll_pad(LB, 0, 0, 0);
    PSRecompSetGamepad(NULL);
}

static void test_blend_bc_and_xinput(void) {
    assert(PSMetalBlendFactor(7, 0) == 8 && PSMetalBlendFactor(8, 0) == 9);
    assert(PSMetalBlendFactor(9, 0) == 6 && PSMetalBlendFactor(10, 0) == 7);
    assert(PSMetalBlendFactor(14, 0) == 11 && PSMetalBlendFactor(14, 1) == 13);

    unsigned char src[32] = {0, 248, 0, 0}, pixels[4 * 5 + 1] = {0};
    pixels[20] = 37;
    src[17] = 248;
    assert(PSDecodeBC(1, src, 16, 1, 5, pixels) && pixels[0] == 255 && pixels[16] == 255 && pixels[20] == 37);
    assert(!PSDecodeBC(1, src, 7, 1, 1, pixels));
    src[0] = 0; src[1] = 0; src[4] = 3;
    assert(PSDecodeBC(1, src, 8, 1, 1, pixels) && !pixels[3]);
    src[0] = 4; src[9] = 248;
    assert(PSDecodeBC(2, src, 16, 1, 1, pixels) && pixels[3] == 68);
    src[0] = 255; src[1] = 0; src[2] = 2;
    assert(PSDecodeBC(3, src, 16, 1, 1, pixels) && pixels[3] == 218);

    // XInput gamepad state round-trip
    CPU c = {0};
    uint8_t xstate[16] = {0};
    c.rcx = 0; c.rdx = PTR(xstate);
    I_xinput1_3_dll__2(&c); assert(c.rax == 1167); // disconnected by default
    PSRecompGamepadState pad = {.connected = 1, .buttons = 0x1010, .left_trigger = 200, .right_trigger = 255, .thumb_lx = 12345, .thumb_ly = -23456};
    PSRecompSetGamepad(&pad);
    c.rcx = 0; c.rdx = PTR(xstate);
    I_xinput1_3_dll__2(&c);
    assert(c.rax == 0 && rd32(PTR(xstate)) >= 1 && rd16(PTR(xstate + 4)) == 0x1010 && xstate[6] == 200 && xstate[7] == 255);
    assert((int16_t)rd16(PTR(xstate + 8)) == 12345 && (int16_t)rd16(PTR(xstate + 10)) == -23456);
    c.rcx = 0; c.rdx = 0; I_xinput1_3_dll__3(&c); assert(c.rax == 0);
    c.rcx = 1; c.rdx = PTR(xstate); I_xinput1_3_dll__2(&c); assert(c.rax == 1167); // only player 0
    PSRecompSetGamepad(NULL);
    c.rcx = 0; c.rdx = PTR(xstate); I_xinput1_3_dll__2(&c); assert(c.rax == 1167);
}

static void test_stick_deadzone(void) {
    assert(PSRecompGetStickDeadzone() == PS_DEADZONE_CLASSIC);
    struct {
        uint64_t vtable;
        uint8_t pad_bytes[0x198 - 8];
        float axes[30];
    } guest_pad;
    memset(&guest_pad, 0, sizeof guest_pad);
    guest_pad.vtable = 0x141271aa8ull;
    struct { int32_t axis; float dz, scale, clamp; uint8_t rescale, _p[3]; } raw_rules[5] = {
        {3, 0.36f, 1.0f, 1.0f, 1, {0}},
        {4, 0.36f, 1.0f, 1.0f, 1, {0}},
        {6, 0.36f, 1.0f, 1.0f, 1, {0}},
        {7, 0.36f, -1.0f, 1.0f, 1, {0}}, // inverted RY
        {11, 0.10f, 1.0f, 1.0f, 1, {0}}, // LT (1D trigger)
    };
    uint64_t raw_tbl[2] = {0, PTR(raw_rules)};
    struct { int32_t axis, other; float other_t, axis_t, off, scale, clamp; } map_rules[5] = {
        {0, 1, 0.36f, 0.36f, -0.36f, 1.5625f, 1.0f}, // Move X/Y (classic DS2 axial bug)
        {1, 0, 0.36f, 0.36f, -0.36f, 1.5625f, 1.0f},
        {2, 3, 0.0f,  0.0f,   0.0f,  2.0f,    0.0f}, // Mouse X/Y (unclamped, 0 deadzone)
        {3, 2, 0.0f,  0.0f,   0.0f,  2.0f,    0.0f},
        {4, -1, 0.0f, 0.25f, -0.25f, 1.0f,    1.0f}, // Unpaired 1D axis
    };
    uint64_t map_tbl[2] = {0, PTR(map_rules)};
    float map_buf[8] = {0};

    // Stock mode falls through to vanilla Scholar loops untouched.
    PSRecompSetStickDeadzone(PS_DEADZONE_STOCK);
    assert(PSRecompFilterRawAxes(0, PTR(&guest_pad), PTR(raw_tbl), 5) == 0);
    assert(PSRecompFilterMappedAxes(0, PTR(map_buf), PTR(map_tbl), 5) == 0);

    // Non-gamepad device (e.g. mouse) falls through untouched in raw filter.
    PSRecompSetStickDeadzone(PS_DEADZONE_CLASSIC);
    guest_pad.vtable = 0x141271bb0ull;
    assert(PSRecompFilterRawAxes(0, PTR(&guest_pad), PTR(raw_tbl), 5) == 0);
    guest_pad.vtable = 0x141271aa8ull;

    // Verify all 3 radial presets across 72 angles (zero cardinal snapping, exact angle & magnitude).
    const unsigned presets[3] = {PS_DEADZONE_TIGHT, PS_DEADZONE_CLASSIC, PS_DEADZONE_MOD};
    const float expected_dz[3] = {0.12f, 0.20f, 0.36f};
    for (int p = 0; p < 3; ++p) {
        PSRecompSetStickDeadzone(presets[p]);
        float dz = expected_dz[p];
        map_buf[0] = (dz * 0.70f); map_buf[1] = (dz * 0.70f); // r = 0.99 * dz
        assert(PSRecompFilterMappedAxes(0, PTR(map_buf), PTR(map_tbl), 5) == 1);
        assert(map_buf[0] == 0.0f && map_buf[1] == 0.0f);

        for (int deg = 0; deg < 360; deg += 5) {
            double rad = deg * (3.14159265358979323846 / 180.0);
            float r_in = 0.65f;
            map_buf[0] = (float)(cos(rad) * r_in);
            map_buf[1] = (float)(sin(rad) * r_in);
            map_buf[2] = 12.5f; map_buf[3] = -7.25f; // unclamped mouse
            map_buf[4] = 0.50f; // 1D axis
            assert(PSRecompFilterMappedAxes(0, PTR(map_buf), PTR(map_tbl), 5) == 1);
            float r_out = (float)hypot(map_buf[0], map_buf[1]);
            float r_exp = (r_in - dz) / (1.0f - dz);
            assert(fabsf(r_out - r_exp) < 1e-4f);
            float dot = (map_buf[0] * (float)cos(rad) + map_buf[1] * (float)sin(rad)) / r_out;
            assert(dot > 0.99999f);
            assert(fabsf(map_buf[2] - 25.0f) < 1e-4f && fabsf(map_buf[3] - (-14.5f)) < 1e-4f);
            assert(fabsf(map_buf[4] - 0.25f) < 1e-4f);
        }
    }

    // Outer diagonal corner clamping preserves angle, inversion works, and Stage 1 + Stage 2
    // do not double-deadzone when both tables have deadzones configured.
    PSRecompSetStickDeadzone(PS_DEADZONE_CLASSIC);
    guest_pad.axes[3] = 0.60f; guest_pad.axes[4] = 0.0f;
    guest_pad.axes[6] = 0.95f; guest_pad.axes[7] = 0.80f;
    guest_pad.axes[11] = 0.55f;
    assert(PSRecompFilterRawAxes(0, PTR(&guest_pad), PTR(raw_tbl), 5) == 1);
    assert(fabsf(guest_pad.axes[3] - 0.50f) < 1e-4f && guest_pad.axes[4] == 0.0f);
    assert(fabsf((float)hypot(guest_pad.axes[6], guest_pad.axes[7]) - 1.0f) < 1e-4f);
    assert(guest_pad.axes[6] > 0.0f && guest_pad.axes[7] < 0.0f);
    assert(fabsf(guest_pad.axes[11] - 0.50f) < 1e-4f);
    map_buf[0] = guest_pad.axes[3]; map_buf[1] = guest_pad.axes[4];
    assert(PSRecompFilterMappedAxes(0, PTR(map_buf), PTR(map_tbl), 5) == 1);
    assert(fabsf(map_buf[0] - 0.50f) < 1e-4f && map_buf[1] == 0.0f);
}

void test_recomp_misc(void) {
    test_cursor();
    test_render_size();
    test_steam_keyboard();
    test_gamepad_sampling();
    test_constant_updates();
    test_battery_history();
    test_frame_pacing();
    test_frame_timing();
    test_color_lifetime();
    test_gameplay_timing();
    test_metal_cache();
    test_blend_bc_and_xinput();
    test_stick_deadzone();
}
