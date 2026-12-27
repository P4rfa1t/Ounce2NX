#!/usr/bin/env bash
# Builds external/bin/o2n-astc, which shrinks menu pictures for
# tools/host/o2n_pictures.py (docs/usage.md, Menu pictures): our
# tools/host/astc/o2n_astc.cpp with Arm's astc-encoder (Apache-2.0) as a
# library, fetched into external/astcenc-src.
#   scripts/build-astc.sh [--force]
# For Windows and macOS: scripts/windows/env.sh.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=windows/env.sh
. "$ROOT/scripts/windows/env.sh"
# 5.7.1
URL=https://github.com/ARM-software/astc-encoder
COMMIT=0affb51aaf0e0de3a8b038fa32487d59754a1eed
SRC="$ROOT/external/astcenc-src"
OBJ="$ROOT/external/astcenc-obj"
OUT="$ROOT/external/bin/o2n-astc$EXE"
CXX="${CXX:-c++}"

fail() {
    echo "build-astc: $*" >&2
    exit 1
}

command -v git >/dev/null || fail "git is required"
command -v "$CXX" >/dev/null || fail "$CXX is required"
if [ "${1:-}" != --force ] && [ -x "$OUT" ] && [ "$OUT" -nt "$ROOT/tools/host/astc/o2n_astc.cpp" ] &&
   [ "$OUT" -nt "$ROOT/tools/host/astc/bcn.h" ] &&
   [ "$OUT" -nt "$ROOT/tools/host/astc/bcn_write.h" ] &&
   [ "$OUT" -nt "$ROOT/tools/host/astc/pswf.h" ] && [ "$OUT" -nt "$0" ]; then
    echo "build-astc: external/bin/o2n-astc$EXE is up to date"
    exit 0
fi
if [ "$(git -C "$SRC" rev-parse HEAD 2>/dev/null)" != "$COMMIT" ]; then
    echo "build-astc: fetching astc-encoder into external/astcenc-src"
    mkdir -p "$SRC"
    [ -d "$SRC/.git" ] || git -C "$SRC" init --quiet
    git -C "$SRC" fetch --quiet --depth 1 "$URL" "$COMMIT"
    git -C "$SRC" -c advice.detachedHead=false checkout --quiet --force FETCH_HEAD
fi

# One build for every x86-64 computer with SSE4.1, or for NEON. The encoder
# gives the same result with each.
FLAGS=(-std=c++17 -O3 -DNDEBUG -ffp-contract=off -DASTCENC_AVX=0 -DASTCENC_F16C=0 -DASTCENC_SVE=0
       -DASTCENC_RVV=0)
link=()
ARCH="$(uname -m)"
if [ "$O2N_WINDOWS" = 1 ]; then
    ARCH=x86_64
    # Static, so it needs no MinGW DLL.
    link=(-static -s "$(o2n_manifest_obj "$ROOT/external/win-res/o2n-manifest.o")")
fi
case "$ARCH" in
    x86_64|amd64) FLAGS+=(-msse4.1 -mpopcnt -DASTCENC_SSE=41 -DASTCENC_POPCNT=1 -DASTCENC_NEON=0) ;;
    arm64|aarch64) FLAGS+=(-DASTCENC_SSE=0 -DASTCENC_POPCNT=0 -DASTCENC_NEON=1) ;;
    *) fail "no build for $ARCH" ;;
esac
mkdir -p "$OBJ" "$ROOT/external/bin"
jobs=()
objs=()
for f in "$SRC"/Source/astcenc_*.cpp; do
    n="$(basename "$f" .cpp)"
    case "$n" in astcenc_diagnostic_trace) continue ;; esac
    "$CXX" "${FLAGS[@]}" -c "$f" -o "$OBJ/$n.o" &
    jobs+=($!)
    objs+=("$OBJ/$n.o")
done
for j in "${jobs[@]}"; do
    wait "$j" || fail "astc-encoder was not built"
done
"$CXX" "${FLAGS[@]}" -Wall -Wextra -I"$SRC/Source" "$ROOT/tools/host/astc/o2n_astc.cpp" "${objs[@]}" \
    -o "$OUT.tmp" -pthread ${link[@]+"${link[@]}"}
o2n_sign "$OUT.tmp"
mv "$OUT.tmp" "$OUT"
echo "build-astc: external/bin/o2n-astc$EXE"
