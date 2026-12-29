"""Compatibility for the macOS default work directory."""

import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import o2n_profile


class MacWorkRootTests(unittest.TestCase):
    def test_defaults(self):
        current = "/example/Library/Ounce2NX/work"
        legacy = "/example/Library/Application Support/Ounce2NX/work"
        with patch.object(os, "name", "posix"), patch.object(sys, "platform", "darwin"), \
                patch.object(os.path, "expanduser", side_effect=lambda p: p.replace("~", "/example")), \
                patch.object(os.path, "exists") as exists, patch.object(os.path, "isdir") as isdir:
            for current_exists, legacy_exists, expected in (
                (False, False, current), (False, True, legacy),
                (True, False, current), (True, True, current),
            ):
                exists.side_effect = lambda p: p == current and current_exists
                isdir.side_effect = lambda p: p == legacy and legacy_exists
                self.assertEqual(o2n_profile.default_work_root(), expected)

    def test_explicit_work(self):
        explicit = os.path.abspath("custom-work")
        with patch.dict(os.environ, {"O2N_WORK": explicit}), \
                patch.object(sys, "platform", "darwin"), \
                patch.object(o2n_profile, "default_work_root") as default:
            self.assertEqual(o2n_profile.work_root(), explicit)
            default.assert_not_called()
