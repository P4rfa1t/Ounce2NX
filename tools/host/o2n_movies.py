#!/usr/bin/env python3
"""Re-encodes a game's large WebM movies to a smaller size ahead of time and
packs them as a RomFS overlay (movies.pack, see include/o2n/romfs.h). The
runtime serves the pack's bytes in place of the original movie bytes, so the
console decodes a 1280x720 stream instead of, say, a 2560x1440 one: about a
quarter of the decode time and of the decoder's memory.

Each new movie takes the place of the old one byte for byte: same file, same
offset, same length. The re-encoded WebM comes first; its Segment is made to
run to the old movie's end and an EBML Void element covers what is left, so
the old bytes after it are skipped by any WebM reader. Nothing that lists the
file (the RomFS, an archive's file table) changes. Movies inside a CRA
archive (tools/shaders/o2n_cra.py) are scrambled again, and one 16-byte block
in the Void keeps the archive's per-file checksum what it was.

The video is re-encoded with libvpx VP9 (the codec the runtime decodes), at
most --max in size with the aspect ratio kept, at most --fps frames a second
(else the same frame times), under a bitrate cap (--max-rate Mbit/s; without
it 4 Mbit/s for 1280x720 at 30 fps, scaled with the new video's pixels and
its frame rate above 30), and with key
frames at the original's key frame times; audio is copied unchanged. With
--remote the encodes run on another machine over ssh (--hwdec vaapi decodes
there on its GPU; no GPU encodes VP9 that ffmpeg drives well, so the encode
is libvpx on the CPU). Every movie is checked before it goes into the pack:
the new file, as the game will read it, must hold as many video and audio
packets as the original and the same duration.

  o2n_movies.py --h264 [--hwaccel auto|nvenc|qsv|amf|off] [--audio copy|aac] INPUT OUTPUT.mp4
  o2n_movies.py [--nro NRO] [--max 1280x720] [--fps 30] [--max-rate 4]
                [--crf 30] [--remote HOST]
                [--hwdec vaapi] [--only PATH]... [--list] [--check PACK] ROMFS WORK

--check PACK says whether an existing pack holds every movie the options
re-encode, at its place in this dump (one JSON line): a pack made with a
lower bar (larger size or higher frame rate) or for another update misses
some. How the movies in it were made (size, frame rate) is not checked.

The modules in the modules folder next to ROMFS (sdftp.py pull-modules)
are read as if given with --nro.

writes WORK/movies.pack (or --pack). sdftp.py push-movies <profile> uploads
it (the profile's movie_pack).
"""
import argparse
import concurrent.futures
from contextlib import contextmanager, ExitStack
from dataclasses import dataclass, field
import hashlib
from itertools import chain, islice
import json
import math
import mmap
import os
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "shaders"))
import o2n_cra  # noqa: E402
from o2n_shextract import saved_modules  # noqa: E402

EBML = b"\x1a\x45\xdf\xa3"
SEGMENT = b"\x18\x53\x80\x67"
VOID = 0xEC
VOID_HEADER = 9  # ID, then an 8-byte size
OVERLAY_BLOCK = 16
MAGIC = b"O2NROVL1"
HEADER = 0x10
ENTRY = 0x140
PATH_MAX = 0x100
CHECK = 4096
M64 = (1 << 64) - 1
MAX_OVERLAYS = 256  # O2N_ROMFS_MAX_OVERLAYS in include/o2n/romfs.h
SCAN_SCHEMA = 1
ENCODE_SCHEMA = 1  # Bump when the encoded WebM settings or muxing change.
VALIDATION_SCHEMA = 1
SCAN_WORKERS = 8
PROBE_WORKERS = 4
VALIDATE_WORKERS = 2  # CRA ranges can need several copies of an encoded clip.
UPDATE_INTERVAL = 0.5
PHASES = {
    "scanning": ("Looking for movies", "files"),
    "probing": ("Probing movie headers", "movies"),
    "extracting": ("Extracting originals", "movies"),
    "encoding": ("Re-encoding", "movies"),
    "packing": ("Validating and packing", "movies"),
}


class Error(Exception):
    pass


class FitError(Error):
    def __init__(self, size, total, path="", block=OVERLAY_BLOCK):
        self.size = size
        prefix = path + ": " if path else ""
        super().__init__(prefix + ("the new movie (%d bytes) does not fit in the old one's %d bytes "
                                  "(encoded limit %d bytes)" % (size, total, max_fit_bytes(total, block))))


def progress(phase, done=0, total=0, **extra):
    title, unit = PHASES[phase]
    event = dict(phase=phase, done=done, total=total, text=title, unit=unit, unit_key=unit, **extra)
    sys.stdout.write("o2n_movies: progress " + json.dumps(event) + "\n")
    sys.stdout.flush()


class PhaseProgress:
    def __init__(self, phase, done=0, total=0):
        self.phase = phase
        self.done = done
        self.total = total
        self.last = time.monotonic()
        progress(phase, done, total)

    def advance(self, amount=1, force=False):
        self.done += amount
        now = time.monotonic()
        if force or now - self.last >= UPDATE_INTERVAL:
            progress(self.phase, self.done, self.total)
            self.last = now


@contextmanager
def temp_path(directory, suffix=".tmp"):
    fd, path = tempfile.mkstemp(prefix=".o2n-", suffix=suffix, dir=directory)
    os.close(fd)
    try:
        yield path
    finally:
        if os.path.exists(path):
            os.remove(path)


def load_json(path):
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def save_json(path, data):
    with temp_path(os.path.dirname(path)) as tmp:
        with open(tmp, "w", encoding="utf-8", newline="\n") as f:
            json.dump(data, f, separators=(",", ":"))
            f.write("\n")
        os.replace(tmp, path)


def json_key(data):
    return hashlib.sha256(json.dumps(data, sort_keys=True).encode("utf-8")).hexdigest()


def fnv64(d):
    h = 0xcbf29ce484222325
    for b in d:
        h = ((h ^ b) * 0x100000001b3) & M64
    return h


# --- EBML -------------------------------------------------------------------------------


