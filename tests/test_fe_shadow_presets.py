"""Exercise the profile without a game dump or generated shader text."""
import importlib.util
from pathlib import Path
import unittest
from unittest.mock import patch


PROFILE = Path(__file__).resolve().parents[1] / "games/fire-emblem-fortune-s-weave"
SPEC = importlib.util.spec_from_file_location("fe_shaders", PROFILE / "prepare_shaders.py")
fe = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fe)


class ShadowPresets(unittest.TestCase):
    def test_forward_material_has_all_presets(self):
        key = "d3ed7186284839cb"
        rules = [line.split()[2:5] for file in (PROFILE / "patches").glob("*.ini")
                 for line in file.read_text(encoding="utf-8").splitlines()
                 if line.startswith("shader_swap = ")]
        centered = ["fast", "sharp", "perf", "perf2"]
        expected = {"@spcf:" + name: "520b93e5dd8c6a12" for name in centered}
        expected["@spcf:ultra"] = "0373c82cc36cafc2"
        self.assertCountEqual([(opt, dest) for opt, src, dest in rules if src == key],
                              expected.items())
        self.assertLessEqual(len(rules), 400)

        def source(folder, src, digest):
            return "input" if src == key else None

        with patch.object(fe, "source", source), patch.object(fe, "forward", return_value="center"), \
                patch.object(fe, "ultra_forward", return_value="ultra"):
            variants = [(opt, text) for opt, src, text in fe.standard_variants(PROFILE) if src == key]
        self.assertCountEqual(variants, [("spcf:" + name, "center") for name in centered] +
                              [("spcf:ultra", "ultra")])
