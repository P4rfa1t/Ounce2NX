#!/usr/bin/env bash
# Builds dist/Ounce2NX-macos-arm64-beta.zip: the desktop app with everything it
# needs on a Mac with Apple silicon, for the commit checked out here
# (docs/gui.md, "macOS app"). Unpacked, it is one app:
#
#   Ounce2NX.app/Contents/
#     Info.plist, MacOS/Ounce2NX        the app, SDL2 built in
#     Resources/resources/              its pictures and fonts; licenses: the
#                                       licence texts of all this
#                                       (scripts/collect-licenses.py)
#     Resources/engine/                 the download helper
#     Resources/payload/
#       payload.json                    the commit, a SHA-256 each
#       source.zip                      git archive of the commit
#       ounce2nx-toolkit-macos-arm64.zip  its prebuilt tools
#                                       (scripts/build-toolkit.py)
#       *-source-*.zip                  the source of hacBrewPack (GPL-2.0),
#                                       ffmpeg and libusb (LGPL-2.1)
#       python/                         Python with the extractor's packages
#                                       (without dbm and tkinter)
#
# At its first start the app installs the payload into ~/Library/Ounce2NX
# (tools/engine/o2n_fetch.py bundled). Nothing is ever written into the app:
# its signature covers every file of it.
#
# The app is signed "ad hoc", without an Apple developer account: macOS asks
# the user once whether to open it (docs/gui.md).
#
# usage: scripts/build-macapp.sh [--toolkit DIR] [--out DIR]
#   --toolkit   where build-toolkit.py wrote the toolkit (default dist/)
#
# Needs a Mac with Apple silicon, Xcode's command line tools, cmake, ninja
# and Python 3. Environment: O2N_APP_REPO (owner/repo; default the origin
# remote or GITHUB_REPOSITORY), O2N_APP_REF (default the branch or tag).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
# shellcheck source=windows/env.sh
. "$ROOT/scripts/windows/env.sh"

# Pinned download.
PY_REL=20261026
PY_NAME="cpython-3.12.16+$PY_REL"
PY_FILE="$PY_NAME-aarch64-apple-darwin-install_only_stripped.tar.gz"
PY_SHA=353d5f1b4fd2715e7053f12f068435d5bbad16b91e057006b5d01e0925709a7e
PY_URL="https://github.com/astral-sh/python-build-standalone/releases/download/$PY_REL/${PY_FILE//+/%2B}"

TOOLKIT_DIR="$ROOT/dist"
OUT="$ROOT/dist"
while [ $# -gt 0 ]; do
    case "$1" in
        --toolkit) TOOLKIT_DIR="$(cd "$2" && pwd)"; shift 2 ;;
        --out) mkdir -p "$2"; OUT="$(cd "$2" && pwd)"; shift 2 ;;
        *) echo "usage: $0 [--toolkit DIR] [--out DIR]" >&2; exit 2 ;;
    esac
done

fail() {
    echo "build-macapp: $*" >&2
    exit 1
}
[ "$O2N_MACOS" = 1 ] || fail "runs on a Mac only"
[ "$(uname -m)" = arm64 ] || fail "Apple silicon only"
for t in git cmake ninja curl python3 codesign ditto plutil; do
    command -v "$t" >/dev/null 2>&1 || fail "$t is required"
done

COMMIT="$(git rev-parse HEAD)"
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "build-macapp: warning: the tree has changes; the payload holds commit ${COMMIT:0:12} only" >&2
fi
REPO_NAME="${O2N_APP_REPO:-${GITHUB_REPOSITORY:-}}"
if [ -z "$REPO_NAME" ]; then
    REPO_NAME="$(git remote get-url origin 2>/dev/null | sed -E 's#.*github\.com[:/]##; s#\.git$##' || true)"
