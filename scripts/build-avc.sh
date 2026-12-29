#!/usr/bin/env bash
# Build only the LGPL decoder. Never fall back to the portlibs GPL archives.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
out="$PWD/external/avc"
src="$PWD/external/ffmpeg-7.1.3.tar.xz"
mkdir -p "$out"
if [[ ! -f "$src" ]]; then
    curl -fSL --retry 3 https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz -o "$src.part"
    mv "$src.part" "$src"
fi
echo "f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe  $src" | sha256sum -c -
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tar -xf "$src" -C "$tmp"
cd "$tmp/ffmpeg-7.1.3"
./configure --prefix="$out" \
    --disable-everything --disable-autodetect --disable-gpl --disable-nonfree \
    --disable-programs --disable-doc --disable-debug --disable-network --disable-avformat \
    --disable-avdevice --disable-avfilter --disable-swresample --disable-swscale \
    --disable-pthreads --disable-w32threads --disable-os2threads --disable-runtime-cpudetect \
    --disable-x86asm --enable-decoder=h264 --enable-static --disable-shared \
    --enable-cross-compile --cross-prefix=aarch64-none-elf- --target-os=none --arch=aarch64 \
    --cpu=cortex-a57 --enable-neon --disable-dotprod --disable-i8mm --enable-pic \
    --extra-cflags="-D__SWITCH__ -D_GNU_SOURCE -mtp=soft -fPIC -ftls-model=local-exec -ffunction-sections -fdata-sections"
make -j"${JOBS:-6}" install-libs install-headers
cd "$out/lib"
# Redirect FFmpeg's allocator only, including growth of existing buffers.
aarch64-none-elf-ar x libavutil.a mem.o
aarch64-none-elf-objcopy --redefine-sym memalign=o2n_avc_align \
    --redefine-sym realloc=o2n_avc_realloc --redefine-sym free=o2n_avc_free mem.o
aarch64-none-elf-ar rcs libavutil.a mem.o
rm mem.o
for lib in libavcodec.a libavutil.a; do
    strings "$lib" | grep 'license: LGPL version 2.1 or later'
done
touch "$out/.built"
