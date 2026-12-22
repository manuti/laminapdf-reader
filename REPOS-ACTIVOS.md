# Repositorios activos útiles para LaminaPDF Reader

Fecha de revisión: 2026-12-20.

Criterio: repositorios OSS que participan en `pdf-arena` y que tienen commits recientes o desarrollo activo claro. Se usa el repositorio oficial; en proyectos con repo Android separado se enlaza el Android.

Licencias del proyecto:

- `laminapdf-reader`: MPL-2.0.
- Motor `laminapdf`: MIT.

Antes de reutilizar código, comprobar la licencia del archivo concreto. Las licencias permisivas (MIT, Apache-2.0, BSD) permiten adaptar código manteniendo avisos y atribución; las copyleft (GPL, AGPL) se listan como referencia de ideas, pruebas o algoritmos, salvo que se cumpla su licencia.

## Reutilización compatible o directa (licencias permisivas)

| Repositorio | Lector / proyecto | Último commit | Licencia | Uso para LaminaPDF Reader |
|---|---|---:|---|---|
| https://github.com/SecureCMD/laminapdf | Motor LaminaPDF | 2026-12-19 | MIT | Actualizar el submódulo desde 0.4.1 a 0.5.0 cuando sea posible; fuente principal de mejoras de render, fuentes y API. |
| https://github.com/devruso-php-caca/pdf-arena | Arena de pruebas | 2026-12-20 | MIT | Corpus de PDFs monstruo, hostiles y de conformidad; adaptadores y métricas para detectar regresiones del reader. Incluye los adaptadores internos de El Puntillista, Churro, Anacleto, vibe-pdf y ASSCII. |
| https://pdfium.googlesource.com/pdfium/ | PDFium | 2026-12-18 | BSD-3-Clause | Referencia de parsing, rasterizado, manejo de fuentes y pruebas de robustez/fuzzing. El mirror `chromium/pdfium` está archivado; usar el repo oficial de Googlesource. |
| https://github.com/mozilla/pdf.js | pdf.js | 2026-12-20 | Apache-2.0 | Referencia de parsing, fuentes, texto, anotaciones y casos límite del estándar PDF. |
| https://github.com/anomalyco/darkline | Darkline | 2026-12-20 | Apache-2.0 / MIT | Lector/editor PDF en Rust; útil para arquitectura de renderizado CPU, CLI, pruebas y enfoque de edición. |
| https://github.com/kudedev/centollo-pdf | centollo-pdf | 2026-12-20 | MIT | Motor Rust con Hayro/Vello CPU; ideas de hilos, tiles y descompresión Flate por franjas. |
| https://github.com/WinixRunFun/PDFinitivo | PDFinitivo | 2026-12-20 | MIT | Motor PDF en Rust desde cero; referencia de estructura de parser/render y organización de crates. |
| https://github.com/AlekJulM/BoquitaPDF | BoquitaPDF | 2026-12-20 | MIT | Motor C11 desde cero; ideas de SIMD, JIT nativo y memoria acotada aplicables al núcleo C/C++. |
| https://github.com/DVerdeV/quijote | Quijote | 2026-12-18 | MIT | Motor C11 sobre MuPDF; referencia para geometría subpíxel, patrones anidados, funciones largas y paralelismo. |
| https://github.com/s-counago/galgo | Galgo | 2026-12-18 | MIT | Motor Rust; ideas de DEFLATE paralelo y renderizado por áreas cubiertas. |

## Copyleft: referencia, no copiar código sin cumplir licencia

| Repositorio | Lector / proyecto | Último commit | Licencia | Uso para LaminaPDF Reader |
|---|---|---:|---|---|
| https://github.com/ArtifexSoftware/mupdf | MuPDF | 2026-12-17 | AGPL-3.0 o comercial | Referencia de renderizado, fuentes y fallback de fuentes; base de Quijote, Sioyek y tinta. |
| https://github.com/ArtifexSoftware/ghostpdl | Ghostscript | 2026-12-19 | AGPL-3.0 o comercial | Referencia de intérprete PostScript/PDF y casos límite de parsing. |
| https://gitlab.freedesktop.org/poppler/poppler | Poppler | 2026-12-20 | GPL-2.0 | Librería C++ de renderizado/extracción; referencia de estructura y pruebas. |
| https://github.com/sumatrapdfreader/sumatrapdf | SumatraPDF | 2026-12-20 | GPL-3.0 | Visor y fork de MuPDF; referencia de apertura, índice, medición de páginas y extracción de texto. |
| https://github.com/ahrm/sioyek | Sioyek | 2026-12-20 | GPL-3.0 | Visor con capa Android en el mismo repo; referencia de integración con MuPDF, índice y extracción asíncrona. |
| https://github.com/no0bie/kret-pdf-engine | kret-pdf-engine | 2026-12-19 | AGPL-3.0 | Motor C11; ideas de DEFLATE paralelo, JIT PostScript y streaming con memoria acotada. |
| https://github.com/ivanheral/tinta | tinta | 2026-12-20 | AGPL-3.0 | Visor mínimo Rust + egui sobre MuPDF; referencia de UI ligera y empaquetado. |
| https://github.com/ONLYOFFICE/core | ONLYOFFICE Core | 2026-10-15 | AGPL-3.0 | Motor PDF C++ (`PdfFile`, rasterizador sobre AGG); referencia de rasterizado, aunque su cadencia es más lenta. |
| https://github.com/ArtifexSoftware/mupdf-android-viewer | MuPDF Android Viewer | 2026-09-25 | AGPL-3.0 | Referencia de integración Android/JNI y viewer; actividad más lenta que el núcleo MuPDF. |

## No incluidos

- `ONLYOFFICE/editors-webview-android`: último commit 2026-05-14; es una demo WebView y no tiene actividad reciente.
- `chromium/pdfium` en GitHub: archivado; usar `pdfium.googlesource.com`.
- `PDFKit` (Apple) y `Xpdf 4`: no son OSS.

## Orden sugerido de uso

1. Actualizar `external/laminapdf` y aplicar/adaptar el parche de fallback de fuentes.
2. Pasar el corpus de `pdf-arena` (monstruos, hostiles y conformidad) antes y después de cada cambio.
3. Revisar PDFium y pdf.js para parsing, fuentes y casos límite con licencias permisivas.
4. Revisar BoquitaPDF, Quijote, PDFinitivo, Galgo, centollo-pdf y Darkline para técnicas de renderizado y rendimiento.
5. Usar MuPDF, Ghostscript, Poppler, SumatraPDF, Sioyek, kret-pdf-engine, tinta y ONLYOFFICE solo como referencia mientras no se resuelva su licencia copyleft.
