#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

cd "$(dirname "$0")/.."
case "$(uname -s)" in
    MINGW*|MSYS*|UCRT*)
        if [[ "${MSYSTEM:-}" != UCRT64 || "$(command -v gcc || true)" != /ucrt64/bin/gcc ]]; then
            echo "build-zbic: run in MSYS2 UCRT64 with mingw-w64-ucrt-x86_64-gcc and Python installed" >&2
            exit 1
        fi
        ;;
esac
exec python3 -I -B tools/host/o2n_zbic.py
