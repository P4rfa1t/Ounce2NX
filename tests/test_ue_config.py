import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "host"))
import o2n_ue_config as cfg


MEMBER = "Project/Config/Engine.ini"
PROFILE = "Project/Platforms/Handheld/Config/Profiles.ini"
RAW = b"[SystemSettings]\r\nr.Streaming.PoolSize=1200\r\n; keep this\r\n"
CHANGES = {MEMBER: {"SystemSettings": {"r.Streaming.PoolSize": "800"}}}


class ConfigTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        self.src = root / "base.pak"
        self.dest = root / "base_P.pak"
        self.key = root / "synthetic.key"
        self.key.write_bytes(bytes(range(32)))

    def make(self, index=True, encrypted=True, method=1):
        fmt = cfg.Format("../../../", 42, bytes(16), index, b"Zlib".ljust(160, b"\0"))
        entries = {
            MEMBER: cfg.Entry(RAW, method, encrypted),
            PROFILE: cfg.Entry(b"[Handheld DeviceProfile]\n+CVars=r.Shadow.MaxResolution=2048\n",
                               method, encrypted),
        }
        self.src.write_bytes(cfg.build(fmt, entries, self.key))
        return fmt, entries

    def test_streaming_switches(self):
        self.make()
        argv = ["o2n_ue_config.py", str(self.src), str(self.dest),
                "--ue-aes-key-file", str(self.key)]
        expected = RAW
        for suffix, value in (("LimitPoolSizeToVRAM", "0"), ("UseFixedPoolSize", "1"),
                              ("FullyLoadUsedTextures", "1"), ("UseAllMips", "1")):
            key = "r.Streaming." + suffix
            argv.extend(["--set", MEMBER, "SystemSettings", key + "=" + value])
            expected += f"{key}={value}\r\n".encode()
            for valid in ("0", "1"):
                with self.subTest(key=key, value=valid):
                    self.assertEqual(cfg.edit(RAW, "SystemSettings", {key: valid}),
                                     RAW + f"{key}={valid}\r\n".encode())
            for invalid in ("-1", "2", "1.0", "true", "1\n"):
                with self.subTest(key=key, value=invalid), self.assertRaises(ValueError):
                    cfg.edit(RAW, "SystemSettings", {key: invalid})
        with mock.patch.object(sys, "argv", argv):
            cfg.main()
        fmt, entries = cfg.read_pak(self.dest, None, self.key)
        self.assertTrue(fmt.encrypted and entries[MEMBER].encrypted)
        self.assertEqual(entries[MEMBER].raw, expected)

    def test_local_shadows(self):
        for kind in ("point", "spot"):
            density = f"r.shadow.texelsperpixel{kind}light"
            updates = f"r.shadow.maxnum{kind}shadowcacheupdatesperframe"
            cfg.validate(density, "0.5")
            cfg.validate(updates, "1")
            for name, value in ((density, "0"), (density, "2.1"), (updates, "0"), (updates, "1.5")):
                with self.assertRaises(ValueError):
                    cfg.validate(name, value)

    def test_round_trip_all_modes(self):
        for index in (False, True):
            for encrypted in (False, True):
                for method in (0, 1):
                    with self.subTest(index=index, encrypted=encrypted, method=method):
                        fmt, entries = self.make(index, encrypted, method)
                        self.assertEqual(cfg.read_pak(self.src, None, self.key), (fmt, entries))
                        original = self.src.read_bytes()
                        cfg.patch(self.src, self.dest, CHANGES, self.key)
                        self.assertEqual(self.src.read_bytes(), original)
                        actual, result = cfg.read_pak(self.dest, None, self.key)
                        self.assertEqual(actual, fmt)
                        self.assertEqual(result, {MEMBER: cfg.Entry(RAW.replace(b"1200", b"800"),
                                                                   method, encrypted)})
                        self.dest.unlink()

    def test_shadow_budget(self):
        section = "Sage DeviceProfile"
        raw = b"[Sage DeviceProfile]\n+CVars=r.Shadow.DistanceScale=0.7\n"
        out = cfg.edit(raw, section, {"r.Shadow.DistanceScale": "0.75",
                                      "r.Shadow.WholeSceneShadowCacheMb": "16"})
        self.assertEqual(out, b"[Sage DeviceProfile]\n+CVars=r.Shadow.DistanceScale=0.75\n"
                              b"+CVars=r.Shadow.WholeSceneShadowCacheMb=16\n")
        for key, values in (("r.Shadow.DistanceScale", ("-1", "1.01", "nan", "1e0", "0.1\n")),
                            ("r.Shadow.WholeSceneShadowCacheMb", ("0", "1025", "1.5")),
                            ("r.Shadow.MaxPointShadowResolution", ("512",))):
            for value in values:
                with self.assertRaises(ValueError):
                    cfg.edit(raw, section, {key: value})

    def test_header_and_ciphertext_digest(self):
        self.make()
        data = self.src.read_bytes()
        magic = len(data) - 204
        self.assertEqual(data[magic - 1:magic + 8], b"\x01\xe1\x12\x6f\x5a\x0b\0\0\0")
        off, length, raw, method, digest = struct.unpack_from("<QQQI20s", data)
        self.assertEqual((off, raw, method), (0, len(RAW), 1))
        self.assertEqual(struct.unpack_from("<IQ", data, 48), (1, 73))
        self.assertEqual(length % 16, 0)
        self.assertEqual(hashlib.sha1(data[73:73 + length]).digest(), digest)
        self.assertNotIn(b"SystemSettings", data)

    def test_profile_replacement_and_duplicate_sections(self):
        raw = (b"[Handheld DeviceProfile]\n+CVars=r.Shadow.MaxResolution=512 ; keep\n"
               b"+CVars=Other=7\n[Other]\n+CVars=r.Shadow.MaxResolution=256\n"
               b"[HANDHELD DeviceProfile]\n+CVars=R.shadow.maxresolution=4096\n")
        values = {"r.Shadow.MaxResolution": "1024", "r.Shadow.CSM.MaxCascades": "2"}
        result = cfg.edit(raw, "Handheld DeviceProfile", values)
        self.assertEqual(result, (b"[Handheld DeviceProfile]\n+CVars=r.Shadow.MaxResolution=1024 ; keep\n"
                                  b"+CVars=Other=7\n[Other]\n+CVars=r.Shadow.MaxResolution=256\n"
                                  b"[HANDHELD DeviceProfile]\n+CVars=r.Shadow.CSM.MaxCascades=2\n"))
        self.assertEqual(cfg.edit(result, "Handheld DeviceProfile", values), result)

    def test_fractional_streaming_boost(self):
        raw = b"[SystemSettings]\nr.Streaming.Boost=1\n"
        self.assertEqual(cfg.edit(raw, "SystemSettings", {"r.Streaming.Boost": "1.5"}),
                         raw.replace(b"=1", b"=1.5"))
        for value in ("0.99", "2.001", "1.", "1.5\nother=1", "nan"):
            with self.assertRaises(ValueError):
                cfg.validate("r.streaming.boost", value)

    def test_balanced_profile(self):
        self.make()
        values = {"r.CapsuleShadowsFullResolution": "0", "r.TranslucencyLightingVolumeDim": "24",
                  "r.StaticMeshLODDistanceScale": "1.15"}
        cfg.patch(self.src, self.dest, {PROFILE: {"Handheld DeviceProfile": values}}, self.key)
        raw = cfg.read_pak(self.dest, None, self.key)[1][PROFILE].raw
        for name, value in values.items():
            self.assertIn(f"+CVars={name}={value}\n".encode(), raw)
        for value in ("0.5", "2.0"):
            cfg.validate("r.staticmeshloddistancescale", value)
        for value in ("0.499", "2.001", "nan", "1.15\nfoo=1"):
            with self.assertRaises(ValueError):
                cfg.validate("r.staticmeshloddistancescale", value)

    def test_graphics_limits(self):
        for key, lo, hi in (
            ("r.DynamicRes.OperationMode", 0, 2),
            ("r.DynamicRes.MinScreenPercentage", 1, 100),
            ("r.DynamicRes.MaxScreenPercentage", 1, 100),
            ("r.CapsuleShadowsFullResolution", 0, 1),
            ("r.TranslucencyLightingVolumeDim", 16, 64),
            ("sg.AntiAliasingQuality", 0, 3),
            ("r.PostProcessAAQuality", 0, 6),
            ("r.MaxAnisotropy", 1, 16),
            ("r.SSR.Quality", 0, 4),
            ("r.AmbientOcclusionLevels", 0, 3),
            ("r.BloomQuality", 0, 5),
            ("r.DepthOfFieldQuality", 0, 4),
            ("r.Streaming.Boost", 1, 2),
            ("r.DynamicRes.FrameTimeBudget", 1, 100),
            ("r.SSS.Scale", 0, 1),
            ("r.SSS.Quality", 0, 1),
        ):
            with self.subTest(key=key):
                for value in (lo, hi):
                    cfg.validate(key.lower(), str(value))
                for value in (lo - 1, hi + 1):
                    with self.assertRaises(ValueError):
                        cfg.validate(key.lower(), str(value))
        for key in ("r.Tonemapper.Quality", "r.DefaultFeature.AutoExposure",
                    "r.UsePreExposure", "r.HDR.EnableHDROutput"):
            with self.assertRaises(ValueError):
                cfg.validate(key.lower(), "0")

    def test_dynamic_profile_roundtrip(self):
        section = "Mobile DeviceProfile"
        raw = (b"[Mobile DeviceProfile]\r\n+CVars=r.DynamicRes.MinScreenPercentage=50\r\n"
               b"+CVars=r.SSR.Quality=2\r\n+CVars=r.Tonemapper.Quality=5\r\n"
               b"[Mobile DeviceProfile]\r\n+CVARS = R.SSR.QUALITY = 3\r\n")
        values = {"r.DynamicRes.MinScreenPercentage": "65",
                  "r.DynamicRes.MaxScreenPercentage": "65",
                  "r.DynamicRes.OperationMode": "2", "r.SSR.Quality": "0",
                  "r.AmbientOcclusionLevels": "0"}
        edited = cfg.edit(raw, section, values)
        self.assertEqual(edited.lower().count(b"r.ssr.quality"), 1)
        self.assertIn(b"+CVars=r.Tonemapper.Quality=5\r\n", edited)
        for name, value in values.items():
            self.assertEqual(edited.count(f"+CVars={name}={value}\r\n".encode()), 1)
        self.assertEqual(cfg.edit(edited, section, values), edited)
        values["r.DynamicRes.MaxScreenPercentage"] = "60"
        with self.assertRaises(ValueError):
            cfg.edit(raw, section, values)

    def test_encodings_and_newline(self):
        for codec in ("utf-8", "utf-8-sig", "utf-16"):
            text = "[SystemSettings]\r\n; café"
            result = cfg.edit(text.encode(codec), "SystemSettings", {"r.setres": "1280x720"})
            self.assertEqual(result.decode(codec), text + "\r\nr.setres=1280x720\r\n")
        raw = RAW + b"; \x81\n"
        self.assertEqual(cfg.edit(raw, "systemsettings", {"r.Streaming.PoolSize": "800"}),
                         raw.replace(b"1200", b"800"))

    def test_forbidden_edits(self):
        for values in ({"r.Unknown": "1"}, {"r.setres": "1280x720\nfoo=2"},
                       {"r.Streaming.PoolSize": "-1"}, {"r.Streaming.PoolSize": "0"},
                       {"r.setres": "1280x720", "R.SetRes": "960x540"}):
            with self.assertRaises(ValueError):
                cfg.edit(RAW, "SystemSettings", values)
        with self.assertRaises(ValueError):
            cfg.edit(RAW, "missing", {"r.setres": "1280x720"})

    def test_wrong_key_and_missing_member(self):
        self.make()
        with self.assertRaises(ValueError):
            cfg.read_pak(self.src, ["Other.ini"], self.key)
        self.key.write_bytes(bytes(32))
        with self.assertRaises(ValueError):
            cfg.patch(self.src, self.dest, CHANGES, self.key)
        self.assertFalse(self.dest.exists())

    def test_corruption(self):
        self.make()
        source = self.src.read_bytes()
        for pos in (73, -222, -200, -190):
            data = bytearray(source)
            data[pos] ^= 1
            self.src.write_bytes(data)
            with self.assertRaises(ValueError):
                cfg.read_pak(self.src, None, self.key)

    def test_non_destructive_output(self):
        self.make()
        self.dest.write_bytes(b"existing")
        with self.assertRaises(FileExistsError):
            cfg.patch(self.src, self.dest, CHANGES, self.key)
        self.assertEqual(self.dest.read_bytes(), b"existing")
        with self.assertRaises(ValueError):
            cfg.patch(self.src, self.src, CHANGES, self.key)

    def test_failed_verification_removes_only_new_output(self):
        expected = self.make()
        with mock.patch.object(cfg, "read_pak", side_effect=[expected, ValueError("bad index")]):
            with self.assertRaises(ValueError):
                cfg.patch(self.src, self.dest, CHANGES, self.key)
        self.assertTrue(self.src.is_file())
        self.assertFalse(self.dest.exists())

    def test_unsafe_paths_and_size(self):
        fmt, entries = self.make()
        for name in ("../Config.ini", "A\\B.ini", "/bad.ini", "Other.bin"):
            with self.assertRaises(ValueError):
                cfg.build(fmt, {name: entries[MEMBER]}, self.key)
        with self.assertRaises(ValueError):
            cfg.build(fmt, {MEMBER: cfg.Entry(bytes(65537), 1, True)}, self.key)


if __name__ == "__main__":
    unittest.main()
