#!/usr/bin/env python3
"""Packs the prebuilt tools of this checkout for one system, for a GitHub
release: dist/ounce2nx-toolkit-<os>-<arch>.zip and dist/SHA256SUMS. The
desktop app's download helper (tools/engine/o2n_fetch.py) installs it into a
checkout of the same commit.

usage: scripts/build-toolkit.py [--commit SHA] [--out DIR] [--allow-libs]
       scripts/build-toolkit.py --check FILE...   (this system's checks below
                                                   on other binaries: the app's)

It holds what a user would otherwise build with devkitPro, meson and the
.NET SDK:

  build/o2n-game.nso, build/Ounce2NX.nro      the runtime and the settings app
                                              (make; the same on every system).
                                              A runtime built without
                                              Ounce2NX's uam (its present
                                              upscalers off) is refused
  external/bin/hacbrewpack, npdmtool,         the NSP tools (scripts/
  nacptool                                    build-hacbrewpack.sh, devkitPro's
                                              switch-tools; on Windows and
                                              macOS scripts/build-switch-
                                              tools.sh)
  external/bin/o2n-uam                        the shader compiler (make
                                              shader-tools)
  external/bin/ffmpeg, ffprobe                for the movies (scripts/build-
                                              ffmpeg.sh); their source zip goes
                                              beside the toolkit (LGPL-2.1)
  external/bin/o2n-astc                       for the menu pictures (scripts/
                                              build-astc.sh)
  external/bin/libusb-1.0.dll, .dylib         Windows and macOS: libusb, for USB
                                              (scripts/build-libusb.sh; Linux
                                              uses the system's). Its source zip
                                              goes beside the toolkit (LGPL-2.1)
  external/xlate/                             the shader translator with the .NET
                                              runtime beside it (O2N_XLATE_SELF_
                                              CONTAINED=1 make shader-tools): it
                                              needs no .NET on the user's system
  build/licenses/                             the licence texts of all of these,
                                              with an index (scripts/collect-
                                              licenses.py)
  manifest.json                              the commit, the system, a SHA-256
                                              per file, the sources of the
                                              third-party binaries

Beside it, dist/hacbrewpack-source-<commit>.zip: the source of the
hacBrewPack the binary was built from (GPL-2.0: it goes into the same
release as the binary): its commit, the Mbed TLS archive it was built
against and scripts/build-hacbrewpack.sh.

The extractor's Python is not in it: a venv holds absolute paths. The app
makes it on the user's machine from tools/shaders/requirements.txt, or
brings its own (the AppImage, scripts/build-appimage.sh; the Windows zip,
scripts/build-windows.sh; the macOS app, scripts/build-macapp.sh).

On Linux, O2N_TARGET=windows packs the Windows tools that the build scripts
made there with the same setting (scripts/windows/env.sh).

On Linux every binary may link only the C and C++ runtimes (a plain system
has nothing else), and may need no newer glibc and libstdc++ than Ubuntu
22.04 has (GLIBC_2.35, GLIBCXX_3.4.30; checked with binutils' objdump). So
build a release's tools on such a system. On Windows every
program may import only the DLLs of Windows itself or ones beside it (the
.NET runtime's): the build scripts link the MinGW runtime statically. On
both build hosts those are checked against the inbox DLL list in
scripts/o2n_pe.py. On macOS every program may link only macOS' own libraries or ones beside it, runs on macOS 12 or newer and is
signed, at least ad hoc (scripts/o2n_macho.py).
--allow-libs skips these checks, for a local test only.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import zipfile
from pathlib import Path

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import o2n_macho  # noqa: E402
import o2n_nso  # noqa: E402
import o2n_pe  # noqa: E402
import o2n_avc_source  # noqa: E402

# Windows' tools: on Windows, and on Linux where the build scripts made them.
CROSS = os.name != "nt" and os.environ.get("O2N_TARGET") == "windows"
WINDOWS = CROSS or os.name == "nt"
MACOS = sys.platform == "darwin"
EXE = ".exe" if WINDOWS else ""
# The libusb the toolkit carries (Install over USB; on macOS, USB copies):
# these systems have none.
LIBUSB = "libusb-1.0.dll" if WINDOWS else "libusb-1.0.dylib" if MACOS else None
# Libraries every Linux system has.
PLAIN_LIBS = re.compile(r"^(linux-vdso\.so\.1|linux-gate\.so\.1|ld-linux[-\w.]*\.so\.\d|"
                        r"libc\.so\.6|libm\.so\.6|libstdc\+\+\.so\.6|libgcc_s\.so\.1|"
                        r"libpthread\.so\.0|libdl\.so\.2|librt\.so\.1)$")


def die(msg):
    sys.exit("build-toolkit: " + msg)


def system_tag():
    if CROSS:
        return "windows", "x86_64"
    # The same spelling as o2n_fetch.system_tag().
    sys.path.insert(0, os.path.join(ROOT, "tools", "engine"))
    import o2n_fetch
    return o2n_fetch.system_tag()


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def devkitpro_tool(name):
    own = os.path.join(ROOT, "external", "bin", name + EXE)
    if os.path.isfile(own):
        return own
    if WINDOWS:
        return None  # use the pinned Windows tools
    found = shutil.which(name)
    if found:
        return found
    dkp = os.environ.get("DEVKITPRO", "/opt/devkitpro")
    p = os.path.join(dkp, "tools", "bin", name + EXE)
    return p if os.path.isfile(p) else None


def windows_switch_tools():
    """Record and verify the pinned source revision of the Windows switch-tools."""
    script = Path(ROOT, "scripts", "build-switch-tools.sh").read_text(encoding="utf-8")
    url = re.search(r"^ST_URL=(\S+)$", script, re.M)
    commit = re.search(r"^ST_COMMIT=([a-f0-9]{40})$", script, re.M)
    if not url or not commit:
        die("scripts/build-switch-tools.sh does not name a URL and commit")
    revision = commit[1]
    for tool in ("npdmtool", "nacptool"):
        if CROSS:
            valid = "commit " + revision[:12] + "," in built_version("switch-tools.version")
        else:
            valid = built_version(tool + ".exe.commit") == revision
        if not valid:
            die("run scripts/build-switch-tools.sh to build %s.exe at %s" % (tool, revision[:12]))
    checkout = Path(ROOT, "external", "switch-tools-src")
    r = subprocess.run(["git", "-C", checkout, "rev-parse", "HEAD"], capture_output=True, text=True)
    if r.returncode or r.stdout.strip() != revision:
        die("external/switch-tools-src is not at commit %s" % revision[:12])
    return {"url": url[1], "commit": revision, "license": "ISC"}


def pinned_hacbrewpack():
    """(url, commit, Mbed TLS version) that scripts/build-hacbrewpack.sh builds."""
    with open(os.path.join(ROOT, "scripts", "build-hacbrewpack.sh")) as f:
        text = f.read()
    url = re.search(r"^HBP_URL=(\S+)$", text, re.M)
    commit = re.search(r"^HBP_COMMIT=([0-9a-f]{40})$", text, re.M)
    mbed = re.search(r"^MBED_VERSION=([0-9.]+)$", text, re.M)
    if not url or not commit or not mbed:
        die("scripts/build-hacbrewpack.sh names no HBP_URL, HBP_COMMIT and MBED_VERSION")
    return url.group(1), commit.group(1), mbed.group(1)


def pinned(script, name):
    """(version, SHA-256 of its release file) of <name> that scripts/<script>
    builds."""
    with open(os.path.join(ROOT, "scripts", script)) as f:
        text = f.read()
    ver = re.search(r"^%s_VERSION=([0-9.]+)$" % name, text, re.M)
    sha = re.search(r"^%s_SHA256=([0-9a-f]{64})$" % name, text, re.M)
    if not ver or not sha:
        die("scripts/%s names no %s_VERSION and %s_SHA256" % (script, name, name))
    return ver.group(1), sha.group(1)


def built_version(name):
    """What a build script wrote to external/bin/<name>, or ""."""
    try:
        with open(os.path.join(ROOT, "external", "bin", name)) as f:
            return f.read().strip()
    except OSError:
        return ""


def release_file(name, sha, script):
    """external/<name>, checked against the pinned SHA-256."""
    path = os.path.join(ROOT, "external", name)
    if not os.path.isfile(path) or sha256(path) != sha:
        die("external/%s is missing or not the release's (run scripts/%s)" % (name, script))
    return path


def write_source_zip(out, name, readme, files):
    """<out>/<name>: README.txt with <readme>, and <files>, {name in the zip:
    file}. The time in it is fixed, so the zip is the same each build."""
    path = os.path.join(out, name)
    with zipfile.ZipFile(path + ".tmp", "w", zipfile.ZIP_DEFLATED) as z:
        for arc, src in [("README.txt", None)] + list(files.items()):
            zi = zipfile.ZipInfo(arc, (2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            if src is None:
                z.writestr(zi, readme.encode())
            else:
                with open(src, "rb") as f:
                    z.writestr(zi, f.read())
    os.replace(path + ".tmp", path)


# The same text on each system: a release has one of these zips for both
# (scripts/release-files.py).
LIBUSB_SOURCE_README = """The source of the libusb in the Ounce2NX toolkit, libusb-1.0.dll for Windows
and libusb-1.0.dylib for macOS (LGPL-2.1; its text is COPYING inside the
release file).

  libusb-{ver}.tar.bz2       libusb {ver}, the release file of
                              https://github.com/libusb/libusb/releases
                              (SHA-256 {sha})
  build-libusb.sh             how the library was built from it: for Windows
                              in MSYS2's MINGW64 shell or on Linux with
                              O2N_TARGET=windows, for macOS on a Mac
  windows/env.sh              what the build script uses for both

