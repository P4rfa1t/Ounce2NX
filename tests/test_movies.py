"""Movie discovery, scheduling, cache and progress regressions."""

from contextlib import redirect_stderr, redirect_stdout
import hashlib
from io import StringIO
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch


REPO = Path(__file__).resolve().parents[1]
for folder in ("tools/host", "tools/engine"):
    sys.path.insert(0, str(REPO / folder))

import o2n_engine as engine
import o2n_movies as movies


INFO = {"video": {"index": 0, "width": 1920, "height": 1080, "r_frame_rate": "60/1"},
        "duration": 10.0, "audio": []}
META = ({0: 600, 1: 400}, ["0.000000"], INFO)
WEBM = movies.EBML + b"\x80" + movies.SEGMENT + b"\x01" + b"\0" * 7


def webm(payload):
    return WEBM[:-8] + (len(payload) | (1 << 56)).to_bytes(8, "big") + payload


class MovieTests(unittest.TestCase):
    def setUp(self):
        tree = tempfile.TemporaryDirectory()
        self.addCleanup(tree.cleanup)
        self.root = Path(tree.name)
        self.romfs = self.root / "romfs"
        self.work = self.root / "work"
        for directory in (self.romfs, self.work, *(self.work / d for d in ("enc", "src", "verified"))):
            directory.mkdir()
        self.out = StringIO()
        output = redirect_stdout(self.out)
        output.__enter__()
        self.addCleanup(output.__exit__, None, None, None)

    def options(self, size=(1280, 720), fps=0, speed=2):
        return SimpleNamespace(romfs=self.romfs, work=self.work, max=size, fps=fps, crf=30, speed=speed,
                               max_rate=None, hwdec="none", remote=None, threads=4, jobs=2)

    def movie(self, name="clip", data=WEBM + bytes(512)):
        (self.romfs / name).write_bytes(data)
        return movies.Movie(name, name, len(data), 0, len(data), info=INFO.copy())

    def scan(self, nros=()):
        found, cache = movies.scan_movies(self.romfs, nros, self.work)
        movies.save_scan(self.work, cache)
        return found

    def test_magic_scan_cache_and_file_tree_invalidation(self):
        sub = self.romfs / "nested"
        sub.mkdir()
        (self.romfs / "looks-like.webm").write_bytes(b"neither EBML nor CRA")
        path = sub / "extensionless"
        path.write_bytes(movies.EBML)
        self.assertEqual([m.path for m in self.scan()], ["nested/extensionless"])
        with patch.object(movies, "sniff_batch", side_effect=AssertionError("warm scan opened a file")):
            self.assertEqual([m.path for m in self.scan()], ["nested/extensionless"])
        # Editing a loose file in place does not have to update the directory mtime.
        directory_time = sub.stat().st_mtime_ns
        previous = path.stat().st_mtime_ns
        path.write_bytes(b"junk")
        os.utime(path, ns=(previous, previous + 2_000_000_000))
        os.utime(sub, ns=(directory_time, directory_time))
        self.assertEqual(self.scan(), [])
        (sub / "added").write_bytes(movies.EBML)
        self.assertEqual([m.path for m in self.scan()], ["nested/added"])
        (sub / "added").unlink()
        path.unlink()
        sub.rmdir()
        self.assertEqual(self.scan(), [])
        reports = [json.loads(line.partition("progress ")[2]) for line in self.out.getvalue().splitlines()]
        self.assertIn((2, "files"), [(p["done"], p["unit_key"]) for p in reports])

    def test_cra_discovery_invalidates_when_nro_changes(self):
        name, offset = "movie", 16
        plain = movies.EBML.ljust(16, b"\0")
        raw = movies.o2n_cra.scramble(name, plain)
        (self.romfs / "archive").write_bytes(movies.o2n_cra.MAGIC.ljust(offset, b"\0") + raw)
        nro = self.root / "module.nro"
        nro.write_bytes(b"first module")
        index = Mock()
        index.files.return_value = [(1, name, len(raw), offset, 0)]
        with patch.object(movies.o2n_cra, "Index", return_value=index) as open_index:
            self.assertEqual([m.path for m in self.scan([nro])], ["archive#movie"])
            self.assertEqual([m.path for m in self.scan([nro])], ["archive#movie"])
            open_index.assert_called_once()
            nro.write_bytes(b"replacement module")
            index.files.return_value = []
            with redirect_stderr(StringIO()):
                self.assertEqual(self.scan([nro]), [])
            self.assertEqual(open_index.call_count, 2)

    def test_cra_extraction_and_overlay_keep_archive_checksum(self):
        plain = WEBM.ljust(512, b"\0")
        name, offset = "clip", 16
        old = movies.o2n_cra.scramble(name, plain)
        _, checksum = movies.o2n_cra.unscramble(name, old)
        entry = (1, name, len(plain), offset, ((checksum >> 32) ^ checksum) & 0xffffffff)
        (self.romfs / "archive").write_bytes(movies.o2n_cra.MAGIC.ljust(offset, b"\0") + old)
        clip = movies.Movie("archive#clip", "archive", offset + len(old), offset, len(plain), entry, INFO)
        a = self.options()
        job, = movies.prepare_encodes(a, [clip])
        self.assertEqual(Path(job.src).read_bytes(), plain)
        with patch.object(movies.o2n_cra, "read", side_effect=AssertionError("warm re-extraction")):
            warm, = movies.prepare_encodes(a, [clip])
            self.assertEqual(warm.src, job.src)
        Path(job.dst).write_bytes(WEBM)
        spool = self.work / "cra.range"
        with patch.object(movies, "packets", return_value=META):
            overlay, = movies.build_ranges(a, job, [spool])
        merged = spool.read_bytes() + old[overlay["size"]:]
        patched, patched_sum = movies.o2n_cra.unscramble(name, merged)
        self.assertEqual(overlay["offset"], offset)
        self.assertEqual(patched_sum, checksum)
        self.assertEqual(patched[:4], movies.EBML)
        self.assertEqual(patched[len(WEBM)], movies.VOID)

    def test_only_filters_before_parallel_header_probe_and_preserves_headers(self):
        for name in ("a", "b", "ignored"):
            (self.romfs / name).write_bytes(movies.EBML + name.encode())
        found, cache = movies.scan_movies(self.romfs, (), self.work)
        barrier = threading.Barrier(2, timeout=5)

        def header(path):
            barrier.wait()
            self.assertIn(Path(path).read_bytes()[4:], (b"a", b"b"))
            return INFO

        with patch.object(movies, "probe", side_effect=header) as probe:
            selected = movies.probe_candidates(self.romfs, self.work, found, ["a", "b"])
            self.assertEqual([m.path for m in selected], ["a", "b"])
            self.assertEqual(len({call.args[0] for call in probe.call_args_list}), 2)
        movies.save_scan(self.work, cache)
        found = self.scan()
        with patch.object(movies, "head_info", return_value=INFO) as head:
            movies.probe_candidates(self.romfs, self.work, found, [])
            self.assertEqual(head.call_args.args[1].path, "ignored")
            head.assert_called_once()
        cra = movies.Movie("container#inside", "container", 64, 16, 48, info=INFO)
        self.assertEqual(movies.probe_candidates(self.romfs, self.work, [cra], ["inside"]), [cra])

    def test_variants_survive_size_fps_and_same_size_source_changes(self):
        clip = self.movie(data=webm(b"first!".ljust(512, b"\0")))

        def ffmpeg(cmd, update):
            self.assertEqual(cmd[cmd.index("-cpu-used") + 1], "2")
            self.assertEqual(cmd[cmd.index("-progress") + 1], "pipe:1")
            update(5)
            Path(cmd[-1]).write_bytes(WEBM)

        with patch.object(movies, "packets", return_value=META) as packets, \
                patch.object(movies, "run_progress", side_effect=ffmpeg) as encoder:
            paths = []
            for opts in (self.options(), self.options((960, 540)), self.options(fps=30), self.options()):
                jobs = movies.prepare_encodes(opts, [clip])
                movies.run_encodes(opts, jobs)
                paths.append(jobs[0].dst)
            self.assertEqual(len(set(paths)), 3)
            self.assertEqual(paths[0], paths[-1])
            self.assertEqual(encoder.call_count, 3)
            self.assertEqual(packets.call_count, 3)
            updated = webm(b"second".ljust(512, b"\0"))
            self.movie(data=updated)
            opts = self.options()
            jobs = movies.prepare_encodes(opts, [clip])
            self.assertEqual(jobs[0].digest, hashlib.sha256(updated).hexdigest())
            self.assertNotIn(jobs[0].dst, paths)
            movies.run_encodes(opts, jobs)
            self.assertEqual(encoder.call_count, 4)
            self.assertTrue(all(Path(path).is_file() for path in paths))

    def test_speed_variants_are_preserved_and_reused(self):
        clip = self.movie()

        def ffmpeg(cmd, _update):
            speed = cmd[cmd.index("-cpu-used") + 1]
            Path(cmd[-1]).write_bytes(webm(speed.encode()))

        variants = {}
        with patch.object(movies, "packets", return_value=META), \
                patch.object(movies, "run_progress", side_effect=ffmpeg) as encoder:
            for speed in (2, 3, 4, 2):
                opts = self.options(speed=speed)
                job, = movies.prepare_encodes(opts, [clip])
                movies.run_encodes(opts, [job])
                self.assertEqual(job.dst, variants.setdefault(speed, job.dst))
            self.assertEqual(encoder.call_count, 3)
        self.assertEqual(len(set(variants.values())), 3)
        for speed, path in variants.items():
            self.assertEqual(Path(path).read_bytes(), webm(str(speed).encode()))

    def test_engine_loads_persisted_movie_speed_with_frontend_precedence(self):
        (self.root / ".env").write_text("O2N_MOVIE_SPEED=3\n", encoding="utf-8")
        for override, expected in (({}, 3), ({"O2N_MOVIE_SPEED": "4"}, 4)):
            with self.subTest(override=override), patch.dict(os.environ, override, clear=True), \
                    patch.object(engine, "FROM_ENV_FILE", set()):
                engine.load_env_file(self.root)
                self.assertEqual(engine.movie_speed(), expected)

    def test_failed_encode_leaves_no_cache_hit_or_partial_file(self):
        opts = self.options()
        job, = movies.prepare_encodes(opts, [self.movie()])

        def fail(cmd, _update):
            Path(cmd[-1]).write_bytes(b"partial output")
            raise movies.Error("encoder stopped")

        with patch.object(movies, "packets", return_value=META), \
                patch.object(movies, "run_progress", side_effect=fail):
            with self.assertRaisesRegex(movies.Error, "encoder stopped"):
                movies.encode(opts, job, Mock())
        self.assertEqual(list((self.work / "enc").iterdir()), [])

    def test_fit_check_matches_fill_at_exact_slot_boundary(self):
        for delta in (-1, 0, 1):
            with self.subTest(delta=delta):
                slot = 512
                encoded = webm(bytes(movies.max_fit_bytes(slot) - len(WEBM) + delta))
                path = self.work / "boundary.webm"
                path.write_bytes(encoded)
                if delta > 0:
                    with self.assertRaises(movies.FitError):
                        movies.check_encode_fit(path, slot)
                    with self.assertRaises(movies.FitError):
                        movies.fill_to(encoded, slot, movies.OVERLAY_BLOCK)
                else:
                    movies.check_encode_fit(path, slot)
                    prefix = movies.fill_to(encoded, slot, movies.OVERLAY_BLOCK)
                    self.assertLessEqual(len(prefix), slot)
        path.write_bytes(WEBM + b"trailing bytes")
        with self.assertRaisesRegex(movies.Error, "bytes after the Segment"):
            movies.check_encode_fit(path, 512)

    def test_movie_tools_use_explicit_paths_and_probe_audio_bytes(self):
        ffmpeg = "C:/movie tools/ffmpeg.exe"
        ffprobe = "C:/movie tools/ffprobe.exe"
        compact = "\n".join((
            "packet|stream_index=0|pts_time=0.000000|size=120|flags=K__",
            "packet|stream_index=1|size=64", "packet|stream_index=1|size=96",
            "stream|index=0|codec_type=video", "stream|index=1|codec_type=audio",
            "format|duration=1.00",
        ))
        header = json.dumps({"streams": [dict(INFO["video"], codec_type="video")]})
        with patch.dict(os.environ, {"O2N_FFMPEG": ffmpeg, "O2N_FFPROBE": ffprobe}), \
                patch.object(movies, "run", side_effect=(header, compact)) as run:
            movies.probe("source.webm")
            counts, keys, info = movies.packets("source.webm")
            cmd, _ = movies.ffmpeg_args(self.options(), INFO, keys, "source.webm", "out.webm")
        self.assertEqual([call.args[0][0] for call in run.call_args_list], [ffprobe, ffprobe])
        self.assertEqual(cmd[0], ffmpeg)
        self.assertEqual(counts, {0: 1, 1: 2})
        self.assertEqual(info["audio_bytes"], 160)

    def test_oversized_cache_entry_is_replaced_by_fitted_encode(self):
        a = self.options(speed=4)
        clip = self.movie()
        job, = movies.prepare_encodes(a, [clip])
        oversized, fitted = webm(bytes(clip.size)), webm(bytes(96))
        Path(job.dst).write_bytes(oversized)
        log = StringIO()
        attempts = iter((oversized, fitted))

        def ffmpeg(cmd, _update):
            Path(cmd[-1]).write_bytes(next(attempts))

        with patch.object(movies, "packets", return_value=META), \
                patch.object(movies, "run_progress", side_effect=ffmpeg) as run, redirect_stderr(log):
            movies.run_encodes(a, [job])
        self.assertEqual(run.call_count, 2)
        self.assertIn("%s: the new movie (%d bytes)" % (clip.path, len(oversized)), log.getvalue())
        self.assertIn("Retrying with tighter fit settings", log.getvalue())
        self.assertEqual(Path(job.dst).read_bytes(), fitted)
        self.assertEqual(movies.load_json(job.dst + ".json")["sha256"], hashlib.sha256(fitted).hexdigest())

    def test_fit_fallback_steps_down_and_reuses_verified_encode(self):
        clip = self.movie(data=webm(bytes(100_000)))
        a = self.options(fps=30, speed=4)
        job, = movies.prepare_encodes(a, [clip])
        oversized, fitted = webm(bytes(clip.size)), webm(bytes(256))
        attempts = iter((oversized, oversized, oversized, fitted))
        metadata = (META[0], META[1], dict(INFO, audio_bytes=10_000))

        def ffmpeg(cmd, _update):
            Path(cmd[-1]).write_bytes(next(attempts))

        with patch.object(movies, "packets", return_value=metadata), \
                patch.object(movies, "run_progress", side_effect=ffmpeg) as run, redirect_stderr(StringIO()):
            movies.run_encodes(a, [job])
            warm, = movies.prepare_encodes(a, [clip])
            self.assertEqual(warm.dst, job.dst)
            movies.run_encodes(a, [warm])
        self.assertEqual(run.call_count, 4)
        for call in run.call_args_list:
            cmd = call.args[0]
            self.assertEqual(cmd[cmd.index("-c:a") + 1], "copy")
            self.assertIn("fps=30,", cmd[cmd.index("-vf") + 1])
            self.assertEqual(cmd[cmd.index("-force_key_frames") + 1], "0.000000")
        fallback = run.call_args.args[0]
        self.assertIn("scale=960:540", fallback[fallback.index("-vf") + 1])
        self.assertEqual(fallback[fallback.index("-cpu-used") + 1], "2")
        self.assertEqual(fallback[fallback.index("-crf") + 1], "44")
        self.assertEqual(fallback[fallback.index("-b:v") + 1], "64k")
        self.assertEqual(fallback[fallback.index("-maxrate") + 1], "64k")
        self.assertEqual(fallback[fallback.index("-bufsize") + 1], "128k")
        self.assertEqual(Path(job.dst).read_bytes(), fitted)
        movies.fill_to(fitted, clip.size, movies.OVERLAY_BLOCK)

    def test_unfittable_clip_names_clip_and_sizes_without_publishing(self):
        a = self.options()
        clip = self.movie("unfittable.webm")
        job, = movies.prepare_encodes(a, [clip])
        oversized = webm(bytes(clip.size))

        def ffmpeg(cmd, _update):
            Path(cmd[-1]).write_bytes(oversized)

        with patch.object(movies, "packets", return_value=META), \
                patch.object(movies, "run_progress", side_effect=ffmpeg) as run, redirect_stderr(StringIO()):
            with self.assertRaisesRegex(movies.Error, r"unfittable\.webm.*%d bytes.*%d bytes" %
                                        (len(oversized), clip.size)):
                movies.run_encodes(a, [job])
        self.assertEqual(run.call_count, 7)
        self.assertEqual(list((self.work / "enc").iterdir()), [])
        Path(job.dst).write_bytes(oversized)
        with self.assertRaisesRegex(movies.Error, r"unfittable\.webm.*%d bytes.*%d bytes" %
                                    (len(oversized), clip.size)):
            movies.build_ranges(a, job, [self.work / "unused.range"])

    def test_lpt_schedule_uses_duration_and_falls_back_to_size(self):
        inputs = [movies.Movie(name, name, size, 0, size, info={"duration": duration})
                  for name, size, duration in (("short", 100, 2), ("long", 20, 8), ("unknown", 300, 0),
                                               ("long-large", 200, 8))]
        self.assertEqual([m.path for m, _ in movies.movie_schedule(inputs)],
                         ["unknown", "long-large", "long", "short"])
        for m in inputs:
            m.info["duration"] = 0
        self.assertEqual([m.path for m, _ in movies.movie_schedule(inputs)],
                         ["unknown", "long-large", "short", "long"])

    def test_validation_reuses_encode_metadata_and_verified_result(self):
        a = self.options()
        clips = [self.movie(), self.movie("copy")]
        job, = movies.prepare_encodes(a, clips)
        spools = [self.work / "one.range", self.work / "two.range"]

        def ffmpeg(cmd, _update):
            Path(cmd[-1]).write_bytes(WEBM)

        with patch.object(movies, "packets", return_value=META) as packets, \
                patch.object(movies, "run_progress", side_effect=ffmpeg):
            movies.run_encodes(a, [job])
            ranges = movies.build_ranges(a, job, spools)
            self.assertEqual(packets.call_count, 2)
            self.assertEqual(packets.call_args_list[0].args, (job.src,))
            self.assertNotEqual(packets.call_args_list[1].args, (job.src,))
            self.assertTrue(all("data" not in r and Path(r["spool"]).is_file() for r in ranges))
            warm, = movies.prepare_encodes(a, clips)
            self.assertEqual(movies.build_ranges(a, warm, spools), ranges)
            self.assertEqual(packets.call_count, 2)
            with patch.object(movies, "VALIDATION_SCHEMA", movies.VALIDATION_SCHEMA + 1):
                movies.build_ranges(a, warm, spools)
            self.assertEqual(packets.call_count, 4)

    def test_pack_256_ranges_and_reject_257_before_replacing_pack(self):
        out = self.work / "movies.pack"
        spool = self.work / "range"
        spool.write_bytes(b"range")
        template = {"file_size": 64, "offset": 0, "size": 5, "spool": spool, "check": 42}
        ranges = [dict(template, path="movie-%03d" % i) for i in reversed(range(256))]
        movies.write_pack(out, ranges)
        data = out.read_bytes()
        self.assertEqual(struct.unpack_from("<II", data, 8), (256, movies.ENTRY))
        self.assertTrue(data[movies.HEADER:].startswith(b"movie-000\0"))
        first = struct.unpack_from("<QQQQQ", data, movies.HEADER + 0x100)
        self.assertEqual(data[first[3]:first[3] + first[2]], b"range")
        with self.assertRaisesRegex(movies.Error, r"257 .*limit of 256"):
            movies.write_pack(out, ranges + [dict(template, path="extra")])
        self.assertEqual(out.read_bytes(), data)

    def test_webm_cli_defaults_to_30_and_rejects_higher_rates(self):
        video = dict(INFO["video"], width=640, height=360)
        movie = self.movie()
        movie.info = dict(INFO, video=video)
        base = ["o2n_movies", str(self.romfs), str(self.work), "--list"]
        with patch.object(movies, "scan_movies", return_value=([movie], {"dirs": {}})), \
                patch.object(movies, "probe_candidates", return_value=[movie]), \
                patch.object(movies, "save_scan"), patch.object(sys, "argv", base):
            self.assertEqual(movies.main(), 0)
            self.assertIn("1 larger than 1280x720 or faster than 30 fps", self.out.getvalue())
        for rate in ("0", "60"):
            with patch.object(sys, "argv", base + ["--fps", rate]), \
                    patch.object(movies, "scan_movies") as scan, redirect_stderr(StringIO()):
                with self.assertRaises(SystemExit) as error:
                    movies.main()
                self.assertEqual(error.exception.code, 2)
                scan.assert_not_called()

    def test_cli_rejects_limit_before_extracting(self):
        mock_movies = [movies.Movie(str(i), str(i), 256, 0, 256, info=INFO) for i in range(257)]
        with patch.object(sys, "argv", ["o2n_movies", str(self.romfs), str(self.work)]), \
                patch.object(movies, "scan_movies", return_value=(mock_movies, {"dirs": {}})), \
                patch.object(movies, "prepare_encodes") as prepare:
            with self.assertRaisesRegex(movies.Error, "257 .*limit of 256"):
                movies.main()
            prepare.assert_not_called()

    def test_remote_source_is_reused_only_with_matching_hash(self):
        a = self.options()
        a.remote, a.remote_dir = "encoder", "scratch"
        job, = movies.prepare_encodes(a, [self.movie()])
        for have, upload in (("old digest", True), (job.digest, False)):
            def remote(cmd):
                if cmd[-1].startswith("sha256sum "):
                    return have + "  -\n"
                if cmd[:2] == ["scp", "-q"] and cmd[2].startswith("encoder:"):
                    Path(cmd[-1]).write_bytes(WEBM)
                return ""

            with self.subTest(upload=upload), patch.object(movies, "packets", return_value=META), \
                    patch.object(movies, "run", side_effect=remote) as run, \
                    patch.object(movies, "run_progress") as run_progress:
                movies.encode(a, job, Mock())
                uploads = [c for c in run.call_args_list if c.args[0][:3] == ["scp", "-q", job.src]]
                self.assertEqual(bool(uploads), upload)
                self.assertIn("-progress pipe:1", run_progress.call_args.args[0][-1])
                self.assertEqual(Path(job.dst).read_bytes(), WEBM)


