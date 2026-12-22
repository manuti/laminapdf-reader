#!/bin/sh
# Apply the reader's engine patches to external/laminapdf (the pinned engine checkout).
# Patches are applied in order; a later patch may touch lines of an earlier one, so idempotence is
# checked as a stack (HEAD + every patch) in a scratch worktree instead of reversing each patch.
# Usage: sh scripts/apply-engine-patch.sh
# 1. font-fallback.patch: Android system font fallbacks for non-embedded fonts.
# 2. segments-progress.patch: 2-point segment stroke fast path and page load progress callback.
# 3. ps-nested-ifelse.patch: nested PostScript if/ifelse procedures terminate (upstream issue #15).
# 4. armv7-neon.patch: rasterizer SIMD kernels (blend4, opaque blends, prefix16) on ARMv7 NEON.
# 5. jpx-android-threads.patch: two OpenJPEG workers per image on 4+ core Android devices.
# 6. contents-parallel-inflate.patch: inflate 4 MiB+ content streams on up to 3 workers.
# 7. cancel-opposite-edges.patch: cancel bit-identical opposite edges in dense fills.
# 8. mmap-arena.patch: reserved virtual-address window for file mappings and LP_ERR_MEMORY on map failure.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
sub="$root/external/laminapdf"
patches="$root/patches/laminapdf-engine-font-fallback.patch \
$root/patches/laminapdf-engine-segments-progress.patch \
$root/patches/laminapdf-engine-ps-nested-ifelse.patch \
$root/patches/laminapdf-engine-armv7-neon.patch \
$root/patches/laminapdf-engine-jpx-android-threads.patch \
$root/patches/laminapdf-engine-contents-parallel-inflate.patch \
$root/patches/laminapdf-engine-cancel-opposite-edges.patch \
$root/patches/laminapdf-engine-mmap-arena.patch"

# Clean checkout: apply each patch in order (first run after cloning).
if git -C "$sub" diff --quiet --ignore-submodules -- . &&
   [ -z "$(git -C "$sub" ls-files --others --exclude-standard)" ]; then
  for patch in $patches; do
    name=$(basename "$patch")
    if ! git -C "$sub" apply "$patch"; then
      echo "$name: does not apply cleanly (external/laminapdf changed?); refresh patches/$name" >&2
      exit 1
    fi
    echo "$name: applied"
  done
  exit 0
fi

# Dirty checkout: it must already be exactly HEAD + all patches.
tmp=$(mktemp -d)
cleanup() { git -C "$sub" worktree remove --force "$tmp" >/dev/null 2>&1 || rm -rf "$tmp"; }
trap cleanup EXIT
git -C "$sub" worktree add --detach "$tmp" HEAD >/dev/null 2>&1
for patch in $patches; do
  name=$(basename "$patch")
  if ! git -C "$tmp" apply "$patch" 2>/dev/null; then
    echo "$name: does not apply cleanly (external/laminapdf changed?); refresh patches/$name" >&2
    exit 1
  fi
done
# Every file the stack touches must match the working checkout, and nothing else may differ.
files=$( (git -C "$tmp" diff --name-only; git -C "$sub" diff --name-only) | sort -u )
for f in $files; do
  if ! cmp -s "$tmp/$f" "$sub/$f"; then
    echo "external/laminapdf differs from HEAD + patches in $f; refresh the patches or clean the submodule" >&2
    exit 1
  fi
done
for patch in $patches; do
  echo "$(basename "$patch"): already applied"
done
