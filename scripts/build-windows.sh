#!/usr/bin/env bash
# Build the portable Windows ZIP using the canonical toolkit and bundle builder.
# Runs on Linux with MinGW-w64 or in MSYS2 UCRT64.
# usage: scripts/build-windows.sh [--toolkit DIR] [--out DIR] [--source-tree SHA]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
source scripts/env.sh
export O2N_TARGET=windows
. scripts/windows/env.sh

fail() {
    echo "build-windows: $*" >&2
    exit 1
}

if [ -n "$O2N_CROSS" ]; then
    # --- the app, with SDL2 built in ------------------------------------------------
    ./scripts/fetch-borealis.sh --with-sdl2 >/dev/null
    ./scripts/fetch-pfd.sh >/dev/null
    ./scripts/fetch-fonts.sh >/dev/null
    # borealis's own SDL2 (a submodule at the commit borealis names).
    git -C external/borealis submodule update --init --depth 1 library/lib/extern/SDL
    GUI="$ROOT/build/gui-windows"
    cmake -S src/gui -B "$GUI" -G Ninja -DCMAKE_BUILD_TYPE=Release -DO2N_GUI_SYSTEM_SDL2=OFF \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/scripts/windows/mingw.cmake" >/dev/null
    ninja -C "$GUI" ounce2nx-gui
    # An SDL2 without these opens no window.
    cfg="$(find "$GUI" -name SDL_config.h -path '*include*' | head -n 1)"
    [ -n "$cfg" ] || fail "SDL2's SDL_config.h was not generated"
    for d in SDL_VIDEO_DRIVER_WINDOWS SDL_VIDEO_OPENGL SDL_VIDEO_OPENGL_WGL; do
        grep -Eq "^#define $d 1" "$cfg" || fail "SDL2 was built without $d"
    done
    python3 -I scripts/build-toolkit.py --check "$GUI/ounce2nx-gui.exe"
else
    O2N_GUI_SYSTEM_SDL2=OFF ./scripts/build-gui.sh
    GUI="$ROOT/build/gui"
    python3 -I scripts/build-toolkit.py --check "$GUI/ounce2nx-gui.exe"
fi

exec python3 -I scripts/build-windows-bundle.py --gui-build "$GUI" --out "$ROOT/dist" "$@"
