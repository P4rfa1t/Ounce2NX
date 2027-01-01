"""Guard against silent wiring drops during upstream merges."""
import contextlib
import io
import os
import pathlib
import re
import sys
import tempfile
import unittest
import runpy
from unittest.mock import patch

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if os.path.join(REPO, "scripts") not in sys.path:
    sys.path.insert(0, os.path.join(REPO, "scripts"))
import sdftp


def read_repo(rel):
    with open(os.path.join(REPO, rel), encoding="utf-8") as f:
        return f.read()


class TestRuntimeWiring(unittest.TestCase):
    def test_shader_skip_write_ini(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            folder = pathlib.Path(tmp)
            (folder / "profile.ini").write_text("name = Test\nfolder = sample\ntitle_id = 1\n",
                                               encoding="utf-8")
            patches = folder / "patches"
            patches.mkdir()
            profile = patches / "43-blur.ini"
            options = "option = blur:fast on Fast\noption = blur:off off Off\n"
            profile.write_text(options + "shader_skip = @blur:off ABCDEF0123456789 velocity\n"
                               "shader_skip = 0000000000000001 # optional comment\n", encoding="utf-8")
            output = folder / "output" / "game.ini"
            sdftp.cmd_write_ini(None, [str(folder), str(output)])
            data = output.read_bytes()
            self.assertLess(data.index(b"option = blur:off off Off\n"), data.index(b"shader_skip ="))
            self.assertEqual([line for line in data.splitlines() if line.startswith(b"shader_skip =")],
                             [b"shader_skip = @blur:off ABCDEF0123456789 velocity",
                              b"shader_skip = 0000000000000001"])

            for lines, message in (
                ("shader_skip = @blur:unknown 0000000000000001\n", "undeclared option"),
                ("shader_skip = 0000000000000000\n", "nonzero 16-digit hex key"),
                ("shader_skip = 0000000000000001\n" * (sdftp.SHADER_SKIP_MAX + 1), "at most 64"),
            ):
                with self.subTest(message=message):
                    profile.write_text(options + lines, encoding="utf-8")
                    with contextlib.redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit):
                        sdftp.cmd_write_ini(None, [str(folder), str(output)])
                    self.assertIn(message, err.getvalue())
                    self.assertEqual(output.read_bytes(), data)

    def test_shader_skip_replay_wiring(self):
        source = read_repo("src/runtime/nvn_dk.c")
        self.assertIn("o2n_nvn_set_shader_replay(&cfg->shader_replay)", read_repo("src/runtime/boot.c"))
        hook = source.split("static bool shader_skip_draw(", 1)[1].split("\n}", 1)[0]
        for guard in ("rs->pending_queries", "rs->cond_mode", "g_shader_skip_xfb[q->index]",
                      "RX_DD", "RX_FR", "g_black_capture", "o2n_fg_ui_now()", "o2n_fg_ui_peek()"):
            self.assertIn(guard, hook)
        self.assertIn("o2n_gpu_shader_skip(g_shader_skip_table, vs, ps)", hook)
        self.assertIn("stage_shader(rs, DkStage_Vertex)", hook)
        self.assertIn("stage_shader(rs, DkStage_Fragment)", hook)
        replay = source.split("void replay_rec(", 1)[1].split("\n}", 1)[0]
        self.assertIn("kind == U_XFB_BEGIN || kind == U_XFB_RESUME || kind == U_XFB_END", replay)
        before_draw = replay.index("dd_is_draw(op) && shader_skip_draw(q, rx, op, pl)")
        for cmd in ("dkCmdBufDraw(", "dkCmdBufDrawIndexed(", "dkCmdBufDrawIndirect(",
                    "dkCmdBufDrawIndexedIndirect(", "draw_count_gpu("):
            self.assertLess(before_draw, replay.index(cmd))
        self.assertIn("!o2n_gpu_shader_skip(g_shader_skip_table, vs->key, fs->key)", source)
        self.assertIn("shader_skip_draws=%lu", source)

    def test_p3r_memory_hook_defaults(self):
        profile = read_repo("games/persona-3-reload/versions/262144/version.ini")
        for key in ("page_cache", "collect_calm"):
            self.assertEqual(re.findall(rf"(?m)^{key} *= *(.*)$", profile), ["off"])
        boot = read_repo("src/runtime/boot.c")
        self.assertNotIn("o2n_page_cache", boot)
        self.assertNotIn("g_o2n_calm.page_body", boot)
        self.assertIn("(uintptr_t)o2n_collect_try", boot)

    def test_mixed_pool_address_recovery(self):
        source = read_repo("src/runtime/nvn_dk.c")
        mixed = source.split("static uint32_t mixed_pool_address(", 1)[1].split("\n}", 1)[0]
        self.assertIn("rc = mixed_pool_address(c, h, &failure);", source)
        self.assertIn("failure->need = o2n_nvn_uncommitted(addr, size)", mixed)
        self.assertIn("failure->available = pool_address_free()", mixed)
        self.assertIn("pool_address_physical(h)", mixed)
        self.assertLess(mixed.index("pool_retry_backing(h, failure, wait)"), mixed.index("range_get("))
        self.assertIn("range_reclaim_until(addr, size, true, true, deadline)", mixed)
        self.assertIn("h->serial != serial", mixed)
        self.assertIn("range_covers(e, 0, h->size, 1) && !e->disp_only", mixed)

    def test_surface_options_and_counters(self):
        self.assertEqual(sdftp.SHADER_SWAP_MAX, 2048)
        choices = dict(sdftp.CHOICE_KEYS)["gpu_own_compression"]
        self.assertEqual(tuple(choices), tuple(map(str, range(129))))
        self.assertIn("gi->gpu_own_compression", read_repo("src/runtime/boot.c"))
        dk = read_repo("src/runtime/nvn_dk.c")
        for token in ("own_image(slot", "own_drop(h)", "own_budget_skip=", "in_place=",
                      "g_own[i].retire_submit <= g_completed_submit", "o2n_fast_stats()",
                      "fastload: unlock=", "o2n_nvn_barrier_redundant(&previous"):
            self.assertIn(token, dk)
        tracker = dk.split("if (g_barrier_elide && ring->barrier_state.valid", 1)[1]
        self.assertNotIn("ring->fault_on", tracker.split("work_since_barrier |=", 1)[0])
        self.assertIn("!compressed && bl_cpu_read", read_repo("src/runtime/nvn.c"))
        self.assertIn("converted on first address use", read_repo("src/runtime/nvn_selftest.c"))

    def test_boot_calls_fork_setup_hooks(self):
        boot = read_repo("src/runtime/boot.c")
        required = [
            "o2n_nvn_set_channel_entries",
            "o2n_nvn_set_queue_memory",
            "o2n_nvn_set_ring_spill",
            "o2n_nvn_set_pool_share_kib",
            "o2n_nvn_set_tex_bind_convert",
            "o2n_nvn_set_push_buffer_rows",
            "o2n_nvn_set_bc5_block_views",
            "o2n_nvn_set_shader_code_giveback",
            "o2n_reclaim_set_reserve_mib",
            "o2n_reclaim_pack_setup",
            "o2n_reclaim_card_setup",
            "o2n_zram_boot",
            "o2n_reclaim_card_stop",
        ]
        for fn in required:
            self.assertRegex(
                boot,
                r"\b" + re.escape(fn) + r"\s*\(",
                f"{fn}() must remain wired in src/runtime/boot.c",
            )

    def test_independent_gpu_cold_policy(self):
        boot = read_repo("src/runtime/boot.c")
        self.assertIn("o2n_nvn_gpu_cold_on(gi->gpu_cold);", boot)
        self.assertRegex(boot, r"o2n_commit_start\([^,]+, shift,\s*gi->lazy_alias, cfg->diagnostics\);")
        self.assertIn("bool alias_on = lazy && o2n_heap_alias_on();", boot)
        self.assertIn("o2n_nvn_gpu_pools_on(gi->gpu_cold || (gi->zram_pools && alias_on));", boot)
        nvn = read_repo("src/runtime/nvn_dk.c")
        self.assertIn("if (!g_gpu_cold_on || !o2n_gpu_span_valid", nvn)
        self.assertIn("candidate = g_gpu_cold_on && !blocked;", nvn)
        self.assertIn("if (g_gpu_cold_on && g_lifecycle_live", nvn)
        cold = read_repo("src/runtime/nvn_cold.inc")
        self.assertIn("return g_cold.want && g_gpu_cold_on;", cold)
        self.assertIn("o2n_gpu_cold_pressure(g_gpu_cold_on, left)", cold)
        self.assertNotIn("g_gpu_pools_on", cold)
        zram = read_repo("src/runtime/zram.c")
        self.assertEqual(zram.count("o2n_lzram_chunk_eligible(g_heap_requested, "
                                    "g_pools_requested && o2n_heap_alias_on()"), 2)

    def test_raw_spill_rate(self):
        boot = read_repo("src/runtime/boot.c")
        self.assertIn("o2n_config_raw_rate(cfg, gi, &raw_adaptive)", boot)
        self.assertIn("raw_spill_rate must be auto, 1, 2, 4 or 8", boot)
        runtime = read_repo("src/runtime/reclaim.c")
        self.assertIn(".sync_readers = &g_o2n_cardq.sync_readers", runtime)
        for key in ("raw_rate_mode", "raw_target_kib_s", "raw_admitted_kib_s", "raw_actual_kib_s",
                    "raw_kib_s", "raw_pending_limit", "raw_pending_peak", "raw_block_romfs",
                    "raw_block_read", "raw_block_write", "raw_block_pairs"):
            self.assertIn(key + "=", runtime)
        self.assertIn("raw_tier_windows=%lu/%lu/%lu/%lu", runtime)
        self.assertNotIn("window_quota / 8", read_repo("include/o2n/zram.h"))
        self.assertNotIn("o2n_raw_pending_limit(o2n_raw_quota", read_repo("src/common/zram_pool.c"))

    def test_zram_boot_starts_card_before_probing(self):
        reclaim = read_repo("src/runtime/reclaim.c")
        self.assertRegex(
            reclaim,
            r"(?ms)^bool o2n_zram_boot\(void\)\n\{"
            r"(?:(?!^\}).)*?\bo2n_reclaim_card_start\s*\(\s*\);"
            r"(?:(?!^\}).)*?\bg_probe_test\s*=",
        )

    def test_nvn_dk_updates_saltynx_on_normal_present(self):
        nvn_dk = read_repo("src/runtime/nvn_dk.c")
        self.assertIn("if (stall_ms)", nvn_dk)
        self.assertRegex(nvn_dk, r"if \(stall_ms\)\s*\{[^}]*\}\s*else\s*\{\s*shown_one\(\);")

    def test_sdftp_scene_regex_supports_display(self):
        sdftp = read_repo("scripts/sdftp.py")
        self.assertIn("handheld|docked|display", sdftp)

    def test_gui_preserves_movie_acceleration_settings(self):
        engine_cpp = read_repo("src/gui/engine.cpp")
        settings_tab = read_repo("src/gui/settings_tab.cpp")
        games_tab = read_repo("src/gui/games_tab.cpp")
        movies = read_repo("tools/host/o2n_movies.py")
        engine = runpy.run_path(os.path.join(REPO, "tools", "engine", "o2n_engine.py"))
        self.assertIn("O2N_MOVIE_SPEED", engine_cpp)
        self.assertIn("gui/settings/movie_speed", settings_tab)
        self.assertIn('setLocal(folder, "movie_size", movieSizes()[i])', games_tab)
        self.assertNotIn("--hwaccel", games_tab)
        self.assertNotIn('"movie_fps"', games_tab)
        self.assertNotIn("gui/settings/movie_encoder", settings_tab)
        for size in ("1280x720", "960x540", "640x360"):
            with self.subTest(size=size):
                self.assertIn(f'"{size}"', games_tab)
                self.assertEqual(engine["movie_options"]({"movie_size": size, "movie_fps": "original"}),
                                 {"size": size, "fps": "30"})
        self.assertIn('"-c:v", "libvpx-vp9"', movies)
        self.assertIn('ap.add_argument("--hwaccel"', movies)
        self.assertIn("choose_encoder(a.hwaccel, ffmpeg, a.crf)", movies)

    def test_title_inis_never_reads_local_profile(self):
        script = runpy.run_path(os.path.join(REPO, "scripts", "title-inis.py"))
        profile = str(pathlib.Path(REPO) / "games" / "pokopia")
        real_open = open
        real_exists = os.path.exists

        def guarded_open(path, *args, **kwargs):
            if isinstance(path, (str, os.PathLike)) and os.path.basename(path) == "local.ini":
                self.fail("public title patches must never open local.ini")
            return real_open(path, *args, **kwargs)

        # Pretend a local file exists even on clean checkouts.
        with patch("builtins.open", side_effect=guarded_open), \
                patch("os.path.exists", side_effect=lambda p: os.path.basename(p) == "local.ini"
                      or real_exists(p)):
            outputs = script["inis"](profile)
        self.assertEqual(len(outputs), len(sdftp.o2n_profile.versions(profile)))
        for data in outputs.values():
            self.assertNotIn(b"Handheld clocks from local.ini", data)

    def test_live_settings(self):
        profile = os.path.join(REPO, "games", "pokopia")
        with sdftp.o2n_profile.public_profiles():
            base = sdftp.profile_lines(profile)
            for key in ("live_model", "live_fg_budget"):
                self.assertIn(key, sdftp.SETTINGS_KEYS)
                for value in ("on", "off", "auto"):
                    line = f"{key} = {value}"
                    with self.subTest(line=line), patch.object(
                            sdftp, "profile_lines", return_value=base + [("test", line)]):
                        if value == "auto":
                            with self.assertRaises(SystemExit):
                                sdftp.ini_text(profile, dump=False)
                        else:
                            ini = sdftp.ini_text(profile, dump=False)[1].decode()
                            self.assertEqual(ini.count(line + "\n"), 1)

    def test_replay_settings(self):
        profile = os.path.join(REPO, "games", "persona-3-reload")
        a, b, c, d = [f"{i:016x}" for i in range(10, 14)]
        valid = ["gpu_2pass_blur = off", "gpu_unseen = on", f"shader_2pass = {a} {b} {c}",
                 f"shader_split = {d} " + " ".join([b, c] * 4), f"unseen_cover_ps = {a} {b}"]
        with sdftp.o2n_profile.public_profiles():
            base = sdftp.profile_lines(profile)
            with patch.object(sdftp, "profile_lines", return_value=base + [("test", v) for v in valid]):
                text = sdftp.ini_text(profile, dump=False)[1].decode()
                for line in valid:
                    self.assertEqual(text.count(line + "\n"), 1)

    def test_replay_validation(self):
        a, b, c = [f"{i:016x}" for i in range(10, 13)]

        def render(lines):
            with patch.object(sdftp, "profile_lines", return_value=[("test", v) for v in lines]):
                return sdftp.shader_replay_text("test")

        bad = [["gpu_unseen = yes"], ["gpu_2pass_blur = auto"],
               [f"shader_split = {a} " + " ".join([b] * 9)],
               [f"shader_2pass = {a} {b} {c}", f"shader_split = {a.upper()} {b} {c}"]]
        for key in ("shader_2pass", "shader_split", "unseen_cover_ps"):
            tail = b if key == "unseen_cover_ps" else f"{b} {c}"
            rows = [f"{key} = {i:016x} {tail}" for i in range(1, 18)]
            self.assertEqual(render(rows[:16]).count(key), 16)
            bad.extend([rows, [rows[0], rows[0]], [f"{key} = {a}"],
                        [f"{key} = {a} 0000000000000000"], [f"{key} = xyz {tail}"]])
        for lines in bad:
            with self.subTest(lines=lines), self.assertRaises(SystemExit):
                render(lines)

    def test_sdftp_ini_text_writes_all_tracked_profiles(self):
        games_dir = pathlib.Path(REPO) / "games"
        outputs = {}
        # Read tracked profiles directly, ignoring local dump paths and overrides.
        with sdftp.o2n_profile.public_profiles():
            for prof in sorted(games_dir.glob("*/profile.ini")):
                _, data = sdftp.ini_text(str(prof.parent), dump=False)
                outputs[prof.parent.name] = data.decode("utf-8")
        elliot = "the-adventures-of-elliot-the-millennium-tales"
        for folder, ini in outputs.items():
            with self.subTest(folder=folder):
                for key in ("menu_memory", "zram_applet_mib", "zram_parallel", "zalias_probe",
                            "hide_dlc_settings"):
                    self.assertNotIn(key + " =", ini)
                for line in ini.splitlines():
                    if line.startswith("memory_pack_card_mib = "):
                        expected = "768" if folder == elliot else "512"
                        self.assertIn(line.split(" = ")[1], ("0", expected))
        for folder in ("orbitals", "fire-emblem-fortune-s-weave", "persona-3-reload", "pragmata"):
            self.assertIn("memory_pack_card_mib = 512\n", outputs[folder])
        self.assertIn("memory_pack_card_mib = 768\n", outputs[elliot])
        self.assertIn("gpu_queue_scratch_kib = 32\n", outputs[elliot])
        for folder in ("pokopia", "bananza"):
            self.assertIn("lazy_alias = on\n", outputs[folder])
        self.assertIn("zram_pools = on\n", outputs["bananza"])
        for folder in ("fire-emblem-fortune-s-weave", "persona-3-reload", elliot):
            self.assertNotIn("lazy_alias = on\n", outputs[folder])
        self.assertIn("gpu_mapped_buffers = on\n", outputs["pragmata"])
        fe = outputs["fire-emblem-fortune-s-weave"]
        p3r = outputs["persona-3-reload"]
        profile = games_dir / "persona-3-reload"
        with sdftp.o2n_profile.public_profiles():
            for version in sdftp.o2n_profile.versions(str(profile)):
                with patch.dict(os.environ, {sdftp.o2n_profile.PIN_ENV: f"{profile.name}:{version}"}):
                    data = sdftp.ini_text(str(profile), dump=False)[1].decode()
                    for key in ("fast_unlock", "fast_unpack", "fast_unpack_format"):
                        self.assertEqual(data.count(key + " = "), int(version == 262144))
        for ini in (fe, p3r):
            self.assertEqual(ini.count("gpu_cut = early\n"), 1)
            self.assertEqual(ini.count("gpu_barrier_elide = on\n"), 1)
            self.assertEqual(ini.count("gpu_compression = on\n"), 1)
            self.assertEqual(ini.count("gpu_zcull_keep = on\n"), 1)
        self.assertIn("gpu_block_reuse = on\n", fe)
        self.assertNotIn("tiled_data =", fe)
        self.assertEqual(p3r.count("tiled_data = use\n"), 1)
        self.assertIn("dynamic_floor = 960x540\n", p3r)

    def test_removed_memory_settings_rejected(self):
        for key, value in (("menu_memory", "0 4096"), ("zram_applet_mib", "96")):
            lines = [("test line 1", f"{key} = {value}")]
            with self.subTest(key=key), patch.object(sdftp, "profile_lines", return_value=lines), \
                    patch("sys.stderr", new_callable=io.StringIO) as err:
                with self.assertRaises(SystemExit):
                    sdftp.read_profile("test")
                self.assertIn(f"test line 1: unknown memory setting {key}", err.getvalue())

    def test_pause_rollback(self):
        reclaim = read_repo("src/runtime/reclaim.c")
        # 85a7db2 replaced the asynchronous pause worker with a scoped,
        # synchronous pause. Preserve rollback of the exact captured prefix.
        pause = reclaim.split("static uint32_t pause_game", 1)[1].split("\n}", 1)[0]
        self.assertIn("game->n = 0;", pause)
        self.assertIn("game->stopped, &game->n", pause)
        resume = reclaim.split("static bool resume_game", 1)[1].split("\n}", 1)[0]
        self.assertIn("o2n_gate_resume_threads(game->stopped, game->n)", resume)
        pairs = re.findall(r"resume_game\(&game\)[^;]*;[^{}]*?o2n_pause_unlock\(\);", reclaim)
        publish = reclaim.split("uint64_t o2n_reclaim_lazy_publish", 1)[1].split("\n}", 1)[0]
        self.assertIn("alias || !pause_game(&game)", publish)
        self.assertRegex(publish, r"if \(!alias\) \{[^}]*resume_game\(&game\);\s*\}\s*o2n_pause_unlock\(\);")
        self.assertEqual(len(pairs) + 1, reclaim.count("pause_game(&game)"))


if __name__ == "__main__":
    unittest.main()
