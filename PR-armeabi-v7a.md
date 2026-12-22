# Android: allow API 27 and armeabi-v7a builds

## Why

The NVIDIA SHIELD Tablet K1 runs Android 8.1 (API 27) on a 32-bit ARMv7
Tegra K1. The reader currently cannot be built or installed there because:

- `minSdk` is 28;
- `abiFilters` only packages `arm64-v8a`;
- `core/src/reader.cpp` creates the engine context without a `font_dir`, so
  fonts that are not embedded in a PDF have no substitute and their text is
  not drawn on Android.

## What changed

- `android/app/build.gradle.kts`: lower `minSdk` from 28 to 27 and add
  `armeabi-v7a` alongside `arm64-v8a` in `abiFilters`.
- `core/src/reader.cpp`: on Android set
  `o.font_dir = "/system/fonts"` before creating the engine context.

## How it was tested

- Host: `cmake --preset release && cmake --build --preset release --parallel`
  and `ctest --preset release` → 23 tests, 0 failures (1/1 ctest).
- Android: `./gradlew assembleDebug` → `BUILD SUCCESSFUL`.
  `aapt2 dump badging`:
  - `package: com.laminapdf.reader`
  - `sdkVersion:'27'`, `targetSdkVersion:'36'`
  - `native-code: 'arm64-v8a' 'armeabi-v7a'`
- SHIELD Tablet K1 (Android 8.1 / API 27 / armeabi-v7a):
  - `adb install -r app-debug.apk` → `Success`
  - opened a PDF with the debug `path` extra:
    `open file:///.../lamina-test-families.pdf: status 0, 1 pages`
  - tiles rendered at ~5 ms/tile, no `FATAL`/`ANR` in logcat.

## Engine note (non-embedded fonts)

Setting `font_dir` is not enough on its own: the pinned engine
(`external/laminapdf` 0.4.1) looks for Liberation font file names
(`LiberationSans-*.ttf`, `LiberationSerif-*.ttf`, `LiberationMono-*.ttf`),
while Android ships `Roboto`, `NotoSerif` and `DroidSansMono` in
`/system/fonts`. On the device the PDF rendered correctly with the companion
engine patch that falls back to those Android system fonts.

Companion patch: `patches/laminapdf-engine-font-fallback.patch` (from the
local handoff branch; applies to `external/laminapdf` at `061e640`). It can be
merged into `SecureCMD/laminapdf` and the submodule bumped in a follow-up, or
applied locally for device testing.
