"""Dump records: what the dump a game profile was made with holds, so that
another dump of the same version is checked against it before a title is
built from it or the game is copied to the SD card (docs/usage.md, Dump
records).

A record is one profile line per part of the dump, in profile.ini, or in
versions/<version>/version.ini of a profile of several versions:

  dump = v1 exefs files=9 bytes=85123456 sha256=<64 hex digits>
  dump = v1 romfs files=12345 bytes=2345678901 sha256=<64 hex digits>
  dump = v1 dlc/<title ID>/65536 files=345 bytes=123456 sha256=<...>

files and bytes count the part's files. sha256 is the SHA-256 of one line
"<the file's SHA-256> <size> <path>\\n" for each file, in the order of their
paths (relative to the part's folder, with /): a file changed, added,
removed or renamed changes it. No file name is stored. Files that dump
tools and file managers leave (IGNORED) do not count.

The files' own SHA-256s come from the copies' cache (o2n_card.HashCache):
a file whose size and date are those of its last read is not read again,
so a check after the first one is quick. A change that keeps both is
found only by a full check (full=True), which reads every file.
"""
import hashlib
import os
import re

import o2n_card
import o2n_profile

KEY = "dump"
FORMAT = "v1"
# Left by dump tools (wget's FTP listings) and by file managers.
IGNORED = frozenset((".listing", "Thumbs.db", "desktop.ini", ".DS_Store"))
IGNORED_PREFIX = "._"  # macOS's AppleDouble files
PART_RE = re.compile(r"exefs|romfs|dlc/[0-9a-f]{16}/[0-9]{1,10}")
LINE_RE = re.compile(r"(v[0-9]+)\s+(\S+)\s+files=([0-9]+)\s+bytes=([0-9]+)\s+"
                     r"sha256=([0-9a-fA-F]{64})")
COMMENT = ("# The dump this profile was made with, a line per part: its number of\n"
           "# files and bytes, and one SHA-256 over them (scripts/o2n_dumprec.py).\n"
           "# The desktop app checks a dump against it.\n")


class RecordError(Exception):
    pass


def ignored(name):
    return name in IGNORED or name.startswith(IGNORED_PREFIX)


def part_files(folder):
    """[(path relative to folder with /, full path, size)] of every file in
    folder, by relative path (as UTF-8 bytes); None when folder is not
    there."""
    if not os.path.isdir(folder):
        return None
    out = []
    for top, dirs, names in os.walk(folder):
        dirs.sort()
        for n in names:
            if ignored(n):
                continue
            full = os.path.join(top, n)
            rel = os.path.relpath(full, folder).replace(os.sep, "/")
            out.append((rel, full, os.path.getsize(full)))
    out.sort(key=lambda f: f[0].encode("utf-8", "surrogateescape"))
    return out


def measure(folder, full=False, tick=None):
    """{"files", "bytes", "sha256"} of the files in folder (None when it is
    not there). full: every file read again. tick(bytes so far, bytes in
    all) after each file."""
    files = part_files(folder)
    if files is None:
        return None
    total = sum(f[2] for f in files)
    cache = o2n_card.hash_cache()
    h, done = hashlib.sha256(), 0
    for rel, path, size in files:
        if full:
            stamp = o2n_card.file_stamp(path)
            with open(path, "rb") as f:
                sha = o2n_card.file_sha256(f, 0, size, o2n_card.CHUNK)
            if o2n_card.file_stamp(path) == stamp:
                cache.put(stamp, 0, size, sha)
        else:
            sha = cache.sha256(path, 0, size)
        h.update(("%s %d %s\n" % (sha, size, rel)).encode("utf-8", "surrogateescape"))
        done += size
        if tick:
            tick(done, total)
    cache.save()
    return {"files": len(files), "bytes": total, "sha256": h.hexdigest()}


def parse(value):
    """(part, {"files", "bytes", "sha256"}) of a dump line's value."""
    m = LINE_RE.fullmatch(value.split(" #", 1)[0].strip())
    if not m or m.group(1) != FORMAT or not PART_RE.fullmatch(m.group(2)):
        raise RecordError("dump must be '%s <exefs|romfs|dlc/<id>/<version>> files=<n> "
                          "bytes=<n> sha256=<64 hex digits>'" % FORMAT)
    return m.group(2), {"files": int(m.group(3)), "bytes": int(m.group(4)),
                        "sha256": m.group(5).lower()}


def line(part, rec):
    return "%s = %s %s files=%d bytes=%d sha256=%s" % (KEY, FORMAT, part, rec["files"],
                                                         rec["bytes"], rec["sha256"])