The library is a separate file beside the programs: put another build of it in
its place in external/bin to use that one.
"""


def libusb_source(out):
    """Writes the source of the toolkit's libusb; its record."""
    ver, sha = pinned("build-libusb.sh", "LIBUSB")
    if not built_version("libusb.version").startswith(ver + " "):
        die("external/bin/%s was not built from libusb %s (run "
            "scripts/build-libusb.sh)" % (LIBUSB, ver))
    tar = "libusb-%s.tar.bz2" % ver
    name = "libusb-source-%s.zip" % ver
    scripts = os.path.join(ROOT, "scripts")
    write_source_zip(out, name, LIBUSB_SOURCE_README.format(ver=ver, sha=sha), {
        tar: release_file(tar, sha, "build-libusb.sh"),
        "build-libusb.sh": os.path.join(scripts, "build-libusb.sh"),
        "windows/env.sh": os.path.join(scripts, "windows", "env.sh")})
    return name, {"url": "https://github.com/libusb/libusb", "version": ver,
                  "license": "LGPL-2.1", "source": name, "sha256": sha}


FFMPEG_SOURCE_README = """The source of the ffmpeg and ffprobe in the Ounce2NX toolkit
(LGPL-2.1-or-later; its text is COPYING.LGPLv2.1 inside FFmpeg's release
file).

  ffmpeg-{ver}.tar.xz           FFmpeg {ver}, the release file of
                              https://ffmpeg.org/releases/, unchanged
                              (SHA-256 {sha})
  libvpx-{vver}.tar.gz        libvpx {vver}, linked into both (BSD-3-Clause),
                              the file of its tag at
                              https://github.com/webmproject/libvpx, unchanged
                              (SHA-256 {vsha})
  scripts/build-ffmpeg.sh     how both programs were built from these two, with
                              configure's arguments (ffmpeg -version prints
                              them too)
  scripts/windows/env.sh      what it uses for Windows and macOS

To build them again: put the two files into external/ beside scripts/ and run
scripts/build-ffmpeg.sh (for a changed FFmpeg, with its archive's SHA-256 in
the script). The programs are then in external/bin/, where Ounce2NX starts
them from.
"""


