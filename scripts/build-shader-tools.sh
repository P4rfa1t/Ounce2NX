#!/usr/bin/env bash
# Build the offline shader tools under external/ (never part of the
# repository):
#   external/bin/o2n-uam      uam (devkitPro, MIT) at a pinned commit with
#                             tools/shaders/uam/o2n-uam.patch applied, and
#                             mimalloc (Microsoft, MIT) built in
#   external/xlate/           the translator front end (tools/shaders/xlate)
#                             with the vendored Ryujinx shader library
#   external/shader-venv/     Python with lz4 for the shader extractor
# Needs git, meson, ninja, bison 3, flex, a C++ compiler, Python 3 with mako, and the .NET 10
# SDK (the translator runs on the .NET 10 runtime only). On macOS bison is Homebrew's, and
# meson and mako go into external/uam-venv when Python has no mako.
# A part is rebuilt when its sources changed since it was built (a stamp
# beside each output); pass --force to rebuild everything. --uam-only builds
# uam alone (the runtime's build compiles its upscaler shaders with it;
# needs no .NET).
#
# O2N_XLATE_SELF_CONTAINED=1 publishes the translator with the .NET runtime
# beside it (external/xlate/o2n_xlate runs on its own, with the runtime's
# licence texts in external/xlate/licenses/): the prebuilt tools and the
# AppImage carry that one, so a user needs no .NET.
set -euo pipefail
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) exec bash "$(dirname "$0")/build-shader-tools-msys.sh" "$@" ;;
esac

# The real folder: an assembly depends on the path it is built by, and a linked one gives others.
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
cd "$ROOT"
# shellcheck source=windows/env.sh
. "$ROOT/scripts/windows/env.sh"

UAM_URL=https://github.com/devkitPro/uam
UAM_COMMIT=5a5afc2bae8b55409ab36ba45be63fcb73f68993
UAM_SRC="$ROOT/external/uam-src"
UAM_BIN="$ROOT/external/bin/o2n-uam$EXE"
PATCH="$ROOT/tools/shaders/uam/o2n-uam.patch"
# v2.5.5
MIMALLOC_URL=https://github.com/microsoft/mimalloc
MIMALLOC_COMMIT=20b6189728baa066d555ab39982275c861b27994
MIMALLOC_SRC="$ROOT/external/mimalloc-src"
ALLOC="$ROOT/tools/shaders/uam/o2n_alloc.c"
XLATE_OUT="$ROOT/external/xlate"
VENV="$ROOT/external/shader-venv"
FORCE=0
UAM_ONLY=0
for a in "$@"; do
    case "$a" in
        --force) FORCE=1 ;;
        --uam-only) UAM_ONLY=1 ;;
        *) echo "usage: $0 [--force] [--uam-only]" >&2; exit 2 ;;
    esac
done

fail() {
    echo "shader-tools: $*" >&2
    exit 1
}

need() {
    command -v "$1" >/dev/null 2>&1 || fail "$1 is required ($2)"
}

mkdir -p "$ROOT/external/bin"

# A hash of the files a part is built from. MSYS2's sha256sum marks each
# file as read in binary ("<hash> *<path>"): its lines are written as on
# Linux, so the same source has the same stamp (and uam the same --o2n-id)
# on every system.
stamp_of() {
    { echo "$UAM_COMMIT"; find "$@" -type f -not -path '*/bin/*' -not -path '*/obj/*' \
          -not -name '*.pyc' -print0 | sort -z | xargs -0 "${O2N_SHA256[@]}" |
          sed -e 's|^\([0-9a-f]\{64\}\) \*|\1  |' -e "s|$ROOT/||"; } |
        sha256sum | cut -c1-16
}
stale() { # <output> <stamp file> <stamp>
    [ "$FORCE" = 1 ] || [ ! -e "$1" ] || [ "$(cat "$2" 2>/dev/null)" != "$3" ]
}
UAM_STAMP=$(stamp_of "$PATCH")
XLATE_SC="${O2N_XLATE_SELF_CONTAINED:-0}"
# -map-nolink: built with the folder's path mapped and without source link
# (below); an older build counts as stale.
XLATE_STAMP="$(stamp_of "$ROOT/tools/shaders/xlate" "$ROOT/third_party/ryujinx-shader")-sc$XLATE_SC-map-nolink"

