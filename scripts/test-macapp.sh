#!/usr/bin/env bash
# Checks a zip from scripts/build-macapp.sh on a Mac: unpacked, its signature,
# its payload installed into an empty home folder as the app's first start
# does it, then the checkout's own checks (doctor), every program's and
# library's needs (scripts/o2n_macho.py), the extractor's packages and
# Python's own modules, the translator's self-test, a compute shader through
# the compiler, two small movies through ffmpeg, and the other tools' start.
# None of the computer's own tools are used but macOS' (the PATH an app
# started from Finder has).
#
# usage: scripts/test-macapp.sh [--window DIR] <Ounce2NX-macos-arm64-beta.zip>
#   --window   also starts the app itself, which installs its payload on its
#              own, then once more the way Finder does it, and leaves pictures
#              of its window in DIR (.ppm). Needs a screen
set -euo pipefail

fail() {
    echo "test-macapp: FAIL: $*" >&2
    exit 1
}
usage="usage: $0 [--window DIR] <Ounce2NX-macos-arm64-beta.zip>"
SHOTS=""
if [ "${1:-}" = --window ]; then
    mkdir -p "${2:?$usage}"
    SHOTS="$(cd "$2" && pwd -P)"
    shift 2
fi
ZIP="${1:?$usage}"
[ -f "$ZIP" ] || fail "$ZIP is missing"
[ "$(uname -s)" = Darwin ] || fail "runs on a Mac only"
ZIP="$(cd "$(dirname "$ZIP")" && pwd -P)/$(basename "$ZIP")"
T="$(mktemp -d)"
T="$(cd "$T" && pwd -P)" # /var is a link to /private/var
trap 'rm -rf "${T:?}"' EXIT

mkdir "$T/zip" "$T/user" "$T/tmp"
ditto -x -k "$ZIP" "$T/zip"
[ "$(ls -A "$T/zip")" = Ounce2NX.app ] || fail "the zip does not hold one app, Ounce2NX.app"
# Its folder has a space and other letters, as a user's may.
WORK="$T/Prüfung 日本"
mkdir "$WORK"
mv "$T/zip/Ounce2NX.app" "$WORK/"
APP="$WORK/Ounce2NX.app"

codesign --verify --deep --strict "$APP" || fail "the app's signature does not hold"
plutil -lint -s "$APP/Contents/Info.plist" || fail "Info.plist is not valid"
for key in CFBundleExecutable CFBundleIconFile CFBundleIdentifier LSMinimumSystemVersion; do
    plutil -extract "$key" raw -o - "$APP/Contents/Info.plist" >/dev/null ||
        fail "Info.plist has no $key"
done

cat > "$T/check.py" <<'EOP'
import glob, json, os, subprocess, sys
app, work, data = sys.argv[1:4]
res = os.path.join(app, "Contents", "Resources")
payload = os.path.join(res, "payload")


def need(ok, what):
    if not ok:
        raise SystemExit("test-macapp: FAIL: " + what)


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


lic = "Resources/resources/licenses/"
for f in ("MacOS/Ounce2NX", "Resources/Ounce2NX.icns", "Resources/engine/o2n_fetch.py",
          lic + "README.txt", lic + "Ounce2NX.txt", lic + "borealis-NOTICE.txt", lic + "SDL2.txt",
          lic + "python/LICENSE.cpython.txt", lic + "python/LICENSE.openssl-3.txt",
          lic + "lz4-library.txt", "Resources/payload/payload.json"):
    need(os.path.isfile(os.path.join(app, "Contents", *f.split("/"))), f + " is missing")
for f in ("hacbrewpack-source-*.zip", "ffmpeg-source-*.zip", "libusb-source-*.zip"):
    need(glob.glob(os.path.join(payload, f)), f + " is missing")
for d, _, names in os.walk(os.path.join(payload, "python")):
    for n in names:
        need(not n.startswith(("_dbm", "_tkinter", "libtcl", "libtk")), "Python still holds " + n)

# The first start.
done = result(run([os.path.join(payload, "python", "bin", "python3"), "-I", "-B", "-X", "utf8",
                   os.path.join(res, "engine", "o2n_fetch.py"), "bundled", payload, data],
                  "the payload does not install"), "the install")