class ProgressTests(unittest.TestCase):
    def test_ffmpeg_progress_units_preference_and_missing_timestamp(self):
        lines = """frame=2
out_time_ms=3000000
out_time_us=1250000
progress=continue
out_time_ms=2200000
progress=continue
out_time_us=N/A
progress=continue
out_time_us=-5000
progress=end"""
        self.assertEqual(list(movies.ffmpeg_progress(lines.splitlines())), [1.25, 2.2, 0.0])

    def test_eta_weights_duration_and_excludes_a_warm_encode(self):
        clip = movies.Movie("clip", "clip", 512, 0, 512)
        warm = movies.EncodeJob("a", "a", "a", 90, [clip])
        long = movies.EncodeJob("b", "b", "b", 40, [clip])
        short = movies.EncodeJob("c", "c", "c", 10, [clip])
        clock = Mock(return_value=0)
        with patch.object(movies, "progress") as emit:
            progress = movies.EncodeProgress([warm, long, short], [long, short], clock)
            self.assertEqual(emit.call_args.args, ("encoding", 1, 3))
            clock.return_value = 10
            progress.update(long, 0.5)
            clock.return_value = 15
            progress.update(short, 1.0, finished=True)
            self.assertEqual(emit.call_args.args, ("encoding", 2, 3))
            # 30 seconds of uncached footage encoded in 15 seconds, with 20 left.
            self.assertEqual(emit.call_args.kwargs["eta_sec"], 10)
            self.assertAlmostEqual(emit.call_args.kwargs["fraction"], 120 / 140)
            progress.update(long, 1.0, finished=True)
            self.assertEqual(emit.call_args.kwargs, {"fraction": 1.0})

    def test_engine_emits_movie_progress_json_and_ignores_non_progress_lines(self):
        out = StringIO()
        with patch.object(engine, "_OUT", out):
            self.assertTrue(engine.movie_progress_line(
                'o2n_movies: progress {"phase":"encoding","unit_key":"movies","done":1,'
                '"total":4,"fraction":0.5,"eta_sec":62,"task":"other"}'))
            self.assertFalse(engine.movie_progress_line("o2n_movies: progress malformed"))
            self.assertFalse(engine.movie_progress_line('o2n_movies: progress {"done":1}'))
            self.assertFalse(engine.movie_progress_line("o2n_movies: 5 WebM movies, 4 larger"))
        self.assertEqual(json.loads(out.getvalue()), {
            "t": "progress", "task": "movies", "phase": "encoding", "unit_key": "movies",
            "done": 1, "total": 4, "fraction": 0.5, "eta_sec": 62})

    def test_engine_forwards_structured_phases_without_inferred_duplicates(self):
        out = StringIO()
        phases = ("scanning", "probing", "extracting", "encoding", "packing")
        stdout = ["o2n_movies: progress " + json.dumps(dict(phase=phase, done=1, total=1))
                  for phase in phases]
        stdout.insert(2, "o2n_movies: 1 WebM movies, 0 larger than 1280x720")
        argv = Mock(return_value=SimpleNamespace(stdout=stdout, wait=lambda: 0))
        with patch.multiple(engine, _OUT=out, profile_dir=Mock(), pin_version=Mock(),
                            game_info=Mock(return_value={"loads_modules": False}),
                            dump_check=Mock(return_value=(True, "")), check_output=Mock(),
                            ffmpeg_check=Mock(return_value=("C:/tool folder/ffmpeg.exe",
                                                           "C:/tool folder/ffprobe.exe", None)),
                            job_dir=Mock(return_value="unused"),
                            movie_target=Mock(return_value="unused/movies.pack"),
                            dump_paths=Mock(return_value=("exefs", "romfs", "modules")),
                            version_local=Mock(return_value={"movie_pack": ""}),
                            read_keys=Mock(return_value=[{}]), movie_parallelism=Mock(return_value=(3, 4))), \
                patch.object(engine.os, "makedirs"), patch.object(engine.subprocess, "Popen", argv):
            for override, expected in (({}, "2"), ({"O2N_MOVIE_SPEED": "3"}, "3"),
                                       ({"O2N_MOVIE_SPEED": "4"}, "4"), ({"O2N_MOVIE_SPEED": "5"}, "2")):
                with self.subTest(override=override), patch.dict(os.environ, override, clear=True):
                    out.seek(0)
                    out.truncate()
                    result = engine.cmd_movies(["sample", "--hwaccel", "old-setting"])
                    self.assertEqual(result["movies"], 1)
                    self.assertEqual(result["count"], 0)
                    args = argv.call_args.args[0]
                    self.assertEqual(args[args.index("--jobs") + 1], "3")
                    self.assertEqual(args[args.index("--threads") + 1], "4")
                    self.assertEqual(args[args.index("--speed") + 1], expected)
                    self.assertEqual(args[args.index("--fps") + 1], "30")
                    self.assertNotIn("--hwaccel", args)
                    env = argv.call_args.kwargs["env"]
                    self.assertEqual(env["O2N_FFMPEG"], "C:/tool folder/ffmpeg.exe")
                    self.assertEqual(env["O2N_FFPROBE"], "C:/tool folder/ffprobe.exe")
                    events = [json.loads(line) for line in out.getvalue().splitlines()]
                    self.assertEqual([e["phase"] for e in events if e["t"] == "progress"],
                                     ["scanning", *phases])

    def test_engine_prefers_fatal_movie_error_over_earlier_cra_warning(self):
        for prefix in ("", "warning: "):
            warning = "o2n_movies: " + prefix + "archive.cra: a CRA archive and no module holds its file table"
            for marker in ("", "error: "):
                fatal = "clip.webm: the new movie (150 bytes) does not fit in the old one's 100 bytes"
                child = SimpleNamespace(stdout=[warning, "o2n_movies: " + marker + fatal], wait=lambda: 1)
                with self.subTest(prefix=prefix, marker=marker), \
                        patch.multiple(engine, _OUT=StringIO(), profile_dir=Mock(), pin_version=Mock(),
                                       game_info=Mock(return_value={"loads_modules": False}),
                                       dump_check=Mock(return_value=(True, "")), check_output=Mock(),
                                       ffmpeg_check=Mock(return_value=("ffmpeg", "ffprobe", None)),
                                       job_dir=Mock(return_value="unused"),
                                       movie_target=Mock(return_value="unused/movies.pack"),
                                       dump_paths=Mock(return_value=("exefs", "romfs", "modules")),
                                       read_keys=Mock(return_value=[{}])), \
                        patch.object(engine.os, "makedirs"), \
                        patch.object(engine.subprocess, "Popen", return_value=child):
                    with self.assertRaises(engine.Failure) as failure:
                        engine.cmd_movies(["sample"])
                    self.assertEqual(failure.exception.code, "movies_failed")
                    self.assertEqual(failure.exception.text, "Re-encoding stopped: " + fatal)

    def test_engine_movie_speed_default_and_validation(self):
        with patch.dict(os.environ, clear=True):
            self.assertEqual(engine.movie_speed(), 2)
            for value, expected in (("2", 2), (" 3 ", 3), ("4", 4), ("", 2), ("fast", 2),
                                    ("3.0", 2), ("03", 2), ("1", 2), ("5", 2)):
                with self.subTest(value=value):
                    os.environ["O2N_MOVIE_SPEED"] = value
                    self.assertEqual(engine.movie_speed(), expected)

    def test_engine_parallelism_respects_available_and_configured_threads(self):
        for available, configured, expected in ((4, "", (1, 4)), (6, "bad", (1, 6)), (8, "", (2, 4)),
                                                (12, "", (3, 4)), (32, "", (4, 4)), (32, "5", (1, 5)),
                                                (32, "12", (3, 4)), (8, "20", (2, 4))):
            with self.subTest(available=available, configured=configured), \
                    patch.object(engine.os, "process_cpu_count", return_value=available, create=True), \
                    patch.dict(os.environ, O2N_MOVIE_THREADS=configured):
                self.assertEqual(engine.movie_parallelism(), expected)


if __name__ == "__main__":
    unittest.main()
