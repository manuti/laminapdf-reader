# PR armeabi-v7a — guía para el propietario / agente

La rama limpia ya está creada en este repo:

- Rama: `feature/armeabi-v7a` (2 commits sobre `develop`, sin handoff ni testdata)
  - `76bd96b` — Android: allow API 27 and armeabi-v7a builds
  - `d561722` — Set Android system font directory for non-embedded fonts
- Descripción lista para `gh pr create`: `PR-armeabi-v7a.md`
- Patch portable (si se aplica en otra copia): `patches/pr-armeabi-v7a.patch`
  (`git am`).

## Empujar y abrir el PR desde esta máquina

```sh
cd ~/apps/laminapdf-reader
git push origin feature/armeabi-v7a
gh pr create --repo SecureCMD/laminapdf-reader \
  --base develop --head feature/armeabi-v7a \
  --title "Android: allow API 27 and armeabi-v7a builds" \
  --body-file PR-armeabi-v7a.md
```

Si se parte de otro clon del repo:

```sh
git am /ruta/a/patches/pr-armeabi-v7a.patch
git push origin HEAD:feature/armeabi-v7a
```

## Dependencia opcional del motor

El PR del reader fija `minSdk`/`armeabi-v7a` y `font_dir="/system/fonts"`.
Para que las fuentes no embebidas se dibujen en Android hace falta también el
fallback de nombres de fuente en el motor (Roboto/NotoSerif/DroidSansMono):

- parche: `patches/laminapdf-engine-font-fallback.patch` en este mismo repo
  (rama `local/shield-port`), contra `external/laminapdf` `061e640` (0.4.1);
- alternativa: llevar el fallback a `SecureCMD/laminapdf` y actualizar el pin
  del submódulo en un PR posterior.

Notas:
- El cambio de etiqueta local `Laminapdf-reader` **no** está en este PR
  (solo en `local/shield-port` para distinguir la app instalada del visor).
- El repo `~/apps/laminapdf` fue eliminado; el parche del visor/motor 0.5.0
  queda archivado en `patches/laminapdf-viewer-shield.patch`.
