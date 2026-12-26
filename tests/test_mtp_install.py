"""Tests for DBI MTP NSP installation and USB-to-MTP fallback."""

import io
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import MagicMock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "tools" / "engine"))

import o2n_mtp
import o2n_nspinstall as ni
import o2n_profile
import o2n_engine


class FakePopen:
    def __init__(self, stdout_lines, *, stderr="", returncode=0, on_terminate=None):
        self.stdout = io.StringIO("".join(stdout_lines))
        self.stderr = io.StringIO(stderr)
        self.returncode = returncode
        self._polled = False
        self._terminated = False
        self._on_terminate = on_terminate

    def poll(self):
        return self.returncode if self._polled else None

    def wait(self):
        self._polled = True
        return self.returncode

    def terminate(self):
        self._terminated = True
        self._polled = True
        if self._on_terminate:
            self._on_terminate()


class MtpStorageSelectionTests(unittest.TestCase):
    def test_matches_dbi_sd_install_variants(self):
        for name in (
            "5: SD Card install",
            "5: MicroSD install",
            "SD Card install",
            "MicroSD install",
            "5: SD install",
            "5: Custom install",
        ):
            with self.subTest(name=name):
                self.assertIsNotNone(ni.mtp_install_rank(name))

    def test_ignores_installed_games_sd_card_and_nand_install(self):
        for name in (
            "1: External SD Card",
            "2: NAND User",
            "3: NAND System",
            "4: Installed games",
            "6: NAND install",
            "7: Saves",
            "SD Card",
            "",
        ):
            with self.subTest(name=name):
                self.assertIsNone(ni.mtp_install_rank(name))

    def test_picks_sd_install_over_other_dbi_storages(self):
        storages = [
            {"device_id": "d1", "device_name": "Switch", "storage_id": "s1",
             "storage_name": "1: External SD Card"},
            {"device_id": "d1", "device_name": "Switch", "storage_id": "s4",
             "storage_name": "4: Installed games"},
            {"device_id": "d1", "device_name": "Switch", "storage_id": "s5",
             "storage_name": "5: SD Card install"},
            {"device_id": "d1", "device_name": "Switch", "storage_id": "s6",
             "storage_name": "6: NAND install"},
        ]
        chosen = ni.pick_mtp_install_storage(storages)
        self.assertEqual(chosen["storage_id"], "s5")

    def test_errors_on_empty_missing_and_ambiguous(self):
        with self.assertRaises(ni.InstallError) as ctx:
            ni.pick_mtp_install_storage([])
        self.assertEqual(ctx.exception.code, "no_device")

        with self.assertRaises(ni.InstallError) as ctx:
            ni.pick_mtp_install_storage([
                {"device_id": "d1", "device_name": "Ounce2NX", "storage_id": "s1",
                 "storage_name": "SD Card"},
            ])
        self.assertEqual(ctx.exception.code, "no_mtp_install")

        with self.assertRaises(ni.InstallError) as ctx:
            ni.pick_mtp_install_storage([
                {"device_id": "d1", "device_name": "Switch 1", "storage_id": "s5",
                 "storage_name": "5: SD Card install"},
                {"device_id": "d2", "device_name": "Switch 2", "storage_id": "s5",
                 "storage_name": "5: MicroSD install"},
            ])
        self.assertEqual(ctx.exception.code, "mtp_ambiguous")


class WinHelperMtpInstallTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.helper = self.dir / "o2n-mtp.exe"
        self.helper.write_bytes(b"MZ")
        self.nsp = self.dir / "Game.nsp"
        self.nsp.write_bytes(b"PFS0" + b"\x00" * 1020)
        self.storages_out = "\n".join([
            json.dumps({"device_id": r"\\?\usb#dbi", "device_name": "Switch",
                        "storage_id": "s10001", "storage_name": "1: External SD Card",
                        "has_switch": True, "has_root": True}),
            json.dumps({"device_id": r"\\?\usb#dbi", "device_name": "Switch",
                        "storage_id": "s10005", "storage_name": "5: SD Card install",
                        "has_switch": False, "has_root": False}),
            json.dumps({"device_id": r"\\?\usb#dbi", "device_name": "Switch",
                        "storage_id": "s10006", "storage_name": "6: NAND install",
                        "has_switch": False, "has_root": False}),
        ])

    def test_helper_v2_streams_progress_and_commits(self):
        events = []
        logs = []
        progress_lines = [
            json.dumps({"phase": "send", "done": 0, "total": 1024}) + "\n",
            json.dumps({"phase": "send", "done": 512, "total": 1024}) + "\n",
            json.dumps({"phase": "send", "done": 1024, "total": 1024}) + "\n",
            json.dumps({"phase": "commit", "done": 1024, "total": 1024}) + "\n",
            json.dumps({"phase": "done", "done": 1024, "total": 1024}) + "\n",
        ]

        def fake_run(cmd, **kwargs):
            if cmd[1] == "storages":
                return subprocess.CompletedProcess(cmd, 0, self.storages_out, "")
            if cmd[1] == "--version":
                return subprocess.CompletedProcess(cmd, 0, "o2n-mtp 2\n", "")
            raise AssertionError(cmd)

        popen_calls = []

        def fake_popen(cmd, **kwargs):
            popen_calls.append(cmd)
            return FakePopen(progress_lines)

        with patch.object(ni.sys, "platform", "win32"), \
             patch("o2n_nspinstall.subprocess.run", side_effect=fake_run), \
             patch("o2n_nspinstall.subprocess.Popen", side_effect=fake_popen):
            res = ni.install_mtp(
                str(self.nsp),
                progress=lambda d, t, text: events.append((d, t, text)),
                log=logs.append,
                helper=str(self.helper),
            )

        self.assertEqual(res.way, "mtp")
        self.assertEqual(res.ended, "exit")
        self.assertTrue(res.complete)
        self.assertEqual(res.sent, 1024)
        self.assertEqual(popen_calls, [[
            str(self.helper), "put", r"\\?\usb#dbi", "s10005", "Game.nsp",
            str(self.nsp), "--progress",
        ]])
        self.assertTrue(any(d == 512 and text == ni.SENDING for d, _, text in events))
        self.assertTrue(any(text == ni.INSTALLING for _, _, text in events))
        self.assertTrue(any("5: SD Card install" in line for line in logs))

    def test_helper_v1_omits_progress_flag(self):
        popen_calls = []

        def fake_run(cmd, **kwargs):
            if cmd[1] == "storages":
                return subprocess.CompletedProcess(cmd, 0, self.storages_out, "")
            if cmd[1] == "--version":
                return subprocess.CompletedProcess(cmd, 0, "o2n-mtp 1\n", "")
            raise AssertionError(cmd)

        def fake_popen(cmd, **kwargs):
            popen_calls.append(cmd)
            return FakePopen([])

        with patch.object(ni.sys, "platform", "win32"), \
             patch("o2n_nspinstall.subprocess.run", side_effect=fake_run), \
             patch("o2n_nspinstall.subprocess.Popen", side_effect=fake_popen):
            res = ni.install_mtp(str(self.nsp), helper=str(self.helper))

        self.assertEqual(res.ended, "exit")
        self.assertEqual(res.sent, 1024)
        self.assertNotIn("--progress", popen_calls[0])

    def test_helper_failure_codes(self):
        def fake_run(cmd, **kwargs):
            if cmd[1] == "storages":
                return subprocess.CompletedProcess(cmd, 0, self.storages_out, "")
            return subprocess.CompletedProcess(cmd, 0, "o2n-mtp 2\n", "")

        for rc, err, expected in (
            (4, "access denied", "mtp_busy"),
            (5, "device disconnected", "no_device"),
            (1, "commit failed", "mtp_error"),
        ):
            with self.subTest(rc=rc):
                with patch.object(ni.sys, "platform", "win32"), \
                     patch("o2n_nspinstall.subprocess.run", side_effect=fake_run), \
                     patch("o2n_nspinstall.subprocess.Popen",
                           return_value=FakePopen([], stderr=err, returncode=rc)):
                    with self.assertRaises(ni.InstallError) as ctx:
                        ni.install_mtp(str(self.nsp), helper=str(self.helper))
                    self.assertEqual(ctx.exception.code, expected)

    def test_usb_falls_back_to_mtp_on_no_device(self):
        logs = []

        def fake_run(cmd, **kwargs):
            if cmd[1] == "storages":
                return subprocess.CompletedProcess(cmd, 0, self.storages_out, "")
            return subprocess.CompletedProcess(cmd, 0, "o2n-mtp 2\n", "")

        with patch.object(ni.sys, "platform", "win32"), \
             patch("o2n_nspinstall.open_usb",
                   side_effect=ni.InstallError("no_device", "No console found over USB.")), \
             patch("o2n_nspinstall.subprocess.run", side_effect=fake_run), \
             patch("o2n_nspinstall.subprocess.Popen", return_value=FakePopen([])):
            res = ni.install_usb(str(self.nsp), log=logs.append, mtp_fallback=True,
                                 helper=str(self.helper))

        self.assertEqual(res.way, "mtp")
        self.assertEqual(res.ended, "exit")
        self.assertTrue(any("DBI MTP" in line for line in logs))

    def test_usb_fallback_preserves_usb_error_when_no_mtp_target(self):
        with patch.object(ni.sys, "platform", "win32"), \
             patch("o2n_nspinstall.open_usb",
                   side_effect=ni.InstallError("no_device", "No console found over USB.")), \
             patch("o2n_nspinstall.subprocess.run",
                   return_value=subprocess.CompletedProcess([], 0, "", "")):
            with self.assertRaises(ni.InstallError) as ctx:
                ni.install_usb(str(self.nsp), mtp_fallback=True, helper=str(self.helper))
            self.assertEqual(ctx.exception.code, "no_device")
            self.assertIn("DBI", ctx.exception.fix)

    def test_usb_does_not_fallback_on_driver_error(self):
        with patch("o2n_nspinstall.open_usb",
                   side_effect=ni.InstallError("usb_driver", "No driver.")), \
             patch("o2n_nspinstall.install_mtp") as mtp_mock:
            with self.assertRaises(ni.InstallError) as ctx:
                ni.install_usb(str(self.nsp), mtp_fallback=True)
            self.assertEqual(ctx.exception.code, "usb_driver")
            mtp_mock.assert_not_called()


class RawSessionMtpInstallTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.nsp = self.dir / "Title.nsp"
        self.nsp.write_bytes(b"PFS0" + b"\x01" * 252)

    def test_session_sends_object_info_and_data(self):
        calls = []
        sent_bytes = bytearray()

        class FakeSession:
            dead = False

            def close(self):
                pass

            def run(self, what, code, *params, data=None, source=None, size=0, sink=None):
                calls.append((code, params))
                if code == o2n_mtp.OP_STORAGES:
                    return struct.pack("<III", 2, 1, 5), ()
                if code == o2n_mtp.OP_STORAGE_INFO:
                    name = "1: External SD Card" if params[0] == 1 else "5: MicroSD install"
                    return bytes(26) + o2n_mtp.put_string(name), ()
                if code == o2n_mtp.OP_DEVICE_INFO:
                    return bytes(8) + bytes([0]) + bytes(2) + struct.pack("<I", 0), ()
                if code == o2n_mtp.OP_SEND_INFO:
                    return b"", (params[0], params[1], 42)
                if code == o2n_mtp.OP_SEND:
                    left = size
                    while left > 0:
                        chunk = source(min(left, 64))
                        sent_bytes.extend(chunk)
                        left -= len(chunk)
                    return b"", ()
                raise AssertionError((what, code, params))

        res = ni.install_mtp(str(self.nsp), session=FakeSession())
        self.assertEqual(res.way, "mtp")
        self.assertEqual(res.ended, "exit")
        self.assertEqual(bytes(sent_bytes), self.nsp.read_bytes())
        self.assertIn((o2n_mtp.OP_SEND_INFO, (5, o2n_mtp.ROOT_HANDLE)), calls)

    def test_large_file_uses_send_object_prop_list_msb_then_lsb(self):
        calls = []
        big_size = (3 << 32) + 0x12345678

        class FakeSession:
            dead = False

            def close(self):
                pass

            def run(self, what, code, *params, data=None, source=None, size=0, sink=None):
                calls.append((code, params, data, size))
                if code == o2n_mtp.OP_STORAGES:
                    return struct.pack("<II", 1, 5), ()
                if code == o2n_mtp.OP_STORAGE_INFO:
                    return bytes(26) + o2n_mtp.put_string("5: SD Card install"), ()
                if code == o2n_mtp.OP_DEVICE_INFO:
                    return (bytes(8) + bytes([0]) + bytes(2) +
                            struct.pack("<IH", 1, ni.OP_SEND_OBJECT_PROP_LIST)), ()
                if code == ni.OP_SEND_OBJECT_PROP_LIST:
                    return b"", (params[0], params[1], 7)
                if code == o2n_mtp.OP_SEND:
                    return b"", ()
                raise AssertionError((what, code, params))

        with patch("o2n_nspinstall._titles",
                   return_value=({"Big.nsp": (str(self.nsp), big_size, 0)}, big_size)):
            res = ni.install_mtp(str(self.nsp), session=FakeSession())

        self.assertEqual(res.way, "mtp")
        self.assertEqual(res.ended, "exit")
        prop_calls = [c for c in calls if c[0] == ni.OP_SEND_OBJECT_PROP_LIST]
        self.assertEqual(len(prop_calls), 1)
        _, params, data, _ = prop_calls[0]
        # Param 4 = MSB (3), Param 5 = LSB (0x12345678).
        self.assertEqual(params, (5, o2n_mtp.ROOT_HANDLE, o2n_mtp.FMT_FILE, 3, 0x12345678))
        self.assertEqual(data[:12], struct.pack("<IIHH", 1, 0, o2n_mtp.PROP_NAME, 0xFFFF))

    def test_windows_default_uses_raw_wpd_session(self):
        fake_session = MagicMock()
        with patch.object(ni.sys, "platform", "win32"), \
             patch("o2n_nspinstall._install_mtp_session",
                   return_value=ni.Result("mtp", "exit", 256, 256)) as sess_mock, \
             patch("o2n_nspinstall._install_mtp_win_helper") as helper_mock:
            res = ni.install_mtp(str(self.nsp))

        self.assertEqual(res.way, "mtp")
        sess_mock.assert_called_once()
        helper_mock.assert_not_called()


