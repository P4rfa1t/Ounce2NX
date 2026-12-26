#!/usr/bin/env python3
"""Installs a title (an NSP) from this computer straight into the console,
over USB, MTP (DBI) or the local network: nothing is copied to the SD card
first. On the console Ounce2NX is open at System, Install a title
(include/o2n/nsp_link.h), Awoo Installer or Tinfoil at its Install over USB,
or DBI at Run MTP responder (SD Card install). LAN requires an Ounce2NX
console client that supports pairing.

usage: o2n_nspinstall.py usb <nsp>
       o2n_nspinstall.py mtp <nsp>
       o2n_nspinstall.py lan <nsp> --console <ip> [--port N] [--host <pc ip>]

USB (Tinfoil's USB protocol): the console in the installer's USB screen is
the USB device 057e:3000. This computer claims its interface 0 through
libusb-1.0 (loaded with ctypes: libusb-1.0.so.0, libusb-1.0.dll or
libusb-1.0.dylib), takes the bulk endpoints from the interface descriptor,
sends "TUL0", the list's length (u32 LE), 8 zero bytes and the file's name
followed by a newline (as four writes), and then answers the console's
requests. Each is a 32-byte header ("TUC0", type, cmdId u32 LE at 8,
dataSize u64 LE at 12); cmdId 1 (or 2) asks for a range: 32 bytes (size,
offset, name length, padding; u64 LE each), then the name. The answer is
a 32-byte header ("TUC0", type 1, cmdId 1, the size; written as 12, 8 and
12 bytes) and then exactly those bytes of the file, in writes of 8 MiB.
cmdId 0 ends it: the installer sends it only when every install worked; a
failed install sends nothing, and this waits until it is cancelled or the
console closes the connection. Reads wait 1 s and writes 5 s at a time,
again and again (a cancel is checked in between).

LAN: a small HTTP server on this computer, on the address that reaches
the console and a free port in 6000-6998 (or the one given). It connects
to the console's port 2000 (again for a while, so the installer's screen
can be opened after this starts) and sends a 4-byte big-endian length, a
pairing line and the URL-encoded title URLs. The console must support
O2NPAIR1 and send the pairing token in X-O2N-Pair on every HTTP request.
The console then
fetches the file: a GET of bytes 256-259 (its XCI probe), a HEAD (200,
Accept-Ranges and Content-Length) and GETs with a Range (206 with
Content-Range and exactly those bytes; a range outside the file gets 416,
any other name 404). The installer always ends with a "DROP" request,
whether the install worked or not: the console shows which.

Ounce2NX on the console also says how the install ended, both ways (a
Result that ended "exit", or an InstallError with its words). Over USB its product name
is "Ounce2NX": the list's 8 zero bytes are then "O2NLINK1", and it sends a
request with cmdId 0x4E324F and a text of dataSize bytes. Over the network
it finds this server's name in its answers and sends the text with POST
/result. The text: "ok" or "failed", a line, and what to do.

It also says which bytes it checks because it has them already (a title that
is installed again): cmdId 0x4E324E and four 64-bit numbers (the title's place
in the list, the first byte, how many, 0), or POST /have with the first three
as text.

The progress counts each byte of the file once, however often the
console reads it, and those it has. With another installer neither end proves
an install: it shows on the console whether it worked.
"""
import argparse
import ctypes
import ctypes.util
import json
import ipaddress
import os
import random
import re
import secrets
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from socketserver import TCPServer

USB_VID, USB_PID = 0x057E, 0x3000
USB_CHUNK = 0x800000          # 8 MiB: one bulk write each
USB_READ_TIMEOUT_MS = 1000
USB_WRITE_TIMEOUT_MS = 5000
USB_NAME_MAX = 4096           # a longer name in a request is not one of ours
CMD_EXIT, CMD_FILE_RANGE, CMD_FILE_RANGE_ALT = 0, 1, 2
OURS = "Ounce2NX"             # the product name of Ounce2NX's own install page
OURS_MARK = b"O2NLINK1"
CMD_RESULT, RESULT_MAX = 0x4E324F, 4096
CMD_HAVE = 0x4E324E

LAN_LIST_PORT = 2000          # the installer listens here for the list
LAN_PORTS = range(6000, 6999)  # this computer's port, unless one is given
LAN_PIECE = 1 << 20           # a range's body is sent in pieces of this size
LAN_LIST_MAX = 262144         # Awoo Installer refuses a longer list
CONNECT_WAIT = 180            # seconds to keep trying the console's port 2000
NO_ASK_HINT = 20              # seconds after the list with no request: a firewall hint
CONNECT_RETRY = 1.0

# Linux lets only root open the console's device without this rule. The desktop
# app writes the same one (src/gui/usb_access.cpp).
USB_DRIVER_RULE = ('SUBSYSTEM=="usb", ATTRS{idVendor}=="057e", ATTRS{idProduct}=="3000", '
                   'MODE="0666"')
USB_BY_HAND = ("echo '%s' | sudo tee /etc/udev/rules.d/70-ounce2nx.rules && "
               "sudo udevadm control --reload-rules" % USB_DRIVER_RULE)


# What the progress says.
SENDING, CHECKING = "Sending", "Checking files on the console"
INSTALLING = "Installing on the console"

MTP_FIX = "On the console, open DBI and choose Run MTP responder, then connect the cable."
USB_OR_MTP_FIX = ("On the console, open Ounce2NX, System, Install a title "
                  "(or DBI, Run MTP responder), and connect the cable.")
MTP_PAUSE = 2.0
OP_SEND_OBJECT_PROP_LIST = 0x9808


class InstallError(Exception):
    """Why an install stopped: code (a short id), text and what to do."""

    def __init__(self, code, text, fix=""):
        super().__init__(text)
        self.code, self.text, self.fix = code, text, fix


class Result:
    """How a session ended. ended: "exit" (the console said every install
    worked: USB, and Ounce2NX over LAN), "drop" (LAN: the installer said it is done, worked or
    not) or "cancel". sent: the bytes of the file the console read, each
    counted once; complete: all of them."""

    def __init__(self, way, ended, sent, size):
        self.way, self.ended, self.sent, self.size = way, ended, sent, size
        self.complete = sent >= size

    def as_dict(self):
        return {"way": self.way, "ended": self.ended, "sent": self.sent, "size": self.size,
                "complete": self.complete}


class Coverage:
    """The bytes of the file sent so far, each counted once."""

    def __init__(self):
        self.spans = []  # [start, end) each, sorted, none touching
        self.done = 0

    def add(self, start, end):
        if end <= start:
            return
        keep = []
        for s, e in self.spans:
            if e < start or s > end:
                keep.append((s, e))
            else:
                start, end = min(s, start), max(e, end)
        keep.append((start, end))
        self._set(keep)

    def cut(self, start, end):
        self._set([p for s, e in self.spans for p in ((s, min(e, start)), (max(s, end), e))
                   if p[0] < p[1]])

    def _set(self, spans):
        self.spans = sorted(spans)
        self.done = sum(e - s for s, e in spans)


