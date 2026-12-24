#!/usr/bin/env bash
# Build npdmtool and nacptool (switchbrew's switch-tools, ISC) into
# external/bin/, from a pinned release. Linux takes devkitPro's
# (/opt/devkitpro/tools/bin); this is for Windows and macOS, where the
# release's toolkit carries its own (scripts/build-toolkit.py takes
# external/bin's first). Built from the release devkitPro packages, they write the same
# files as devkitPro's. Needs git, autoconf, automake, pkg-config, make and a
# C compiler.
set -euo pipefail
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) exec bash "$(dirname "$0")/build-switch-tools-msys.sh" "$@" ;;
esac

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
# shellcheck source=windows/env.sh
. "$ROOT/scripts/windows/env.sh"

ST_URL=https://github.com/switchbrew/switch-tools
ST_TAG=v1.13.1
ST_COMMIT=22756068dd0ed6ff9734c59cb4f99ebd3f62555b
SRC="$ROOT/external/switch-tools-src"
BIN="$ROOT/external/bin"
# Its version, as the licence index names it (scripts/collect-licenses.py).
VERSION_FILE="$BIN/switch-tools.version"
WANT="${ST_TAG#v} (commit ${ST_COMMIT:0:12}, built from source)"

if [ -x "$BIN/npdmtool$EXE" ] && [ -x "$BIN/nacptool$EXE" ] \
        && [ "$(cat "$VERSION_FILE" 2>/dev/null)" = "$WANT" ]; then
    echo "switch-tools: already built in $BIN"
    exit 0
fi

for t in git autoreconf pkg-config make "${CC:-cc}"; do
    command -v "$t" >/dev/null || { echo "switch-tools: $t is required" >&2; exit 1; }
done

mkdir -p "$BIN"
if [ ! -d "$SRC/.git" ]; then
    echo "switch-tools: fetching into external/switch-tools-src"
    git init --quiet "$SRC"
    git -C "$SRC" remote add origin "$ST_URL"
fi
if [ "$(git -C "$SRC" rev-parse -q --verify HEAD 2>/dev/null)" != "$ST_COMMIT" ]; then
    git -C "$SRC" fetch --quiet --depth 1 origin "$ST_COMMIT"
    git -C "$SRC" checkout --quiet --force FETCH_HEAD
fi
git -C "$SRC" clean --quiet -fdx

link=""
if [ "$O2N_WINDOWS" = 1 ]; then
    # Static, so they need no MinGW DLL, and the manifest, so they take and
    # open paths (and nacptool the title's name) in UTF-8.
    link="-static $(o2n_manifest_obj "$ROOT/external/win-res/o2n-manifest.o")"
fi
# lz4 and zlib are for its other programs: named here as empty, so configure
# does not look for them. Their output only when they fail.
if ! out="$(cd "$SRC" && ./autogen.sh 2>&1 && ./configure ${O2N_CONFIGURE[@]+"${O2N_CONFIGURE[@]}"} LDFLAGS="$link" \
        LZ4_CFLAGS=" " LZ4_LIBS=" " ZLIB_CFLAGS=" " ZLIB_LIBS=" " 2>&1)"; then
    echo "$out" >&2
    echo "switch-tools: configure failed" >&2
    exit 1
fi
make -C "$SRC" -j"$(nproc)" "npdmtool$EXE" "nacptool$EXE" >/dev/null
for t in npdmtool nacptool; do
    cp "$SRC/$t$EXE" "$BIN/$t$EXE.tmp"
    chmod +x "$BIN/$t$EXE.tmp"
    o2n_sign "$BIN/$t$EXE.tmp"
    mv -f "$BIN/$t$EXE.tmp" "$BIN/$t$EXE"
done
echo "$WANT" > "$VERSION_FILE"
echo "switch-tools: built $BIN/npdmtool$EXE and $BIN/nacptool$EXE ($WANT)"