repo, python = done["dir"], done["python"]
need(repo.startswith(data + "/") and python.startswith(data + "/"),
     "the install points outside its folder: %s, %s" % (repo, python))
run(["/usr/bin/codesign", "--verify", "--deep", "--strict", "--verbose=2", app],
    "the first start changed the app: its signature no longer holds")
# The toolkit's licence texts (scripts/build-toolkit.py).
for f in ("README.txt", "libnx.txt", "newlib.txt", "hacBrewPack.txt", "mbedtls.txt", "uam.txt",
          "switch-tools.txt", "FFmpeg.txt", "FFmpeg-LGPL-2.1.txt", "libvpx-PATENTS.txt",
          "libusb.txt", "Ryujinx.txt", "dotnet.txt"):
    need(os.path.isfile(os.path.join(repo, "build", "licenses", f)),
         "the toolkit lacks build/licenses/" + f)

checks = {c["id"]: c for c in result(run(
    [python, "-I", "-X", "utf8", os.path.join(repo, "tools", "engine", "o2n_engine.py"),
     "--repo", repo, "doctor"], "doctor", None), "doctor")["checks"]}
for n in sorted(checks):
    print("  %-14s %-8s %s" % (n, checks[n]["status"], checks[n].get("detail", "")[:90]))
bad = [n for n in ("python", "runtime", "settings_app", "hacbrewpack", "switch_tools",
                   "shader_tools", "shader_python", "dotnet", "ffmpeg", "astc", "usb")
       if checks.get(n, {}).get("status") != "ok"]
need(not bad, "not ready: " + ", ".join(bad))
tools = os.path.join(repo, "external", "bin")
need(checks["dotnet"].get("detail") == "bundled", "the translator's .NET is not its own")
for n, f in (("ffmpeg", "ffmpeg"), ("usb", "libusb-1.0.dylib")):
    need(checks[n].get("detail") == os.path.join(tools, f), "%s is not the app's: %s" % (
        n, checks[n].get("detail")))

# Every program and library, in the app and installed.
sys.path.insert(0, os.path.join(repo, "scripts"))
import o2n_macho  # noqa: E402
n, faults = 0, []
for f in o2n_macho.walk([app, data]):
    if not os.path.islink(f) and o2n_macho.read(f):
        n += 1
        faults += o2n_macho.faults(os.path.relpath(f, work), f, "arm64")
need(n > 20 and not faults, "%d programs and libraries, and:\n  %s" % (n, "\n  ".join(faults)))
print("  %d programs and libraries run on macOS %d.%d and newer" % ((n,) + o2n_macho.OLDEST))

print("  " + run([python, "-I", "-X", "utf8", "-c", """
import importlib, os, sys
import lz4.block
from backports import zstd
data = b"Ounce2NX " * 999
assert lz4.block.decompress(lz4.block.compress(data)) == data
assert zstd.decompress(zstd.compress(data)) == data
# Each of Python's own compiled modules finds its libraries.
own = os.path.join(os.path.dirname(os.__file__), "lib-dynload")
names = sorted(f.split(".")[0] for f in os.listdir(own) if f.endswith(".so") and "test" not in f)
names += ["bz2", "ctypes", "hashlib", "lzma", "sqlite3", "ssl", "zlib"]
for n in names:
    importlib.import_module(n)
import ssl
assert ssl.create_default_context().cert_store_stats()["x509_ca"] > 0, "no certificates"
sys.path.insert(0, sys.argv[1])
import o2n_nspinstall
usb = o2n_nspinstall.load_libusb()
assert usb._name.startswith(sys.argv[2] + "/"), usb._name
print("%d compiled modules, lz4, zstd, certificates and libusb load" % len(names))
""", os.path.join(repo, "scripts"), tools], "Python's modules").strip())
# No console is connected here: USB says so, after libusb looked for one.
out = run([python, "-I", "-X", "utf8", os.path.join(repo, "scripts", "sdftp.py"), "--via", "usb",
           "ls", "/switch"], "a USB copy without a console", None)
need("Traceback" not in out, "a USB copy without a console breaks\n" + out[-2000:])
print("  USB without a console: " + (out.strip().splitlines() or [""])[-1][:150])

out = run([os.path.join(repo, "external", "xlate", "o2n_xlate"), "selftest"],
          "the translator's self-test")
