"""The console's SD card over USB on macOS and Windows, for scripts/o2n_card.py:
a small MTP client. macOS has no MTP of its own: there it uses libusb
(scripts/o2n_nspinstall.py loads it). On Windows the commands go through
Windows' MTP driver (scripts/o2n_wpd.py). On Linux gio does this.

The console is open at Ounce2NX's Transfer files (src/common/mtp.c), or at
another file transfer app with the same USB product ID (057e:201d), such as DBI
("Run MTP responder"). Some of these show several storages, some of which install what is written to them. Only the one with the
card's switch folder is used (o2n_card.pick_storage), and o2n_card.owned keeps
every change inside /switch/ounce2nx.

A file is written to <name>.part, checked and renamed. DBI cannot rename: there
it is written in place, after the old one is deleted. A small old file is kept
on the computer until the new one is checked.

MTP: the "Media Transfer Protocol" specification, revision 1.1. A command, its
data and the response are containers: a header (length, kind, code, transaction)
and the content, little-endian. A container ends with a packet that is not full,
so one of exactly full packets is followed by an empty one.
"""
import hashlib
import os
import posixpath
import struct
import tempfile

import o2n_card as oc
import o2n_nspinstall as usb

MTP_PID = 0x201D
ROOT_HANDLE = 0xFFFFFFFF
CHUNK = 1 << 20  # a multiple of every packet size
TIMEOUT_MS = 60000
DRAIN_MS = 50
DRAIN_MAX = 256 << 20
SMALL = 16 << 20  # an old file up to this size is kept until the new one is checked
UNKNOWN = 0xFFFFFFFF  # a length of 4 GiB and more

COMMAND, DATA, RESPONSE = 1, 2, 3
OP_DEVICE_INFO, OP_OPEN, OP_CLOSE = 0x1001, 0x1002, 0x1003
OP_STORAGES, OP_STORAGE_INFO, OP_HANDLES, OP_INFO = 0x1004, 0x1005, 0x1007, 0x1008
OP_GET, OP_DELETE, OP_SEND_INFO, OP_SEND = 0x1009, 0x100B, 0x100C, 0x100D
OP_GET_PROP, OP_SET_PROP = 0x9803, 0x9804
ANSWERS_DATA = {OP_DEVICE_INFO, OP_STORAGES, OP_STORAGE_INFO, OP_HANDLES, OP_INFO, OP_GET,
                OP_GET_PROP}
PROP_SIZE, PROP_NAME = 0xDC04, 0xDC07
FMT_FILE, FMT_FOLDER = 0x3000, 0x3001
RC_OK, RC_ALREADY_OPEN = 0x2001, 0x201E
RC_TEXT = {0x2005: "not supported", 0x2009: "it is gone", 0x200C: "the card is full",
           0x200D: "it is write-protected", 0x200E: "the card is read-only",
           0x200F: "access denied", 0x2019: "the console is busy"}

SAYS = {
    "fix": "On the console, open Ounce2NX, System, Transfer files, and connect the cable.",
    "not_ready": "Transfer files is not ready on the console.",
    "busy": "Close Android File Transfer, Image Capture and Photos, then try again.",
}


class Refused(oc.CardError):
    """The app on the console answered a command with an error."""

    def __init__(self, what, code):
        super().__init__("the console refused %s: %s" % (
            what, RC_TEXT.get(code, "error %04x" % code)))
        self.code = code


