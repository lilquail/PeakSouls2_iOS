# PeakSouls

**Peak on the go 🎄**

PeakSouls runs your Steam copy of *Dark Souls II: Scholar of the First Sin* natively on iPhone. A Windows PC statically recompiles the Win64 executable (`DarkSoulsII.exe`) ahead of time to ARM64, and the iOS runtime translates Direct3D 11.0 to Metal and FMOD Ex 4.44 to AudioQueue locally on the device.

> **Bring your own game.** You need the Steam edition of *Scholar of the First Sin*, a Windows PC, and a way to sign and sideload an iPhone app. The PC uses your installed game to build the app. Once it’s on your phone, you can download the game files and Steam library directly from Valve or point PeakSouls at local folders in Files.

## Highlights & Current State

- **Metal rendering & upscaling** — D3D11.0 → Metal backend with hardware BC1–BC3 textures, occlusion queries, persistent pre-warmed shader & `MTLBinaryArchive` pipeline caches, live in-game render scaling, and **MetalFX Temporal** upscaling (beta) with native-resolution UI and rigid/skinned object motion vectors. Choose **16:9 Fit**, **Fill**, or **Wide** (ultrawide) viewports.
- **Controls** — Redesigned touch gamepad overlay (with haptics and auto-hide when a physical controller is connected), native iOS keyboard for character naming, and selectable **radial analog stick deadzones** (*Tight*, *Classic*, *Mod*, or *Stock* DS2 axial).
- **Audio & Opening Movie** — Real-time 48 kHz FMOD Ex software mixer with background FSB5/Vorbis decoding, 2D/3D spatialization, pitch, and fades, plus opening prologue WMV3/WMAPro playback.
- **Efficiency & Stability** — In a recent ~16-minute iPhone session at `1311 × 603 → 2622 × 1206` (MetalFX Temporal, 60 FPS target), PeakSouls logged **0 missed frames**, **0 GPU/D3D errors**, **0 serious thermal events** (`945 s` active), `0.56 ms` mean D3D CPU, `2.7 ms` p95 GPU batch time, and **5% battery drain (`60% → 55%`)**.
- **Offline play & local saves** — Sign in to Steam on the phone for ownership verification; gameplay is offline with local saves in Files and no matchmaking.
- **What’s still WIP** — First-time visits to new areas can briefly hitch while new shaders/PSOs compile (cached to disk afterward). A full end-to-end playthrough is still being verified.

## Build on Windows

Use a short checkout path such as `C:\dev\PeakSouls`. Run the following in PowerShell from the folder containing `peak.py`.

### What you need

- Windows x64, Git for Windows, and 64-bit Python (tested with Python 3.13).
- Visual Studio Build Tools with **Desktop development with C++** and a Windows SDK for host tests.
- LLVM for Windows with Clang, LLD (`ld64.lld`), `llvm-ar`, `llvm-ranlib`, `llvm-nm`, and the AArch64 target (tested with LLVM 21.1.1). If auto-detection fails, set `PEAKSOULS_LLVM` to the LLVM `bin` folder.
- An unmodified local Steam installation of **Dark Souls II: Scholar of the First Sin** (App ID `335300`, build `9527516`). The original DX9 Dark Souls II release uses a different executable.
- An iPhone running **iOS 18+** with ~20 GB free for the game files.

### 1. Set up the tools

```powershell
python peak.py setup
python peak.py doctor
```

`setup` creates `.venv`, fetches the pinned recompilation framework, and installs the [audio and SteamPipe dependencies](THIRD_PARTY.md). Install the ARM64 Darwin headers and movie decoder once per checkout:

```powershell
.\.venv\Scripts\python.exe -m pip install --no-deps --only-binary=:all: --target build/aot-deps ziglang==0.14.1
git -C third_party/recomp-framework submodule update --init --depth 1 -- third_party/ffmpeg
.\.venv\Scripts\python.exe -m pip install --no-deps --only-binary=:all: --target build/movie-deps gnumake==4.4.1
.\.venv\Scripts\python.exe -B tools/build_movie.py
```

### 2. Build your copy

Set the path to the folder containing `DarkSoulsII.exe` (adjust if your Steam library is on another drive):

```powershell
$env:PEAKSOULS_GAME = "C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game"
python peak.py recomp "$env:PEAKSOULS_GAME"
python peak.py build --aot
```

