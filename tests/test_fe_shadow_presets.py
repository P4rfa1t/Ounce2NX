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
    def test_async_compute_presets(self):
        notes = (PROFILE / "patches/27-ibl.ini").read_text(encoding="utf-8").splitlines()
        for line in notes:
            if line.startswith("note = "):
                self.assertLess(len(line.split(maxsplit=3)[3].encode("utf-8")), 96)
        rules = [tuple(line.split()[2:5]) for file in (PROFILE / "patches").glob("*.ini")
                 for line in file.read_text(encoding="utf-8").splitlines()
                 if line.startswith("shader_swap = ")]
        common = {
            "201664085efbfcce": "02cbd6d88b09486f",
            "ee2444c53652b5a0": "b9f2dc1e535a5ba7",
        }
        full = {**common, "8f207704e19fce85": "34c4435cbf2a21b7", "c683452aca957fc6": "475adac16f7e5c8a"}
        fast = {**common, "8f207704e19fce85": "8638fb9d63868053", "c683452aca957fc6": "f7bf2f0998258d66"}
        for preset, expected in (("full", full), ("fast", fast)):
            self.assertEqual({key: dest for opt, key, dest in rules
                              if opt == "@ibl:" + preset}, expected)
        self.assertEqual([(opt, dest) for opt, key, dest in rules
                          if key == "a0c632d8b5fa925b"],
                         [("@spcf:ultra", "d6c445dba06b432b"),
                          ("@spcf:noshadow", "d6c445dba06b432b")])
        self.assertFalse(any(key == "ff282a018acabdf9" for _, key, _ in rules))
        caps = dict(line.split() for line in (PROFILE / "maxregs.txt").read_text().splitlines()
                    if line and not line.startswith("#"))
        self.assertEqual(caps["b9f2dc1e535a5ba7"], "32")
        self.assertFalse(set(full) & caps.keys())

    def test_hotspot_option_mapping(self):
        rules = [tuple(line.split()[2:5]) for file in (PROFILE / "patches").glob("*.ini")
                 for line in file.read_text(encoding="utf-8").splitlines()
                 if line.startswith("shader_swap = ")]
        hotspots = {
            "@ao:off": {"b6726be4afc44691": "a34d4b953be8ce6c",
                        "c283b5dd97822fe2": "7ad618ae0df3f967"},
            "@gbuf:fast": {"4667d1ae128f4173": "f917801f9fbd4842",
                           "445a848a654aa02a": "21e36dd2890213f5",
                           "7da63118050d544d": "910472880e965eb3",
                           "442fa9b224505bfb": "92c8ebc4304bbc06",
                           "41b4df634989248b": "bac09c1dc7901d0f",
                           "52843aad17b9608c": "022819457eb526bf",
                           "6125d3ebdbf8ca8b": "005b097b5f5497d7",
                           "517a48c05d196125": "f1c44c84a4454766",
                           "205fa2418b443bb4": "e69a241d7a1083e7"},
            "@spcf:ultra": {"5743b0078253f3ed": "b4f373eb561cb373",
                            "57293ab4de10f6a9": "78705beae9eab308",
                            "d6b987ec001943e0": "2c8faf3582b66df6",
                            "a84dfa51840e36a2": "12db76705b66bf3d",
                            "4d34eaf797fbaa40": "0258d823e455b0f5",
                            "e496014da6497fad": "06ab9b120db3fa4c",
                            "fb29ebca76e7d905": "b51b535e5ca06fb3",
                            "d3ed7186284839cb": "7fc61c49fa15b302",
                            "ca7d120d3d11bacc": "5d249c0252d5d691",
                            "b5e78c44aefa26bc": "81169d92a0ac7f37",
                            "88d7f48d93663021": "1e2997e8684a7d44"},
            "@spcf:noshadow": {"88d7f48d93663021": "d590ecb810430d29"},
        }
        for opt, swaps in hotspots.items():
            self.assertEqual({src: dest for mode, src, dest in rules
                              if mode == opt and src in swaps}, swaps)
        self.assertEqual([(mode, src) for mode, src, _ in rules if src == "c283b5dd97822fe2"],
                         [("@ao:off", "c283b5dd97822fe2")])
        self.assertEqual([mode for mode, src, _ in rules if src == "205fa2418b443bb4"],
                         ["@gbuf:fast"])
        for key in ("4667d1ae128f4173", "445a848a654aa02a", *fe.GBUFFER_VERTEX):
            self.assertEqual([mode for mode, src, _ in rules if src == key], ["@gbuf:fast"])

    def test_forward_material_has_all_presets(self):
        key = "d3ed7186284839cb"
        rules = [line.split()[2:5] for file in (PROFILE / "patches").glob("*.ini")
                 for line in file.read_text(encoding="utf-8").splitlines()
                 if line.startswith("shader_swap = ")]
        centered = ["fast", "perf2"]
        expected = {"@spcf:" + name: "520b93e5dd8c6a12" for name in centered}
        expected.update({
            "@spcf:ultra": "7fc61c49fa15b302",
            "@spcf:noshadow": "ce72d70d61a8f08f",
        })
        self.assertCountEqual([(opt, dest) for opt, src, dest in rules if src == key],
                              expected.items())
        self.assertLessEqual(len(rules), 2048)

        def source(folder, src, digest):
            return "input" if src == key else None

        with patch.object(fe, "source", source), patch.object(fe, "forward", return_value="center"), \
                patch.object(fe, "ultra_forward", return_value="ultra"):
            variants = [(opt, text) for opt, src, text in fe.standard_variants(PROFILE) if src == key]
        self.assertCountEqual(variants, [("spcf:" + name, "center") for name in centered] +
                              [("spcf:ultra", "ultra")])