# --- uam ---------------------------------------------------------------------
# mimalloc's object file, or files, for uam's link line. uam allocates a lot:
# with it, it needs a fifth less time for a typical shader and half for a
# large one than with the C library's allocator.
alloc_objs() {
    local dir="$ROOT/external/mimalloc-obj"
    if [ "$(git -C "$MIMALLOC_SRC" rev-parse HEAD 2>/dev/null)" != "$MIMALLOC_COMMIT" ]; then
        rm -rf "${MIMALLOC_SRC:?}"
        git init --quiet "$MIMALLOC_SRC"
        git -C "$MIMALLOC_SRC" fetch --quiet --depth 1 "$MIMALLOC_URL" "$MIMALLOC_COMMIT" || return 1
        git -C "$MIMALLOC_SRC" -c advice.detachedHead=false checkout --quiet FETCH_HEAD || return 1
    fi
    mkdir -p "$dir"
    local flags=(-O3 -DNDEBUG -w -I "$MIMALLOC_SRC/include" -c)
    if [ "$O2N_WINDOWS" = 1 ]; then
        # MI_MINGW_UCRT64: mimalloc starts from the program's TLS callbacks
        # alone, whichever C runtime the compiler takes. MI_WIN_USE_FIXED_TLS:
        # it keeps its heap in a slot of Windows' own, and the one __thread
        # variable left (a guard of its messages) becomes a plain one. Before
        # GCC 16 libgcc makes those, with malloc: mimalloc would wait for itself.
        "${CC:-cc}" "${flags[@]}" -DMI_MINGW_UCRT64=1 -DMI_WIN_USE_FIXED_TLS=1 -D__thread= \
            "$MIMALLOC_SRC/src/static.c" -o "$dir/mimalloc.o" || return 1
        "${CC:-cc}" "${flags[@]}" "$ALLOC" -o "$dir/o2n_alloc.o" || return 1
        [ -n "$O2N_CROSS" ] || dir="$(cygpath -m "$dir")"
        echo "$dir/o2n_alloc.o"
        local f
        for f in malloc calloc realloc free strdup _strdup _msize; do echo "-Wl,--wrap=$f"; done
    elif [ "$O2N_MACOS" = 1 ]; then
        "${CC:-cc}" "${flags[@]}" "$MIMALLOC_SRC/src/static.c" -o "$dir/mimalloc.o" || return 1
        "${CC:-cc}" "${flags[@]}" -fno-builtin "$ALLOC" -o "$dir/o2n_alloc.o" || return 1
        echo "$dir/o2n_alloc.o"
    else
        "${CC:-cc}" "${flags[@]}" -DMI_MALLOC_OVERRIDE -fno-builtin-malloc -fvisibility=hidden \
            -ftls-model=initial-exec "$MIMALLOC_SRC/src/static.c" -o "$dir/mimalloc.o" || return 1
    fi
    echo "$dir/mimalloc.o"
}
# How it is built counts too. Not part of uam's identity (--o2n-id): what it
# compiles is the same with any allocator, so shader packs stay as they are.
UAM_ALLOC="mimalloc $MIMALLOC_COMMIT $(declare -f alloc_objs | cat - "$ALLOC" | sha256sum | cut -c1-16)"

