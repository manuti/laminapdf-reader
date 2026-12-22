# LaminaPDF Reader

A fast PDF reader for Android, iOS, iPadOS, macOS, Windows and Linux, built on the
[LaminaPDF](https://github.com/SecureCMD/laminapdf) engine.

**Status:** early development, no stable release yet. The Android app is functional and under active
testing (API 27+, `arm64-v8a` and `armeabi-v7a`), currently verified on a SHIELD Tablet K1 (Android 8.1,
Tegra K1, 2 GB RAM). Other platform shells are not in the tree yet.

Current Android reader capabilities:

- Tiled CPU rendering through the GLES 3 backend, with adaptive tile upload, a provisional layer while
  zooming, one-pixel tile bleed and directional page prefetch.
- Large documents open without blocking: the page tree is indexed in the background, with a non-blocking
  progress indicator, and page loads and tile renders are cancellable.
- Rendering placeholder with page-load progress while the first tiles arrive.
- Disk tile cache for near-instant reopen of already rendered views, keyed by the engine source hash so
  tiles from another rasterizer build are never reused.
- Library home with recently opened documents (covers rendered by the engine, coalesced per document with
  a timeout and placeholder, relative time and saved progress), long-press removal and one-tap reopen at
  the remembered position.
- Search across the document with case / whole-word / diacritics options, incremental results, snippets,
  on-page highlighting of every match on the page and next/previous navigation.
- Contents sheet with page thumbnails, go-to-page dialog with page labels, bookmarks per document
  (page, point and zoom) and remembered reading position/zoom per document.
- Paged reading (single page, or two-page spread in landscape), immersive reading chrome with a floating
  bar (zoom, fit, progress, bookmark, night mode), continuous scrolling, PDF night mode (shader
  inversion) and per-document dimming, and light/dark system themes.
- General settings (always reachable) for e-paper mode (off by default), refresh, text darkness, page
  mode, page number, night mode and the diagnostics overlay (off by default).
- Password-protected PDFs with a retrying password dialog; Android system font fallback for
  non-embedded PDF fonts.

## Repository layout

| Directory | Contents |
|---|---|
| `core/` | Shared C++ application core: documents, view state, settings, search and annotation models, AI assistant, MCP server |
| `canvas/` | Shared document canvas: layout, scheduler, tile pipeline, gestures and drawing |
| `android/` | Android app (Kotlin, Jetpack Compose) and JNI bridge |
| `external/laminapdf/` | The LaminaPDF engine (git submodule, 0.5.0) |
| `patches/` | Local engine patches applied to the submodule until they land upstream |
| `scripts/` | Maintenance scripts (engine patch application) |
| `testdata/`, `tests/`, `tools/` | Test PDFs and screenshots, tests and development tools |

Directories appear as their first code lands.

## Getting the source

```sh
git clone --recurse-submodules https://github.com/SecureCMD/laminapdf-reader.git
```

## Applying the local engine patches

The reader carries local patches against the LaminaPDF 0.5.0 submodule (proposed upstream as
SecureCMD/laminapdf PRs):

- `laminapdf-engine-font-fallback.patch`: Android system font fallback for non-embedded fonts.
- `laminapdf-engine-segments-progress.patch`: 2-point stroke fast path and page-load progress callback.
- `laminapdf-engine-ps-nested-ifelse.patch`: terminate nested PostScript Type 4 if/ifelse procedures.
- `laminapdf-engine-armv7-neon.patch`: rasterizer NEON kernels (blend4, opaque blends, prefix16) on
  ARMv7, bit-exact.
- `laminapdf-engine-jpx-android-threads.patch`: two OpenJPEG workers per image on 4+ core Android.
- `laminapdf-engine-contents-parallel-inflate.patch`: parallel inflate for 4 MiB+ Flate content streams.
- `laminapdf-engine-cancel-opposite-edges.patch`: cancel bit-identical opposite edges in dense fills
  (includes BoquitaPDF MIT attribution).
- `laminapdf-engine-mmap-arena.patch`: reserved virtual-address window for file mappings on 32-bit Linux
  and Android (so a large PDF still maps after fragmentation) and `LP_ERR_MEMORY` when a file cannot be
  mapped; the reader shows "This file is too large to open on this device." for that case.

`laminapdf-engine-glyph-coverage-cache.patch` is kept out of the applied stack: it caused text corruption
on real PDFs (issue #14 in the reader fork). A redesigned version with an exact matrix/origin key and a
differential test against the direct glyph path is kept in `patches/` for review.

Apply them once after cloning or updating the submodule (the script is idempotent):

```sh
sh scripts/apply-engine-patch.sh
```

## Building the core

Requires CMake 3.24 or later and a C++20 compiler.

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The `debug` and `asan` (AddressSanitizer and UndefinedBehaviorSanitizer) presets work the same way.

## Building the Android app

Requires JDK 17 and the Android SDK (the build installs the NDK and CMake versions it needs), after
applying the engine patches above.

```sh
cd android
./gradlew assembleDebug
```

The debug APK supports API 27+ on `arm64-v8a` and `armeabi-v7a`. Debug builds compile the native code
optimised, so that performance can be measured on them. Install it with:

```sh
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

Other platform apps are added as they land.

## Licence

Copyright © SECURE CODE METADYNAMICS SL.

LaminaPDF Reader is distributed under the Mozilla Public License 2.0. See [`LICENSE`](LICENSE).
The LaminaPDF engine is distributed under the MIT licence.

"LaminaPDF" and the LaminaPDF logo identify the official apps. Modified versions must use a different
name and icon.