The first build translates the game, compiles `build\recomp\ios\libscholar_arm64.a`, runs the test suite, and packages an unsigned `build\PeakSoulsProbe-*.ipa`. **Keep the IPA and everything under `build\` private** — they contain code derived from your copy of the game.

#### Target CPU & optimization flags

- **Universal iOS 18+ default:** `python peak.py build --aot` targets `-mcpu=apple-a12` at `-O2` (with safe AOT flags `-DRT_RELAX_FP -fno-stack-protector -fno-math-errno -fno-trapping-math`).
- **Newer iPhone builds (personal device):** Pass `--cpu=apple-a13` through `--cpu=apple-a18` (or set `PEAKSOULS_IOS_CPU`) to unlock newer ARM64 instructions such as `rcpc2` immediate-offset `LDAPUR`/`STLUR` (A13+) and `FRINT32Z`/`FRINT64Z` (A14+):
  ```powershell
  python peak.py build --aot --opt=-O2 --cpu=apple-a18
  ```
- Subsequent `python peak.py build --fast` and `python peak.py dev --fast` runs automatically reuse the `-mcpu` recorded in `build\recomp\ios\archive.opt`. Use `--opt=-Os` instead of `-O2` if you want to optimize the AOT archive for code size.

### 3. Launch on iPhone

1. Sign and sideload your locally built IPA with your usual installation tool (or use `python peak.py dev` over your LAN).
2. Sign in to Steam in PeakSouls with the account that owns Scholar and complete Steam Guard if prompted.
3. Tap **Set Up Game → Download from Steam**. Allow **20 GB free** and keep PeakSouls open on Wi-Fi.
4. Open **Files → On My iPhone → PeakSouls** to see the completed `Game` and `Steam` folders. The launcher links them automatically (only `steamclient64.dll` is kept from the Windows Steam package, and saved sign-ins stay in Keychain).
5. Tap the gear to configure display, MetalFX Temporal upscaling, and controls, then tap **Play**.

**FPS cap.** In **Display**, choose 30, 40, 45, or 60 FPS (default). You can also change the cap while playing with the gear and tap **Apply**. The app remembers your choice. At 120 Hz, 40 FPS fits evenly into three refresh cycles per frame. At 45 FPS, frame spacing can vary on both 60 Hz and 120 Hz displays.

**Pause and resume.** Tap **Pause Download** or switch away from PeakSouls; reopen and choose **Resume Download** to verify partial files and fetch only missing chunks. Use **Options → Discard Partial Download** to reclaim space. Existing folders in Files are never overwritten.

**Use local files.** If you prefer copying files manually, copy your complete `Game` folder (including `movie` and `sound`) into local storage in Files, tap **Set Up Game → Choose Game Folder**, and select the folder directly containing `DarkSoulsII.exe`. Under **Set Up Steam Files**, either download from Valve or select a separate folder containing only `steamclient64.dll` (leave Steam account files on the PC).

**Switching apps.** Choose **Connect and remember** so PeakSouls reconnects automatically. Once verified, you can tap **Play** while the session reconnects (the ownership ticket stays in memory until it expires, you disconnect, or the app closes).

**Saves.** Open **Files → On My iPhone → PeakSouls → Saves**. Scholar writes its `.sl2` save under `DarkSoulsII\<profile>\`. Quit to the title screen and stop the game before copying or restoring saves, and keep backups outside the app.

## Development

| Command | Purpose |
| --- | --- |
| `python peak.py test` | Run all unit test modules in parallel and verify the iOS ARM64 link without writing an IPA. |
| `python peak.py build --aot [--cpu=apple-a18] [--opt=-O2\|-Os]` | Rebuild `libscholar_arm64.a`, run all tests, and package an unsigned IPA. |
| `python peak.py build --fast` | Repackage runtime C/ObjC changes against the existing ARM64 archive (~15–20 s). |
| `python peak.py dev --fast` | Watch source edits, rebuild automatically, and serve the LAN install/report page to your iPhone. |
| `python peak.py run --frames 120 --fresh-save` | Run a short Windows bring-up check with a disposable save folder. |
| `python peak.py last` | Print the latest phone session report uploaded via `peak.py dev`. |
| `python peak.py crash <file.ips>` | Symbolicate a local iOS `.ips` crash report against your built binary. |
| `python peak.py audit` | Translate and audit all DXBC shaders in your local `Game` folder. |
| `python peak.py --help` | List all build, diagnostic, and local development commands. |

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/SCHOLAR_AOT.md](docs/SCHOLAR_AOT.md), and [docs/SCHOLAR_MOVIE.md](docs/SCHOLAR_MOVIE.md) for deeper technical notes, and [AGENTS.md](AGENTS.md) for engineering and freestanding iOS build conventions. Earlier design specs live in [docs/GRAPHICS_SPEC.md](docs/GRAPHICS_SPEC.md), [docs/AUDIO_SPEC.md](docs/AUDIO_SPEC.md), and [docs/IOS_LANDSCAPE_UI_SPEC.md](docs/IOS_LANDSCAPE_UI_SPEC.md).

## Reporting problems

Include the build ID, iPhone model, iOS version, display settings, and steps to reproduce. After a crash or session, open **Options → Last Startup Report** (or upload via `peak.py dev`) and review excerpts before sharing. Never share account details, Steam tickets, sign-in codes, local install links, IPAs, game files, or saves.

## Credits and license

PeakSouls is an independent fan project, unaffiliated with FromSoftware, Bandai Namco, Valve, or Apple. The [MIT license](LICENSE) covers original PeakSouls code. [Third-party components](THIRD_PARTY.md) retain their own terms. The game, its assets, and code generated from its executable are outside this license.
