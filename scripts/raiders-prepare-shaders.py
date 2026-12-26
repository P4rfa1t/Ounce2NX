"""Compile the pinned fork's MIT replacements with bindings from the local dump."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve()
ROOT = HERE.parents[1] if HERE.parent.name == 'scripts' else HERE.parents[2]
sys.path.insert(0, str(ROOT / 'tools/host'))
import o2n_shpack as pack


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('glsl_dir', type=Path)
    cli.add_argument('--out', type=Path)
    cli.add_argument('--reference', type=Path, default=ROOT, help='raiders-reference.py output')
    cli.add_argument('--uam', default='o2n-uam')
    args = cli.parse_args()
    src = args.reference / 'games/splatoon-raiders/custom_shaders'
    out = args.out or args.glsl_dir.parent / 'custom_shaders'
    rows = re.findall(r'^shader_swap = (?:@\S+ )?([0-9a-f]{16}) ([0-9a-f]{16}) ',
                      (args.reference / 'game.ini').read_text(encoding='utf-8'), re.M)
    if len(rows) != 5 or len(set(k for _, k in rows)) != 5:
        raise ValueError('expected five distinct replacement keys')
    entries = {}
    with tempfile.TemporaryDirectory() as tmp:
        for key, target in sorted(rows):
            meta = json.loads((args.glsl_dir / (key + '.json')).read_text(encoding='utf-8'))
            if meta['stage'] != 'ps' or meta['key'].lower() != key:
                raise ValueError('wrong source stage or key: ' + key)
            dest = Path(tmp) / (target + '.dksh')
            subprocess.run([args.uam, '-s', 'frag', '-o', str(dest), str(src / (target + '.glsl'))],
                           check=True)
            data = dest.read_bytes()
            if not pack.valid_dksh(data):
                raise ValueError('invalid shader: ' + target)
            blob, _, dropped = pack.entry(meta, data)
            if dropped or bytes(pack.entry_dksh(blob)) != data:
                raise ValueError('invalid bindings: ' + target)
            entries[target] = blob
        keys = sorted(entries)
        path = Path(tmp) / 'shaders.fix.pack'
        pack.write_part(str(path), keys, [entries[key] for key in keys])
        if pack.read_pack(str(path))[0] != entries:
            raise ValueError('shader overlay readback failed')
        out.mkdir(parents=True, exist_ok=True)
        with (out / path.name).open('xb') as fp:
            fp.write(path.read_bytes())
        for k in keys:
            if not (out / (k + '.glsl')).exists():
                shutil.copyfile(src / (k + '.glsl'), out / (k + '.glsl'))
        print('Verified five Raiders replacements')


if __name__ == '__main__':
    main()