def ffmpeg_source(out):
    """Writes the source of the toolkit's ffmpeg and ffprobe; its record."""
    script = os.path.join(ROOT, "scripts", "build-ffmpeg.sh")
    ver, sha = pinned("build-ffmpeg.sh", "FFMPEG")
    vver, vsha = pinned("build-ffmpeg.sh", "LIBVPX")
    if built_version("ffmpeg.stamp") != sha256(script):
        die("external/bin/ffmpeg was not built by this scripts/build-ffmpeg.sh (run it)")
    tar, vtar = "ffmpeg-%s.tar.xz" % ver, "libvpx-%s.tar.gz" % vver
    name = "ffmpeg-source-%s.zip" % ver
    write_source_zip(
        out, name, FFMPEG_SOURCE_README.format(ver=ver, sha=sha, vver=vver, vsha=vsha), {
            tar: release_file(tar, sha, "build-ffmpeg.sh"),
            vtar: release_file(vtar, vsha, "build-ffmpeg.sh"),
            "scripts/build-ffmpeg.sh": script,
            "scripts/windows/env.sh": os.path.join(ROOT, "scripts", "windows", "env.sh")})
    return name, {"url": "https://ffmpeg.org/", "version": ver, "license": "LGPL-2.1-or-later",
                  "source": name, "sha256": sha, "libvpx": vver, "libvpx_sha256": vsha}


