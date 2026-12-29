#!/usr/bin/env bash
# Compatibility entry point for the Windows portable bundle smoke test.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
exec python3 -I -B -X utf8 "$ROOT/scripts/test-windows-bundle.py" "$@"