need(", 0 wrong" in out, "the translator's self-test says\n" + out)
uam = os.path.join(tools, "o2n-uam")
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
os.environ["MIMALLOC_VERBOSE"] = "1"
n = run([uam, "--o2n-id"], "the compiler's allocator").count("mimalloc: v")
need(n == 1, "the compiler's fast allocator starts %d times, not once" % n)
del os.environ["MIMALLOC_VERBOSE"]
need(got == want, "the compiler's source id is %r, changes.json's newest %s" % (got, want))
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
    need(run([os.path.join(tools, t)], t, None).strip(), t + " does not start")
need("libvpx-vp9" in run([os.path.join(tools, "ffmpeg"), "-hide_banner", "-encoders"], "ffmpeg"),
     "ffmpeg has no VP9 encoder")
need(b"no jobs" in subprocess.run([os.path.join(tools, "o2n-astc")], input=b"",
                                  capture_output=True).stderr, "the picture converter does not start")
EOP
# What a program started from Finder has, and an empty home folder.
finder=(env -i "HOME=$T/user" "TMPDIR=$T/tmp/" "USER=${USER:-user}" PATH=/usr/bin:/bin:/usr/sbin:/sbin)
py="$APP/Contents/Resources/payload/python/bin/python3"
"${finder[@]}" "$py" -I -B -X utf8 "$T/check.py" \
    "$APP" "$WORK" "$T/data" || fail "see above"

if [ -n "$SHOTS" ]; then
    ended() {  # ended <pid> <log> <picture>: waits for the app, which made it
        local n=0 rc=0
        while kill -0 "$1" 2>/dev/null; do
            n=$((n + 1))
            if [ "$n" -gt 180 ]; then
                pkill -f "$APP/Contents/MacOS/Ounce2NX" || true
                tail -n 40 "$2" >&2
                fail "the app did not end within 3 minutes"
            fi
            sleep 1
        done
        wait "$1" || rc=$?
        if [ "$rc" != 0 ] || [ ! -s "$3" ]; then
            tail -n 40 "$2" >&2
            fail "the app's window (exit code $rc)"
        fi
    }
    # Its first start in a home folder of its own, up to the first page.
    cat > "$T/window.script" <<'EOP'
wait 300
shot 1-start
wait 60000
shot 2-installed
quit
EOP
    "${finder[@]}" O2N_UI_SCRIPT="$T/window.script" O2N_UI_SHOTS="$SHOTS" \
        "$APP/Contents/MacOS/Ounce2NX" >"$SHOTS/app.log" 2>&1 &
    ended $! "$SHOTS/app.log" "$SHOTS/2-installed.ppm"
    [ -d "$T/user/Library/Ounce2NX" ] || fail "the app's first start installed nothing"
    # The next one, started by macOS as from Finder.
    printf 'wait 5000\nshot 3-finder\nquit\n' > "$T/window.script"
    : > "$SHOTS/finder.log"
    open -W -n --env "HOME=$T/user" --env "O2N_UI_SCRIPT=$T/window.script" \
        --env "O2N_UI_SHOTS=$SHOTS" --stdout "$SHOTS/finder.log" --stderr "$SHOTS/finder.log" \
        "$APP" &
    ended $! "$SHOTS/finder.log" "$SHOTS/3-finder.ppm"
    codesign --verify --deep --strict --verbose=2 "$APP" ||
        fail "the app changed itself: its signature no longer holds"
    grep -o 'sdl: GL .*' "$SHOTS/app.log" | sed 's/^/  /' || true
    # A window that draws nothing has one colour.
    "$py" -I -B -c '
import sys
for p in sys.argv[1:]:
    with open(p, "rb") as f:
        f.readline()
        size = f.readline().decode().split()
        f.readline()
        px = f.read()
    n = len({px[i:i + 3] for i in range(0, len(px), 3)})
    print("  %s: %s, %d colours" % (p.rsplit("/", 1)[1], " x ".join(size), n))
    if n < 20:
        sys.exit("an empty window")
' "$SHOTS/1-start.ppm" "$SHOTS/2-installed.ppm" "$SHOTS/3-finder.ppm" || fail "the app's window shows nothing"
fi
echo "test-macapp: ok ($(basename "$ZIP"), macOS $(sw_vers -productVersion))"
