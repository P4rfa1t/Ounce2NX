"""Run nvn_dk.c's compute constant ring against a GPU that is behind, under sanitizers."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


def cut(text,first,last):
    """The source from the line that starts with first up to the one that starts with last."""
    a=text.index('\n'+first)+1
    return text[a:text.index('\n'+last,a)+1]


def ring_sources(text):
    return {'ring_banks.inc':cut(text,'#define C0_ROW ','/* Before a draw: the vertex stage'),
            'ring_binds.inc':cut(text,'static void flush_bindings(','/* --- the big-scratch queue')}


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class ComputeRing(unittest.TestCase):
    def test_no_slot_is_written_over_before_the_gpu_is_past_it(self):
        text=(ROOT/'src/runtime/nvn_dk.c').read_text(encoding='utf-8')
        push=re.search(r'^#define O2N_PUSH_GROUP (\S+)$',
                       (ROOT/'src/runtime/nvn_priv.h').read_text(encoding='utf-8'),re.M).group(1)
        with tempfile.TemporaryDirectory() as directory:
            for name,part in ring_sources(text).items():
                (Path(directory)/name).write_text(part,encoding='utf-8')
            binary=Path(directory)/'compute_ring'
            subprocess.run(['cc','-O1','-g','-Wno-unused-function','-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer','-DO2N_PUSH_GROUP='+push,
                            '-I',str(ROOT/'include'),'-I',directory,
                            str(ROOT/'tests/compute_ring.c'),'-o',str(binary)],check=True)
            for lag in (0,70<<10,300<<10,1<<20,1290<<10,1700<<10):
                result=subprocess.run([str(binary),str(lag)],capture_output=True,text=True)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)
                self.assertIn('compute ring passed',result.stdout)
                print(result.stdout.splitlines()[0])


if __name__=='__main__':unittest.main()
