#!/usr/bin/env python3
"""Writes the build date into the settings app's NACP, so that of two apps
with one version number the newer build wins (include/o2n/hbnro.h).

usage: stamp-nacp.py <repository> <file.nacp>

The date is that of the sources, so the same sources give the same app: the
last commit's, or the newest changed file's when that is later. Without git
it is the newest file's in src and include. SOURCE_DATE_EPOCH, when set, is
used instead.

At 0x3ff0, in the NACP's reserved end: "O2NB", four zero bytes, the date in
seconds since 1970 (little endian, 64 bits).
"""
import os
import struct
import subprocess
import sys

NACP_SIZE = 0x4000
AT = 0x3FF0


def git(repo, *args):
    """git's output, or None when it does not run or this is no repository."""
    try:
        r = subprocess.run(["git", "-C", repo, *args], capture_output=True)
    except OSError:
        return None
    return r.stdout if r.returncode == 0 else None


def newest(paths):
    return max((int(os.lstat(p).st_mtime) for p in paths if os.path.lexists(p)), default=0)


def built(repo):
    epoch = os.environ.get("SOURCE_DATE_EPOCH", "")
    if epoch.isdigit():
        return int(epoch)
    commit = git(repo, "log", "-1", "--format=%ct")
    if commit and commit.strip().isdigit():
        top = git(repo, "rev-parse", "--show-toplevel").decode().strip()
        changed = git(repo, "diff", "--name-only", "-z", "HEAD", "--", ":/src", ":/include") or b""
        return max(int(commit), newest(os.path.join(top, os.fsdecode(n))
                                       for n in changed.split(b"\0") if n))
    return newest(os.path.join(d, n) for top in ("src", "include")
                  for d, _, names in os.walk(os.path.join(repo, top)) for n in names)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    repo, path = sys.argv[1:]
    with open(path, "r+b") as f:
        if f.seek(0, 2) != NACP_SIZE:
            sys.exit("stamp-nacp: %s is no NACP" % path)
        f.seek(AT)
        if any(f.read()):
            sys.exit("stamp-nacp: %s has other data at its end" % path)
        f.seek(AT)
        f.write(b"O2NB" + struct.pack("<IQ", 0, built(repo)))


if __name__ == "__main__":
    main()
