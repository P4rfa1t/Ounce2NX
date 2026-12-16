"""Audio overrides must leave uncertain assets alone."""

from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/host"))
import o2n_audio_trim as audio


class Audio(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "source"
        self.root.mkdir()
        self.out = self.root.parent / "out"
        self.src = self.root / "sound.wav"
        with wave.open(str(self.src), "wb") as f:
            f.setparams((2, 3, 96000, 0, "NONE", ""))
            f.writeframes(bytes(9600 * 6))

    def test_audit_and_metadata(self):
        data = bytearray(self.src.read_bytes() + b"smpl" + bytes(4))
        struct.pack_into("<I", data, 4, len(data) - 8)
        (self.root / "loop.wav").write_bytes(data)
        for suffix in audio.TYPES:
            (self.root / ("bad" + suffix)).write_bytes(b"unknown")
        audio.main(["audit", str(self.root)])
        rows = audio.audit(self.root)
        self.assertEqual(rows[0].path.name, "loop.wav")
        self.assertEqual([r.path for r in rows if r.savings], [self.src])
        self.assertFalse(self.out.exists())

    @unittest.skipUnless(shutil.which("ffmpeg"), "needs ffmpeg")
    def test_verified_output(self):
        (self.root / "skip.wem").write_bytes(self.src.read_bytes())
        audio.main(["trim-dir", str(self.root), "--out", str(self.out), "--verify"])
        self.assertEqual(list(self.out.iterdir()), [self.out / self.src.name])
        with wave.open(str(self.out / self.src.name)) as f:
            self.assertEqual(f.getparams()[:4], (2, 2, 48000, 4800))
