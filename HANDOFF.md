# Handoff — port de LaminaPDF reader al SHIELD (Android 8.1 / API 27 / armeabi-v7a)

Fecha: 2026-12-23
Dispositivo de pruebas: NVIDIA SHIELD Tablet K1, serial `0420617017394008e11d` (API 27, `armeabi-v7a`, GLES 3.2).

Repos implicados:

| Ruta | Contenido | Estado |
|---|---|---|
| `~/apps/laminapdf-reader` | Este repo. `develop` = `origin/develop` (`f4179a1`, 2026-12-22) + puerto local en `local/shield-port` | **Autosuficiente**: motor en `external/laminapdf` (pin `bd6245a`, v0.6.0), parches, testdata y handoff dentro del repo. `local/shield-port` = `f4179a1` + commits del port; `develop` limpio para seguir tirando de upstream |
| `~/apps/laminapdf` | (Eliminado el 2026-12-20) Motor 0.5.0 + visor SDL3 de referencia | **Ya borrado**. El archivo histórico del visor + motor 0.5.0 está en `patches/laminapdf-viewer-shield.patch` |

> **Independencia**: para compilar/testear el reader no se usa nada de `~/apps/laminapdf`; solo este repo
> (incluido el submódulo `external/laminapdf`), el JDK 17, el SDK Android y CMake/Ninja/Gradle instalados
> en el sistema. `testdata/` guarda los PDFs y capturas usados en la verificación.

## Estado tras la sincronización con develop (2026-12-23)

- `local/shield-port` está sobre `f4179a1` (upstream develop, 2026-12-22) con 4 commits del port:
  1. build SHIELD: `minSdk 27`, `arm64-v8a` + `armeabi-v7a`, NEON, `app_name`, fallback `font_dir`;
  2. artefactos del port: pila de parches, `scripts/apply-engine-patch.sh`, `HANDOFF.md`, `README.md`,
     `PR-armeabi-v7a*.md`, `REPOS-ACTIVOS.md`, `testdata/`;
  3. pila de parches regenerada contra el motor 0.6.0 (y `ps-nested-ifelse` retirado);
  4. deltas de lectura sobre la estructura upstream: diálogo de contraseña, placeholder/progreso de carga
     de página (incluye `load_percent` en `lpr_canvas_stats` vía `lp_view_stats`) y caché de páginas en
     disco keyed por hash del código del motor (`ENGINE_HASH`).
- Submódulo: `external/laminapdf` pin `bd6245a` (tag `v0.6.0`), igual que el reader upstream.
- Lo que el fork reimplementaba y upstream ya cubre se tomó del lado upstream (se descartan las copias
  locales): búsqueda con opciones, biblioteca de recientes y miniaturas, temas claro/oscuro y páginas
  noche/sepia, layouts (dos páginas, continuo, RTL), tinta/capas/comentarios/selección/enlaces, caché de
  disco de páginas, panel de desarrollo. También se retiraron las funciones exclusivas del fork que no
  entran en la estructura upstream: marcadores, pantalla de ajustes generales, barra flotante de lectura,
  modo paginado en LCD y atenuación por documento. La pila de parches del motor y el port SHIELD siguen.

## Resultado

- APK del reader: `android/app/build/outputs/apk/debug/app-debug.apk`.
  - `applicationId = com.securecmd.laminapdf.reader` (identidad de tienda de upstream; el viejo paquete
    `com.laminapdf.reader` de builds anteriores del port puede quedar instalado en el SHIELD sin uso),
    label **Laminapdf-reader**.
  - `minSdk 27`, `targetSdk 36`, `versionName 0.1.0`.
  - ABIs: `arm64-v8a` y `armeabi-v7a` (`liblpr_jni.so`, NEON en v7a); en el SHIELD instala/ejecuta
    `armeabi-v7a`.
  - Actividad a lanzar en debug: `com.securecmd.laminapdf.reader/com.laminapdf.reader.MainActivity`.
- Instalado con `adb install -r` → `Success`; abre PDFs, renderiza fuentes no embebidas (Liberation
  empaquetadas en assets por Gradle, con fallback a `/system/fonts`), contraseñas y no hay crashes en
  logcat.

## Entorno de compilación (esta máquina)

- `JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64`.
- SDK Android: `/usr/lib/android-sdk` (`minSdk 27`; NDK `30.0.16248370`, `platforms/android-37.2`,
  `cmake/4.1.2`; build-tools 36.0.0 disponibles; el lector upstream no descarga build-tools 37 aquí).
