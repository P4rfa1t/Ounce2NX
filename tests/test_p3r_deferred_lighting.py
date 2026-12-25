"""Check deferred lighting geometry sharing without game shader data."""

import importlib.util
from pathlib import Path
import struct
import unittest
from unittest.mock import patch


PROFILE = Path(__file__).resolve().parents[1] / "games/persona-3-reload"
SPEC = importlib.util.spec_from_file_location("p3r_shaders", PROFILE / "prepare_shaders.py")
prepare = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(prepare)


def fixture():
    lines = ["layout(binding = 0) uniform Test { float radius; };", "void main()", "{"]
    first = len(lines)
    bodies = []
    for model in range(1, 11):
        base = model * 10 + 100
        lines.extend([f"    if (temp_0 == {model})", "    {"])
        start = len(lines)
        lines.extend([
            f"        temp_{base} = temp_1 > 0.0;",
            f"        temp_{base + 1} = temp_2 * 2.0;",
            f"        temp_{base + 2} = 0.0;",
            f"        if (!(!temp_{base}))",
            "        {",
            f"            temp_{base + 3} = temp_{base + 1} + 1.0;",
            f"            if (!(temp_{base + 3} >= temp_3))",
            "            {",
            f"                temp_{base + 2} = temp_{base + 3} * temp_1;",
            "            }",
            "            else",
            "            {",
            f"                temp_{base + 2} = 1.0;",
            "            }",
            "        }",
            f"        temp_4 = temp_{base + 2};",
        ])
        bodies.append((start, len(lines)))
        lines.append("    }")
    last = len(lines)
    lines.extend(["    out_attr0.x = temp_4;", "}"])
    return lines, (first, last, 0, tuple(bodies))


class DeferredLightingTests(unittest.TestCase):
    def merge(self, lines, layout):
        baseline = prepare.digest(("\n".join(lines) + "\n").encode("utf-8"))
        with patch.dict(prepare.LIGHT_DISPATCH, {baseline: layout}):
            return prepare.merge_deferred_lighting(lines)

    def test_shared_geometry_is_deterministic_and_keeps_model_bodies(self):
        lines, layout = fixture()
        result = self.merge(lines, layout)
        self.assertEqual(result, self.merge(lines, layout))
        self.assertEqual(result[:3], lines[:3])
        self.assertEqual(result[-2:], lines[-2:])
        self.assertEqual(sum("if (!(!temp_" in line for line in result), 5)
        self.assertEqual(sum("temp_4 = temp_" in line for line in result), 10)
        self.assertIn("        if (temp_0 == 1 || temp_0 == 10 || temp_0 == 11)", result)

    def test_different_geometry_predicate_is_rejected(self):
        lines, layout = fixture()
        model_two = layout[3][1][0]
        lines[model_two] = lines[model_two].replace("temp_1 >", "temp_9 >")
        with self.assertRaisesRegex(ValueError, "Incompatible sphere-light geometry"):
            self.merge(lines, layout)

    def test_cross_model_temporary_dependency_is_rejected(self):
        lines, layout = fixture()
        model_two_end = layout[3][1][1]
        lines[model_two_end - 1] = "        temp_4 = temp_112;"
        with self.assertRaisesRegex(ValueError, "Incompatible sphere-light geometry"):
            self.merge(lines, layout)

    def test_dynamic_shadow_64_patch_bytes(self):
        path = PROFILE / "versions/262144/patches/17-dynamic-shadow.ini"
        lines = path.read_text(encoding="utf-8").splitlines()
        self.assertIn("option = dshadow:game off Dynamic shadow cap: Game (512/1024)", lines)
        self.assertIn("option = dshadow:128 on Dynamic shadow cap: 128", lines)
        self.assertIn("option = dshadow:64 off Dynamic shadow cap: 64", lines)
        patches = {}
        for line in lines:
            if line.startswith("patch = @dshadow:64 "):
                _, _, _, address, old, new = line.split()
                patches[address] = (struct.pack("<I", int(old, 16)), struct.pack("<I", int(new, 16)))
        self.assertEqual(patches, {
            "main+0x61f7ba4": (b"512\0", b"64\0\0"),
            "main+0x61f7bbc": (b"on 1", b"on 6"),
            "main+0x61f7bc0": (b"024\0", b"4\0\0\0"),
        })


if __name__ == "__main__":
    unittest.main()