class Reporter:
    """Progress and log lines, from any thread, one at a time."""

    def __init__(self, size, progress=None, log=None):
        self.size, self.cover, self.had = size, Coverage(), Coverage()
        self._progress, self._log = progress, log
        self.lock = threading.Lock()
        self.text = ""

    def _say(self, text):
        self.text = text
        if self._progress:
            self._progress(self.cover.done + self.had.done, self.size, text)

    def status(self, text):
        with self.lock:
            self._say(text)

    def asked(self, start, n):
        """The console reads these bytes: it does not have them (any more)."""
        with self.lock:
            self.had.cut(start, start + n)

    def served(self, start, n):
        with self.lock:
            self.cover.add(start, start + n)
            self._say(SENDING)

    def has(self, titles, place, start, n):
        """The console has these bytes of the title at `place` of the list.
        False when there are none like that."""
        if not 0 <= place < len(titles):
            return False
        _, length, before = list(titles.values())[place]
        if start < 0 or n < 0 or start + n > length:
            return False
        with self.lock:
            self.had.add(before + start, before + start + n)
            for s, e in self.cover.spans:  # sent before: counted there
                self.had.cut(s, e)
            self._say(CHECKING)
        return True

    def log(self, text):
        with self.lock:
            if self._log:
                self._log(text)

    @property
    def sent(self):
        with self.lock:
            return self.cover.done


class _Cancelled(Exception):
    pass


def _titles(path):
    """({name: (path, size, the bytes before it)}, all their bytes) of an NSP,
    or of a list of them that go in this order."""
    out, total = {}, 0
    for p in [path] if isinstance(path, str) else path:
        try:
            size = os.path.getsize(p)
        except OSError as e:
            raise InstallError("no_file", "Cannot read %s (%s)." % (p, e.strerror))
        out[os.path.basename(p)] = (p, size, total)
        total += size
    return out, total


# --- USB --------------------------------------------------------------------

class UsbTransport:
    """The console's bulk endpoints. read(size, timeout_ms) gives at most
    size bytes, b"" on a timeout with nothing; write(data, timeout_ms) gives
    how many bytes went (0 on a timeout with none). Both raise InstallError
    when the connection is gone. close() releases the console."""

    def read(self, size, timeout_ms):
        raise NotImplementedError

    def write(self, data, timeout_ms):
        raise NotImplementedError

    def close(self):
        pass

    product = ""  # the USB device's product name, "" when not known


def console_result(text, how, sent, size):
    """What Ounce2NX on the console said of a title: a Result, or its
    InstallError."""
    state, what, todo = (text.decode("utf-8", "replace").split("\n") + ["", ""])[:3]
    if state == "ok":
        return Result(how, "exit", sent, size)
    raise InstallError("console", (what or "The install failed").rstrip(".") + ".", todo)


def _read_exact(t, n, cancel):
    buf = bytearray()
    while len(buf) < n:
        if cancel.is_set():
            raise _Cancelled()
        buf += t.read(n - len(buf), USB_READ_TIMEOUT_MS)
    return bytes(buf)


def _write_all(t, data, cancel):
    view = memoryview(data)
    off = 0
    while off < len(view):
        if cancel.is_set():
            raise _Cancelled()
        off += t.write(view[off:], USB_WRITE_TIMEOUT_MS)


def usb_list(names, ours=False):
    """The handshake's four writes: magic, the list's length, padding (for
    Ounce2NX its mark), list."""
    listing = "".join(n + "\n" for n in names).encode("utf-8")
    return [b"TUL0", struct.pack("<I", len(listing)), OURS_MARK if ours else bytes(8), listing]


def usb_reply(size):
    """The answer to a range request, as NS-USBloader writes it: "TUC0",
    type 1 and cmdId 1 (12 bytes), the size (8), 12 zero bytes."""
    return [b"TUC0" + bytes([1, 0, 0, 0]) + struct.pack("<I", CMD_FILE_RANGE),
            struct.pack("<Q", size), bytes(12)]


def install_usb(path, progress=None, log=None, cancel=None, transport=None,
                mtp_fallback=False, helper=None, repo=None):
    """Serves the NSP at `path` (or a list of them, in their order) to the
    installer over USB until it says it is done (cmdId 0) or `cancel` (a
    threading.Event) is set. When `mtp_fallback` is true and no 057e:3000
    USB installer is found, falls back to DBI's MTP SD Card install storage.
    progress(done, total, text); log(text). transport: a UsbTransport
    (default: the console through libusb). Returns a Result; raises
    InstallError."""
    titles, size = _titles(path)
    results = 0
    cancel = cancel or threading.Event()
    rep = Reporter(size, progress, log)
    rep.status("Looking for the console")
    try:
        t = transport if transport is not None else open_usb()
    except InstallError as e:
        if transport is None and mtp_fallback and e.code in ("no_device", "usb_missing"):
            try:
                return install_mtp(path, progress=progress, log=log, cancel=cancel,
                                   helper=helper, repo=repo,
                                   fallback_note="No USB installer (057e:3000) found; "
                                                 "falling back to DBI MTP install.")
            except InstallError as me:
                if me.code in ("no_device", "no_mtp_install"):
                    if e.code == "no_device":
                        raise InstallError(e.code, e.text, USB_OR_MTP_FIX)
                    raise e
                raise
        raise
    skipped, f = False, None
    try:
        rep.status("Waiting for the console")
        for piece in usb_list(list(titles), t.product == OURS):
            _write_all(t, piece, cancel)
        rep.log("Sent the title's name over USB: the console asks for its data now.")
        rep.status(SENDING)
        while True:
            head = _read_exact(t, 32, cancel)
            if head[:4] != b"TUC0":
                if not skipped:
                    rep.log("Skipped a message from the console that is not a request.")
                    skipped = True
                continue
            cmd = struct.unpack_from("<I", head, 8)[0]
            if cmd == CMD_EXIT:
                return Result("usb", "exit", rep.sent, size)
            if cmd == CMD_RESULT:
                n = struct.unpack_from("<Q", head, 12)[0]
                if n > RESULT_MAX:
                    raise InstallError("bad_request", "The console sent a bad result.")
                res = console_result(_read_exact(t, n, cancel), "usb", rep.sent, size)
                results += 1
                if results < len(titles):
                    continue
                return res
            if cmd == CMD_HAVE:
                rep.has(titles, *struct.unpack_from("<QQQ", _read_exact(t, 32, cancel)))
                continue
            if cmd not in (CMD_FILE_RANGE, CMD_FILE_RANGE_ALT):
                continue
            want, offset, nlen = struct.unpack_from("<QQQ", _read_exact(t, 32, cancel))
            if nlen > USB_NAME_MAX:
                raise InstallError("bad_request", "The console sent a bad request (a name of "
                                   "%d bytes)." % nlen, "Start the install again.")
            asked = _read_exact(t, nlen, cancel).decode("utf-8", "replace")
            if asked not in titles:
                raise InstallError("unknown_name", "The console asked for %r, not for %s." %
                                   (asked, " or ".join("%r" % n for n in titles)),
                                   "Start the install again on the console.")
            file, length, before = titles[asked]
            if offset + want > length:
                raise InstallError("bad_range", "The console asked for bytes %d to %d, the "
                                   "file has %d." % (offset, offset + want, length),
                                   "Start the install again on the console.")
            rep.asked(before + offset, want)
            for piece in usb_reply(want):
                _write_all(t, piece, cancel)
            if f is None or f.name != file:
                if f:
                    f.close()
                f = open(file, "rb")
            f.seek(offset)
            at, left = offset, want
            while left:
                chunk = f.read(min(USB_CHUNK, left))
                if not chunk:
                    raise InstallError("io", "%s ended before byte %d." % (file, at + left))
                _write_all(t, chunk, cancel)
                rep.served(before + at, len(chunk))
                at += len(chunk)
                left -= len(chunk)
    except _Cancelled:
        return Result("usb", "cancel", rep.sent, size)
    finally:
        if f:
            f.close()
        t.close()