if stale "$UAM_BIN" "$UAM_BIN.stamp" "$UAM_STAMP" || stale "$UAM_BIN" "$UAM_BIN.alloc" "$UAM_ALLOC"; then
    need git "to fetch uam"
    if [ "$O2N_MACOS" = 1 ]; then
        # macOS's own bison is 2.3; Homebrew does not put its own on PATH.
        if command -v brew >/dev/null; then PATH="$(brew --prefix)/opt/bison/bin:$PATH"; fi
        # Homebrew's Python takes no packages: a folder of their own.
        if ! python3 -c 'import mako' 2>/dev/null || ! command -v meson >/dev/null; then
            uv="$ROOT/external/uam-venv"
            [ -x "$uv/bin/meson" ] || {
                python3 -m venv "$uv"
                "$uv/bin/python3" -m pip install --quiet -r "$ROOT/tools/shaders/uam/requirements.txt"
            } || fail "meson and mako for uam were not installed into external/uam-venv"
            PATH="$uv/bin:$PATH"
        fi
    fi
    need meson "to build uam"
    need ninja "to build uam"
    need "${CXX:-c++}" "to build uam"
    need bison "to build uam"
    case "$(bison --version | head -n 1)" in
        *" "[12].*) fail "bison 3 or newer is required to build uam (macOS: brew install bison)" ;;
    esac
    need flex "to build uam"
    python3 -c 'import mako' 2>/dev/null || fail "Python's mako module is required to build uam"
    if [ ! -e "$UAM_SRC/.git" ]; then # a file in a linked worktree
        echo "shader-tools: cloning uam into external/uam-src"
        git clone --quiet "$UAM_URL" "$UAM_SRC"
    fi
    git -C "$UAM_SRC" fetch --quiet origin
    git -C "$UAM_SRC" checkout --quiet --force "$UAM_COMMIT"
    git -C "$UAM_SRC" clean --quiet -fdx -e build
    git -C "$UAM_SRC" apply "$PATCH"
    # uam --o2n-id prints this source identity (not tracked: git clean
    # removes it with every build, and git diff of the patch leaves it out).
    printf '#define O2N_UAM_ID "%s"\n' "$UAM_STAMP" > "$UAM_SRC/source/o2n_id.h"
    # Linked anew with another allocator: ninja does not know its files.
    if [ "$FORCE" = 1 ] || [ "$(cat "$UAM_SRC/build/o2n-alloc" 2>/dev/null)" != "$UAM_ALLOC" ]; then
        rm -rf "${UAM_SRC:?}/build"
    fi
    if [ ! -f "$UAM_SRC/build/build.ninja" ]; then
        objs="$(alloc_objs | tr '\n' ' ')" || fail "mimalloc was not built"
        link="${LDFLAGS:-} $objs"
        cross=()
        if [ "$O2N_WINDOWS" = 1 ]; then
            # Static, so it needs no MinGW DLL (libstdc++, libgcc), and the
            # manifest, so it takes and opens paths in UTF-8.
            res="$(o2n_manifest_obj "$ROOT/external/win-res/o2n-manifest.o")"
            link="$link -static $res"
            if [ -n "$O2N_CROSS" ]; then
                args="'-static','$res'"
                for o in $objs; do args="$args,'$o'"; done
                cross=(--cross-file "$ROOT/scripts/windows/mingw.meson"
                       "-Dc_link_args=[$args]" "-Dcpp_link_args=[$args]")
            fi
        fi
        # The patch's meson.build links jemalloc where it is installed:
        # mimalloc takes its place, so pkg-config is to find none.
        # meson writes its errors to stdout: shown only when it fails.
        if ! out="$(PKG_CONFIG_LIBDIR="$UAM_SRC/no-packages" PKG_CONFIG_PATH='' LDFLAGS="$link" meson setup --buildtype=release ${cross[@]+"${cross[@]}"} "$UAM_SRC/build" "$UAM_SRC" 2>&1)"; then
            echo "$out" >&2
            fail "meson could not set up uam's build"
        fi
        echo "$UAM_ALLOC" > "$UAM_SRC/build/o2n-alloc"
    fi
    # The same binary from the same source at any time on this computer: a
    # shader pack build takes a uam of the same binary as the same, without
    # looking at changes.json. GCC's __DATE__ and __TIME__ take this. (Other
    # computers and compilers make other binaries of the same source.)
    SOURCE_DATE_EPOCH="$(git -C "$UAM_SRC" show -s --format=%ct HEAD)" ninja -C "$UAM_SRC/build"
    # The binary being replaced, by the hash shader pack builds keep it under
    # (o2n_shbuild.py file_hash) and the source it was built from: compile
    # records written before uam printed its source (--o2n-id) name only the
    # binary, and through this list a later uam still knows which of them its
    # changes leave as they are (tools/shaders/uam/changes.json).
    if [ -f "$UAM_BIN" ] && [ -s "$UAM_BIN.stamp" ]; then
        line="$(python3 -I -c 'import sys; sys.path.insert(0, sys.argv[1])
