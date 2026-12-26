# Dark Souls II: Scholar of the First Sin — Audio & iOS Output Specification

> Historical design notes. These reflect an earlier development build. See the [README](../README.md) for current behavior and build instructions.

Empirical reverse-engineering reference and implementation plan for replacing the silent FMOD Ex stub in *Dark Souls II: Scholar of the First Sin* (Steam build 9527516, `DarkSoulsII.exe` 1.0.3.0) with real decoded audio playback on iOS (ARM64) and Windows (host test runner).

All numbers below come from read-only inspection of `DarkSoulsII.exe`, the shipped `fmodex64.dll` / `fmod_event64.dll` import surface, the loose `Game/sound/` bank corpus (96 files, 527.5 MiB), and the existing silent FMOD host in [src/recomp/recomp_fmod.c](../src/recomp/recomp_fmod.c) and [src/recomp/recomp_fev.h](../src/recomp/recomp_fev.h). No proprietary DLL code or game audio assets are stored in this repository.

---

## 1. Middleware & Import Architecture

DS2 SotFS uses **FMOD Ex / FMOD Designer 4.44** (custom FromSoftware build string `N:\FMOD_FRPG2\Source`, `FEV` format `0x00450000`, `FSB5` v1), linked dynamically against two Win64 DLLs:

- **`fmod_event64.dll` (48 imports):** High-level event engine (`EventSystem`, `EventProject`, `EventGroup`, `Event`, `EventCategory`, `EventParameter`) plus virtual methods dispatched through returned object vtables (`EventProject`, `EventGroup`, `EventCategory`).
- **`fmodex64.dll` (47 imports):** Low-level core (`System`, `Sound`, `Channel`, `ChannelGroup`, `DSP`, `DSPConnection`, plus `FMOD_Debug_SetLevel` and `FMOD_Memory_Initialize`).
- **Total import surface:** **95 functions** (all 95 already wired in [src/recomp/recomp_fmod.c](../src/recomp/recomp_fmod.c)).

### Critical Architectural Findings

1. **Zero `System::playSound` imports:** `DarkSoulsII.exe` never calls `FMOD::System::playSound`. **All game BGM, ambient beds, UI cues, 3D SFX, and NPC dialogue play exclusively through `FMOD::Event::start`.**
2. **Low-level `System::createSound` / `createStream` are bank loaders:** DS2 uses `fmodex64.dll` only to load sound banks (`FSB5`) and hand them to `EventSystem::preloadFSB`, configure software format/output/channel groups, and run two optional custom DSP paths (`createDSP` / `playDSP`).
3. **DS2 unpacks its own `.bdt` sound archives:** We do **not** need a custom `.bdt`/`.bhd` unpacker for audio. DS2 decrypts/decompresses in-memory `.fev` and `.fsb` payloads inside guest code and hands raw buffers directly to `EventSystem::load` and `System::createSound`.
4. **Custom DSP (`createDSP` / `playDSP`):** Only two helper functions (`F_140a04e80`, `F_140a05180` in `build/recomp/gen/code_0148.c`) call `createDSP` and `playDSP`, used for auxiliary DSP / WMV movie audio (`Movie_FMOD_CG2`). Normal gameplay audio does not depend on guest DSP callbacks.
5. **Custom filesystem hook (`System::setFileSystem`):** Called once during sound initialization (`F_1409ddbe0` in `code_0146.c`), registering four guest callbacks (`open=0x1409fd520`, `close=0x1409fd440`, `read=0x1409fd900`, `seek=0x1409fd9c0`, `blockalign=0x800`). Because all loose `.fsb` files live on disk under `Game/sound/` and already resolve via our POSIX/case-insensitive path bridge ([src/recomp/recomp_files.c](../src/recomp/recomp_files.c)), the host can either open loose `.fsb` paths directly via `recomp_files.c` (fast, avoids guest callback re-entry on the audio thread) or invoke the guest callbacks on the calling thread during `createSound`/`createStream`.

---