# libusb-1.0 through ctypes: only the calls used here, each with its types.
LIBUSB_ERROR_IO, LIBUSB_ERROR_ACCESS, LIBUSB_ERROR_NO_DEVICE = -1, -3, -4
LIBUSB_ERROR_BUSY, LIBUSB_ERROR_TIMEOUT, LIBUSB_ERROR_OVERFLOW = -6, -7, -8
LIBUSB_ERROR_PIPE, LIBUSB_ERROR_NOT_SUPPORTED, LIBUSB_ERROR_NOT_FOUND = -9, -12, -5


class _DeviceDescriptor(ctypes.Structure):
    _fields_ = [("bLength", ctypes.c_uint8), ("bDescriptorType", ctypes.c_uint8),
                ("bcdUSB", ctypes.c_uint16), ("bDeviceClass", ctypes.c_uint8),
                ("bDeviceSubClass", ctypes.c_uint8), ("bDeviceProtocol", ctypes.c_uint8),
                ("bMaxPacketSize0", ctypes.c_uint8), ("idVendor", ctypes.c_uint16),
                ("idProduct", ctypes.c_uint16), ("bcdDevice", ctypes.c_uint16),
                ("iManufacturer", ctypes.c_uint8), ("iProduct", ctypes.c_uint8),
                ("iSerialNumber", ctypes.c_uint8), ("bNumConfigurations", ctypes.c_uint8)]


class _EndpointDescriptor(ctypes.Structure):
    _fields_ = [("bLength", ctypes.c_uint8), ("bDescriptorType", ctypes.c_uint8),
                ("bEndpointAddress", ctypes.c_uint8), ("bmAttributes", ctypes.c_uint8),
                ("wMaxPacketSize", ctypes.c_uint16), ("bInterval", ctypes.c_uint8),
                ("bRefresh", ctypes.c_uint8), ("bSynchAddress", ctypes.c_uint8),
                ("extra", ctypes.c_void_p), ("extra_length", ctypes.c_int)]


class _InterfaceDescriptor(ctypes.Structure):
    _fields_ = [("bLength", ctypes.c_uint8), ("bDescriptorType", ctypes.c_uint8),
                ("bInterfaceNumber", ctypes.c_uint8), ("bAlternateSetting", ctypes.c_uint8),
                ("bNumEndpoints", ctypes.c_uint8), ("bInterfaceClass", ctypes.c_uint8),
                ("bInterfaceSubClass", ctypes.c_uint8), ("bInterfaceProtocol", ctypes.c_uint8),
                ("iInterface", ctypes.c_uint8),
                ("endpoint", ctypes.POINTER(_EndpointDescriptor)),
                ("extra", ctypes.c_void_p), ("extra_length", ctypes.c_int)]


class _Interface(ctypes.Structure):
    _fields_ = [("altsetting", ctypes.POINTER(_InterfaceDescriptor)),
                ("num_altsetting", ctypes.c_int)]


class _ConfigDescriptor(ctypes.Structure):
    _fields_ = [("bLength", ctypes.c_uint8), ("bDescriptorType", ctypes.c_uint8),
                ("wTotalLength", ctypes.c_uint16), ("bNumInterfaces", ctypes.c_uint8),
                ("bConfigurationValue", ctypes.c_uint8), ("iConfiguration", ctypes.c_uint8),
                ("bmAttributes", ctypes.c_uint8), ("MaxPower", ctypes.c_uint8),
                ("interface", ctypes.POINTER(_Interface)),
                ("extra", ctypes.c_void_p), ("extra_length", ctypes.c_int)]


_P = ctypes.c_void_p
_PP = ctypes.POINTER(ctypes.c_void_p)
LIBUSB_CALLS = {
    "libusb_init": (ctypes.c_int, [_PP]),
    "libusb_exit": (None, [_P]),
    "libusb_get_device_list": (ctypes.c_ssize_t, [_P, ctypes.POINTER(_PP)]),
    "libusb_free_device_list": (None, [_PP, ctypes.c_int]),
    "libusb_get_device_descriptor": (ctypes.c_int, [_P, ctypes.POINTER(_DeviceDescriptor)]),
    "libusb_open": (ctypes.c_int, [_P, _PP]),
    "libusb_close": (None, [_P]),
    "libusb_get_device": (_P, [_P]),
    "libusb_get_configuration": (ctypes.c_int, [_P, ctypes.POINTER(ctypes.c_int)]),
    "libusb_set_configuration": (ctypes.c_int, [_P, ctypes.c_int]),
    "libusb_claim_interface": (ctypes.c_int, [_P, ctypes.c_int]),
    "libusb_release_interface": (ctypes.c_int, [_P, ctypes.c_int]),
    "libusb_get_active_config_descriptor": (ctypes.c_int,
                                            [_P, ctypes.POINTER(ctypes.POINTER(_ConfigDescriptor))]),
    "libusb_free_config_descriptor": (None, [ctypes.POINTER(_ConfigDescriptor)]),
    "libusb_bulk_transfer": (ctypes.c_int, [_P, ctypes.c_ubyte, ctypes.POINTER(ctypes.c_ubyte),
                                            ctypes.c_int, ctypes.POINTER(ctypes.c_int),
                                            ctypes.c_uint]),
    "libusb_error_name": (ctypes.c_char_p, [ctypes.c_int]),
}
# Not in every libusb (1.0.16 and newer); only a help on Linux.
LIBUSB_OPTIONAL = {
    "libusb_set_auto_detach_kernel_driver": (ctypes.c_int, [_P, ctypes.c_int]),
    "libusb_get_string_descriptor_ascii": (ctypes.c_int, [_P, ctypes.c_uint8, ctypes.c_char_p,
                                                          ctypes.c_int]),
}


# The checkout's own tools (scripts/build-toolkit.py): a copy of libusb
# there comes first, so a package of Ounce2NX can carry it (Windows has
# none of its own).
TOOL_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                        "external", "bin")


def libusb_names(tool_dir=TOOL_DIR):
    """The names libusb-1.0 has on this system, to try in this order: the
    copy in tool_dir when there is one, then the system's."""
    if sys.platform in ("win32", "cygwin"):
        names = ["libusb-1.0.dll"]
    elif sys.platform == "darwin":
        names = ["libusb-1.0.dylib", "libusb-1.0.0.dylib", "/opt/homebrew/lib/libusb-1.0.0.dylib",
                 "/usr/local/lib/libusb-1.0.0.dylib"]
    else:
        names = ["libusb-1.0.so.0", "libusb-1.0.so"]
    own = [os.path.join(tool_dir, n) for n in names if os.sep not in n and "/" not in n]
    own = [p for p in own if os.path.isfile(p)]
    found = ctypes.util.find_library("usb-1.0")
    return own + names + ([found] if found and found not in names else [])


def bind_libusb(lib):
    """Sets the argument and result types of each call used (a missing one
    raises AttributeError); the optional ones become None when missing."""
    for name, (res, args) in LIBUSB_CALLS.items():
        fn = getattr(lib, name)
        fn.restype, fn.argtypes = res, args
    for name, (res, args) in LIBUSB_OPTIONAL.items():
        try:
            fn = getattr(lib, name)
        except AttributeError:
            setattr(lib, "o2n_" + name, None)
            continue
        fn.restype, fn.argtypes = res, args
        setattr(lib, "o2n_" + name, fn)
    return lib


def no_libusb_fix():
    if sys.platform.startswith("linux"):
        return "Install libusb-1.0 with your package manager."
    if sys.platform in ("win32", "cygwin"):
        return "Put the 64-bit libusb-1.0.dll (libusb.info) next to Python or on the PATH."
    if sys.platform == "darwin":
        return "Run scripts/build-libusb.sh, or install libusb with Homebrew."
    return "Install libusb-1.0."