class EngineMtpRoutingTests(unittest.TestCase):
    def test_drop_never_confirms_install_even_after_full_transfer(self):
        self.assertFalse(o2n_engine.went(ni.Result("lan", "drop", 100, 100)))
        self.assertFalse(o2n_engine.went(ni.Result("lan", "drop", 10, 100)))
        self.assertTrue(o2n_engine.went(ni.Result("lan", "exit", 100, 100)))

    def test_unconfirmed_install_forgets_previous_build(self):
        info = {"packed": True}
        result = ni.Result("lan", "drop", 100, 100)
        with patch.multiple(o2n_engine, game_info=MagicMock(return_value=info),
                            titles_to_send=MagicMock(return_value=["base.nsp"]),
                            dump_check=MagicMock(return_value=(True, "")),
                            nsp_state=MagicMock(return_value=(True, "", None)),
                            install_host=MagicMock(return_value="console"),
                            copy_now=MagicMock(return_value={}),
                            title_icon=MagicMock(return_value=None),
                            title_sent=MagicMock(return_value={}),
                            title_before=MagicMock(return_value={}),
                            send_nsps=MagicMock(return_value=result),
                            forget_build=MagicMock()), \
                patch.object(o2n_engine.os.path, "isfile", return_value=True):
            response = o2n_engine.cmd_install(["game", "lan"])
            o2n_engine.forget_build.assert_called_once_with("game")
        self.assertFalse(response["recorded"])

    def test_engine_protocol_and_ways(self):
        self.assertEqual(o2n_engine.PROTOCOL, "1.29")
        self.assertIn("mtp", o2n_engine.INSTALL_WAYS)
        self.assertIsNone(o2n_engine.install_host("mtp"))
        self.assertFalse(o2n_profile.packed({}))
        self.assertFalse(o2n_profile.packed({"packed": "off"}))
        self.assertTrue(o2n_profile.packed({"packed": "on"}))
        self.assertFalse(o2n_profile.module_dump_packed({}))
        self.assertTrue(o2n_profile.module_dump_packed({"packed": "on"}))
        self.assertTrue(o2n_profile.module_dump_packed({"module_dump_packed": "on"}))

    def test_send_nsps_routes_mtp_and_usb_fallback(self):
        fake_ni = MagicMock()
        fake_ni.InstallError = ni.InstallError
        fake_ni.install_mtp.return_value = ni.Result("mtp", "exit", 100, 100)
        fake_ni.install_usb.return_value = ni.Result("mtp", "exit", 100, 100)
        with patch.object(o2n_engine, "script", return_value=fake_ni), \
             patch.object(o2n_engine, "emit"):
            res_mtp = o2n_engine.send_nsps(["a.nsp"], "mtp", None)
            res_usb = o2n_engine.send_nsps(["a.nsp"], "usb", None)

        self.assertEqual(res_mtp.way, "mtp")
        self.assertEqual(res_usb.way, "mtp")
        fake_ni.install_mtp.assert_called_once()
        _, usb_kwargs = fake_ni.install_usb.call_args
        self.assertTrue(usb_kwargs["mtp_fallback"])


if __name__ == "__main__":
    unittest.main()