- Reader: Gradle wrapper 9.9.4, AGP 9.5.3, compileSdk 37.
- Gradle descarga en `android/app/build/fonts` la tarball de Liberation 2.1.5 (SHA-256 comprobado) y la
  empaqueta en `assets/fonts/`; `NativeCanvas.useFonts()` las copia una vez a `noBackupFilesDir/fonts`
  y fija `font_dir`. El parche de fallback del motor sigue aplicado para cuando no hay Liberation.

## Archivos locales añadidos (rama `local/shield-port`)

- `HANDOFF.md` — este documento.
- `README.md` — portada del fork con la sección SHIELD y la pila de parches actual.
- `scripts/apply-engine-patch.sh` — aplica la pila de 6 parches al submódulo (idempotente).
- `patches/`:
  - `laminapdf-engine-font-fallback.patch` — fallback a fuentes del sistema Android.
  - `laminapdf-engine-segments-progress.patch` — fast path de trazos de 2 puntos + callback de progreso
    (`lp_load_options.progress`, `ContentChain` y `ParallelLexer`, y `lp_view_stats.load_percent`).
  - `laminapdf-engine-armv7-neon.patch` — kernels NEON ARMv7 (blend4, blends opacos, prefix16).
  - `laminapdf-engine-jpx-android-threads.patch` — 2 workers OpenJPEG por imagen en Android 4+ núcleos.
  - `laminapdf-engine-contents-parallel-inflate.patch` — inflate en paralelo de contents ≥4 MiB.
  - `laminapdf-engine-cancel-opposite-edges.patch` — cancelación de aristas opuestas (MIT BoquitaPDF).
  - `laminapdf-engine-glyph-coverage-cache.patch` — **fuera de la pila** (corrompía texto en PDFs reales,
    issue #14); versión rediseñada para 0.5.0, pendiente de adaptar a 0.6.0 (issue #11).
  - `laminapdf-viewer-shield.patch` — archivo histórico del visor SDL3 + motor 0.5.0.
  - `pr-armeabi-v7a.patch` — archivo histórico del PR #1 (cerrado sin merge).
- `PR-armeabi-v7a.md`, `PR-armeabi-v7a-push.md`, `REPOS-ACTIVOS.md` — notas históricas del port.
- `testdata/pdfs/` — PDFs de prueba (familias sin embeber, estilos, embebido, mínimo, cifrado,
  ps-nested-ifelse).
- `testdata/screenshots/` — capturas de verificación previas del SHIELD (incluye visor histórico).

## Cambios del port (rama `local/shield-port` sobre `f4179a1`)

### Reader

- `android/app/build.gradle.kts`
  - `minSdk = 27` (upstream 28).
  - `ndk { abiFilters += listOf("arm64-v8a", "armeabi-v7a") }` (upstream solo arm64).
  - `externalNativeBuild.cmake.arguments += "-DANDROID_ARM_NEON=ON"`.
  - `ENGINE_HASH`: SHA-256 de las fuentes del motor (con parches aplicados) expuesto como
    `BuildConfig.ENGINE_HASH`; se usa como subdirectorio de la caché de páginas
    (`cache/pages/<hash>/`) para no reutilizar tiles de otro rasterizador.
- `android/app/src/main/cpp/CMakeLists.txt`: `-mfpu=neon` para `ANDROID_ABI=armeabi-v7a`.
- `android/app/src/main/res/values/strings.xml`: `app_name` = `Laminapdf-reader`; cadenas del diálogo de
  contraseña y del placeholder de carga.
- `core/src/reader.cpp` (`lpr_core_create_with`): si no se pasa `options->font_dir` y es Android,
  `o.font_dir = "/system/fonts"` como fallback.
- `android/app/src/main/java/.../MainActivity.kt`: diálogo de contraseña con reintento
  (`NativeCanvas.open(fd, password)`), placeholder "Rendering page… N/M · P%" hasta que hay un tile
  presentado (`tiles_cached > 0 && presents > 0`), log `first tile: X ms after open`, y
  `pageCacheDir()` con hash del motor.
- `android/app/src/main/java/.../NativeCanvas.kt`: `open(fd, password)`; `STATS_SIZE = 20` (índice 19 =
  `load_percent`).
- `android/app/src/main/cpp/reader_jni.cpp`: `nativeOpenFd` con contraseña; `nativeStats` añade
  `load_percent`.
- `canvas/include/laminapdf_reader/canvas.h`, `canvas/src/canvas.cpp`: `lpr_canvas_stats.load_percent`
  tomado de `lp_view_stats.load_percent`.

### Motor y pila de parches

- Pin `external/laminapdf` = `bd6245a` (v0.6.0). La pila aplicada son 6 parches (ver arriba).
  - `ps-nested-ifelse` retirado: 0.6.0 ya incluye la reubicación de saltos (`for (auto& pr : procs)
    append(pr);` en `core/function/function.cpp`). Verificado con `testdata/pdfs/ps-nested-ifelse.pdf`:
    `lamina-render` termina (interpret 4.5 ms, exit 0).
  - `segments-progress` regenerado: los dos hunks de `ContentChain` que no aplicaban en 0.6.0 se
    reaplicaron a mano; se añadió progreso al `ParallelLexer` (parlex de 0.6.0) y a `lp_view`
    (`lp_view_stats.load_percent`) para que el progreso funcione en páginas enormes con 4+ núcleos.
- El submódulo queda **modificado en el working tree** tras aplicar la pila. Antes de hacer
  `git submodule update` tras actualizar upstream: `git -C external/laminapdf checkout -- .` y luego
  volver a ejecutar `scripts/apply-engine-patch.sh`.
- Fallback de fuentes (`font-fallback`): `core/font/font.cpp` (`substituteFileNames` / `substituteData`),
  `core/font/font.h`, `include/laminapdf/laminapdf.h`. Cadena cuando falta el `Liberation*.ttf` en
  `font_dir`:

| Fuente pedida | Alternativas en orden |
|---|---|
| `LiberationSans-<estilo>` | `Roboto-<estilo>`, y en Regular/Bold además `DroidSans` / `DroidSans-Bold` |
| `LiberationSerif-<estilo>` | `NotoSerif-<estilo>`, `DroidSerif-<estilo>` |
| `LiberationMono-*` | `DroidSansMono` |

  La mejora de 0.6.0 (estirar la sustituta al ancho de avance del PDF) se conserva al regenerar el parche.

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
adb -s 0420617017394008e11d shell mkdir -p /sdcard/Android/data/com.securecmd.laminapdf.reader/files
adb -s 0420617017394008e11d push testdata/pdfs/lamina-test-families.pdf \
  /sdcard/Android/data/com.securecmd.laminapdf.reader/files/
adb -s 0420617017394008e11d shell am start \
  -n com.securecmd.laminapdf.reader/com.laminapdf.reader.MainActivity \
  --es path "/sdcard/Android/data/com.securecmd.laminapdf.reader/files/lamina-test-families.pdf"
```

En release/debug normal: botón **Open file** (SAF) o `ACTION_VIEW` con un `content://`/`file://` PDF.

### Tests host del reader

```sh
cd ~/apps/laminapdf-reader
cmake --preset release && cmake --build --preset release --parallel && ctest --preset release
```

Verificado el 2026-12-23 sobre 0.6.0 + pila de 6 parches: build OK, `ctest` 1/1 (`lpr_tests` 3,9 s).

## Verificación realizada (2026-12-23)

- Host: `lpr_tests` 1/1 (3,9 s); `lamina-render` de `ps-nested-ifelse.pdf` termina con 0.6.0 sin parche
  (exit 0); `lamina-render` de `lamina-test-families.pdf` OK (538 glifos, fuentes fallback).
- Android: `assembleDebug` → `BUILD SUCCESSFUL` (5m43s, nativo para `arm64-v8a` y `armeabi-v7a` con
  `-mfpu=neon`). `aapt2 dump badging`: `package com.securecmd.laminapdf.reader`, `minSdkVersion:'27'`,
  `targetSdkVersion:'36'`, `application-label:'Laminapdf-reader'`,
  `native-code: 'arm64-v8a' 'armeabi-v7a'`.
- SHIELD (`0420617017394008e11d`, `adb install -r` → `Success`):
  - `lamina-test-families.pdf`: `open ... status 0, 1 pages`; primer tile 541 ms; 31 tiles;
    render 10,7 ms/tile; serif Regular/Bold/Italic/BoldItalic y mono Regular/Bold correctos; sin
    `FATAL`/`ANR`.
  - GECE `downloads/GECE_SSAA_Helipuerto-Radioelectricas.pdf`: `open ... status 0, 2 pages`; primer tile
    516 ms (preview de `lp_view`); 32 tiles; 674,7 ms/tile; todos los tiles ~12,3 s tras el open; sin
    `FATAL`/`ANR`. Rotación a retrato y vuelta: la página se reorganiza y los tiles siguen a su página
    (fix reader-side de upstream); capturas correctas.
  - Línea base 0.5.0 (issue 30, antes del sync): primer tile 4928 ms, 653 ms/tile, 42 tiles, 12,2 s
    totales. Mejora principal del sync: primer tile casi inmediato gracias al preview de 0.6.0; el coste
    total de renderizar la página es similar.
  - Logs y capturas en `downloads/sync-0.6.0/` y `downloads/baseline-0.5.0/` (ignorados por git).

## Seguir actualizando desde upstream

`develop` queda limpio siguiendo `origin/develop`; el port vive en `local/shield-port` (upstream base +
commits del port; las funcionalidades que upstream vaya incorporando se resuelven del lado upstream).

```sh
cd ~/apps/laminapdf-reader
git -C external/laminapdf checkout -- .        # descarta los parches del motor antes de actualizar
git fetch origin
git switch develop && git pull --ff-only
git switch local/shield-port && git rebase develop
git submodule update --init --recursive
scripts/apply-engine-patch.sh                  # aplica la pila; si falla, regenerar los parches
cd android && JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 ANDROID_HOME=/usr/lib/android-sdk ./gradlew assembleDebug
```

- Conflictos típicos del rebase: `android/app/build.gradle.kts` (`minSdk`/`abiFilters`/NEON/`ENGINE_HASH`),
  `strings.xml` (`app_name` y cadenas del port), `core/src/reader.cpp` (`font_dir`),
  `MainActivity.kt`/`NativeCanvas.kt`/`reader_jni.cpp` (contraseña y placeholder), `canvas.h`/`canvas.cpp`
  (`load_percent`), `scripts/apply-engine-patch.sh`.
- Regla en el rebase: cambios SHIELD del puerto para lo del port; el resto, del lado upstream. Si una
  función del fork ya existe en upstream (búsqueda, biblioteca, temas, layouts, caché), se queda la de
  upstream.
- Si upstream cambia la zona del motor, `apply-engine-patch.sh` fallará con mensaje claro: regenerar los
  parches afectados desde `external/laminapdf` (aplicar los anteriores, resolver rejects, exportar con
  `git diff` entre dos commits temporales del submódulo) y volver a resetear el submódulo a limpio.
- `laminapdf-engine-glyph-coverage-cache.patch` está fuera de la pila: hay que adaptarlo a 0.6.0 y
  evaluarlo (issue #11) antes de volver a incluirlo.
- Si Gradle pide nuevos componentes SDK, ya descarga con la licencia aceptada.
- APKs/archivos nuevos de upstream: guardar en `downloads/` (ignorado por `.gitignore`), o usar
  `*.apk`/`*.aab`/`*.apks`/`*.idsig`, que también están ignorados. Los directorios de build
  (`build/`, `build*/`, `android/app/build/`, `android/.gradle/`, `android/app/.cxx/`, `.kotlin/`)
  ya están ignorados; no ensucian `git status`.

## Limitaciones conocidas

- La pila local son 6 parches; `laminapdf-engine-armv7-neon.patch` y
  `laminapdf-engine-jpx-android-threads.patch` quedarán obsoletos cuando se adopte
  `feature/contrib-0.6` de SecureCMD/laminapdf (issue #31); `contents-parallel-inflate` está a evaluación
  (issue #39); `segments-fastpath` tiene gate de fidelidad (issue #37).
- `laminapdf-engine-glyph-coverage-cache.patch` no se aplica; texto en páginas densas se re-rasteriza por
  tile hasta que se consolide la versión rediseñada (issue #40).
- Las funciones exclusivas del fork que no pasaron al sync (marcadores, ajustes generales, barra flotante
  de lectura, paginado en LCD) no están en la app actual; si se quieren de vuelta, hay que reaplicarlas
  sobre la estructura upstream (no están en la pila de issues actual).
- Mono Bold/Italic con el fallback del sistema se renderizan upright; con las Liberation empaquetadas en
  assets se renderizan correctamente.
- APK debug firmado con la clave debug; para distribuir hace falta configurar release signing
  (`LAMINA_SIGNING`).