## 2. How `DarkSoulsII.exe` Loads Banks & Projects

Auditing the recompiled FMOD call sites (`build/recomp/gen/code_0146.c` and `code_0147.c`) identifies four distinct asset-loading paths:

| Path | Guest Function | FMOD Call Sequence | Flags & Struct Offsets | Ownership / Lifetime |
|---|---|---|---|---|
| **In-memory `.fev` project** | `F_1409ddbe0`, `F_1409df930`, `F_1409e5250`, `F_1409e5540`, `F_1409dca70` | `EventSystem::load(buf, &loadinfo, &proj)` | `loadinfo->size >= 24`, `loadinfo->sizeof_data` at `+20` (`+0x14`) | Guest may free `buf` after `load` returns — parse and copy needed metadata immediately. |
| **In-memory SFX `.fsb` bank** (unpacked from `.bdt`) | `F_1409f6680` (`code_0147.c`) | `System::createSound(buf, mode, &exinfo, &sound)` → `EventSystem::preloadFSB(bank_name, 0, sound, unload_prev)` | `mode = 0x2a000a00` (`CREATECOMPRESSEDSAMPLE \| OPENMEMORY \| IGNORETAGS \| LOWMEM \| LOADSECONDARYRAM`); `exinfo.cbsize = 0xd8` (`+0x00`), `exinfo.length` (`+0x04`), `exinfo.suggestedsoundtype = 7` (`FMOD_SOUND_TYPE_FSB`, `+0x70`) | **`FMOD_OPENMEMORY` (`0x800`), NOT `OPENMEMORY_POINT` (`0x10000000`):** DS2 may free `buf` after `createSound` returns! The host **must copy** the `exinfo.length` bytes into host memory until `Sound::release` / `unloadFSB`. |
| **Loose streaming `.fsb` bank** | `F_1409f6aa0` (`code_0147.c`) | `System::createSound(filename, 0x80, &exinfo, &sound)` → `EventSystem::preloadFSB(bank_name, 0, sound, unload_prev)` | `mode = 0x00000080` (`FMOD_CREATESTREAM`); `exinfo.cbsize = 0xd8` | Keep open as a disk-backed file handle (`FILE*` / `pread`); parse only the FSB5 header + sample table into RAM and stream compressed packets on demand. |
| **Direct stream / subsound query** | `F_1409f6ba0`, `F_1409f52f0`, `F_1409f5de0` (`code_0147.c`) | `System::createStream(filename, flags, 0, &sound)` → `Sound::getSubSound(index, &sub)` | Same `FSB5` container | Return lightweight subsound handles referencing `(bank_id, subsound_index)` so `getOpenState` returns `FMOD_OPENSTATE_READY` (`0`). |

> **Note on `preloadFSB` bank matching:** `EventSystem::preloadFSB(const char *filename, int streaminstance, FMOD::Sound *sound, bool unloadprevious)` binds a loaded `FMOD::Sound` directly to the wavebank name referenced inside the `.fev` project (e.g., `"frpg2_smain"` or `"frpg2_smain.fsb"` — strip directory prefixes and `.fsb` suffix, case-insensitively, when indexing wavebank names).

---

## 3. Asset & Codec Audit (`Game/sound/`)

The `Game/sound/` directory contains **96 files totaling 527.5 MiB**:

- **4 metadata files (3,364 B total):**
  - `frpg2_efx.fev` (2,698 B) — mixer-only FEV project (`mixer`, `frpg2_rvb`, `sd_reverb_size`, `frpg2_dly`, `sd_delay_size`).
  - `frpg2_multich.mch` (128 B), `frpg2_multiMix.mix` (256 B), `frpg2_multiRPC.rpc` (282 B) — custom FromSoftware multichannel/mix/RPC tables loaded by guest code (already resolved on iOS via case-insensitive lookup).