def vint(d, p):
    """An EBML size at p: (value, length); all ones is 'unknown'."""
    if p >= len(d):
        raise Error("EBML cut short")
    b, n = d[p], 1
    while n <= 8 and not b & (0x100 >> n):
        n += 1
    if n > 8 or p + n > len(d):
        raise Error("bad EBML size at 0x%x" % p)
    v = b & ((0x100 >> n) - 1)
    for i in range(1, n):
        v = v << 8 | d[p + i]
    return v, n


def segment(d):
    """Where the Segment's size field is (offset, length), where its data
    starts, its size, and whether the size is 'unknown'."""
    if d[:4] != EBML:
        raise Error("not an EBML file")
    size, n = vint(d, 4)
    p = 4 + n + size
    if d[p:p + 4] != SEGMENT:
        raise Error("no Segment after the EBML header")
    size, n = vint(d, p + 4)
    return p + 4, n, p + 4 + n, size, size == (1 << (7 * n)) - 1


def max_fit_bytes(total, block=OVERLAY_BLOCK):
    # The Void needs two blocks of data. CRA uses one for its checksum fix.
    return total - VOID_HEADER - 2 * block


def fit_segment(new, total, block):
    if len(new) > max_fit_bytes(total, block):
        raise FitError(len(new), total, block=block)
    szpos, szlen, data, size, unknown = segment(new)
    if not unknown and data + size != len(new):
        raise Error("bytes after the Segment")
    if not unknown and szlen != 8:
        raise Error("the Segment's size field is %d bytes, not 8" % szlen)
    return szpos, data, unknown


def check_encode_fit(path, total):
    """Apply fill_to's checks without reading or copying the entire encode."""
    with open(path, "rb") as f:
        size = os.fstat(f.fileno()).st_size
        if not size:
            raise Error("FFmpeg produced an empty encode")
        if size > max_fit_bytes(total):
            raise FitError(size, total)
        with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as new:
            fit_segment(new, total, OVERLAY_BLOCK)


def fill_to(new, total, block):
    """Extend the WebM Segment with a Void. Return the replacement prefix
    through the Void header, padded to a block boundary."""
    szpos, data, unknown = fit_segment(new, total, block)
    void_size = total - len(new) - VOID_HEADER
    d = bytearray(new)
    d += bytes([VOID, 0x01]) + void_size.to_bytes(7, "big")
    if not unknown:
        d[szpos:szpos + 8] = b"\x01" + (total - data).to_bytes(7, "big")
    d += bytes(-len(d) % block)
    return bytes(d)


def block_sum(plain, word):
    """The sum of one 64-bit word of each 16-byte block (the CRA checksum's
    sum, o2n_cra.unscramble)."""
    n = len(plain) // 16
    q = struct.unpack("<%dQ" % (2 * n), plain[:n * 16])
    return sum(q[word::2]) & M64


def cra_range(path, new, source, size):
    """The stored bytes for the start of a CRA file whose plain bytes were
    in source and become new (a whole WebM): fill_to, one more block in the
    Void whose summed word keeps the checksum, scrambled. Returns (stored,
    plain)."""
    plain = bytearray(fill_to(new, size, OVERLAY_BLOCK) + bytes(OVERLAY_BLOCK))
    if len(plain) > size & ~(OVERLAY_BLOCK - 1):
        raise Error("the new movie does not fit in whole blocks of the old one")
    with open(source, "rb") as f:
        old_plain = f.read(len(plain))
    w = o2n_cra.sum_word(path)
    old_sum = block_sum(old_plain, w)
    fix = (old_sum - block_sum(plain, w)) & M64
    struct.pack_into("<Q", plain, len(plain) - 16 + 8 * w, fix)
    plain = bytes(plain)
    stored = o2n_cra.scramble(path, plain)
    back, _ = o2n_cra.unscramble(path, stored)
    if back != plain or block_sum(plain, w) != old_sum:
        raise Error("%s: the scrambled range does not read back" % path)
    return stored, plain


# --- the pack ---------------------------------------------------------------------------


def check_range_count(count):
    if count > MAX_OVERLAYS:
        raise Error("%d overlay ranges exceed the Switch runtime limit of %d; "
                    "select fewer movies (for example with --only or a higher size/FPS limit)"
                    % (count, MAX_OVERLAYS))


def write_pack(out, ranges):
    """Stream spooled ranges in path/offset order, as the runtime expects."""
    check_range_count(len(ranges))
    ranges = sorted(ranges, key=lambda r: (r["path"], r["offset"]))
    for a, b in zip(ranges, ranges[1:]):
        if a["path"] == b["path"] and a["offset"] + a["size"] > b["offset"]:
            raise Error("ranges overlap in %s" % a["path"])
    at = HEADER + ENTRY * len(ranges)
    at += -at % 16
    head = bytearray(MAGIC + struct.pack("<II", len(ranges), ENTRY))
    for r in ranges:
        p = r["path"].encode()
        if not p or len(p) >= PATH_MAX or p.startswith(b"/"):
            raise Error("bad path %r" % r["path"])
        e = bytearray(ENTRY)
        e[:len(p)] = p
        struct.pack_into("<QQQQQ", e, 0x100, r["file_size"], r["offset"], r["size"], at,
                         r["check"])
        head += e
        r["at"] = at
        at += r["size"]
        at += -at % 16
    with temp_path(os.path.dirname(out)) as tmp:
        with open(tmp, "wb") as f:
            f.write(head)
            for r in ranges:
                f.seek(r["at"])
                with open(r["spool"], "rb") as src:
                    shutil.copyfileobj(src, f, 1 << 20)
        os.replace(tmp, out)