HBP_SOURCE_README = """The source of the hacBrewPack in the Ounce2NX toolkit (GPL-2.0).

  hacBrewPack-{commit12}/      hacBrewPack at commit {commit} of
                              {url}, without src/mbedtls/
                              (its copy of Mbed TLS 2.6.1, which is not
                              built)
  mbedtls-{mbed}.tar.gz      Mbed TLS {mbed}, the official release archive
                              (Apache-2.0 OR GPL-2.0-or-later)
  onepass/                    Ounce2NX's change to it (--onepass): a source
                              file, its header and the patch that calls it
  build-hacbrewpack.sh        how the binary was built from these: the
                              settings it turns on in Mbed TLS's config.h,
                              and the make calls
  build-hacbrewpack-msys.sh   the native Windows build, without --onepass
  windows/                    what it uses for Windows and macOS: env.sh,
                              and the manifest linked into the Windows
                              program (o2n.rc, o2n.manifest)
"""


def hacbrewpack_source(out):
    """Writes the source of the hacBrewPack the toolkit holds; its record."""
    url, commit, mbed = pinned_hacbrewpack()
    bin_dir = os.path.join(ROOT, "external", "bin")

    def stamp(ext):
        try:
            with open(os.path.join(bin_dir, "hacbrewpack" + EXE + ext)) as f:
                return f.read().strip()
        except OSError:
            return ""
    own = {n: open(os.path.join(ROOT, "tools", "hacbrewpack", n), "rb").read()
           for n in ("onepass.c", "onepass.h", "onepass.patch")}
    # The native MSYS2 build uses the unpatched hacBrewPack.
    if stamp(".commit") != commit or stamp(".mbedtls") != mbed or (
            os.name != "nt" and
            stamp(".onepass") != hashlib.sha256(b"".join(own.values())).hexdigest()):
        die("external/bin/hacbrewpack was not built from commit %s with Mbed TLS %s (run "
            "scripts/build-hacbrewpack.sh)" % (commit[:12], mbed))
    src = os.path.join(ROOT, "external", "hacBrewPack-src")
    r = subprocess.run(["git", "-C", src, "rev-parse", "HEAD"], capture_output=True, text=True)
    if r.stdout.strip() != commit:
        die("external/hacBrewPack-src is not at commit %s" % commit[:12])
    tar = os.path.join(ROOT, "external", "mbedtls-%s.tar.gz" % mbed)
    if not os.path.isfile(tar):
        die("%s is missing (run scripts/build-hacbrewpack.sh)" % os.path.relpath(tar, ROOT))
    name = "hacbrewpack-source-%s.zip" % commit[:12]
    path = os.path.join(out, name)
    r = subprocess.run(["git", "-C", src, "archive", "--format=zip",
                        "--prefix=hacBrewPack-%s/" % commit[:12], "-o", path + ".tmp", commit,
                        "--", ".", ":(exclude)src/mbedtls"],
                       capture_output=True, text=True)
    if r.returncode != 0:
        die("git archive of hacBrewPack failed: %s" % r.stderr.strip())
    # The added files carry the commit's time, so the zip is the same each build.
    r = subprocess.run(["git", "-C", src, "log", "-1", "--format=%ct", commit],
                       capture_output=True, text=True)
    when = time.gmtime(int(r.stdout.strip() or 0))[:6]
    readme = HBP_SOURCE_README.format(commit=commit, commit12=commit[:12], url=url, mbed=mbed)
    windows = [("windows/" + n, open(os.path.join(ROOT, "scripts", "windows", n), "rb").read())
               for n in ("env.sh", "o2n.rc", "o2n.manifest")]
    with zipfile.ZipFile(path + ".tmp", "a", zipfile.ZIP_DEFLATED) as z:
        for arc, data in [("README.txt", readme.encode()),
                          ("build-hacbrewpack.sh",
                           open(os.path.join(ROOT, "scripts", "build-hacbrewpack.sh"), "rb").read()),
                          ("build-hacbrewpack-msys.sh",
                           Path(ROOT, "scripts", "build-hacbrewpack-msys.sh").read_bytes()),
                          (os.path.basename(tar), open(tar, "rb").read())] + \
                [("onepass/" + n, data) for n, data in own.items()] + windows:
            zi = zipfile.ZipInfo(arc, when)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            z.writestr(zi, data)
    os.replace(path + ".tmp", path)
    return name, {"url": url, "commit": commit, "license": "GPL-2.0", "source": name,
                  "mbedtls": mbed}


