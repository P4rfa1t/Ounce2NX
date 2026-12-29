from pathlib import Path
import subprocess
import sys
import unittest
from unittest import mock


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/shaders"))
import o2n_shbuild as sb
import o2n_uamcheck as check


class PlatformHelpers(unittest.TestCase):
    def test_mac_available_memory(self):
        output = ("Mach Virtual Memory Statistics: (page size of 16384 bytes)\n"
                  "Pages free: 10.\nPages inactive: 20.\n"
                  "Pages speculative: 3.\nPages purgeable: 2.\nPages active: 100.\n")
        self.assertEqual(sb.vm_stat_free(output), 35 * 16384)
        self.assertEqual(sb.vm_stat_free("unknown"), 0)
        with mock.patch.object(sb.sys, "platform", "darwin"), \
                mock.patch.object(sb.subprocess, "run", side_effect=[
                    subprocess.CompletedProcess([], 0, output),
                    subprocess.CompletedProcess([], 0, "3000000\n")]):
            self.assertEqual(sb.free_memory(), 1000000)
        with mock.patch.object(sb.sys, "platform", "darwin"), \
                mock.patch.object(sb.subprocess, "run", side_effect=OSError):
            self.assertEqual(sb.free_memory(), 0)

    def test_crash_detection(self):
        for code in (-9, -1, 3, 0xC0000005, 0x80000000):
            self.assertTrue(sb.crashed(code, nt=True))
        for code in (0, 1, 2):
            self.assertFalse(sb.crashed(code, nt=True))
        self.assertFalse(sb.crashed(3, nt=False))

    def test_abort_retries_without_precise(self):
        compiler = mock.Mock()
        compiler.opts.work = "work"
        compiler.run_source.side_effect = [(3, "abort"), (0, "")]
        compiler.uam_hash = "hash"
        compiler.uam_id = "id"
        compiler.batch_supported = True
        with mock.patch.object(sb, "temp_path", return_value="shader"), \
                mock.patch.object(sb.os, "name", "nt"):
            memo = sb.Compiler._compile(compiler, "key", "ps", "output", "memo", "glsl",
                                        b"precise float x;", 0)
        self.assertEqual(memo["rc"], 0)
        self.assertEqual(memo["note"], "compiled without 'precise' (abort)")
        self.assertEqual(compiler.run_source.call_args_list[1].args[3], b"float x;")
        compiler.store.assert_called_once()

    def test_uamcheck_candidate_uses_shared_admission(self):
        old, new = mock.Mock(), mock.Mock()
        new.uam_id = "candidate"
        new.changes.order = {"known": 0}
        new.changes.rules = [[]]
        new.changes.id_of.return_value = "known"
        new.changes.steps.return_value = [[]]
        new.changes.keeps.return_value = True
        new.opts.mem = 123
        old.run.return_value = (1, "")
        new.run.return_value = (1, "")
        items = {"small": ("ps", b"x", "a"), "large": ("cs", b"x" * 100, "b")}
        with mock.patch.object(check, "compiler", side_effect=[new, old]), \
                mock.patch.object(check, "sources", return_value=items), \
                mock.patch.object(sb, "file_hash", return_value="hash"), \
                mock.patch.object(sb, "uam_source_id", return_value="known"), \
                mock.patch.object(sb, "admitted_compiles", wraps=sb.admitted_compiles) as admitted, \
                mock.patch.object(sys, "argv", ["uamcheck", "--candidate", "-j", "2", "old", "new", "work"]):
            self.assertEqual(check.main(), 0)
        self.assertEqual(new.changes.order["candidate"], 1)
        _executor, workers, budget, queue, _fn = admitted.call_args.args
        self.assertEqual((workers, budget), (2, 123))
        self.assertEqual([item[1][0][0] for item in queue], ["large", "small"])
        self.assertTrue(all(call.kwargs["admitted"] for call in old.run.call_args_list))