def read_pack(path):
    """A pack's ranges: [{path, file_size, offset, length, at, check}]."""
    with open(path, "rb") as f:
        head = f.read(HEADER)
        if len(head) < HEADER or head[:8] != MAGIC:
            raise Error("%s is not a movie pack" % path)
        n, esz = struct.unpack_from("<II", head, 8)
        if esz != ENTRY or n > 1 << 16:
            raise Error("%s: an unknown pack layout" % path)
        size = os.fstat(f.fileno()).st_size
        table = f.read(ENTRY * n)
    if len(table) < ENTRY * n:
        raise Error("%s is cut short" % path)
    out = []
    for i in range(n):
        e = table[i * ENTRY:(i + 1) * ENTRY]
        fs, off, ln, at, chk = struct.unpack_from("<QQQQQ", e, 0x100)
        if not ln or off + ln > fs or at < HEADER + len(table) or at + ln > size:
            raise Error("%s: invalid movie range %d" % (path, i))
        out.append({"path": e[:PATH_MAX].split(b"\0", 1)[0].decode(errors="replace"),
                    "file_size": fs, "offset": off, "length": ln, "at": at, "check": chk})
    return out


def check_pack(romfs, wanted_movies, pack):
    """How a pack covers the movies to re-encode: each needs a range at its
    place in this dump (file, size, offset, and the check of the original's
    first bytes the runtime compares)."""
    ranges = {(r["path"], r["offset"]): r for r in read_pack(pack)}
    missing, stale = [], []
    for m in wanted_movies:
        r = ranges.get((m.romfs_file, m.offset))
        if r is None:
            missing.append(m.path)
            continue
        with open(os.path.join(romfs, m.romfs_file), "rb") as f:
            f.seek(m.offset)
            orig = f.read(min(r["length"], CHECK))
        if r["file_size"] != m.file_size or r["check"] != fnv64(orig):
            stale.append(m.path)
    return {"wanted": len(wanted_movies), "ranges": len(ranges), "missing": missing,
            "stale": stale}


# --- finding the movies -----------------------------------------------------------------


@dataclass
class Movie:
    path: str  # RomFS path, or archive#path
    romfs_file: str
    file_size: int
    offset: int
    size: int
    entry: tuple = None  # o2n_cra entry inside an archive
    info: dict = field(default_factory=dict)


def file_stamp(path):
    st = os.stat(path)
    return [st.st_dev, st.st_ino, st.st_mtime_ns, st.st_ctime_ns, st.st_size]


def cra_indexes(nros):
    indexes = []
    for n in nros:
        # A game saves several modules; one holds the archive's file table.
        try:
            with open(n, "rb") as f:
                entries = o2n_cra.Index(f.read()).files()
        except o2n_cra.Error:
            continue
        if entries:
            indexes.append((max(e[3] + e[2] for e in entries), entries))
    return indexes


def archive_movies(full, rel, size, indexes):
    entries = next((entries for end, entries in indexes if end <= size), None)
    if entries is None:
        print("o2n_movies: warning: %s: a CRA archive and no module holds its file table "
              "(sdftp.py pull-modules)" % rel, file=sys.stderr, flush=True)
        return []
    with open(full, "rb") as f:
        return [Movie("%s#%s" % (rel, e[1]), rel, size, e[3], e[2], e)
                for e in entries if o2n_cra.head(f, e)[:4] == EBML]


def sniff_batch(paths):
    matches = []
    for path in paths:
        with open(path, "rb", buffering=0) as f:
            magic = f.read(4)
            if magic in (EBML, o2n_cra.MAGIC):
                matches.append((path, magic, os.fstat(f.fileno()).st_size))
    return len(paths), matches


def sniff_files(pool, paths):
    """Submit at most two batches per worker at a time, even in flat RomFS trees."""
    paths = iter(paths)
    while True:
        batches = [list(islice(paths, 32)) for _ in range(2 * SCAN_WORKERS)]
        if not batches[0]:
            return
        yield from pool.map(sniff_batch, filter(None, batches))


def directory_entries(directory):
    """Fingerprint names and file times without opening files. On Windows,
    scandir supplies timestamps from the directory enumeration itself."""
    st = os.stat(directory)
    fingerprint = hashlib.sha256()
    dirs, files = [], []
    with os.scandir(directory) as entries:
        ordered = sorted(entries, key=lambda entry: entry.name)
    for entry in ordered:
        if entry.is_dir(follow_symlinks=False):
            if not (hasattr(entry, "is_junction") and entry.is_junction()):
                dirs.append(entry.path)
        elif entry.is_file():
            stat = entry.stat()
            fingerprint.update(os.fsencode(entry.name) + b"\0" +
                               struct.pack("<qq", stat.st_mtime_ns, stat.st_ctime_ns))
            files.append(entry.path)
    return dirs, files, [st.st_dev, st.st_ino, st.st_mtime_ns, len(ordered), fingerprint.hexdigest()]


def scan_movies(romfs, nros, work):
    """Reuse discovery and headers for unchanged directories of the RomFS."""
    root = os.path.realpath(romfs)
    identity = {"schema": SCAN_SCHEMA, "root": root,
                "nros": [[os.path.realpath(n), file_stamp(n)] for n in nros]}
    old = load_json(os.path.join(work, "scan_cache.json"))
    previous = old.get("dirs", {}) if old.get("identity") == identity else {}
    if not isinstance(previous, dict):
        previous = {}
    current, movies, indexes = {}, [], None
    report = PhaseProgress("scanning")
    pending = [root]
    with concurrent.futures.ThreadPoolExecutor(max_workers=SCAN_WORKERS) as pool:
        while pending:
            directory = pending.pop()
            rel_dir = os.path.relpath(directory, root).replace(os.sep, "/")
            dirs, files, stamp = directory_entries(directory)
            pending.extend(reversed(dirs))
            cached = previous.get(rel_dir, {})
            found = None
            if isinstance(cached, dict) and cached.get("stamp") == stamp:
                try:
                    found = [Movie(**data) for data in cached["movies"]]
                except (KeyError, TypeError):
                    pass
            if found is None:
                found = []
                for count, matches in sniff_files(pool, files):
                    report.advance(count)
                    for full, magic, size in matches:
                        rel = os.path.relpath(full, root).replace(os.sep, "/")
                        if magic == EBML:
                            found.append(Movie(rel, rel, size, 0, size))
                        else:
                            if indexes is None:
                                indexes = cra_indexes(nros)
                            found.extend(archive_movies(full, rel, size, indexes))
            else:
                report.advance(len(files))
            current[rel_dir] = {"stamp": stamp, "movies": found}
            movies.extend(found)
    report.advance(0, force=True)
    return movies, {"identity": identity, "dirs": current}


