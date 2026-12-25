# MetalFX temporal upscaling for PeakSouls

**Recommendation** — Prototype `MTLFXTemporalScaler` on the main HDR scene and draw the HUD at native resolution afterward. On a 2622 × 1206 display in Wide mode, keep the game at 1311 × 603. The game still shades roughly a quarter as many scene pixels as native. The battery question is how much energy the motion pass, reconstruction and larger drawable add to today’s 50% mode.

**First experiment** — Capture a roll, weapon swing and moving enemy with the camera held still. Check whether each silhouette has valid previous-frame motion with game motion blur both on and off. The answer determines whether PeakSouls can reuse Scholar’s velocity draws or needs to track more geometry history.

| Evidence for Scholar Steam build `9527516` | What it establishes |
| --- | --- |
| Windows startup and [camera tests](../tests/test_scholar_camera.py) | The odd-sized viewport survives presentation. The projection supports diagonal jitter. Camera reprojection from raw depth works in isolated tests. |
| DXBC reflection and disassembly | The velocity shaders read previous transforms. Some depth-of-field shaders consume the packed velocity texture. Several HUD and post-processing draws share a vertex shader. |
| Still to measure on iPhone | Gameplay draw coverage, pass order, MetalFX output quality, memory, full-frame time, sustained battery cost and thermal behavior. |

