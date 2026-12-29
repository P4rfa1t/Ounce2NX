"""The console's SD card for scripts/sdftp.py, three ways:

  ftp            the console's FTP app (O2N_FTP_HOST, O2N_FTP_PORT,
                 O2N_FTP_USER, O2N_FTP_PASS in .env); the default
  usb            the console's USB file transfer app (MTP), reached with gio
                 (GLib's file tool; gvfs-mtp), on macOS with scripts/
                 o2n_mtp.py; the first MTP storage that has
                 switch/ounce2nx, or on a card Ounce2NX never reached, the one
                 storage with a switch folder. Any other gio URI (mtp://...,
                 file:///...) works the same way.
  <card folder>  the card itself, mounted on this computer (a card reader)

Paths are the card's, from its root (/switch/ounce2nx/...). Every way lists,
reads and writes the same. A file is written to <name>.part, checked, and
then replaces <name>; one that is already there with the same bytes is left
alone. The checks: size plus SHA-256 of sampled 1 MiB ranges (FTP and a
mounted card), size only over MTP (its app serves whole files only), and on
every way the SHA-256 that its folder's list has for it (below); full=True
compares the SHA-256 of the whole file (over MTP by reading it back into a
temporary file). Only FTP resumes a .part that a stopped copy left. Over gio,
a file whose name starts with '-' is written in place and then checked
(gio rename reads such a name as an option).

Every way keeps a game's file lists true (include/o2n/filecheck.h): before
the first change to one of a game's list folders in a command, its list is
read and deleted on the card; finish_lists, called when the command ended
well, writes each changed folder's list again. A command that stops leaves
the folders it changed without a list. The SHA-256 of a file sent is taken
from the bytes sent; of a file found the same on the card, from a cache of
local files' SHA-256s (HashCache).
"""
import atexit
import hashlib
import json
import ntpath
import os
import posixpath
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from ftplib import FTP, Error as FtpError, error_perm, error_temp

MACOS = sys.platform == "darwin"
ROOT = "/switch/ounce2nx"
GAMES = ROOT + "/games"
SAMPLE = 1 << 20
CHUNK = 4 << 20

# A game's file lists: include/o2n/filecheck.h.
FILES_NAME = "files.sha256"  # O2N_FILES_NAME
FILES_NEXT = "files.sha256.new"  # O2N_FILES_NEXT
FILES_HEADER = "# o2n files 1"  # O2N_FILES_HEADER
NEVER_LISTED = ("game.ini", "settings.ini", "packed.ini", "shaders-warm.txt", "drawdump.txt",
                ".o2n-restart", FILES_NAME, FILES_NEXT,  # .o2n-restart: O2N_RESTART_NAME
                "dlc-off.ini",  # O2N_PACKED_DLC_OFF_NAME
                "patches.ini")  # O2N_PATCH_FILE_NAME: the player's own patches
NEVER_LISTED_ENDS = (".part", ".o2n-part")
NEVER_LISTED_DIRS = ("logs", "modules")
# The folders of a game with a list of their own, by name, as the check
# finds them: base (parked: base.off, base.off-<2..99>), updates/<v> (up to
# 10 digits, parked the same) and dlc/<id> (turned off: <id>.off). The
# game's folder lists its top-level files.
PARK = r"(\.off(-([2-9]|[1-9][0-9]))?)?"
BASE_RE = re.compile(r"base" + PARK)
UPDATE_RE = re.compile(r"[0-9]{1,10}" + PARK)
DLC_UNIT_RE = re.compile(r"[0-9A-Fa-f]{16}(\.off)?")
SHA_RE = re.compile(r"[0-9a-f]{64}")
LINE_RE = re.compile(r"([0-9a-f]{64}) ([0-9]+) (.+)")


class CardError(Exception):
    fix = ""  # what helps, where it is known


def card_component(name):
    """Validate a single portable download name, independent of host OS."""
    device = name.split('.', 1)[0].rstrip().upper()
    if (not name or name.endswith((' ', '.')) or any(ord(c) < 32 or c in '/\\:<>"|?*' for c in name)
            or device in ('CON', 'PRN', 'AUX', 'NUL', 'CONIN$', 'CONOUT$')
            or (len(device) == 4 and device[:3] in ('COM', 'LPT') and device[3] in '0123456789¹²³')):
        raise CardError('invalid download name: %r' % name)
    return name


def files_listed(rel, top):
    """Whether a file at rel (a path from a list's folder, '/' between
    names) may be listed, as o2n_files_listed says: never what the console
    writes or rewrites, nor the list itself. top: rel is in the game's
    folder itself, where only plain files directly in it are listed. logs/
    and modules/ count as the path's first name only."""
    if not rel:
        return False
    names = rel.split("/")
    if top and len(names) > 1:
        return False
    if names[-1] in NEVER_LISTED or names[-1].endswith(NEVER_LISTED_ENDS):
        return False
    return not (len(names) > 1 and names[0] in NEVER_LISTED_DIRS)


# The longest path a list's line may hold (o2n_files_parse refuses longer).
FILES_REL_MAX = 0x2ff


def list_path_ok(rel):
    """Whether a list's line can hold rel (o2n_files_parse): relative, no
    empty, "." or ".." name, no control character, at most FILES_REL_MAX
    bytes. A file whose path cannot be a line is left out of its list."""
    return bool(rel) and not rel.startswith("/") and \
        len(rel.encode("utf-8", "surrogateescape")) <= FILES_REL_MAX and \
        not any(ord(c) < 0x20 or ord(c) == 0x7f for c in rel) and \
        all(n not in ("", ".", "..") for n in rel.split("/"))


def listable(rel, top):
    """files_listed, for a path a list's line can hold."""
    return files_listed(rel, top) and list_path_ok(rel)


def list_unit(path):
    """(list folder, path from it, top) for a card path in a game's folder;
    None for one in no list folder (logs/, modules/, a file directly in
    updates/ or dlc/, the game's folder itself, anything outside games/)."""
    p = posixpath.normpath(path)
    if not p.startswith(GAMES + "/"):
        return None
    names = p[len(GAMES) + 1:].split("/")
    game = GAMES + "/" + names[0]
    if len(names) == 2:
        return game, names[1], True
    if len(names) >= 3 and BASE_RE.fullmatch(names[1]):
        return game + "/" + names[1], "/".join(names[2:]), False
    if len(names) >= 4 and ((names[1] == "updates" and UPDATE_RE.fullmatch(names[2])) or
                            (names[1] == "dlc" and DLC_UNIT_RE.fullmatch(names[2]))):
        return "/".join([game] + names[1:3]), "/".join(names[3:]), False
    return None


def unit_folder(path):
    """True for a folder that holds a list of its own: a game's folder, its
    base*, updates/<v>* and dlc/<id>* folders."""
    p = posixpath.normpath(path)
    if not p.startswith(GAMES + "/"):
        return False
    names = p[len(GAMES) + 1:].split("/")
    if len(names) == 1:
        return bool(names[0])
    if len(names) == 2:
        return bool(BASE_RE.fullmatch(names[1]))
    return len(names) == 3 and bool((names[1] == "updates" and UPDATE_RE.fullmatch(names[2])) or
                                    (names[1] == "dlc" and DLC_UNIT_RE.fullmatch(names[2])))


