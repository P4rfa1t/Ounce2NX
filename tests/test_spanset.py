"""Execute the span set (o2n/spanset.h) past its own array under sanitizers."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class SpanSet(unittest.TestCase):
    def test_grows_finds_drops_and_stops_at_the_maximum(self):
        with tempfile.TemporaryDirectory() as directory:
            binary=Path(directory)/'spanset'
            subprocess.run(['cc','-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',
                            '-I',str(ROOT/'include'),str(ROOT/'tests/spanset_grow.c'),
                            str(ROOT/'src/common/spanset.c'),'-o',str(binary)],check=True)
            # The arrays a set grows out of stay allocated by design (a reader may still be in one).
            env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0')
            result=subprocess.run([str(binary)],capture_output=True,text=True,env=env)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertIn('spanset passed',result.stdout)


if __name__=='__main__':unittest.main()