- **92 loose `.fsb` streaming banks (527.5 MiB, 4,202 total samples):**
  - `frpg2_smain.fsb` (11.3 MiB, 12 samples) — title screen, main menu, and system music/cues (`m000000002`, `m000000003`, `m000000010`, `m000000014`, `gamestart`, `bossout`, `s000000238`, `s000000239`, `s000000310`, `o811800100`, `s999999998`, `s999999999`).
  - `frpg2_sm*.fsb` (~35 banks) — per-map ambient beds (`a...`), area BGM (`m...`), and NPC dialogue lines (`v` + 12 digits).
  - `frpg2_xm*.fsb` (~30 banks) — per-map boss/special/cutscene streams (`y...`).
  - `frpg2_ps*.fsb` (~26 banks) — smaller per-area streamed cues (`p...`).

### Complete FSB5 Codec & Format Profile (All 92 Loose Banks)

Every loose bank is **FSB5 version 1** (`"FSB5"`, 60-byte header: `magic[4], version, num_samples, shdr_size, name_size, data_size, mode, zero[8], hash[16], dummy[8]`):

| Property | Measured Value Across All 4,202 Loose Samples |
|---|---|
| Container version | **100% FSB5 v1** (0 FSB3/FSB4 banks) |
| Primary codec | **4,201 / 4,202 samples (91 banks):** `mode = 15` (**FSB5 Vorbis**, chunk type `11` = `VORBISDATA`) |
| Secondary codec | **1 / 4,202 samples** (`frpg2_ps202140.fsb`, `"attack"`): `mode = 11` (**MPEG-1 Layer III / MP3**, 48 kHz stereo, raw `0xFF 0xFB` frames, loop chunk) |
| Channel counts | **100% Mono (1 ch) or Stereo (2 ch)** — zero 5.1/7.1 multichannel samples |
| Sample rates | 8000, 11000, 16000, 22050, 24000, 32000, 44100, 48000 Hz |
| Loop metadata | **46 samples** carry FSB5 chunk type `3` (`LOOP`: `uint32_t loop_start, loop_end` in PCM samples) |
| Sample naming | **3,991** `v[0-9]{12}` (voice lines); **180** `[a-z][0-9]{9}` (`a`=36, `c`=2, `m`=52, `o`=23, `p`=30, `s`=8, `y`=29); **9** `[a-z][0-9]{9}+` suffixes (`m202100004_andeal`, `p1004510101`); **22** descriptive names (`gamestart`, `bossout`, `attack`, `KOKUEN-KISHI-NEW2`, `m_death`, etc.) |

### Exact Vorbis Setup-Header CRC32 Set (Loose Banks)

FSB5 Vorbis strips the standard Ogg framing and stores a **CRC32 (`uint32_t`)** inside sample chunk type `11` (`VORBISDATA`) identifying a precomputed Vorbis codebook/setup header packet, followed by a seek table (optional) and raw Vorbis audio packets each prefixed by a `uint16_t` little-endian byte length (terminated by `0` or end of sample data).

Across all 91 loose Vorbis banks (4,201 samples), **only 13 distinct Vorbis setup CRC32s appear**:

```text
0x1bbad506  0x2ba1a444  0x39e4f39a  0x5949b893  0x6a5436bf
0x6aad13bc  0x6d1cdf90  0x7d121031  0x8d00698d  0xa4f666fc
0xc55efa16  0xd7913109  0xf2781a42
```

> **Action item for in-memory `.bdt` SFX banks:** In-memory banks passed to `System::createSound(buf, 0x2a000a00, ...)` are unpacked from `GameDataEbl.bdt` at runtime (footsteps, weapons, UI clicks, spells). They are also FSB5, but may use additional Vorbis CRC32s, `mode = 2` (`PCM16`), or `mode = 7` (`IMAADPCM`). On Day 1 of implementation, add a diagnostic log in `createSound` recording every unseen `(mode, vorbis_crc32, channels, sample_rate)` during a Windows headless run through Title → Menu → New Game so we verify 100% codebook coverage.

---

## 4. FEV1 (`0x00450000`) Structure & Extending `recomp_fev.h`