def records(profile, version=None):
    """{part: record} the profile holds for `version` (else the chosen one)."""
    out = {}
    for at, text in o2n_profile.lines(profile, version):
        k, v = text.split("=", 1)
        if k.strip() != KEY:
            continue
        try:
            part, rec = parse(v)
        except RecordError as e:
            raise RecordError("%s: %s" % (at, e))
        if part in out:
            raise RecordError("%s: a second dump line for %s" % (at, part))
        out[part] = rec
    return out


def dump_parts(exefs, dlc=()):
    """[(part, folder)] of a dump: its exefs, the romfs beside it and each
    DLC in dlc (sdftp.dlc_items' entries: id, version, romfs)."""
    exefs = os.path.normpath(exefs)
    out = [("exefs", exefs), ("romfs", os.path.join(os.path.dirname(exefs), "romfs"))]
    for d in dlc:
        out.append(("dlc/%s/%d" % (d["id"], d["version"]), d["romfs"]))
    return out


def check(parts, recs, full=False, tick=None):
    """Each part against its record: [{"part", "status", "have", "want"}].
    status: ok, differs, missing (recorded, its folder not there) or
    unrecorded (no line for it; not read). tick(bytes so far, bytes in all)
    over the parts that are read."""
    todo = [(p, f) for p, f in parts if p in recs]
    sizes = {}
    for p, f in todo:
        files = part_files(f)
        sizes[p] = sum(x[2] for x in files) if files else 0
    total, before = sum(sizes.values()), [0]
    out = []
    for part, folder in parts:
        want = recs.get(part)
        if want is None:
            out.append({"part": part, "status": "unrecorded", "have": None, "want": None})
            continue
        have = measure(folder, full, tick and (lambda d, _t: tick(before[0] + d, total)))
        before[0] += sizes[part]
        status = "missing" if have is None else "ok" if have == want else "differs"
        out.append({"part": part, "status": status, "have": have, "want": want})
    return out


def size_text(n):
    for unit, div in (("GB", 1e9), ("MB", 1e6), ("KB", 1e3)):
        if n >= div:
            return "%.2f %s" % (n / div, unit)
    return "%d bytes" % n


def part_name(part):
    if part.startswith("dlc/"):
        _, tid, ver = part.split("/")
        return "DLC %d" % (int(tid, 16) & 0xfff) + (
            " (version %s)" % ver if ver != "0" else "")
    return {"exefs": "Code (exefs)", "romfs": "Data (romfs)"}[part]


def files_text(n):
    return "1 file" if n == 1 else "{:,} files".format(n)


def text(result):
    """A line for one part's result."""
    name, have, want = part_name(result["part"]), result["have"], result["want"]
    s = result["status"]
    if s == "ok":
        return "%s matches" % name
    if s == "unrecorded":
        return "%s has no record" % name
    if s == "missing":
        return "%s is missing (%s)" % (name, files_text(want["files"]))
    if have["files"] == want["files"] and have["bytes"] == want["bytes"]:
        return ("%s has other contents than expected" % name)
    return "%s has %s (%s), expected %s (%s)" % (
        name, files_text(have["files"]), size_text(have["bytes"]), files_text(want["files"]),
        size_text(want["bytes"]))


def record_file(profile, version=None):
    """The file a dump record goes in: versions/<version>/version.ini of a
    profile of several versions, else the title file (profile.ini)."""
    vdir = o2n_profile.version_dir(profile, version)
    if vdir:
        return os.path.join(vdir, o2n_profile.VERSION_NAME)
    for path, kind in o2n_profile.files(profile, version):
        if kind in ("title", "single"):
            return path
    raise RecordError("%s has no profile.ini to hold a dump record" % profile)


def write(path, lines_):
    """Puts lines_ (dump lines) into the profile file at path: in place of
    its dump lines and their comment, else at its end. Written to a
    temporary file first."""
    try:
        with open(path) as f:
            old = f.read().splitlines()
    except FileNotFoundError:
        old = []
    keep, at = [], None
    comment = COMMENT.rstrip("\n").split("\n")
    i = 0
    while i < len(old):
        if old[i:i + len(comment)] == comment:
            at = len(keep) if at is None else at
            i += len(comment)
            continue
        if old[i].split("=", 1)[0].strip() == KEY and "=" in old[i]:
            at = len(keep) if at is None else at
            i += 1
            continue
        keep.append(old[i])
        i += 1
    block = comment + list(lines_)
    if at is None:
        if keep and keep[-1].strip():
            keep.append("")
        at = len(keep)
    new = keep[:at] + block + keep[at:]
    tmp = path + ".tmp"
    with open(tmp, "w", newline="\n") as f:
        f.write("\n".join(new) + "\n")
    os.replace(tmp, path)
