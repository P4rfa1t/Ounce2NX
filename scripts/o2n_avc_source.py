"""Verify the source archive used by the Switch FFmpeg decoder build."""
import hashlib
import os

NAME = "ffmpeg-7.1.3.tar.xz"
SHA256 = "f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe"


def verify(path):
    try:
        with open(path, "rb") as source:
            digest = hashlib.sha256()
            for chunk in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(chunk)
    except OSError as exc:
        raise ValueError("missing runtime FFmpeg source %s: %s" % (path, exc)) from exc
    if digest.hexdigest() != SHA256:
        raise ValueError("runtime FFmpeg source checksum mismatch: %s" % path)
    return os.fspath(path)