def save_scan(work, cache):
    directories = {path: dict(directory, movies=[vars(m) for m in directory["movies"]])
                   for path, directory in cache["dirs"].items()}
    save_json(os.path.join(work, "scan_cache.json"), dict(cache, dirs=directories))


def run(cmd, **kw):
    flags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, encoding="utf-8", errors="replace",
                       creationflags=flags, **kw)
    if r.returncode:
        raise Error("%s failed (%d): %s" % (cmd[0], r.returncode, r.stderr.strip()[-600:]))
    return r.stdout


STREAM_ENTRIES = ("stream=index,codec_type,codec_name,width,height,r_frame_rate,pix_fmt,"
                  "color_range,color_space,color_primaries,color_transfer:format=duration")


def media_info(streams, duration):
    v = [s for s in streams if s.get("codec_type") == "video"]
    seconds = float(duration) if duration and duration != "N/A" else 0.0
    return {"video": v[0] if v else None,
            "audio": [s for s in streams if s.get("codec_type") == "audio"],
            "duration": seconds if seconds > 0 and math.isfinite(seconds) else 0.0}
def probe(path):
    ffprobe = os.environ.get("O2N_FFPROBE") or "ffprobe"
    j = json.loads(run([ffprobe, "-v", "error", "-show_entries", STREAM_ENTRIES,
                        "-of", "json", path]))
    return media_info(j.get("streams", []), j.get("format", {}).get("duration"))


def head_info(romfs, m, scratch):
    """The movie's video size from its first 64 KiB."""
    with open(os.path.join(romfs, m.romfs_file), "rb") as f:
        f.seek(m.offset)
        size = min(m.size, 1 << 16)
        d = f.read(size & ~15 if m.entry else size)
    if m.entry:
        d, _ = o2n_cra.unscramble(m.entry[1], d)
    with temp_path(scratch, ".webm") as tmp:
        with open(tmp, "wb") as f:
            f.write(d)
        return probe(tmp)


def probe_candidates(romfs, work, movies, only):
    only = set(only)
    candidates = [m for m in movies if not only or m.path in only or m.path.split("#")[-1] in only]
    missing = [m for m in candidates if not m.info]
    report = PhaseProgress("probing", len(candidates) - len(missing), len(candidates))
    if not missing:
        return candidates
    with concurrent.futures.ThreadPoolExecutor(max_workers=PROBE_WORKERS) as pool:
        tasks = {pool.submit(head_info, romfs, m, work): m for m in missing}
        for task in concurrent.futures.as_completed(tasks):
            m = tasks[task]
            try:
                m.info = task.result()
            except Error as e:
                raise Error("%s: %s" % (m.path, e)) from e
            report.advance()
    report.advance(0, force=True)
    return candidates


def packets(path):
    """Packet counts, video keyframe times, streams and duration in one pass."""
    ffprobe = os.environ.get("O2N_FFPROBE") or "ffprobe"
    out = run([ffprobe, "-v", "error", "-show_entries",
               "packet=stream_index,pts_time,flags,size:" + STREAM_ENTRIES, "-of", "compact", path])
    counts, keys, sizes, streams, duration = {}, {}, {}, [], None
    for line in out.splitlines():
        section, *fields = line.split("|")
        values = dict(field.split("=", 1) for field in fields if "=" in field)
        if section == "packet":
            si = int(values["stream_index"])
            counts[si] = counts.get(si, 0) + 1
            sizes[si] = sizes.get(si, 0) + int(values.get("size", "0"))
            if "K" in values.get("flags", "") and values.get("pts_time", "N/A") != "N/A":
                keys.setdefault(si, []).append(values["pts_time"])
        elif section == "stream":
            for key in ("index", "width", "height"):
                if key in values and values[key] != "N/A":
                    values[key] = int(values[key])
            streams.append(values)
        elif section == "format":
            duration = values.get("duration")
    info = media_info(streams, duration)
    if not info["video"]:
        raise Error("ffprobe found no video in %s" % path)
    info["audio_bytes"] = sum(sizes.get(s["index"], 0) for s in info["audio"])
    return counts, keys.get(info["video"]["index"], []), info


# --- extract, encode, check -------------------------------------------------------------


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def extract(romfs, m, folder):
    """Use loose movies directly and keep a checked extraction for each CRA entry."""
    path = os.path.realpath(os.path.join(romfs, m.romfs_file))
    stamp = file_stamp(path)
    if stamp[-1] != m.file_size:
        raise Error("%s: the RomFS file size changed during the scan" % m.path)
    if not m.entry:
        return path, file_sha256(path)
    src = os.path.join(folder, json_key([SCAN_SCHEMA, path, stamp, m.entry]) + ".webm")
    meta = load_json(src + ".json")
    if meta.get("sha256") and os.path.isfile(src):
        digest = file_sha256(src)
        if digest == meta["sha256"]:
            return src, digest
    with open(path, "rb") as f:
        data = o2n_cra.read(f, m.entry)
    if len(data) != m.size:
        raise Error("%s: movie is cut short" % m.path)
    digest = hashlib.sha256(data).hexdigest()
    with temp_path(folder) as tmp:
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, src)
    save_json(src + ".json", {"sha256": digest})
    return src, digest


# The bitrate cap without --max-rate: 4 Mbit/s for a 1280x720 video at 30 fps,
# scaled with the new video's pixels and, above 30, its frames a second, so
# every size gets as many bits a pixel.
AUTO_KBPS = 4000
# The largest --max: a larger decode is unlikely to keep up on the console.
MAX_SIZE = (1280, 720)
AUTO_PIXELS = 1280 * 720
AUTO_FPS = 30


