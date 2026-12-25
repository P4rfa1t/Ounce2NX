"""MTP commands to the console on Windows, for scripts/o2n_mtp.py. Windows' own
MTP driver holds the console's file transfer app there, and nothing is to be
installed: a program gives it commands through Windows Portable Devices
(IPortableDevice::SendCommand with the commands of wpdmtpextensions.h).

Windows opens and closes the MTP session. A command with data has three steps:
its start, which gives a transfer context, the data in pieces, and the end,
which gives the console's answer.
"""
import ctypes
import re
import uuid

import o2n_card as oc
import o2n_mtp as mtp

PIECE = 1 << 20

# The commands and values by their number in wpdmtpextensions.h.
EXT = uuid.UUID("4d545058-1a2e-4106-a357-771e0819fc56")
C_PLAIN, C_READ, C_WRITE, C_READ_DATA, C_WRITE_DATA, C_END = 12, 13, 14, 15, 16, 17
P_CODE, P_PARAMS, P_ANSWER, P_ANSWER_PARAMS, P_CONTEXT = 1001, 1002, 1003, 1004, 1006
P_TOTAL, P_TO_READ, P_READ, P_TO_WRITE, P_WRITTEN, P_DATA = 1007, 1008, 1009, 1010, 1011, 1012

GONE = {0x8007001F, 0x8007048F, 0x80070490, 0x800710DF, 0x80070015, 0x800704C7, 0x80070079}
BUSY = {0x80070005, 0x80070020, 0x800700AA}


class WpdError(Exception):
    """A step that Windows refused: its HRESULT."""

    def __init__(self, code):
        super().__init__("Windows error 0x%08X" % (code & 0xFFFFFFFF))
        self.code = code & 0xFFFFFFFF


class WpdSession:
    """What o2n_mtp.Session is over libusb. device: send(command, {value's
    number: value}) gives the results the same way, and close()."""

    def __init__(self, device):
        self.d = device
        self.dead = False

    def close(self):
        self.d.close()

    def _send(self, command, values):
        try:
            return self.d.send(command, values)
        except WpdError as e:
            self.dead = True
            if e.code in GONE:
                raise oc.CardError("the console left the USB connection")
            if e.code in BUSY:
                raise oc.CardError("Another program uses the console's USB connection. "
                                   "Close File Explorer windows that show it, then try again.")
            raise oc.CardError("the USB connection failed: %s" % e)

    def run(self, what, code, *params, data=None, source=None, size=0, sink=None):
        """As o2n_mtp.Session.run."""
        if self.dead:
            raise oc.CardError("the USB connection is closed")
        start = {P_CODE: code, P_PARAMS: list(params)}
        content = b""
        if data is not None or source is not None:
            end = self._write(start, data, source, len(data) if data is not None else size)
        elif code in mtp.ANSWERS_DATA:
            content, end = self._read(start, sink)
        else:
            end = self._send(C_PLAIN, start)
        got = end.get(P_ANSWER)
        if got is None:
            self.dead = True
            raise oc.CardError("the console did not answer")
        if got != mtp.RC_OK:
            raise mtp.Refused(what, got)
        return content, tuple(end.get(P_ANSWER_PARAMS) or ())

    def _write(self, start, data, source, size):
        begun = self._send(C_WRITE, {**start, P_TOTAL: size})
        context = begun.get(P_CONTEXT)
        if context is None:
            return begun  # refused before any data
        at = 0
        try:
            while at < size:
                n = min(size - at, PIECE)
                part = data[at:at + n] if data is not None else source(n)
                if not part:
                    raise oc.CardError("the file became shorter while it was copied")
                done = self._send(C_WRITE_DATA, {P_CONTEXT: context, P_TO_WRITE: len(part),
                                                 P_DATA: bytes(part)}).get(P_WRITTEN)
                if done != len(part):
                    raise oc.CardError("the console took %s of %d bytes" % (done, len(part)))
                at += len(part)
        except BaseException:
            self.dead = True  # the console waits for the rest
            raise
        return self._send(C_END, {P_CONTEXT: context})

    def _read(self, start, sink):
        begun = self._send(C_READ, start)
        context, left = begun.get(P_CONTEXT), begun.get(P_TOTAL) or 0
        if context is None:
            return b"", begun  # refused before any data
        if sink and left == mtp.UNKNOWN:
            left = sink.size  # 4 GiB and more: known from the file's entry
        out = bytearray()
        try:
            while left > 0:
                got = self._send(C_READ_DATA, {P_CONTEXT: context, P_TO_READ: min(left, PIECE),
                                               P_DATA: min(left, PIECE)}).get(P_DATA) or b""
                if not got:
                    raise oc.CardError("the console sent less than it said")
                if sink:
                    sink.write(got)
                else:
                    out += got
                left -= len(got)
        except BaseException:
            self.dead = True
            raise
        return bytes(out), self._send(C_END, {P_CONTEXT: context})


# --- Windows' side -----------------------------------------------------------
class _Guid(ctypes.Structure):
    _fields_ = [("bytes", ctypes.c_ubyte * 16)]


