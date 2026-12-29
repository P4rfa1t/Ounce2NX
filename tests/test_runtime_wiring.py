"""Guard against silent wiring drops during upstream merges."""
import os
import pathlib
import re
import sys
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
        self.assertRegex(boot, r"o2n_commit_direct\(\);[\s\S]*?"
                              r"bool alias_on = lazy && o2n_heap_alias_on\(\);")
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

    def test_sdftp_ini_text_writes_all_tracked_profiles(self):
        games_dir = pathlib.Path(REPO) / "games"
        outputs = {}
        # Read tracked profiles directly, ignoring local dump paths and overrides.
        with sdftp.o2n_profile.public_profiles():
            for prof in sorted(games_dir.glob("*/profile.ini")):
                _, data = sdftp.ini_text(str(prof.parent), dump=False)
                outputs[prof.parent.name] = data.decode("utf-8")
        card_768 = ("splatoon-raiders", "the-adventures-of-elliot-the-millennium-tales")
        for folder, ini in outputs.items():
            with self.subTest(folder=folder):
                if folder == "the-adventures-of-elliot-the-millennium-tales":
                    self.assertIn("zram_applet_mib = 96\n", ini)
                else:
                    self.assertNotIn("zram_applet_mib", ini)
                for key in ("zram_parallel", "zalias_probe", "hide_dlc_settings"):
                    self.assertNotIn(key + " =", ini)
                for line in ini.splitlines():
                    if line.startswith("memory_pack_card_mib = "):
                        expected = "768" if folder in card_768 else "512"
                        self.assertIn(line.split(" = ")[1], ("0", expected))
        for folder in ("orbitals", "fire-emblem-fortune-s-weave", "persona-3-reload", "pragmata"):
            self.assertIn("memory_pack_card_mib = 512\n", outputs[folder])
        for folder in card_768:
            self.assertIn("memory_pack_card_mib = 768\n", outputs[folder])
        for folder in ("pokopia", "bananza"):
            self.assertIn("lazy_alias = on\n", outputs[folder])
        self.assertIn("zram_pools = on\n", outputs["bananza"])
        for folder in ("fire-emblem-fortune-s-weave", "persona-3-reload",
                       "the-adventures-of-elliot-the-millennium-tales"):
            self.assertNotIn("lazy_alias = on\n", outputs[folder])
        self.assertIn("gpu_event_release = ordered\n", outputs["splatoon-raiders"])
        self.assertIn("gpu_mapped_buffers = on\n", outputs["pragmata"])

    def test_applet_zram_boot_and_pause_rollback(self):
        boot = read_repo("src/runtime/boot.c")
        self.assertIn("gi->menu_memory_n || gi->zram_applet_mib", boot)
        self.assertIn("o2n_zram_lend(gi->menu_memory, gi->menu_memory_n, gi->zram_applet_mib)", boot)
        zram = read_repo("src/runtime/zram.c")
        self.assertIn("o2n_zram_applet_setup(z, base, bytes)", zram)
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
