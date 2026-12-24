# AGENTS.md — PeakSouls

PeakSouls is an ahead-of-time ARM64 static recompilation of *Dark Souls II: Scholar of the First Sin* (Win64 x86-64, D3D11.0 -> Metal, FMOD Ex 4.44 -> AudioQueue) for iOS 18+.

## Code & Engineering Rules

- **Replace, don't pile on.** Fix root causes by replacing flawed logic in-place rather than layering workarounds, special-case branches, "smart" heuristics, or extra tuning toggles on top.
- **No legacy compatibility scaffolding.** When replacing an old system, format, or code path, delete the old path cleanly. Do **not** add shims, dual code paths, migration flags, or fallback branches to preserve compatibility with replaced code.
- **Single source of truth.** Keep shared helpers (pass/clear folding, pipeline/buffer caching, blend mapping, timing, BC decoding, UI layout, mem helpers) in one canonical header under `src/graphics/` rather than duplicating logic across host tests and iOS code.
- **Delete dead code immediately.** Remove unused functions, structs, flags, counters, UI options, and obsolete tests in the same change that supersedes them.
- **Read live runtime & hardware state over magic numbers.** Prefer querying actual device capabilities, shader reflection (`PSDxbcShaderInfo`), and D3D11 descriptors instead of hardcoding empirical guesses.
- **Prove fixes with focused tests.** Add targeted host tests in `tests/` that directly verify the invariant or bug fix, reusing existing harnesses instead of duplicating boilerplate.

## Operational & Build Rules

- **Keep `build/` and game data private.** Never commit, share, or embed IPAs, `build/recomp/gen/`, `libscholar_arm64.a`, game files, saves, or Steam credentials/tickets.
- **Treat `third_party/` as read-only** unless explicitly asked.
- **Freestanding iOS cross-compile:** `src/ios/*`, `src/graphics/*`, and `src/drm/*` compile with `-ffreestanding` without Apple SDK headers:
  - Use `1`/`0` instead of `YES`/`NO` in freestanding `.m` files.
  - Declare any new Cocoa/Metal/Foundation symbols in `src/ios/Platform.h` (or the `#if !__has_include(<Metal/Metal.h>)` block in `src/ios/MetalD3D11.m`) and list new external framework symbols in `tools/build_ios.py`'s TBD tables.
- **Verify before finishing:** Run `.\.venv\Scripts\python.exe peak.py test` and fix every warning, test failure, or link error. Use `.\.venv\Scripts\python.exe peak.py build --fast` for runtime-only C/ObjC repackaging.

## Critical Gotchas

- `PSDxbcShaderInfo` in `src/graphics/dxbc_msl.h` is mirrored as a `ctypes.Structure` in `tests/test_dxbc_msl.py` — keep both layouts identical.
- `MTLStorageModePrivate` textures cannot use CPU `replaceRegion:` or `getBytes:`; route uploads/readbacks through a staging `MTLBuffer` + `MTLBlitCommandEncoder`.
- Never use `MTLStoreActionDontCare` on attachments that may be read/loaded by a later pass, and only set `MTLTextureUsagePixelFormatView` on typeless color formats (and cubemaps) so Apple Silicon lossless compression stays active.
- Keep `is_null_texture()` on `OP_SAMPLE_C*` (`depth_srv_mask`) and `OP_LD` (`ld_srv_mask`); regular color `OP_SAMPLE*` relies on `MetalD3D11.m` binding 1×1 zero dummy textures.
