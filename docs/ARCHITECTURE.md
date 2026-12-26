# PeakSouls Architecture

PeakSouls runs *Dark Souls II: Scholar of the First Sin* (`DarkSoulsII.exe`, Win64 x86-64, Direct3D 11.0, FMOD Ex 4.44) on iOS ARM64 using a five-stage pipeline:

## 1. Static Recompilation (`tools/recomp_scholar.py`, `tools/recomp_caves.py`, `tools/build_recomp.py`)
- Uses the pinned `Recomp-Framework` Win64 translator (`third_party/recomp-framework`) with PeakSouls's PE exception-directory reader (`tools/pe_reader.py`).
- Registers both `.idata` and `.rdata` IAT mirror slots (408 game imports), lifts all `.pdata` functions, recovers relocation-pointed vtables/callbacks, RIP-relative `LEA` leaf functions, and cross-unit indirect switch tables, iteratively closes Arxan cave micro-blocks, rewrites tail calls and Arxan `xchg [rsp]` push-ret hops to `musttail`, guards shared-return call sites, and fixes inverted-entry cold blocks.
- A comparison and its conditional branch can land in separate translation units. After discovering the remaining entry points, `recomp_caves.py` saves the live x86 flags before tail jumps through `missing_func`. Ordinary calls resume in the caller and keep their local flags.
- Shared staging (`tools/recomp_stage.py`) drives the AOT specialization passes (`tools/recomp_ui.py` for ultrawide UI anchoring via `src/recomp/scholar_ui.h`, `tools/recomp_camera.py` for MetalFX temporal jitter/velocity/FXAA hooks via `src/recomp/scholar_camera.h`) ahead of the stock archive without mutating `build/recomp/gen/`.
- Outputs generated C strictly under gitignored `build/recomp/gen/` (~116,000+ functions) and compiles in parallel with Clang to either:
  - `build/recomp/windows/scholar_recomp.exe` (local x64 bring-up runner), or
  - `build/recomp/ios/libscholar_arm64.a` (`arm64-apple-ios18.0` static library with `PSAOT_` symbol namespace).