Every `.fev` buffer handed to `EventSystem::load` (verified on `frpg2_efx.fev` and runtime in-memory projects) uses the **FEV1 RIFF container (`FMT = 0x00450000`)**:

```text
RIFF:FEV
 ├── FMT   (4 B)   version = 0x00450000 (FEV1 v69 / FMOD Designer 4.44)
 └── LIST:PROJ
      ├── OBCT     object counts (projects, groups, events, categories, wavebanks, sounddefs, ...)
      ├── PROP     project name (uint32 len + NUL-terminated ASCII)
      ├── LGCY     legacy FEV1 binary graph:
      │             1. Wavebank definitions (name, max_streams, flags: streaming vs in-memory)
      │             2. Category hierarchy (name, default volume, pitch, max playbacks)
      │             3. EventGroup tree → Event definitions:
      │                 - event name, GUID, volume, pitch, randomness, max_playbacks,
      │                   3D min/max distance, rolloff mode, category index,
      │                   flags (oneshot vs looping, 2D vs 3D)
      │                 - Layers → SoundDef instances (crossfade/parameter ranges)
      │             4. SoundDef prototypes:
      │                 - play mode (sequential, random, random no-repeat, shuffle)
      │                 - entries: (wavebank_index, subsound_index, weight, entry_name)
      ├── EPRP     extended properties
      ├── STRR     string table (uint32 count, uint32 offsets[count], NUL-terminated pool)
      └── LANG     language table (voice localization)
```

### How This Builds Directly on Astra's Existing Host

[src/recomp/recomp_fev.h](../src/recomp/recomp_fev.h) and [src/recomp/recomp_fmod.c](../src/recomp/recomp_fmod.c) already implement:
- RIFF `LIST:PROJ` → `PROP` + `STRR` parsing,
- `FMProject` / `FMKey` / `FMVoice` handle pools with vtables and `FM_HANDLE` validation,
- `Event::setCallback` + re-entrant 5-argument `PSRecompGuestCall` firing `FMOD_EVENT_CALLBACKTYPE_EVENTFINISHED` (`4`),
- `EventSystem::getProject*`, `EventProject::getEvent*`, `Event::getInfo`, `Event::getState`, `Event::start`, `Event::stop`, `Event::setPaused`.

Two subtle findings from our asset audit matter when upgrading `recomp_fev.h`:
1. **`STRR` event-key filter vs real `LGCY` event graph:** Today `fev_event_key()` scans `STRR` for `[a-z][0-9]{9}` strings. That catches standard 10-char cues (`m000000002`, `s000000238`), which already lets **Phase 1** play title music and UI SFX immediately by matching `key->name` against loaded FSB5 subsound names! However, **3,991** voice lines use `v[0-9]{12}` and **31** loose cues + many multi-variation SFX (footsteps, sword swings) map one FEV Event to one or more SoundDef entries `(wavebank_idx, subsound_idx)`. Parsing `LGCY` in **Phase 2** gives exact `Event → (wavebank, subsound, volume, pitch, 3D distances, loop/oneshot, category)` mappings for 100% of events without name heuristics.
2. **Real EOF replaces `FM_CUE_UPDATES = 8`:** Today `recomp_fmod.c` completes every started voice after 8 `EventSystem::update()` ticks. Once a voice is backed by an active audio stream/sample:
   - **Looping events** (BGM, ambient beds, or samples with FSB5 loop chunks / `oneshot == 0`) stay in `FM_STATE_PLAYING` until `Event::stop()` is called.
   - **One-shot events** (UI clicks, title confirm chime, SFX, voice lines) fire `FM_FINISHED` (`4`) on `EventSystem::update()` as soon as the mixer sets `voice->eof = 1` (with a safe fallback to the 8-update silent timer for any event whose bank is missing or unplayable so menus/cutscenes can never softlock!).

---

## 5. Decoding Architecture

The runtime parses local sound banks and sends decoded audio to the platform mixer. See [Third-party notices](../THIRD_PARTY.md) for the external Vorbis setup table.

