#!/usr/bin/env bash
# Optional host decoder for Oodle-compressed Unreal archives.
set -euo pipefail
cd "$(dirname "$0")/.."
case "$(uname -s)" in
    MINGW*|MSYS*|UCRT*)
        export CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER="$(cygpath -m /ucrt64/bin/gcc.exe)"
        lib=o2n_ooz.dll ;;
    Linux*) lib=libo2n_ooz.so ;;
    *) echo "build-ooz: use Linux or MSYS2 UCRT64" >&2; exit 1 ;;
esac
cargo build --locked --release --manifest-path tools/shaders/ooz/Cargo.toml --target-dir build/ooz
mkdir -p external/bin
cp "build/ooz/release/$lib" external/bin/
