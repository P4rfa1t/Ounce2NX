import sys
import unittest
from pathlib import Path
from unittest.mock import Mock, call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import o2n_mtp as mtp
import o2n_wpd as wpd


class WpdWriteTests(unittest.TestCase):
    def test_refusal_before_data_preserves_mtp_code(self):
        device = wpd.Device.__new__(wpd.Device)
        device.ole = Mock()
        device.d = Mock()
        session = wpd.WpdSession(device)
        request = Mock()
        response = Mock()
        response.error.return_value = 0
        response.text.return_value = None
        response.number.return_value = 0x200F

        with patch.object(wpd, "Values", side_effect=[request, response]):
            with self.assertRaises(mtp.Refused) as refused:
                session.run("send", 0x100D, data=b"payload")

        self.assertEqual(refused.exception.code, 0x200F)
        response.number.assert_called_once_with(wpd.EXT, wpd.P_ANSWER)
        request.set.assert_any_call(wpd.COMMON, 1002, wpd.C_WRITE)
        device.d.call.assert_called_once()
        self.assertFalse(session.dead)

    def test_write_with_context_sends_chunks_and_ends(self):
        device = Mock()
        device.send.side_effect = [
            {wpd.P_CONTEXT: "transfer"},
            {wpd.P_WRITTEN: 3},
            {wpd.P_WRITTEN: 2},
            {wpd.P_ANSWER: mtp.RC_OK},
        ]
        session = wpd.WpdSession(device)
        with patch.object(wpd, "PIECE", 3):
            result = session.run("send", 0x100D, data=b"abcde")

        self.assertEqual(result, (b"", ()))
        self.assertEqual(device.send.call_args_list, [
            call(wpd.C_WRITE, {wpd.P_CODE: 0x100D, wpd.P_PARAMS: [], wpd.P_TOTAL: 5}),
            call(wpd.C_WRITE_DATA, {wpd.P_CONTEXT: "transfer", wpd.P_TO_WRITE: 3,
                                    wpd.P_DATA: b"abc"}),
            call(wpd.C_WRITE_DATA, {wpd.P_CONTEXT: "transfer", wpd.P_TO_WRITE: 2,
                                    wpd.P_DATA: b"de"}),
            call(wpd.C_END, {wpd.P_CONTEXT: "transfer"}),
        ])