class _Key(ctypes.Structure):
    _fields_ = [("fmtid", _Guid), ("pid", ctypes.c_uint32)]


class _Variant(ctypes.Structure):
    """PROPVARIANT, for VT_UI4."""
    _fields_ = [("vt", ctypes.c_ushort), ("reserved", ctypes.c_ushort * 3),
                ("value", ctypes.c_uint64), ("more", ctypes.c_uint64)]


VT_UI4 = 19
CLIENT = uuid.UUID("204d9f0c-2292-4080-9f42-40664e70f859")
COMMON = uuid.UUID("f0422a9c-5dc8-4440-b5bd-5df28835658a")
CLSID = {"manager": "0af10cec-2ecd-4b92-9581-34f6ae0637f3",
         "device": "728a21c5-3d9e-48d7-9810-864848f0f404",
         "values": "0c15d503-d017-47ce-9016-7b3f978721cc",
         "list": "08a99e2f-6d6d-4b80-af5a-baf2bcbe4cb9"}
IID = {"manager": "a1567595-4c2f-4574-a6fa-ecef917b9a40",
       "device": "625e2df8-6392-4cf0-9ad1-3cfa5f17775c",
       "values": "6848f6f2-3155-4f86-b6f5-263eeeab3143",
       "list": "89b2e422-4f1b-4316-bcef-a44afea83eb3"}
NOT_FOUND = 0x80070490  # a value the results do not hold


def _guid(u):
    return _Guid((ctypes.c_ubyte * 16)(*uuid.UUID(str(u)).bytes_le))


def _key(space, number):
    return _Key(_guid(space), number)


