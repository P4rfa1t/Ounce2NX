#!/usr/bin/env bash
# Prints the release notes of one version: its list in CHANGELOG.md and the
# line about the release's files. Fails when the version has no list.
# usage: scripts/release-notes.sh <version, such as 0.1.2>
set -euo pipefail
ver="${1:?usage: scripts/release-notes.sh <version>}"
ver="${ver#v}"
root="$(cd "$(dirname "$0")/.." && pwd)"
body="$(awk -v v="## $ver" '
    $0 == v { on = 1; next }
    on && /^## / { exit }
    on { print }' "$root/CHANGELOG.md" | sed -e '/./,$!d')"
if [ -z "$(printf '%s' "$body" | tr -d '[:space:]')" ]; then
    echo "release-notes: CHANGELOG.md has no list for $ver" >&2
    exit 1
fi
printf '%s\n\n' "$body" | sed -e :a -e '/^\n*$/{$d;N;ba' -e '}'
echo
echo "Files: the desktop app for Linux (AppImage), Windows (Ounce2NX-windows-x86_64.zip)"
echo "and Macs with Apple silicon (Ounce2NX-macos-arm64-beta.zip), the settings app for"
echo "the console (Ounce2NX.nro), and the prebuilt tools."
echo "hacBrewPack (GPL-2.0) is built from the source in hacbrewpack-source-*.zip,"
echo "FFmpeg (LGPL-2.1) from the source in ffmpeg-source-*.zip, Windows' and macOS' libusb"
echo "(LGPL-2.1) from the source in libusb-source-*.zip. The Switch runtime's"
echo "FFmpeg source is ffmpeg-7.1.3.tar.xz; relinking instructions are in docs/licences.md."
