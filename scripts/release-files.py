#!/usr/bin/env python3
"""Puts the files of a release together, checks that they are all there and
writes their SHA-256 sums (.github/workflows/release.yml).

usage: release-files.py <parts> <out>
       release-files.py --update-sums <asset-directory>
       release-files.py --check-sums <asset-directory>

The update mode hashes all regular assets in the directory, excluding the
existing SHA256SUMS. Download every release asset there before using it.

parts: a folder with one folder for each part, as the workflow's jobs hand
them on; out: the folder for the files, made here."""
import fnmatch
import hashlib
import os
import shutil
import sys
import tempfile
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import o2n_avc_source

# Each part and what it brings. A source zip comes from several systems.
SOURCES = ["hacbrewpack-source-*.zip", "ffmpeg-source-*.zip"]
PARTS = {
    "linux": ["ounce2nx-toolkit-linux-x86_64.zip"] + SOURCES,
    "windows": ["ounce2nx-toolkit-windows-x86_64.zip", "libusb-source-*.zip"] + SOURCES,
    "macos": ["ounce2nx-toolkit-macos-arm64.zip", "libusb-source-*.zip"] + SOURCES,
    "appimage": ["Ounce2NX-x86_64.AppImage"],
    "app-windows": ["Ounce2NX-windows-x86_64.zip"],
    "app-macos": ["Ounce2NX-macos-arm64-beta.zip"],
    "switch": ["build/Ounce2NX.nro", "external/" + o2n_avc_source.NAME],
}
OPTIONAL_PARTS = {"macos", "app-macos"}


def die(text):
    sys.exit("release-files: " + text)


def find(parts, part, pattern):
    sub, want = os.path.split(pattern)
    folder = os.path.join(parts, part, sub)
    got = fnmatch.filter(sorted(os.listdir(folder)) if os.path.isdir(folder) else [], want)
    if len(got) != 1:
        die("%s has %s for %s" % (part, ", ".join(got) or "nothing", pattern))
    path = os.path.join(folder, got[0])
    if not os.path.getsize(path):
        die("%s is empty" % path)
    return path


def contents(path):
    with zipfile.ZipFile(path) as z:
        return sorted((i.filename, i.file_size, i.CRC) for i in z.infolist())


def asset_sums(out):
    names = sorted(n for n in os.listdir(out) if n != "SHA256SUMS")
    if not names:
        die("no release assets in %s" % out)
    sums = []
    for name in names:
        if "\n" in name or "\r" in name or "\\" in name:
            die("unsupported release asset name: %r" % name)
        path = os.path.join(out, name)
        if not os.path.isfile(path) or os.path.islink(path) or not os.path.getsize(path):
            die("not a non-empty regular asset: %s" % path)
        with open(path, "rb") as f:
            digest = hashlib.sha256()
            for chunk in iter(lambda: f.read(1024 * 1024), b""):
                digest.update(chunk)
        sums.append((digest.hexdigest(), name))
    return sums


def write_sums(out):
    sums = asset_sums(out)
    with tempfile.NamedTemporaryFile("w", dir=out, delete=False, encoding="utf-8", newline="\n") as f:
        f.writelines("%s  %s\n" % s for s in sums)
    os.replace(f.name, os.path.join(out, "SHA256SUMS"))
    return [name for _, name in sums]


def check_sums(out):
    with open(os.path.join(out, "SHA256SUMS"), encoding="utf-8") as f:
        recorded = sorted(f.read().splitlines())
    expected = sorted("%s  %s" % pair for pair in asset_sums(out))
    if recorded != expected:
        die("SHA256SUMS is stale or incomplete. Review assets before regenerating it.")
    print("release-files: verified %d assets" % len(expected))


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--check-sums":
        check_sums(sys.argv[2])
        return
    if len(sys.argv) == 3 and sys.argv[1] == "--update-sums":
        write_sums(sys.argv[2])
        return
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    parts, out = sys.argv[1:]
    os.makedirs(out)
    active = {}
    for part, patterns in PARTS.items():
        if part in OPTIONAL_PARTS and not os.path.isdir(os.path.join(parts, part)):
            print("release-files: skipping optional part %s (not built)" % part)
            continue
        active[part] = patterns
        for pattern in patterns:
            path = find(parts, part, pattern)
            if part == "switch" and os.path.basename(path) == o2n_avc_source.NAME:
                try:
                    o2n_avc_source.verify(path)
                except ValueError as e:
                    die(str(e))
            to = os.path.join(out, os.path.basename(path))
            if not os.path.exists(to):
                shutil.copyfile(path, to)
            elif contents(path) != contents(to):  # compressed alike or not
                die("%s of %s is not the one of the system before" % (os.path.basename(to), part))
    patches = os.path.join(parts, "patches")
    if os.path.isdir(patches):
        for name in sorted(os.listdir(patches)):
            path = os.path.join(patches, name)
            if not name.endswith("-Patch.zip") or os.path.islink(path) or not zipfile.is_zipfile(path):
                die("unexpected patch asset: %r" % name)
            shutil.copyfile(path, os.path.join(out, name))
    names = sorted(os.listdir(out))
    # Another version of a source beside the first would have another name.
    for pattern in sorted({p for ps in active.values() for p in ps}):
        got = fnmatch.filter(names, os.path.basename(pattern))
        if len(got) != 1:
            die("two versions: %s" % ", ".join(got))
    names = write_sums(out)
    for name in names + ["SHA256SUMS"]:
        print("%12d  %s" % (os.path.getsize(os.path.join(out, name)), name))


if __name__ == "__main__":
    main()
