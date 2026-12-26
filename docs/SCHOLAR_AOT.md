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

Use the same route, brightness, render preset and starting thermal state for each run. Set **Display → FPS cap** to 60 before launch. Warm the shader cache first, let the phone cool, then play unplugged for 20 minutes. Repeat the run to check whether a small change holds up.

**Battery timeline** pairs elapsed seconds since monitoring began with active rendering seconds, excluding app pauses from the second number. Each row includes the reported percentage, power state, FPS cap and thermal state. Compare uninterrupted unplugged stretches at the same cap. The first unplugged reading is a better starting point than the launch reading if the phone started on a charger. A steady percentage over a short interval can reflect rounding.

The app samples at launch and stop, on pause and resume, when an FPS change is applied and when iOS sends battery notifications. The existing 15-second session check also samples the battery. The report keeps changes and roughly one reading per minute when stable. Long sessions keep the first reading and the latest 127, with a count of omitted readings.

The **FPS cap** line counts submitted frames at each setting. To compare caps, use a separate session for each. Changing the cap resets the display interval windows when the first frame at the new rate appears. Gameplay totals and thermal samples still cover the whole session.

After stopping, check **Resolution** and **Thermal samples** in the startup report. With temporal upscaling, the backbuffer should match the requested size and the drawable should match the native output size. The mismatch count covers all submitted frames, including after an app switch. Thermal state is sampled on the first frame and every 128 submissions. The first serious or critical sample is timed from the first submission and excludes background pauses.

Compare **Gameplay** across runs. It averages frames with a world camera over the session, including any overlay drawn over the world. **No world** covers menus, loading screens and other frames without that camera. Both work with MetalFX on or off. The first submission at launch or after a pause has no preceding interval and is excluded. Present thread CPU measures one thread. D3D measures elapsed dispatch time, which can overlap that CPU time.

**Gameplay constants per frame** separates changed updates, identical updates and writable maps. Unchanged KiB counts the input that matched. Staged KiB counts actual copies into Metal constant buffers. These figures describe CPU work and cannot measure physical memory bandwidth.

**Gameplay guest color ends per frame** groups guest color passes by what ended each encoder. The counts should add up to **guest color** in the pass totals, allowing for rounding. Each pair in parentheses gives the megapixels of color attachments loaded and stored by those passes, including motion output. Clears skip loads and discarded attachments skip stores. These areas help rank passes by size. Compression, caching and partial writes can change actual memory traffic.

**Color to input** means the next draw switched color targets and bound a previous color resource in a slot referenced by its vertex or pixel shader. Check the texture views and sampling coordinates before merging these passes. **Depth change**, **motion**, **stencil** and **visibility** mean the color views stayed the same. Look for large store areas in these groups first. The **No world** line separates menus and loading screens from gameplay.

**Other color change first use** follows each stored image through its parent texture until the first subsequent use. The amounts are megapixels per producing frame. A shader binding, attachment load, source copy, upscale or presentation can require the old pixels. A clear, full replacement or resource release ends their lifetime. Partial writes remain separate. The later-frame figure overlaps those categories and stays with the original gameplay or menu frame.

**Untracked** includes array and mip views, internal motion output and ambiguous uses. **Unresolved** means the report ended before the next use. **Stored without load or observed read** flags passes that started without loading old pixels and ended in a clear, full replacement or release before any observed read. The dimensions and DXGI format identify the largest such image. Check all uses of that resource before considering memoryless storage. The counters never decide whether to discard pixels.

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
