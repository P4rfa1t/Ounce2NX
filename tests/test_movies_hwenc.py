"""Exercise smoke probes and encode-time driver failure."""

from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/host"))
import o2n_movies as movies


class Encoders(unittest.TestCase):
    def test_auto_skips_broken_driver(self):
        with patch.object(movies, "run", side_effect=[
                "h264_nvenc h264_qsv", movies.Error("driver"), ""]) as run:
            self.assertEqual(movies.choose_encoder(), "h264_qsv")
            self.assertIn("-frames:v", run.call_args.args[0])
            self.assertIn("-global_quality", run.call_args.args[0])

    def test_timeout_missing_and_off(self):
        with patch.object(movies, "run", side_effect=["h264_amf",
                          subprocess.TimeoutExpired("ffmpeg", 15), OSError()]) as run:
            self.assertEqual(movies.choose_encoder("amf"), "libx264")
            self.assertEqual(movies.choose_encoder(), "libx264")
            self.assertEqual(movies.choose_encoder("off"), "libx264")
            self.assertEqual(run.call_count, 3)

    def test_retry_real_job(self):
        with tempfile.TemporaryDirectory() as tmp:
            dst = Path(tmp) / "out.mp4"
            args = SimpleNamespace(romfs="input", work=str(dst), max=(320, 240), fps=0,
                                   crf=24, max_rate=0, hwaccel="auto", audio="copy")
            info = {"video": {"width": 320, "height": 240, "codec_name": "h264",
                              "pix_fmt": "yuv420p"}}

            def encode(cmd):
                if "h264_nvenc" in cmd:
                    raise movies.Error("device lost")
                self.assertIn("libx264", cmd)
                self.assertIn("copy", cmd)
                self.assertIn("main", cmd)
                Path(cmd[-1]).write_bytes(b"done")

            with patch.object(movies, "probe", return_value=info), \
                    patch.object(movies, "choose_encoder", return_value="h264_nvenc"), \
                    patch.object(movies, "run", side_effect=encode):
                movies.transcode_h264(args)
            self.assertEqual(dst.read_bytes(), b"done")
