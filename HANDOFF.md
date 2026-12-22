# Handoff — port de LaminaPDF reader al SHIELD (Android 8.1 / API 27 / armeabi-v7a)

Fecha: 2026-12-20
Dispositivo de pruebas: NVIDIA SHIELD Tablet K1, serial `0420617017394008e11d` (API 27, `armeabi-v7a`, GLES 3.2).

Repos implicados:

| Ruta | Contenido | Estado |
|---|---|---|
| `~/apps/laminapdf-reader` | Este repo. Clon de `SecureCMD/laminapdf-reader` (`develop` = `bccd856`, 2026-12-18) + puerto local | **Autosuficiente**: motor en `external/laminapdf`, parches, testdata y handoff dentro del repo. Rama local `local/shield-port` con los cambios del port; `develop` limpio para seguir tirando de upstream |
| `~/apps/laminapdf` | (Eliminado el 2026-12-20) Motor `laminapdf` 0.5.0 + visor SDL3 de referencia | **Ya borrado**. Todo lo necesario del visor/parche motor 0.5.0 queda archivado en `patches/laminapdf-viewer-shield.patch`; ver "Visor SDL3" para re-clonar si hiciera falta |

> **Independencia**: para compilar/testear el reader no se usa nada de `~/apps/laminapdf`; solo este repo
> (incluido el submódulo `external/laminapdf`), el JDK 17, el SDK Android y CMake/Ninja/Gradle instalados
> en el sistema. `testdata/` guarda los PDFs y capturas usados en la verificación. Verificado tras borrar
> `~/apps/laminapdf/` el 2026-12-20 (ver "Verificación realizada").

## Resultado

- APK del reader: `android/app/build/outputs/apk/debug/app-debug.apk` (20,9 MB).
  - `applicationId = com.laminapdf.reader`, label **Laminapdf-reader** (convive con el visor `io.github.securecmd.laminapdf.viewer`).
  - `minSdk 27`, `targetSdk 36`, `versionName 0.0.1`.
  - ABIs: `arm64-v8a` y `armeabi-v7a` (`liblpr_jni.so`); en el SHIELD instala/ejecuta `armeabi-v7a`.
- Instalado con `adb install -r` → `Success`; abre PDFs, renderiza fuentes no embebidas (sans/serif/mono) y no hay crashes en logcat.
- APK del visor SDL3 (histórico; ya no está en disco tras borrar `~/apps/laminapdf`; se regenera si se
  re-clona `~/apps/laminapdf` y se aplica `patches/laminapdf-viewer-shield.patch`):
  `build/android-viewer/lamina-viewer.apk` (3,66 MB, `io.github.securecmd.laminapdf.viewer`,
  `minSdk 27`, `armeabi-v7a` NEON). La app quedó instalada en el SHIELD como
  `io.github.securecmd.laminapdf.viewer`.

## Entorno de compilación (esta máquina)

- `JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64` (corregido en `/etc/environment`; antes apuntaba a un JDK inexistente).
- SDK Android: `/usr/lib/android-sdk` (propiedad `manuti:manuti`).
  - `licenses/android-sdk-license` contiene el hash canónico `24333f8a63b6825ea9c5514f83c2829b004d1fee` que espera AGP (SHA-1 del texto normalizado por `TrimStringAdapter`). Sin esto, Gradle falla con `LicenceNotAcceptedException` al intentar descargar el NDK.
  - Componentes instalados (permanecen en el sistema): `ndk/26.2.11394342`, `build-tools/34.0.0`, `platforms/android-34` (apt, usados por el visor SDL3 histórico; no hacen falta para el reader) y `ndk/30.0.16248370`, `build-tools/37.0.0`, `platforms/android-37.2`, `cmake/4.1.2` (descargados por Gradle/AGP para el reader).
- Reader: Gradle wrapper 9.9.4, AGP 9.5.3, compileSdk 37.
- Visor SDL3: `cmake`, `ninja`, build-tools 34.0.0, NDK 26.2 (`ANDROID_ARM_NEON=ON`, `-Werror`).

## Archivos locales añadidos (rama `local/shield-port`)

