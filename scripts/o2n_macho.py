"""Reads macOS programs and libraries (Mach-O files), on any system: what they
link, the oldest macOS they run on, whether they are signed. For
scripts/build-toolkit.py and test-macapp.sh.

usage: o2n_macho.py <file or folder>...   prints it for each Mach-O file
"""
import os
import struct
import sys

# The oldest macOS our files are for: the oldest one .NET 10's runtime, in the
# translator's folder, is built for (scripts/windows/env.sh has the same).
OLDEST = (12, 0)

ARCHES = {0x01000007: "x86_64", 0x0100000C: "arm64", 7: "i386", 12: "arm"}
LC_ID_DYLIB, LC_CODE_SIGNATURE, LC_RPATH = 0xD, 0x1D, 0x8000001C
LC_VERSION_MIN_MACOSX, LC_BUILD_VERSION = 0x24, 0x32
# LC_LOAD_DYLIB, and its weak, re-exporting, lazy and upward kinds.
LC_LOADS = (0xC, 0x80000018, 0x8000001F, 0x20, 0x80000023)
PLATFORM_MACOS = 1


class Error(Exception):
    pass


class Slice:
    """One architecture of a file."""

    def __init__(self, arch):
        self.arch = arch
        self.links = []     # the libraries it loads, as it names them
        self.rpaths = []
        self.id = None      # a library's own name
        self.oldest = None  # (major, minor) of macOS
        self.signed = False


def _version(v):
    return v >> 16, (v >> 8) & 0xFF


def _slice(data, base):
    magic = data[base:base + 4]
    if magic == b"\xcf\xfa\xed\xfe":
        end, head = "<", 32
    elif magic == b"\xce\xfa\xed\xfe":
        end, head = "<", 28
    else:
        raise Error("no Mach-O header")
    cpu, _, _, ncmds, size = struct.unpack_from(end + "5I", data, base + 4)
    s = Slice(ARCHES.get(cpu, "cpu %#x" % cpu))
    at, stop = base + head, base + head + size
    if stop > len(data):
        raise Error("its load commands are cut off")
    for _ in range(ncmds):
        if at + 8 > stop:
            raise Error("its load commands are cut off")
        cmd, n = struct.unpack_from(end + "2I", data, at)
        if n < 8 or at + n > stop:
            raise Error("a load command has the size %d" % n)
        if cmd in LC_LOADS or cmd in (LC_ID_DYLIB, LC_RPATH):
            off, = struct.unpack_from(end + "I", data, at + 8)
            name = data[at + off:at + n].split(b"\0", 1)[0].decode("utf-8", "replace")
            if cmd == LC_ID_DYLIB:
                s.id = name
            else:
                (s.rpaths if cmd == LC_RPATH else s.links).append(name)
        elif cmd == LC_BUILD_VERSION:
            platform, oldest = struct.unpack_from(end + "2I", data, at + 8)
            if platform == PLATFORM_MACOS:
                s.oldest = _version(oldest)
        elif cmd == LC_VERSION_MIN_MACOSX:
            s.oldest = _version(struct.unpack_from(end + "I", data, at + 8)[0])
        elif cmd == LC_CODE_SIGNATURE:
            s.signed = True
        at += n
    return s


def read(path):
    """The file's Slices, or None when it is no Mach-O file."""
    with open(path, "rb") as f:
        head = f.read(8)
        if head[:4] in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe"):
            fat = 0
        elif head[:4] in (b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf"):
            # Several architectures; a Java class has the same first bytes,
            # then its version, 45 and up.
            fat = struct.unpack(">I", head[4:])[0]
            if not 0 < fat < 20:
                return None
        else:
            return None
        data = head + f.read()
    try:
        if not fat:
            return [_slice(data, 0)]
        wide = head[3] == 0xBF
        out = []
        for i in range(fat):
            at = 8 + i * (32 if wide else 20)
            out.append(_slice(data, struct.unpack_from(">Q" if wide else ">I", data, at + 8)[0]))
        return out
    except struct.error:
        raise Error("the file is cut off")


def _resolved(lib, src, rpaths):
    """The places a library named @... may be at."""
    here = os.path.dirname(os.path.abspath(src))
    prefix, _, rest = lib.partition("/")
    if prefix in ("@loader_path", "@executable_path"):
        return [os.path.normpath(os.path.join(here, rest))]
    if prefix == "@rpath":
        # Beside it, too: the program that loads it has that rpath.
        out = [os.path.join(here, rest)]
        for r in rpaths:
            if not r.startswith("@rpath"):
                out += [os.path.join(p, rest) for p in _resolved(r, src, [])] \
                    if r.startswith("@") else [os.path.join(r, rest)]
        return [os.path.normpath(p) for p in out]
    return []


def faults(rel, src, arch):
    """Why the file, a Mach-O one, does not run on every Mac of this
    architecture with macOS OLDEST or newer: what it links besides the
    system's libraries and its own beside it, a newer macOS, no signature
    (Apple silicon starts nothing without one)."""
    out = []
    try:
        slices = read(src)
    except Error as e:
        return ["%s: %s" % (rel, e)]
    if slices is None:
        return []
    mine = [s for s in slices if s.arch == arch]
    if not mine:
        return ["%s is for %s, not %s" % (rel, ", ".join(s.arch for s in slices), arch)]
    for s in mine:
        for lib in s.links:
            if lib.startswith(("/usr/lib/", "/System/Library/")) or \
                    any(os.path.isfile(p) for p in _resolved(lib, src, s.rpaths)):
                continue
            out.append("%s links %s" % (rel, lib))
        if s.oldest is None:
            out.append("%s names no oldest macOS" % rel)
        elif s.oldest > OLDEST:
            out.append("%s needs macOS %d.%d" % ((rel,) + s.oldest))
        if arch == "arm64" and not s.signed:
            out.append("%s is not signed" % rel)
    return out


def walk(paths):
    for p in paths:
        if os.path.isdir(p):
            for top, dirs, files in os.walk(p):
                dirs.sort()
                for n in sorted(files):
                    full = os.path.join(top, n)
                    if not os.path.islink(full):
                        yield full
        else:
            yield p


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for p in walk(sys.argv[1:]):
        for s in read(p) or []:
            print("%s: %s, macOS %s, %s%s" % (
                p, s.arch, "%d.%d" % s.oldest if s.oldest else "?",
                "signed" if s.signed else "not signed",
                "".join("\n    " + n for n in s.links)))


if __name__ == "__main__":
    main()