def load_libusb():
    loader = ctypes.WinDLL if os.name == "nt" else ctypes.CDLL
    for name in libusb_names():
        try:
            lib = loader(name)
        except OSError:
            continue
        try:
            return bind_libusb(lib)
        except AttributeError as e:
            raise InstallError("no_libusb", "%s lacks %s: it is not libusb-1.0." % (name, e),
                               no_libusb_fix())
    raise InstallError("no_libusb", "Install over USB needs libusb-1.0.",
                       no_libusb_fix())


def access_fix():
    if sys.platform.startswith("linux"):
        return ("Press Allow access in the desktop app (Setup), or run this in a terminal and "
                "connect the cable again: %s" % USB_BY_HAND)
    if sys.platform in ("win32", "cygwin"):
        return DRIVER_FIX
    return "Close any other program that uses the console's USB connection, then try again."


# Windows binds no driver libusb can use to the console's device. The desktop
# app assigns Windows' own WinUSB to it once (src/gui/usb_driver.cpp).
DRIVER_FIX = ("Press Assign driver in the desktop app, on the game's Install step. Windows asks "
              "for permission.")


def usb_error_text(lib, rc):
    try:
        return (lib.libusb_error_name(rc) or b"").decode("ascii", "replace") or str(rc)
    except Exception:
        return str(rc)


class LibusbTransport(UsbTransport):
    """The console's interface 0 through libusb-1.0. packet: the most bytes
    one USB packet to the console holds. timed_out: whether the last read
    ended for that (and not with a short or empty packet)."""

    def __init__(self, lib, ctx, handle, ep_in, ep_out, packet=512):
        self.lib, self.ctx, self.handle = lib, ctx, handle
        self.ep_in, self.ep_out, self.packet = ep_in, ep_out, packet
        self.timed_out = False

    def _fail(self, rc, what):
        if rc in (LIBUSB_ERROR_NO_DEVICE, LIBUSB_ERROR_IO, LIBUSB_ERROR_PIPE):
            raise InstallError("usb_gone", "The console closed the USB connection (%s while "
                               "%s)." % (usb_error_text(self.lib, rc), what),
                               "The console shows why. Then start the install again.")
        raise InstallError("usb_error", "USB %s failed: %s." % (what, usb_error_text(self.lib, rc)),
                           "Connect the cable again, then start the install again.")

    def read(self, size, timeout_ms):
        buf = (ctypes.c_ubyte * size)()
        got = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(self.handle, self.ep_in, buf, size, ctypes.byref(got),
                                           timeout_ms)
        if rc not in (0, LIBUSB_ERROR_TIMEOUT):
            self._fail(rc, "reading")
        self.timed_out = rc == LIBUSB_ERROR_TIMEOUT
        return ctypes.string_at(buf, got.value)

    def write(self, data, timeout_ms):
        n = len(data)
        buf = (ctypes.c_ubyte * n).from_buffer_copy(data)
        got = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(self.handle, self.ep_out, buf, n, ctypes.byref(got),
                                           timeout_ms)
        if rc not in (0, LIBUSB_ERROR_TIMEOUT):
            self._fail(rc, "writing")
        return got.value

    def close(self):
        if self.handle:
            self.lib.libusb_release_interface(self.handle, 0)
            self.lib.libusb_close(self.handle)
            self.handle = None
        if self.ctx:
            self.lib.libusb_exit(self.ctx)
            self.ctx = None


def _endpoints(lib, dev):
    """The bulk IN and OUT endpoints of interface 0 (None: there is none) and
    the OUT one's packet size."""
    cfg = ctypes.POINTER(_ConfigDescriptor)()
    if lib.libusb_get_active_config_descriptor(dev, ctypes.byref(cfg)) != 0 or not cfg:
        return None, None, 0
    ep_in = ep_out = None
    packet = 0
    try:
        c = cfg.contents
        for i in range(c.bNumInterfaces):
            itf = c.interface[i]
            for a in range(itf.num_altsetting):
                alt = itf.altsetting[a]
                if alt.bInterfaceNumber != 0 or alt.bAlternateSetting != 0:
                    continue
                for e in range(alt.bNumEndpoints):
                    ep = alt.endpoint[e]
                    if ep.bmAttributes & 3 != 2:  # bulk only
                        continue
                    if ep.bEndpointAddress & 0x80:
                        ep_in = ep_in if ep_in is not None else ep.bEndpointAddress
                    elif ep_out is None:
                        ep_out, packet = ep.bEndpointAddress, ep.wMaxPacketSize & 0x7ff
    finally:
        lib.libusb_free_config_descriptor(cfg)
    return ep_in, ep_out, packet


# What open_usb says of the installer's USB screen; scripts/o2n_mtp.py has
# its own for a file transfer app.
INSTALLER = {
    "fix": "On the console, open Ounce2NX, System, Install a title, and connect the cable.",
    "not_ready": "The console is not ready for a title.",
    "busy": "Close it (NS-USBloader, for example), then try again.",
}


def open_usb(lib=None, pid=USB_PID, says=INSTALLER):
    """The console's USB device with the product ID pid (the installer's USB
    screen), claimed; a LibusbTransport."""
    lib = lib or load_libusb()
    ctx = ctypes.c_void_p()
    rc = lib.libusb_init(ctypes.byref(ctx))
    if rc != 0:
        raise InstallError("usb_error", "libusb did not start: %s." % usb_error_text(lib, rc))
    handle = ctypes.c_void_p()
    try:
        devs = _PP()
        n = lib.libusb_get_device_list(ctx, ctypes.byref(devs))
        if n < 0:
            raise InstallError("usb_error", "The USB devices cannot be listed: %s." %
                               usb_error_text(lib, n))
        try:
            found = []
            for i in range(n):
                desc = _DeviceDescriptor()
                if lib.libusb_get_device_descriptor(devs[i], ctypes.byref(desc)) == 0 and \
                        desc.idVendor == USB_VID and desc.idProduct == pid:
                    found.append(devs[i])
            if not found:
                raise InstallError("no_device", "No console found over USB.", says["fix"])
            rc = lib.libusb_open(found[0], ctypes.byref(handle))
        finally:
            lib.libusb_free_device_list(devs, 1)
        if rc == LIBUSB_ERROR_ACCESS:
            raise InstallError("usb_access", "No access to the console's USB device.",
                               access_fix())
        if rc in (LIBUSB_ERROR_NOT_SUPPORTED, LIBUSB_ERROR_NOT_FOUND) and \
                sys.platform in ("win32", "cygwin"):
            raise InstallError("usb_driver", "Windows has no driver assigned to the console's USB device.",
                               DRIVER_FIX)
        if rc != 0:
            raise InstallError("usb_error", "The console's USB device does not open: %s." %
                               usb_error_text(lib, rc), access_fix())
        cur = ctypes.c_int(0)
        if lib.libusb_get_configuration(handle, ctypes.byref(cur)) != 0 or cur.value != 1:
            rc = lib.libusb_set_configuration(handle, 1)
            if rc not in (0, LIBUSB_ERROR_NOT_SUPPORTED):
                raise InstallError("usb_error", "The console's USB configuration cannot be set: "
                                   "%s." % usb_error_text(lib, rc))
        # (macOS lets only root do this.)
        if lib.o2n_libusb_set_auto_detach_kernel_driver and sys.platform.startswith("linux"):
            lib.o2n_libusb_set_auto_detach_kernel_driver(handle, 1)
        rc = lib.libusb_claim_interface(handle, 0)
        if rc == LIBUSB_ERROR_BUSY:
            raise InstallError("usb_busy", "Another program uses the console's USB connection.",
                               says["busy"])
        if rc == LIBUSB_ERROR_ACCESS:
            raise InstallError("usb_access", "No access to the console's USB device.",
                               access_fix())
        if rc in (LIBUSB_ERROR_NOT_SUPPORTED, LIBUSB_ERROR_NOT_FOUND) and \
                sys.platform in ("win32", "cygwin"):
            raise InstallError("usb_driver", "Windows has no driver assigned to the console's USB device.",
                               DRIVER_FIX)
        if rc != 0:
            raise InstallError("usb_error", "The console's USB interface cannot be claimed: %s." %
                               usb_error_text(lib, rc))
        ep_in, ep_out, packet = _endpoints(lib, lib.libusb_get_device(handle))
        if ep_in is None or ep_out is None:
            lib.libusb_release_interface(handle, 0)
            raise InstallError("usb_error", says["not_ready"], says["fix"])
        t = LibusbTransport(lib, ctx, handle, ep_in, ep_out, packet or 512)
        name = ctypes.create_string_buffer(128)
        desc = _DeviceDescriptor()
        if lib.o2n_libusb_get_string_descriptor_ascii and lib.libusb_get_device_descriptor(
                lib.libusb_get_device(handle), ctypes.byref(desc)) == 0 and \
                lib.o2n_libusb_get_string_descriptor_ascii(handle, desc.iProduct, name, 127) > 0:
            t.product = name.value.decode("ascii", "replace")
        handle = ctx = None  # the transport's now
        return t
    finally:
        if handle:
            lib.libusb_close(handle)
        if ctx:
            lib.libusb_exit(ctx)


