# SPDX-License-Identifier: MIT
"""The conversion: Lossless.dll -> shader modules -> weights -> baked GLSL ->
DKSH (uam) -> network pack. The shader modules are LSFG3's SPIR-V when the
DLL has it (extract.py), else its Direct3D shaders (lsfg3_dxbc.py)."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from . import abi, bake, dxbc, extract, generate, known, lsfg3_dxbc, pack, pe

FIRST, LAST = 352, 400
DX_FIRST, DX_LAST = lsfg3_dxbc.FIRST, lsfg3_dxbc.LAST
PREFIX = {'quality': 'q', 'perf': 'p'}
DKSH_MAGIC = 0x48534B44


class ConvertError(Exception):
    pass


def modules(dll):
    """The DLL's 49 frame generation shader modules, {id: SPIR-V bytes}."""
    try:
        res = pe.rcdata(dll, range(FIRST, LAST + 1))
    except pe.PeError as e:
        raise ConvertError(str(e)) from None
    mods = {i: res[i] for i in range(FIRST, LAST + 1) if i in res}
    if len(mods) != LAST - FIRST + 1:
        raise ConvertError('this DLL has no LSFG3 shader set (resources %d..%d): is it '
                           'Lossless Scaling\'s Lossless.dll?' % (FIRST, LAST))
    for i, b in mods.items():
        if b[:4] != b'\x03\x02\x23\x07':
            raise ConvertError('resource %d is not SPIR-V' % i)
    return mods


def source_id(mods):
    h = hashlib.sha256()
    for i in range(FIRST, LAST + 1):
        h.update(struct.pack('<II', i, len(mods[i])) + mods[i])
    return h.digest()


def dxbc_modules(dll):
    """The DLL's 49 frame generation shaders in Direct3D form, {id: DXBC bytes}."""
    try:
        res = pe.rcdata(dll, range(DX_FIRST, DX_LAST + 1))
    except pe.PeError as e:
        raise ConvertError(str(e)) from None
    mods = {i: res[i] for i in range(DX_FIRST, DX_LAST + 1) if i in res}
    if len(mods) != DX_LAST - DX_FIRST + 1:
        raise ConvertError('this DLL has no LSFG3 shader set (resources %d..%d or %d..%d): is '
                           'it Lossless Scaling\'s Lossless.dll?' % (FIRST, LAST, DX_FIRST,
                                                                      DX_LAST))
    for i, b in mods.items():
        if b[:4] != b'DXBC':
            raise ConvertError('resource %d is not a Direct3D shader' % i)
    return mods


def source_id_dxbc(mods):
    """The Direct3D shader set's id, like source_id() over DX_FIRST..DX_LAST."""
    h = hashlib.sha256()
    for i in range(DX_FIRST, DX_LAST + 1):
        h.update(struct.pack('<II', i, len(mods[i])) + mods[i])
    return h.digest()


def shader_set(dll):
    """(source id, function returning params) of the DLL's LSFG3 shaders: the
    SPIR-V modules when it has them all, else the Direct3D ones."""
    try:
        spirv = pe.rcdata(dll, range(FIRST, LAST + 1))
    except pe.PeError as e:
        raise ConvertError(str(e)) from None
    if len(spirv) == LAST - FIRST + 1:
        mods = modules(dll)
        return source_id(mods), lambda: extract.extract(mods)
    mods = dxbc_modules(dll)

    def params():
        try:
            return lsfg3_dxbc.params(mods)
        except (lsfg3_dxbc.MapError, dxbc.DxbcError) as e:
            raise ConvertError(str(e)) from None
    return source_id_dxbc(mods), params


def glsl(mods):
    """{module name: baked GLSL} for the 46 network kernels."""
    return baked(extract.extract(mods))