- `HANDOFF.md` — este documento.
- `patches/laminapdf-engine-font-fallback.patch` — fallback de fuentes para el submódulo 0.4.1.
- `patches/laminapdf-viewer-shield.patch` — cambios históricos del visor SDL3 + motor 0.5.0.
- `scripts/apply-engine-patch.sh` — aplica el parche de fuentes al submódulo (idempotente).
- `testdata/pdfs/` — PDFs de prueba (familias sin embeber, estilos, embebido, mínimo).
- `testdata/screenshots/` — capturas de verificación en el SHIELD (reader, incluida `reader-shot-verify.png` tras el borrado, y visor histórico).

## Cambios del port (rama `local/shield-port`)

### Reader

- `android/app/build.gradle.kts`
  - `minSdk = 27` (antes 28).
  - `ndk { abiFilters += listOf("arm64-v8a", "armeabi-v7a") }` (antes solo arm64).
- `android/app/src/main/res/values/strings.xml`: `app_name` = `Laminapdf-reader`.
- `core/src/reader.cpp` (`lpr_core_create`):
  ```cpp
  #ifdef __ANDROID__
      o.font_dir = "/system/fonts";
  #endif
  ```
  El reader no fijaba `font_dir`; las fuentes no embebidas quedaban sin texto.
- `external/laminapdf` (submódulo fijado en `061e640`, release 0.4.1): parche local de fallback de fuentes
  (ver abajo). Se aplica con `scripts/apply-engine-patch.sh` desde
  `patches/laminapdf-engine-font-fallback.patch`.
  - El submódulo queda **modificado en el working tree** tras aplicar el parche. Antes de hacer
    `git submodule update` tras actualizar upstream: `git -C external/laminapdf checkout -- .` y luego
    volver a ejecutar `scripts/apply-engine-patch.sh`.

### Motor: fallback de fuentes no embebidas (reader 0.4.1; 0.5.0 archivado en parche)

Archivos: `core/font/font.cpp` (`FontStore::substituteFileNames` + `substituteData`),
`core/font/font.h` y `include/laminapdf/laminapdf.h` (comentarios de `font_dir` / `substitute_available`).

Cadena de sustitución cuando falta el `Liberation*.ttf` en `font_dir`:

| Fuente pedida | Alternativas en orden |
|---|---|
| `LiberationSans-<estilo>` | `Roboto-<estilo>`, y en Regular/Bold además `DroidSans` / `DroidSans-Bold` |
| `LiberationSerif-<estilo>` | `NotoSerif-<estilo>`, `DroidSerif-<estilo>` |
| `LiberationMono-*` | `DroidSansMono` (Android solo trae una cara upright) |

Nombres verificados contra `/system/etc/fonts.xml` del SHIELD:
`serif` = `NotoSerif-{Regular,Bold,Italic,BoldItalic}`, `monospace` = `DroidSansMono.ttf`,
`sans-serif` = `Roboto-*`.

### Visor SDL3 (`~/apps/laminapdf`, histórico) — parche `patches/laminapdf-viewer-shield.patch`

> El repo `~/apps/laminapdf` ya fue eliminado (2026-12-20); este parche conserva todos sus cambios
> (visor + motor 0.5.0) por si hace falta reconstruirlo o consultar el motor nuevo. El visor SDL3 ya no
> es necesario para el reader.

- `examples/viewer/android/build.sh`: `ABI`, `ANDROID_PLATFORM`, `ANDROID_ARM_NEON`, `LAMINA_WERROR`,
  `MIN_API` sobreescribibles por entorno (defaults preservan el comportamiento original); fallback de
  `zipalign`: `-P 16` si build-tools lo soporta (35+), si no `-p 4` (build-tools 34.0.0 no tiene `-P`).
- `examples/viewer/android/AndroidManifest.xml`: `minSdkVersion` 28 → 27.
- `examples/viewer/CMakeLists.txt`: define `LAMINA_VIEWER_FONT_DIR` (`/system/fonts` en Android,
  `${LAMINA_SUBSTITUTE_FONT_DIR}` en escritorio).
- `examples/viewer/viewer.c`: `co.font_dir = LAMINA_VIEWER_FONT_DIR`.
- Mismo parche de fallback de fuentes en el motor 0.5.0.

## Comandos

### Compilar e instalar el reader

```sh
cd ~/apps/laminapdf-reader
scripts/apply-engine-patch.sh   # idempotente
cd android
JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 ANDROID_HOME=/usr/lib/android-sdk \
  ./gradlew assembleDebug
adb -s 0420617017394008e11d install -r app/build/outputs/apk/debug/app-debug.apk
```