### 5.1 FSB5 Parser (`src/audio/fsb5.h` / `src/audio/fsb5.c`)

- Parses the 60-byte `FSB5` header (`version == 1`).
- Parses packed 64-bit sample headers (`num_samples` entries):
  - `bit 0`: `has_chunks`
  - `bits 1..4`: `freq_code` (`1=8000, 2=11000, 3=11025, 4=16000, 5=22050, 6=24000, 7=32000, 8=44100, 9=48000`)
  - `bit 5`: `channels` (`0 -> 1 ch`, `1 -> 2 ch`)
  - `bits 6..33`: `data_offset` (`* 16` bytes relative to `data_base = 60 + shdr_size + name_size`)
  - `bits 34..63`: `num_pcm_samples`
- Walks chained per-sample metadata chunks (`next_flag = hdr & 1`, `size = (hdr >> 1) & 0xFFFFFF`, `type = (hdr >> 25) & 0x7F`):
  - `type 1` (`CHANNELS`): explicit channel count override
  - `type 2` (`FREQUENCY`): explicit `uint32_t` sample rate override
  - `type 3` (`LOOP`): `uint32_t loop_start, loop_end` (in PCM samples)
  - `type 11` (`VORBISDATA`): `uint32_t setup_crc32` + optional seek table (ignored for sequential decode; usable for `Channel::setPosition`)
- Parses `name_table` (`num_samples` uint32 offsets relative to `60 + shdr_size`, pointing to NUL-terminated names) when `name_size > 0`.

### 5.2 Codec Decoders

| FSB5 `mode` | Codec | Decoder | Notes |
|---|---|---|---|
| 15 (VORBIS) | FSB5 Vorbis | stb_vorbis | The C decoder looks up setup packets in the external vgmstream table by CRC32 and supplies reconstructed Ogg pages to the decoder. |
| `11` (`MPEG`) | MP3 | **`minimp3`** (single-header CC0 C) | Needed for `frpg2_ps202140.fsb` (`attack`) and any `.bdt` MPEG samples. `mp3dec_decode_frame()` decodes raw `0xFF 0xFB` frames directly to PCM16/float. |
| `2` (`PCM16`) | Uncompressed 16-bit LE PCM | Direct copy (`int16_t` → `float`) | Trivial fallback if any in-memory `.bdt` SFX banks store raw PCM16. |
| `7` (`IMAADPCM`) | FMOD IMA-ADPCM | ~40-line standard IMA-ADPCM step/index decoder | Standard public-domain algorithm if any `.bdt` SFX banks use ADPCM. |

> **Important `stb_vorbis` detail:** Standard `stb_vorbis_open_memory()` expects an Ogg container, whereas FSB5 has no Ogg page framing — only raw Vorbis packets! Rather than hacking `stb_vorbis` internals, either:
> 1. Wrap the 3 reconstructed header packets + raw Vorbis packets on the fly in a tiny synthetic **OggS page framer** (~90 lines of C with standard Ogg CRC32) and feed into `stb_vorbis_open_pushdata()`, **or**
> 2. Compile stock BSD-3-Clause **Xiph `libogg` + `libvorbis` (or `libvorbisidec`/Tremor)** directly from source (~15 small `.c` files, native `vorbis_synthesis_headerin` + `vorbis_synthesis` packet-level API, zero Ogg framing needed, battle-tested against every FSB5 codebook).
>
> The preview uses the first option. See [audio_decode.c](../src/audio/audio_decode.c).

---

## 6. Software Mixer & Streaming Design (`src/audio/`)

### Output Format & Buffer Geometry

