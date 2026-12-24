# Dark Souls II: Scholar of the First Sin — Graphics & Metal Specification

> Historical design notes. These reflect an earlier development build. See the [README](../README.md) for current behavior and build instructions.

Empirical reverse-engineering reference for translating *Dark Souls II: Scholar of the First Sin* (Steam build 9527516, `DarkSoulsII.exe` 1.0.3.0) from Direct3D 11 / DXGI to iOS Metal.

All numbers below come from read-only inspection of `DarkSoulsII.exe`, the SM5 shader bundles (`shader/*_SM5*.bnd`, `shader/GUIShader_SM5/`, `shader/Simple_SM5/`), and two local Windows ETW traces (`docs/data/scholar-9527516-first-present.csv` and local `build/scholar-map-9527516/graphics2.json`). No game shader source or game assets are stored in this repository.

---

## 1. Engine & Renderer Architecture

DS2 SotFS uses FromSoftware's Katana engine with a **Light Pre-Pass (Deferred Lighting)** pipeline built on baseline **Direct3D 11.0 + DXGI 1.0**:

- **`DLCG2`** (`0x140f1e000–0x140f36000` in `DarkSoulsII.exe`): self-contained D3D11/DXGI wrapper library.
  - `0x140f21000–0x140f24b00`: `ID3D11DeviceContext` wrappers (`VS/PS/IA/OM/RS` state setters, `Draw*`, `Map`/`Unmap`, `UpdateSubresource`, `CopySubresourceRegion`, `ResolveSubresource`, `Begin`/`End`/`GetData`, `FinishCommandList`, `ExecuteCommandList`, `GetType`, `CreateDeferredContext`).
  - `0x140f298d0`: sole `D3D11CreateDevice` call site (`0x140f29a1d`, `SDKVersion = 7`), followed by `ID3D11Device::QueryInterface(IID_IDXGIDevice)` and `IDXGIDevice::GetAdapter`.
  - `0x140f2b000–0x140f2cd00`: `ID3D11Device::Create*` wrappers (buffers, textures, views, shaders, input layouts, pipeline state objects, queries, predicates).
  - `0x140f2f720–0x140f32ce0`: `CreateDXGIFactory` (`0x140f2f786`, `0x140f2fb94`; also `0x140afca24` for display mode enumeration), swap chain lifecycle, dynamic primitive ring buffers (`CGDynamicPrimitiveBufferImplDefault` / `DiscardHeap`), and the fullscreen gamma-ramp presentation pass.
- **`DLGR`** (`0x140961000–0x140977000`): higher-level device/context/resource/font/query layer (`DLDrawDevice`, `DLDeviceContext`, `DLDeferredContext`, `DLCommandList`, `DLQuery`).
- **COM interface versions:** Only D3D11.0 / DXGI 1.0 GUIDs appear in `DarkSoulsII.exe`:
  - `IID_IDXGIFactory` (`7b7166ec-21c7-44ae-b21a-c9ae321ae369`)
  - `IID_IDXGIDevice` (`54ec77fa-1377-44e6-8c32-88fd5f44c84c`)
  - `IID_ID3D11Texture2D` (`6f15aaf2-d208-4e89-9ab4-489535d34f9c`)
  - No `IDXGIFactory1/2` or `ID3D11Device1/Context1` GUIDs exist in the executable.
- **Opening movie** — Scholar requests DirectShow for `movie/prologue.wmv`. The current host declines graph creation. See the [New Game movie investigation](SCHOLAR_MOVIE.md) for the verified playback controls and iOS decoder options.

### Render Pass Breakdown