def files_text(entries):
    """A list's bytes: {path: (sha256, size)}, sorted by path (byte order)."""
    lines = [FILES_HEADER] + ["%s %d %s" % (entries[r][0], entries[r][1], r)
                              for r in sorted(entries, key=lambda r: r.encode("utf-8"))]
    return ("\n".join(lines) + "\n").encode("utf-8")


def parse_files(data):
    """{path: (sha256, size)} of a list's bytes; None when they are no list
    (a wrong line, a bad path, a path twice, cut short)."""
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return None
    lines = text.split("\n")
    if len(lines) < 2 or lines[0] != FILES_HEADER or lines[-1] != "":
        return None
    out = {}
    for line in lines[1:-1]:
        m = LINE_RE.fullmatch(line)
        if not m or m.group(3) in out or not list_path_ok(m.group(3)):
            return None
        out[m.group(3)] = (m.group(1), int(m.group(2)))
    return out


# --- local files' SHA-256s ------------------------------------------------
CACHE_NAME = "sha256-cache.json"
CACHE_KEEP_DAYS = 90  # an entry not used for that long goes
RACY_NS = 2 * 10 ** 9  # a file changed this recently may change again unseen


CACHE_DIR = None  # set by a program with a work folder of its own (the desktop app's engine)


def cache_dir():
    """Where the cache is kept: CACHE_DIR, else O2N_WORK when set, else
    ~/.cache/ounce2nx (XDG_CACHE_HOME when set); never in the repository."""
    if CACHE_DIR:
        return CACHE_DIR
    work = (os.environ.get("O2N_WORK") or "").strip()
    if work:
        try:
            import o2n_profile  # scripts/o2n_profile.py: a path as typed
            work = o2n_profile.user_path(work)
        except ImportError:
            work = os.path.expanduser(work.strip("\"'"))
        return os.path.abspath(work)
    base = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    return os.path.join(base, "ounce2nx")


def file_stamp(local):
    """(real path, size, date in ns) of a local file: what the cache keys on."""
    st = os.stat(local)
    return os.path.realpath(local), st.st_size, st.st_mtime_ns