# --- LAN --------------------------------------------------------------------

def awoo_quote(name):
    """The name as NS-USBloader puts it into a URL: Java's URLEncoder
    (letters, digits and . - * _ stay), with spaces as %20."""
    return urllib.parse.quote(name, safe="*").replace("~", "%7E")


def pc_address(console, port=LAN_LIST_PORT):
    """This computer's address on the way to the console (a UDP socket
    "connected" to it sends nothing)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((console, port))
        return s.getsockname()[0]
    except OSError as e:
        raise InstallError("lan_no_route", "The console's address %s cannot be reached (%s)." %
                           (console, e.strerror or e), "Check the address and the network.")
    finally:
        s.close()


_RANGE_RE = re.compile(r"\s*bytes\s*=\s*(\d*)\s*-\s*(\d*)\s*$")


def parse_range(header, size):
    """(start, end) inclusive of a Range header for a file of `size`; None
    for none; False for one that cannot be served (416)."""
    if header is None:
        return None
    m = _RANGE_RE.match(header)
    if not m or (not m.group(1) and not m.group(2)):
        return False
    if m.group(1):
        start = int(m.group(1))
        end = int(m.group(2)) if m.group(2) else size - 1
    else:
        n = int(m.group(2))  # the last n bytes
        if n == 0:
            return False
        start, end = max(0, size - n), size - 1
    end = min(end, size - 1)
    if start >= size or start > end:
        return False
    return start, end


class _Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = OURS
    sys_version = ""

    def log_message(self, *args):
        pass  # no lines with the console's address

    def _authorized(self):
        state = self.server.o2n
        values = self.headers.get_all("X-O2N-Pair", [])
        return (self.client_address[0] == state.console and len(values) == 1 and
                secrets.compare_digest(values[0].encode("utf-8"), state.token.encode("ascii")))

    def _reject_unpaired(self):
        if self._authorized():
            return False
        self._empty(403)
        self.close_connection = True
        return True

    def handle_expect_100(self):
        if self._reject_unpaired():
            return False
        return super().handle_expect_100()

    def parse_request(self):
        if not super().parse_request():
            return False
        if self._reject_unpaired():
            return False
        self.server.o2n.asked.set()
        return True

    def _asked(self):
        """The title of the URL (_titles), or None."""
        path = urllib.parse.urlsplit(self.path).path
        return self.server.o2n.titles.get(urllib.parse.unquote(path.lstrip("/")))

    def _empty(self, code, headers=()):
        self.send_response(code)
        for k, v in headers:
            self.send_header(k, v)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_HEAD(self):
        title = self._asked()
        if not title:
            self._empty(404)
            return
        self.send_response(200)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(title[1]))
        self.end_headers()

    def do_GET(self):
        st, title = self.server.o2n, self._asked()
        if not title:
            self._empty(404)
            return
        path, size, before = title
        rng = parse_range(self.headers.get("Range"), size)
        if rng is False:
            self._empty(416, [("Content-Range", "bytes */%d" % size)])
            return
        start, end = rng if rng else (0, size - 1)
        self.send_response(206 if rng else 200)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Type", "application/octet-stream")
        if rng:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
        self.send_header("Content-Length", str(end - start + 1))
        self.end_headers()
        st.rep.asked(before + start, end - start + 1)
        with open(path, "rb") as f:
            f.seek(start)
            at = start
            while at <= end:
                if st.cancel.is_set() or st.ended.is_set():
                    self.close_connection = True
                    return
                data = f.read(min(LAN_PIECE, end - at + 1))
                if not data:
                    self.close_connection = True
                    return
                try:
                    self.wfile.write(data)
                except OSError:
                    self.close_connection = True  # the console went away
                    return
                st.rep.served(before + at, len(data))
                at += len(data)

    def do_POST(self):
        try:
            n = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            n = -1
        if self.path not in ("/result", "/have") or not 0 <= n <= RESULT_MAX:
            self._empty(404)
            return
        st = self.server.o2n
        if self.path == "/have":
            words = self.rfile.read(n).split()
            good = len(words) == 3 and all(w.isdigit() for w in words) and \
                st.rep.has(st.titles, *map(int, words))
            self._empty(200 if good else 400)
            self.close_connection = True
            return
        st.result = self.rfile.read(n)
        st.results += 1
        self._empty(200)
        self.close_connection = True
        if st.results >= len(st.titles) or not st.result.startswith(b"ok\n"):
            st.dropped.set()

    def do_DROP(self):
        self._empty(200)
        self.close_connection = True
        self.server.o2n.dropped.set()


class _Server(ThreadingHTTPServer):
    daemon_threads = True
    # A port another program holds is not taken (on Windows SO_REUSEADDR
    # would let two programs bind it).
    allow_reuse_address = False

    def server_bind(self):
        """HTTPServer's also asks the network for this computer's name, which
        nothing here needs and which can take half a minute."""
        TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]

    def handle_error(self, request, client_address):
        pass  # a connection reset by the console: nothing to print


class _LanState:
    def __init__(self, titles, rep, cancel, console, token):
        self.titles, self.rep, self.cancel = titles, rep, cancel
        self.console, self.token = console, token
        self.dropped = threading.Event()
        self.result = None  # Ounce2NX's words on how the last title ended
        self.results = 0
        self.asked = threading.Event()  # any request came from the console
        self.ended = threading.Event()  # the session is over: bodies still going stop


def lan_server(host, port, state):
    """The HTTP server on host:port, or on a free port of LAN_PORTS."""
    ports = [port] if port else random.sample(list(LAN_PORTS), len(LAN_PORTS))
    last = None
    for p in ports:
        try:
            srv = _Server((host, p), _Handler)
        except OSError as e:
            last = e
            continue
        srv.o2n = state
        return srv
    if port:
        raise InstallError("lan_port", "Port %d is taken or not allowed (%s)." %
                           (port, last.strerror or last), "Choose another port.")
    raise InstallError("lan_port", "No free port in 6000-6998 (%s)." %
                       (last.strerror or last if last else "none"))


def lan_list(urls, token):
    """Length-prefixed pairing line followed by the URLs."""
    payload = ("O2NPAIR1 " + token + "\n" + "".join(u + "\n" for u in urls)).encode("utf-8")
    if len(payload) > LAN_LIST_MAX:
        raise InstallError("bad_request", "The list is too long for the installer.")
    return struct.pack(">I", len(payload)) + payload


def send_list(console, port, data, cancel, wait=CONNECT_WAIT, retry=CONNECT_RETRY):
    """Sends the list once the console answers on `port`; False when
    cancelled first."""
    deadline = time.monotonic() + wait
    while True:
        if cancel.is_set():
            return False
        try:
            s = socket.create_connection((console, port), timeout=3)
        except OSError as e:
            if time.monotonic() >= deadline:
                raise InstallError("lan_no_installer", "The console did not answer (port %d: "
                                   "%s)." % (port, e.strerror or e),
                                   "On the console, open Ounce2NX, System, Install a title, and "
                                   "check the console's address.")
            cancel.wait(retry)
            continue
        try:
            s.sendall(data)
        except OSError as e:
            raise InstallError("lan_error", "The list did not reach the console (%s)." %
                               (e.strerror or e), "Try again.")
        finally:
            s.close()
        return True


def firewall_hint(port):
    """What to do when the console got the title's name but never asked
    for it on this computer's `port`: a firewall keeps it out."""
    if sys.platform in ("win32", "cygwin"):
        how = ("Windows asks once whether Python may take connections: allow it on private "
               "networks, or allow it in Windows Security (Firewall, Allow an app)")
    elif sys.platform == "darwin":
        how = ("allow Python in System Settings (Network, Firewall)")
    else:
        how = "open TCP port %d in the firewall (ufw or firewalld), if one runs" % port
    return ("No request from the console yet. If it says it cannot connect: %s, then try "
            "again." % how)


