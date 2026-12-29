#!/usr/bin/env bash
# Build ffmpeg and ffprobe into external/bin/, for the re-encode of a game's
# movies (tools/host/o2n_movies.py): WebM with VP8 or VP9 in, WebM with VP9
# out, the sound copied. Nothing else FFmpeg can do is in them. The toolkit
# carries both (scripts/build-toolkit.py), so a user installs no ffmpeg; a
# checkout without them uses the system's.
#
# Only FFmpeg's LGPL-2.1-or-later parts (no --enable-gpl, --enable-version3
# or --enable-nonfree), with libvpx (BSD-3-Clause) linked in. Both come from
# pinned release archives; the toolkit's source zip carries them with this
# script.
#
# For this system (Linux, macOS), or on Linux with O2N_TARGET=windows for
# Windows (scripts/windows/env.sh). Needs curl, tar with xz, make, a C and
# C++ compiler and, for x86, nasm.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
# shellcheck source=windows/env.sh
. "$ROOT/scripts/windows/env.sh"

FFMPEG_VERSION=9.1
FFMPEG_URL=https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz
# Of the archive whose signature is FFmpeg's release key's
# (FCF986EA15E6E293A5644F10B4322F04D67658D8).
FFMPEG_SHA256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
LIBVPX_VERSION=1.17.0
LIBVPX_URL=https://github.com/webmproject/libvpx/archive/refs/tags/v$LIBVPX_VERSION.tar.gz
LIBVPX_SHA256=1020f184046187baa2985dbde38e0691f49c44088bca7a1842b0236c6081dc0a

BIN="$ROOT/external/bin"
FFMPEG_TAR="$ROOT/external/ffmpeg-$FFMPEG_VERSION.tar.xz"
LIBVPX_TAR="$ROOT/external/libvpx-$LIBVPX_VERSION.tar.gz"
# ffmpeg/ and libvpx/ (their source, built in place), vpx/ (libvpx installed).
WORK="$ROOT/external/ffmpeg-src"
# The version, as the licence index names it (scripts/collect-licenses.py),
# and this script's SHA-256: a change here builds them again.
VERSION_FILE="$BIN/ffmpeg.version"
STAMP="$BIN/ffmpeg.stamp"
WANT="$(sha256sum "$ROOT/scripts/build-ffmpeg.sh" | cut -d' ' -f1)"
JOBS="$(getconf _NPROCESSORS_ONLN)"

if [ -x "$BIN/ffmpeg$EXE" ] && [ -x "$BIN/ffprobe$EXE" ] && [ -f "$FFMPEG_TAR" ] \
        && [ -f "$LIBVPX_TAR" ] && [ -f "$WORK/ffmpeg/COPYING.LGPLv2.1" ] \
        && [ "$(cat "$STAMP" 2>/dev/null)" = "$WANT" ]; then
    echo "ffmpeg: already built in $BIN"
    exit 0
fi

asm=()
case "$(uname -m)" in x86_64 | amd64) asm=(nasm) ;; esac
# macOS's tar reads xz by itself.
[ "$O2N_MACOS" = 1 ] || asm+=(xz)
for t in curl sha256sum tar make ${asm[@]+"${asm[@]}"} "${CC:-cc}" "${CXX:-c++}"; do
    command -v "$t" >/dev/null || { echo "ffmpeg: $t is required" >&2; exit 1; }
done

has() {  # has <file> <sha256>
    [ -f "$1" ] && [ "$(sha256sum "$1" | cut -d' ' -f1)" = "$2" ]
}
fetch() {  # fetch <file> <url> <sha256>
    has "$1" "$3" && return
    echo "ffmpeg: fetching $(basename "$1")"
    curl -fsSL --retry 3 -o "$1.part" "$2"
    if ! has "$1.part" "$3"; then
        rm -f "$1.part"
        echo "ffmpeg: $(basename "$1") does not have the pinned SHA-256" >&2
        exit 1
    fi
    mv -f "$1.part" "$1"
}
step() {  # step <what> <command...>: its output only when it fails
    local what="$1" out; shift
    if ! out="$("$@" 2>&1)"; then
        tail -n 60 <<<"$out" >&2
        echo "ffmpeg: $what failed" >&2
        exit 1
    fi
}

mkdir -p "$BIN"
fetch "$FFMPEG_TAR" "$FFMPEG_URL" "$FFMPEG_SHA256"
fetch "$LIBVPX_TAR" "$LIBVPX_URL" "$LIBVPX_SHA256"
rm -rf "${WORK:?}"
mkdir -p "$WORK/ffmpeg" "$WORK/libvpx"
tar -xJf "$FFMPEG_TAR" -C "$WORK/ffmpeg" --strip-components=1
tar -xzf "$LIBVPX_TAR" -C "$WORK/libvpx" --strip-components=1

