#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Makes limitlessNX's network pack from your own Lossless.dll.

limitlessNX ships no part of Lossless Scaling. Its frame generation network
(LSFG3) runs on weights this tool takes from the Lossless.dll of your own
copy of Lossless Scaling (Steam) and bakes into limitlessNX's own shaders.

  python3 tools/lsfg_convert.py --dll "<Steam>/steamapps/common/Lossless Scaling/Lossless.dll"
  python3 tools/lsfg_convert.py --info limitlessnx-network.pack

The pack (limitlessnx-network.pack) goes on the SD card; where depends on
what uses it (docs/integration.md). The DLL is only read, never run."""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from lsfg_convert import abi, convert, known, pack  # noqa: E402


def good(source, mods):
    """Check the same module names and DKSH headers as --dll. Compilers vary."""
    ref = known.KNOWN.get(source.hex())
    if ref is None or mods.keys() != ref['glsl'].keys():
        return False
    try:
        for name, data in mods.items():
            convert.check_dksh(name, data)
    except convert.ConvertError:
        return False
    return True


def info(version, source, mods):
    ref = known.KNOWN.get(source.hex())
    text = '%d modules, shader set %s (%s), ' % (
        len(mods), source.hex()[:16], ref['label'] if ref else 'not known to this converter')
    if version != abi.abi():
        return text + 'made by another limitlessNX version: convert again'
    if not good(source, mods):
        return text + 'its modules are not the ones this converter makes: convert again'
    return text + 'made by this converter'


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--dll', help='your Lossless.dll')
    ap.add_argument('--out', default='limitlessnx-network.pack', help='the pack to write')
    ap.add_argument('--uam', help='uam to compile with (default: o2n-uam where limitlessNX '
                    'or Ounce2NX keeps it, or on PATH)')
    ap.add_argument('--glsl-dir', help='also write the baked GLSL here')
    ap.add_argument('--info', metavar='PACK', help='describe a pack and stop')
    a = ap.parse_args()
    try:
        if a.info:
            with open(a.info, 'rb') as f:
                data = f.read()
            version, source, mods = pack.read(data)
            # pack.read returns a dict, so repeated names would hide extra entries.
            if len(mods) != struct.unpack_from('<I', data, 20)[0]:
                raise pack.PackError('duplicate module name')
            print(a.info + ': ' + info(version, source, mods))
            return 0 if version == abi.abi() and good(source, mods) else 1
        if not a.dll:
            ap.error('give --dll (or --info)')
        with open(a.dll, 'rb') as f:
            dll = f.read()
        data = convert.convert(dll, convert.find_uam(a.uam), a.glsl_dir)
        with open(a.out, 'wb') as f:
            f.write(data)
        print('wrote %s (%d KiB)' % (a.out, (len(data) + 1023) // 1024))
        return 0
    except (OSError, convert.ConvertError, pack.PackError) as e:
        print('lsfg_convert: %s' % e, file=sys.stderr)
        return 1
    except MemoryError:
        print('lsfg_convert: out of memory (is that Lossless.dll damaged?)', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