fi
[[ "$REPO_NAME" =~ ^[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$ ]] || fail "no owner/repo (set O2N_APP_REPO)"
REF="${O2N_APP_REF:-$(git symbolic-ref --quiet --short HEAD 2>/dev/null || git describe --tags --exact-match 2>/dev/null || echo "$COMMIT")}"

TK="$TOOLKIT_DIR/ounce2nx-toolkit-macos-arm64.zip"
[ -f "$TK" ] || fail "$TK is missing (scripts/build-toolkit.py)"
# The source zips that go with it, as its manifest names them.
SOURCES=$(python3 -I -c '
import json, sys, zipfile
m = json.loads(zipfile.ZipFile(sys.argv[1]).read("manifest.json"))
if m.get("commit") != sys.argv[2] or m.get("os") != "macos":
    sys.exit(1)
print("\n".join(s["source"] for s in m["sources"].values()))
' "$TK" "$COMMIT") || fail "the toolkit is not macOS's of commit ${COMMIT:0:12}"
for s in $SOURCES; do
    [ -f "$TOOLKIT_DIR/$s" ] || fail "$TOOLKIT_DIR/$s is missing (scripts/build-toolkit.py)"
done

WORK="$ROOT/build/macapp"
CACHE="$ROOT/build/macapp-cache"
APP="$WORK/Ounce2NX.app"
RES="$APP/Contents/Resources"
PAY="$RES/payload"
mkdir -p "$CACHE"
rm -rf "${WORK:?}"
mkdir -p "$APP/Contents/MacOS" "$PAY"

# --- the app, with SDL2 built in ------------------------------------------------
./scripts/fetch-borealis.sh >/dev/null
./scripts/fetch-pfd.sh >/dev/null
./scripts/fetch-fonts.sh >/dev/null
# borealis's own SDL2 (a submodule at the commit borealis names).
git -C external/borealis submodule update --init --depth 1 library/lib/extern/SDL
GUI="$ROOT/build/gui-macapp"
cmake -S src/gui -B "$GUI" -G Ninja -DCMAKE_BUILD_TYPE=Release -DO2N_GUI_SYSTEM_SDL2=OFF >/dev/null
ninja -C "$GUI" ounce2nx-gui
# An SDL2 without these opens no window.
cfg="$(find "$GUI" -name SDL_config.h -path '*include*' | head -n 1)"
[ -n "$cfg" ] || fail "SDL2's SDL_config.h was not generated"
for d in SDL_VIDEO_DRIVER_COCOA SDL_VIDEO_OPENGL SDL_VIDEO_OPENGL_CGL; do
    grep -Eq "^#define $d 1" "$cfg" || fail "SDL2 was built without $d"
done
python3 -I scripts/build-toolkit.py --check "$GUI/ounce2nx-gui"
cp "$GUI/ounce2nx-gui" "$APP/Contents/MacOS/Ounce2NX"
cp -R "$GUI/resources" "$GUI/engine" "$RES/"
cp src/gui/ounce2nx.icns "$RES/Ounce2NX.icns"
VERSION="$(sed -nE 's/.*O2N_VERSION[^"]*"([0-9.]+)[^"]*".*/\1/p' include/o2n/version.h | head -n 1)"
[ -n "$VERSION" ] || fail "include/o2n/version.h names no version"
cat > "$APP/Contents/Info.plist" <<EOP
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>CFBundleExecutable</key><string>Ounce2NX</string>
    <key>CFBundleIconFile</key><string>Ounce2NX</string>
    <key>CFBundleIdentifier</key><string>io.github.traumzip.ounce2nx</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>CFBundleName</key><string>Ounce2NX</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>$VERSION</string>
    <key>CFBundleVersion</key><string>$VERSION</string>
    <key>LSApplicationCategoryType</key><string>public.app-category.utilities</string>
    <key>LSMinimumSystemVersion</key><string>$MACOSX_DEPLOYMENT_TARGET</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSLocalNetworkUsageDescription</key>
    <string>Ounce2NX copies games and settings to your console.</string>
    <key>NSRemovableVolumesUsageDescription</key>
    <string>Ounce2NX reads your dumps and copies to your SD card.</string>
</dict>
</plist>
EOP
plutil -lint -s "$APP/Contents/Info.plist" || fail "the app's Info.plist is not valid"

# --- the payload --------------------------------------------------------------
if [ ! -f "$CACHE/$PY_FILE" ] || [ "$(sha256sum "$CACHE/$PY_FILE" | cut -c1-64)" != "$PY_SHA" ]; then
    curl -fsSL --retry 3 -A "generic-client" -o "$CACHE/$PY_FILE.part" "$PY_URL"
    mv -f "$CACHE/$PY_FILE.part" "$CACHE/$PY_FILE"
fi
[ "$(sha256sum "$CACHE/$PY_FILE" | cut -c1-64)" = "$PY_SHA" ] || fail "$PY_FILE does not match its SHA-256"
tar -xzf "$CACHE/$PY_FILE" -C "$PAY"
PY="$PAY/python"
[ -x "$PY/bin/python3" ] || fail "the Python archive holds no python/bin/python3"
"$PY/bin/python3" -I -m pip install --quiet --no-cache-dir --disable-pip-version-check \
    --no-compile --only-binary=:all: -r tools/shaders/requirements.txt
