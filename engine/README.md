# Zan Engine

Prebuilt Chromium (`//chrome`) base with a thin pure-C ABI bridge (`bridge/include/zan_engine.h`).

## Layout

- `VERSION` — Pinned Chromium Stable version tag.
- `gn/` — Minimal GN profiles (`common.gn`, `mac.gn`, `win.gn`) with `is_debug = false`, `symbol_level = 0`, and `proprietary_codecs = true`.
- `patches/` — Ordered patch queue applied cleanly on top of upstream Chromium `src/`.
- `bridge/include/zan_engine.h` — Pure C ABI contract shared by the engine and `shell/`.
- `scripts/sync-engine.mjs` — Pulls the pinned prebuilt archive from R2 and verifies SHA-256.

## Packaging Contract

- Export only pure C ABI types across the engine boundary (no C++ STL types).
- **macOS (`darwin-arm64`)**: Framework and internal dylibs use `@rpath`; sign all Mach-O binaries (ad-hoc or team Developer ID); split `.dSYM` into a separate archive; delete `out/` after packaging on local build machines.
- **Windows (`win32-x64`)**: Ship `zan_engine.dll`, import library `zan_engine.dll.lib`, `ffmpeg.dll`, `icudtl.dat`, `*.pak`, `locales/`, `v8_context_snapshot.bin`, and ANGLE/D3D runtime DLLs; split `.pdb` into a separate archive.
