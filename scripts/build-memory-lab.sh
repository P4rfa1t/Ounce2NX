#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${DEVKITPRO:?devkitPro required}"
export PATH="$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH"
out=build/memlab-switch
mkdir -p "$out"
nx="$DEVKITPRO/libnx"
port="$DEVKITPRO/portlibs/switch"
aarch64-none-elf-gcc -march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIE -std=gnu11 \
    -D__SWITCH__ -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -Wall -Wextra -Werror -O2 -g \
    -ffunction-sections -fdata-sections -Iinclude -isystem "$nx/include" -isystem "$port/include" \
    -specs="$nx/switch.specs" -Wl,-Map,"$out/lab.map" -Wl,--gc-sections \
    src/memlab/{main,probe}.c src/common/{zram_pool,giveback,codec,util,reclaim_sched,commit}.c \
    -L"$port/lib" -L"$nx/lib" -llz4 -lnx -lm -o "$out/lab.elf"
elf2nso "$out/lab.elf" "$out/main"
python3 -I scripts/collect-licenses.py --check-runtime-map "$out/lab.map"
aarch64-none-elf-readelf -n "$out/lab.elf"