def install_lan(path, console, port=None, host=None, progress=None, log=None, cancel=None,
                list_port=None, wait=CONNECT_WAIT, retry=CONNECT_RETRY, hint_after=NO_ASK_HINT):
    """Serves the NSP at `path` (or a list of them, in their order) to the
    installer over the network until it sends DROP or `cancel` is set.
    console: its address; port: this computer's (default a free one of
    6000-6998); host: this computer's address (default the one that reaches
    the console); list_port: the console's (default LAN_LIST_PORT). Returns a
    Result; raises InstallError."""
    try:
        console = str(ipaddress.IPv4Address(console))
    except ipaddress.AddressValueError:
        raise InstallError("lan_address", "The console address must be an IPv4 address.")
    titles, size = _titles(path)
    cancel = cancel or threading.Event()
    rep = Reporter(size, progress, log)
    host = host or pc_address(console, list_port or LAN_LIST_PORT)
    token = secrets.token_hex(16)
    state = _LanState(titles, rep, cancel, console, token)
    srv = lan_server(host, port, state)
    thread = threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.2},
                              daemon=True)
    thread.start()
    try:
        rep.status("Waiting for the console")
        urls = ["%s:%d/%s" % (host, srv.server_address[1], awoo_quote(n)) for n in titles]
        rep.log("LAN pairing code: %s. Confirm it on the console." % token[:8])
        if not send_list(console, list_port or LAN_LIST_PORT, lan_list(urls, token), cancel, wait, retry):
            return Result("lan", "cancel", rep.sent, size)
        rep.log("Sent the title's name over the network: the console asks for its data now.")
        rep.status(SENDING)
        listed = time.monotonic()
        while not state.dropped.wait(0.2):
            if cancel.is_set():
                return Result("lan", "cancel", rep.sent, size)
            if not state.asked.is_set() and listed is not None and \
                    time.monotonic() - listed >= hint_after:
                rep.log(firewall_hint(srv.server_address[1]))
                listed = None
        if state.result is not None:
            result = console_result(state.result, "lan", rep.sent, size)
            if state.results >= len(state.titles):
                return result
        return Result("lan", "drop", rep.sent, size)
    finally:
        state.ended.set()
        srv.shutdown()
        srv.server_close()
        thread.join(5)


# --- MTP (DBI) --------------------------------------------------------------

def mtp_install_rank(name):
    """Priority rank for an MTP storage that installs NSPs to the SD card
    (lower is preferred), or None if it is not an SD Card install storage."""
    low = (name or "").strip().lower()
    if not re.search(r"\binstall\b", low) or re.search(r"\bnand\b", low):
        return None
    if re.search(r"\b(micro)?sd\b", low) or "sd card" in low or "microsd" in low:
        return 0
    if low.startswith("5:") or low.endswith("install"):
        return 1
    return None


def pick_mtp_install_storage(storages):
    """Selects DBI's SD Card install storage from a list of storage dicts."""
    if not storages:
        raise InstallError("no_device", "No console found over MTP.", MTP_FIX)
    ranked = {}
    for s in storages:
        rank = mtp_install_rank(s.get("storage_name", ""))
        if rank is not None:
            ranked.setdefault(rank, []).append(s)
    if not ranked:
        raise InstallError("no_mtp_install",
                           "No MTP SD Card install storage found on the console.", MTP_FIX)
    matches = ranked[min(ranked)]
    if len(matches) > 1:
        raise InstallError("mtp_ambiguous",
                           "Multiple MTP install storages found; disconnect the other "
                           "console and try again.", MTP_FIX)
    return matches[0]


def _win_mtp_helper(repo=None):
    root = repo or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(root, "external", "bin", "o2n-mtp.exe")


def _win_subproc_kwargs():
    if sys.platform in ("win32", "cygwin"):
        return {"creationflags": getattr(subprocess, "CREATE_NO_WINDOW", 0)}
    return {}


def _win_helper_version(helper):
    try:
        r = subprocess.run([helper, "--version"], capture_output=True, encoding="utf-8",
                           errors="replace", stdin=subprocess.DEVNULL, timeout=10,
                           **_win_subproc_kwargs())
    except (OSError, subprocess.SubprocessError):
        return 1
    m = re.search(r"\bo2n-mtp\s+(\d+)\b", r.stdout or "")
    return int(m.group(1)) if m else 1


def _win_helper_storages(helper):
    try:
        r = subprocess.run([helper, "storages"], capture_output=True, encoding="utf-8",
                           errors="replace", stdin=subprocess.DEVNULL, timeout=30,
                           **_win_subproc_kwargs())
    except subprocess.TimeoutExpired:
        raise InstallError("mtp_error", "Timed out waiting for MTP storages.", MTP_FIX)
    except OSError as e:
        raise InstallError("mtp_error", "Windows MTP helper could not start (%s)." % e, MTP_FIX)
    if r.returncode == 5:
        raise InstallError("no_device", "No console found over MTP.", MTP_FIX)
    if r.returncode == 4:
        raise InstallError("mtp_busy",
                           "Another program uses the console's USB connection.",
                           "Close File Explorer windows that show the console, then try again.")
    if r.returncode != 0:
        detail = (r.stderr or "").strip() or "exit %d" % r.returncode
        raise InstallError("mtp_error", "MTP device check failed (%s)." % detail, MTP_FIX)
    rows = []
    for line in (r.stdout or "").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            row = json.loads(line)
            if isinstance(row, dict):
                rows.append(row)
        except ValueError as e:
            raise InstallError("mtp_error", "Invalid MTP helper response (%s)." % e, MTP_FIX)
    return rows