def target_size(w, h, mw, mh):
    s = min(mw / w, mh / h, 1.0)
    return max(2, int(w * s) // 2 * 2), max(2, int(h * s) // 2 * 2)


def rate(r):
    """A frame rate "num/den" as a number (0 when unknown)."""
    try:
        n, d = (r or "0/1").split("/")
        return int(n) / int(d) if int(d) else 0.0
    except ValueError:
        return 0.0


def out_fps(a, v):
    """The new video's frames a second (0 when unknown)."""
    r = rate(v.get("r_frame_rate"))
    return a.fps if a.fps and r > a.fps + 0.01 else r


def cap_kbps(a, v):
    """The video bitrate cap in kbit/s for a movie with video v (0: none):
    --max-rate when given, else AUTO_KBPS scaled to the new size and rate."""
    if a.max_rate is not None:
        return int(round(a.max_rate * 1000))
    w, h = target_size(v["width"], v["height"], a.max[0], a.max[1])
    return int(round(AUTO_KBPS * w * h / AUTO_PIXELS * max(1.0, out_fps(a, v) / AUTO_FPS)))


def wanted(a, v):
    """Whether a movie is re-encoded: larger than --max, or faster than
    --fps when that is given."""
    return v["width"] > a.max[0] or v["height"] > a.max[1] or \
        bool(a.fps) and rate(v.get("r_frame_rate")) > a.fps + 0.01


ENCODERS = ("nvenc", "qsv", "amf")


def h264_options(encoder, quality):
    q = str(max(0, min(51, quality)))
    options = {
        "libx264": ["-crf", q],
        "h264_nvenc": ["-rc", "vbr", "-cq", q, "-b:v", "0"],
        "h264_qsv": ["-global_quality", q],
        "h264_amf": ["-rc", "cqp", "-qp_i", q, "-qp_p", q],
    }
    # QSV's software upload expects semi-planar 8-bit 4:2:0.
    return ["-c:v", encoder, "-profile:v", "main", "-pix_fmt",
            "nv12" if encoder == "h264_qsv" else "yuv420p",
            "-g", "120", "-bf", "0", *options[encoder]]


def choose_encoder(hwaccel="auto", ffmpeg="ffmpeg", quality=23):
    if hwaccel == "off":
        return "libx264"
    errors = (Error, OSError, subprocess.TimeoutExpired)
    try:
        listing = run([ffmpeg, "-hide_banner", "-encoders"], timeout=10).split()
    except errors:
        return "libx264"
    for kind in ENCODERS if hwaccel == "auto" else (hwaccel,):
        encoder = "h264_" + kind
        if encoder not in listing:
            continue
        try:
            run([ffmpeg, "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                 "color=black:s=320x240:r=30", "-frames:v", "1",
                 *h264_options(encoder, quality), "-f", "null", "-"], timeout=15)
            return encoder
        except errors:
            continue
    return "libx264"


def transcode_h264(a):
    src, dst = a.romfs, a.work
    if os.path.realpath(src) == os.path.realpath(dst):
        raise Error("choose a separate video output")
    suffix = os.path.splitext(dst)[1].lower()
    if suffix not in (".mp4", ".mkv", ".mov"):
        raise Error("H.264 output must be MP4, MOV or Matroska")
    ffmpeg = os.environ.get("O2N_FFMPEG") or "ffmpeg"
    video = probe(src)["video"]
    if not video:
        raise Error("no video stream")
    w, h = target_size(video["width"], video["height"], *a.max)
    filters = f"scale={w}:{h}:flags=lanczos,format=yuv420p"
    if a.fps and rate(video.get("r_frame_rate")) > a.fps:
        filters = f"fps={a.fps}," + filters
    cmd = [ffmpeg, "-nostdin", "-y", "-v", "error", "-i", src, "-map", "0:v:0",
           "-map", "0:a?", "-c:a", a.audio, "-vf", filters]
    kbps = cap_kbps(a, video)
    if kbps:
        cmd += ["-maxrate", f"{kbps}k", "-bufsize", f"{2 * kbps}k"]
    encoder = choose_encoder(a.hwaccel, ffmpeg, a.crf)
    folder = os.path.dirname(os.path.abspath(dst))
    os.makedirs(folder, exist_ok=True)
    with temp_path(folder, suffix) as tmp:
        while True:
            print("o2n_movies: encoder " + encoder, flush=True)
            try:
                run([*cmd, *h264_options(encoder, a.crf), tmp])
                result = probe(tmp)["video"] or {}
                if result.get("codec_name") != "h264" or result.get("pix_fmt") != "yuv420p":
                    raise Error("invalid H.264 output")
                break
            except (Error, OSError, subprocess.TimeoutExpired) as exc:
                if encoder == "libx264":
                    raise
                print(f"o2n_movies: {encoder} failed ({exc}), retrying on CPU", file=sys.stderr)
                encoder = "libx264"
        os.replace(tmp, dst)
    return 0


def ffmpeg_args(a, info, keys, src, dst):
    v = info["video"]
    w, h = target_size(v["width"], v["height"], a.max[0], a.max[1])
    vf = "scale=%d:%d:flags=lanczos,format=yuv420p" % (w, h)
    if a.fps and rate(v.get("r_frame_rate")) > a.fps + 0.01:
        vf = "fps=%d," % a.fps + vf
    kbps = cap_kbps(a, v)
    ceiling = getattr(a, "fit_kbps", None)
    if ceiling is not None:
        kbps = min(kbps, ceiling) if kbps else ceiling
    ffmpeg = "ffmpeg" if a.remote else os.environ.get("O2N_FFMPEG") or "ffmpeg"
    cmd = [ffmpeg, "-hide_banner", "-nostdin", "-y", "-loglevel", "error",
           "-nostats", "-stats_period", str(UPDATE_INTERVAL), "-progress", "pipe:1"]
    if a.hwdec == "vaapi":
        cmd += ["-hwaccel", "vaapi", "-hwaccel_device", a.vaapi_device]
    cmd += ["-i", src, "-map", "0", "-c:a", "copy", "-fps_mode", "passthrough",
            "-vf", vf,
            "-c:v", "libvpx-vp9", "-b:v", "%dk" % kbps if kbps else "0",
            "-crf", str(a.crf), "-deadline", "good",
            "-cpu-used", str(a.speed), "-row-mt", "1", "-tile-columns", "2",
            "-threads", str(a.threads), "-g", "600", "-auto-alt-ref", "1", "-lag-in-frames", "25"]
    if ceiling is not None:
        cmd += ["-maxrate", "%dk" % ceiling, "-bufsize", "%dk" % (2 * ceiling)]
    if keys:
        cmd += ["-force_key_frames", ",".join(keys)]
    # The new video is YUV 4:2:0 (format=yuv420p): an RGB source's tags
    # ("gbr", full range) do not describe it, so it keeps scale's defaults.
    rgb = v.get("color_space") == "gbr"
    for k, opt in (("color_range", "-color_range"), ("color_space", "-colorspace"),
                   ("color_primaries", "-color_primaries"), ("color_transfer", "-color_trc")):
        if v.get(k) and v[k] != "unknown" and not rgb:
            cmd += [opt, v[k]]
    cmd += ["-f", "webm", dst]
    return cmd, (w, h)


@dataclass
class EncodeJob:
    src: str
    digest: str
    dst: str
    seconds: float
    movies: list = field(default_factory=list)
    metadata: tuple = None


def encode_path(a, m, digest):
    key = json_key({"schema": ENCODE_SCHEMA, "encoder": "libvpx-vp9", "src_sha256": digest,
                    "max": a.max, "fps": a.fps, "crf": a.crf, "speed": a.speed,
                    "kbps": cap_kbps(a, m.info["video"]), "hwdec": a.hwdec})
    return os.path.join(a.work, "enc", key + ".webm")


def movie_schedule(movies):
    """Longest first, estimating missing durations from source size."""
    known = [m for m in movies if m.info.get("duration", 0) > 0]
    bytes_per_sec = (sum(m.size for m in known) / sum(m.info["duration"] for m in known)
                     if known else 1 << 20)
    weighted = [(m, m.info.get("duration") or max(0.1, m.size / bytes_per_sec)) for m in movies]
    return sorted(weighted, key=lambda pair: (pair[1], pair[0].size), reverse=True)


def prepare_encodes(a, movies):
    jobs = {}
    report = PhaseProgress("extracting", total=len(movies))
    for m, seconds in movie_schedule(movies):
        src, digest = extract(a.romfs, m, os.path.join(a.work, "src"))
        dst = encode_path(a, m, digest)
        if dst not in jobs:
            jobs[dst] = EncodeJob(src, digest, dst, seconds)
        jobs[dst].movies.append(m)
        report.advance()
    report.advance(0, force=True)
    return list(jobs.values())


def ffmpeg_progress(lines):
    """FFmpeg reports microseconds under both out_time_us and legacy out_time_ms."""
    values = {}
    for line in lines:
        key, sep, value = line.strip().partition("=")
        if not sep:
            continue
        if key in ("out_time_us", "out_time_ms"):
            try:
                values[key] = max(0, int(value))
            except ValueError:
                pass
        elif key == "progress":
            micros = values.get("out_time_us", values.get("out_time_ms"))
            if micros is not None:
                yield micros / 1_000_000
            values.clear()


def run_progress(cmd, update):
    flags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
    with tempfile.TemporaryFile() as err:
        with subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=err,
                              encoding="utf-8", errors="replace", creationflags=flags) as p:
            try:
                for seconds in ffmpeg_progress(p.stdout):
                    update(seconds)
            except BaseException:
                p.kill()
                raise
            rc = p.wait()
        if rc:
            err.seek(max(0, err.seek(0, os.SEEK_END) - 600))
            raise Error("%s failed (%d): %s" % (cmd[0], rc, err.read().decode("utf-8", "replace").strip()))


