#!/usr/bin/env python3
"""Puts the files of a release together, checks that they are all there and
writes their SHA-256 sums (.github/workflows/release.yml).

usage: release-files.py <parts> <out>

parts: a folder with one folder for each part, as the workflow's jobs hand
them on; out: the folder for the files, made here."""
import fnmatch
import hashlib
import os
import shutil
import sys
import zipfile

# Each part and what it brings. A source zip comes from several systems.
SOURCES = ["hacbrewpack-source-*.zip", "ffmpeg-source-*.zip"]
PARTS = {
    "linux": ["ounce2nx-toolkit-linux-x86_64.zip"] + SOURCES,
    "windows": ["ounce2nx-toolkit-windows-x86_64.zip", "libusb-source-*.zip"] + SOURCES,
    "macos": ["ounce2nx-toolkit-macos-arm64.zip", "libusb-source-*.zip"] + SOURCES,
    "appimage": ["Ounce2NX-x86_64.AppImage"],
    "app-windows": ["Ounce2NX-windows-x86_64.zip"],
    "app-macos": ["Ounce2NX-macos-arm64-beta.zip"],
    "switch": ["build/Ounce2NX.nro"],  # the settings app alone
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


def main():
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
            to = os.path.join(out, os.path.basename(path))
            if not os.path.exists(to):
                shutil.copyfile(path, to)
            elif contents(path) != contents(to):  # compressed alike or not
                die("%s of %s is not the one of the system before" % (os.path.basename(to), part))
    names = sorted(os.listdir(out))
    # Another version of a source beside the first would have another name.
    for pattern in sorted({p for ps in active.values() for p in ps}):
        got = fnmatch.filter(names, os.path.basename(pattern))
        if len(got) != 1:
            die("two versions: %s" % ", ".join(got))
    sums = []
    for name in names:
        with open(os.path.join(out, name), "rb") as f:
            sums.append((hashlib.file_digest(f, "sha256").hexdigest()
                         if hasattr(hashlib, "file_digest") else hashlib.sha256(f.read()).hexdigest(), name))
    with open(os.path.join(out, "SHA256SUMS"), "w", newline="\n") as f:
        f.writelines("%s  %s\n" % s for s in sums)
    for name in names + ["SHA256SUMS"]:
        print("%12d  %s" % (os.path.getsize(os.path.join(out, name)), name))


if __name__ == "__main__":
    main()