class HashCache:
    """The full SHA-256 of local files (or of a range of one), by the file's
    real path, size and date; one file in cache_dir(). A file whose size or
    date changed is hashed again."""

    def __init__(self, path):
        self.path = path
        self.hear = None  # told each n bytes a new hash reads
        self.files = None  # {real path: [size, date ns, {"<base>:<size>": sha256}, day used]}
        self.dirty = False
        self.read_bytes = 0  # bytes read to hash them here (not while sending)

    def _load(self):
        if self.files is None:
            self.files = self._read()

    def _read(self):
        try:
            with open(self.path) as f:
                doc = json.load(f)
        except (OSError, ValueError):
            return {}
        files = doc.get("files") if isinstance(doc, dict) and doc.get("version") == 1 else None
        return files if isinstance(files, dict) else {}

    @staticmethod
    def _entry(e, stamp):
        return isinstance(e, list) and len(e) == 4 and e[0] == stamp[1] and e[1] == stamp[2] \
            and isinstance(e[2], dict)

    def get(self, stamp, base, size):
        self._load()
        e = self.files.get(stamp[0])
        if not self._entry(e, stamp):
            return None
        sha = e[2].get("%d:%d" % (base, size))
        if not isinstance(sha, str) or not SHA_RE.fullmatch(sha):
            return None
        e[3] = int(time.time() // 86400)
        return sha

    def put(self, stamp, base, size, sha):
        if time.time_ns() - stamp[2] < RACY_NS:
            return
        self._load()
        e = self.files.get(stamp[0])
        if not self._entry(e, stamp):
            e = self.files[stamp[0]] = [stamp[1], stamp[2], {}, 0]
        e[2]["%d:%d" % (base, size)] = sha
        e[3] = int(time.time() // 86400)
        self.dirty = True

    def sha256(self, local, base, size):
        """The SHA-256 of size bytes of local from base: from the cache, else
        read (and kept)."""
        stamp = file_stamp(local)
        sha = self.get(stamp, base, size)
        if sha is None:
            with open(local, "rb") as f:
                sha = file_sha256(f, base, size, CHUNK, self.hear)
            self.read_bytes += size
            if file_stamp(local) == stamp:
                self.put(stamp, base, size, sha)
        return sha

    def save(self):
        """Writes the cache, merged with what another program wrote since;
        a cache that cannot be written is only a cache."""
        if not self.dirty:
            return
        files = self._read()
        files.update(self.files)
        today = int(time.time() // 86400)
        files = {k: e for k, e in files.items()
                 if isinstance(e, list) and len(e) == 4 and isinstance(e[3], int) and
                 today - e[3] <= CACHE_KEEP_DAYS}
        tmp = "%s.%d.tmp" % (self.path, os.getpid())
        try:
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
            with open(tmp, "w") as f:
                json.dump({"version": 1, "files": files}, f, separators=(",", ":"))
            os.replace(tmp, self.path)
            self.files, self.dirty = files, False
        except OSError:
            try:
                os.remove(tmp)
            except OSError:
                pass


_CACHE = [None]


def hash_cache():
    """The cache of cache_dir() (made when first needed)."""
    path = os.path.join(cache_dir(), CACHE_NAME)
    if _CACHE[0] is None or _CACHE[0].path != path:
        if _CACHE[0] is not None:
            _CACHE[0].save()
        _CACHE[0] = HashCache(path)
    return _CACHE[0]


@atexit.register
def _save_cache():
    # Also when a command stops: the hashes stay true, only the lists wait.
    if _CACHE[0] is not None:
        _CACHE[0].save()


def owned(path):
    """path, if it lies under ROOT: everything is written only there."""
    if ".." in path.split("/") or "\\" in path or ":" in path or "\0" in path:
        raise CardError("invalid card path: %s" % path)
    path = posixpath.normpath(path)
    if path != ROOT and not path.startswith(ROOT + "/"):
        raise CardError("refusing to write outside %s: %s" % (ROOT, path))
    return path


def file_sha256(f, offset, length, chunk=1 << 20, hear=None):
    """hear(n), when given, is told each n bytes read."""
    h = hashlib.sha256()
    feed(h, f, offset, length, chunk, hear)
    return h.hexdigest()


def feed(h, f, offset, length, chunk=1 << 20, hear=None):
    """length bytes of f from offset into the hash h."""
    f.seek(offset)
    left = length
    while left > 0:
        b = f.read(min(left, chunk))
        if not b:
            break
        h.update(b)
        left -= len(b)
        if hear:
            hear(len(b))


def sample_offsets(size):
    if size <= 8 * SAMPLE:
        return [(0, size)]
    step = (size - SAMPLE) // 7
    return [(k * step, SAMPLE) for k in range(8)]


def mac_name(name):
    """Whether a file has a name macOS gives its own: Finder's .DS_Store, and
    ._<name>, where a FAT or exFAT drive keeps what macOS knows about <name>.
    Nothing Ounce2NX puts on a card has one."""
    return name == ".DS_Store" or name.startswith("._")


def mac_file(folder, name):
    """Whether macOS, not the game, put the file into a dump: a ._<name> is
    told by its first bytes (AppleDouble)."""
    if not mac_name(name) or name == ".DS_Store":
        return mac_name(name)
    try:
        with open(os.path.join(folder, name), "rb") as f:
            return f.read(4) == b"\0\5\x16\7"
    except OSError:
        return False


def flush_file(f):
    """The file's bytes onto the drive itself."""
    f.flush()
    try:
        # macOS' fsync leaves them in the drive's own cache.
        import fcntl
        fcntl.fcntl(f.fileno(), fcntl.F_FULLFSYNC)
        return
    except (ImportError, AttributeError, OSError):
        pass  # another system, or a drive without this command
    os.fsync(f.fileno())


def copy_range(src, base, size, dst, progress=None, hasher=None):
    """size bytes of the file src from base into a new file dst; hasher, when
    given, hears the bytes."""
    with open(src, "rb") as f, open(dst, "wb") as o:
        f.seek(base)
        left = size
        while left > 0:
            b = f.read(min(left, CHUNK))
            if not b:
                raise CardError("%s ended early" % src)
            if hasher is not None:
                hasher.update(b)
            o.write(b)
            left -= len(b)
            if progress:
                progress(len(b))
        flush_file(o)


class Progress:
    """A line every 30 s while one file of a larger copy goes."""

    def __init__(self, name, size, done_before, total):
        self.name, self.size, self.before, self.total = name, size, done_before, total
        self.sent, self.skip, self.t0 = 0, 0, time.time()  # skip: resumed from
        self.last = self.t0

    def __call__(self, n):
        self.sent += n
        now = time.time()
        if now - self.last < 30:
            return
        self.last = now
        rate = self.sent / 1e6 / max(now - self.t0, 1e-3)
        done = self.before + self.skip + self.sent
        print("    %s: %.0f/%.0f MB, %.1f MB/s, all files %.1f/%.1f GB, ~%d min left" %
              (self.name, (self.skip + self.sent) / 1e6, self.size / 1e6, rate, done / 1e9,
               self.total / 1e9,
               (self.total - done) / 1e6 / max(rate, 1e-3) / 60), flush=True)


class NoProgress:
    skip = 0

    def __call__(self, n):
        pass


def moved_away(made, src):
    """The folders known to be made, without src and what it held (a renamed
    folder: a later copy there makes it again)."""
    src = src.rstrip("/")
    return {m for m in made if m != src and not m.startswith(src + "/")}


def under(p, top):
    return p == top or p.startswith(top + "/")


class ListUnit:
    """One list folder in a command: its list as it was on the card (old;
    None until read) and what the command did to its files (now: path ->
    (sha256, size), or None for a file that went)."""

    def __init__(self, folder, top):
        self.folder, self.top = folder, top
        self.old = None
        self.had = False  # a list was there when read
        self.bad = False  # ... but it was no list
        self.cut = False  # deleted on the card in this command
        self.now = {}

    def entries(self):
        out = {r: e for r, e in self.old.items() if r not in self.now}
        out.update({r: e for r, e in self.now.items() if e is not None})
        return out


class FileLists:
    """Keeps the lists of the folders a command changes true (the module's
    words). The Card's remove, rename, rmdir, remove_tree and put tell it
    what they do."""

    def __init__(self, card):
        self.card = card
        self.units = {}  # list folder -> ListUnit
        self.whole = set()  # list folders remove_tree takes whole

    def hit(self, path, only_listed=True):
        """(ListUnit, path from it) for a card path in a list folder; None
        for one in no list folder, in one going whole, or (only_listed) one
        that is never listed."""
        where = list_unit(path)
        if where is None or any(under(where[0], w) for w in self.whole):
            return None
        folder, rel, top = where
        if only_listed and not listable(rel, top):
            return None
        u = self.units.get(folder)
        if u is None:
            u = self.units[folder] = ListUnit(folder, top)
        return u, rel

    def load(self, u):
        if u.old is None:
            data = self.card.read(u.folder + "/" + FILES_NAME)
            u.had = data is not None
            parsed = parse_files(data) if data is not None else {}
            u.bad = parsed is None
            u.old = parsed or {}

    def cut(self, u):
        """Before the first change to the folder: its list off the card."""
        self.load(u)
        if not u.cut:
            for n in (FILES_NAME, FILES_NEXT):
                self.card._remove(u.folder + "/" + n)
            u.cut = True

    def cut_if_listed(self, u, rel):
        """Before rel (a file or a folder) goes or moves: the list is cut
        when it names rel or a file under it."""
        self.load(u)
        if u.bad or any(under(r, rel) for r in u.entries()):
            self.cut(u)

    def seen(self, path, sha, size):
        """A file put in this command, sent or found the same."""
        h = self.hit(path)
        if h:
            h[0].now[h[1]] = (sha, size)

    def removing(self, path, folder=False):
        """Before a file (or a folder, with what it holds) goes."""
        where = list_unit(path)
        if folder and where and where[2]:
            return None  # a folder in the game's folder: its list names nothing in it
        h = self.hit(path, only_listed=not folder)
        if h:
            self.cut_if_listed(*h)
        return h

    def removed(self, h):
        u, rel = h
        for r in list(u.entries()):
            if under(r, rel):
                u.now[r] = None

    def forget(self, path):
        """The folder path and what it held are gone."""
        for f in [f for f in self.units if under(f, path)]:
            del self.units[f]

    def renaming(self, src, dst):
        """(what moves) before a rename: a list folder's state goes with it;
        a file or folder inside one is cut out of its list and carried. A
        name that is never listed moves nothing (put's .part to its name)."""
        if unit_folder(src):
            return None
        ws, wd = list_unit(src), list_unit(dst)
        if not (ws and listable(ws[1], ws[2])):
            ws = None
        if not (ws or wd and listable(wd[1], wd[2])):
            return False
        hs = self.hit(src, only_listed=False) if ws else None
        hd = self.hit(dst, only_listed=False)
        moving = {}
        if hs:
            self.cut_if_listed(*hs)
            moving = {r: e for r, e in hs[0].entries().items() if under(r, hs[1])}
        if hd and (moving or listable(hd[1], hd[0].top)):
            self.cut(hd[0])
        return hs, hd, moving

    def renamed(self, src, dst, before):
        src, dst = posixpath.normpath(src), posixpath.normpath(dst)
        if before is None:
            # A list folder renamed (parked, turned off): its list moved
            # inside it; state left at dst is stale (FAT cannot rename over).
            self.forget(dst)
            for f in [f for f in self.units if under(f, src)]:
                u = self.units.pop(f)
                u.folder = dst + f[len(src):]
                self.units[u.folder] = u
            return
        if before is False:
            return
        hs, hd, moving = before
        if hs:
            self.removed(hs)
        if hd:
            if not moving and listable(hd[1], hd[0].top):
                hd[0].now[hd[1]] = None  # unknown bytes: put says them next
            for r, e in moving.items():
                to = hd[1] + r[len(hs[1]):]
                if listable(to, hd[0].top):
                    hd[0].now[to] = e

    def finish(self):
        """Writes the list of each folder this command changed or put files
        into, when it differs from the one on the card: the entries of the
        old list for files not touched that are still there with their
        size, and the files put. Nothing for a folder that is gone or has
        nothing to list."""
        card = self.card
        for folder in sorted(self.units):
            u = self.units[folder]
            self.load(u)
            new = u.entries()
            new = {r: e for r, e in new.items() if listable(r, u.top)}
            same = u.had and not u.cut and not u.bad
            if same and new == u.old:
                continue
            carried = [r for r in new if r not in u.now]
            by_dir = {}
            for r in carried:
                by_dir.setdefault(r.rpartition("/")[0], []).append(r)
            for d, rels in sorted(by_dir.items()):
                have = card.entries(folder + "/" + d if d else folder)
                for r in rels:
                    if have.get(r.rpartition("/")[2]) != new[r][1]:
                        del new[r]
            if not new:
                if u.had:
                    self.cut(u)
                continue
            if not card.is_dir(folder):
                continue
            self.cut(u)
            nxt, lst = folder + "/" + FILES_NEXT, folder + "/" + FILES_NAME
            if card.can_rename():
                card.put_bytes(files_text(new), nxt, quiet=True)
                if card.size(lst) is not None:
                    card._remove(lst)
                card._rename(nxt, lst)
            else:
                card.put_bytes(files_text(new), lst, quiet=True)
            print("  listed   %s (%d file%s)" % (lst, len(new), "" if len(new) == 1 else "s"),
                  flush=True)
        self.units = {}


class Card:
    """What every way does; the ways supply the primitives below."""

    label = ""
    verb = "copied"
    checks = ("size + sampled sha256", "sha256")
    resumes = False  # a .part left by a stopped copy is continued
    lasting = True  # what a stopped copy leaves is there for the next one

    # --- primitives ---------------------------------------------------
    def list(self, path):
        """The names in a folder ([] if there is none)."""
        raise NotImplementedError

    def entries(self, path):
        """{name: size} of what a folder holds (a folder in it: None); {} if
        there is none. Ways that list sizes with the names answer in one go."""
        return {n: self.size(path + "/" + n) for n in self.list(path)}

    def size(self, path):
        """A file's size, None if there is none."""
        raise NotImplementedError

    def exists(self, path):
        raise NotImplementedError

    def free_bytes(self, path):
        """Bytes available at a destination, or None if the backend cannot tell."""
        return None

    def get(self, path, local):
        """Copies a file to the local path."""
        raise NotImplementedError

    def _remove(self, path):
        """True if a file was removed (a folder is not)."""
        raise NotImplementedError

    def is_dir(self, path):
        """True for a folder (a link to one is not)."""
        raise NotImplementedError

    def _rmdir(self, path):
        """True if an empty folder was removed."""
        raise NotImplementedError

    def mkdirs(self, path):
        raise NotImplementedError

    def _rename(self, src, dst):
        raise NotImplementedError

    def recover_promotion(self, dst):
        backup = dst + ".o2n-backup"
        if self.size(backup) is None:
            return
        if self.size(dst) is not None:
            raise CardError("both %s and its recovery copy %s exist; resolve them before "
                            "retrying" % (dst, backup))
        self.rename(backup, dst)

    def promote(self, src, dst):
        backup = dst + ".o2n-backup"
        self.recover_promotion(dst)
        had_old = self.size(dst) is not None
        if had_old:
            self.rename(dst, backup)
        try:
            self.rename(src, dst)
        except Exception:
            if had_old:
                try:
                    self.recover_promotion(dst)
                except Exception:
                    pass  # Keep the backup for recovery after reconnecting.
            raise
        if had_old and not self.remove(backup):
            raise CardError("published %s but could not remove recovery copy %s" %
                            (dst, backup))
    def can_rename(self):
        """False: files are written in place, and folders keep their names."""
        return True

    def send(self, local, base, size, part, progress):
        """size bytes of local from base into the file part. When
        self.hashing is a hash, the way feeds it the size bytes from base
        (those sent, and those a resumed copy sent before) and sets
        self.hashed; one that cannot leaves it, and put reads the file."""
        raise NotImplementedError

    def holds(self, local, base, size, path, full):
        """True if path, of that size already, holds those bytes."""
        raise NotImplementedError

    def reconnect(self):
        pass

    def close(self):
        pass

    # --- built on them --------------------------------------------------
    hashing = None
    hashed = False

    @property
    def lists(self):
        """The lists this command keeps (FileLists); made when first needed:
        the ways have no __init__ of Card's to run."""
        lists = self.__dict__.get("_lists")
        if lists is None:
            lists = self.__dict__["_lists"] = FileLists(self)
        return lists

    def remove(self, path):
        """True if a file was removed (a folder is not). A listed file's list
        goes first."""
        h = self.lists.removing(path)
        ok = self._remove(path)
        if ok and h:
            self.lists.removed(h)
        return ok

    def rmdir(self, path):
        """True if an empty folder was removed."""
        ok = self._rmdir(path)
        if ok:
            self.lists.forget(posixpath.normpath(path))
        return ok

    def rename(self, src, dst):
        """A file or folder renamed; a list folder takes its list along."""
        before = self.lists.renaming(src, dst)
        self._rename(src, dst)
        self.lists.renamed(src, dst, before)

    def finish_lists(self):
        """At the end of a command that went well: the lists of the folders
        it changed, written again (FileLists.finish)."""
        try:
            self.lists.finish()
        finally:
            hash_cache().save()

    def read(self, path):
        """A small file's bytes, None if there is none."""
        if self.size(path) is None:
            return None
        d = tempfile.mkdtemp(prefix="o2n-card-")
        try:
            local = os.path.join(d, "file")
            self.get(path, local)
            with open(local, "rb") as f:
                return f.read()
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def same(self, local, base, size, path, full):
        return self.size(path) == size and self.holds(local, base, size, path, full)

    def listed_sha(self, path):
        """The SHA-256 that the list of path's folder has for it, or None."""
        hit = self.lists.hit(path)
        if hit is None:
            return None
        self.lists.load(hit[0])
        return hit[0].entries().get(hit[1], (None,))[0]

    def listed_other(self, local, base, size, path):
        """Whether that list has other bytes for path than the local ones: a
        change that keeps the size, and that the samples miss."""
        sha = self.listed_sha(path)
        return sha is not None and sha != hash_cache().sha256(local, base, size)

    def put(self, local, path, full=False, base=0, size=None, done_before=0, total=None,
            quiet=False, digest=None):
        """local (size bytes from base; default all) to path, through
        path.part, checked; nothing when path holds them already. Returns the
        size. A file of a list folder goes into its list (digest: the
        bytes' SHA-256 when known). quiet: no line, no progress."""
        path = owned(path)
        self.recover_promotion(path)
        size = os.path.getsize(local) - base if size is None else size
        check = self.checks[1 if full else 0]
        listed = self.lists.hit(path) is not None

        def progress():
            if quiet:
                return NoProgress()
            return Progress(posixpath.basename(path), size, done_before,
                            size if total is None else total)
        if self.same(local, base, size, path, full) and \
                (full or not self.listed_other(local, base, size, path)):
            # Counted as done, so a progress (the app's bar) moves while
            # files are checked, not only while they are sent.
            progress()(size)
            if not quiet:
                print("  same     %s" % path, flush=True)
            if listed:
                self.lists.seen(path, digest or hash_cache().sha256(local, base, size), size)
            return size
        if listed:
            self.lists.cut(self.lists.hit(path)[0])
        self.mkdirs(posixpath.dirname(path))
        part = self.part_of(path)
        if part == path and self.size(path) is not None:
            raise CardError("cannot safely replace %s through gio; use another card backend" % path)
        stamp = file_stamp(local) if listed and digest is None else None
        self.hashing, self.hashed = (hashlib.sha256() if stamp else None), False
        t0 = time.time()
        try:
            have = self.send(local, base, size, part, progress()) or 0
        finally:
            hasher, hashed = self.hashing, self.hashed
            self.hashing, self.hashed = None, False
        dt = time.time() - t0
        if not self.same(local, base, size, part, full):
            self.remove(part)
            raise CardError("verification failed for %s (the copy differs); removed it, run "
                            "again" % path)
        if part != path:
            self.promote(part, path)
        if listed:
            if digest is None and hasher is not None and hashed:
                digest = hasher.hexdigest()
                if file_stamp(local) == stamp:
                    hash_cache().put(stamp, base, size, digest)
            self.lists.seen(path, digest or hash_cache().sha256(local, base, size), size)
        if not quiet:
            print("  %-8s %s (%d bytes%s, %.1f MB/s, %s ok)" %
                  (self.verb, path, size, ", resumed at %d" % have if have else "",
                   (size - have) / 1e6 / max(dt, 1e-3), check), flush=True)
        return size

    def part_of(self, path):
        """Where put writes path before it is checked and renamed into place."""
        return path + ".part"

    def remove_tree(self, path, done=None):
        """Deletes a file, or a folder and everything in it; a link is
        deleted, never followed. Gone already: nothing to do. done(path) after
        each file or folder; CardError for one that does not go. A list
        folder's list goes first, so one stopped half way leaves none."""
        path = owned(path)
        if not self.is_dir(path):
            if self.remove(path):
                if done:
                    done(path)
            elif self.exists(path):
                raise CardError("cannot delete %s" % path)
            return
        names = self.list(path)
        whole = unit_folder(path)
        h = None
        if whole:
            self.lists.forget(path)
            for n in (FILES_NAME, FILES_NEXT):
                if n in names and self._remove(path + "/" + n) and done:
                    done(path + "/" + n)
            self.lists.whole.add(path)
        else:
            h = self.lists.removing(path, folder=True)
        try:
            for name in names:
                if whole and name in (FILES_NAME, FILES_NEXT):
                    continue
                if name not in (".", "..") and "/" not in name:
                    self.remove_tree(path + "/" + name, done)
        finally:
            self.lists.whole.discard(path)
        if h:
            self.lists.removed(h)
        if self.rmdir(path):
            if done:
                done(path)
        elif self.exists(path):
            raise CardError("cannot delete the folder %s" % path)

    def put_bytes(self, data, path, quiet=False):
        """Small data to path, checked in full."""
        d = tempfile.mkdtemp(prefix="o2n-card-")
        try:
            local = os.path.join(d, "data")
            with open(local, "wb") as f:
                f.write(data)
            self.put(local, path, full=True, quiet=quiet,
                     digest=hashlib.sha256(data).hexdigest())
        finally:
            shutil.rmtree(d, ignore_errors=True)


class FtpCard(Card):
    verb = "uploaded"
    resumes = True

    def __init__(self, connect):
        self.connect = connect
        self.ftp = connect()
        self.label = "FTP"
        self.made = set()

    def reconnect(self):
        try:
            self.ftp.close()
        except Exception:
            pass
        self.ftp = self.connect()

    def close(self):
        try:
            self.ftp.quit()
        except Exception:
            pass

    def list(self, path):
        try:
            return sorted(card_component(posixpath.basename(n)) for n in self.ftp.nlst(path)
                          if posixpath.basename(n) not in ("", ".", ".."))
        except (error_perm, error_temp):
            return []

    def exists(self, path):
        parent, name = posixpath.split(path.rstrip("/"))
        return name in self.list(parent)

    def size(self, path):
        """The file's size, read from its folder's listing (LIST): the
        console's FTP server can take longer than the time-out to answer SIZE
        for a file of gigabytes. None for a folder or no entry; SIZE only
        when the listing has the name in a form not read here."""
        parent, name = posixpath.split(path.rstrip("/"))
        lines = []
        try:
            self.ftp.retrlines("LIST " + (parent or "/"), lines.append)
        except (error_perm, error_temp):
            return None
        for line in lines:
            f = line.split(None, 8)
            if len(f) == 9 and f[8] == name:
                if f[0][:1] == "d":
                    return None  # a folder
                if f[0][:1] == "-" and f[4].isdigit():
                    return int(f[4])
        if not self.exists(path):
            return None
        try:
            self.ftp.voidcmd("TYPE I")
            return self.ftp.size(path)
        except error_perm:
            return None

    def entries(self, path):
        """From one LIST of the folder; a line not read here leaves its name
        out."""
        lines = []
        try:
            self.ftp.retrlines("LIST " + (path.rstrip("/") or "/"), lines.append)
        except (error_perm, error_temp):
            return {}
        out = {}
        for line in lines:
            f = line.split(None, 8)
            if len(f) == 9 and f[8] not in (".", ".."):
                if f[0][:1] == "d":
                    out[f[8]] = None
                elif f[0][:1] == "-" and f[4].isdigit():
                    out[f[8]] = int(f[4])
        return out

    def get(self, path, local):
        with open(local, "wb") as f:
            self.ftp.retrbinary("RETR " + path, f.write, blocksize=1 << 16)

    def _remove(self, path):
        try:
            self.ftp.delete(owned(path))
            return True
        except error_perm:
            return False

    def is_dir(self, path):
        try:
            self.ftp.cwd(path)
        except (error_perm, error_temp):
            return False
        self.ftp.cwd("/")
        return True

    def _rmdir(self, path):
        try:
            self.ftp.rmd(owned(path))
        except error_perm:
            return False
        self.made = moved_away(self.made, path)
        return True

    def mkdirs(self, path):
        cur = ""
        for p in owned(path).strip("/").split("/"):
            cur += "/" + p
            if cur not in self.made and not self.exists(cur):
                self.ftp.mkd(cur)
            self.made.add(cur)

    def _rename(self, src, dst):
        self.ftp.rename(owned(src), owned(dst))
        self.made = moved_away(self.made, src)

    def sha256(self, path):
        h = hashlib.sha256()
        self.ftp.retrbinary("RETR " + path, h.update, blocksize=1 << 16)
        return h.hexdigest()

    def range_sha256(self, path, offset, length):
        """SHA-256 of length bytes at offset, read with REST + RETR and cut short."""
        h = hashlib.sha256()
        conn = self.ftp.transfercmd("RETR " + path, rest=offset)
        left = length
        try:
            while left > 0:
                b = conn.recv(min(left, 1 << 16))
                if not b:
                    break
                h.update(b)
                left -= len(b)
        finally:
            conn.close()
        try:
            self.ftp.voidresp()  # 226, or 426 because the transfer was cut short
        except Exception:
            pass
        return h.hexdigest()

    def holds(self, local, base, size, path, full):
        with open(local, "rb") as f:
            if full:
                return self.sha256(path) == file_sha256(f, base, size)
            return all(self.range_sha256(path, off, n) == file_sha256(f, base + off, n)
                       for off, n in sample_offsets(size))

    def send(self, local, base, size, part, progress):
        on_card = self.size(part)
        have = on_card or 0
        if have > size or (have and not self.holds(local, base, have, part, False)):
            self.remove(part)  # what a stopped copy sent of another file
            have, on_card = 0, None
        h = self.hashing
        # A STOR with no bytes makes an empty file: game data has some.
        if have < size or on_card is None:
            progress.skip = have
            with open(local, "rb") as f:
                if h is not None and have:
                    feed(h, f, base, have, CHUNK)  # what a stopped copy sent
                f.seek(base + have)
                self.ftp.storbinary(("APPE " if have else "STOR ") + owned(part),
                                    Slice(f, size - have, h), blocksize=1 << 16,
                                    callback=lambda b: progress(len(b)))
        elif h is not None:
            with open(local, "rb") as f:
                feed(h, f, base, size, CHUNK)  # all sent before
        self.hashed = h is not None
        return have


class Slice:
    """At most n bytes of f from where it is, for storbinary; hasher, when
    given, hears them."""

    def __init__(self, f, n, hasher=None):
        self.f, self.n, self.hasher = f, n, hasher

    def read(self, k):
        k = min(k, self.n)
        b = self.f.read(k) if k > 0 else b""
        self.n -= len(b)
        if self.hasher is not None:
            self.hasher.update(b)
        return b


class LocalCard(Card):
    """The card mounted on this computer: root is its folder."""

    def __init__(self, root):
        root = os.path.expanduser(root)
        if os.name == "nt":
            if re.fullmatch(r"[A-Za-z]:", root):
                root += "\\"
            elif ntpath.splitdrive(root)[0] and not ntpath.isabs(root):
                raise CardError("use an absolute drive path for the card: %s" % root)
        root = os.path.realpath(root)
        if not os.path.isdir(root):
            raise CardError("%s is not a folder (the card's root, mounted)" % root)
        self.root = root
        self.label = "the card at %s" % root

    def at(self, path):
        parts = path.strip("/").split("/") if path != "/" else []
        if not path.startswith("/") or path.startswith("//") or any(
                p in (".", "..") or "\\" in p or ":" in p or "\0" in p or
                (os.name == "nt" and p.endswith((" ", "."))) for p in parts):
            raise CardError("invalid card path: %s" % path)
        dest = os.path.join(self.root, *parts)
        # Reads also serve console folders such as Nintendo/Album. Paths under
        # our subtree must resolve within that subtree, including on Windows.
        boundary = self.root
        card_path = posixpath.normpath(path)
        if os.name == "nt":
            card_path = card_path.lower()
        if card_path == ROOT or card_path.startswith(ROOT + "/"):
            boundary = os.path.join(self.root, *ROOT.strip("/").split("/"))
        norm = os.path.normcase
        resolved = os.path.realpath(dest)
        try:
            inside = norm(os.path.commonpath([boundary, resolved])) == norm(boundary)
        except ValueError:  # different drives
            inside = False
        if not inside:
            raise CardError("card path leaves %s: %s" % (boundary, path))
        return dest

    def list(self, path):
        try:
            return sorted(n for n in os.listdir(self.at(path)) if not (MACOS and mac_name(n)))
        except OSError:
            return []

    def exists(self, path):
        return os.path.exists(self.at(path))

    def free_bytes(self, path):
        folder = self.at(path)
        while not os.path.isdir(folder) and folder != self.root:
            folder = os.path.dirname(folder)
        return shutil.disk_usage(folder).free

    def size(self, path):
        p = self.at(path)
        return os.path.getsize(p) if os.path.isfile(p) else None

    def entries(self, path):
        try:
            with os.scandir(self.at(path)) as it:
                return {e.name: (e.stat().st_size if e.is_file() else None) for e in it
                        if not (MACOS and mac_name(e.name))}
        except OSError:
            return {}

    def get(self, path, local):
        shutil.copyfile(self.at(path), local)

    def _remove(self, path):
        try:
            os.remove(self.at(owned(path)))
            return True
        except (FileNotFoundError, IsADirectoryError, PermissionError):
            # A folder: PermissionError on some systems (macOS unlink).
            return False

    def is_dir(self, path):
        p = self.at(path)
        return os.path.isdir(p) and not os.path.islink(p)

    def _rmdir(self, path):
        folder = self.at(owned(path))
        try:
            if MACOS:
                # One that list() calls empty may hold macOS' files.
                left = os.listdir(folder)
                if left and all(map(mac_name, left)):
                    for n in left:
                        self._drop(os.path.join(folder, n))
            os.rmdir(folder)
            return True
        except OSError:
            return False

    def mkdirs(self, path):
        os.makedirs(self.at(owned(path)), exist_ok=True)

    @staticmethod
    def _drop(file):
        try:
            os.remove(file)
        except OSError:
            pass

    def _rename(self, src, dst):
        new = self.at(owned(dst))
        os.replace(self.at(owned(src)), new)
        if MACOS:
            # The console would show it as a file of the game.
            self._drop(os.path.join(os.path.dirname(new), "._" + os.path.basename(new)))

    promote = Card.rename

    def holds(self, local, base, size, path, full):
        ranges = [(0, size)] if full else sample_offsets(size)
        with open(local, "rb") as a, open(self.at(path), "rb") as b:
            return all(file_sha256(a, base + off, n) == file_sha256(b, off, n)
                       for off, n in ranges)

    def send(self, local, base, size, part, progress):
        copy_range(local, base, size, self.at(owned(part)), progress, self.hashing)
        self.hashed = self.hashing is not None
        return 0


def gio(*args, check=True):
    """Runs gio (GLib's file tool: gvfs reaches MTP devices); its result."""
    try:
        p = subprocess.run(["gio"] + list(args), capture_output=True, text=True)
    except OSError as e:
        raise CardError("gio: %s (install glib2 and gvfs-mtp for USB)" % e)
    if check and p.returncode != 0:
        raise CardError("gio %s: %s" % (" ".join(args), (p.stderr or p.stdout).strip()))
    return p


# What gio copy -p prints while it copies: "Transferred" or "Copied", then
# "1.7 GB out of 3.0 GB (...)", each over the last (\r).
GIO_DONE_RE = re.compile(r"([0-9.]+)\W?(bytes?|kB|MB|GB) out of ")
GIO_UNITS = {"byte": 1, "bytes": 1, "kB": 10 ** 3, "MB": 10 ** 6, "GB": 10 ** 9}


def gio_copy(src, uri, size, progress):
    """gio copy of the file src of size bytes; progress(n) hears of its bytes
    as they go. (Its exit code, what it said on stderr.)"""
    try:
        p = subprocess.Popen(["gio", "copy", "-p", src, uri], stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             env=dict(os.environ, LC_ALL="C.UTF-8"))
    except OSError as e:
        raise CardError("gio: %s (install glib2 and gvfs-mtp for USB)" % e)
    told, tail = 0, b""
    with p:
        for b in iter(lambda: p.stdout.read1(4096), b""):
            tail = (tail + b)[-400:]
            for n, unit in GIO_DONE_RE.findall(tail.decode("utf-8", "replace"))[-1:]:
                done = min(int(float(n) * GIO_UNITS[unit]), size)
                if done > told:
                    progress(done - told)
                    told = done
        said = p.stderr.read().decode("utf-8", "replace").strip()
    if p.returncode == 0:
        progress(size - told)
    return p.returncode, said


def pick_storage(storages, has):
    """The storage that holds switch/ounce2nx; on a card Ounce2NX never
    reached, the one storage with a switch folder (the homebrew SD card),
    where the first copy makes switch/ounce2nx. None when neither is clear.
    has(uri) tells whether a path exists."""
    with_root = [s for s in storages if has(s + ROOT)]
    if with_root:
        return with_root[0]
    with_switch = [s for s in storages if has(s + "/switch")]
    return with_switch[0] if len(with_switch) == 1 else None


def mtp_card():
    """The root of the MTP storage (a console's USB file transfer app) to
    use (pick_storage), mounting MTP devices gio lists."""
    out = gio("mount", "-li").stdout
    roots = sorted({l.split("activation_root=")[1].strip() for l in out.splitlines()
                    if "activation_root=mtp://" in l})
    mounted = [l.split("->")[1].strip() for l in out.splitlines()
               if l.strip().startswith("Mount(") and "mtp://" in l]
    for r in roots:
        if not any(m.startswith(r) for m in mounted):
            gio("mount", r, check=False)
    storages = []
    # A device can be listed both as activation root and as mount: once each.
    for r in dict.fromkeys(x.rstrip("/") + "/" for x in roots + mounted):
        for storage in gio("list", r, check=False).stdout.split("\n"):
            storage = storage.strip()
            if storage and r + storage not in storages:
                storages.append(r + storage)
    found = pick_storage(storages,
                         lambda uri: gio("info", uri, check=False).returncode == 0)
    if found:
        return found
    if not storages:
        raise CardError("no console found over USB: on the console, open Ounce2NX, System, "
                        "Transfer files, and connect the cable")
    # Short: gio mount -li lists every drive of this computer.
    raise CardError("no SD card with switch/ounce2nx, and not exactly one with a switch "
                    "folder, among the %d USB (MTP) storages found. On a new card, make the "
                    "folder switch on its SD card, or copy once over FTP." % len(storages))


class MtpCard(Card):
    checks = ("sha256", "sha256")

    def room(self, size, what):
        free = shutil.disk_usage(self.tmpdir).free
        if free < size + (256 << 20):
            raise CardError("%.1f GiB free in %s, %.1f GiB needed for %s; give --tmp DIR on a "
                            "drive with room" % (free / (1 << 30), self.tmpdir,
                                                 size / (1 << 30), what))

    def holds(self, local, base, size, path, full):
        self.room(size, "reading %s back" % posixpath.basename(path))
        with tempfile.TemporaryDirectory(prefix="o2n-readback-", dir=self.tmpdir,
                                         ignore_cleanup_errors=True) as d:
            back = os.path.join(d, "file")
            self.get(path, back)
            with open(local, "rb") as a, open(back, "rb") as b:
                return file_sha256(a, base, size) == file_sha256(b, 0, os.path.getsize(back))


class GioCard(MtpCard):
    """A card reached with gio: over USB (MTP), or any gio URI."""

    def __init__(self, uri, tmpdir):
        self.uri = uri.rstrip("/")
        self.tmpdir = tmpdir
        self.label = "USB (%s)" % self.uri if self.uri.startswith("mtp://") else self.uri
        self.made = set()

    def at(self, path):
        return self.uri + "/" + path.strip("/")

    def list(self, path):
        p = gio("list", self.at(path), check=False)
        return sorted(n.strip() for n in p.stdout.splitlines() if n.strip()) \
            if p.returncode == 0 else []

    def exists(self, path):
        return gio("info", self.at(path), check=False).returncode == 0

    def size(self, path):
        p = gio("info", "-a", "standard::size,standard::type", self.at(path), check=False)
        if p.returncode != 0 or "standard::type: 2" in p.stdout:  # 2: a folder
            return None
        for line in p.stdout.splitlines():
            if "standard::size:" in line:
                return int(line.split(":")[-1].strip())
        return None

    def get(self, path, local):
        p = gio("copy", self.at(path), local, check=False)
        if p.returncode != 0:
            raise CardError("reading %s failed: %s" % (path, (p.stderr or p.stdout).strip()))

    def entries(self, path):
        """From one gio list -l: name, size and type a line."""
        p = gio("list", "-l", self.at(path), check=False)
        if p.returncode != 0:
            return {}
        out = {}
        for line in p.stdout.splitlines():
            f = line.rsplit("\t", 2)
            if len(f) == 3 and f[0] and f[1].isdigit():
                out[f[0]] = None if f[2] == "(directory)" else int(f[1])
        return out

    def _remove(self, path):
        if self.is_dir(path):
            return False
        return gio("remove", self.at(owned(path)), check=False).returncode == 0

    def is_dir(self, path):
        p = gio("info", "-a", "standard::type", self.at(path), check=False)
        return p.returncode == 0 and "standard::type: 2" in p.stdout  # 2: a folder

    def _rmdir(self, path):
        if not self.is_dir(path) or self.list(path):
            return False
        if gio("remove", self.at(owned(path)), check=False).returncode != 0:
            return False
        self.made = moved_away(self.made, self.at(path))
        return True

    def mkdirs(self, path):
        uri = self.at(owned(path))
        if uri in self.made:
            return
        p = gio("mkdir", "-p", uri, check=False)  # an existing folder is an error
        if p.returncode != 0 and gio("info", uri, check=False).returncode != 0:
            raise CardError("gio mkdir -p %s: %s" % (uri, (p.stderr or p.stdout).strip()))
        self.made.add(uri)

    def part_of(self, path):
        # gio rename takes the new name as an argument, and its option parser
        # reads a name that starts with '-' as an option: it accepts no '--'
        # before it, and gio move fails over MTP. Such a file (one game's
        # bulletcache/-1954451011.bin) is written in place, checked after.
        return path if posixpath.basename(path).startswith("-") else path + ".part"

    def _rename(self, src, dst):
        gio("rename", self.at(owned(src)), posixpath.basename(dst))
        self.made = moved_away(self.made, self.at(src))

    def send(self, local, base, size, part, progress):
        self.remove(part)
        src, d, reader = local, None, None
        h = self.hashing
        if base != 0 or size != os.path.getsize(local):
            # A part of a big file: an MTP copy sends a whole file of known size.
            self.room(size, "a part of %s" % os.path.basename(local))
            d = tempfile.mkdtemp(prefix="o2n-part-", dir=self.tmpdir)
            src = os.path.join(d, "part")
            copy_range(local, base, size, src, hasher=h)
        elif h is not None:
            # gio reads the file itself: hashed beside it, from the same
            # bytes in the system's file cache.
            reader = HashReader(local, base, size, h)
            reader.start()
        try:
            code, said = gio_copy(src, self.at(owned(part)), size, progress)
        finally:
            if d:
                shutil.rmtree(d, ignore_errors=True)
            if reader:
                reader.join()
        if code != 0:
            self.remove(part)
            raise CardError("gio copy to %s failed (%s); run again (finished files are "
                            "skipped)" % (part, said or "exit %d" % code))
        self.hashed = h is not None and (reader is None or reader.ok)
        return 0


def win_mtp_helper(repo=None):
    root = repo or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(root, "external", "bin", "o2n-mtp.exe")


class WinMtpCard(MtpCard):
    """A USB card reached through the toolkit's Windows Portable Devices helper."""

    def __init__(self, tmpdir, repo=None):
        self.helper = win_mtp_helper(repo)
        if not os.path.isfile(self.helper):
            raise CardError("Windows USB transfer needs %s. Install the Windows toolkit or "
                            "run ./scripts/build-mtp.sh in MSYS2 UCRT64." % self.helper)
        self.tmpdir = tmpdir
        self.reconnect()

    def _invoke(self, operation, *args, missing_ok=False):
        try:
            result = subprocess.run([self.helper, operation, *args], capture_output=True,
                                    encoding="utf-8", stdin=subprocess.DEVNULL,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
        except (OSError, UnicodeError) as e:
            raise CardError("Windows MTP %s: %s" % (operation, e)) from e
        if missing_ok and result.returncode == 3:  # Helper's object-not-found exit status.
            return None
        if result.returncode != 0:
            detail = result.stderr.strip() or "helper exited %s" % result.returncode
            raise CardError("Windows MTP %s: %s" % (operation, detail))
        try:
            rows = [json.loads(line) for line in result.stdout.split("\n") if line.strip()]
            if any(not isinstance(row, dict) for row in rows):
                raise ValueError("expected a JSON object on each line")
            return rows
        except ValueError as e:
            raise CardError("invalid Windows MTP %s response: %s" % (operation, e)) from e

    def _at(self, operation, path, *args, **kwargs):
        return self._invoke(operation, self.device, self.storage, path.strip("/"),
                            *args, **kwargs)

    def reconnect(self):
        storages = self._invoke("storages")
        if not storages:
            raise CardError("no MTP device with storage found over USB: start the console's USB "
                            "file transfer app and connect the cable")
        for key, folder in (("has_root", ROOT), ("has_switch", "/switch")):
            matches = [s for s in storages if s.get(key)]
            if len(matches) > 1:
                raise CardError("multiple USB (MTP) storages have %s; disconnect the other "
                                "devices or storages and try again" % folder)
            if matches:
                selected = matches[0]
                self.device, self.storage = selected["device_id"], selected["storage_id"]
                name = selected["device_name"] or self.device
                storage_name = selected["storage_name"] or self.storage
                self.label = "USB (%s / %s)" % (name, storage_name)
                self.made = set()
                return
        raise CardError("no USB (MTP) storage has %s or /switch. On a new card, create the "
                        "switch folder or copy once over FTP." % ROOT)

    # Card.read downloads through get, and Card.close has no session to release.
    def list(self, path):
        return sorted(row["name"] for row in self._at("list", path))

    def _stat(self, path):
        rows = self._at("stat", path)
        if len(rows) != 1 or not {"exists", "is_dir", "size"} <= rows[0].keys():
            raise CardError("invalid Windows MTP stat response")
        return rows[0]

    def exists(self, path):
        return self._stat(path)["exists"]

    def is_dir(self, path):
        stat = self._stat(path)
        return stat["exists"] and stat["is_dir"]

    def size(self, path):
        stat = self._stat(path)
        return stat["size"] if stat["exists"] and not stat["is_dir"] else None

    def mkdirs(self, path):
        path = owned(path)
        if path not in self.made:
            self._at("mkdirs", path)
            self.made.add(path)

    def _remove(self, path):
        return self._delete("rm", path)

    def _rmdir(self, path):
        return self._delete("rmdir", path)

    def _delete(self, operation, path):
        path = owned(path)
        removed = self._at(operation, path, missing_ok=True) is not None
        self.made = moved_away(self.made, path)
        return removed

    def _rename(self, src, dst):
        src, dst = owned(src), owned(dst)
        if posixpath.dirname(src) != posixpath.dirname(dst):
            raise CardError("Windows MTP rename requires the source and destination in one folder")
        self._at("rename", src, posixpath.basename(dst))
        self.made = moved_away(self.made, src)

    def get(self, path, local):
        self._at("get", path, os.fspath(local))

    def send(self, local, base, size, part, progress):
        part = owned(part)
        self.remove(part)
        self._at("put", part, os.fspath(local), "--offset", str(base), "--length", str(size))
        progress(size)
        return 0
class HashReader(threading.Thread):
    """Hashes size bytes of a file from base while another program sends it."""

    def __init__(self, local, base, size, h):
        super().__init__(daemon=True)
        self.local, self.base, self.size, self.h = local, base, size, h
        self.ok = False

    def run(self):
        try:
            with open(self.local, "rb") as f:
                feed(self.h, f, self.base, self.size, CHUNK)
            self.ok = True
        except OSError:
            pass


def ftp_connect():
    host = os.environ.get("O2N_FTP_HOST") or os.environ.get("O2N_DEVICE_IP")
    if not host:
        raise CardError("set O2N_FTP_HOST (in .env) to the console's address, or use "
                        "--via usb")
    port = (os.environ.get("O2N_FTP_PORT") or "5000").strip()
    if not re.fullmatch(r"[0-9]{1,5}", port) or not 0 < int(port) < 65536:
        raise CardError("the FTP port %s is not a port number" % port)
    ftp = FTP()
    try:
        ftp.connect(host, int(port), timeout=20)
        ftp.login(os.environ.get("O2N_FTP_USER", "anonymous"), os.environ.get("O2N_FTP_PASS", ""))
    except error_perm as e:
        ftp.close()
        err = CardError("the FTP app on the console refused the login (%s)" % e)
        err.fix = "Enter the user and password set in the FTP app"
        raise err
    except (OSError, EOFError, FtpError) as e:
        ftp.close()
        raise CardError("cannot reach %s:%s (%s). Is the FTP app running on the console?" %
                        (host, port, e if str(e) else "it closed the connection"))
    ftp.set_pasv(True)
    return ftp


def open_card(via, tmpdir=None, *, repo=None):
    """The card the way via names: 'ftp' (or empty), 'usb' (or 'mtp'), a gio
    URI, or the folder of a mounted card. Windows USB copies use raw WPD
    unless O2N_WIN_MTP_HELPER=1 explicitly selects the native helper."""
    via = (via or "ftp").strip()
    tmpdir = tmpdir or tempfile.gettempdir()
    if via == "ftp":
        return FtpCard(ftp_connect)
    if via in ("usb", "mtp"):
        if os.name == "nt" and os.environ.get("O2N_WIN_MTP_HELPER") == "1":
            return WinMtpCard(tmpdir, repo)
        if MACOS or os.name == "nt":
            import o2n_mtp  # it imports this module
            return o2n_mtp.MtpCard(tmpdir)
        return GioCard(mtp_card(), tmpdir)
    if "://" in via:
        return GioCard(via, tmpdir)
    return LocalCard(via)
