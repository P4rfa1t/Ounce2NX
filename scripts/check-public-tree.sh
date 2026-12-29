#!/usr/bin/env bash
# Reject private data, local paths and oversized/game files from the public
# tree. Works with or without a git repository.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

violations=0
fail() {
    echo "public-tree: $*" >&2
    violations=$((violations + 1))
}

TMP=$(mktemp -d)
trap 'rm -rf -- "${TMP:?}"' EXIT
py=python3
case "$OSTYPE" in msys*|cygwin*) py=python ;; esac
MAIN="$ROOT"
# A container checkout can be owned by the runner's host UID.
repo_git=(git -c "safe.directory=$ROOT")
if [[ ${1:-} == --cached ]]; then
    "${repo_git[@]}" ls-files -z --cached > "$TMP/files"
elif "${repo_git[@]}" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    "${repo_git[@]}" ls-files -z --cached --others --exclude-standard > "$TMP/files"
else
    [[ ! -e .git ]] || exit 1
    find . -type f ! -path './.git/*' ! -path './.venv/*' ! -path './build/*' \
        ! -path './data/*' ! -path './external/*' ! -path './private/*' \
        ! -path './app/build/*' ! -path './games/*/local.ini' \
        ! -path './games/*/copied.json' ! -path './.env' -print0 > "$TMP/files"
fi
if [[ -e .git ]]; then
    common=$("${repo_git[@]}" rev-parse --path-format=absolute --git-common-dir)
    MAIN=$(dirname "$common")
fi

# --- path rules ------------------------------------------------------------
while IFS= read -r -d '' f; do
    f=${f#./}
    case "$f" in
        .env|private/*|data/*|external/*)
            fail "private file is tracked: $f" ;;
        *.nsp|*.nup|*.nca|*.xci|*.kip|*.romfs|*.exefs|*.tik|*.sav|*.save|*.cnmt|*.nro|*.nvn2)
            fail "game/package file is tracked: $f" ;;
        prod.keys|title.keys|dev.keys|keys.dat|keys.txt|keys.ini|*.keys)
            fail "key file is tracked: $f" ;;
        games/*/local.ini|games/*/copied.json)
            fail "a profile's local paths are tracked: $f" ;;
        games/*.jpg|games/*.jpeg|games/*.png|games/*.bmp|games/*.webp)
            fail "game art is tracked: $f" ;;
    esac
    # Frame generation's network: LSFG3's weights and Lossless Scaling's own
    # files, under any case, and any SPIR-V or Direct3D bytecode (the DLL's
    # shaders are SPIR-V in older builds and DXBC from Lossless Scaling 3.3
    # on; Ounce2NX builds neither). Each player makes the network from their
    # own Lossless.dll (third_party/limitlessnx/tools/lsfg_convert.py).
    shopt -s nocasematch
    case "$f" in
        *__[qp]_*.glsl|*__[qp]_*.dksh|*.spv|*.dxbc|*.cso|*lref_*|weights/quality.bin|\
        weights/perf.bin|*/weights/quality.bin|*/weights/perf.bin|*limitlessnx-network*|\
        lossless.dll|*/lossless.dll)
            fail "frame generation's network or Lossless Scaling's files are in the tree: $f" ;;
        *.pack)
            fail "a pack (shader pack or network pack) is in the tree: $f" ;;
    esac
    shopt -u nocasematch
done < "$TMP/files"

"$py" -I scripts/check-public-content.py "$MAIN" "${1:-}" < "$TMP/files"

if [ "$violations" -ne 0 ]; then
    echo "public-tree: $violations violation(s); refusing to publish." >&2
    exit 1
fi
echo "public-tree: clean"