def baked(params):
    """{module name: baked GLSL} for the 46 network kernels, from params."""
    templates, blobs, manifest = generate.generate(params)
    out = {}
    for mode, prefix in PREFIX.items():
        data = blobs[mode]
        for slname, sl in manifest['modes'][mode]['slices'].items():
            k = sl['kernel']
            floats = list(struct.unpack_from('<%df' % (sl['size'] // 4), data, sl['offset']))
            out['%s__%s_%s' % (k, prefix, slname)] = bake.bake(k, templates[k], floats)
    return out


def find_uam(given=None):
    """The uam to compile with: given (--uam), LIMITLESS_UAM, O2N_UAM, then the
    o2n-uam limitlessNX or Ounce2NX keeps, then PATH. A path given by hand
    that is no file is an error, not skipped."""
    for how, c in (('--uam', given), ('LIMITLESS_UAM', os.environ.get('LIMITLESS_UAM')),
                   ('O2N_UAM', os.environ.get('O2N_UAM'))):
        if c:
            if not Path(c).is_file():
                raise ConvertError('%s names %s, which is no file' % (how, c))
            return c
    exe = '.exe' if sys.platform == 'win32' else ''
    tools = Path(__file__).resolve().parent.parent
    for rel in ('bin/o2n-uam', '../../../external/bin/o2n-uam'):
        c = tools / (rel + exe)
        if c.is_file():
            return str(c)
    c = shutil.which('o2n-uam' + exe)
    if c:
        return c
    raise ConvertError('no uam found: give --uam (Ounce2NX builds o2n-uam with '
                       '"make shader-tools"; its toolkit has it in external/bin/)')


def check_dksh(name, b):
    if len(b) < 24:
        raise ConvertError('uam wrote a short file for ' + name)
    magic, hsz, csz, code, poff, nprog = struct.unpack_from('<6I', b)
    if magic != DKSH_MAGIC or hsz != 24 or nprog != 1 or csz + code != len(b) or not code:
        raise ConvertError('uam wrote a bad DKSH for ' + name)


def compile_all(sources, uam):
    # o2n-uam reads O2N_UAM_* settings that change its code: never pass them.
    env = {k: v for k, v in os.environ.items() if not k.startswith('O2N_UAM_')}
    with tempfile.TemporaryDirectory(prefix='lsfg_convert_', ignore_cleanup_errors=True) as tmp:
        tmp = Path(tmp)

        def one(name):
            (tmp / (name + '.comp.glsl')).write_bytes(sources[name].encode())
            try:
                # Bare names in tmp: no user path reaches uam's command line.
                r = subprocess.run([uam, '-s', 'comp', '-o', name + '.dksh', name + '.comp.glsl'],
                                   cwd=tmp, env=env, capture_output=True)
            except OSError as e:
                raise ConvertError('cannot run %s (is it a uam for this system?): %s' % (uam, e))
            dst = tmp / (name + '.dksh')
            if r.returncode != 0 or not dst.is_file():
                msg = (r.stderr or r.stdout).decode('utf-8', 'replace')[-400:]
                raise ConvertError('uam failed on %s: %s' % (name, msg))
            b = dst.read_bytes()
            check_dksh(name, b)
            return name, b

        with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as ex:
            return dict(ex.map(one, sorted(sources)))


def uam_code(uam):
    """sha256 over limitlessNX's own shaders as this uam compiles them: tells
    without a Lossless.dll whether known.py's lists are for it."""
    here = Path(__file__).resolve().parent.parent.parent / 'src' / 'shaders'
    dksh = compile_all({p.name[:-len('.comp.glsl')]: p.read_text()
                        for p in here.glob('*.comp.glsl')}, uam)
    h = hashlib.sha256()
    for name in sorted(dksh):
        h.update(name.encode() + b'\0' + hashlib.sha256(dksh[name]).digest())
    return h.hexdigest()


def convert(dll, uam, glsl_dir=None, log=print):
    src, params = shader_set(dll)
    ref = known.KNOWN.get(src.hex())
    if ref is None:
        raise ConvertError('unknown shader set %s: this Lossless.dll version is not supported '
                           'yet (known: %s)' % (src.hex()[:16], ', '.join(
                               v['label'] for v in known.KNOWN.values()) or 'none'))
    log('shader set %s (%s)' % (src.hex()[:16], ref['label']))
    sources = baked(params())
    if set(sources) != set(ref['glsl']):
        raise ConvertError('the converter made other modules than expected')
    bad = [n for n, s in sources.items()
           if hashlib.sha256(s.encode()).hexdigest() != ref['glsl'][n]]
    if bad:
        raise ConvertError('%d baked shaders differ from the reference (%s ...): the '
                           'conversion is wrong; nothing written' % (len(bad), bad[0]))
    if glsl_dir:
        d = Path(glsl_dir)
        d.mkdir(parents=True, exist_ok=True)
        for n, s in sources.items():
            (d / (n + '.comp.glsl')).write_text(s)
    log('46 shaders baked and checked; compiling with %s' % uam)
    dksh = compile_all(sources, uam)
    bad = [n for n, b in dksh.items() if hashlib.sha256(b).hexdigest() != ref['dksh'].get(n)]
    if bad:
        raise ConvertError('%s made other code for %d modules (%s ...) than the o2n-uam '
                           'limitlessNX is tested with: use Ounce2NX\'s o2n-uam ("make '
                           'shader-tools" or its toolkit); nothing written' % (
                               uam, len(bad), bad[0]))
    return pack.write(dksh, abi.abi(), src)