def remote_encode(a, job, info, keys, dst, update):
    rdir = a.remote_dir.rstrip("/")
    token = uuid.uuid4().hex
    rsrc, rdst = "%s/src/%s.webm" % (rdir, job.digest), "%s/enc/%s.webm" % (rdir, token)
    ssh = ["ssh", "-o", "BatchMode=yes", a.remote]
    run(ssh + ["mkdir -p %s %s" % (shlex.quote(rdir + "/src"), shlex.quote(rdir + "/enc"))])
    try:
        have = run(ssh + ["sha256sum < %s" % shlex.quote(rsrc)])
    except Error:
        have = ""
    upload = rsrc + "." + token
    try:
        if have.partition(" ")[0] != job.digest:
            run(["scp", "-q", job.src, "%s:%s" % (a.remote, upload)])
            run(ssh + ["mv %s %s" % (shlex.quote(upload), shlex.quote(rsrc))])
        cmd, _ = ffmpeg_args(a, info, keys, rsrc, rdst)
        run_progress(ssh + [" ".join(shlex.quote(c) for c in cmd)], update)
        run(["scp", "-q", "%s:%s" % (a.remote, rdst), dst])
    finally:
        try:
            run(ssh + ["rm -f %s %s" % (shlex.quote(rdst), shlex.quote(upload))])
        except Error:
            pass


def encode(a, job, update):
    job.metadata = packets(job.src)
    counts, keys, info = job.metadata
    duration = info["duration"] or job.seconds
    clip = min(job.movies, key=lambda m: m.size)

    def elapsed(seconds):
        update(min(seconds / duration, 1.0))

    for opts in chain((a,), fit_options(a, info, counts, duration, clip.size)):
        with temp_path(os.path.dirname(job.dst), ".part") as tmp:
            if opts.remote:
                remote_encode(opts, job, info, keys, tmp, elapsed)
            else:
                cmd, _ = ffmpeg_args(opts, info, keys, job.src, tmp)
                try:
                    run_progress(cmd, elapsed)
                except Error as e:
                    if "'fps_mode'" not in str(e):
                        raise
                    run_progress(["-vsync" if c == "-fps_mode" else c for c in cmd], elapsed)
            try:
                check_encode_fit(tmp, clip.size)
            except FitError as e:
                if opts is a:
                    print("o2n_movies: warning: %s: %s. Retrying with tighter fit settings." %
                          (clip.path, e), file=sys.stderr)
                last_size = e.size
                continue
            # The original key represents the requested settings. The stamp
            # records the actual settings when a retry had to fit the slot.
            if opts is not a:
                save_json(job.dst + ".json", {"schema": ENCODE_SCHEMA, "max": opts.max,
                                             "crf": opts.crf, "speed": opts.speed,
                                             "fit_kbps": opts.fit_kbps,
                                             "sha256": file_sha256(tmp)})
            os.replace(tmp, job.dst)
            return
    raise FitError(last_size, clip.size, clip.path)