This report describes a proposed iOS 18+ integration. The current renderer still presents at the selected game resolution. [Reproduce the checks](#reproduce-the-host-checks) or go directly to the [capture plan](#gameplay-capture-and-acceptance-checks).

## Rendering pipeline and target sizes

[App.m](../src/ios/App.m) turns off drawable auto-resizing and assigns the same dimensions to the Metal drawable and the guest renderer. [MetalD3D11.m](../src/ios/MetalD3D11.m) samples the finished backbuffer in `screenPS` at presentation. At that point FXAA, HUD and the gamma ramp may already be baked into the image. Temporal reconstruction needs an earlier scene input and its corresponding depth and motion.

### Proposed frame

```mermaid
flowchart TD
    G["Jittered world geometry and scene depth"] --> L["LightPrepass0, lighting, SSAO and LightPrepass1"]
    L --> C["Linear HDR scene with forward effects and fog"]
    G --> D["Raw device depth"]
    D --> M["Camera reprojection plus object velocity draws"]
    C --> T["MetalFX Temporal at 2×"]
    D --> T
    M --> T
    C -.-> B["Low-resolution bloom analysis"]
    B -.-> P["Native post-processing and tone mapping"]
    T --> P
    P --> H["Native HUD, menus and text"]
    H --> S["Gamma ramp and presentation"]
```

Start before lens blur, FXAA, tone mapping and HUD. Test a later pre-tone-map insertion point only if the capture shows suitable HDR color and matching depth. The diagram shows dependencies for the prototype. Confirm the stock order and any resource reuse before redirecting draws.

### Stock resource map

Use the following build-specific offsets from `KatanaDrawScene` resource creation (`0x1404ac680`) to locate candidates in a capture. Confirm roles with bound views, dimensions, format and ordered writes and reads. “Scene” means the padded internal allocation. “Half” is half of that allocation on each axis, even at the 50% game preset.

| Role | Offset | DXGI format | Metal format | Extent |
| --- | --- | --- | --- | --- |
| Normals and gloss | `+0x358` | `R10G10B10A2_UNORM` (24) | `RGB10A2Unorm` | Scene |
| Main depth and stencil | `+0x228` / `+0x288` | `R24G8_TYPELESS` (44) | `Depth32Float_Stencil8` | Scene |
| Two lighting buffers | `+0x520`, `+0x5b8` | `R11G11B10_FLOAT` (26) | `RG11B10Float` | Scene |
| **Primary HDR color** | `+0xf8` | `R16G16B16A16_FLOAT` (10) | `RGBA16Float` | Scene |
| Transparencies and blur | `+0x650`, `+0x6e8` | `R16G16B16A16_FLOAT` (10) | `RGBA16Float` | Half |
| Camera and object blur velocity | `+0x190` | `R8G8B8A8_UNORM` (28) | `RGBA8Unorm` | Half |
| Linearized depth and downsample chain | `+0x2c0`, `+0x18d8` | `R32_FLOAT` (41) | `R32Float` | Scene, half, quarter |
| Bloom chain | `+0x18d0` | `R11G11B10_FLOAT` (26) | `RG11B10Float` | Downsampled |
| Post-tone-map color | `+0x60` | `R8G8B8A8_UNORM` (28) | `RGBA8Unorm` | Scene |
| Swapchain backbuffer | DXGI | `R8G8B8A8_UNORM` (28) | `RGBA8Unorm` | Guest window |

The [Windows resolution test](../tests/test_recomp_services.py) confirmed a 1311 × 603 viewport and backbuffer with a **1312 × 604** depth allocation. Scholar rounds intermediate dimensions up to multiples of four. See the [graphics specification](GRAPHICS_SPEC.md) for the corresponding 800 × 450 to 800 × 452 case.

Keep three sizes separate.

1. **Guest window and active viewport.** Keep guest window metrics, cursor and DXGI dimensions at the selected render size. Read the actual world viewport, scissor and UV range. Use its active width and height for jitter and motion.
2. **Input textures.** Match descriptor `inputWidth` and `inputHeight` to the bound textures. If the valid region begins at the top left and excludes padding, enable `inputContentPropertiesEnabled`, specify the supported scale interval needed, and set `inputContentWidth` and `inputContentHeight` to the active extent. Remap an offset region before scaling. Check the last row and column for padding leaks.
3. **Output and drawable.** Use [`PSChooseRenderSize`](../src/ios/render_size.h) with `PS_NATIVE` for the selected layout. On the example phone, Fit is 2144 × 1206, Fill is 2622 × 1475 before cropping, and Wide is 2622 × 1206. Account for the in-session Fit/Fill toggle and portrait layout. Reconfigure if the required output extent changes.

## Camera projection and history

[The camera tests](../tests/test_scholar_camera.py) emulate the original projection function and the camera motion calculation with synthetic cameras in Unicorn. The harness supplies scratch space for the pass payload and stops immediately before submission. It compares the resulting transform against an independent projection of each world point into the previous camera.

| Finding | Engineering consequence |
| --- | --- |
| `F_140ae7ab0` builds the projection. With camera byte `+0x70` clear, float `+0x74` shifts **both** screen axes equally. Values of ±0.25 moved the image ±0.25 input pixels regardless of depth. Changing `+0x78` did not independently offset Y. | The existing scalar samples a single diagonal. Replace its contribution for the chosen world view with independent X and Y offsets. Preserve existing behavior for other views. |
| With `+0x70` set, the tested branch moved both axes by −0.25 pixels even when `+0x74` was positive. The tested perspective projection maps near to 0 and far to 1. | Trace the branch and viewport on the real world camera. Avoid adding a second jitter. Use `depthReversed = 0` for this standard depth convention. |
| `F_140b9a900` produced a current-to-previous UV transform using **device depth**. All 72 cases (3 sizes × 6 camera pairs × 4 points) stayed below 0.001 input pixels of reprojection error. | The test covers identity, translation, yaw and diagonal jitter. Object coverage, GPU interpolation and the MetalFX resolve still need a gameplay capture. |
| A static camera going from −0.25 to +0.25 on both axes returned approximately (−0.5, −0.5) pixels. Setting the lens strength at `+0x6c` to zero skipped submission. | Remove jitter once from motion. Keep matrix generation independent of the setting that removes visual motion blur. |

### Where to instrument

- In `F_1404b12e0`, the camera copy at `rbp + 0x120` can receive an alternating ±0.25 at `0x1404b14d3`. Record the camera **after** this decision and before `0x1404b14e6`. The latter calls `F_140ae7c60` to build a view-projection. The next call at `0x1404b14f5` also reaches the projection builder via `F_140b11840`. A later copy saves camera fields to the scene at `+0x1a80`, including the scalar at `+0x1af4`.
- Check every projection consumer. One path at `0x140b82c00` specifically zeros the scalar on a camera copy. `F_1404b9120` and `F_1404ba200` consume camera data and handle individual vectors. Trace back to `F_140ae7ab0` for perspective construction. Trace the main view identity, previous view, inverse projection, shadows, decals and SSAO before specializing the generated units with the [existing staging pattern](../tools/recomp_ui.py).
- The outer gate `F_1404ad640` checks history validity (`+0x1a78`) and other state. `F_1404ad4b0` imposes additional conditions before the camera pass. Emulating the gates with valid history and toggling `+0x1b00` off left the outer gate open and the inner gate closed. Forcing both true could read invalid history on the first frame. Record both decisions and the actual draw count.

### Deferred lighting and other cameras

Apply jitter to the main camera projection before deriving its dependent matrices. Moving geometry only in a vertex shader leaves screen-space reconstruction at a different sample location. Check these consumers against the same world point.

| Consumer | Constants to inspect |
| --- | --- |
| FLVER geometry, VS `b0` | `VC_MatrixWVPT`, `VC_MatrixCamera`, `VC_ViewT` |
| Light accumulation and screen-space shadows, PS `b6` | `g_InvProjMatrixT`, `g_ViewMatrixT`, `g_ProjSpaceToShadowMatrixT[4]` |
| Decals and SSAO, PS `b6` | `FC_ProjToDecalSpace`, `g_mInvProj` |
| Effects and fog | `g_mViewProj` and the relevant projector transforms |

Keep shadow-map cameras, cubemaps, UI and 3D menu previews outside world jitter. Check that the *screen-space* shadow lookup still reconstructs from the jittered main view. Save unjittered view and projection data for camera cuts and motion.

### Jitter and motion conventions

Use one jitter sample per **rendered world frame**. All its projection builds must agree. For 2×, start with 32 centered Halton(2, 3) pairs. Define `J` as the **image displacement** in input pixels, positive right and down. For active viewport dimensions `W,H`, add `(2 Jx/W, −2 Jy/H) × clip.w` to clip XY through the projection. Pass that same image displacement to the scaler. A sampling location expressed relative to the pixel center has the opposite sign. [Apple's integration guide](https://github.com/apple/game-porting-toolkit/blob/main/game-porting-skills/skills/using-metalfx-temporal-upscaler/references/integration-guide.md) and [WWDC22's static-scene check](https://developer.apple.com/videos/play/wwdc2022/10103/?time=663) describe the two conventions.

For iOS 18, store **current-to-previous motion in input pixels**. Set `motionVectorScaleX` and `motionVectorScaleY` to 1. When both projected positions include jitter, apply this correction once.

```text
motion = previousPixel − currentPixel + Jcurrent − Jprevious
```

With unjittered positions, omit the correction. A stationary surface must read zero throughout the sequence. A feature moving 10 input pixels right and down must read (−10, −10). Reproject using `(u, v, deviceZ, 1)` and divide by the previous homogeneous W. Guard invalid history and points behind the camera. The [iOS 18 SDK header mirror](https://raw.githubusercontent.com/xybp888/iOS-SDKs/master/iPhoneOS18.0.sdk/System/Library/Frameworks/MetalFX.framework/Headers/MTLFXTemporalScaler.h) specifies the units, sign, texture requirements and depth default.

## Velocity and shader evidence

The [shader audit](../tools/audit_scholar_shaders.py) translated 4,844 external programs without errors. A separate in-memory inspection of shader names, reflection, signatures and instructions included four embedded programs. The FLVER counts use only the larger `FlverShader_SM5_1` bundle to avoid double-counting shared entries.

| Observation | Consequence |
| --- | --- |
| All 40 Velomap vertex entries read `b3` and `b13`. Twenty read three previous palette rows and twenty use blend weights and read twelve. Only 2 of 48 LightPrepass0 vertex entries read `b13`. | Reusing velocity draws is more promising than adding a second output to every G-buffer shader. Reflection proves input use. A live trace still needs to show that the player, weapons and enemies submit those draws with valid previous data. |
| 113 Velomap pixel entries collapse to two distinct binaries. 73 are solid and 40 sample a texture and discard. The vertex stage already divides by W, subtracts previous NDC and conditionally zeros velocity. | Preserve cutout coverage. For an initial diagnostic, convert the existing current-minus-previous NDC varying with `(−W/2, +H/2)` before jitter correction. Compare against interpolating both clip positions and dividing per fragment on long triangles and near-plane crossings. |
| At unit intensity the packed velocity step is `1/(5 × 255)` UV, about **2.06 output pixels horizontally and 0.95 vertically** in Wide. Ten LensSimu pixel programs bind velocity at `t4`, including circle-of-confusion and downsample variants. | A format swap in place would change inputs to depth of field. Capture actual consumers. Keep stock semantics for any remaining consumers and avoid scheduling redundant blur work. |
| Camera shaders with and without the `LensSimu_` prefix read the reprojection matrix at different `b6` byte offsets, 144 and 16 respectively. The two `NoMove` variants don't read it. | Check reflected variable usage and the bound buffer version. Never assume that a filter draw supplied a fresh matrix. |
| All 18 pixel entries in the 30 UI candidates ignore `SV_Position`. The entire `FeShader_Tex1ColorChrPic.vpo` binary is identical to five filter vertex entries, including `ToneMapVS` and `Vignetting_Vs`. | Even a perfect vertex shader hash cannot identify the HUD boundary. Use an engine marker verified against the pixel shader, destination and ordered reads/writes. Verify 3D previews and offscreen UI separately. |

Check how the CPU passes matrices to shaders. The emulated pass payload maps a row vector to a row vector. The camera pixel shader computes dot products with constant-buffer rows. Compare a known off-center point across the two representations to find any transpose before copying values.

The velocity shaders declare six `float4` rows each for `b12` and `b13` and index the palettes dynamically. Trace the actual bound byte lengths and accessed indices. A declaration alone cannot establish that every indexed bone has valid history.

### Build a dedicated motion target

Keep the existing `+0x190` texture available to any remaining lens consumers. At 50% Wide its expected half-scene extent is 656 × 302. The stock camera path scales velocity by `g_vIntensity.x`, multiplies by five and adds an offset near 127/255. Object shaders use per-vertex and material weights and a 0.5 offset. UNORM storage clips large displacements and quantizes small ones. Decoding the packed values cannot recover this detail.

1. **Camera motion.** Evaluate the current-to-previous transform at every active scene pixel using raw device depth. Write unclamped motion into a private, scene-sized `RG16Float` texture before blur scaling and packing. In `LensSimu_MotionBlurWriteCMBVelocity`, the raw depth feeds reprojection even though the same shader also calculates linear depth. Use a valid previous camera even when visual blur is disabled.
2. **Moving geometry.** Reuse the rigid and skinned Velomap draws that match the world view. Current transforms come from `VC_MatrixWVPT` (`b0`) and `VC_aObjMatrix` (`b12`). Previous transforms come from `VC_PrevMatrixWVPT` (`b3`) and `VC_aOldObjMatrix` (`b13`). Overlay motion at the same resolution as scene color, using matching scene depth with writes disabled. Check cutouts, depth comparison and the stock −0.001 clip-Z bias for silhouette leaks.
3. **Depth input.** PeakSouls promotes D24S8 to `Depth32Float_Stencil8`. Validate the scaler’s accepted formats on the device. If a standalone depth texture is needed, read the depth plane and write private `R32Float` device depth alongside camera motion in one fullscreen pass. Snapshot before a later pass overwrites the world depth. Using the linearized depth chain would change the coordinate system.
4. **Incomplete motion.** Check dynamically deformed capes, water, fire and translucent effects. For geometry with changing vertex positions, compare previous-position tracking with a selective reactive mask. A single-channel mask biases affected pixels toward the current frame. It cannot supply missing velocities. Measure its cost before committing to another attachment.

## MetalFX integration on iOS 18+

### Device and resource setup

Use the Metal command-buffer API available on the deployment target. Query [`supportsDevice:` and the supported scale range](https://developer.apple.com/documentation/metalfx/mtlfxtemporalscalerdescriptor) for the actual device. Check both output-to-active-input ratios and aspect ratio. Confirm the descriptor creates a scaler before enabling world jitter. [Apple recommends reusing the scaler](https://developer.apple.com/documentation/metalfx) because setup is expensive. Create it during setup or on a configuration change. Profile synchronous initialization against startup latency.

| Binding | Proposed format and size | Required handling |
| --- | --- | --- |
| Color | Linear `RGBA16Float`, input | Match the frame and region of motion and depth. Check exposure across bright and dark scenes. |
| Depth | `Depth32Float` or raw `R32Float`, input | Explicitly set `depthReversed = 0` for the tested standard-Z projection. |
| Motion | `RG16Float`, input | Store unjittered motion in input pixels, positive right and down. |
| Reactive mask, optional | `R8Unorm`, input | Enable it on the descriptor only when supplying a valid mask. Clear unaffected pixels to zero. |
| Output | `RGBA16Float`, native | Use private storage. Tone mapping samples this texture. Keep the final drawable framebuffer-only. |

For each texture combine the scaler’s reported usage mask with actual renderer uses. The native output needs shader write access for MetalFX and shader read access for tone mapping. Add render-target usage only for attachments that receive draws. Avoid broadening pixel-format view usage. Keep private textures on the GPU and use staging buffers and blits for any diagnostic readback.

Choose one exposure source. With automatic exposure enabled the scaler ignores `exposureTexture`. If supplying the engine’s exposure, verify the multiplier and sample timing. `preExposure` describes a multiplier already applied to the input. Leave it at 1 for an unscaled scene. See the [Apple sample project](https://developer.apple.com/documentation/MetalFX/applying-temporal-antialiasing-and-upscaling-using-metalfx).

### Shader translation and command ordering

- [`d3d11_runtime.c`](../src/graphics/d3d11_runtime.c) calls `PSDxbcToMsl` before `bkCreateShader`. Identify required MSL variants before the shader cache lookup. If reflection changes, update [`PSDxbcShaderInfo`](../src/graphics/dxbc_msl.h) and its [ctypes mirror](../tests/test_dxbc_msl.py) together.
- In [`bkDraw`](../src/ios/MetalD3D11.m), resolve the effective attachments and shader variant before `getOrBuildPso` and pass merging. The pipeline key and actual pass must agree on formats, depth and the variant being executed.
- At the scaling boundary end the render pass, resolve pending input clears, close the blit encoder and acquire the current batch. `drainClears` can return immediately with a blit encoder still open. Encode once per rendered world frame, preserve queue order, and avoid a CPU wait. Store any attachments that later passes read.
- Set `reset` every frame. Invalidate history on creation, resize, camera cuts, missing previous data, resume and return from a loading screen, movie or other gap in world rendering. Use explicit scene or camera events and unjittered transforms. Check camera-operator changes during transitions before using them as cut signals.

### Native HUD, post-processing and presentation

Confirm whether `LensSimu` modifies the primary HDR target in place. Keep bloom analysis at scene resolution where the capture permits it. The `ToneMap_TabledToneMapLUT` candidate samples normalized coordinates and binds source, bloom, tone-map table and LUT at `t0`, `t2`, `t3` and `t5`. Verify which variant runs and how it treats the padded edges before sending native color through it.

The `GXAntiAliasingFilter` constructor at `0x140b8b2d0` defaults to FXAA enabled and TempAA disabled. The presence of `TempAA` programs in the bundle does not establish that they run. Inspect `F_140b8b740` and its enable flags at `+0x14` and `+0x1c`. Bypass redundant FXAA on temporally resolved frames while preserving the expected downstream color target.

Use a confirmed engine marker for the final HUD. Check the pixel shader, target and surrounding draws from `FeShader_SM5`, `GUIShader_SM5`, `font/SM5` and `Simple_SM5`. Keep [Wide anchoring](../src/recomp/scholar_ui.h) in virtual coordinates, then scale the Metal viewport and scissor together. Verify glyphs, item icons, clipping, offscreen surfaces and character previews separately. UIKit controls already compose separately.

The embedded gamma pass at `0x1415f8950` loads `g_src` by integer pixel position and samples the 1025 × 1 × 3 `g_rgbTable` array. Match source and destination extents. Folding the lookup into `screenPS` could save a pass if it preserves channel sampling and all guest reads, including thumbnail copies. Keep `PSMoviePresent` on its own 16:9 path.

### Texture detail

Apple’s [temporal mip recommendation](https://developer.apple.com/videos/play/wwdc2022/10103/?time=855) is `log2(renderWidth / outputWidth) − 1`. At 2× this gives **−2 for temporal**. The spatial formula is `log2(renderWidth / outputWidth)`, which gives **−1**. Compare 0, −1 and −2 on world material textures after motion is stable. Check foliage shimmer, bandwidth and battery use before changing anisotropy.

The shader inspection found no `OP_SAMPLE_B` use. Fragment buffer slot 15 is outside the current guest constant-buffer range. One candidate is to emit `bias(ps_mip_bias)` for eligible implicit-LOD samples in [`dxbc_msl.c`](../src/graphics/dxbc_msl.c) and bind the float with `setFragmentBytes:` at index 15. Account for the extra binding explicitly. Exclude UI, shadow comparisons, depth, LUTs, explicit LOD operations and non-world views. Preserve existing null-texture handling for comparison samples and loads.

## Gameplay capture and acceptance checks

Capture the stock frame first. Record frame and view IDs, shader roles, input views, render targets, depth resources, viewport origins and sizes, scissors, and constant-buffer update versions. Trace ordered reads, writes and copies. Use the pass numbers below as starting points for the pinned build.

| Capture | Inspect | Acceptance check |
| --- | --- | --- |
| Stationary view, then a slow pan | Camera, depth and motion across the full jitter sequence | Static edges converge without drifting. A single moving feature has the expected motion sign and scale. Deferred lights, shadows, decals and SSAO remain aligned. |
| Roll, swing and moving enemy, blur on and off | `F_1404b7120`, passes `0x31–0x33`, especially the candidate object draws at `0x32` | With a fixed camera, moving silhouettes show motion and the background stays still. If the character has zero motion, investigate draw submission and palette history first. |
| Focus change, particles and cloth | Last HDR writer, velocity reads and lens pass `0x34` | Depth of field still works. Inspect disocclusion trails around weapons, capes, fire and water before deciding on a reactive mask. |
| Bloom, exposure and HUD | Tone mapping and FXAA near `0x36`, effects around `0x37`, first HUD draw, gamma load and later copies | No double antialiasing or gamma correction. Check fine text, brightness changes, clipping, thumbnails and black fades. |
| Menus, cutscenes, loading, resize and resume | Preview depth sharing, movie path and history validity | No world jitter in menus or movies, stale silhouettes after cuts, stretched frames or padded borders. |

## Battery and quality decision

Compare matched routes at the same frame cap, display brightness, thermal starting state and game settings. Alternate run order, warm up shader compilation, and repeat long enough to see sustained behavior.

| Wide mode | Scene pixels | What it establishes |
| --- | ---: | --- |
| Current 50% | 790,533 | Battery and softness baseline |
| Existing ⅔ | 1,405,392 | Quality from 78% more scene pixels with the current renderer |
| 50% temporal with native HUD | 790,533 | Net cost of motion, reconstruction, larger drawable and native composition |
| Native | 3,162,132 | Visual reference and cost of shading at output resolution |

A spatial comparison with the same native HUD can isolate how much improvement comes from drawing text at native resolution. `MTLFXSpatialScaler` can operate on one antialiased color input without depth or motion. If evaluated, place it after scene antialiasing and before HUD composition. The temporal prototype can proceed independently.

### Memory and bandwidth

| Raw texture payload | Fit, 2144 × 1206 | Wide, 2622 × 1206 |
| --- | ---: | ---: |
| Native HDR output, 8 bytes per pixel | 19.7 MiB | 24.1 MiB |
| Native RGBA8 composition target, if needed | 9.9 MiB | 12.1 MiB |
| Motion or depth, each at padded 50% input size | 2.5 MiB | 3.0 MiB |
| Optional 8-bit reactive mask at padded input size | 0.6 MiB | 0.8 MiB |
| Increase for three BGRA8 drawables if moving from 50% to native | 22.2 MiB | 27.1 MiB |

These figures count texels only. Measure drawable count, alignment, transient texture lifetimes, scaler history and peak process footprint on the phone. One extra native RGBA8 read and write per frame in Wide at 60 Hz represents **1.52 GB/s of logical traffic** before tile reuse, caching or compression.

### Sustained device measurements

[The prior device run](SCHOLAR_AOT.md) recorded 56.3 FPS over its last 240 display intervals. The same run sampled 780.3 MiB peak memory. The [720p notes](IOS_LANDSCAPE_UI_SPEC.md) quote a GPU batch of about 9.9 ms. `gpuBatch` records each completed command buffer and a frame can span several. Subtracting a batch duration from the 16.67 ms display interval would overstate the available budget when work spans multiple batches. Measure the full frame in a Metal trace alongside displayed p95, intervals over 25 ms, memory and thermal state. Use [Power Profiler](https://developer.apple.com/documentation/xcode/measuring-your-app-s-power-use-with-power-profiler) on iOS 26+ on battery, or controlled repeated discharge runs on older devices. Compare energy per minute and per displayed frame. A gain over native can still cost battery versus today's 50%.

**Decision rule** — Favor temporal if text is sharp, thin edges converge, motion stays clean during rolls and camera cuts, and the sustained quality gain justifies the measured energy cost versus the current presets. If the ⅔ mode looks as good in motion at equal or lower power, keep it.

## Reproduce the host checks

From the repository root, set `PEAKSOULS_GAME` to the local Game directory first. The camera tests only need the matching executable and the project's Python dependencies. The separate startup resolution check uses the existing Windows runner.

```powershell
$env:PEAKSOULS_TEST_GAME = $env:PEAKSOULS_GAME
.\.venv\Scripts\python.exe -m unittest -v tests.test_scholar_camera
.\.venv\Scripts\python.exe -m unittest -v tests.test_recomp_services.RecompServices.test_guest_render_resolution
.\.venv\Scripts\python.exe tools/audit_scholar_shaders.py "$env:PEAKSOULS_TEST_GAME"
```

Without `PEAKSOULS_TEST_GAME`, the camera and resolution tests skip. The shader command checks external translation coverage. The per-pass observations above additionally used BND entry names, DXBC `RDEF` used variables, signature read masks and in-memory disassembly. No game assets or translated shader bodies are included.

## Appendix — Freestanding MetalFX declarations

PeakSouls targets `arm64-apple-ios18.0`. In [`tools/build_ios.py`](../tools/build_ios.py), add this entry to `LIBS` when implementing the temporal prototype.

```python
"MetalFX": (None, "_OBJC_CLASS_$_MTLFXTemporalScalerDescriptor"),
```

Add the spatial descriptor class symbol only if the spatial scaler is used. Scalers are protocols. In [`Platform.h`](../src/ios/Platform.h), import `<MetalFX/MetalFX.h>` when using the Apple SDK. For the freestanding branch, use the existing Metal types and add `MTLTextureUsageShaderWrite = 2` if referenced by name. `MTLPixelFormatRG16Float` and `MTLPixelFormatR32Float` are already declared.

This reference subset follows the [iOS 18 Objective-C API](https://raw.githubusercontent.com/xybp888/iOS-SDKs/master/iPhoneOS18.0.sdk/System/Library/Frameworks/MetalFX.framework/Headers/MTLFXTemporalScaler.h). Keep the Boolean getter names. Use `1` and `0` for Boolean values in freestanding code. No Metal 4 selectors are needed.

```objc
@protocol MTLFXTemporalScaler;
@protocol MTLFence;

@interface MTLFXTemporalScalerDescriptor : NSObject
@property(nonatomic) NSUInteger colorTextureFormat;
@property(nonatomic) NSUInteger depthTextureFormat;
@property(nonatomic) NSUInteger motionTextureFormat;
@property(nonatomic) NSUInteger outputTextureFormat;
@property(nonatomic) NSUInteger inputWidth;
@property(nonatomic) NSUInteger inputHeight;
@property(nonatomic) NSUInteger outputWidth;
@property(nonatomic) NSUInteger outputHeight;
@property(nonatomic, getter=isAutoExposureEnabled) BOOL autoExposureEnabled;
@property(nonatomic) BOOL requiresSynchronousInitialization;
@property(nonatomic, getter=isInputContentPropertiesEnabled) BOOL inputContentPropertiesEnabled;
@property(nonatomic) float inputContentMinScale;
@property(nonatomic) float inputContentMaxScale;
@property(nonatomic, getter=isReactiveMaskTextureEnabled) BOOL reactiveMaskTextureEnabled;
@property(nonatomic) NSUInteger reactiveMaskTextureFormat;
- (id<MTLFXTemporalScaler>)newTemporalScalerWithDevice:(id<MTLDevice>)device;
+ (BOOL)supportsDevice:(id<MTLDevice>)device;
+ (float)supportedInputContentMinScaleForDevice:(id<MTLDevice>)device;
+ (float)supportedInputContentMaxScaleForDevice:(id<MTLDevice>)device;
@end

@protocol MTLFXTemporalScaler
@property(readonly, nonatomic) NSUInteger colorTextureUsage;
@property(readonly, nonatomic) NSUInteger depthTextureUsage;
@property(readonly, nonatomic) NSUInteger motionTextureUsage;
@property(readonly, nonatomic) NSUInteger outputTextureUsage;
@property(readonly, nonatomic) NSUInteger reactiveTextureUsage;
@property(nonatomic) NSUInteger inputContentWidth;
@property(nonatomic) NSUInteger inputContentHeight;
@property(nonatomic, retain) id<MTLTexture> colorTexture;
@property(nonatomic, retain) id<MTLTexture> depthTexture;
@property(nonatomic, retain) id<MTLTexture> motionTexture;
@property(nonatomic, retain) id<MTLTexture> outputTexture;
@property(nonatomic, retain) id<MTLTexture> exposureTexture;
@property(nonatomic, retain) id<MTLTexture> reactiveMaskTexture;
@property(nonatomic) float preExposure;
@property(nonatomic) float jitterOffsetX;
@property(nonatomic) float jitterOffsetY;
@property(nonatomic) float motionVectorScaleX;
@property(nonatomic) float motionVectorScaleY;
@property(nonatomic) BOOL reset;
@property(nonatomic, getter=isDepthReversed) BOOL depthReversed;
@property(nonatomic, retain) id<MTLFence> fence;
- (void)encodeToCommandBuffer:(id<MTLCommandBuffer>)commandBuffer;
@end
```
