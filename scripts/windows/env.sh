# Sourced by the build scripts: what differs in a build for Windows and on
# macOS. For Windows they run in MSYS2's MINGW64 shell on Windows, or on
# Linux with the MinGW-w64 cross compiler and O2N_TARGET=windows, in a
# checkout of its own (external/ holds the tools of one system). For macOS
# they run on a Mac with Xcode's command line tools; its bash is 3.2, where
# an empty array counts as unset: ${a[@]+"${a[@]}"}.
#   O2N_WINDOWS                1 for Windows, else 0
#   O2N_MACOS                  1 on macOS, else 0
#   O2N_CROSS                  the cross compiler's prefix
#                              (x86_64-w64-mingw32), empty on Windows itself
#   EXE                        .exe for Windows, else empty
#   CC, CXX, AR, RANLIB, NM, WINDRES   the cross compiler's, on Linux
#   O2N_CONFIGURE              configure's arguments for it (an array). Both
#                              systems are named, so configure runs none of
#                              its test programs: Linux may start a .exe in
#                              Wine, in the user's own Wine folder
#   O2N_SHA256                 the command that prints SHA-256 sums (an array:
#                              xargs takes no function)
#   sha256sum, nproc           macOS: functions that do the same (its own
#                              sha256sum, from macOS 15 on, takes other
#                              options)
#   o2n_native_path PATH       PATH as the programs of this computer take it
#                              (D:\... on Windows)
#   o2n_sign FILE              macOS: signs a program anew, for this computer
#                              only ("ad hoc"). Apple silicon starts none
#                              whose signature is missing or no longer fits
#   o2n_manifest_obj OBJECT    compiles scripts/windows/o2n.rc (the UTF-8
#                              code page, scripts/windows/o2n.manifest) into
#                              OBJECT, to link into a program; prints its
#                              path as the compiler takes it (D:/...)
O2N_CROSS=
O2N_CONFIGURE=()
O2N_MACOS=0
O2N_SHA256=(sha256sum)
case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*) O2N_WINDOWS=1; EXE=.exe ;;
    Darwin) O2N_WINDOWS=0; EXE=; O2N_MACOS=1 ;;
    *) O2N_WINDOWS=0; EXE= ;;
esac
if [ "$O2N_MACOS" = 1 ]; then
    # The oldest macOS the programs run on (scripts/o2n_macho.py checks it).
    export MACOSX_DEPLOYMENT_TARGET=12.0
    O2N_SHA256=(shasum -a 256)
    sha256sum() { shasum -a 256 "$@"; }
    command -v nproc >/dev/null || nproc() { getconf _NPROCESSORS_ONLN; }
fi
if [ "${O2N_TARGET:-}" = windows ] && [ "$O2N_WINDOWS" = 0 ]; then
    O2N_WINDOWS=1; EXE=.exe
    O2N_CROSS=x86_64-w64-mingw32
    O2N_CONFIGURE=("--host=$O2N_CROSS" "--build=$(uname -m)-linux-gnu")
    command -v "$O2N_CROSS-g++" >/dev/null || {
        echo "O2N_TARGET=windows needs the MinGW-w64 compiler ($O2N_CROSS-g++)" >&2; exit 1; }
    ext="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/external"
    for f in bin/hacbrewpack bin/o2n-uam xlate/o2n_xlate xlate/libcoreclr.so; do
        if [ -e "$ext/$f" ]; then
            echo "external/$f is Linux's: build for Windows in a checkout of its own" >&2
            exit 1
        fi
    done
    export CC="$O2N_CROSS-gcc" CXX="$O2N_CROSS-g++" AR="$O2N_CROSS-ar" \
        RANLIB="$O2N_CROSS-ranlib" NM="$O2N_CROSS-nm" WINDRES="$O2N_CROSS-windres"
elif [ -n "${O2N_TARGET:-}" ] && [ "${O2N_TARGET}" != windows ]; then
    echo "O2N_TARGET=$O2N_TARGET: only windows is known" >&2
    exit 1
fi

o2n_native_path() {
    if [ "$O2N_WINDOWS" = 1 ] && [ -z "$O2N_CROSS" ]; then
        cygpath -w "$1"
    else
        printf '%s\n' "$1"
    fi
}

o2n_sign() {
    [ "$O2N_MACOS" = 0 ] || codesign --force --sign - "$1" 2>/dev/null ||
        { echo "codesign cannot sign $1" >&2; return 1; }
}

o2n_manifest_obj() {
    local here
    here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
    mkdir -p "$(dirname "$1")"
    "${WINDRES:-windres}" -I "$here" -O coff -o "$1" "$here/o2n.rc" || return 1
    if [ -n "$O2N_CROSS" ]; then printf '%s\n' "$1"; else cygpath -m "$1"; fi
}