Abrir un PDF en debug (extra `path`, solo `BuildConfig.DEBUG`):

```sh
adb -s 0420617017394008e11d push testdata/pdfs/lamina-test-families.pdf \
  /sdcard/Android/data/com.laminapdf.reader/files/
adb -s 0420617017394008e11d shell am start -n com.laminapdf.reader/.MainActivity \
  --es path "/sdcard/Android/data/com.laminapdf.reader/files/lamina-test-families.pdf"
```

En release/debug normal: botón **Open file** (SAF) o `ACTION_VIEW` con un `content://`/`file://` PDF.

### Tests host del reader (solo usa `~/apps/laminapdf-reader`)

```sh
cd ~/apps/laminapdf-reader
cmake --preset release && cmake --build --preset release --parallel && ctest --preset release
```

Verificado el 2026-12-20 con `~/apps/laminapdf` ya borrado: recompilación completa del host y
`lpr_tests` 23 tests / 0 fallos, `ctest` 1/1 OK. (El submódulo `external/laminapdf` también incluye
sus propios tests históricos `lamina_tests`: `fonts:` 4/0, `substituted` 1/0, `render:` 44/0, pero no
hace falta para trabajar en el reader.)

### Visor SDL3 (opcional; ya no se usa para el port)

El visor solo es útil para comparar con el motor 0.5.0. Si se re-clona `laminapdf`:

```sh
git clone --depth 1 https://github.com/SecureCMD/laminapdf.git ~/apps/laminapdf
# El parche es contra develop de 2026-12-20 (motor 0.5.0): si upstream ha avanzado, puede requerir adaptación.
git -C ~/apps/laminapdf apply ~/apps/laminapdf-reader/patches/laminapdf-viewer-shield.patch
cd ~/apps/laminapdf
ANDROID_HOME=/usr/lib/android-sdk JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 \
ABI=armeabi-v7a ANDROID_PLATFORM=android-27 MIN_API=27 ANDROID_ARM_NEON=ON \
  examples/viewer/android/build.sh
adb -s 0420617017394008e11d install -r build/android-viewer/lamina-viewer.apk
adb -s 0420617017394008e11d shell mkdir -p /sdcard/Android/data/io.github.securecmd.laminapdf.viewer/files
adb -s 0420617017394008e11d push ~/apps/laminapdf-reader/testdata/pdfs/lamina-test-families.pdf \
  /sdcard/Android/data/io.github.securecmd.laminapdf.viewer/files/
adb -s 0420617017394008e11d shell am start -n io.github.securecmd.laminapdf.viewer/.ViewerActivity \
  --esa args "/sdcard/Android/data/io.github.securecmd.laminapdf.viewer/files/lamina-test-families.pdf"
```

> El parche del visor es contra `laminapdf` develop de 2026-12-20 (motor 0.5.0); si upstream
> avanza, puede hacer falta regenerarlo/adaptarlo.

## Verificación realizada

- **Tras borrar `~/apps/laminapdf/` (2026-12-20)**, usando solo `~/apps/laminapdf-reader` y el sistema:
  - `scripts/apply-engine-patch.sh` → `engine patch already applied` (idempotente).
  - Host: `cmake --preset release && cmake --build --preset release --parallel` → OK; `ctest --preset release`
    → `lpr_tests` 23 tests / 0 fallos, 1/1.
  - Android: `cd android && ./gradlew assembleDebug` → `BUILD SUCCESSFUL` en 54 s (incremental, sin
    tocar `~/apps/laminapdf`).
  - SHIELD: `adb install -r` → `Success`; push de `testdata/pdfs/lamina-test-families.pdf` y lanzamiento
    con `--es path` → `open ... status 0, 1 pages`, `tiles 36`, `render 5,0 ms/tile`, proceso vivo,
    sin `FATAL`/`ANR`. Captura: `testdata/screenshots/reader-shot-verify.png` (Sans Regular/Bold en
    Roboto y “LaminaPDF OK” serif).
- Reader host: `lpr_tests` 23 tests, `ctest` 1/1 OK.
- Reader Android: `assembleDebug` OK (primera vez 9m48s; incluye descarga de NDK 30/platform 37.2/build-tools 37/CMake 4.1.2).
  `aapt2 dump badging`: `package com.laminapdf.reader`, `application-label:'Laminapdf-reader'`,
  `sdkVersion:'27'`, `targetSdkVersion:'36'`, `native-code: 'arm64-v8a' 'armeabi-v7a'`.