def collect(switch_build=None):
    """[(path in the toolkit, file on disk)]."""
    out = []

    def need(rel, src, how):
        if not src or not os.path.isfile(src):
            die("%s is missing (%s)" % (rel, how))
        out.append((rel, src))

    switch_build = switch_build or os.path.join(ROOT, "build")
    need("build/o2n-game.nso", os.path.join(switch_build, "o2n-game.nso"), "make")
    try:
        stock = o2n_nso.built_with_stock_uam(out[-1][1])
    except (OSError, ValueError) as e:
        die("build/o2n-game.nso cannot be read (%s)" % e)
    if stock:
        die("build/o2n-game.nso was built without Ounce2NX's uam, so its present upscalers are "
            "off: build external/bin/o2n-uam (scripts/build-shader-tools.sh --uam-only), then "
            "make clean and make")
    need("build/Ounce2NX.nro", os.path.join(switch_build, "Ounce2NX.nro"), "make app")
    need("external/bin/hacbrewpack" + EXE,
         os.path.join(ROOT, "external", "bin", "hacbrewpack" + EXE), "scripts/build-hacbrewpack.sh")
    if WINDOWS:
        rel = "external/bin/o2n-mtp.exe"
        need(rel, os.path.join(ROOT, rel), "scripts/build-mtp.sh")
        decoder = "external/bin/o2n_ooz.dll"
        if os.path.isfile(os.path.join(ROOT, decoder)):
            need(decoder, os.path.join(ROOT, decoder), "scripts/build-ooz.sh")
            for path in ("scripts/build-ooz.sh", "tools/shaders/o2n_shextract.py",
                         "tools/shaders/ooz/Cargo.toml", "tools/shaders/ooz/Cargo.lock",
                         "tools/shaders/ooz/src/lib.rs"):
                need("build/ooz-source/" + path, os.path.join(ROOT, path), "restore the decoder sources")
    if WINDOWS or sys.platform.startswith("linux"):
        rel = "external/bin/o2n-zbic" + EXE
        need(rel, os.path.join(ROOT, rel), "make zbic")
        for path in ("scripts/build-zbic.sh", "tools/host/o2n_zbic.c", "tools/host/o2n_zbic.py",
                     "third_party/zbic/LICENSE", "third_party/zbic/PROVENANCE.md",
                     "third_party/zbic/zstd.c", "third_party/zbic/zstd.h",
                     "third_party/zbic/zstd_errors.h"):
            need("build/zbic-source/" + path, os.path.join(ROOT, path), "restore the ZBIC build sources")
    for t in ("npdmtool", "nacptool"):
        need("external/bin/" + t + EXE, devkitpro_tool(t),
             "devkitPro's switch-tools, or scripts/build-switch-tools.sh")
    need("external/bin/o2n-uam" + EXE, os.path.join(ROOT, "external", "bin", "o2n-uam" + EXE),
         "make shader-tools")
    # With the C library's allocator uam needs up to twice the time.
    with open(out[-1][1], "rb") as f:
        if b"mimalloc" not in f.read():
            die("external/bin/o2n-uam%s was built without mimalloc: build it again "
                "(make shader-tools)" % EXE)
    for t in ("ffmpeg", "ffprobe"):
        need("external/bin/" + t + EXE, os.path.join(ROOT, "external", "bin", t + EXE),
             "scripts/build-ffmpeg.sh")
    need("external/bin/o2n-astc" + EXE, os.path.join(ROOT, "external", "bin", "o2n-astc" + EXE),
         "scripts/build-astc.sh")
    if LIBUSB:
        need("external/bin/" + LIBUSB, os.path.join(ROOT, "external", "bin", LIBUSB),
             "scripts/build-libusb.sh")
    xlate = os.path.join(ROOT, "external", "xlate")
    if not os.path.isfile(os.path.join(xlate, "o2n_xlate.dll")):
        die("external/xlate/o2n_xlate.dll is missing (make shader-tools)")
    runtime = "coreclr.dll" if WINDOWS else "libcoreclr.dylib" if MACOS else "libcoreclr.so"
    if not os.path.isfile(os.path.join(xlate, runtime)):
        die("external/xlate does not carry the .NET runtime (O2N_XLATE_SELF_CONTAINED=1 "
            "make shader-tools)")
    if WINDOWS and not os.path.isfile(os.path.join(xlate, "o2n_xlate.exe")):
        die("external/xlate/o2n_xlate.exe is missing (make shader-tools)")
    for dirpath, dirs, files in os.walk(xlate):
        dirs.sort()
        for f in sorted(files):
            if f.endswith(".pdb") or f == ".o2n-stamp":
                continue
            src = os.path.join(dirpath, f)
            out.append(("external/xlate/" + os.path.relpath(src, xlate).replace(os.sep, "/"),
                        src))
    return out