- **Output format:** **48,000 Hz, Stereo (2 ch), `float32` interleaved** (matching what `recomp_fmod.c` already reports in `getSoftwareFormat` / `getDriverCaps`: `48000 Hz, FMOD_SPEAKERMODE_STEREO`).
- **Mix block size:** **1,024 frames** (~21.3 ms per buffer) × **3 queued buffers** (~64 ms total pipeline depth — smooth on iOS without crackling even during shader compilation stalls, while still snappy for combat SFX).
- **Hard limiter / soft clip:** Apply `tanhf` or `clamp(-1.0f, 1.0f)` after summing active voices to prevent digital clipping during loud boss/multi-hit scenes.

### Voice Pool & Mixing Pipeline

- **Concurrent hardware/software mix voices:** Up to **64 active audio voices** (out of `FM_VOICES = 1024` guest handles; silent/stopped/info-only handles consume no mixer slot). If all 64 mix slots are busy, steal the quietest / oldest non-looping SFX voice (never steal BGM).
- **Per-voice state:**
  - Source handle: `(bank_id, subsound_index)` + decoder instance (`Vorbis`/`MP3`/`PCM16`).
  - Playback cursor: fractional sample position (`double pos` or `uint64_t` 32.32 fixed-point) for **linear-interpolation resampling** from source rate (`8–48 kHz`) × `pitch` (`Event::setPitch` × `Category::setPitch`) → `48 kHz`.
  - Loop control: `(loop_start, loop_end, looping)` from FSB5 `LOOP` chunk + FEV event loop flag.
  - Gain & spatialization:
    - `gain = event_volume * category_volume * channel_group_volume * master_volume * distance_atten` (0.0 if muted or paused).
    - **3D spatialization:** Maintain listener `(pos, vel, forward, up)` from `EventSystem::set3DListenerAttributes` and source `pos` from `Event::set3DAttributes`. Compute `right = normalize(cross(up, forward))` (verify FMOD left-handed vs right-handed basis: FMOD default is left-handed `+X right, +Y up, +Z forward`, so `right = cross(up, forward)`), `pan = clamp(dot(dir, right), -1, 1)`, equal-power stereo panning (`L = cos((pan+1)*pi/4)`, `R = sin((pan+1)*pi/4)`), and clamped inverse-distance rolloff (`min_dist / clamp(dist, min_dist, max_dist)`).
- **Thread safety (lock-free / short-lock):**
  - Keep `fm_lock()` for guest FMOD API state (`recomp_fmod.c`), and use a separate lightweight `audio_mix_lock` (held only for microseconds to copy voice params or swap/retire a voice — **never** held across disk I/O or `PSRecompGuestCall`!).
  - **Streaming & iOS memory budget:** PeakSouls currently peaks at ~301 MiB RSS on iOS (well under jetsam, but precious). **Never decompress entire `.fsb` banks to PCM in RAM.**
    - **In-memory `.bdt` SFX banks (`FMOD_OPENMEMORY`):** Retain the compressed FSB5 bytes (~few hundred KiB–few MiB per loaded bank) and decode on the fly per active voice (each `stb_vorbis` / `libvorbis` decoder instance uses only ~32–64 KiB).
    - **Loose streaming `.fsb` banks (`FMOD_CREATESTREAM`, 527.5 MiB on disk):** Keep only the parsed FSB5 header/table in RAM (~200 KiB across all 92 banks combined!) and read compressed Vorbis packets via `pread()` using a small 8–16 KiB per-voice read buffer (or a dedicated low-priority streamer thread refilling a 32 KiB ring buffer per active streaming voice so the real-time `AudioQueue` callback never blocks on flash I/O!).

---

## 7. iOS Freestanding Backend (`AudioToolbox` + `AVFAudio`)

PeakSouls cross-compiles iOS ARM64 binaries on Windows using `clang` + `ld64.lld` against synthetic `.tbd` stubs declared in [tools/build_ios.py](../tools/build_ios.py) (`LIBS` dict, lines 51–141).

### 7.1 Minimal `.tbd` Additions (`tools/build_ios.py`)

Only **two system frameworks** and **9 symbols** are needed for full native iOS audio output:

