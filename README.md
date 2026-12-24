# PeakSouls

**Peak on the go 🎄**

PeakSouls lets you play your Steam copy of *Dark Souls II: Scholar of the First Sin* on an iPhone. A Windows PC recompiles the game ahead of time for ARM64. The phone runs it locally and renders the world with Metal.

This is the first playable preview. You can watch the opening movie, create a character, light a bonfire and fast travel. There’s still a lot of Drangleic to test.

> **Bring your own game.** You need the Steam edition of Scholar, a Windows PC and a way to sign and sideload an iPhone app. The PC uses your installed game to build the app. Once it’s on your phone, you can download the game files and Steam library directly from Valve or choose local folders in Files.

## What to expect

- Play with touch controls or a compatible controller. Enter your character’s name with the iOS keyboard.
- Choose 16:9 Fit, Fill or experimental ultrawide. Start at **50% render resolution** in landscape for longer sessions.
- Sign in to Steam on the phone for ownership verification. Gameplay is offline, with local saves and no matchmaking.
- Expect some hitches when entering new areas. Performance depends on the device, scene and resolution. A full playthrough has yet to be verified.

In [one five-minute iPhone run](docs/SCHOLAR_AOT.md), the game held close to 60 FPS for stretches at 1311 × 603. The last 240 display intervals averaged 56.3 FPS.

## Build on Windows

Use a short checkout path such as `C:\dev\PeakSouls`. Run the following in PowerShell from the folder containing `peak.py`.

### What you need

- Windows x64, Git for Windows and 64-bit Python. The preview was checked with Python 3.13.
- Visual Studio Build Tools with **Desktop development with C++** and a Windows SDK for the host tests.
- LLVM for Windows with Clang, LLD, `llvm-ar`, `llvm-ranlib`, `llvm-nm` and the AArch64 target. The test setup used LLVM 21.1.1. If detection fails, set `PEAKSOULS_LLVM` to the LLVM `bin` folder.
- An unmodified local Steam installation of **Scholar of the First Sin**, App ID `335300`, build `9527516`. The original Dark Souls II release uses a different executable.
- An iPhone with enough free space for the complete game. The deployment target is iOS 18. The device report linked above is from iOS 27.3.

### 1. Set up the tools

```powershell
python peak.py setup
python peak.py doctor
```

Setup creates a Python environment, fetches the pinned recompilation framework and installs the [audio and SteamPipe dependencies](THIRD_PARTY.md). If you’re upgrading an existing checkout, run setup again for the LZMA decoder. Install the ARM64 headers and movie decoder once per checkout.

```powershell
.\.venv\Scripts\python.exe -m pip install --no-deps --only-binary=:all: --target build/aot-deps ziglang==0.14.1
git -C third_party/recomp-framework submodule update --init --depth 1 -- third_party/ffmpeg
.\.venv\Scripts\python.exe -m pip install --no-deps --only-binary=:all: --target build/movie-deps gnumake==4.4.1
.\.venv\Scripts\python.exe -B tools/build_movie.py
```

### 2. Build your copy

Set the path to the folder containing `DarkSoulsII.exe`. Change the example if your Steam library is on another drive.

```powershell
$env:PEAKSOULS_GAME = "C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game"
python peak.py recomp "$env:PEAKSOULS_GAME"
python peak.py build --aot
```

The first build translates the game, compiles the ARM64 library, runs the tests and creates an unsigned `build\PeakSoulsProbe-*.ipa`. Allow time and disk space for the generated code. **Keep the IPA and the contents of `build\` private.** They can contain code derived from your copy of the game.

### 3. Launch on iPhone

1. Sign and sideload your locally built IPA with your usual installation tool.
2. Sign in to Steam in PeakSouls with the account that owns Scholar. Complete Steam Guard if prompted.
3. Tap **Set Up Game → Download from Steam**. Allow **20 GB free** and keep PeakSouls open on Wi-Fi. The progress bar counts verified game data. The download can be smaller because Steam compresses the files.
4. Open **Files → On My iPhone → PeakSouls** to see the completed `Game` and `Steam` folders. The launcher links them automatically. Only `steamclient64.dll` is kept from the Windows Steam update. Saved sign-ins stay in Keychain.
5. Tap the gear to set your display and controls. Tap **Play** when ready.

**Pause and resume.** Tap **Pause Download** or switch away from PeakSouls. Reopen it and choose **Resume Download**. The launcher checks partial game files before fetching missing or damaged chunks. Use **Options → Discard Partial Download** to free that space. Existing folders in Files are never overwritten.

**Already linked your PC files?** Once Steam verifies ownership, choose **Options → Download from Steam** to switch to a local install. Each completed folder becomes the active one. Your original files stay in place, so allow space for both copies.

**Use local files.** If the download isn’t available, copy your complete `Game` folder into local storage in Files. Preserve its subfolders, including `movie` and `sound`. Tap **Set Up Game → Choose Game Folder** and select the folder directly containing `DarkSoulsII.exe`. Under **Set Up Steam Files**, download the library from Valve or choose a separate folder with just `steamclient64.dll` from your Windows Steam installation. Leave Steam’s account files on the PC. You can also change the selected folders from **Options**.

On later launches, the home screen shows your Steam connection and selected display mode. Tap the stethoscope for **Diagnostics**, or open **Options → Last Startup Report** to review the previous session.

**Switching apps.** Choose **Connect and remember** to let PeakSouls reconnect automatically. With both folders set up, **Steam Verified** means you can tap **Play** while the connection recovers. PeakSouls holds the ownership ticket in memory until it expires, you disconnect, or the app closes. Opening a fresh copy of the app checks ownership again. Downloads need a live Steam connection.

**Saves.** Open **Files → On My iPhone → PeakSouls → Saves**. Scholar creates a `DarkSoulsII` folder there with a profile subfolder for your `.sl2` file. Quit to the title screen and stop the game before copying or restoring saves. Keep a backup outside the app. Older builds’ private saves stay where they were and are not imported.

## Development

| Command | Purpose |
| --- | --- |
| `python peak.py test` | Run the test modules and verify the iOS link without saving an IPA. Before recompilation this checks the launcher only. |
| `python peak.py run --frames 120 --fresh-save` | Run a short headless Windows check with a disposable save folder after recompilation. |
| `python peak.py build --fast` | Repackage local changes using an existing ARM64 archive. Use `--aot` for the first playable build. |
| `python peak.py --help` | List the build, diagnostic and local development commands. |

Start with the [architecture](docs/ARCHITECTURE.md), [device notes](docs/SCHOLAR_AOT.md) and [opening movie](docs/SCHOLAR_MOVIE.md). The [graphics](docs/GRAPHICS_SPEC.md), [audio](docs/AUDIO_SPEC.md) and [interface](docs/IOS_LANDSCAPE_UI_SPEC.md) notes record earlier design work.

## Reporting problems

Include the build ID, iPhone model, iOS version, display settings and steps to reproduce. For a crash, check the last startup report after reopening the app. Review any excerpts before sharing. Leave out account details, Steam tickets, sign-in codes, local install links, game files and saves.

## Credits and license

PeakSouls is an independent fan project, unaffiliated with FromSoftware, Bandai Namco, Valve or Apple. The [MIT license](LICENSE) covers original PeakSouls code. [Third-party components](THIRD_PARTY.md) retain their own terms. The game, its assets and code generated from its executable are outside this license.
