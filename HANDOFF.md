# Handoff — port de LaminaPDF reader al SHIELD (Android 8.1 / API 27 / armeabi-v7a)

Fecha: 2026-12-23
Dispositivo de pruebas: NVIDIA SHIELD Tablet K1, serial `0420617017394008e11d` (API 27, `armeabi-v7a`, GLES 3.2).

## Estado 2026-12-23: vuelta a la UI simple (1728098) + fix del issue #29

- Rama activa `local/shield-port` = UI simple de ayer (`1728098`, motor 0.5.0, app `com.laminapdf.reader`,
  label **Laminapdf-reader**) + fix del issue #29.
- El trabajo de sincronización con upstream 0.6.0 (issue #30, 5 commits sobre `f4179a1`, UI upstream en
  scroll continuo, app `com.securecmd.laminapdf.reader`) queda archivado en la rama
  `local/shield-port-0.6.0` (commit `642e197`), por si se quiere retomar.
- Se desinstaló `com.securecmd.laminapdf.reader` del SHIELD: queda una sola app, la de UI simple.
- En el SHIELD los recientes de la app vieja apuntan a copias de EMA/SE/GECE en
  `/sdcard/Android/data/com.laminapdf.reader/files/` (mismo contenido que Descargas; se hicieron para
  probar sin copiar PDFs privados al portátil). No se borraron para no romper los recientes.

## Issue #29 — PDF grande que no abre tras otros documentos (32 bits)

Síntomas: abrir EMA (373,2 MiB, 4961 páginas) tras GECE y SE en el mismo proceso devolvía `status 2`
(`LPR_ERR_IO`) y «This file can't be opened.».

Causa: `mapFd()`/`mapFile()` mapeaban el PDF entero con `mmap()`. Tras abrir otros documentos, la
fragmentación del espacio virtual de 32 bits dejaba el mayor hueco contiguo por debajo de 373 MiB y
`mmap()` fallaba con `ENOMEM`; el motor lo reportaba como error de E/S.

