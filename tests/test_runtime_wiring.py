"""Guard against silent wiring drops during upstream merges."""
import os
import pathlib
import re
import shutil
import sys
import tempfile
import unittest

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
        for prof in sorted(games_dir.glob("*/profile.ini")):
            src = prof.parent
            with tempfile.TemporaryDirectory() as td:
                dst = pathlib.Path(td) / src.name
                dst.mkdir()
                shutil.copy2(prof, dst / "profile.ini")
                if (src / "patches").is_dir():
                    shutil.copytree(src / "patches", dst / "patches")
                if (src / "versions").is_dir():
                    shutil.copytree(src / "versions", dst / "versions")
                _, data = sdftp.ini_text(str(dst))
                outputs[src.name] = data.decode("utf-8")
        self.assertIn("gpu_event_release = ordered\n", outputs["splatoon-raiders"])
        self.assertIn("gpu_mapped_buffers = on\n", outputs["pragmata"])


if __name__ == "__main__":
    unittest.main()