def _install_mtp_win_helper(helper, titles, size, rep, cancel, fallback_note=None):
    rows = _win_helper_storages(helper)
    selected = pick_mtp_install_storage(rows)
    if fallback_note:
        rep.log(fallback_note)
    has_progress = _win_helper_version(helper) >= 2
    dev_name = selected.get("device_name") or selected.get("device_id") or "console"
    store_name = selected.get("storage_name") or selected.get("storage_id")
    rep.log("Found %s (%s) over MTP." % (dev_name, store_name))
    for idx, (name, (file_path, file_size, before)) in enumerate(titles.items()):
        if cancel.is_set():
            return Result("mtp", "cancel", rep.sent, size)
        if idx > 0:
            if cancel.wait(MTP_PAUSE):
                return Result("mtp", "cancel", rep.sent, size)
        rep.status(SENDING)
        rep.log("Sending %s to %s over MTP..." % (name, store_name))
        cmd = [helper, "put", selected["device_id"], selected["storage_id"], name, file_path]
        if has_progress:
            cmd.append("--progress")
        try:
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    stdin=subprocess.DEVNULL, text=True, encoding="utf-8",
                                    errors="replace", **_win_subproc_kwargs())
        except OSError as e:
            raise InstallError("mtp_error", "Windows MTP helper could not start (%s)." % e,
                               MTP_FIX)
        finished = threading.Event()

        def watch_cancel():
            while not finished.is_set():
                if cancel.wait(0.15):
                    if proc.poll() is None:
                        try:
                            proc.terminate()
                        except OSError:
                            pass
                    return

        watcher = threading.Thread(target=watch_cancel, daemon=True)
        watcher.start()
        prev_done = 0
        try:
            if proc.stdout is not None:
                for line in proc.stdout:
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        msg = json.loads(line)
                    except ValueError:
                        continue
                    if not isinstance(msg, dict):
                        continue
                    done = int(msg.get("done") or 0)
                    done = max(0, min(done, file_size))
                    if done > prev_done:
                        rep.served(before + prev_done, done - prev_done)
                        prev_done = done
                    if msg.get("phase") == "commit":
                        rep.status(INSTALLING)
            err = proc.stderr.read().strip() if proc.stderr is not None else ""
            rc = proc.wait()
        finally:
            finished.set()
            watcher.join(2)
            if proc.stdout is not None:
                proc.stdout.close()
            if proc.stderr is not None:
                proc.stderr.close()
        if cancel.is_set():
            return Result("mtp", "cancel", rep.sent, size)
        if rc != 0:
            if rc == 4:
                raise InstallError("mtp_busy",
                                   "Another program uses the console's USB connection.",
                                   "Close File Explorer windows that show the console, then try again.")
            if rc == 5:
                raise InstallError("no_device", "The console left the USB connection.", MTP_FIX)
            raise InstallError("mtp_error",
                               "MTP install failed (%s)." % (err or "exit %d" % rc), MTP_FIX)
        if prev_done < file_size:
            rep.served(before + prev_done, file_size - prev_done)
        rep.log("Installed %s over MTP." % name)
    return Result("mtp", "exit", rep.sent, size)


def _session_commands(session, mtp):
    try:
        d = session.run("its description", mtp.OP_DEVICE_INFO)[0]
        return set(mtp.get_array(d, 8 + 1 + 2 * d[8] + 2, "H"))
    except Exception:
        return set()


def _install_mtp_session(titles, size, rep, cancel, session=None, fallback_note=None):
    import o2n_card as oc
    import o2n_mtp as mtp

    owned_session = session is None
    if owned_session:
        try:
            if sys.platform in ("win32", "cygwin"):
                import o2n_wpd
                session = o2n_wpd.open_session()
            else:
                transport = open_usb(pid=mtp.MTP_PID, says=mtp.SAYS)
                session = mtp.Session(transport)
        except oc.CardError as e:
            text = str(e)
            code = "no_device" if "No console found" in text else "mtp_error"
            raise InstallError(code, text, MTP_FIX)
        except InstallError as e:
            if e.code == "no_device":
                raise InstallError("no_device", "No console found over MTP.", MTP_FIX)
            raise
    try:
        storages = []
        try:
            raw_ids = mtp.get_array(session.run("its storages", mtp.OP_STORAGES)[0], 0, "I")
            for sid in raw_ids:
                try:
                    sname = mtp.get_string(session.run("a storage", mtp.OP_STORAGE_INFO, sid)[0], 26)
                except mtp.Refused:
                    continue
                storages.append({"device_id": "mtp", "device_name": "console",
                                 "storage_id": sid, "storage_name": sname})
        except oc.CardError as e:
            raise InstallError("mtp_error", str(e), MTP_FIX)
        selected = pick_mtp_install_storage(storages)
        if fallback_note:
            rep.log(fallback_note)
        sid = selected["storage_id"]
        store_name = selected["storage_name"]
        rep.log("Found %s over MTP." % store_name)
        cmds = _session_commands(session, mtp)
        for idx, (name, (file_path, file_size, before)) in enumerate(titles.items()):
            if cancel.is_set():
                return Result("mtp", "cancel", rep.sent, size)
            if idx > 0 and cancel.wait(MTP_PAUSE):
                return Result("mtp", "cancel", rep.sent, size)
            rep.status(SENDING)
            rep.log("Sending %s to %s over MTP..." % (name, store_name))
            try:
                if file_size >= mtp.UNKNOWN and OP_SEND_OBJECT_PROP_LIST in cmds:
                    proplist = (struct.pack("<IIHH", 1, 0, mtp.PROP_NAME, 0xFFFF) +
                                mtp.put_string(name))
                    # MTP 1.1 SendObjectPropList: param 4 = MSB, param 5 = LSB.
                    session.run("writing %s" % name, OP_SEND_OBJECT_PROP_LIST,
                                sid, mtp.ROOT_HANDLE, mtp.FMT_FILE,
                                file_size >> 32, file_size & 0xFFFFFFFF, data=proplist)
                else:
                    info = (struct.pack("<IHHI", sid, mtp.FMT_FILE, 0,
                                        min(file_size, mtp.UNKNOWN)) +
                            bytes(26) + struct.pack("<IHII", mtp.ROOT_HANDLE, 0, 0, 0) +
                            mtp.put_string(name) + bytes(3))
                    session.run("writing %s" % name, mtp.OP_SEND_INFO,
                                sid, mtp.ROOT_HANDLE, data=info)
                with open(file_path, "rb") as f:
                    sent = 0
                    pending = 0

                    def source(n):
                        nonlocal sent, pending
                        if pending:
                            rep.served(before + sent, pending)
                            sent += pending
                            pending = 0
                        if cancel.is_set():
                            raise _Cancelled()
                        chunk = f.read(n)
                        if len(chunk) != n:
                            raise InstallError("io", "%s ended early." % file_path)
                        pending = len(chunk)
                        if sent + pending >= file_size:
                            rep.status(INSTALLING)
                        return chunk

                    session.run("writing %s" % name, mtp.OP_SEND, source=source, size=file_size)
                    if pending:
                        rep.served(before + sent, pending)
                        sent += pending
                        pending = 0
            except _Cancelled:
                session.dead = True
                return Result("mtp", "cancel", rep.sent, size)
            except oc.CardError as e:
                raise InstallError("mtp_error", str(e), MTP_FIX)
            rep.log("Installed %s over MTP." % name)
        return Result("mtp", "exit", rep.sent, size)
    finally:
        if owned_session:
            session.close()


