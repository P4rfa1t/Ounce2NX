"""Texture descriptors whose memory pool the game gave back (include/o2n/staledesc.h)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class StaleDesc(unittest.TestCase):
    def test_every_descriptor_of_a_gone_pool_is_handed_over_once(self):
        with tempfile.TemporaryDirectory() as directory:
            binary=Path(directory)/'staledesc'
            subprocess.run(['cc','-O1','-g','-Wall','-Werror','-fsanitize=address,undefined','-I',str(ROOT/'include'),
                            str(ROOT/'tests/staledesc.c'),'-o',str(binary)],check=True)
            result=subprocess.run([str(binary)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertIn('staledesc passed',result.stdout)


if __name__=='__main__':unittest.main()