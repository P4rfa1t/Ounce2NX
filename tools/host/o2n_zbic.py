"""Decode ZBIC NSO segments with a standalone host tool."""

from contextlib import contextmanager
import errno
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
EXE = ".exe" if os.name == "nt" else ""
CREATE_FLAGS = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
MAX_MODULE_SIZE = 0x80000000


@contextmanager
def file_lock(path):
    # Leave the lock file in place so every process locks the same inode.
    # The OS releases the lock if the builder or writer exits unexpectedly.
    with path.open("a+b") as lock:
        if os.name == "nt":
            import msvcrt

            # Windows byte-range locks can extend past EOF.
            until = time.monotonic() + 120
            while True:
                lock.seek(0)
                try:
                    msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
                    break
                except OSError as e:
                    if e.errno not in (errno.EACCES, errno.EAGAIN) or time.monotonic() >= until:
                        raise
                    time.sleep(0.1)
        else:
            import fcntl

            fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
        yield


def _decoder_path():
    return ROOT / "external" / "bin" / ("o2n-zbic" + EXE)


def _build(target, compiler, *, force=False):
    source = ROOT / "third_party" / "zbic"
    driver = ROOT / "tools" / "host" / "o2n_zbic.c"
    if not (source / "zstd.c").is_file() or not driver.is_file() or not compiler:
        raise RuntimeError("ZBIC needs the prebuilt o2n-zbic tool from the toolkit, "
                           "or run scripts/build-zbic.sh in a checkout with GCC")
    try:
        target.parent.mkdir(parents=True, exist_ok=True)
        with file_lock(target.with_name(target.name + ".build.lock")):
            if target.is_file() and not force:
                return
            with tempfile.TemporaryDirectory(prefix=".o2n-zbic-", dir=target.parent) as work:
                temporary = Path(work, target.name)
                args = [compiler, "-std=gnu11", "-O2", "-DZSTD_ZBIC_SUPPORT=1"]
                if EXE:
                    args += ["-static"]
                result = subprocess.run(
                    [*args, "-I", source, driver, source / "zstd.c", "-o", temporary],
                    capture_output=True, creationflags=CREATE_FLAGS)
                if result.returncode:
                    raise RuntimeError("cannot build o2n-zbic: " +
                                       result.stderr.decode(errors="replace").strip())
                temporary.replace(target)
    except OSError as e:
        raise RuntimeError(f"cannot install o2n-zbic in {target.parent}: {e}") from e


def decoder():
    target = _decoder_path()
    if not target.is_file():
        _build(target, shutil.which("gcc") or shutil.which("cc"))
    return target


def decompress(data, expected_size):
    if not 0 <= expected_size <= MAX_MODULE_SIZE or len(data) > MAX_MODULE_SIZE:
        raise ValueError("ZBIC segment exceeds the 2 GiB module limit")
    if data[:4] != b"ZBIC":
        raise ValueError("missing ZBIC signature")
    try:
        result = subprocess.run([decoder(), str(expected_size), str(len(data))],
                                input=data, capture_output=True, creationflags=CREATE_FLAGS)
    except OSError as e:
        raise RuntimeError(f"cannot run o2n-zbic: {e}") from e
    if result.returncode:
        raise ValueError(result.stderr.decode(errors="replace").strip() or
                         f"o2n-zbic exited with status {result.returncode}")
    if len(result.stdout) != expected_size:
        raise ValueError("ZBIC decoded size mismatch")
    return result.stdout


def zbic_flags(header):
    """Return the ZBIC NSO flags, or zero for other inputs."""
    if header[:4] != b"NSO0":
        return 0
    if len(header) < 0x100:
        raise ValueError("truncated NSO header")
    flags, = struct.unpack_from("<I", header, 12)
    if flags & 0x80:
        if flags & ~0xFF:
            raise ValueError(f"unknown NSO flags 0x{flags:x}")
        return flags
    return 0