from o2n_shbuild import file_hash
print(file_hash([sys.argv[2]]))' "$ROOT/tools/shaders" "$UAM_BIN") $(cat "$UAM_BIN.stamp")"
        grep -qxF "$line" "$UAM_BIN.history" 2>/dev/null || echo "$line" >> "$UAM_BIN.history"
    fi
    # Renamed into place: a running compile keeps the old file.
    cp "$UAM_SRC/build/uam$EXE" "$UAM_BIN.tmp"
    o2n_sign "$UAM_BIN.tmp"
    mv -f "$UAM_BIN.tmp" "$UAM_BIN"
    echo "$UAM_STAMP" > "$UAM_BIN.stamp"
    echo "$UAM_ALLOC" > "$UAM_BIN.alloc"
    echo "shader-tools: built $UAM_BIN"
else
    echo "shader-tools: uam already built at $UAM_BIN"
fi
[ "$UAM_ONLY" = 1 ] && exit 0

# --- translator ----------------------------------------------------------------
# Without the .NET runtime beside it, it runs on an installed .NET 10: a newer
# one alone does not start it.
if [ "$XLATE_SC" = 0 ]; then
    need dotnet "the .NET 10 SDK, to build and run the translator"
    runtimes="$(dotnet --list-runtimes 2>/dev/null || true)"
    grep -q '^Microsoft\.NETCore\.App 10\.' <<< "$runtimes" || \
        fail "the .NET 10 runtime is required to run the translator (a newer .NET does not replace it)"
