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

## Checking motion vectors

Turn on **MetalFX Temporal β** before launch. Tap the **gear**, choose a supported render scale below native and pick a **Motion vectors** view. Tap **Apply**. Select **Off** to return to regular gameplay. Motion views reset at launch and when you switch to native.

| View | What to look for |
|---|---|
| Coverage | Cyan marks skinned geometry and gold marks rigid geometry. Red marks samples rejected because their depth does not match the scene. |
| Vectors | Motion calculated from the current and previous geometry positions at each velocity pixel, before filtering. Hue shows direction and brightness shows speed. Gray indicates no visible motion. |
| MetalFX | The motion texture sent to the upscaler. It blends neighboring vectors with matching depth and mesh type and uses camera motion where object coverage is missing. |
| Relative | The difference between the MetalFX input and camera motion on matching geometry. A stationary wall should stay gray during a pan. |

Hold the camera still while an enemy walks or swings a weapon. Compare the moving edges in **Vectors** and **MetalFX**. Then pan the camera and check **Relative**. Coverage identifies a shader path. It cannot tell you whether the previous bone transforms are correct.

## Comparing battery life at 60 FPS

Use the same route, brightness, render preset and starting thermal state for each run. Warm the shader cache first, let the phone cool, then play unplugged for 20 minutes. Record the battery percentage at both ends. Repeat the run to check whether a small change holds up.

Turn off the motion views before measuring. After stopping, check **Resolution** and **Thermal samples** in the startup report. With temporal upscaling, the backbuffer should match the requested size and the drawable should match the native output size. The mismatch count covers all submitted frames, including after an app switch. Thermal state is sampled on the first frame and every 128 submissions. The first serious or critical sample is timed from the first submission and excludes background pauses.

For a gameplay timing comparison, stop in the same scene each time. The FPS and display timing figures cover the last 240 display intervals, so waiting at the title screen can replace gameplay samples.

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
- [recomp_ui.py](../tools/recomp_ui.py) stages the affected translation units. [scholar_ui.h](../src/graphics/scholar_ui.h) keeps menus centered, anchors status elements and allows full-width effects. Child transforms, text and clipping follow the parent layer.
- Metal keeps its pipeline cache within the session. Closing the game drains submissions and compiler work before releasing resources.
- Set `PEAKSOULS_TEST_RESOLUTION` to a size such as `1311x603` to exercise this resolution in the Windows runner. The integration checks in [test_recomp_services.py](../tests/test_recomp_services.py) also need a built Windows runner and `PEAKSOULS_TEST_GAME` pointing to the matching game folder.

For a new issue, include the requested and actual dimensions, the build ID and what was on screen. For an ultrawide issue, a comparison with 16:9 Fit at the same location is especially useful.
