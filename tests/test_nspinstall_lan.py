import importlib.util
import io
import pathlib
import struct
import threading
import unittest
from unittest import mock


ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("o2n_nspinstall", ROOT / "scripts/o2n_nspinstall.py")
lan = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lan)
TOKEN = "a" * 32


class Buffer(io.BytesIO):
    def close(self):
        pass


def request(state, method, address="192.0.2.1", headers=(), body=b"", path="/file.nsp"):
    raw = (f"{method} {path} HTTP/1.1\r\nHost: test\r\n" +
           "".join(f"{k}: {v}\r\n" for k, v in headers) +
           "Connection: close\r\n\r\n").encode() + body
    reader, writer = Buffer(raw), Buffer()
    sock = mock.Mock()
    sock.sendall.side_effect = writer.write
    sock.makefile.side_effect = lambda mode, *args, **kwargs: reader if mode == "rb" else writer
    server = mock.Mock(o2n=state)
    lan._Handler(sock, (address, 1234), server)
    return writer.getvalue()


class LanPairingTests(unittest.TestCase):
    def setUp(self):
        self.state = lan._LanState({"file.nsp": ("unused", 10, 0)}, lan.Reporter(10),
                                   threading.Event(), "192.0.2.1", TOKEN)
        self.pair = [("X-O2N-Pair", TOKEN)]

    def test_list_format_and_size(self):
        data = lan.lan_list(["192.0.2.2:6000/file.nsp"], TOKEN)
        self.assertEqual(struct.unpack(">I", data[:4])[0], len(data) - 4)
        self.assertEqual(data[4:], ("O2NPAIR1 " + TOKEN + "\n192.0.2.2:6000/file.nsp\n").encode())
        with self.assertRaises(lan.InstallError):
            lan.lan_list(["x" * lan.LAN_LIST_MAX], TOKEN)

    def test_all_methods_require_both_checks(self):
        for method in ("GET", "HEAD", "POST", "DROP", "PUT", "UNKNOWN"):
            for address, headers in (("192.0.2.9", self.pair), ("192.0.2.1", []),
                                     ("192.0.2.1", [("X-O2N-Pair", "b" * 32)]),
                                     ("192.0.2.1", self.pair * 2)):
                with self.subTest(method=method, address=address, headers=headers):
                    response = request(self.state, method, address, headers, path="/result")
                    self.assertIn(b" 403 ", response)
                    self.assertFalse(self.state.asked.is_set())
                    self.assertFalse(self.state.dropped.is_set())
                    self.assertIsNone(self.state.result)

    def test_expect_is_checked_before_continue(self):
        response = request(self.state, "POST", headers=[("Expect", "100-continue")], path="/result")
        self.assertIn(b" 403 ", response)
        self.assertNotIn(b"100 Continue", response)
        self.assertFalse(self.state.asked.is_set())

    def test_authorized_methods_and_drop(self):
        response = request(self.state, "HEAD", headers=self.pair)
        self.assertIn(b" 200 ", response)
        self.assertTrue(self.state.asked.is_set())
        self.assertIn(b"Content-Length: 10", response)
        response = request(self.state, "DROP", headers=self.pair)
        self.assertIn(b" 200 ", response)
        self.assertTrue(self.state.dropped.is_set())

    def test_authorized_range_and_result(self):
        with mock.patch("builtins.open", return_value=io.BytesIO(b"0123456789")):
            response = request(self.state, "GET", headers=self.pair + [("Range", "bytes=2-4")])
        self.assertIn(b" 206 ", response)
        self.assertTrue(response.endswith(b"234"))
        self.assertEqual(self.state.rep.sent, 3)
        response = request(self.state, "POST", headers=self.pair + [("Content-Length", "3")],
                           body=b"ok\n", path="/result")
        self.assertIn(b" 200 ", response)
        self.assertEqual(self.state.result, b"ok\n")
        self.assertTrue(self.state.dropped.is_set())

    def test_install_generates_fresh_tokens_and_logs_only_codes(self):
        tokens = ["1" * 32, "2" * 32]
        logs, sent, states = [], [], []
        server = mock.Mock(server_address=("192.0.2.2", 6000))

        def make_server(host, port, state):
            states.append(state)
            state.dropped.set()
            return server

        with mock.patch.object(lan, "_titles", return_value=({"file.nsp": ("unused", 10, 0)}, 10)), \
                mock.patch.object(lan.secrets, "token_hex", side_effect=tokens) as generate, \
                mock.patch.object(lan, "lan_server", side_effect=make_server), \
                mock.patch.object(lan, "send_list", side_effect=lambda *args: sent.append(args[2]) or True), \
                mock.patch.object(lan.threading, "Thread"):
            for _ in tokens:
                lan.install_lan("unused", "192.0.2.1", host="192.0.2.2", log=logs.append)
        self.assertEqual(generate.call_args_list, [mock.call(16), mock.call(16)])
        for token, data, state in zip(tokens, sent, states):
            self.assertIn(token.encode(), data)
            self.assertEqual(state.token, token)
            self.assertTrue(any(token[:8] in line for line in logs))
            self.assertFalse(any(token in line for line in logs))

    def test_drop_after_partial_results_is_not_success(self):
        server = mock.Mock(server_address=("192.0.2.2", 6000))

        def make_server(host, port, state):
            state.result = b"ok\n"
            state.results = 1
            state.rep.served(0, 20)
            state.dropped.set()
            return server

        titles = {"a.nsp": ("a", 10, 0), "b.nsp": ("b", 10, 10)}
        with mock.patch.object(lan, "_titles", return_value=(titles, 20)), \
                mock.patch.object(lan, "lan_server", side_effect=make_server), \
                mock.patch.object(lan, "send_list", return_value=True), \
                mock.patch.object(lan.threading, "Thread"):
            result = lan.install_lan("unused", "192.0.2.1", host="192.0.2.2")
        self.assertTrue(result.complete)
        self.assertEqual(result.ended, "drop")

    def test_invalid_console_rejected_before_network(self):
        with mock.patch.object(lan, "lan_server") as server:
            with self.assertRaises(lan.InstallError):
                lan.install_lan("unused", "localhost")
            server.assert_not_called()


if __name__ == "__main__":
    unittest.main()