def fit_options(a, info, counts, duration, total):
    # Reserve the copied audio payload, a mux header and space per packet.
    # The estimate steers the retries; the exact fit check decides acceptance.
    budget = max_fit_bytes(total) - info.get("audio_bytes", 0) - 1024 - 8 * sum(counts.values())
    ceiling = max(1, int(budget * 8 / (1000 * duration)))
    video = info["video"]
    w, h = target_size(video["width"], video["height"], *a.max)
    tight_crf = max(a.crf, 44)
    settings = [(a.max, max(a.crf, 38)), (a.max, tight_crf)]
    # Scale the planned output by 3/4, 1/2, 3/8 and 1/4, rounded to even pixels.
    for step in (6, 4, 3, 2):
        size = (max(2, w * step // 16 * 2), max(2, h * step // 16 * 2))
        if size != (w, h):
            settings.append((size, tight_crf))
    for size, crf in dict.fromkeys(settings):
        yield argparse.Namespace(**dict(vars(a), max=size, crf=crf,
                                        speed=min(a.speed, 2), fit_kbps=ceiling))


def cached_encode_fits(job):
    try:
        check_encode_fit(job.dst, min(m.size for m in job.movies))
    except (Error, OSError):
        return False
    return True


class EncodeProgress:
    def __init__(self, jobs, pending, clock=time.monotonic):
        self.clock = clock
        self.start = self.last = clock()
        self.lock = threading.Lock()
        self.total = sum(len(job.movies) for job in jobs)
        self.done = self.total - sum(len(job.movies) for job in pending)
        self.total_weight = sum(job.seconds for job in jobs)
        self.work_weight = sum(job.seconds for job in pending)
        self.work = {job.dst: 0.0 for job in pending}
        self.report()

    def report(self):
        now = self.last = self.clock()
        advanced = sum(self.work.values())
        remaining = max(0.0, self.work_weight - advanced)
        fraction = min(1.0, 1 - remaining / self.total_weight)
        extra = {"fraction": fraction}
        if advanced > 0 and remaining > 0 and now > self.start:
            extra["eta_sec"] = math.ceil(remaining * (now - self.start) / advanced)
        progress("encoding", self.done, self.total, **extra)

    def update(self, job, fraction, finished=False):
        with self.lock:
            self.work[job.dst] = max(self.work[job.dst], job.seconds * fraction)
            if finished:
                self.done += len(job.movies)
            if finished or self.clock() - self.last >= UPDATE_INTERVAL:
                self.report()


def run_encodes(a, jobs):
    pending = [job for job in jobs if not cached_encode_fits(job)]
    report = EncodeProgress(jobs, pending)

    def work(job):
        encode(a, job, lambda fraction: report.update(job, fraction))
        report.update(job, 1.0, finished=True)

    failed, first_error = 0, None
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.jobs)) as pool:
        tasks = {pool.submit(work, job): job for job in pending}
        for task in concurrent.futures.as_completed(tasks):
            try:
                task.result()
            except (Error, OSError) as e:
                failed += len(tasks[task].movies)
                detail = str(e) if isinstance(e, FitError) else "%s: %s" % (tasks[task].movies[0].path, e)
                first_error = first_error or detail
                print("o2n_movies: error: %s" % detail, file=sys.stderr)
    if failed:
        raise Error("%d encode(s) failed; no pack written. %s" % (failed, first_error))