# Run as programs, outside external/bin.
EXECUTABLES = ("external/xlate/o2n_xlate", "external/xlate/o2n_xlate.exe")

# The oldest Linux a toolkit is for: Ubuntu 22.04.
OLDEST = {"GLIBC": (2, 35), "GLIBCXX": (3, 4, 30)}


def newest_versions(path):
    """{"GLIBC": (2, 34), ...}: the newest symbol version the ELF needs."""
    r = subprocess.run(["objdump", "-T", path], capture_output=True, text=True)
    if r.returncode != 0:
        die("objdump -T %s failed: %s" % (path, r.stderr.strip()))
    out = {}
    for lib, ver in re.findall(r"\b(GLIBC|GLIBCXX)_(\d+(?:\.\d+)+)\b", r.stdout):
        v = tuple(int(x) for x in ver.split("."))
        out[lib] = max(out.get(lib, v), v)
    return out


def check_libs(files):
    """Linux: each ELF links only PLAIN_LIBS, of versions Ubuntu 22.04 has."""
    if not shutil.which("objdump"):
        die("objdump (binutils) is needed to check the binaries' glibc versions")
    bad = []
    for rel, src in files:
        with open(src, "rb") as f:
            if f.read(4) != b"\x7fELF":
                continue
        r = subprocess.run(["ldd", src], capture_output=True, text=True)
        for line in r.stdout.splitlines():
            lib = line.strip().split(" ", 1)[0]
            # A library beside it goes with it (the .NET runtime's own).
            found = re.search(r"=> (\S+)", line)
            beside = found and os.path.dirname(os.path.abspath(found.group(1))) == \
                os.path.dirname(os.path.abspath(src))
            if lib and not PLAIN_LIBS.match(os.path.basename(lib)) and \
                    "statically" not in line and not beside:
                bad.append("%s links %s" % (rel, lib))
        for lib, v in sorted(newest_versions(src).items()):
            if v > OLDEST[lib]:
                bad.append("%s needs %s_%s (Ubuntu 22.04 has %s_%s)" % (
                    rel, lib, ".".join(map(str, v)), lib, ".".join(map(str, OLDEST[lib]))))
    if bad:
        die("not every Linux system has these:\n  " + "\n  ".join(bad) +
            "\n(build on an older system without them, or --allow-libs for a local test)")


