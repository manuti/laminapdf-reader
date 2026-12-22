# LaminaPDF Reader

A fast PDF reader for Android, iOS, iPadOS, macOS, Windows and Linux, built on the
[LaminaPDF](https://github.com/SecureCMD/laminapdf) engine.

**Status:** early development, no stable release yet. The Android app is functional and under active
testing (API 27+, `arm64-v8a` and `armeabi-v7a`), currently verified on a SHIELD Tablet K1 (Android 8.1,
Tegra K1, 2 GB RAM). The Apple shell is in the tree; Windows and Linux shells are added as they land.

## Repository layout

| Directory | Contents |
|---|---|
| `core/` | Shared C++ application core: documents, view state, settings, search and annotation models, AI assistant, MCP server |
| `canvas/` | Shared document canvas: layout, tile scheduling, gestures and drawing |
| `hal/` | Hardware detection and per-device tuning profiles |
| `modules/` | Optional integrations loaded at run time when the device supports them |
| `apple/` | iOS, iPadOS and macOS app (SwiftUI) |
| `android/` | Android app (Kotlin, Jetpack Compose) and JNI bridge |
| `windows/`, `linux/` | Windows and Linux apps as they land |
| `design/`, `l10n/` | Theme resources and source strings |
| `external/laminapdf/` | The LaminaPDF engine (git submodule, 0.6.0, `bd6245a`) |
| `patches/` | Local engine patches applied to the submodule until they land upstream |
| `scripts/` | Maintenance scripts (engine patch application) |
| `testdata/`, `tests/`, `tools/` | Test PDFs and screenshots, tests and development tools |

Directories appear as their first code lands.

## Getting the source

```sh
git clone --recurse-submodules https://github.com/SecureCMD/laminapdf-reader.git
```

## SHIELD port (branch `local/shield-port`)

The fork carries a small SHIELD deltas set on top of upstream `develop` (see `HANDOFF.md`):

- `minSdk 27`, `armeabi-v7a` alongside `arm64-v8a`, with NEON flags for the 32-bit ABI.
- App label `Laminapdf-reader`; `applicationId` is the upstream store identity
  `com.securecmd.laminapdf.reader`.
- Android system-font fallback when the bundled Liberation substitutes are missing.
- Password dialog for encrypted documents, loading placeholder with page-load progress before the first
  tile, and disk page cache keyed by the engine source hash.

## Applying the local engine patches

The reader carries local patches against the LaminaPDF 0.6.0 submodule (proposed upstream as
SecureCMD/laminapdf PRs):

- `laminapdf-engine-font-fallback.patch`: Android system font fallback for non-embedded fonts.
- `laminapdf-engine-segments-progress.patch`: 2-point stroke fast path and page-load progress callback.
- `laminapdf-engine-armv7-neon.patch`: rasterizer NEON kernels (blend4, opaque blends, prefix16) on
  ARMv7, bit-exact.
- `laminapdf-engine-jpx-android-threads.patch`: two OpenJPEG workers per image on 4+ core Android.
- `laminapdf-engine-contents-parallel-inflate.patch`: parallel inflate for 4 MiB+ Flate content streams.
- `laminapdf-engine-cancel-opposite-edges.patch`: cancel bit-identical opposite edges in dense fills
  (includes BoquitaPDF MIT attribution).

`laminapdf-engine-ps-nested-ifelse.patch` was retired: the engine 0.6.0 already relocates the jumps of
nested procedures (`append` in `core/function/function.cpp`).

`laminapdf-engine-glyph-coverage-cache.patch` is kept out of the applied stack: the 0.5.0 version caused
text corruption on real PDFs (issue #14 in the reader fork). A redesigned version (exact matrix/origin
key) is kept in `patches/` for review and has to be adapted to 0.6.0 (issue #11 of the tracker).

Apply the stack once after cloning or updating the submodule (the script is idempotent):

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

## Building the iOS and iPadOS app

Requires Xcode, CMake, Ninja and [XcodeGen](https://github.com/yonaskolb/XcodeGen).

```sh
tools/apple/build-xcframework.sh          # engine, core and canvas for devices and the simulator
cd apple
xcodegen generate
xcodebuild -project LaminaReader.xcodeproj -scheme LaminaReader \
  -destination 'generic/platform=iOS Simulator' build
```

The project does not sign: set your own team and profile to run on a device. Other platform apps are added
as they land.

## Licence

Copyright © SECURE CODE METADYNAMICS SL.

LaminaPDF Reader is distributed under the Mozilla Public License 2.0. See [`LICENSE`](LICENSE).
The LaminaPDF engine is distributed under the MIT licence.

"LaminaPDF" and the LaminaPDF logo identify the official apps. Modified versions must use a different
name and icon.