Solución (`patches/laminapdf-engine-mmap-arena.patch`, parche #8 de la pila):

- Ventana de dirección virtual reservada una vez en `core/io/byte_source.cpp` (`mappingArena()`):
  `PROT_NONE`, anónima, `MAP_NORESERVE` (solo VA, sin memoria), del mayor tamaño que quepa (prueba de
  1 GiB hacia abajo en pasos de 8 MiB; en el SHIELD reserva ~436 MiB; ART ya reserva ~1 GiB de su
  espacio principal). Los ficheros se mapean dentro con `MAP_FIXED` y, al cerrarse, se sustituyen por
  páginas anónimas `PROT_NONE` para mantener la ventana reservada. Si la ventana no existe, está llena
  o el fichero no cabe, se cae al `mmap()` normal.
- `mapFd()`/`mapFile()` reciben `bool* outOfMemory`: `ENOMEM`/`EAGAIN` (o tamaño > `SIZE_MAX` en 32
  bits) se marcan como falta de memoria. En `lp_document_open_fd`/`lp_document_open_file`
  (`capi/laminapdf.cpp`) se devuelve `LP_ERR_MEMORY` en vez de `LP_ERR_IO`; `LPR_ERR_MEMORY` (5) llega
  a la UI.
- Reader: `NativeCanvas.STATUS_MEMORY = 5`; `MainActivity` muestra el mensaje específico
  `This file is too large to open on this device.` (`R.string.open_too_large`) en vez del genérico.
- Afecta a Linux no-Apple (incluido Android 32/64 bits); macOS/Windows mantienen su código (Windows
  marca también falta de memoria si falla `MapViewOfFile`).

### Verificación (2026-12-23)

- Host x86_64: `cmake --preset release && cmake --build --preset release --parallel &&
  ctest --preset release` → `lpr_tests` 1/1 OK (0,14 s; el código de arena también corre en Linux
  x86_64).
- Android: `gradlew assembleDebug` → `BUILD SUCCESSFUL`; `aapt2`:
  `package com.laminapdf.reader`, label `Laminapdf-reader`, `minSdk 27`, `targetSdk 36`, ABIs
  `arm64-v8a` y `armeabi-v7a`. `adb install -r` → `Success` (misma firma, datos/recientes conservados).
- SHIELD, secuencia en el mismo proceso (`am start ... --es path` sobre la misma actividad singleTop):
  GECE `status 0`, 42 tiles, primer tile 5232 ms; SE `status 0`, página 1913, primer tile 877 ms;
  **EMA `status 0`, 4961 páginas, página 3270, 87 tiles, primer tile 1779 ms**, mismo pid; sin
  `FATAL`/`ANR`. Ventana reservada observada en `/proc/<pid>/maps`: 436,1 MiB `PROT_NONE`.
  Capturas: `/sdcard/Download/laminapdf-fix29/seq1-gece.png`, `seq2-se.png`, `seq3-ema.png`.
- Fichero imposible de mapear: `too_large.pdf` sparse de 900 MiB en el directorio de la app en el
  SHIELD → `status 5`, mensaje «This file is too large to open on this device.»
  (`too_large_msg.png`); el fichero se borró tras la prueba.
- PDF pequeño tras el error: `lamina-test-families.pdf` abre `status 0`, primer tile 271 ms, 13 tiles
  (`small_families.png`).
- UI: la captura de EMA muestra la UI simple de ayer (doble página, modo noche, zoom 1,00, overlay).

## Entorno de compilación (esta máquina)

- `JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64`.
- SDK Android: `/usr/lib/android-sdk` (`minSdk 27`; NDK `30.0.16248370`, `platforms/android-37.2`,
  `cmake/4.1.2`, build-tools 36.0.0).
- Reader: Gradle wrapper 9.9.4, AGP 9.5.3, compileSdk 37.

## Repos y ramas

| Ruta | Contenido |
|---|---|
| `~/apps/laminapdf-reader` | Este repo (rama activa `local/shield-port`, UI simple + fix #29). `develop` = `origin/develop` (`f4179a1`). `local/shield-port-0.6.0` = `642e197`, sync con motor 0.6.0 y UI upstream |

## Pila de parches del motor (rama `local/shield-port`)

Submódulo `external/laminapdf` en `abe0a1b` (motor 0.5.0) + 8 parches aplicados por
`scripts/apply-engine-patch.sh` (idempotente):

1. `laminapdf-engine-font-fallback.patch`: fallback a fuentes del sistema Android.
2. `laminapdf-engine-segments-progress.patch`: fast path de trazos de 2 puntos + callback de progreso.
3. `laminapdf-engine-ps-nested-ifelse.patch`: `if/ifelse` anidados de PostScript terminan.
4. `laminapdf-engine-armv7-neon.patch`: kernels NEON ARMv7 (blend4, blends opacos, prefix16).
5. `laminapdf-engine-jpx-android-threads.patch`: 2 workers OpenJPEG por imagen en Android 4+ núcleos.
6. `laminapdf-engine-contents-parallel-inflate.patch`: inflate en paralelo de contents ≥4 MiB.
7. `laminapdf-engine-cancel-opposite-edges.patch`: cancelación de aristas opuestas (MIT BoquitaPDF).
8. `laminapdf-engine-mmap-arena.patch`: ventana virtual para mapear ficheros + `LP_ERR_MEMORY` (issue #29).

`laminapdf-engine-glyph-coverage-cache.patch` sigue **fuera** de la pila: corrompía texto en PDFs reales
(#14); versión rediseñada pendiente de adaptar/revisar (#40).

El submódulo queda **modificado en el working tree** tras aplicar la pila. Antes de hacer
`git submodule update` tras actualizar upstream: `git -C external/laminapdf reset --hard <pin>` y luego
ejecutar `scripts/apply-engine-patch.sh`.

## Comandos

### Host

```sh
cd ~/apps/laminapdf-reader
cmake --preset release && cmake --build --preset release --parallel && ctest --preset release
```

### Android + SHIELD

```sh
cd ~/apps/laminapdf-reader
sh scripts/apply-engine-patch.sh
cd android
JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64 ANDROID_HOME=/usr/lib/android-sdk ./gradlew assembleDebug
adb -s 0420617017394008e11d install -r app/build/outputs/apk/debug/app-debug.apk
```

Abrir un PDF en debug (extra `path`, solo `BuildConfig.DEBUG`):

```sh
adb -s 0420617017394008e11d shell am start -W \
  -n com.laminapdf.reader/.MainActivity \
  --es path "/sdcard/Android/data/com.laminapdf.reader/files/lamina-test-families.pdf"
```

En release/normal: botón **Open file** (SAF) o `ACTION_VIEW` con un `content://` PDF.

## Limitaciones conocidas

- La UI simple (1728098) es la base antigua del fork con motor 0.5.0; el sync con 0.6.0 queda en
  `local/shield-port-0.6.0`. Si se vuelve a 0.6.0, hay que portar allí el parche `mmap-arena` y el
  mensaje `open_too_large`.
- `glyph-coverage-cache` no se aplica (#40).
- APK debug firmado con clave debug; para distribuir hace falta configurar release signing.