def check_dlls(files):
    """Check Windows PE imports against the DLLs shipped beside each binary."""
    try:
        count = o2n_pe.validate(files)
    except ValueError as e:
        die("Windows PE imports:\n  %s" % e)
    if not count:
        die("no PE files to check")
    print("build-toolkit: Windows PE imports verified for %d files" % count)


def check_paths(paths):
    """Expand Windows --check directories and DLLs beside explicit files."""
    if not WINDOWS:
        return [(f, f) for f in paths]
    files = {}
    for path in map(Path, paths):
        path = path.resolve()
        if path.is_dir():
            files.update((p.as_posix(), p) for _, p in o2n_pe.tree_files(path))
        else:
            files[path.as_posix()] = path
            files.update((p.as_posix(), p) for p in path.parent.glob("*.dll"))
    return list(files.items())


def check_macho(files):
    """macOS: each program and library runs on every Mac of this architecture
    with the oldest macOS or newer (scripts/o2n_macho.py)."""
    arch = system_tag()[1]
    bad = [f for rel, src in files for f in o2n_macho.faults(rel, src, arch)]
    if bad:
        die("not every Mac runs these:\n  " + "\n  ".join(bad) +
            "\n(--allow-libs for a local test)")


def check(files):
    """The programs and libraries among the files run on every system the
    toolkit is for."""
    (check_dlls if WINDOWS else check_macho if MACOS else check_libs)(files)


def fix_windows_licence_names(folder):
    """Give the two MinGW runtime notices distinct Windows filenames."""
    folder = Path(folder)
    for name in ("MinGW-w64-runtime.txt", "mingw-w64-runtime.txt"):
        path = folder / name
        if path.exists():
            path.unlink()
    for name in ("MinGW-w64-runtime.txt", "mingw-w64-runtime-cross.txt"):
        shutil.copyfile(Path(ROOT, "third_party", "licenses", name), folder / name)
    index = folder / "README.txt"
    index.write_text(index.read_text(encoding="utf-8").replace(
        "mingw-w64-runtime.txt", "mingw-w64-runtime-cross.txt"), encoding="utf-8", newline="\n")