## 2. Genuine Steam Auth, iOS Launcher & SteamStub `.bind` Handoff (`src/drm/`, `src/ios/`)
- `steam_auth.{c,h}` / `steam_guard.{c,h}` connect directly to Valve's Steam CM servers over TLS/WebSocket, authenticate the user's own account, and fetch a genuine Valve-signed App Ownership Ticket for App ID `335300`.
- `SteamLogin.m` and `SteamInstall.m` share ephemeral URLSession, zlib inflate, and JSON directory helpers in `src/ios/SteamHTTP.h`. `SteamLogin.m` probes the existing connection on resume. During automatic reconnect, local play can use the current process’s unexpired ownership ticket. After a new logon, the same Steam ID and a fresh positive library reply are required to reuse it. The [ticket metadata](https://github.com/SteamRE/SteamKit/blob/master/Resources/Structs/steam3_appticket.hsl) restricts reuse. The game still receives the original bytes for verification. A fresh launch, explicit refresh, account change, disconnect or denial clears that state. Only the remembered sign-in goes into Keychain.
- `SteamInstall.m` uses that live session for the optional iPhone download. It requests access to depot `335301`, manifest `2962083928887153929` (build `9527516`). The message formats follow the [Steam content service schema](https://github.com/SteamDatabase/Protobufs/blob/master/steam/steammessages_contentsystem.steamclient.proto) and [manifest schema](https://github.com/SteamDatabase/Protobufs/blob/master/steam/content_manifest.proto). HTTPS cache requests use Valve's directory. Any additional CDN tokens are scoped to one host and transfer.
- `steam_depot.c` removes line breaks from encrypted Base64 filename fields and validates the complete file and chunk layout against a pinned digest before staging any game files. The installer uses CommonCrypto and decodes VZip (`steam_vzip.c`) or ZIP chunks, then checks each chunk against its manifest SHA-1. Resume rechecks local data by offset. The Windows update ZIP is checked against Valve’s published SHA-256 and only `steamclient64.dll` is extracted. Completed folders move from private Application Support to Documents.
- [Files access](https://developer.apple.com/library/archive/documentation/General/Reference/InfoPlistKeyReference/Articles/LaunchServicesKeys.html) covers Documents. The iPhone launcher maps the guest’s roaming profile to `Documents/Saves` independently of the selected game folder. Temporary files and startup logs stay under `Library/Application Support/PeakSouls`. Earlier private profiles are left untouched.
- `scholar.{c,h}`, `gamefiles.h`, `winmodule.{c,h}`, `x64_interp.c`, `steamstub.c`, and `entry.h` map the user's `DarkSoulsII.exe` and execute its unmodified `.bind` SteamStub DRM startup in a bounded x64 interpreter until it verifies ownership, releases the Steam user/pipe, and jumps directly to `mainCRTStartup`.
- Native UIKit shell (`App.m`, `Launch.m`, `SettingsSheet.m`, `DiagnosticsSheet.m`, `StartupReport.m`, `GameFolder.m`, `Gamepad.m`) shares theming and drawing across `DS2UI.m`, `DS2Artwork.m`, `UITheme.h`, and `UIHelpers.h`.

## 3. Portable Static-Recompilation Runtime (`src/recomp/`)
- `recomp_core.c`: maps the verified PE image at `0x140000000`, patches IAT slots to native handlers, provides O(1) indirect dispatch (`rt_fast_tab` + open-addressed hash table + Arxan trampoline follower), `KUSER_SHARED_DATA` emulation on iOS, CPUID, x87/SSE rounding, and per-thread Win64 TEB/PEB state.
- `recomp_win32.c`, `recomp_sync.c`, `recomp_files.c`, `recomp_input.c`, `recomp_steam.c`, and `recomp_d3d_bridge.c`: portable Win32 runtime over Windows or POSIX/Darwin pthreads (real multithreading, recursive critical sections, events/mutexes/semaphores, `WaitForMultipleObjects`, thread-safe overlapped file I/O with case-insensitive APFS fallback, profile/save redirection, XInput/DirectInput8 shims, Steamworks interface shims, WinSock offline stubs, and D3D11/DXGI COM bridge wiring).
- `recomp_fmod.c`, `recomp_fmod_event.c`, and `recomp_fev.h`: FMOD Ex 4.44 / FMOD Designer import handlers (95 imports), in-memory FEV metadata parser, and bank/event/category/voice routing into the audio mixer.
- `recomp_ios.{c,h}`: iOS thread entry (`PSAOTRun`) bridging `PSGameFolder`, `PSMetalD3D11`, `PSGamepadOverlay`, and `AudioOut` to `mainCRTStartup`.

### Gamepad input

The iOS overlay combines controller button callbacks with touch controls for XInput player zero. The first state query in each Scholar message loop samples the latest stick positions and consumes ordered button and trigger transitions. Additional queries in that loop see the same state and packet number. This lets controller discovery run alongside gameplay without consuming another tap.

The queue holds up to eight transitions. A rapid double tap has a visible release between presses. Trigger travel stays analog and only crossings of the XInput trigger threshold add transitions. On overflow, the bridge resynchronizes to the current controls. Disconnecting or leaving the active scene clears pending input. Scholar handles combat action priority and animation timing.

## 4. Graphics Translation (`src/graphics/`, `src/ios/MetalD3D11*.m`)
- `dxbc_msl.{c,h}`: freestanding C11 DXBC SM5.0 bytecode -> Metal Shading Language (MSL) translator (`4,844 / 4,844` installed Scholar vertex and pixel shaders translate cleanly).
- `d3d11_runtime.{c,h}` & `d3d11_com_bridge.{c,h}`: freestanding D3D11.0 / DXGI 1.0 object/state tracker and heap-backed Win64 COM vtable bridge.
- `src/ios/MetalD3D11.{h,m}` (device/queue/shader/PSO lifecycle & archive), `src/ios/MetalD3D11Backend.m` (D3D11 resource creation, blit uploads, map/unmap, clear folding, queries, copy, and draw callbacks), and `src/ios/MetalD3D11Present.m` (swapchain presentation, live render-scale updates, MetalFX Temporal upscaling with object motion vectors, native-resolution UI composition, and opening-movie YUV presentation), built on shared freestanding helpers `metal_pass.h`, `metal_blend.h`, `metal_cache.h`, `metal_temporal.h`, `texture_bc.h`, `render_size.h`, `frame_timing.h`, `ps_mem.h`, and `ps_lock.h` (`os_unfair_lock` / `SRWLOCK` / `pthread_mutex_t`).

## 5. Audio Pipeline (`src/audio/`, `src/ios/AudioOut.{h,m}`)
- `fsb5.{c,h}`: FSB5 v1 parser supporting both `FMOD_OPENMEMORY` copies and thread-safe disk-backed streaming (`pread` / locked `ReadFile`) with an 8-slot LRU cache for loose `Game/sound/*.fsb` banks.
- `audio_decode.{c,h}`: FSB5 Vorbis (synthetic OggS framer + external `vgmstream` codebook table + `stb_vorbis`), MP3 (`minimp3`), PCM8/16/FLOAT, and IMA-ADPCM decoders.
- `audio_mixer.{c,h}`: 64-voice 48 kHz float32 stereo software mixer with linear resampling, FSB5 loop points, smooth volume ramping, 3D panning/attenuation, category/master controls, and soft limiting.
- `src/ios/AudioOut.{h,m}`: freestanding `AudioToolbox` `AudioQueue` + `AVFAudio` `AVAudioSession` output integrated into `App.m`'s launch, stop, and background/resume lifecycle.

### Event playback

FMOD Designer stores signed pitch offsets in FEV records. A raw offset of 0.25 equals one octave, 12 semitones or 6 tones. The host converts offsets to frequency ratios with `2^(4 × raw)`. Event, sound definition, category and master pitch combine multiplicatively. A live pitch change preserves the random offsets chosen when the event started.

Position updates preserve the event's 2D or 3D mix. A 2D event keeps its stereo balance. Its volume follows distance only when the layer has a volume envelope driven by the `(distance)` parameter. That parameter's range can differ from the 3D rolloff limits. The destination EPRP point selects the interpolation. Shape 1 uses smoothstep and shape 2 uses linear interpolation.

The mixer counts fade times in 48 kHz output frames so they stay independent of source rate and pitch. An immediate stop bypasses the fade, while a normal stop waits for all layers to finish before issuing the completion callback.