def validate(m, source, replacement, fps):
    got, _keys, ginfo = replacement
    want, _keys, winfo = source
    # Audio packets as in the original; video frames as many, or for a lower
    # --fps as many as the duration at that rate holds.
    gv, wv = ginfo["video"]["index"], winfo["video"]["index"]
    ga = sorted(n for i, n in got.items() if i != gv)
    wa = sorted(n for i, n in want.items() if i != wv)
    src_fps = rate(winfo["video"].get("r_frame_rate"))
    expect = want.get(wv, 0)
    if fps and src_fps > fps + 0.01:
        expect = round(expect * fps / src_fps)
    if ga != wa or abs(got.get(gv, 0) - expect) > max(2, expect // 200):
        raise Error("%s: packets %s, the original has %s (video frames expected %d)" % (
            m.path, got, want, expect))
    if abs(ginfo["duration"] - winfo["duration"]) > 0.1:
        raise Error("%s: %.3f s, the original %.3f s" % (m.path, ginfo["duration"],
                                                        winfo["duration"]))


def build_ranges(a, job, spools):
    """Verify the game's view of each encode once, spooling each stored range."""
    with open(job.dst, "rb") as f:
        new = f.read()
    key = json_key([job.digest, hashlib.sha256(new).hexdigest(), VALIDATION_SCHEMA])
    cache = os.path.join(a.work, "verified", key + ".json")
    verified = load_json(cache)
    fps_key = str(a.fps)
    info = verified.get(fps_key)
    ranges = []
    for m, spool in zip(job.movies, spools):
        try:
            if m.entry:
                stored, plain = cra_range(m.entry[1], new, job.src, m.size)
            else:
                stored = plain = fill_to(new, m.size, OVERLAY_BLOCK)
        except Error as e:
            raise Error("%s: %s" % (m.path, e)) from e
        if not info:
            with temp_path(a.work, ".webm") as check:
                with open(check, "wb") as f, open(job.src, "rb") as old:
                    f.write(plain)
                    old.seek(len(plain))
                    shutil.copyfileobj(old, f, 1 << 20)
                if job.metadata is None:
                    job.metadata = packets(job.src)
                replacement = packets(check)
                validate(m, job.metadata, replacement, a.fps)
            info = verified[fps_key] = replacement[2]
            save_json(cache, verified)
        with open(os.path.join(a.romfs, m.romfs_file), "rb") as f:
            f.seek(m.offset)
            orig = f.read(min(len(stored), CHECK))
        with open(spool, "wb") as f:
            f.write(stored)
        ranges.append({"path": m.romfs_file, "file_size": m.file_size, "offset": m.offset,
                       "spool": spool, "size": len(stored), "check": fnv64(orig)})
        v = info["video"]
        sys.stdout.write("  %-60s -> %dx%d %s, %.1f MiB (was %.1f), checked\n" % (
            m.path, v["width"], v["height"], v.get("r_frame_rate"), len(new) / 2**20,
            m.size / 2**20))
    return ranges



def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--hwaccel", choices=("auto", *ENCODERS, "off"), default="auto",
                    help="standalone H.264 encoder preference (default auto)")
    ap.add_argument("--h264", action="store_true", help="transcode INPUT OUTPUT.mp4|mkv|mov")
    ap.add_argument("--audio", choices=("copy", "aac"), default="copy")
    ap.add_argument("romfs", help="the dump's romfs folder")
    ap.add_argument("work", help="work folder (originals, encodes; kept between runs)")
    ap.add_argument("--nro", action="append", default=[],
                    help="a module holding a CRA archive's file table (o2n_cra.py)")
    ap.add_argument("--max", default="1280x720",
                    help="largest video size, at most 1280x720 (the default)")
    ap.add_argument("--crf", type=int, default=30, help="libvpx-vp9 quality (default 30)")
    ap.add_argument("--speed", type=int, default=2, help="libvpx -cpu-used (default 2)")
    ap.add_argument("--fps", type=int,
                    help="highest frame rate (WebM overlays: 1..30, default 30; "
                         "standalone H.264: default keeps the source rate)")
    ap.add_argument("--max-rate", type=float, default=None,
                    help="video bitrate cap in Mbit/s (constrained quality); 0: none; default: "
                         "4 for 1280x720 at 30 fps, scaled with the new video's pixels and its "
                         "frame rate above 30")
    ap.add_argument("--threads", type=int, default=8, help="threads per encode (default 8)")
    ap.add_argument("--jobs", type=int, default=2, help="encodes at once (default 2)")
    ap.add_argument("--remote", help="ssh host to encode on")
    ap.add_argument("--remote-dir", default="o2n-movies",
                    help="its work folder (default ~/o2n-movies)")
    ap.add_argument("--hwdec", choices=("none", "vaapi"), default="none",
                    help="decode on the GPU (where the encode runs)")
    ap.add_argument("--vaapi-device", default="/dev/dri/renderD128")
    ap.add_argument("--only", action="append", default=[], help="only this movie (repeatable)")
    ap.add_argument("--list", action="store_true", help="list the movies and stop")
    ap.add_argument("--pack", help="output (default WORK/movies.pack)")
    ap.add_argument("--check", metavar="PACK",
                    help="whether PACK holds every movie these options re-encode, for this "
                         "dump; prints one line 'o2n_movies: check: {json}' and stops")
    a = ap.parse_args()
    try:
        a.max = tuple(int(x) for x in a.max.lower().split("x"))
        assert len(a.max) == 2 and min(a.max) >= 16
    except (ValueError, AssertionError):
        ap.error("--max takes WxH")
    if a.max[0] > MAX_SIZE[0] or a.max[1] > MAX_SIZE[1]:
        ap.error("--max takes at most %dx%d" % MAX_SIZE)
    if a.max_rate is not None and not 0 <= a.max_rate <= 100:
        ap.error("--max-rate takes 0..100 (Mbit/s)")
    if a.h264 or os.path.isfile(a.romfs):
        a.fps = a.fps or 0
        return transcode_h264(a)
    if a.fps is None:
        a.fps = 30
    if not 1 <= a.fps <= 30:
        ap.error("--fps takes 1..30 for WebM overlays")
    if not a.check and not a.list:
        print("o2n_movies: encoder libvpx-vp9 (WebM overlay)")
    for sub in ("src", "enc", "verified"):
        os.makedirs(os.path.join(a.work, sub), exist_ok=True)
    a.nro += saved_modules(a.romfs, a.nro)
    movies, cache = scan_movies(a.romfs, a.nro, a.work)
    candidates = probe_candidates(a.romfs, a.work, movies, a.only)
    save_scan(a.work, cache)
    big = [m for m in candidates if m.info["video"] and wanted(a, m.info["video"])]
    print("o2n_movies: %d WebM movies, %d larger than %dx%d%s (%.1f MiB)" % (
        len(movies), len(big), a.max[0], a.max[1],
        " or faster than %d fps" % a.fps if a.fps else "", sum(m.size for m in big) / 2**20))
    for m in big:
        v = m.info["video"]
        print("  %-60s %4dx%-4d %s  %.1f MiB" % (m.path, v["width"], v["height"],
                                                v["r_frame_rate"], m.size / 2**20))
    if a.check:
        try:
            r = check_pack(a.romfs, big, a.check)
        except (OSError, Error) as e:
            print("o2n_movies: %s" % e, file=sys.stderr)
            return 1
        r["movies"] = len(movies)
        print("o2n_movies: check: %s" % json.dumps(r, sort_keys=True))
        return 0
    if a.list or not big:
        return 0
    check_range_count(len(big))
    jobs = prepare_encodes(a, big)
    run_encodes(a, jobs)
    report = PhaseProgress("packing", total=len(big))
    out = os.path.abspath(a.pack or os.path.join(a.work, "movies.pack"))
    with ExitStack() as scratch:
        ranges = []
        spools = [[scratch.enter_context(temp_path(a.work)) for _ in job.movies] for job in jobs]
        with concurrent.futures.ThreadPoolExecutor(max_workers=VALIDATE_WORKERS) as pool:
            tasks = [pool.submit(build_ranges, a, job, paths) for job, paths in zip(jobs, spools)]
            for task in concurrent.futures.as_completed(tasks):
                built = task.result()
                ranges.extend(built)
                report.advance(len(built))
        write_pack(out, ranges)
    report.advance(0, force=True)
    print("o2n_movies: %s: %d range(s), %.1f MiB" % (out, len(ranges),
                                                     os.path.getsize(out) / 2**20))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (Error, OSError, o2n_cra.Error) as e:
        print("o2n_movies: error: %s" % e, file=sys.stderr)
        sys.exit(1)
