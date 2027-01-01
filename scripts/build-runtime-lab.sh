#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${DEVKITPRO:?devkitPro required}"
export PATH="$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH"
out=build/runtime-lab
mkdir -p "$out"
nx="$DEVKITPRO/libnx"
# main contains libnx's self-relocating NSO entry. The loader lays it
# immediately after the three-page rtld module for this two-module title.
aarch64-none-elf-gcc -march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIE -std=gnu11 \
    -D__SWITCH__ -DO2N_LAB_GUEST -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -Wall -Wextra -Werror -O2 -g \
    -ffunction-sections -fdata-sections -Iinclude -isystem "$nx/include" \
    -specs="$nx/switch.specs" -Wl,-Map,"$out/guest.map" -Wl,--gc-sections \
    -Wl,--wrap=__nx_win_init,--wrap=__nx_win_exit,--export-dynamic-symbol=nvnBootstrapLoader \
    -Wl,--wrap=apmInitialize,--wrap=apmExit,--wrap=apmSetPerformanceConfiguration \
    -Wl,--wrap=appletInitialize,--wrap=hidInitialize,--wrap=timeInitialize,--wrap=fsInitialize \
    src/memlab/{main,guest_video,guest_start,guest_audio,guest_io}.c src/common/reclaim_sched.c \
    -L"$nx/lib" -lnx -lm -o "$out/guest.elf"
# A second APM session aborted the guest before main on hardware. Check
# the linked program, including the libnx objects pulled in by the applet.
aarch64-none-elf-nm "$out/guest.elf" > "$out/guest.symbols"
if grep -Eq ' (apmInitialize|apmSetPerformanceConfiguration|apmExit)$' "$out/guest.symbols"; then
    printf 'Guest linked its own APM session\n' >&2
    exit 1
fi
grep -q ' __wrap_apmInitialize$' "$out/guest.symbols"
elf2nso "$out/guest.elf" "$out/main"
python3 -I scripts/collect-licenses.py --check-runtime-map "$out/guest.map"
aarch64-none-elf-readelf -n "$out/guest.elf"
aarch64-none-elf-readelf --dyn-syms -W "$out/guest.elf" | grep -w nvnBootstrapLoader
