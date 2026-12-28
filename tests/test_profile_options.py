"""Exercise option limits and the dynamic Settings keys that literal lookup checks miss."""

import contextlib
import io
import itertools
import json
from pathlib import Path
import re
import sys
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
ELLIOT = ROOT / "games" / "the-adventures-of-elliot-the-millennium-tales"
sys.path.insert(0, str(ROOT / "scripts"))
import sdftp


class ProfileOptions(unittest.TestCase):
    def test_capacity(self):
        lines = [("profile", f"option = test:{i:010d} off Test: {i}") for i in range(96)]
        with patch.object(sdftp, "profile_lines", return_value=lines):
            self.assertEqual(len(sdftp.read_patches(".")[0]), 96)
            lines.append(("profile", "option = extra off Extra"))
            with contextlib.redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit):
                sdftp.read_patches(".")
            self.assertIn("at most 96", err.getvalue())

    def test_elliot_patch_sites(self):
        options, patches = sdftp.read_patches(str(ELLIOT))
        enabled = {name for name, state, _ in (s.split(" ", 2) for s in options) if state == "on"}
        self.assertTrue({"dynres:50", "postfx:low", "shadows:low", "foliage:low",
                         "aa:fxaa_console", "up:catrom_sharp"} <= enabled)
        sites = {}
        for line in patches:
            words = line.split()
            condition = words.pop(0)[1:] if words[0].startswith("@") else ""
            module, offset = words[0].split("+")
            sites.setdefault((module, int(offset, 16)), []).append(condition)
        # Sharing an address is safe only for distinct choices of one group.
        for site, conditions in sites.items():
            for first, second in itertools.combinations(conditions, 2):
                self.assertIn(":", first, site)
                self.assertIn(":", second, site)
                self.assertNotEqual(first, second, site)
                self.assertEqual(first.split(":")[0], second.split(":")[0], site)

    def test_elliot_translations(self):
        options, _ = sdftp.read_patches(str(ELLIOT))
        _, notes, _ = sdftp.read_option_extras(str(ELLIOT), options)
        texts = dict(s.split(" ", 1) for s in notes)
        self.assertEqual(set(texts), {s.split()[0] for s in options})
        for locale in ("en-US", "zh-Hans"):
            path = ROOT / "src/settings/res/i18n" / locale / "o2n.json"
            catalog = json.loads(path.read_text(encoding="utf-8"))["opt"]
            for option in options:
                name, _, label = option.split(" ", 2)
                # settings_model.c falls back to the name for unsplit labels.
                group, value = label.split(": ", 1) if ": " in label else name.split(":")
                for kind, text in (("group", group), ("label", value), ("note", texts[name])):
                    key = re.sub("[^a-z0-9]+", "_", text.lower()).strip("_")
                    self.assertTrue(catalog[kind].get(key), (locale, name, kind, key))
