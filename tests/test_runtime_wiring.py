"""Guard against silent wiring drops during upstream merges."""
import os
import pathlib
import re
import sys
import unittest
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
        self.assertIn("O2N_MOVIE_SPEED", engine_cpp)
        self.assertIn("movie_encoder", engine_cpp)
        self.assertIn("gui/settings/movie_speed", settings_tab)
        self.assertIn("--hwaccel", games_tab)

    def test_sdftp_ini_text_writes_all_tracked_profiles(self):
        games_dir = pathlib.Path(REPO) / "games"
        outputs = {}
        # Read tracked profiles directly, ignoring local dump paths and overrides.
        exists = os.path.exists
        with patch.object(sdftp.o2n_profile, "local_exefs", return_value=""), \
                patch("os.path.exists", side_effect=lambda p: os.path.basename(p) != "local.ini"
                      and exists(p)):
            for prof in sorted(games_dir.glob("*/profile.ini")):
                _, data = sdftp.ini_text(str(prof.parent))
                outputs[prof.parent.name] = data.decode("utf-8")
        card_768 = ("splatoon-raiders", "the-adventures-of-elliot-the-millennium-tales")
        for folder, ini in outputs.items():
            with self.subTest(folder=folder):
                if folder == "the-adventures-of-elliot-the-millennium-tales":
                    self.assertIn("zram_applet_mib = 96\n", ini)
                else:
                    self.assertNotIn("zram_applet_mib", ini)
                for line in ini.splitlines():
                    if line.startswith("memory_pack_card_mib = "):
                        expected = "768" if folder in card_768 else "512"
                        self.assertIn(line.split(" = ")[1], ("0", expected))
        for folder in ("orbitals", "fire-emblem-fortune-s-weave", "persona-3-reload", "pragmata"):
            self.assertIn("memory_pack_card_mib = 512\n", outputs[folder])
        for folder in card_768:
            self.assertIn("memory_pack_card_mib = 768\n", outputs[folder])
        self.assertIn("gpu_event_release = ordered\n", outputs["splatoon-raiders"])
        self.assertIn("gpu_mapped_buffers = on\n", outputs["pragmata"])

    def test_applet_zram_boot_and_pause_rollback(self):
        boot = read_repo("src/runtime/boot.c")
        self.assertIn("gi->menu_memory_n || gi->zram_applet_mib", boot)
        self.assertIn("o2n_zram_lend(gi->menu_memory, gi->menu_memory_n, gi->zram_applet_mib)", boot)
        zram = read_repo("src/runtime/zram.c")
        self.assertIn("o2n_zram_applet_setup(z, bytes)", zram)
        reclaim = read_repo("src/runtime/reclaim.c")
        unlock = reclaim.split("static void pause_game_unlock", 1)[1].split("\n}", 1)[0]
        self.assertLess(unlock.index("o2n_pause_unlock();"), unlock.index("if (game->cancelled)"))
        worker = reclaim.split("static void pause_worker", 1)[1].split("\n}", 1)[0]
        self.assertNotIn("o2n_pause_unlock", worker)
        self.assertIn("pause_pending()", reclaim)


if __name__ == "__main__":
    unittest.main()
