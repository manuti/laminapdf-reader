# AGENTS.md — LaminaPDF Reader

## Propiedad de repositorios y flujo de contribución (regla obligatoria)

- La cuenta `manuti` **no es propietaria de `SecureCMD`** y no tiene permisos de escritura,
  administración ni maintain en `SecureCMD/laminapdf-reader` ni `SecureCMD/laminapdf` (solo lectura
  y propuesta de pull requests).
- Todo el desarrollo, ramas, commits, issues, pull requests y merges de este proyecto se hacen
  **solo en los repositorios de `manuti`**:
  - `manuti/laminapdf-reader` (lector; remoto `fork`)
  - `manuti/laminapdf` (motor)
- Los repositorios `SecureCMD/*` son **upstream de solo lectura**:
  - Se permite proponer un PR desde una rama del fork `manuti` hacia `develop` de `SecureCMD/*`
    únicamente cuando el usuario lo pida explícitamente; el propietario es quien lo revisa y lo
    mergea.
  - No hacer push directo, no crear issues, no comentar ni cerrar issues/PRs y no intentar
    `gh pr merge` en `SecureCMD/*`. Si se pide un merge allí, indicar que requiere permisos del
    propietario y no buscar rodeos.
- Remotos actuales: `origin` = `SecureCMD/...` (solo lectura), `fork` = `manuti/...` (escritura).