- Instalación SHIELD: `Success`; `dumpsys package` → `primaryCpuAbi=armeabi-v7a`, `minSdk=27`; ambos
  paquetes (`io.github.securecmd.laminapdf.viewer` instalado antes del borrado y `com.laminapdf.reader`)
  están instalados.
- Reader en SHIELD: `open file:///.../lamina-test-families.pdf: status 0, 1 pages`; tiles 31 a 5,1 ms/tile;
  captura `testdata/screenshots/reader-shot-families.png` (serif NotoSerif Regular/Bold/Italic/BoldItalic
  y mono DroidSansMono renderizados desde fuentes no embebidas); sin FATAL/ANR en logcat.
  Capturas adicionales: `reader-shot-home.png` (Home).
- Visor SDL3 en SHIELD (capturas históricas dentro de `testdata/screenshots/`):
  `lamina-shot-families.png` (10 líneas: Times/Courier/Helvetica en todos sus estilos),
  `lamina-shot-styles.png`, `lamina-shot-embedded.png`, `lamina-shot-open.png`; logcat limpio.
- PDFs de prueba (copia local en el repo): `testdata/pdfs/lamina-test-families.pdf`,
  `lamina-test-styles.pdf`, `lamina-test-embedded.pdf`, `lamina-test.pdf`.
  - `lamina-test-families.pdf`: Times/Courier/Helvetica sin embeber (prueba fallback serif/mono/sans).
  - `lamina-test-styles.pdf`: Helvetica sin embeber en 4 estilos.
  - `lamina-test-embedded.pdf`: Helvetica embebida (texto garantizado en cualquier visor).
  - `lamina-test.pdf`: PDF mínimo original.

## Seguir actualizando desde upstream

`develop` queda limpio siguiendo `origin/develop`; el port vive en `local/shield-port`.

```sh
cd ~/apps/laminapdf-reader
git -C external/laminapdf checkout -- .        # descarta el parche del motor antes de actualizar
git fetch origin
git switch develop && git pull --ff-only
git switch local/shield-port && git rebase develop
git submodule update --init --recursive
scripts/apply-engine-patch.sh
cd android && JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 ANDROID_HOME=/usr/lib/android-sdk ./gradlew assembleDebug
```

- Conflictos típicos del rebase: `android/app/build.gradle.kts` (`minSdk`/`abiFilters`),
  `strings.xml` (`app_name`), `core/src/reader.cpp` (`font_dir`).
- Si upstream cambia la zona del motor, `apply-engine-patch.sh` fallará con mensaje claro: regenerar
  `patches/laminapdf-engine-font-fallback.patch` desde `external/laminapdf` (o portarlo a la versión
  nueva del motor; el parche de 0.5.0 está como referencia en `patches/laminapdf-viewer-shield.patch`).
- Si Gradle pide nuevos componentes SDK, ya descarga con la licencia aceptada.
- APKs/archivos nuevos de upstream: guardar en `downloads/` (ignorado por `.gitignore`), o usar
  `*.apk`/`*.aab`/`*.apks`/`*.idsig`, que también están ignorados. Los directorios de build
  (`build/`, `build*/`, `android/app/build/`, `android/.gradle/`, `android/app/.cxx/`, `.kotlin/`)
  ya están ignorados; no ensucian `git status`.

## Limitaciones conocidas

- Pantalla Home del reader: título y texto de ayuda no visibles en tema oscuro del SHIELD (texto oscuro
  sobre fondo negro de `MaterialTheme` por defecto con `Theme.Reader`); es UI upstream, no del port.
  La etiqueta `Laminapdf-reader` sí está en los recursos del APK.
- Mono Bold/Italic se renderizan upright: Android solo trae `DroidSansMono` (una cara).
- El constructor `FontStore`/`lp_context_options` documenta el fallback solo para Android; en escritorio
  sigue usando solo Liberation del directorio configurado.
- Reader usa motor 0.4.1 (pin del submódulo); el parche de fuentes está replicado para 0.4.1
  (`patches/laminapdf-engine-font-fallback.patch`) y 0.5.0 (incluido en
  `patches/laminapdf-viewer-shield.patch`).
- APK debug firmado con la clave debug; para distribuir hace falta configurar release signing.