def put_string(text):
    raw = text.encode("utf-16le")
    if len(raw) > 508:
        raise oc.CardError("the name %s is too long for USB" % text)
    return bytes([len(raw) // 2 + 1]) + raw + b"\0\0"


def get_string(data, at):
    n = data[at] if at < len(data) else 0
    raw = bytes(data[at + 1:at + 1 + 2 * n])
    if len(raw) != 2 * n:
        raise oc.CardError("the console sent a name that is cut off")
    return raw.decode("utf-16le", "replace").split("\0", 1)[0]


def get_array(data, at, kind):
    """The numbers (kind: H or I) after their count."""
    n, = struct.unpack_from("<I", data, at)
    size = struct.calcsize(kind)
    if len(data) < at + 4 + n * size:
        raise oc.CardError("the console sent a list that is cut off")
    return struct.unpack_from("<%d%s" % (n, kind), data, at + 4)


class Session:
    """Commands to the app and their answers, over a transport (read, write,
    close, packet, timed_out: scripts/o2n_nspinstall.py LibusbTransport)."""

    def __init__(self, transport):
        self.t = transport
        self.tx = 0
        self.rest = bytearray()  # read, but not used yet
        self.dead = False
        try:
            self._drain()
            try:
                self.run("the connection", OP_OPEN, 1)
            except Refused as e:
                if e.code != RC_ALREADY_OPEN:
                    raise
                # One a stopped copy left open.
                self.run("the connection", OP_CLOSE)
                self.tx = 0
                self.run("the connection", OP_OPEN, 1)
        except BaseException:
            self.t.close()
            raise

    def close(self):
        if not self.dead:
            try:
                self.run("the end", OP_CLOSE)
            except oc.CardError:
                pass
        self.t.close()

    def _drain(self):
        """Reads away what a stopped copy left unread."""
        got = 0
        while got < DRAIN_MAX:
            data = self._usb(self.t.read, CHUNK, DRAIN_MS)
            if not data and self.t.timed_out:
                return
            got += len(data) or CHUNK

    def _usb(self, call, *args):
        try:
            return call(*args)
        except usb.InstallError as e:
            self.dead = True
            raise oc.CardError("the USB connection broke (%s). Start the file transfer on the "
                               "console again, then copy again" % e)

    def _write(self, data):
        view = memoryview(data)
        while True:
            n = self._usb(self.t.write, view, TIMEOUT_MS)
            view = view[n:]
            if not view:
                return
            if not n:
                self.dead = True
                raise oc.CardError("the console takes no more data over USB. Start the file "
                                   "transfer there again, then copy again")

    def _fill(self, need):
        """Reads until need bytes are there. (An empty packet ends the
        container before it.)"""
        empty = 0
        while len(self.rest) < need:
            data = self._usb(self.t.read, CHUNK, TIMEOUT_MS)
            empty = 0 if data else empty + 1
            if not data and self.t.timed_out or empty > 8:
                self.dead = True
                raise oc.CardError("the console does not answer over USB. Start the file "
                                   "transfer there again, then copy again")
            self.rest += data

    def _container(self, sink=None):
        """(kind, code, content) of the next one; a file's data goes to sink
        instead of into the content."""
        self._fill(12)
        total, kind, code, tx = struct.unpack_from("<IHHI", self.rest)
        if kind not in (DATA, RESPONSE) or total < 12:
            self.dead = True
            raise oc.CardError("the console sent something that is no MTP answer")
        del self.rest[:12]
        if tx != self.tx:
            self.dead = True
            raise oc.CardError("the console answered another command")
        left = total - 12
        if kind == RESPONSE or sink is None:
            if left > 64 << 20:
                self.dead = True
                raise oc.CardError("the console sent an answer of %d bytes" % left)
            self._fill(left)
            content = bytes(self.rest[:left])
            del self.rest[:left]
            return kind, code, content
        # A file. One of 4 GiB and more names no length: its size is known
        # from its entry (sink.size).
        if total == UNKNOWN:
            left = sink.size
        while left:
            if not self.rest:
                self._fill(1)
            part = bytes(self.rest[:left])
            del self.rest[:left]
            sink.write(part)
            left -= len(part)
        return kind, code, b""

    def run(self, what, code, *params, data=None, source=None, size=0, sink=None):
        """One command: its answer's (data, numbers). data: content sent with
        it; source: a function that gives the next up to n bytes of a file of
        size. what: for the message when the console refuses."""
        if self.dead:
            raise oc.CardError("the USB connection is closed")
        if code != OP_OPEN:
            self.tx += 1
        self._write(struct.pack("<IHHI%dI" % len(params), 12 + 4 * len(params), COMMAND, code,
                                self.tx, *params))
        if data is not None or source is not None:
            self._send(code, data, source, size)
        kind, got, content = self._container(sink)
        answer = b""
        if kind == DATA:
            answer = content
            kind, got, content = self._container()
        if kind != RESPONSE:
            self.dead = True
            raise oc.CardError("the console sent data twice")
        if got != RC_OK:
            raise Refused(what, got)
        return answer, struct.unpack("<%dI" % (len(content) // 4), content[:len(content) // 4 * 4])

    def _send(self, code, data, source, size):
        size = len(data) if data is not None else size
        total = 12 + size
        head = struct.pack("<IHHI", min(total, UNKNOWN), DATA, code, self.tx)
        if data is not None:
            self._write(head + data)
        else:
            # The header goes with the first bytes; every write but the last
            # is of full packets.
            left = size
            try:
                while head or left:
                    part = source(min(left, CHUNK - len(head)))
                    self._write(head + part if head else part)
                    left -= len(part)
                    head = b""
            except BaseException:
                self.dead = True  # the console waits for the rest
                raise
        if total % self.t.packet == 0:
            self._write(b"")


class _Sink:
    """Takes a file's bytes; size: how many its entry names."""

    def __init__(self, write, size):
        self.to, self.size, self.got = write, size, 0

    def write(self, data):
        self.to(data)
        self.got += len(data)


class MtpCard(oc.Card):
    """A card reached over USB with the client above."""

    checks = ("size", "sha256")
    label = "USB"

    def __init__(self, tmpdir, transport=None, session=None):
        self.tmpdir = tmpdir
        if session is None and transport is None and os.name == "nt":
            import o2n_wpd  # it imports this module
            session = o2n_wpd.open_session()
        if session is None and transport is None:
            try:
                transport = usb.open_usb(pid=MTP_PID, says=SAYS)
            except usb.InstallError as e:
                raise oc.CardError("%s %s" % (e, e.fix) if e.fix else str(e))
        self.s = session or Session(transport)
        # {folder's handle: {name: [handle, is a folder, size]}}
        self.seen = {}
        self.renames = None  # whether the app can rename; not known yet
        self.kept = None
        try:
            self.storage = self._pick()
        except BaseException:
            self.close()
            raise

    def close(self):
        self.s.close()

    # --- the storages ----------------------------------------------------
    def _pick(self):
        names = {}
        for i in get_array(self.s.run("its storages", OP_STORAGES)[0], 0, "I"):
            try:
                names[i] = get_string(self.s.run("a storage", OP_STORAGE_INFO, i)[0], 26)
            except Refused:
                continue  # one without a card in it
        # What installs is never looked at, and the card's own name first:
        # the list of installed games takes long.
        order = sorted((i for i in names if "install" not in names[i].lower()),
                       key=lambda i: "sd card" not in names[i].lower())

        def has(place):
            self.storage, _, path = place.partition("/")
            self.storage = int(self.storage)
            self.seen = {}
            return self.is_dir("/" + path)
        found = oc.pick_storage([str(i) for i in order], has)
        self.seen = {}
        if found is None:
            raise oc.CardError("no SD card with a switch folder on the USB connection")
        return int(found)

    # --- the tree --------------------------------------------------------
    def _info(self, handle):
        """[handle, is a folder, size] and the name of an entry."""
        d = self.s.run("an entry", OP_INFO, handle)[0]
        if len(d) < 53:
            raise oc.CardError("the console sent an entry that is cut off")
        fmt, _, size = struct.unpack_from("<HHI", d, 4)
        kind, = struct.unpack_from("<H", d, 42)
        folder = fmt == FMT_FOLDER or kind == 1
        if size == UNKNOWN and not folder:
            size, = struct.unpack("<Q", self.s.run("a size", OP_GET_PROP, handle, PROP_SIZE)[0])
        return [handle, folder, 0 if folder else size], get_string(d, 52)

    def _children(self, handle):
        if handle not in self.seen:
            out = {}
            for h in get_array(self.s.run("a folder's list", OP_HANDLES, self.storage, 0,
                                          handle)[0], 0, "I"):
                try:
                    entry, name = self._info(h)
                except Refused:
                    continue  # deleted meanwhile
                if name and "/" not in name:
                    out.setdefault(name, entry)
            self.seen[handle] = out
        return self.seen[handle]

    def _find(self, path):
        """Its entry, or None. As the console finds it: in any case."""
        at = [ROOT_HANDLE, True, 0]
        for name in path.strip("/").split("/") if path.strip("/") else ():
            if not at[1]:
                return None
            here = self._children(at[0])
            entry = here.get(name)
            if entry is None:
                low = name.lower()
                entry = next((e for n, e in here.items() if n.lower() == low), None)
            if entry is None:
                return None
            at = entry
        return at

    def _forget(self, path):
        """Takes a deleted or renamed entry out of what is known."""
        parent = self._find(posixpath.dirname(path))
        entry = self._find(path)
        if parent and entry:
            here = self.seen.get(parent[0], {})
            for n in [n for n, e in here.items() if e is entry]:
                del here[n]
            self.seen.pop(entry[0], None)

    # --- what o2n_card.Card asks for ---------------------------------------
    def list(self, path):
        e = self._find(path)
        return sorted(self._children(e[0])) if e and e[1] else []

    def entries(self, path):
        e = self._find(path)
        return {n: None if c[1] else c[2] for n, c in self._children(e[0]).items()} \
            if e and e[1] else {}

    def size(self, path):
        e = self._find(path)
        return e[2] if e and not e[1] else None

    def exists(self, path):
        return self._find(path) is not None

    def is_dir(self, path):
        e = self._find(path)
        return bool(e and e[1])

    def _read(self, path, write):
        e = self._find(path)
        if not e or e[1]:
            raise oc.CardError("%s is not on the card" % path)
        sink = _Sink(write, e[2])
        self.s.run("reading %s" % path, OP_GET, e[0], sink=sink)
        if sink.got != e[2]:
            raise oc.CardError("reading %s gave %d of %d bytes" % (path, sink.got, e[2]))

    def get(self, path, local):
        with open(local, "wb") as f:
            self._read(path, f.write)

    def _delete(self, path):
        self.s.run("deleting %s" % path, OP_DELETE, self._find(path)[0], 0)
        self._forget(path)
        return True

    def _remove(self, path):
        path = oc.owned(path)
        return self.size(path) is not None and self._delete(path)

    def _rmdir(self, path):
        path = oc.owned(path)
        return self.is_dir(path) and not self.list(path) and self._delete(path)

    def _create(self, path, fmt, size):
        """Announces a new file or folder; its handle."""
        folder, name = posixpath.split(path)
        parent = self._find(folder)
        if not parent or not parent[1]:
            raise oc.CardError("the folder %s is not on the card" % folder)
        info = struct.pack("<IHHI", self.storage, fmt, 0, min(size, UNKNOWN)) + bytes(26) + \
            struct.pack("<IHII", parent[0], int(fmt == FMT_FOLDER), 0, 0) + \
            put_string(name) + bytes(3)
        got = self.s.run("writing %s" % path, OP_SEND_INFO, self.storage, parent[0], data=info)[1]
        return parent[0], name, got[2] if len(got) > 2 else 0

    def _created(self, parent, name, handle):
        """Notes the new entry as the console has it."""
        if handle and parent in self.seen:
            try:
                entry, real = self._info(handle)
                if real == name:
                    self.seen[parent][name] = entry
                    return
            except Refused:
                pass
        self.seen.pop(parent, None)

    def mkdirs(self, path):
        at = ""
        for name in oc.owned(path).strip("/").split("/"):
            at += "/" + name
            e = self._find(at)
            if e is None:
                self._created(*self._create(at, FMT_FOLDER, 0))
                e = self._find(at)
            if not e or not e[1]:
                raise oc.CardError("the folder %s cannot be made on the card" % at)

    def _commands(self):
        """The commands the app says it knows."""
        try:
            d = self.s.run("its description", OP_DEVICE_INFO)[0]
            # A name of the maker's own set before the list, then a number.
            return get_array(d, 8 + 1 + 2 * d[8] + 2, "H")
        except (Refused, IndexError, struct.error):
            return ()

    def _set_name(self, path, name):
        self.s.run("renaming %s" % path, OP_SET_PROP, self._find(path)[0], PROP_NAME,
                   data=put_string(name))

    def can_rename(self):
        """Tried once, with a file of its own: an app may name the command
        among those it knows and refuse it all the same."""
        if self.renames is None:
            self.renames = False
            if OP_SET_PROP not in self._commands():
                return False
            a, b = oc.ROOT + "/o2n-usb-1.part", oc.ROOT + "/o2n-usb-2.part"
            self.mkdirs(oc.ROOT)
            for p in (a, b):
                self._remove(p)
            self._write_file(a, lambda n: b"o"[:n], 1)
            try:
                self._set_name(a, posixpath.basename(b))
                self.seen = {}
                self.renames = self.size(b) == 1 and not self.exists(a)
            except Refused:
                pass
            for p in (a, b):
                self._remove(p)
        return self.renames

    def part_of(self, path):
        return path + ".part" if self.can_rename() else path

    def _rename(self, src, dst):
        src, dst = oc.owned(src), oc.owned(dst)
        if not self.can_rename():
            raise oc.CardError("the USB app on the console cannot rename %s: copy over Wi-Fi or "
                               "to the SD card itself" % posixpath.basename(src))
        if posixpath.dirname(src) != posixpath.dirname(dst):
            raise oc.CardError("%s cannot be moved to another folder over USB" % src)
        self._set_name(src, posixpath.basename(dst))
        parent = self._find(posixpath.dirname(src))
        self.seen.pop(parent[0], None)

    def _write_file(self, path, source, size):
        made = self._create(path, FMT_FILE, size)
        try:
            self.s.run("writing %s" % path, OP_SEND, source=source, size=size)
        finally:
            if self.s.dead:
                self.seen = {}
            else:
                self._created(*made)

    def send(self, local, base, size, part, progress):
        part = oc.owned(part)
        if self.kept is not None and self.size(part) is not None:
            # In place of the old file, which goes first.
            if self.size(part) <= SMALL:
                fd, old = tempfile.mkstemp(prefix="o2n-old-", dir=self.tmpdir)
                os.close(fd)
                try:
                    self.get(part, old)
                except BaseException:
                    os.unlink(old)
                    raise
                self.kept = old
        self.remove(part)
        h = self.hashing
        with open(local, "rb") as f:
            f.seek(base)

            def source(n):
                data = f.read(n)
                if len(data) != n:
                    raise oc.CardError("%s changed while it was copied" % local)
                if h is not None:
                    h.update(data)
                progress(n)
                return data
            self._write_file(part, source, size)
        self.hashed = h is not None
        return 0

    def holds(self, local, base, size, path, full):
        if not full:
            return True
        h = hashlib.sha256()
        self._read(path, h.update)
        with open(local, "rb") as f:
            return h.hexdigest() == oc.file_sha256(f, base, size)

    def put(self, local, path, *args, **kw):
        path = oc.owned(path)
        # "" until send keeps the old file, None while .part is used.
        self.kept = "" if self.part_of(path) == path else None
        try:
            done = super().put(local, path, *args, **kw)
        except BaseException as e:
            if self.kept and isinstance(e, oc.CardError):
                raise oc.CardError("%s. The card's old %s is in %s" % (
                    e, posixpath.basename(path), self.kept))
            raise
        else:
            if self.kept:
                os.unlink(self.kept)
            return done
        finally:
            self.kept = None