"$PY/bin/python3" -I -B -c 'import lz4.block
try:
    from compression import zstd
except ImportError:
    from backports import zstd' || fail "the extractor's packages do not import"
find "$PY" -name __pycache__ -type d -prune -exec rm -rf {} +
# Unused, and left out for their licences: dbm (Berkeley DB asks for the
# source of every program that uses it) and tkinter with Tcl/Tk and IDLE.
PYL="$PY/lib"
rm -f "${PYL:?}"/python3.12/lib-dynload/_dbm.cpython-312-darwin.so \
    "${PYL:?}"/python3.12/lib-dynload/_tkinter.cpython-312-darwin.so \
    "${PYL:?}/libtcl9.0.dylib" "${PYL:?}/libtcl9tk9.0.dylib" \
    "$PY/bin/idle3" "$PY/bin/idle3.12"
rm -rf "${PYL:?}/itcl4.3.8" "${PYL:?}/tcl9" "${PYL:?}/tcl9.0" "${PYL:?}/thread3.0.6" \
    "${PYL:?}/tk9.0" "${PYL:?}/python3.12/tkinter" "${PYL:?}/python3.12/idlelib" \
    "${PYL:?}/python3.12/turtledemo" "${PYL:?}/python3.12/turtle.py"
left="$(find "$PY" \( -name '_dbm*' -o -name '_tkinter*' -o -name 'libtcl*' -o -name 'libtk*' \) -print)"
[ -z "$left" ] || fail "Python still holds $left"
# The licence texts cover these packages only (scripts/collect-licenses.py).
for d in "$PYL"/python3.12/site-packages/*.dist-info; do
    case "$(basename "$d")" in
        pip-*|lz4-*|backports_zstd-*) ;;
        *) fail "Python holds $(basename "$d"), which scripts/collect-licenses.py does not list" ;;
    esac
done
grep -Fq "$PY_NAME-" third_party/licenses/README.md ||
    fail "third_party/licenses/python is not from $PY_NAME"
# The licences of what the app carries besides the tools (the toolkit has
# its own).
rm -rf "${RES:?}/resources/licenses"
python3 -I scripts/collect-licenses.py gui macapp --out "$RES/resources/licenses"

git archive --format=zip --prefix="${REPO_NAME#*/}-$COMMIT/" -o "$PAY/source.zip" "$COMMIT"
cp "$TK" "$PAY/"
for s in $SOURCES; do cp "$TOOLKIT_DIR/$s" "$PAY/"; done
python3 -I - "$PAY" "$REPO_NAME" "$REF" "$COMMIT" "$PY_NAME" "$(basename "$TK")" <<'EOP'
import hashlib, json, os, sys, zipfile
pay, repo, ref, commit, py, tk = sys.argv[1:7]
owner, name = repo.split("/")
doc = {"owner": owner, "repo": name, "ref": ref, "commit": commit, "python": py}
sources = json.loads(zipfile.ZipFile(os.path.join(pay, tk)).read("manifest.json"))["sources"]
for key, n in [("source", "source.zip"), ("toolkit", tk)] + \
        [(part + "_source", s["source"]) for part, s in sources.items()]:
    doc[key] = n
    with open(os.path.join(pay, n), "rb") as f:
        doc[key + "_sha256"] = hashlib.sha256(f.read()).hexdigest()
with open(os.path.join(pay, "payload.json"), "w") as f:
    json.dump(doc, f, indent=1)
EOP

# --- the signature and the zip --------------------------------------------------
# Without --deep: the programs in Resources keep the signatures they came with
# or got when they were built, and the app's covers them as files.
codesign --force --sign - "$APP"
codesign --verify --deep --strict "$APP" || fail "the app's signature does not hold"
ZIP="$OUT/Ounce2NX-macos-arm64-beta.zip"
rm -f "$ZIP.part"
# ditto, as Finder packs an app: it keeps links and rights.
ditto -c -k --norsrc --noextattr --keepParent "$APP" "$ZIP.part"
mv -f "$ZIP.part" "$ZIP"
echo "build-macapp: $ZIP ($(du -m "$ZIP" | cut -f1) MiB, commit ${COMMIT:0:12}, $REPO_NAME $REF)"
