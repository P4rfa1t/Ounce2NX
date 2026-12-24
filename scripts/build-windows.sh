#!/usr/bin/env bash
# Builds dist/Ounce2NX-windows-x86_64.zip: the desktop app with everything it
# needs on a Windows computer, for the commit checked out here (docs/gui.md,
# "Windows"). The zip holds one folder, Ounce2NX:
#
#   Ounce2NX.exe (+ resources/, engine/)   the app, SDL2 built in;
#                                          resources/licenses: the licence
#                                          texts of all this
#                                          (scripts/collect-licenses.py)
#   payload/
#     payload.json                         the commit, a SHA-256 each
#     source.zip                           git archive of the commit
#     ounce2nx-toolkit-windows-x86_64.zip  its prebuilt tools
#                                          (scripts/build-toolkit.py)
#     hacbrewpack-source-<commit>.zip      hacBrewPack's source (GPL-2.0)
#     ffmpeg-source-<version>.zip          ffmpeg's source (LGPL-2.1)
#     libusb-source-<version>.zip          libusb's source (LGPL-2.1)
#     python/                              Python with the extractor's
#                                          packages (without tkinter)
#
# At its first start the app installs the payload into its data folder
# (tools/engine/o2n_fetch.py bundled).
#
# usage: scripts/build-windows.sh [--toolkit DIR] [--out DIR]
#   --toolkit   where build-toolkit.py wrote the toolkit (default dist/)
#
# Runs on Linux with the MinGW-w64 cross compiler, in a checkout of its own:
# external/ holds Windows' tools there (docs/building.md, "Windows tools").
# Also needs git, cmake, ninja, curl, zip and Python with pip.
# Environment: O2N_APP_REPO (owner/repo; default the origin remote or
# GITHUB_REPOSITORY), O2N_APP_REF (default the branch or tag).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
export O2N_TARGET=windows
# shellcheck source=scripts/windows/env.sh
. scripts/windows/env.sh

# Pinned download (a SHA-256). The AppImage's Python (build-appimage.sh), as
# built for Windows.
PY_REL=20261026
PY_NAME="cpython-3.12.16+$PY_REL"
PY_FILE="$PY_NAME-x86_64-pc-windows-msvc-install_only_stripped.tar.gz"
PY_SHA=1f2ab53880fc67ea323398c6388e05af28addc99a8e389209f08a51fdff4b149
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
    echo "build-windows: $*" >&2
    exit 1
}
[ -n "$O2N_CROSS" ] || fail "runs on Linux only so far"
for t in git cmake ninja curl zip sha256sum python3; do
    command -v "$t" >/dev/null 2>&1 || fail "$t is required"
done
python3 -m pip --version >/dev/null 2>&1 || fail "Python's pip is required"

COMMIT="$(git rev-parse HEAD)"
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "build-windows: warning: the tree has changes; the payload holds commit ${COMMIT:0:12} only" >&2
fi
REPO_NAME="${O2N_APP_REPO:-${GITHUB_REPOSITORY:-}}"
if [ -z "$REPO_NAME" ]; then
    REPO_NAME="$(git remote get-url origin 2>/dev/null | sed -E 's#.*github\.com[:/]##; s#\.git$##' || true)"
fi
[[ "$REPO_NAME" =~ ^[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$ ]] || fail "no owner/repo (set O2N_APP_REPO)"
REF="${O2N_APP_REF:-$(git symbolic-ref --quiet --short HEAD 2>/dev/null || git describe --tags --exact-match 2>/dev/null || echo "$COMMIT")}"

TK="$TOOLKIT_DIR/ounce2nx-toolkit-windows-x86_64.zip"
[ -f "$TK" ] || fail "$TK is missing (O2N_TARGET=windows scripts/build-toolkit.py)"
# The source zips that go with it, as its manifest names them.
SOURCES="$(python3 -I - "$TK" "$COMMIT" <<'EOP'
import json, sys, zipfile
m = json.loads(zipfile.ZipFile(sys.argv[1]).read("manifest.json"))
if m.get("commit") != sys.argv[2] or m.get("os") != "windows":
    sys.exit(1)
print("\n".join(s["source"] for s in m["sources"].values()))
EOP
)" || fail "the toolkit is not Windows' of commit ${COMMIT:0:12}"
for s in $SOURCES; do
    [ -f "$TOOLKIT_DIR/$s" ] || fail "$TOOLKIT_DIR/$s is missing (scripts/build-toolkit.py)"
done

