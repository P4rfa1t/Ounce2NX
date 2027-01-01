#!/usr/bin/env python3
"""Package the runtime lab or the standalone test application, using local Switch tools."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import tempfile
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
STANDALONE = 0x0100F04D4C414000
RUNTIME_LAB = 0x0100F04D4C416000
FOLDER = 'o2n-runtime-lab'


def icon(path, runtime=False):
    image = Image.new('RGB', (256, 256), '#0b1a2e')
    draw = ImageDraw.Draw(image)
    for x in range(44, 220, 24):
        draw.rounded_rectangle((x, 36, x + 9, 74), 3, '#75e1dc')
        draw.rounded_rectangle((x, 133, x + 9, 171), 3, '#75e1dc')
    draw.rounded_rectangle((23, 55, 233, 152), 18, '#156479', '#75e1dc', 4)
    for i in range(4):
        x = 39 + i * 47
        draw.rounded_rectangle((x, 73, x + 36, 133), 6, '#0b1a2e')
        draw.rounded_rectangle((x + 6, 119 - 12 * i, x + 30, 126), 2, '#fcbd62' if i == 3 else '#75e1dc')
    font = ImageFont.load_default(size=33)
    draw.text((128, 209), 'O2N LAB' if runtime else 'MEM LAB', font=font, fill='white', anchor='mm', stroke_width=1)
    image.save(path, format='JPEG', quality=94, subsampling=0)


def verify(package):
    data = package.read_bytes()
    magic, count, strings = struct.unpack_from('<4sII', data)
    if magic != b'PFS0' or not 3 <= count <= 8:
        raise ValueError('invalid NSP container')
    names = 16 + 24 * count
    start = names + strings
    files = []
    for i in range(count):
        offset, size, name = struct.unpack_from('<QQI', data, 16 + i * 24)
        label = data[names + name:start].split(b'\0')[0].decode('ascii')
        content = data[start + offset:start + offset + size]
        if len(content) != size or not size or not label.endswith('.nca') or not label.startswith(hashlib.sha256(content).hexdigest()[:32]):
            raise ValueError('NCA length or content ID mismatch')
        files.append(label)
    if len(set(files)) != count or sum(n.endswith('.cnmt.nca') for n in files) != 1:
        raise ValueError('missing or duplicate content')
    return hashlib.sha256(data).hexdigest(), files


def guest_module(build, nso_segments):
    # elf2nso preserves both tables in RO but leaves their directory empty.
    elf = (build / 'guest.elf').read_bytes()
    data = bytearray((build / 'main').read_bytes())
    image = nso_segments(build / 'main')
    text_size = struct.unpack_from('<I', data, 0x18)[0]
    ro, length = struct.unpack_from('<II', data, 0x24)
    section = struct.unpack_from('<Q', elf, 40)[0]
    stride, count = struct.unpack_from('<HH', elf, 58)
    sections = [struct.unpack_from('<IIQQQQIIQQ', elf, section + i * stride) for i in range(count)]
    symbols, = [entry for entry in sections if entry[1] == 11]
    strings = sections[symbols[6]]
    for offset, entry in [(0x90, strings), (0x98, symbols)]:
        addr, file_offset, size = entry[3:6]
        pos = text_size + addr - ro
        if not (ro <= addr < addr + size <= ro + length and
                elf[file_offset:file_offset + size] == image[pos:pos + size]):
            raise ValueError('guest ELF and NSO tables disagree')
        struct.pack_into('<II', data, offset, addr - ro, size)
    if b'nvnBootstrapLoader\0' not in image or b'O2N-LAB guest main entered' not in image:
        raise ValueError('unexpected guest')
    return bytes(data)


def entry_module():
    # This self-relocating libnx main has no imports. Branch to the next
    # module, preserving x0, the game thread handle in x1 and the return LR.
    header = bytearray(256)
    header[:4] = b'NSO0'
    struct.pack_into('<I', header, 12, 0x38)
    segments = [struct.pack('<I', 0x14000000 | (0x3000 // 4)), b'O2N lab entry\0', bytes(8)]
    body = b''
    for i, segment in enumerate(segments):
        struct.pack_into('<III', header, 16 + i * 16, 256 + len(body), i * 4096, len(segment))
        struct.pack_into('<I', header, 96 + i * 4, len(segment))
        header[160 + 32 * i:192 + 32 * i] = hashlib.sha256(segment).digest()
        body += segment
    header[64:96] = hashlib.sha256(body).digest()
    return bytes(header) + body


def stage_resources(work, base):
    # Single file at image offset 0x200. Guest checks every word on read.
    source = work / 'lab-input'
    source.mkdir()
    with (source / 'zones.bin').open('wb') as stream:
        for page in range(8192):
            sector = struct.pack('<4I', page, page ^ 0xffffffff, page * 7919, 0x3342414c)
            stream.write(sector * 256)
    # Embedded titles serve numbered parts through the title's IStorage.
    # The .o2n-img loader opens its chunks on the SD filesystem instead.
    parts = work / 'lab-parts'
    subprocess.run([sys.executable, '-I', '-B', ROOT / 'tools/host/o2n_romfs_pack.py',
                    '--pack', source, parts], check=True)
    packed = base / 'romfs.o2n-pack'
    packed.mkdir()
    for name in ('index', '0'):
        shutil.copyfile(parts / name, packed / name)
    if ((base / 'romfs.o2n-img').exists() or not (packed / 'index').stat().st_size
            or (packed / '0').read_bytes() != (source / 'zones.bin').read_bytes()):
        raise ValueError('invalid embedded RomFS pack')


def stage_shaders(work, game):
    sh = runpy.run_path(str(ROOT / 'tools/host/o2n_shpack.py'))
    uam = ROOT / 'external/bin' / ('o2n-uam.exe' if os.name == 'nt' else 'o2n-uam')
    entries = {}
    # Mirrors the guest's synthetic registration records. The only executed
    # code is the pair of DKSH modules built from the lab GLSL below.
    head = struct.pack('<II56xII', 0x98761234, 0xc9, 256, 256)
    for lane, (kind, stage) in enumerate([('vert', 'vs'), ('frag', 'ps')]):
        out = work / f'city.{kind}.dksh'
        subprocess.run([uam, '-s', kind, '-o', out, ROOT / f'src/memlab/city.{kind}'], check=True)
        dksh = out.read_bytes()
        if not sh['valid_dksh'](dksh):
            raise ValueError('invalid lab shader')
        blob = sh['entry']({'stage': stage}, dksh)[0]
        for pair in range(1024):
            code = struct.pack('<II248x', 0x3342414c, 2 * pair + lane)
            key = hashlib.sha256(head + code).hexdigest()[:16]
            entries[key] = blob
    if len(entries) != 2048:
        raise ValueError('duplicate lab key')
    keys = sorted(entries)
    sh['write_part'](game / 'shaders.pack', keys, [entries[k] for k in keys])


def stage_runtime(work, build, pack):
    top = work / 'romfs/ounce2nx'
    exefs = top / 'game/base/exefs'
    exefs.mkdir(parents=True)
    stage_resources(work, exefs.parent)
    stage_shaders(work, top / 'game')
    guest = guest_module(build, pack['o2n_nso'].nso_segments)
    (exefs / 'main').write_bytes(guest)
    (exefs / 'rtld').write_bytes(entry_module())
    shutil.copyfile(work / 'exefs/main.npdm', exefs / 'main.npdm')
    profile = (ROOT / 'config/runtime-lab.ini').read_bytes()
    ini = f'title_id = 0x{RUNTIME_LAB:016x}\n'.encode() + profile
    (top / 'game/game.ini').write_bytes(ini)
    pack['write_packed_ini'](str(top), dict(folder=FOLDER, title_id=RUNTIME_LAB), ini, [], '')
    (top / 'build').write_bytes((pack['ini_stamp'](ini) + '\n').encode())
    # Leave the user's settings NRO alone. packed_install treats it as optional.
    return guest[64:84].hex()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', action='store_true', help='run the synthetic guest under o2n-game')
    parser.add_argument('--host', type=Path, help='specific o2n-game NSO for a runtime build')
    args = parser.parse_args()
    runtime = args.runtime
    if args.host and not runtime:
        parser.error('--host requires --runtime')
    pack = runpy.run_path(str(ROOT / 'scripts/pack-game.py'))
    keys = Path(os.environ.get('O2N_KEYS') or Path.home() / '.switch/prod.keys').resolve()
    if not keys.is_file() or ROOT in keys.parents:
        raise SystemExit('Set O2N_KEYS to your own external keyset')
    versions = re.findall(r'#define LAB_VERSION "([0-9.]+)"', (ROOT / 'src/memlab/lab.h').read_text(encoding='utf8'))
    version = versions[int(runtime)]
    build = ROOT / ('build/runtime-lab' if runtime else 'build/memlab-switch')
    program = RUNTIME_LAB if runtime else STANDALONE
    nso = (args.host or ROOT / 'build/o2n-game.nso') if runtime else build / 'main'
    segments = pack['o2n_nso'].nso_segments(nso)
    markers = (b'entering %s at', b'nvnBootstrapLoader', b'memory pressure:') if runtime else (
        b'O2N-MemoryLab', b'probe_begin', b'sd_read_crc', b'page_mismatch')
    if any(s not in segments for s in markers):
        raise ValueError('unexpected host NSO')
    identity = nso.read_bytes()[0x40:0x54].hex()
    title = 'O2N Runtime Lab' if runtime else 'O2N Memory Lab'
    out = build / f'{title.replace(" ", "-")}-{version}-{identity[:8]}.nsp'
    suffix = '.exe' if os.name == 'nt' else ''
    with tempfile.TemporaryDirectory(prefix='o2n-memlab-pack-') as tmp:
        work = Path(tmp)
        for folder in ('exefs', 'control', 'nsp', 'tmp', 'nca', 'backup'):
            (work / folder).mkdir()

        def run(tool, *args):
            local = ROOT / 'external/bin' / (tool + suffix)
            cmd = local if local.exists() else tool
            result = subprocess.run([cmd, *args], cwd=work, capture_output=True, timeout=120)
            if result.returncode:
                raise SystemExit(f'{tool} failed with exit {result.returncode}')

        template = json.loads((ROOT / 'config/game.npdm.json').read_text(encoding='utf8'))
        template['name'] = 'o2n-memlab'
        for field in ('program_id', 'program_id_range_min', 'program_id_range_max'):
            template[field] = f'0x{program:016X}'
        if not runtime:
            template['service_host'] = []
            template['service_access'] = ['appletOE', 'apm', 'apm:p', 'fsp-srv', 'hid', 'nvdrv', 'nvdrv:a', 'set',
                                          'set:sys', 'sm:', 'time:u', 'vi:u', 'vi:m', 'vi:s', 'audout:u']
            for cap in template['kernel_capabilities']:
                if cap['type'] == 'syscalls':
                    cap['value'] = {k: v for k, v in cap['value'].items() if int(v, 16) < 0x70}
        (work / 'npdm.json').write_text(json.dumps(template), encoding='utf8')
        run('npdmtool', 'npdm.json', 'exefs/main.npdm')
        npdm = (work / 'exefs/main.npdm').read_bytes()
        if npdm[:4] != b'META' or npdm.count(struct.pack('<Q', program)) < 3:
            raise ValueError('incorrect application metadata')
        shutil.copyfile(nso, work / 'exefs/main')
        romfs = ['--noromfs']
        if runtime:
            guest_id = stage_runtime(work, build, pack)
            print('Guest', guest_id)
            out = out.with_name(out.stem + '-' + guest_id[:8] + '.nsp')
            romfs = ['--romfsdir', work / 'romfs']
        nacp = work / 'control/control.nacp'
        run('nacptool', '--create', title, 'Ounce2NX', version, nacp, f'--titleid={program:016x}')
        pack['fix_nacp'](nacp, program, {'name.zh-Hans': 'O2N 运行时内存测试', 'name.zh-Hant': 'O2N 執行階段記憶體測試'} if runtime else {'name.zh-Hans': 'O2N 内存压力测试', 'name.zh-Hant': 'O2N 記憶體壓力測試'})
        control = bytearray(nacp.read_bytes())
        control[0x3025] = 0  # No startup user selection or save data.
        for _, offset in pack['SAVE_FIELDS']:
            struct.pack_into('<Q', control, offset, 0)
        nacp.write_bytes(control)
        icon(work / 'control/icon_AmericanEnglish.dat', runtime)
        with tempfile.TemporaryDirectory(prefix='o2n-keys-') as keydir:
            run('hacbrewpack', '-k', pack['hbp_keyset'](str(keys), keydir), '--titleid', f'{program:016x}',
                '--exefsdir', work / 'exefs', '--controldir', work / 'control', *romfs, '--nologo',
                '--nspdir', work / 'nsp', '--tempdir', work / 'tmp', '--ncadir', work / 'nca', '--backupdir', work / 'backup')
        if runtime:
            staged = build / 'stage' / guest_id[:8]
            for folder in ('exefs', 'romfs', 'control'):
                shutil.copytree(work / folder, staged / folder, dirs_exist_ok=True)
            if (staged / 'exefs/main').read_bytes() != nso.read_bytes():
                raise ValueError('runtime main mismatch')
        package, = (work / 'nsp').glob('*.nsp')
        digest, files = verify(package)
        if out.exists() and verify(out)[0] != digest:
            raise FileExistsError(out)
        shutil.copyfile(package, out)
        if verify(out)[0] != digest:
            raise ValueError('package changed during copy')
        print(out.relative_to(ROOT), out.stat().st_size, 'bytes', len(files), 'NCA')
        print('Build', identity, 'SHA256', digest)


if __name__ == '__main__':
    main()
