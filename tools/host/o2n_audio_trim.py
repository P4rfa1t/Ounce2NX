#!/usr/bin/env python3
"""Audit audio assets and build sparse overrides for plain, loop-free PCM WAVs."""

import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import wave


TYPES = {".wav", ".ogg", ".opus", ".bfstm", ".bcstm", ".wem"}
HEADER = struct.Struct("<4sI4s4sIHHIIHH4sI")


@dataclass(frozen=True)
class Asset:
    path: Path
    size: int
    reason: str
    channels: int = 0
    rate: int = 0
    frames: int = 0

    @property
    def savings(self):
        return max(0, self.size - HEADER.size - 2 * self.channels * self.frames) if self.frames else 0


def inspect(path, max_rate=48000):
    size = path.stat().st_size
    with path.open("rb") as f:
        head = f.read(HEADER.size)
    if path.suffix.lower() != ".wav" or len(head) != HEADER.size:
        kind = {b"FSTM": "BFSTM", b"CSTM": "BCSTM", b"OggS": "Ogg",
                b"RIFF": "RIFF"}.get(head[:4], "unknown")
        return Asset(path, size, f"skip {kind} (unverified container or loop metadata)")
    riff, total, wav, fmt, n, codec, ch, hz, bps, align, bits, data, length = HEADER.unpack(head)
    # Accept exactly fmt + data. A smpl, cue, LIST, proprietary or trailing
    # chunk could carry loop points, timing, channel layout or seek tables.
    if ((riff, wav, fmt, n, codec, data) != (b"RIFF", b"WAVE", b"fmt ", 16, 1, b"data")
            or total + 8 != size or length + HEADER.size != size or ch not in (1, 2)
            or bits not in (16, 24, 32) or align != ch * bits // 8 or bps != hz * align
            or not 8000 <= hz <= 384000 or not length or length % align):
        return Asset(path, size, "skip unknown WAV layout or metadata")
    target = min(hz, max_rate)
    frames, remainder = divmod(length // align * target, hz)
    if remainder or not frames:
        return Asset(path, size, "skip fractional output duration")
    if bits == 16 and target == hz:
        return Asset(path, size, "skip already compact")
    return Asset(path, size, f"PCM {bits} bit {hz} Hz -> 16 bit {target} Hz", ch, target, frames)


def audit(root, max_rate=48000):
    assets = [inspect(p, max_rate) for p in root.rglob("*")
              if p.suffix.lower() in TYPES and not p.is_symlink() and p.is_file()]
    return sorted(assets, key=lambda a: (-a.size, a.path))


def convert(asset, dst, ffmpeg, verify):
    dst.parent.mkdir(parents=True, exist_ok=True)
    fd, name = tempfile.mkstemp(dir=dst.parent, suffix=".wav")
    os.close(fd)
    tmp = Path(name)
    try:
        result = subprocess.run(
            [ffmpeg, "-v", "error", "-nostdin", "-y", "-i", str(asset.path),
             "-map", "0:a:0", "-map_metadata", "-1", "-ar", str(asset.rate),
             "-c:a", "pcm_s16le", "-fflags", "+bitexact", str(tmp)],
            capture_output=True)
        if result.returncode:
            raise ValueError(result.stderr.decode(errors="replace")[-300:])
        if tmp.stat().st_size != asset.size - asset.savings:
            raise ValueError("unexpected output size")
        with wave.open(str(tmp), "rb") as stream:
            if stream.getparams()[:4] != (asset.channels, 2, asset.rate, asset.frames):
                raise ValueError("unexpected PCM parameters")
            if verify:
                count = 0
                while block := stream.readframes(65536):
                    count += len(block)
                if count != asset.frames * asset.channels * 2:
                    raise ValueError("truncated PCM data")
        os.replace(tmp, dst)
    finally:
        tmp.unlink(missing_ok=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="cmd", required=True)
    for name in ("audit", "trim-dir"):
        cmd = commands.add_parser(name)
        cmd.add_argument("root", type=Path)
        cmd.add_argument("--max-rate", type=int, default=48000)
        cmd.add_argument("--min-size", type=int, default=0)
        cmd.add_argument("--limit", type=int, default=30, help="maximum report rows")
    cmd.add_argument("--out", "--override", type=Path, required=True)
    cmd.add_argument("--verify", action="store_true")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    if not root.is_dir() or not 8000 <= args.max_rate <= 384000 or args.min_size < 0:
        parser.error("expected input directory, valid sample rate and nonnegative size")
    trim = args.cmd == "trim-dir"
    if trim:
        out = args.out.resolve()
        if (root == out or root in out.parents or out in root.parents
                or out.exists() and (not out.is_dir() or any(out.iterdir()))):
            parser.error("use a separate, new or empty override directory")
        out.mkdir(parents=True, exist_ok=True)
        ffmpeg = shutil.which(os.environ.get("O2N_FFMPEG") or "ffmpeg")
        if not ffmpeg:
            print("ffmpeg unavailable, skipping all conversions")
    potential = saved = 0
    for i, asset in enumerate(audit(root, args.max_rate)):
        if asset.size < args.min_size:
            break
        relative = asset.path.relative_to(root)
        if i < args.limit:
            print(f"{asset.size:12d}  {relative}  {asset.reason}  save {asset.savings}")
        potential += asset.savings
        if trim and ffmpeg and asset.savings:
            try:
                convert(asset, out / relative, ffmpeg, args.verify)
            except (ValueError, OSError, EOFError, wave.Error) as exc:
                print(f"skip {relative} ({exc})")
            else:
                saved += asset.savings
    print(f"estimated savings {potential} bytes, saved {saved} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