fi
if stale "$XLATE_OUT/o2n_xlate.dll" "$XLATE_OUT/.o2n-stamp" "$XLATE_STAMP"; then
    need dotnet "the .NET 10 SDK, to build the translator"
    sc=()
    if [ "$XLATE_SC" = 1 ]; then
        os=linux
        [ "$O2N_WINDOWS" = 0 ] || os=win
        [ "$O2N_MACOS" = 0 ] || os=osx
        case "$(uname -m)" in
            x86_64) rid=$os-x64 ;;
            aarch64 | arm64) rid=$os-arm64 ;;
            *) fail "no .NET runtime for $(uname -m)" ;;
        esac
        # No ICU on the user's system needed: the translator formats no text
        # by culture.
        sc=(-r "$rid" --self-contained true -p:InvariantGlobalization=true)
    fi
    # One kind at a time: a self-contained build leaves the runtime's files.
    rm -rf "${XLATE_OUT:?}"
    # No shared build servers: they outlive the build and hold the tree.
    # The same translator from the same source at every commit and in every
    # folder (packs translate again for another one): no commit in the
    # assembly's version, and the folder's path mapped to one name (an
    # assembly holds its .pdb's path, and the regular expression generator
    # names its types after a hash of its file's path). No source link: in a
    # git checkout it writes the repository's address and commit into the
    # .pdb, and the .dll carries the .pdb's checksum.
    case "$ROOT" in
        *[,\;=]*) fail "the translator build maps the path of $ROOT, which may not hold , ; or =" ;;
    esac
    # On Windows dotnet gets Windows paths, and MSYS2 converts none of its
    # arguments: the path it maps is the one the compiler sees, and /o2n
    # stays /o2n.
    NROOT="$(o2n_native_path "$ROOT")"
    sep=/
    if [ "$O2N_WINDOWS" = 1 ] && [ -z "$O2N_CROSS" ]; then sep='\'; fi
    MSYS2_ARG_CONV_EXCL='*' dotnet publish "$NROOT${sep}tools${sep}shaders${sep}xlate${sep}o2n_xlate.csproj" \
        -c Release --nologo -o "$(o2n_native_path "$XLATE_OUT")" \
        --artifacts-path "$NROOT${sep}external${sep}xlate-build" ${sc[@]+"${sc[@]}"} \
        -nodeReuse:false -p:UseSharedCompilation=false \
        -p:IncludeSourceRevisionInInformationalVersion=false "-p:PathMap=$NROOT=/o2n" \
        -p:EnableSourceLink=false -p:EmbedUntrackedSources=false
    if [ "$XLATE_SC" = 1 ]; then
        # The runtime's LTTng trace provider links liblttng-ust, which few
        # systems have; .NET runs without it. Windows: the QUIC library,
        # for a network the translator never uses (Linux's runtime has none).
        rm -f "$XLATE_OUT/libcoreclrtraceptprovider.so" "$XLATE_OUT/msquic.dll"
        dn="$(dirname "$(readlink -f "$(command -v dotnet)")")"
        dr="${DOTNET_ROOT:-}"
        if [ -n "$dr" ] && [ "$O2N_WINDOWS" = 1 ] && [ -z "$O2N_CROSS" ]; then
            dr="$(cygpath -u "$dr")"
        fi
        mkdir -p "$XLATE_OUT/licenses"
        for f in LICENSE.txt ThirdPartyNotices.txt; do
            src=""
            for d in "$dn" ${dr:+"$dr"} /usr/share/licenses/dotnet-runtime; do
                if [ -f "$d/$f" ]; then src="$d/$f"; break; fi
            done
            [ -n "$src" ] || fail "no $f of the .NET runtime: its licence goes with it"
            cp "$src" "$XLATE_OUT/licenses/dotnet-$f"
        done
    fi
    echo "$XLATE_STAMP" > "$XLATE_OUT/.o2n-stamp"
    echo "shader-tools: built $XLATE_OUT/o2n_xlate.dll"
else
    echo "shader-tools: translator already built at $XLATE_OUT/o2n_xlate.dll"
fi

# --- extractor's Python ------------------------------------------------------
# Built on Linux for Windows: the package brings Windows' (build-windows.sh).
[ -n "$O2N_CROSS" ] && exit 0
VPY="$VENV/bin/python3"
PY=(python3)
if [ "$O2N_WINDOWS" = 1 ]; then
    VPY="$VENV/Scripts/python.exe"
    # Windows' own Python (the py launcher), as the engine's setup step
    # makes it: pip has its lz4 and zstd packages built for it, not for
    # MSYS2's.
    command -v py >/dev/null 2>&1 && PY=(py -3)
fi
if [ "$FORCE" = 1 ] || [ ! -x "$VPY" ]; then
    "${PY[@]}" -m venv "$VENV"
    # lz4, and backports.zstd before Python 3.14, at pinned versions.
    "$VPY" -m pip install --quiet -r "$ROOT/tools/shaders/requirements.txt" ||
        echo "shader-tools: warning: tools/shaders/requirements.txt was not installed; the extractor falls back to a slow pure-Python LZ4 and skips zstd-compressed files (and lists them)" >&2
    echo "shader-tools: Python for the extractor in $VENV"
else
    echo "shader-tools: extractor Python already in $VENV"
fi