class _Com:
    """One COM object: call(slot, (type, value), ...) runs a method."""

    def __init__(self, pointer):
        self.p = pointer

    def call(self, slot, *args, ok=()):
        table = ctypes.cast(self.p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
        kind = ctypes.WINFUNCTYPE(ctypes.c_int32, ctypes.c_void_p, *[a[0] for a in args])
        rc = kind(table[slot])(self.p, *[a[1] for a in args]) & 0xFFFFFFFF
        if rc & 0x80000000 and rc not in ok:
            raise WpdError(rc)
        return rc

    def release(self):
        if self.p:
            table = ctypes.cast(self.p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
            ctypes.WINFUNCTYPE(ctypes.c_uint32, ctypes.c_void_p)(table[2])(self.p)
            self.p = None


def _create(ole, name):
    p = ctypes.c_void_p()
    rc = ole.CoCreateInstance(ctypes.byref(_guid(CLSID[name])), None, 1,
                              ctypes.byref(_guid(IID[name])), ctypes.byref(p)) & 0xFFFFFFFF
    if rc & 0x80000000:
        raise WpdError(rc)
    return _Com(p)


class Values(_Com):
    """IPortableDeviceValues with the kinds of values the commands use."""

    def __init__(self, ole, pointer=None):
        super().__init__(pointer or _create(ole, "values").p)
        self.ole = ole

    def _ref(self, space, number):
        return (ctypes.POINTER(_Key), ctypes.byref(_key(space, number)))

    def set(self, space, number, value, wide=False):
        k = self._ref(space, number)
        if isinstance(value, str):
            self.call(7, k, (ctypes.c_wchar_p, value))
        elif isinstance(value, uuid.UUID):
            self.call(27, k, (ctypes.POINTER(_Guid), ctypes.byref(_guid(value))))
        elif isinstance(value, bytes):
            self.call(29, k, (ctypes.c_char_p, value), (ctypes.c_uint32, len(value)))
        elif isinstance(value, list):
            l = _create(self.ole, "list")
            try:
                for v in value:
                    l.call(5, (ctypes.POINTER(_Variant), ctypes.byref(_Variant(vt=VT_UI4, value=v))))
                self.call(33, k, (ctypes.c_void_p, l.p))
            finally:
                l.release()
        elif wide:
            self.call(13, k, (ctypes.c_uint64, value))
        else:
            self.call(9, k, (ctypes.c_uint32, value))

    def _get(self, slot, space, number, kind):
        out = kind()
        rc = self.call(slot, self._ref(space, number), (ctypes.POINTER(kind), ctypes.byref(out)),
                       ok=(NOT_FOUND,))
        return None if rc == NOT_FOUND else out

    def number(self, space, number, wide=False):
        v = self._get(14 if wide else 10, space, number, ctypes.c_uint64 if wide else ctypes.c_uint32)
        return None if v is None else v.value

    def error(self, space, number):
        v = self._get(20, space, number, ctypes.c_int32)
        return 0 if v is None else v.value & 0xFFFFFFFF

    def text(self, space, number):
        v = self._get(8, space, number, ctypes.c_void_p)
        if v is None:
            return None
        text = ctypes.wstring_at(v.value)
        self.ole.CoTaskMemFree(v)
        return text

    def data(self, space, number):
        p, n = ctypes.c_void_p(), ctypes.c_uint32()
        rc = self.call(30, self._ref(space, number), (ctypes.POINTER(ctypes.c_void_p), ctypes.byref(p)),
                       (ctypes.POINTER(ctypes.c_uint32), ctypes.byref(n)), ok=(NOT_FOUND,))
        if rc == NOT_FOUND:
            return None
        out = ctypes.string_at(p.value, n.value) if n.value else b""
        self.ole.CoTaskMemFree(p)
        return out

    def numbers(self, space, number):
        v = self._get(34, space, number, ctypes.c_void_p)
        if v is None or not v.value:
            return []
        l, out = _Com(v), []
        try:
            n = ctypes.c_uint32()
            l.call(3, (ctypes.POINTER(ctypes.c_uint32), ctypes.byref(n)))
            for i in range(n.value):
                one = _Variant()
                l.call(4, (ctypes.c_uint32, i), (ctypes.POINTER(_Variant), ctypes.byref(one)))
                out.append(one.value & 0xFFFFFFFF)
        finally:
            l.release()
        return out


class Device:
    """The console's file transfer app, opened."""

    def __init__(self, ole, name):
        self.ole = ole
        self.d = _create(ole, "device")
        info = Values(ole)
        try:
            info.set(CLIENT, 2, "Ounce2NX")
            self.d.call(3, (ctypes.c_wchar_p, name), (ctypes.c_void_p, info.p))
        except BaseException:
            self.d.release()
            raise
        finally:
            info.release()

    def close(self):
        if self.d.p:
            self.d.call(8, ok=range(0x80000000, 0x100000000))
            self.d.release()

    def send(self, command, values):
        ask = Values(self.ole)
        try:
            ask.set(COMMON, 1001, EXT)
            ask.set(COMMON, 1002, command)
            for number, v in values.items():
                if command == C_READ_DATA and number == P_DATA:
                    v = bytes(v)  # room for the piece
                ask.set(EXT, number, v, wide=number == P_TOTAL)
            p = ctypes.c_void_p()
            self.d.call(4, (ctypes.c_uint32, 0), (ctypes.c_void_p, ask.p),
                        (ctypes.POINTER(ctypes.c_void_p), ctypes.byref(p)))
        finally:
            ask.release()
        res = Values(self.ole, p)
        try:
            bad = res.error(COMMON, 1003)
            if bad & 0x80000000:
                raise WpdError(bad)
            out = {}
            if command in (C_READ, C_WRITE):
                out[P_CONTEXT] = res.text(EXT, P_CONTEXT)
            if command == C_READ:
                out[P_TOTAL] = res.number(EXT, P_TOTAL, wide=True)
            if command == C_READ_DATA:
                n = res.number(EXT, P_READ)
                out[P_DATA] = (res.data(EXT, P_DATA) or b"")[:n]
            if command == C_WRITE_DATA:
                out[P_WRITTEN] = res.number(EXT, P_WRITTEN)
            if command in (C_PLAIN, C_END, C_READ, C_WRITE):
                out[P_ANSWER] = res.number(EXT, P_ANSWER)
            if command in (C_PLAIN, C_END):
                out[P_ANSWER_PARAMS] = res.numbers(EXT, P_ANSWER_PARAMS)
            return out
        finally:
            res.release()


def is_console(name):
    """Whether a device's name in Windows is the console's file transfer app."""
    return bool(re.search(r"vid_057e&pid_%04x" % mtp.MTP_PID, name, re.I))


def devices(ole):
    """The names of the portable devices connected."""
    m = _create(ole, "manager")
    try:
        n = ctypes.c_uint32()
        to_n = (ctypes.POINTER(ctypes.c_uint32), ctypes.byref(n))
        m.call(4)
        m.call(3, (ctypes.c_void_p, None), to_n)
        if not n.value:
            return []
        names = (ctypes.c_void_p * n.value)()
        m.call(3, (ctypes.c_void_p, ctypes.addressof(names)), to_n)
        out = [ctypes.wstring_at(p) for p in names[:n.value] if p]
        for p in names:
            ole.CoTaskMemFree(ctypes.c_void_p(p))
        return out
    finally:
        m.release()


def open_session():
    """The session with the console's file transfer app."""
    ole = ctypes.WinDLL("ole32")
    ole.CoTaskMemFree.argtypes, ole.CoTaskMemFree.restype = [ctypes.c_void_p], None
    ole.CoCreateInstance.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32,
                                     ctypes.c_void_p, ctypes.c_void_p]
    ole.CoInitializeEx(None, 0)
    try:
        found = [n for n in devices(ole) if is_console(n)]
        if not found:
            raise oc.CardError("No console found over USB. " + mtp.SAYS["fix"])
        return WpdSession(Device(ole, found[0]))
    except WpdError as e:
        if e.code == 0x80040154:
            raise oc.CardError("Windows lacks its Media Feature Pack, which USB copies need. "
                               "Add it under Optional features in Windows' settings.")
        if e.code in BUSY:
            raise oc.CardError("Another program uses the console's USB connection. "
                               "Close File Explorer windows that show it, then try again.")
        raise oc.CardError("The console's USB connection does not open: %s." % e)