`FlverShader_SM5_1.bnd` (2,496 shaders; a strict superset of `FlverShader_SM5.bnd`'s 1,905 shaders) organizes geometry passes into:

| Pass folder | Shaders (VS / PS) | Role |
|---|---:|---|
| `Depth` | 48 / 149 | Shadow maps & Z-prepass |
| `LightPrepass0` / `0s` | 48 / 486 | G-buffer pass (normals, gloss, depth) |
| `Filter` / `Filter2` | 3 / 35 | Point/spot light accumulation & cascaded shadow PCF |
| `LightPrepass1` / `1s` | 48 / 618 | Material shading consuming accumulated light buffers |
| `Normal` | 48 / 357 | Forward / transparent / skin / water materials |
| `Cheap` | 48 / 268 | Low-cost / cubemap reflection shading |
| `Velomap` | 40 / 113 | Motion velocity buffer |
| `Menu` | 40 / 147 | Character creation / UI 3D preview |

Post-processing lives in `Filter_SM5.bnd` (151 shaders): SSAO + bilateral blur, FXAA/FXAA3/TempAA, cubemap prefilter blur, DoF/lens simulation, motion blur, bloom, filmic/exp/tabled tonemapping with 3D LUTs, fog, and vignetting. Additional bundles: `SfxShader_SM5.bnd` (241), `Decal_SM5.bnd` (21), `FeShader_SM5.bnd` (8), loose `GUIShader_SM5/` (13), loose `Simple_SM5/` (7), and 4 embedded DXBC blobs inside `DarkSoulsII.exe` (quad copy VS/PS + `SV_VertexID` fullscreen gamma-ramp VS/PS).

---

## 2. Complete SM5 Shader Corpus Profile

Across all 4,846 DXBC blobs in the installation (**2,827 unique shaders by SHA-256**):

| Property | Measured Value | Metal iOS Compatibility |
|---|---|---|
| Shader profiles | **226 `vs_5_0`, 2,601 `ps_5_0`** | **0 GS, 0 HS, 0 DS, 0 CS.** Pure vertex + fragment pipeline. |
| DXBC chunks | `ISGN`, `OSGN`, `RDEF`, `SHEX`, `STAT` in all 2,827 | Full reflection present in every shader. |
| Distinct opcodes | **60 total** (~44 executable + 16 decls/`ret`) | Tractable for a zero-dependency C11 DXBC→MSL translator. |
| Control flow | `loop`/`endloop` (29), `if`/`else`/`endif` (7) | Predominantly straight-line ALU. |
| UAVs / ICB / `x#[]` | **0** UAVs, **0** immediate CBs, **0** indexable temps | No RW buffers or indexed temp arrays. |
| Max CB slot (`b#`) | `b0..b13` (14 slots) | Fits natively in Metal's 31 buffer slots per stage. |
| Max SRV slot (`t#`) | `t0..t16` (17 slots) | Fits natively in Metal's 31+/128 texture slots per stage. |
| Max Sampler slot (`s#`) | `s0..s15` (16 slots) | Fits **exactly** inside Metal's 16 sampler slots per stage without argument buffers. |
| Max PS MRTs / Temps / VS attrs | **2** RTVs (`SV_Target0..1`), **11** `r#` temps, **12** VS inputs | Low register pressure; fits tile memory cleanly. |
| Resource dimensions | `Texture2D` (14,050), `TextureCube` (1,091), `Texture3D` (3), `Texture1DArray` (1) | Zero `Texture2DMS`, zero `Buffer`/`Structured`/`Raw` SRVs. |
| Texture return types | **100% `float`** | Zero integer texture sampling; stencil is never read via SRV. |
| Texel offsets (`aoffimmi`) | **0** instructions | Extended tokens are strictly SM5 dim + return-type metadata. |
| Global flags & interpolation | 100% `refactoringAllowed`; 100% `linear` | No flat/centroid/noperspective or double-precision ops. |

### Key DXBC → MSL Translation Details

1. **`SV_ClipDistance`:** 149 VS shaders write `SV_ClipDistance0`, and 2,392 PS shaders declare it in `ISGN`, but **0 PS shaders read it (`rw_mask == 0`)**. Emit `float clip0 [[clip_distance]]` on VS output and omit it from PS reads.
2. **Dynamic constant-buffer indexing (168 shaders):** Skinning palettes index `cb#[r#.x + imm]`. Because Metal buffers map naturally to `const device float4*` / `constant float4*`, dynamic integer indexing translates directly with `as_type<uint>(...)` / `int`.
3. **Packed integer vertex inputs:** FLVER VS shaders declare `NORMAL`, `TANGENT0/1`, `BLENDINDICES`, `TEXCOORD3` as `UINT` and `TEXCOORD0/1/2` as `SINT`, unpacking them in VS via `itof`/`utof`. Match `ISGN` component types (`uint4`/`int4`/`float4`) on the Metal `stage_in` struct and `MTLVertexDescriptor`.
4. **Comparison sampling (`sample_c`):** Used in 13 shadow shaders (`ScreenSpaceCascadedShadow_PCF4/9`, `LightAcc_*ShadowedShape`). Declare those SRV bindings as `depth2d<float>` in MSL and emit `.sample_compare(s#, uv, ref)`.
5. **System values:**
   - `SV_IsFrontFace` (902 PS shaders): D3D11 uses `uint` `0xFFFFFFFF` / `0`; convert from Metal `bool [[front_facing]]` via `front_facing ? 0xffffffffu : 0u`.
   - `SV_Depth` (6 PS shaders): return a fragment output struct with `float depth [[depth(any)]]`.
   - `SV_VertexID` (3 VS shaders): pass `uint vid [[vertex_id]]`.
6. **NDC & UV conventions:** Both D3D11 and Metal use `[0, 1]` clip-space Z and top-left texture coordinates; no Z remapping or RT Y-flip is needed.

### Complete 60-Opcode Inventory

- **Declarations (16):** `dcl_globalFlags`, `dcl_temps`, `dcl_constantBuffer`, `dcl_resource`, `dcl_sampler`, `dcl_input`, `dcl_input_sgv`, `dcl_input_ps`, `dcl_input_ps_sgv`, `dcl_input_ps_siv`, `dcl_output`, `dcl_output_siv`, plus `ret`.
- **Float ALU (20):** `mov`, `movc`, `add`, `mul`, `mad`, `div`, `dp2`, `dp3`, `dp4`, `min`, `max`, `rsq`, `sqrt`, `log`, `exp`, `frc`, `sincos`, `round_ni`, `deriv_rtx_coarse`, `deriv_rty_coarse`.
- **Float Comparisons (4):** `lt`, `ge`, `eq`, `ne` (producing `0xFFFFFFFFu` / `0u` bitmasks).
- **Int / Bitwise / Conversions (13):** `ftoi`, `itof`, `utof`, `iadd`, `imul`, `ieq`, `ige`, `and`, `or`, `not`, `ishl`, `bfi`.
- **Texture Sampling & Load (4):** `sample`, `sample_l`, `sample_c`, `ld`.
- **Control Flow (6):** `discard`, `if`, `else`, `endif`, `loop`, `breakc`, `endloop`.

---

## 3. Runtime Resources & iOS Metal Format Mapping

Observed across the full connected Windows launch through the intro (`graphics2.json`: 160 buffers, 509 textures, 0 MSAA, 0 UAVs):

- **49 pre-`Present` resources** ([docs/data/scholar-9527516-first-present.csv](data/scholar-9527516-first-present.csv)):
  - 2× `1280×720` `R8G8B8A8_UNORM` swapchain back buffers (`RTV`)
  - 1× `1025×1×3` `R32_FLOAT` `Texture1D` array (`SRV` — display gamma ramp `g_rgbTable`)
  - 3× `1280×720` `R8G8B8A8_UNORM` offscreen render targets (`SRV+RTV`)
  - 19× `DEFAULT` constant buffers (64–1,344 bytes; full run reaches 145 `DEFAULT` CBs up to 3,072 bytes → requires `UpdateSubresource`)
  - 1× 2 MiB `DYNAMIC` `VB+IB` buffer (`CPU_ACCESS_WRITE` → ring-buffered `Map(DISCARD/NO_OVERWRITE)`)
  - 1× `1280×720` `R24G8_TYPELESS` depth-stencil (`SRV+DSV`)
  - 11 pairs of `1×1` `R8G8B8A8_UNORM` default dummy textures (alternating `IMMUTABLE` 2D and `DEFAULT` 6-face `CUBE`)
- **Resize sequence:** After 5 `Present` calls at `1280×720`, DS2 resizes the two-buffer swapchain to `800×450` and rebuilds resolution-dependent targets (`800×452`, `400×226`, `200×113`, etc.).

| DXGI Format | Observed Count | Metal Pixel Format on iOS | Notes |
|---|---:|---|---|
| `R8G8B8A8_UNORM` (28) | 120 | `MTLPixelFormatRGBA8Unorm` | Swapchain, G-buffer, `16³` 3D LUTs, dummy/cube textures |
| `B8G8R8A8_UNORM` (87) | 59 | `MTLPixelFormatBGRA8Unorm` | UI textures + 6× `8×8` `STAGING` CPU-read textures |
| `R11G11B10_FLOAT` (26) | 52 | `MTLPixelFormatRG11B10Float` | HDR lighting & bloom mip chain |
| `R16G16B16A16_FLOAT` (10) | 32 | `MTLPixelFormatRGBA16Float` | HDR buffers & `64×64` mipped cube RTs |
| `R32_FLOAT` (41) | 12 | `MTLPixelFormatR32Float` | Linear depth, SSAO, `1025×1×3` 1D array LUT |
| `R24G8_TYPELESS` (44) | 12 | **`MTLPixelFormatDepth32Float_Stencil8`** | **Apple Silicon has no D24S8.** Promote to D32F_S8; depth SRV reads float directly. |
| `R16_TYPELESS` (53) | 4 | `MTLPixelFormatDepth16Unorm` | Shadow maps (`512²`, `2048²`, `4096²`) |
| `R10G10B10A2_UNORM` (24) | 3 | `MTLPixelFormatRGB10A2Unorm` | G-buffer normals |
| `A8_UNORM` (65) | 5 | `MTLPixelFormatA8Unorm` | Font glyph atlases |
| `BC1_UNORM` (71) | 84 | `MTLPixelFormatBC1_RGBA` | Native on **Apple9+ (A17 Pro / iPhone 15 Pro+)** via `device.supportsBCTextureCompression`; CPU/compute decode to RGBA8 fallback on older GPUs. |
| `BC2_UNORM` (74) | 7 | `MTLPixelFormatBC2_RGBA` | Same as BC1. |
| `BC3_UNORM` (77) | 107 | `MTLPixelFormatBC3_RGBA` | Same as BC1. |

---

## 4. Implementation Components

- **DXBC → MSL Translator:** [src/graphics/dxbc_msl.h](../src/graphics/dxbc_msl.h) and [src/graphics/dxbc_msl.c](../src/graphics/dxbc_msl.c) — zero-dependency C11 SM4/SM5 bytecode-to-MSL compiler designed to run directly on iOS inside `CreateVertexShader` / `CreatePixelShader` (fed to `[MTLDevice newLibraryWithSource:]`), validated offline against all 2,827 unique DS2 shaders and original `fxc.exe` test shaders.
- **General D3D11 / DXGI Guest Runtime:** [src/graphics/d3d11_runtime.h](../src/graphics/d3d11_runtime.h) and [src/graphics/d3d11_runtime.c](../src/graphics/d3d11_runtime.c) — dynamic COM handle pool and state tracker implementing `IDXGIFactory`, `IDXGIAdapter`, `IDXGIOutput`, `IDXGISwapChain`, `IDXGIDevice`, `ID3D11Device`, `ID3D11DeviceContext`, and `ID3D11CommandList`, backed by a pluggable backend callback table.
- **Metal D3D11 Backend:** [src/ios/MetalD3D11.h](../src/ios/MetalD3D11.h) and [src/ios/MetalD3D11.m](../src/ios/MetalD3D11.m) — bridges `d3d11_runtime` directly to `MTLDevice`, `MTLCommandQueue`, PSO cache, `Depth32Float_Stencil8` promotion, `BC1/2/3` support check + RGBA8 fallback, and runtime `dxbc_msl` compilation.
- **Win64 Guest COM Bridge:** [src/graphics/d3d11_com_bridge.h](../src/graphics/d3d11_com_bridge.h) and [src/graphics/d3d11_com_bridge.c](../src/graphics/d3d11_com_bridge.c) — synthetic guest COM object/vtable/thunk and `Map()` memory window bridge verified end-to-end under Unicorn x64 emulation.

---

## 5. Win32 Window & Message Loop Contract (`WinMain` `0x1402eb630`)

`DarkSoulsII.exe` uses a single main window created in `WinMain` (`0x1402eb630..0x1402eb96c`) with one `RegisterClassExW` (`0x1402eab70`), one `CreateWindowExW` (`0x1402eb858`), and one `WndProc` (`0x1402eac00`).

### Exact Startup Sequence (`WinMain` → First Frame)

1. `timeBeginPeriod(1)` (`winmm.dll`)
2. `LoadStringW(hInst, 103, 0x1416142c0, 100)` → `L"DARK SOULS II"` (window title, from `.rsrc`)
3. `LoadStringW(hInst, 109, 0x141614390, 100)` → `L"DarkSouls2"` (window class name, from `.rsrc`)
4. Single-instance guard: `InitializeSecurityDescriptor` → `SetSecurityDescriptorDacl` → `CreateMutexW(&sa, FALSE, L"Global\\DarkSoulsIIMutex")`. Must return a valid handle with `GetLastError() == 0` (returning `ERROR_ALREADY_EXISTS` / `0xB7` triggers `FindWindowW` + `SetForegroundWindow` and exits immediately).
5. `GetCommandLineW` + `CommandLineToArgvW` (`0x140880380`).
6. `RegisterClassExW` (`0x1402eab70`): `cbSize = 0x50`, `style = 0x0b`, `lpfnWndProc = 0x1402eac00`, `LoadIconW(0x6b / 0x6c)`, `lpszClassName = L"DarkSouls2"`.
7. Default client rect initialized to **`1280 × 720`** (`0x500 × 0x2d0`), `dwStyle = 0x02CE0000`, `dwExStyle = 0x300`, adjusted via `AdjustWindowRectEx`.
8. `CreateWindowExW(..., L"DarkSouls2", L"DARK SOULS II", ..., lpParam = NULL)` → `ShowWindow` → `UpdateWindow` → `SetMenu(hwnd, NULL)`.
   - **No `WM_NCCREATE`/`WM_CREATE` callback dependency:** `lpParam` is `NULL` and `WndProc` forwards both directly to `DefWindowProcW`.
9. `AppInit` (`0x140aee6f0`, trampolining into the second `.text` section at `0x141b5ceb6`) receives `hwnd` directly and brings up D3D11/DXGI.
10. `LoadAcceleratorsW(hInst, 0x6d)` (return value unused — `TranslateAcceleratorW` is never imported).
11. Main frame loop (`0x1402eb8c0`):
    - Calls `PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE)`.
    - If non-zero: `GetMessageW` (breaks on `0` / `WM_QUIT`) → `TranslateMessage` → `DispatchMessageW`.
    - If zero: calls per-frame tick (`0x140aeeed0` → `KillTimer` + `0x140af09b0`), which checks `IsIconic(hwnd)` (must return `0` or rendering is skipped) and `GetClientRect(hwnd, &rc)`.

### `User32` Imports Previously Missing from Framework Names

Three `WinMain`-path `User32` calls had no handler name in the initial import audit:
- `LoadStringW` — **required** before `RegisterClassExW` / `CreateWindowExW` (IDs `103` → `L"DARK SOULS II"`, `109` → `L"DarkSouls2"`).
- `SetMenu` — called right after `UpdateWindow` with `hMenu = NULL` (trivial `return 1` stub).
- `LoadAcceleratorsW` — called right before the message loop with `id = 0x6d` (trivial `return 0` stub).

The remaining `PeekMessageW` / `MsgWaitForMultipleObjects` / `GetQueueStatus` / `RegisterWindowMessageW` / `PostThreadMessageW` sites (`0x140fecdd6–0x140fed48d`) belong to the statically linked DirectShow STA pump (`Movie_FMOD_CG2`) and are not needed to open the window or reach D3D11 initialization.