def licences(files):
    """Adds build/licenses/: the licence texts of what the toolkit holds,
    with their index (scripts/collect-licenses.py)."""
    tmp = os.path.join(ROOT, "build", "toolkit-licenses")
    shutil.rmtree(tmp, ignore_errors=True)
    sets = ["settings", "runtime", "tools"]
    if WINDOWS:
        sets += ["windows-tools", "windows-mingw", "windows-switch-tools", "windows-mtp"]
        if any(rel == "external/bin/o2n_ooz.dll" for rel, _ in files):
            sets.append("ooz")
    elif MACOS:
        sets.append("macos-tools")
    r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "scripts", "collect-licenses.py")]
                       + sets + ["--out", tmp])
    if r.returncode:
        die("the licence texts are incomplete (scripts/collect-licenses.py)")
    if WINDOWS:
        fix_windows_licence_names(tmp)
    for dirpath, dirs, names in os.walk(tmp):
        dirs.sort()
        for n in sorted(names):
            src = os.path.join(dirpath, n)
            files.append(("build/licenses/" + os.path.relpath(src, tmp).replace(os.sep, "/"), src))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--commit", help="the checkout's commit (default: git rev-parse HEAD)")
    ap.add_argument("--out", default=os.path.join(ROOT, "dist"))
    ap.add_argument("--switch-build", default=os.path.join(ROOT, "build"), metavar="DIR",
                    help="directory containing o2n-game.nso and Ounce2NX.nro")
    ap.add_argument("--source-tree", help="local Git tree ID, used as the toolkit's identity")
    ap.add_argument("--allow-libs", action="store_true")
    ap.add_argument("--check", nargs="+", metavar="FILE")
    a = ap.parse_args()
    if a.check:
        if a.allow_libs:
            print("build-toolkit: dependency checks skipped (--allow-libs)")
            return
        check(check_paths(a.check))
        print("build-toolkit: %d file(s) %s" % (
            len(a.check), "need only Windows' own DLLs" if WINDOWS else
            "run on macOS %d.%d and newer" % o2n_macho.OLDEST if MACOS else
            "run on Ubuntu 22.04 and newer"))
        return
    a.out = os.path.abspath(a.out)  # git -C runs elsewhere
    commit = a.commit
    if a.source_tree:
        if commit and commit != a.source_tree:
            die("--commit and --source-tree name different identities")
        r = subprocess.run(["git", "-C", ROOT, "cat-file", "-t", a.source_tree],
                           capture_output=True, text=True)
        if r.returncode or r.stdout.strip() != "tree":
            die("--source-tree requires a Git tree ID")
        commit = a.source_tree
    if not commit:
        r = subprocess.run(["git", "-C", ROOT, "rev-parse", "HEAD"], capture_output=True,
                           text=True)
        commit = r.stdout.strip()
    if not re.fullmatch(r"[0-9a-f]{40}", commit or ""):
        die("no commit (give --commit SHA)")
    osn, arch = system_tag()
    if WINDOWS and arch != "x86_64":
        die("the Windows toolkit targets x86_64")
    files = collect(a.switch_build)
    try:
        source = o2n_avc_source.verify(os.path.join(ROOT, "external", o2n_avc_source.NAME))
    except ValueError as e:
        die(str(e))
    files.append(("build/runtime-source/" + o2n_avc_source.NAME, source))
    if not a.allow_libs:
        check(files)
    licences(files)
    os.makedirs(a.out, exist_ok=True)
    sources = {"switch_tools": windows_switch_tools()} if WINDOWS else {}
    source_zips = []
    for part, write in [("hacbrewpack", hacbrewpack_source), ("ffmpeg", ffmpeg_source)] + \
            ([("libusb", libusb_source)] if LIBUSB else []):
        n, sources[part] = write(a.out)
        source_zips.append(n)
    manifest = {"commit": commit, "os": osn, "arch": arch,
                "built": time.strftime("%Y-%m-%dT%H:%M:%S"),
                "files": {rel: sha256(src) for rel, src in files},
                "sources": sources}
    name = "ounce2nx-toolkit-%s-%s.zip" % (osn, arch)
    path = os.path.join(a.out, name)
    with zipfile.ZipFile(path + ".tmp", "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", json.dumps(manifest, indent=1))
        for rel, src in files:
            zi = zipfile.ZipInfo.from_file(src, rel)
            zi.compress_type = zipfile.ZIP_DEFLATED
            mode = 0o755 if rel.startswith("external/bin/") or rel in EXECUTABLES else 0o644
            zi.external_attr = (0o100000 | mode) << 16
            with open(src, "rb") as f:
                z.writestr(zi, f.read())
    os.replace(path + ".tmp", path)
    # SHA256SUMS: this system's line replaces its old one; others stay
    # (each system's job adds its own).
    sums = os.path.join(a.out, "SHA256SUMS")
    lines = {}
    if os.path.isfile(sums):
        for line in open(sums):
            parts = line.split()
            if len(parts) == 2:
                lines[parts[1]] = parts[0]
    for n in [name] + source_zips:
        lines[n] = sha256(os.path.join(a.out, n))
    with open(sums, "w") as f:
        for n in sorted(lines):
            f.write("%s  %s\n" % (lines[n], n))
    print("build-toolkit: %s (%d files, %.1f MiB) for commit %s" % (
        path, len(files), os.path.getsize(path) / 1048576, commit[:12]))


if __name__ == "__main__":
    main()