```python
"AudioToolbox": (
    None,
    "_AudioQueueNewOutput _AudioQueueAllocateBuffer _AudioQueueEnqueueBuffer "
    "_AudioQueueStart _AudioQueuePause _AudioQueueStop _AudioQueueDispose",
),
"AVFAudio": (
    None,
    "_OBJC_CLASS_$_AVAudioSession _AVAudioSessionCategoryPlayback",
),
```

*(Note: on iOS 18+, `AVAudioSession` lives in `/System/Library/Frameworks/AVFAudio.framework/AVFAudio`, re-exported by `AVFoundation`. Linking `AVFAudio` directly avoids pulling in `AVFoundation` unless later needed for `prologue.wmv`.)*

### 7.2 `src/ios/AudioOut.m` (or `.c` + small ObjC session helper)

Because our Windows cross-compiler has no iOS SDK headers (`#if !__has_include(<AudioToolbox/AudioToolbox.h>)`), declare the exact ABI-stable C structs (`AudioStreamBasicDescription`, `AudioQueueBuffer`, `AudioQueueRef`, `AudioQueueOutputCallback`) directly — identical to how `MetalD3D11.m` and `App.m` declare Metal/UIKit/Mach types:

- **`AudioStreamBasicDescription` (40 bytes, verified Apple ARM64 ABI):**
  - `mSampleRate = 48000.0` (`double`)
  - `mFormatID = 'lpcm'` (`0x6C70636Du`)
  - `mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked` (`0x09u`) — or `kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked` (`0x0Cu`) for PCM16
  - `mBytesPerPacket = 8`, `mFramesPerPacket = 1`, `mBytesPerFrame = 8`, `mChannelsPerFrame = 2`, `mBitsPerChannel = 32`, `mReserved = 0`
