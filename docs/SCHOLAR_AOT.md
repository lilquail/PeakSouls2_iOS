# Running Scholar on an iPhone

See [Build on Windows](../README.md#build-on-windows) for the first build. Keep the PC installation intact. Generated C, object files and the ARM64 archive live under `build/recomp/`.

## Picking a display mode

Choose orientation, viewport and **MetalFX Temporal β** in **Options → Display** before launch. You can set render scale here or change it while playing. The startup report lists the requested dimensions, actual backbuffer and Metal drawable separately.

| Viewport | Native size on a 2622 × 1206 display | What you see |
| --- | --- | --- |
| 16:9 Fit | 2144 × 1206 | The entire frame with margins on the sides |
| Fill | 2622 × 1475 | A centered 16:9 image cropped at the top and bottom |
| Wide β | 2622 × 1206 | The game renders a wider view. The opening movie keeps its original aspect ratio. |

At **50%** each dimension is halved, so the renderer shades roughly a quarter as many pixels. On this display Wide β at 50% requests 1311 × 603. Try this first, then raise the scale if your phone sustains a comfortable frame rate.

## Changing scale while playing

Tap the **gear** in the top bar. The game keeps running while the menu is open. Touch and controller input to the game stay neutral until you close it.

Choose a preset or **Custom**. Drag the slider or tap **−** and **+** for one percentage point at a time. The preview shows the scene size and, when upscaling, the output size. The minimum keeps the scene at least 800 × 450. On the Wide display above, the range is 38–100% and 57% renders 1495 × 687.

Tap **Apply** to rebuild the scene targets and save the accepted scale for the next launch. The first frame at the new size starts fresh MetalFX history. **Cancel** or a tap outside the panel discards your changes.

## Comparing battery life at 60 FPS

Use the same route, brightness, render preset and starting thermal state for each run. Set **Display → FPS cap** to 60 before launch. Warm the shader cache first, let the phone cool, then play unplugged for 20 minutes. Record the battery percentage at both ends. Repeat the run to check whether a small change holds up.

The **FPS cap** line counts submitted frames at each setting. To compare caps, use a separate session for each. Changing the cap resets the display interval windows when the first frame at the new rate appears. Gameplay totals and thermal samples still cover the whole session.

After stopping, check **Resolution** and **Thermal samples** in the startup report. With temporal upscaling, the backbuffer should match the requested size and the drawable should match the native output size. The mismatch count covers all submitted frames, including after an app switch. Thermal state is sampled on the first frame and every 128 submissions. The first serious or critical sample is timed from the first submission and excludes background pauses.

Compare **Gameplay** across runs. It averages frames with a world camera over the session, including any overlay drawn over the world. **No world** covers menus, loading screens and other frames without that camera. Both work with MetalFX on or off. The first submission at launch or after a pause has no preceding interval and is excluded. Present thread CPU measures one thread. D3D measures elapsed dispatch time, which can overlap that CPU time.

**Gameplay constants per frame** separates changed updates, identical updates and writable maps. Unchanged KiB counts the input that matched. Staged KiB counts actual copies into Metal constant buffers. These figures describe CPU work and cannot measure physical memory bandwidth.

**Gameplay display** keeps up to 240 intervals between consecutive world frames. **Gameplay GPU** keeps up to 240 timed command batches submitted with a world camera. A frame can use several batches. Both windows survive a return to the title screen. The general **Frame timing** window includes menus. For a MetalFX comparison, keep render scale fixed, change only MetalFX between launches and finish each route in the same scene.

## Device results

The following measurements came from one development session on iOS 27.3, Test 129 (`50722039`). This was the gameplay baseline for the source preview. A rebuild from the preview can have a different identifier.

| Measurement | Observed value |
| --- | --- |
| Viewport | Wide β at 50%, 1311 × 603 |
| Session duration | About 5 minutes 23 seconds, including a background pause |
| Frames displayed | 18,683 |
| Last 240 display intervals | 56.3 FPS, 7 intervals over 25 ms |
| Display interval, 95th percentile / maximum in that window | 20.8 / 33.3 ms |
| GPU errors / D3D errors | 0 / 0 |
| Sampled peak memory | 780.3 MiB |
| After closing the game and resetting | 81.0 MiB |

A 30-second stretch recorded about 1,800 displayed frames. The last 240 intervals cover only the end of the run. Loading and scene changes can still cause longer pauses. These numbers describe one configuration and do not predict performance on every phone.

## Implementation notes

- The guest window callback supplies the selected dimensions before scene targets are created. DXGI, Win32 client metrics and the cursor share those dimensions.
- [recomp_ui.py](../tools/recomp_ui.py) stages the affected translation units. [scholar_ui.h](../src/recomp/scholar_ui.h) keeps menus centered, anchors status elements and allows full-width effects. Child transforms, text and clipping follow the parent layer.
- Metal keeps its pipeline cache within the session. Closing the game drains submissions and compiler work before releasing resources.
- Set `PEAKSOULS_TEST_RESOLUTION` to a size such as `1311x603` to exercise this resolution in the Windows runner. The integration checks in [test_recomp_services.py](../tests/test_recomp_services.py) also need a built Windows runner and `PEAKSOULS_TEST_GAME` pointing to the matching game folder.

For a new issue, include the requested and actual dimensions, the build ID and what was on screen. For an ultrawide issue, a comparison with 16:9 Fit at the same location is especially useful.
