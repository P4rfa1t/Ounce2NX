#!/usr/bin/env python3
"""Repackage a built reference runtime with local HOME names and icons.

No game files, keys, or generated metadata are written to the public tree.
The original NSP, SD game.ini and shader overlay are not modified.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
GAME = Path('games/splatoon-raiders')


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('reference', type=Path)
    cli.add_argument('--icons', type=Path, required=True)
    cli.add_argument('--shader-overlay', type=Path, required=True)
    cli.add_argument('--out', type=Path, required=True)
    args = cli.parse_args()
    reference, output, icons = args.reference.resolve(), args.out.resolve(), args.icons.resolve()
    if output.exists():
        cli.error('output must be new')
    sys.path.insert(0, str(ROOT / 'scripts'))
    spec = importlib.util.spec_from_file_location('pack_game', ROOT / 'scripts/pack-game.py')
    packer = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(packer)
    profile = packer.read_profile(str(reference / GAME))
    local = packer.read_profile(str(ROOT / GAME))
    assert profile['title_id'] == local['title_id'], 'wrapper title ID changed'
    profile.update({k: v for k, v in local.items() if k.startswith('name.')})
    profile['icon_dir'] = str(icons)
    assert (reference / 'config/game.npdm.json').read_bytes() == (ROOT / 'config/game.npdm.json').read_bytes()
    nso = reference / 'build/o2n-game.nso'
    packer.check_runtime_uam(str(nso))
    keyset = packer.o2n_profile.user_path(os.environ.get('O2N_KEYS', '')) or str(Path.home() / '.switch/prod.keys')
    if not Path(keyset).is_file():
        cli.error('provide O2N_KEYS from your own console')
    os.environ.pop('O2N_WRAPPER_SHADER_FIX', None)
    output.mkdir(parents=True, exist_ok=False)
    titles = output / 'titles'
    titles.mkdir()
    dest = titles / (packer.o2n_profile.title_name(profile['name'], profile['folder']) + '.nsp')
    with tempfile.TemporaryDirectory(dir=output) as temp:
        packer._pack_in_work(profile, profile['title_id'], str(nso), packer.host_tool('npdmtool'),
                             packer.host_tool('nacptool'), packer.host_tool('hacbrewpack', devkitpro=False),
                             keyset, str(dest), temp)
        control = Path(temp) / 'control'
        nacp = (control / 'control.nacp').read_bytes()
        assert len(nacp) == 0x4000 and struct.unpack_from('<I', nacp, 0x302c)[0] == 0xffff
        assert struct.unpack_from('<Q', nacp, 0x3078)[0] == profile['title_id']
        staged = packer.control_icons(profile)
        assert len(staged) == 16
        for name, data in staged.items():
            assert (control / name).read_bytes() == data
        for i, language in enumerate(packer.o2n_profile.NACP_LANGUAGES):
            name = nacp[i * 0x300:i * 0x300 + 0x200].split(b'\0', 1)[0].decode('utf-8')
            assert name == profile.get('name.' + language, profile['name']), language
        data = dest.read_bytes()
        magic, count, strings = struct.unpack_from('<4sII', data)
        assert magic == b'PFS0' and count == 3
        start = 16 + count * 24
        for i in range(count):
            off, size, name = struct.unpack_from('<QQI', data, 16 + i * 24)
            end = start + strings + off + size
            assert end <= len(data) and sha(data[end - size:end])[:32] == data[start + name:start + name + 32].decode()
        record = json.loads(Path(str(dest) + '.json').read_text(encoding='utf-8'))
        assert record['runtime'] == sha(nso.read_bytes())
        assert record['inputs']['localized_icons'] == {k: sha(v) for k, v in staged.items()}
        print('Control staging verified: 16 titles, 16 icons, original save owner and runtime')
    shutil.copyfile(reference / 'game.ini', output / 'game.ini')
    shutil.copyfile(args.shader_overlay, output / 'shaders.fix.pack')
    for path in (nso, reference / 'build/o2n-game.elf'):
        shutil.copyfile(path, output / path.name)
    (output / 'SHA256SUMS').write_bytes(''.join(sha(p.read_bytes()) + '  ' + p.relative_to(output).as_posix() + '\n'
                                               for p in sorted(output.rglob('*'))
                                               if p.is_file() and p.suffix != '.lock').encode())
    print('NSP Build', nso.read_bytes()[64:72].hex(), 'bytes', dest.stat().st_size, 'SHA-256', sha(dest.read_bytes()))


if __name__ == '__main__':
    main()
