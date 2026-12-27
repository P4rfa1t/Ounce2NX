#!/usr/bin/env bash
# Build libusb (LGPL-2.1) into external/bin/, from a pinned release:
# libusb-1.0.dll for Windows, libusb-1.0.dylib for macOS, which have none of
# their own. Install over USB (scripts/o2n_nspinstall.py) and, on macOS, USB
# copies (scripts/o2n_mtp.py) take external/bin's copy first, and the toolkit
# of these systems carries it (scripts/build-toolkit.py), with its source
# beside it. Linux uses the system's libusb. Runs on macOS, in MSYS2's
# MINGW64 shell, or on Linux with O2N_TARGET=windows (scripts/windows/env.sh);
# needs curl, make and a C compiler (the release carries its configure
# script).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
# shellcheck source=windows/env.sh
. "$ROOT/scripts/windows/env.sh"

LIBUSB_VERSION=1.0.30
LIBUSB_SHA256=fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf
LIBUSB_URL="https://github.com/libusb/libusb/releases/download/v$LIBUSB_VERSION/libusb-$LIBUSB_VERSION.tar.bz2"
# The release file, kept: the toolkit's source zip carries it.
TARBALL="$ROOT/external/libusb-$LIBUSB_VERSION.tar.bz2"
SRC="$ROOT/external/libusb-src"
BIN="$ROOT/external/bin"
LIB="libusb-1.0.dll"
[ "$O2N_MACOS" = 0 ] || LIB="libusb-1.0.dylib"
# Its version, as the licence index names it (scripts/collect-licenses.py).
VERSION_FILE="$BIN/libusb.version"
WANT="$LIBUSB_VERSION (built from source)"

if [ "$O2N_WINDOWS" != 1 ] && [ "$O2N_MACOS" != 1 ]; then
    echo "libusb: only for Windows and macOS; Linux uses the system's libusb-1.0" >&2
    exit 1
fi
if [ -f "$BIN/$LIB" ] && [ -f "$TARBALL" ] && [ -f "$SRC/COPYING" ] \
        && [ "$(cat "$VERSION_FILE" 2>/dev/null)" = "$WANT" ]; then
    echo "libusb: already built in $BIN"
    exit 0
fi

for t in curl sha256sum tar make "${CC:-cc}"; do
    command -v "$t" >/dev/null || { echo "libusb: $t is required" >&2; exit 1; }
done

has() {  # has <file>: it is the pinned release
    [ -f "$1" ] && [ "$(sha256sum "$1" | cut -d' ' -f1)" = "$LIBUSB_SHA256" ]
}

mkdir -p "$BIN" "$ROOT/external"
if ! has "$TARBALL"; then
    echo "libusb: fetching $LIBUSB_VERSION"
    curl -fsSL --retry 3 -o "$TARBALL.part" "$LIBUSB_URL"
    if ! has "$TARBALL.part"; then
        rm -f "$TARBALL.part"
        echo "libusb: the download's SHA-256 is not the release's" >&2
        exit 1
    fi
    mv -f "$TARBALL.part" "$TARBALL"
fi
rm -rf "${SRC:?}"
mkdir -p "$SRC"
tar -xjf "$TARBALL" -C "$SRC" --strip-components=1

# A DLL that needs no MinGW DLL: libusb is C, so libgcc is the only part of
# the MinGW runtime it could import.
link=()
[ "$O2N_WINDOWS" = 0 ] || link=(LDFLAGS=-static-libgcc)
if ! out="$(cd "$SRC" && ./configure ${O2N_CONFIGURE[@]+"${O2N_CONFIGURE[@]}"} \
        --enable-shared --disable-static ${link[@]+"${link[@]}"} 2>&1)"; then
    echo "$out" >&2
    echo "libusb: configure failed" >&2
    exit 1
fi
make -C "$SRC" -j"$(nproc)" >/dev/null
# macOS: a link to the file of its version (cp follows it).
built="$SRC/libusb/.libs/$LIB"
[ -f "$built" ] || { echo "libusb: the build made no $built" >&2; exit 1; }
cp "$built" "$BIN/$LIB.tmp"
o2n_sign "$BIN/$LIB.tmp"
mv -f "$BIN/$LIB.tmp" "$BIN/$LIB"
echo "$WANT" > "$VERSION_FILE"
echo "libusb: built $BIN/$LIB ($WANT)"