def _install_mtp_gio(titles, size, rep, cancel, fallback_note=None):
    r = subprocess.run(["gio", "mount", "-li"], capture_output=True, text=True,
                       stdin=subprocess.DEVNULL)
    if r.returncode != 0:
        raise InstallError("no_device", "No console found over MTP.", MTP_FIX)
    for root in {line.split("activation_root=", 1)[1].strip()
                 for line in r.stdout.splitlines() if "activation_root=mtp://" in line}:
        subprocess.run(["gio", "mount", root], capture_output=True, stdin=subprocess.DEVNULL)
    r = subprocess.run(["gio", "mount", "-l"], capture_output=True, text=True,
                       stdin=subprocess.DEVNULL)
    mounts = [line.split("->", 1)[1].strip() for line in r.stdout.splitlines()
              if line.strip().startswith("Mount(") and "mtp://" in line]
    storages = []
    for mount in mounts:
        lr = subprocess.run(["gio", "list", mount], capture_output=True, text=True,
                            stdin=subprocess.DEVNULL)
        if lr.returncode != 0:
            continue
        for entry in lr.stdout.splitlines():
            entry = entry.strip()
            if entry:
                storages.append({"device_id": mount, "device_name": mount,
                                 "storage_id": mount.rstrip("/") + "/" + urllib.parse.quote(entry),
                                 "storage_name": entry})
    selected = pick_mtp_install_storage(storages)
    if fallback_note:
        rep.log(fallback_note)
    store_name = selected["storage_name"]
    rep.log("Found %s over MTP." % store_name)
    for idx, (name, (file_path, file_size, before)) in enumerate(titles.items()):
        if cancel.is_set():
            return Result("mtp", "cancel", rep.sent, size)
        if idx > 0 and cancel.wait(MTP_PAUSE):
            return Result("mtp", "cancel", rep.sent, size)
        rep.status(SENDING)
        rep.log("Sending %s to %s over MTP..." % (name, store_name))
        dest = selected["storage_id"].rstrip("/") + "/" + urllib.parse.quote(name)
        proc = subprocess.Popen(["gio", "copy", "--progress", file_path, dest],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                stdin=subprocess.DEVNULL, text=True, errors="replace")
        finished = threading.Event()

        def watch_cancel():
            while not finished.is_set():
                if cancel.wait(0.15):
                    if proc.poll() is None:
                        try:
                            proc.terminate()
                        except OSError:
                            pass
                    return

        watcher = threading.Thread(target=watch_cancel, daemon=True)
        watcher.start()
        prev_done = 0
        try:
            if proc.stdout is not None:
                buf = ""
                while True:
                    ch = proc.stdout.read(256)
                    if not ch:
                        break
                    buf += ch
                    for m in re.finditer(r"Transferred\s+(\d+)\s+out\s+of\s+(\d+)", buf):
                        done = min(int(m.group(1)), file_size)
                        if done > prev_done:
                            rep.served(before + prev_done, done - prev_done)
                            prev_done = done
                    if "\r" in buf or "\n" in buf:
                        buf = buf.rsplit("\r", 1)[-1].rsplit("\n", 1)[-1]
            err = proc.stderr.read().strip() if proc.stderr is not None else ""
            rc = proc.wait()
        finally:
            finished.set()
            watcher.join(2)
            if proc.stdout is not None:
                proc.stdout.close()
            if proc.stderr is not None:
                proc.stderr.close()
        if cancel.is_set():
            return Result("mtp", "cancel", rep.sent, size)
        if rc != 0:
            raise InstallError("mtp_error",
                               "MTP install failed (%s)." % (err or "exit %d" % rc), MTP_FIX)
        if prev_done < file_size:
            rep.served(before + prev_done, file_size - prev_done)
        rep.log("Installed %s over MTP." % name)
    return Result("mtp", "exit", rep.sent, size)


def install_mtp(path, progress=None, log=None, cancel=None, *, helper=None, repo=None,
                session=None, fallback_note=None):
    """Installs the NSP at `path` (or a list of them, in their order) into
    DBI's MTP SD Card install storage. Returns a Result; raises InstallError."""
    titles, size = _titles(path)
    cancel = cancel or threading.Event()
    rep = Reporter(size, progress, log)
    rep.status("Looking for the console")
    if session is not None:
        return _install_mtp_session(titles, size, rep, cancel, session=session,
                                    fallback_note=fallback_note)
    if sys.platform in ("win32", "cygwin"):
        # Prefer raw WPD MTP commands (o2n_wpd) on Windows: high-level WPD
        # IStream::Commit() in o2n-mtp.exe can stall after >4 GiB installs on
        # DBI's virtual "SD Card install" storage. Keep helper when requested.
        if helper and os.path.isfile(helper):
            return _install_mtp_win_helper(helper, titles, size, rep, cancel,
                                           fallback_note=fallback_note)
        return _install_mtp_session(titles, size, rep, cancel, fallback_note=fallback_note)
    if sys.platform.startswith("linux") and shutil.which("gio"):
        return _install_mtp_gio(titles, size, rep, cancel, fallback_note=fallback_note)
    return _install_mtp_session(titles, size, rep, cancel, fallback_note=fallback_note)


# --- command line -----------------------------------------------------------

def main(argv=None):
    ap = argparse.ArgumentParser(prog="o2n_nspinstall.py",
                                 description="Install an NSP over USB, MTP or paired Ounce2NX LAN.")
    sub = ap.add_subparsers(dest="way", required=True)
    u = sub.add_parser("usb", help="over USB (Ounce2NX/Awoo/Tinfoil, or DBI MTP fallback)")
    u.add_argument("nsp")
    u.add_argument("--no-mtp-fallback", action="store_true",
                   help="do not fall back to DBI MTP when no 057e:3000 device is found")
    m = sub.add_parser("mtp", help="over MTP (DBI's Run MTP responder, SD Card install)")
    m.add_argument("nsp")
    n = sub.add_parser("lan", help="over the network (the installer's Install over LAN)")
    n.add_argument("nsp")
    n.add_argument("--console", required=True, help="the console's address")
    n.add_argument("--port", type=int, help="this computer's port (default: a free one, "
                                            "6000-6998)")
    n.add_argument("--host", help="this computer's address (default: the one that reaches "
                                  "the console)")
    a = ap.parse_args(argv)
    cancel = threading.Event()
    last = [0.0]

    def progress(done, total, text):
        now = time.monotonic()
        if now - last[0] >= 0.5 or done >= total:
            last[0] = now
            pct = 100.0 * done / total if total else 100.0
            print("\r%s: %.1f %%   " % (text, pct), end="", file=sys.stderr, flush=True)

    def log(text):
        print("\n" + text, file=sys.stderr, flush=True)
    try:
        if a.way == "usb":
            res = install_usb(a.nsp, progress, log, cancel,
                              mtp_fallback=not a.no_mtp_fallback)
        elif a.way == "mtp":
            res = install_mtp(a.nsp, progress, log, cancel)
        else:
            res = install_lan(a.nsp, a.console, a.port, a.host, progress, log, cancel)
    except InstallError as e:
        print("\no2n_nspinstall: %s%s" % (e.text, ("\n  " + e.fix) if e.fix else ""),
              file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\no2n_nspinstall: stopped", file=sys.stderr)
        return 1
    print(file=sys.stderr)
    if res.ended == "exit":
        print("The console said every install worked.")
    elif res.ended == "drop":
        print("The console said it is done (%s of the title read): it shows whether the install "
              "worked." % ("all" if res.complete else "%.1f %%" % (100.0 * res.sent / res.size)))
    else:
        print("Stopped.")
    return 0 if res.ended in ("exit", "drop") else 1


if __name__ == "__main__":
    sys.exit(main())
