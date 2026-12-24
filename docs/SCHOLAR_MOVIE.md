# New Game opening movie

## Local media

The local Scholar build requests `title:/movie/prologue.wmv`. Windows
`ffprobe` counted 6,030 decoded video frames without reporting a decode
error. The file is 515,999,594 bytes in an ASF container. Its WMV3 video
is 1920 × 1080 at 24 fps. Its WMA Pro audio is 48 kHz, 5.1. Both streams
start at timestamp zero. The container reports about 4 minutes 11 seconds.
There is no separate subtitle stream in this file. Any game-managed
captions need a separate check.

The compiled path getter is `0x14048ead0`. The DirectShow initializer at
`0x140fe6b30` successfully calls CoInitialize, then calls `0x140fe7290`
to create CLSID_FilterGraph with IID_IGraphBuilder. The current
[CoCreateInstance handler](../src/recomp/recomp_win32.c) clears the result
and returns REGDB_E_CLASSNOTREG (`0x80040154`). The initializer takes its
cleanup branch before it adds the texture renderer. Returning success
with an empty object would send the game into invalid COM calls.

## New Game controller

The existing New Game controller already decides whether to request the
movie. Its enter, update and leave functions are `0x1400fdcd0`,
`0x1400ff220` and `0x1400feae0`. The iOS build compiles that one translation unit
with [five call redirects](../src/recomp/movie_calls.h) and links it ahead
of the archive. Other callers and the guest function table are unchanged.

| Compiled guest function | Player contract |
| --- | --- |
| `0x14003e610` | Start. Return false for unavailable media. Return true for a request accepted by the player. |
| `0x14003e5d0` | Poll completion. Keep returning false while opening, playing or stopping. Return true on end, failure or completed cancellation. |
| `0x14003e6d0` | Start stopping when the game requests a skip. |
| `0x14003e690` | Release the completed request. |
| `0x14003e3d0` | Abort if the scene exits during playback or a pending skip. |

The probe supplies a synthetic profile and input. It observed a path
where the controller goes straight to phase 3 without calling Start.
A rejected start also goes to phase 3. An accepted start enters phase 1,
a skip enters phase 2 and a finished poll releases the player and enters
phase 3. Leaving the scene returns to phase 0. The game handles skip input. Opening, decoding and cancellation
run on a worker. The game polls for completion.

## iOS playback

The [player](../src/ios/Prologue.c) reads the original file from the
selected Game folder. [PrologueDecode.c](../src/ios/PrologueDecode.c)
uses an ASF reader restricted to local file callbacks, a WMV3 decoder
and a WMA Pro decoder. It downmixes to 48 kHz stereo with libswresample.
The IPA contains the player and license. No movie or extracted track is
packaged or cached.

Video packets can arrive 4.36 seconds before their audio. A queue of up
to 256 compressed packets with a 32 MiB read-ahead threshold lets the
worker prebuffer audio while keeping only the latest decoded image for
Metal. Playback follows a monotonic clock at the source's constant 24 fps.
AudioQueue reads from a four-second stereo ring. The clock keeps running
even if audio output is unavailable. The iOS scene controls the movie clock
on every activation and deactivation, including app switches during setup.
This keeps a trip to Steam Guard from leaving the first frame paused.

Metal presents the three YUV planes over the game backbuffer. The file
has no color-matrix tag, so the shader assumes limited-range BT.709.
The player does not composite separate guest captions over the movie.
Normal frames resume on completion, skip or failure. Stop and scene
exit request cancellation, and shutdown joins the decoder before
releasing access to the folder.

The startup report lists frames decoded and uploaded, stereo frames
mixed, audio underruns, an error code and the current player state. Zero means no reported error.
Code 1 means the worker failed to start and 2 means Metal upload failed.
Negative values come from the decoder or file access, including -2
for a missing movie.

## Building the player

Follow the [Windows build instructions](../README.md#build-on-windows).
[tools/build_movie.py](../tools/build_movie.py) builds the framework's
FFmpeg 7.1.5 submodule at `3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587`.
The sources and LGPL 2.1 text are in
`third_party/recomp-framework/third_party/ffmpeg`. The decode-only
configuration disables network access and uses no GPL components.
The generated configure header disables a false positive for gethrtime.
To relink with a changed decoder, edit the extracted source tree under
`build/movie-deps/src`, rerun the movie builder and run
`python peak.py build --fast`. These local changes stay out of version control.

## Reproduce the controller test

Build the Windows target and set `PEAKSOULS_TEST_GAME` to the matching
Game folder. Run `python -B -m unittest tests.test_recomp_movie`.

The test recompiles the controller's translation unit in a temporary
directory with five call destinations redirected to a test player.
It runs the real path getter, DirectShow initialization and the New Game
state transitions. It exercises 15,075 simulated game updates, delayed
skip completion, missing media and interruption in both active states.
It never plays the movie or touches saves.

For a separate host decoder test, compile [prologue_decode.c](../tests/prologue_decode.c)
with `src/ios/PrologueDecode.c`, the `src/ios` include path and FFmpeg 7.1
libraries (avformat, avcodec, swresample, avutil). Pass the local WMV
path as the only argument. The test checks missing media, cancellation,
6,030 frames, 12,060,000 stereo sample frames and the peak audio lead.
It sends no frames to a display or audio device. The iPhone tester
confirmed playback on Test 122 · 38F02B92.
Audio sync and skipping were not separately verified on the phone.