def nso_layout(data, flags):
    """Check the input and return the expected plain prefix and segment locations."""
    segments = [struct.unpack_from("<III", data, 0x10 + 0x10 * i) +
                struct.unpack_from("<I", data, 0x60 + 4 * i) for i in range(3)]
    first = min(offset for offset, _, _, _ in segments)
    if not 0x100 <= first <= len(data):
        raise ValueError("invalid NSO segment offset")

    bss, = struct.unpack_from("<I", data, 0x3C)
    if sum(segments[2][1:3]) + bss > MAX_MODULE_SIZE:
        raise ValueError("NSO image exceeds the 2 GiB module limit")
    if segments[0][1] != 0:
        raise ValueError("NSO text does not start at memory offset 0")
    dynstr, strings, dynsym, symbols = struct.unpack_from("<IIII", data, 0x90)
    if max(dynstr + strings, dynsym + symbols) > segments[1][2]:
        raise ValueError("NSO dynamic symbol tables extend past .rodata")

    previous = first
    for offset, _, _, stored in sorted(segments):
        if offset + stored > len(data):
            raise ValueError("NSO segment extends past the file")
        if stored:
            if offset < previous:
                raise ValueError("NSO file segments overlap")
            previous = offset + stored

    out = bytearray(data[:first])
    struct.pack_into("<I", out, 12, flags & 0x38)
    end = first
    prev_mem_end = 0
    for i, (_, memory, size, stored) in enumerate(segments):
        if memory & 0xFFF or memory < prev_mem_end:
            raise ValueError(f"NSO segment {i} has an invalid memory offset")
        prev_mem_end = memory + size
        if not flags & (1 << i) and stored != size:
            raise ValueError(f"NSO segment {i} stored size mismatch")
        struct.pack_into("<I", out, 0x10 + 0x10 * i, end)
        struct.pack_into("<I", out, 0x60 + 4 * i, size)
        end += size
    return out, segments, end


def _segment_hash(data, index):
    offset = 0xA0 + 0x20 * index
    return data[offset:offset + 0x20]


def _normalize(data, flags, prefix, segments):
    view = memoryview(data)
    for i, (offset, _, size, stored) in enumerate(segments):
        raw = view[offset:offset + stored]
        plain = decompress(raw, size) if flags & (1 << i) else raw
        if len(plain) != size:
            raise ValueError(f"NSO segment {i} size mismatch")
        if flags & (8 << i) and hashlib.sha256(plain).digest() != _segment_hash(data, i):
            raise ValueError(f"NSO segment {i} SHA-256 mismatch")
        prefix.extend(plain)
    return bytes(prefix)


def normalize(data):
    """Validate a ZBIC NSO and return its plain form. Other files pass through."""
    flags = zbic_flags(data)
    if not flags:
        return data
    prefix, segments, _ = nso_layout(data, flags)
    return _normalize(data, flags, prefix, segments)


def _valid_cache(cached, data, flags, prefix, segments, end):
    if len(cached) != end or not cached.startswith(prefix):
        return False
    position = len(prefix)
    view = memoryview(cached)
    source = memoryview(data)
    for i, (offset, _, size, _) in enumerate(segments):
        plain = view[position:position + size]
        if flags & (8 << i):
            if hashlib.sha256(plain).digest() != _segment_hash(data, i):
                return False
        elif flags & (1 << i):
            # No source hash to authenticate these decoded bytes.
            if size:
                return False
        elif plain != source[offset:offset + size]:
            return False
        position += size
    return True


def prepared_path(path):
    """Return a validated cached plain NSO for transfer, or the original path."""
    path = Path(path)
    with path.open("rb") as f:
        header = f.read(0x100)
        flags = zbic_flags(header)
        if not flags:
            return str(path)
        data = header + f.read()
    prefix, segments, end = nso_layout(data, flags)
    work = os.environ.get("O2N_WORK")
    cache = Path(work).expanduser() / ".prepared-exefs" if work else (
        Path(tempfile.gettempdir()) / "o2n-prepared-exefs")
    target = cache / hashlib.sha256(data).hexdigest() / path.name
    target.parent.mkdir(parents=True, exist_ok=True)
    with file_lock(target.with_name(".prepare.lock")):
        try:
            cached = target.read_bytes()
        except FileNotFoundError:
            pass
        else:
            if _valid_cache(cached, data, flags, prefix, segments, end):
                return str(target)
            del cached
        result = _normalize(data, flags, prefix, segments)
        with tempfile.TemporaryDirectory(prefix=".prepare-", dir=target.parent) as workdir:
            temporary = Path(workdir, target.name)
            temporary.write_bytes(result)
            temporary.replace(target)
    return str(target)


if __name__ == "__main__":
    target = _decoder_path()
    try:
        _build(target, shutil.which("gcc") or shutil.which("cc"), force=True)
    except RuntimeError as error:
        raise SystemExit(f"build-zbic: {error}") from None
    print(f"build-zbic: {target.relative_to(ROOT).as_posix()}")