# --- libvpx: the VP9 encoder --------------------------------------------------
# 8 bits a colour only, as the console's decoder takes it.
vpx=(--prefix=../vpx --enable-pic --disable-shared --enable-static
     --enable-runtime-cpu-detect --disable-vp8 --disable-vp9-decoder
     --disable-examples --disable-tools --disable-docs --disable-unit-tests)
case "$(uname -m)" in x86_64 | amd64) vpx+=(--as=nasm) ;; esac
[ -z "$O2N_CROSS" ] || vpx+=(--target=x86_64-win64-gcc)
if [ "$O2N_MACOS" = 1 ] && [ "$(uname -r | cut -d. -f1)" -gt 25 ]; then
    # A macOS newer than the last one it knows would get plain C code.
    vpx+=("--target=$(uname -m)-darwin25-gcc")
fi
cd "$WORK/libvpx"
# Its configure takes the cross compiler's prefix, not CC.
if [ -n "$O2N_CROSS" ]; then
    step "libvpx's configure" env -u CC -u CXX -u AR -u NM CROSS="$O2N_CROSS-" \
        ./configure "${vpx[@]}"
else
    step "libvpx's configure" ./configure "${vpx[@]}"
fi
step "libvpx" make -j"$JOBS"
step "libvpx's install" make install

# --- FFmpeg -------------------------------------------------------------------
# The paths are relative: its programs carry these arguments (ffmpeg -version).
# --pkg-config=false: the libvpx above, never the system's.
# --disable-arm-crc and --disable-pmull: with either, a build for 64-bit ARM has
# code from libavutil/aarch64/crc.S, which is under the GPL although configure
# calls the build LGPL. Without both, FFmpeg uses its C code for the checksums.
ff=(--disable-everything --disable-autodetect --disable-network --disable-debug --disable-doc
    --disable-avdevice --disable-ffplay --enable-ffmpeg --enable-ffprobe
    --enable-protocol=file --enable-demuxer=matroska --enable-muxer=webm
    --enable-decoder=vp8,vp9,opus,vorbis --enable-parser=vp8,vp9,opus,vorbis
    --enable-libvpx --enable-encoder=libvpx_vp9 --enable-bsf=vp9_superframe
    --enable-filter=scale,format,fps
    --disable-arm-crc --disable-pmull
    --pkg-config=false --extra-cflags=-I../vpx/include --extra-ldflags=-L../vpx/lib)
if [ "$O2N_WINDOWS" = 1 ]; then
    ff+=(--extra-ldexeflags=-static)
    [ -z "$O2N_CROSS" ] || ff+=(--enable-cross-compile --cross-prefix="$O2N_CROSS-"
                                --arch=x86_64 --target-os=mingw32)
fi
cd "$WORK/ffmpeg"
step "FFmpeg's configure" ./configure "${ff[@]}"
for want in 'config.h:FFMPEG_LICENSE "LGPL version 2.1 or later"' 'config.h:CONFIG_GPL 0' \
        'config.h:CONFIG_VERSION3 0' 'config.h:CONFIG_NONFREE 0' 'config.h:HAVE_ARM_CRC 0' \
        'config.h:HAVE_PMULL 0' \
        'config_components.h:CONFIG_LIBVPX_VP9_ENCODER 1'; do
    grep -qF "#define ${want#*:}" "${want%%:*}" || {
        echo "ffmpeg: ${want%%:*} does not say: ${want#*:}" >&2; exit 1; }
done
step "FFmpeg" make -j"$JOBS" "ffmpeg$EXE" "ffprobe$EXE"
# configure's word for the licence is not enough: no compiled file may have the
# GPL's notice. crc.S is always compiled, to nothing with the flags above.
while IFS= read -r f; do
    if [ -f "${f%.*}.o" ] && [ "$f" != ./libavutil/aarch64/crc.S ]; then
        echo "ffmpeg: $f is under the GPL and was compiled" >&2; exit 1
    fi
done < <(grep -rlE '^[[:space:]]*[*;#/].*GNU General Public' \
             --include='*.c' --include='*.S' --include='*.asm' .)

for p in ffmpeg ffprobe; do
    cp "$p$EXE" "$BIN/$p$EXE.tmp"
    chmod 755 "$BIN/$p$EXE.tmp"
    o2n_sign "$BIN/$p$EXE.tmp"
    mv -f "$BIN/$p$EXE.tmp" "$BIN/$p$EXE"
done
echo "$FFMPEG_VERSION (built from source, with libvpx $LIBVPX_VERSION)" > "$VERSION_FILE"
echo "$WANT" > "$STAMP"
echo "ffmpeg: built $BIN/ffmpeg$EXE and ffprobe$EXE (FFmpeg $FFMPEG_VERSION, libvpx $LIBVPX_VERSION)"
