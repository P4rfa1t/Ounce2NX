#!/usr/bin/env bash
# Checks a zip from scripts/build-windows.sh: unpacked, its payload installed
# into an empty data folder as the app's first start does it, then the
# checkout's own checks (doctor), the extractor's packages and Python's own
# modules, the translator's self-test, a compute shader through the compiler,
# two small movies through ffmpeg, and the other tools' start. No window
# opens: that part is checked by hand (docs/gui.md, "Windows").
#
# On Linux the programs run in Wine, in a Wine folder made here and deleted
# afterwards; in MSYS2's or Git's shell on Windows itself. Ubuntu 24.04's Wine
# (9.0) is too old: it lacks CopyFile2, which Python copies files with. The
# zip's own Python runs the checks and writes their result to a file: a
# wrapper around Wine may lose an exit code.
#
# usage: scripts/test-windows.sh <Ounce2NX-windows-x86_64.zip>
set -euo pipefail

ZIP="$(readlink -f "${1:?usage: $0 <Ounce2NX-windows-x86_64.zip>}")"
fail() {
    echo "test-windows: FAIL: $*" >&2
    exit 1
}
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*)
        run() { "$@"; }
        # -l: a TEMP with a short name (RUNNER~1) in its long form, as Python
        # gives paths back.
        native() { cygpath -w -l "$1"; }
        # Windows' own tar: not every Git brings unzip.
        unpack() { "$(cygpath -u "$SYSTEMROOT")/System32/tar.exe" -xf "$(native "$1")" -C "$(native "$2")"; }
        ;;
    *)
        command -v wine >/dev/null || fail "Wine is needed on Linux"
        # Its own Wine and home folder, so nothing lands in the user's, and
        # no screen: nothing here opens a window.
        mkdir -p "$T/wine/home"
        export HOME="$T/wine/home" WINEPREFIX="$T/wine/prefix" WINEDEBUG=-all
        export WINEDLLOVERRIDES="winemenubuilder.exe,mshtml=d"
        unset DISPLAY WAYLAND_DISPLAY
        run() { wine "$@"; }
        native() { printf 'Z:%s\n' "${1//\//\\}"; }
        unpack() { unzip -q "$1" -d "$2"; }
        # Without mscoree here, so that Wine does not ask for Mono. .NET
        # programs need it later.
        WINEDLLOVERRIDES="$WINEDLLOVERRIDES;mscoree=d" run wineboot -i >"$T/wine/log" 2>&1 ||
            { cat "$T/wine/log" >&2; fail "Wine does not start"; }
        ;;
esac

mkdir "$T/zip"
unpack "$ZIP" "$T/zip"
[ "$(ls "$T/zip")" = Ounce2NX ] || fail "the zip does not hold one folder, Ounce2NX"

cat > "$T/check.py" <<'EOP'
import glob, json, os, subprocess, sys, zipfile
app, work = sys.argv[1:3]
payload = os.path.join(app, "payload")


def need(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def run(argv, what, rc=0):
    r = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="replace")
    need(rc is None or r.returncode == rc, "%s (exit code %d)\n%s\n%s" % (
        what, r.returncode, r.stdout[-2000:], r.stderr[-2000:]))
    return r.stdout + r.stderr


def result(out, what):
    for line in out.splitlines():
        d = json.loads(line) if line.startswith("{") else {}
        if d.get("t") == "result":
            return d["data"]
    need(False, what + " gave no result\n" + out[-2000:])


