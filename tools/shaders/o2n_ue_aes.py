"""Unreal's AES-256-ECB through Windows CNG or OpenSSL EVP."""

import ctypes as c
import ctypes.util
import os
import re


UE_AES_ERROR = "Unreal AES: "


def key_file_from_ini(path):
    """Return the local key file path. Each worker reads the key itself."""
    selected = ""
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                field, sep, value = line.partition("=")
                if sep and field.strip() == "ue_aes_key_file":
                    selected = value.split(" #", 1)[0].strip()
    except FileNotFoundError:
        return None
    except (OSError, UnicodeError):
        raise ValueError(UE_AES_ERROR + "cannot read the game's local.ini") from None
    if not selected:
        return None
    return os.path.join(os.path.dirname(os.path.abspath(path)), os.path.expanduser(selected))


def read_key(path):
    if not path:
        raise ValueError(UE_AES_ERROR + "set ue_aes_key_file in local.ini "
                         "(--ue-aes-key-file for the extractor)")
    try:
        with open(path, "rb") as f:
            data = f.read(129)
    except OSError:
        raise ValueError(UE_AES_ERROR + "cannot read the configured key file") from None
    if len(data) == 32:
        return data
    text = data.strip().removeprefix(b"0x").removeprefix(b"0X")
    if re.fullmatch(b"[0-9a-fA-F]{64}", text):
        return bytes.fromhex(text.decode("ascii"))
    raise ValueError(UE_AES_ERROR + "the key file must contain 32 raw bytes or 64 hex digits")


class Aes:
    def __init__(self, key):
        if len(key) != 32:
            raise ValueError("AES-256 requires 32 key bytes")
        try:
            self.backend = Cng(key) if os.name == "nt" else Evp(key)
        except (OSError, AttributeError):
            raise ValueError(UE_AES_ERROR + "native AES unavailable (Windows CNG or OpenSSL libcrypto)") from None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.backend.close()

    def crypt(self, data, *, decrypt=True):
        if len(data) % 16:
            raise ValueError(UE_AES_ERROR + "encrypted data is not aligned to 16 bytes")
        return self.backend.crypt(bytes(data), decrypt) if data else b""


def bind(library, name, result, *args):
    function = getattr(library, name)
    function.restype = result
    function.argtypes = args
    return function


class Cng:
    def __init__(self, key):
        library = c.WinDLL("bcrypt.dll")
        ptr, u32, status = c.c_void_p, c.c_ulong, c.c_long
        open_provider = bind(library, "BCryptOpenAlgorithmProvider", status,
                             c.POINTER(ptr), c.c_wchar_p, c.c_wchar_p, u32)
        set_property = bind(library, "BCryptSetProperty", status, ptr, c.c_wchar_p, ptr, u32, u32)
        make_key = bind(library, "BCryptGenerateSymmetricKey", status,
                        ptr, c.POINTER(ptr), ptr, u32, c.c_char_p, u32, u32)
        self.close_provider = bind(library, "BCryptCloseAlgorithmProvider", status, ptr, u32)
        self.destroy_key = bind(library, "BCryptDestroyKey", status, ptr)
        self.decrypt, self.encrypt = (
            bind(library, name, status, ptr, c.c_char_p, u32, ptr, ptr, u32,
                 ptr, u32, c.POINTER(u32), u32)
            for name in ("BCryptDecrypt", "BCryptEncrypt")
        )
        self.provider, self.key = ptr(), ptr()
        self.check(open_provider(c.byref(self.provider), "AES", None, 0))
        try:
            mode = c.create_unicode_buffer("ChainingModeECB")
            self.check(set_property(self.provider, "ChainingMode", mode, c.sizeof(mode), 0))
            self.check(make_key(self.provider, c.byref(self.key), None, 0, key, len(key), 0))
        except ValueError:
            self.close()
            raise

    @staticmethod
    def check(status):
        if status:
            raise ValueError(UE_AES_ERROR + "Windows CNG failed (0x%08x)" % (status & 0xffffffff))

    def crypt(self, data, decrypt):
        out, size = c.create_string_buffer(len(data)), c.c_ulong()
        function = self.decrypt if decrypt else self.encrypt
        self.check(function(self.key, data, len(data), None, None, 0,
                            out, len(out), c.byref(size), 0))
        if size.value != len(data):
            raise ValueError(UE_AES_ERROR + "unexpected Windows CNG output length")
        return out.raw

    def close(self):
        if self.key:
            self.destroy_key(self.key)
        self.close_provider(self.provider, 0)


class Evp:
    def __init__(self, key):
        name = ctypes.util.find_library("crypto")
        if not name:
            raise OSError("libcrypto")
        library = c.CDLL(name)
        ptr, int_ = c.c_void_p, c.c_int
        new = bind(library, "EVP_CIPHER_CTX_new", ptr)
        self.free = bind(library, "EVP_CIPHER_CTX_free", None, ptr)
        self.cipher = bind(library, "EVP_aes_256_ecb", ptr)()
        self.init = bind(library, "EVP_CipherInit_ex", int_, ptr, ptr, ptr, c.c_char_p, ptr, int_)
        self.padding = bind(library, "EVP_CIPHER_CTX_set_padding", int_, ptr, int_)
        self.update = bind(library, "EVP_CipherUpdate", int_, ptr, ptr, c.POINTER(int_), c.c_char_p, int_)
        self.ctx = new()
        if not self.ctx:
            raise ValueError(UE_AES_ERROR + "OpenSSL could not allocate a cipher context")
        self.key, self.decrypt = key, None

    def crypt(self, data, decrypt):
        if self.decrypt != decrypt:
            if (self.init(self.ctx, self.cipher, None, self.key, None, int(not decrypt)) != 1 or
                    self.padding(self.ctx, 0) != 1):
                raise ValueError(UE_AES_ERROR + "OpenSSL could not initialize AES-256-ECB")
            self.decrypt = decrypt
        out, size = c.create_string_buffer(len(data) + 16), c.c_int()
        if self.update(self.ctx, out, c.byref(size), data, len(data)) != 1 or size.value != len(data):
            raise ValueError(UE_AES_ERROR + "OpenSSL AES-256-ECB failed")
        return out[:size.value]

    def close(self):
        self.free(self.ctx)