- **Lifecycle integration with [src/ios/App.m](../src/ios/App.m):**
  1. On game session start (`prepareGameDisplay:` / `PSRecompAudioStart`): activate `[[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback error:nil]` and `setActive:YES error:nil`, create the `AudioQueue` (`AudioQueueNewOutput`), allocate and prime 3 × 1024-frame buffers (8,192 B each), and call `AudioQueueStart`.
  2. On `sceneBackgrounded` / `setSceneActive:0` (right alongside `[launching->renderer setPaused:1]` in [App.m:404-420](../src/ios/App.m#L404-L420)): call `AudioQueuePause` so iOS doesn't kill or glitch the audio queue while backgrounded.
  3. On `setSceneActive:1`: re-activate `AVAudioSession` and call `AudioQueueStart` (handles phone calls / Siri / AirPods route-change interruptions cleanly).
  4. On Stop / `disconnectClient` (alongside `[launching->renderer suspendOutput]`): call `AudioQueueStop(q, true)` and `AudioQueueDispose(q, true)` before tearing down game memory.

### 7.3 Windows Host Backend (`src/audio/audio_win32.c` + `tests/test_audio.py`)

Keep the entire FSB5 parser, FEV `LGCY` parser, Vorbis/MP3 decoder, and 48 kHz float32 software mixer in **100% platform-neutral C11** under `src/audio/`:
- **iOS target:** calls `ps_audio_mix_f32(float *out, uint32_t frames)` from the `AudioQueue` callback (`src/ios/AudioOut.m`).
- **Windows headless test target (`tests/test_audio.py`):** calls `ps_audio_mix_f32()` directly into memory to verify:
  - All 92 loose `.fsb` headers parse cleanly (4,202 samples, 0 errors),
  - All 13 loose Vorbis CRC32 codebooks decode non-silent valid finite PCM from `frpg2_smain.fsb` (title theme `m000000002`, menu cues) and sample `sm`/`xm`/`ps` banks,
  - `frpg2_ps202140.fsb` (`attack`) MP3 decodes cleanly,
  - Loop wrapping, resampling, 3D stereo panning, category volume scaling, and one-shot `FM_FINISHED` callback timing all pass deterministic assertions without needing an iPhone!
- **Optional Windows live playback:** ~60 lines using `winmm.lib` (`waveOutOpen` / `waveOutWrite`) so developers can also listen to DS2 running natively on Windows.

---

## 8. Phased Implementation Roadmap

### Phase 1 — Audible Title Screen & Menu MVP (Fastest Path to Sound on iPhone)
1. Add `src/audio/fsb5.h` + `src/audio/fsb5.c` (FSB5 v1 header/chunk/name parser).
2. Use the external Vorbis setup table with stb_vorbis for mode 15 and minimp3 for mode 11.
3. Add portable 48 kHz stereo software mixer (`src/audio/audio_mixer.c`): 64 mix voices, linear resampling, loop chunks, master/voice volume, real `eof` flag.
4. Wire `System::createSound` (`FMOD_OPENMEMORY` copy + `FMOD_CREATESTREAM` file open), `System::createStream`, `Sound::release`, `EventSystem::preloadFSB`, and `EventSystem::unloadFSB` in [src/recomp/recomp_fmod.c](../src/recomp/recomp_fmod.c).
5. **Fast Event→Sample resolver:** On `Event::start`, look up `key->name` across preloaded FSB5 banks by subsound name (with fallback to Astra's 8-update silent completion timer if no matching sample is loaded yet — zero risk of regressing menu progression!).
6. Add `AudioToolbox` + `AVFAudio` `.tbd` entries in [tools/build_ios.py](../tools/build_ios.py), implement `src/ios/AudioOut.m`, and hook pause/resume in [src/ios/App.m](../src/ios/App.m).
7. Add `tests/test_audio.py` verifying decode + mix on `frpg2_smain.fsb` and all 92 loose banks.
- **Expected result:** Title screen music (`m000000002`), menu BGM, and matching UI/system cues play live on the iPhone!

### Phase 2 — Full FEV1 `LGCY` Graph, In-Memory `.bdt` SFX, 3D Audio & Categories
1. Run a Windows headless diagnostic sweep through Title → Menu → Character Creation → Things Betwixt logging every in-memory `createSound` FSB5 `(mode, vorbis_crc32)` and every `EventSystem::load` FEV project; ensure all in-memory `.bdt` Vorbis CRC32s (and `PCM16`/`IMAADPCM` if present) are covered.
2. Extend [src/recomp/recomp_fev.h](../src/recomp/recomp_fev.h) to parse the `LGCY` chunk: wavebank table, category tree, `EventGroup → Event` properties (volume, pitch, loop/oneshot, 2D/3D, min/max distance, category), and `Layer → SoundDef → (wavebank_idx, subsound_idx, random/sequential weight)`.
3. Implement real `EventCategory` and `ChannelGroup` volume/mute/pause trees (`setVolume`, `setMute`, `setPaused`) so the in-game Options sliders (BGM / SFX / Voice volume) work natively.
4. Implement 3D listener + source spatialization (`set3DListenerAttributes`, `set3DAttributes`) with equal-power stereo panning and distance rolloff.
5. Wire `Event::setPitch`, `Event::setVolume`, `Event::setMute`, and `EventParameter::setValue` (parameter-driven crossfades/layers for dynamic boss music and environmental ambience).

### Phase 3 — Disk-Streaming Worker, Cutscene Audio & iOS Polish
1. Move `FMOD_CREATESTREAM` packet reads off the `AudioQueue` real-time callback onto a dedicated streamer thread feeding per-voice ring buffers (prevents any iOS flash-read glitching during world streaming).
2. Wire `AVAudioSessionInterruptionNotification` / route-change handling (Bluetooth/AirPods connect & disconnect).
3. Optional: support `createDSP` / `playDSP` custom guest DSP callback (for `movie/prologue.wmv` if WMV video playback via `AVAssetReader` is later added; see [GRAPHICS_SPEC.md §1](GRAPHICS_SPEC.md#1-engine--renderer-architecture)).
4. Optional: simple stereo Schroeder/FDN reverb bus driven by `EventSystem::setReverbProperties` / `frpg2_efx.fev` for cavern/cathedral ambience.