def main():
    lic = "resources/licenses/"
    for f in ("Ounce2NX.exe", "engine/o2n_fetch.py", lic + "README.txt", lic + "Ounce2NX.txt",
              lic + "borealis-NOTICE.txt", lic + "SDL2.txt", lic + "python/LICENSE.cpython.txt",
              lic + "python/LICENSE.openssl-3.txt", lic + "lz4-library.txt",
              lic + "mingw-w64-runtime.txt", lic + "winpthreads.txt", "payload/payload.json",
              "payload/python/python.exe", "payload/python/LICENSE.txt"):
        need(os.path.isfile(os.path.join(app, *f.split("/"))), f + " is missing")
    for f in ("hacbrewpack-source-*.zip", "ffmpeg-source-*.zip", "libusb-source-*.zip"):
        need(glob.glob(os.path.join(payload, f)), f + " is missing")
    py = os.path.join(payload, "python")
    files = [os.path.relpath(os.path.join(d, f), py) for d, _, fs in os.walk(py) for f in fs]
    need(not [f for f in files if "tkinter" in f.lower()], "the Python still holds tkinter")

    # Windows takes 260 characters a path: the longest while the first start
    # unpacks. The app's folder in AppData\Local has 31, the user's name 20.
    base = 31 + 20
    with zipfile.ZipFile(os.path.join(payload, "source.zip")) as z:
        source = max(len(n.split("/", 1)[1]) for n in z.namelist())
    longest = base + max(len(r"\checkouts\.o2n-app-12345678\tree" "\\") + source,
                         len(r"\python\.o2n-python-12345678\python" "\\") + max(map(len, files)))
    need(longest < 256, "a path of %d characters at the first start" % longest)

    # The first start.
    data = os.path.join(work, "data")
    done = result(run([os.path.join(py, "python.exe"), "-I", "-X", "utf8",
                       os.path.join(app, "engine", "o2n_fetch.py"), "bundled", payload, data],
                      "the payload does not install"), "the install")
    repo, python = done["dir"], done["python"]
    need(os.path.normcase(repo).startswith(os.path.normcase(data)) and
         os.path.normcase(python).startswith(os.path.normcase(data)),
         "the install points outside its folder: %s, %s" % (repo, python))
    # The toolkit's licence texts (scripts/build-toolkit.py).
    for f in ("README.txt", "libnx.txt", "newlib.txt", "hacBrewPack.txt", "mbedtls.txt", "uam.txt",
              "switch-tools.txt", "FFmpeg.txt", "FFmpeg-LGPL-2.1.txt", "libvpx-PATENTS.txt",
              "libusb.txt", "mingw-w64-runtime.txt", "winpthreads.txt",
              "Ryujinx.txt", "dotnet.txt"):
        need(os.path.isfile(os.path.join(repo, "build", "licenses", f)),
             "the toolkit lacks build/licenses/" + f)

    checks = {c["id"]: c for c in result(run(
        [python, "-I", "-X", "utf8", os.path.join(repo, "tools", "engine", "o2n_engine.py"),
         "--repo", repo, "doctor"], "doctor", None), "doctor")["checks"]}
    for n in sorted(checks):
        print("  %-14s %-8s %s" % (n, checks[n]["status"], checks[n].get("detail", "")[:90]))
    bad = [n for n in ("python", "runtime", "settings_app", "hacbrewpack", "switch_tools",
                       "shader_tools", "shader_python", "dotnet", "ffmpeg", "astc")
           if checks.get(n, {}).get("status") != "ok"]
    need(not bad, "not ready: " + ", ".join(bad))
    need(checks["dotnet"].get("detail") == "bundled", "the translator's .NET is not its own")
    need(checks["ffmpeg"].get("detail") == os.path.join(repo, "external", "bin", "ffmpeg.exe"),
         "the movies would not use the zip's ffmpeg")

    tools = os.path.join(repo, "external", "bin")
    print("  " + run([python, "-I", "-X", "utf8", "-c", """
import ctypes, importlib, os, sys
import lz4.block
from backports import zstd
data = b"Ounce2NX " * 999
assert lz4.block.decompress(lz4.block.compress(data)) == data
assert zstd.decompress(zstd.compress(data)) == data
# Each of Python's own compiled modules finds its DLLs.
names = sorted(f[:-4] for f in os.listdir(os.path.join(sys.base_prefix, "DLLs"))
               if f.endswith(".pyd") and "test" not in f)
for n in names:
    importlib.import_module(n)
usb = ctypes.WinDLL(sys.argv[1])
usb.libusb_strerror.restype = ctypes.c_char_p
assert usb.libusb_strerror(0) == b"Success"
print("%d compiled modules, lz4, zstd and libusb load" % len(names))
""", os.path.join(tools, "libusb-1.0.dll")], "Python's modules").strip())

    out = run([os.path.join(repo, "external", "xlate", "o2n_xlate.exe"), "selftest"],
              "the translator's self-test")
    need(", 0 wrong" in out, "the translator's self-test says\n" + out)
    uam = os.path.join(tools, "o2n-uam.exe")
    glsl, dksh = os.path.join(work, "t.comp"), os.path.join(work, "t.dksh")
    with open(glsl, "w") as f:
        f.write("""#version 460
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { float v[]; };
void main() { v[gl_GlobalInvocationID.x] *= 2.0; }
""")
    run([uam, "-s", "comp", "-o", dksh, glsl], "the compiler does not compile a compute shader")
    need(os.path.getsize(dksh) > 0, "the compiler wrote nothing")
    # Shader pack builds go by uam's source id (tools/shaders/uam/changes.json).
    with open(os.path.join(repo, "tools", "shaders", "uam", "changes.json")) as f:
        want = json.load(f)["changes"][-1]["id"]
    got = run([uam, "--o2n-id"], "the compiler's source id").strip()
    need(got == want, "the compiler's source id is %r, changes.json's newest %s" % (got, want))
    os.environ["MIMALLOC_VERBOSE"] = "1"
    got = run([uam, "--o2n-id"], "the compiler's allocator").count("mimalloc: v")
    need(got == 1, "the compiler's fast allocator starts %d times, not once" % got)
    del os.environ["MIMALLOC_VERBOSE"]
    # Frame generation's file can be made with this compiler: its code is the
    # one the converter's lists are from (tools/lsfg_convert/known.py).
    run([python, "-I", "-X", "utf8", "-c", """import sys
sys.path.insert(0, sys.argv[1])
from lsfg_convert import convert, known
code = convert.uam_code(sys.argv[2])
if code != known.UAM_CODE:
    sys.exit("other code: %s, not %s" % (code, known.UAM_CODE))
""", os.path.join(repo, "third_party", "limitlessnx", "tools"), uam],
        "the compiler does not make frame generation's shaders")
    for t in ("hacbrewpack", "npdmtool", "nacptool"):
        need(run([os.path.join(tools, t + ".exe")], t, None).strip(), t + " does not start")
    need("libvpx-vp9" in run([os.path.join(tools, "ffmpeg.exe"), "-hide_banner", "-encoders"], "ffmpeg"),
         "ffmpeg has no VP9 encoder")
    need(b"no jobs" in subprocess.run([os.path.join(tools, "o2n-astc.exe")], input=b"",
                                      capture_output=True).stderr, "the picture converter does not start")
    print("  longest path at the first start: %d characters" % longest)


try:
    main()
    end = "ok"
except SystemExit as e:
    end = str(e)
except BaseException as e:
    end = "FAIL: %s: %s" % (type(e).__name__, e)
with open(os.path.join(work, "result.txt"), "w", encoding="utf-8") as f:
    f.write(end + "\n")
EOP
# Its folder has a space and other letters, as a user's may.
mkdir "$T/Prüfung 日本"
WORK="$T/Prüfung 日本"
mv "$T/zip/Ounce2NX" "$WORK/app folder"
run "$WORK/app folder/payload/python/python.exe" -I -X utf8 "$(native "$T/check.py")" \
    "$(native "$WORK/app folder")" "$(native "$WORK")" 2>"$T/err.txt" || true
[ -f "$WORK/result.txt" ] || { cat "$T/err.txt" >&2; fail "the checks did not run"; }
end="$(tr -d '\r' < "$WORK/result.txt")"
[ "$end" = ok ] || fail "${end#FAIL: }"
echo "test-windows: ok ($(basename "$ZIP"))"