WORK="$ROOT/build/windows"
CACHE="$ROOT/build/windows-cache"
APP="$WORK/Ounce2NX"
PAY="$APP/payload"
mkdir -p "$CACHE"
rm -rf "${WORK:?}"
mkdir -p "$PAY"

# --- the app, with SDL2 built in ------------------------------------------------
./scripts/fetch-borealis.sh >/dev/null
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
# build/gui-windows keeps the program with its symbols (a crash's address).
"$O2N_CROSS-strip" -o "$APP/Ounce2NX.exe" "$GUI/ounce2nx-gui.exe"
cp -r "$GUI/resources" "$GUI/engine" "$APP/"

# --- the payload --------------------------------------------------------------
if [ ! -f "$CACHE/$PY_FILE" ] || [ "$(sha256sum "$CACHE/$PY_FILE" | cut -c1-64)" != "$PY_SHA" ]; then
    curl -fsSL -A "generic-client" -o "$CACHE/$PY_FILE.part" "$PY_URL"
    mv -f "$CACHE/$PY_FILE.part" "$CACHE/$PY_FILE"
fi
[ "$(sha256sum "$CACHE/$PY_FILE" | cut -c1-64)" = "$PY_SHA" ] || fail "$PY_FILE does not match its SHA-256"
tar -xzf "$CACHE/$PY_FILE" -C "$PAY"
PY="$PAY/python"
[ -f "$PY/python.exe" ] || fail "the Python archive holds no python/python.exe"
# This Python does not run here: the computer's own pip puts Windows'
# packages into it. Names and versions only, since it would read the
# conditions behind them (python_version) for itself.
mapfile -t PKGS < <(sed -E 's/[;#].*//; s/[[:space:]]//g; /^$/d' tools/shaders/requirements.txt)
python3 -m pip --isolated install --quiet --no-cache-dir --disable-pip-version-check --no-compile \
    --no-deps --only-binary=:all: --platform win_amd64 --python-version 3.12 --implementation cp \
    --target "$PY/Lib/site-packages" "${PKGS[@]}"
for m in lz4/block/_block backports/zstd/_zstd; do
    [ -f "$PY/Lib/site-packages/$m.cp312-win_amd64.pyd" ] || fail "Python's $m is not Windows'"
done
find "$PY" -name __pycache__ -type d -prune -exec rm -rf {} +
# Unused: tkinter with Tcl/Tk and IDLE (left out for their licences too), and
# what only a C compiler reads.
rm -rf "${PY:?}/tcl" "${PY:?}/include" "${PY:?}/libs" "${PY:?}/Lib/tkinter" \
    "${PY:?}/Lib/idlelib" "${PY:?}/Lib/turtledemo" "${PY:?}/Lib/turtle.py"
rm -f "${PY:?}/DLLs/_tkinter.pyd" "${PY:?}/DLLs/tcl86t.dll" "${PY:?}/DLLs/tk86t.dll" \
    "${PY:?}/DLLs/zlib1.dll"
left="$(find "$PY" \( -iname '_dbm*' -o -iname '*tkinter*' -o -iname 'tcl*' -o -iname 'tk*.dll' \) -print)"
[ -z "$left" ] || fail "Python still holds $left"
# The licence texts cover these packages only (scripts/collect-licenses.py).
for d in "$PY"/Lib/site-packages/*.dist-info; do
    case "$(basename "$d")" in
        pip-*|lz4-*|backports_zstd-*) ;;
        *) fail "Python holds $(basename "$d"), which scripts/collect-licenses.py does not list" ;;
    esac
done
grep -Fq "$PY_NAME-" third_party/licenses/README.md ||
    fail "third_party/licenses/python is not from $PY_NAME"
# The licences of what the zip carries besides the tools (the toolkit has
# its own).
python3 -I scripts/collect-licenses.py gui windows --out "$APP/resources/licenses"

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
        doc[key + "_sha256"] = hashlib.file_digest(f, "sha256").hexdigest()
with open(os.path.join(pay, "payload.json"), "w") as f:
    json.dump(doc, f, indent=1)
EOP

# --- the zip --------------------------------------------------------------------
ZIP="$OUT/Ounce2NX-windows-x86_64.zip"
rm -f "$ZIP.part"
(cd "$WORK" && zip -q -X -r -9 -n .zip "$ZIP.part" Ounce2NX)
mv -f "$ZIP.part" "$ZIP"
echo "build-windows: $ZIP ($(du -m "$ZIP" | cut -f1) MiB, commit ${COMMIT:0:12}, $REPO_NAME $REF)"
