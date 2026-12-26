#!/usr/bin/env python3
"""Prepare a separate Raiders comparison build from a pinned local Git mirror.

The output must be new. Never overlay the multi-game source or its SD settings.
"""
import argparse
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[1]
REV = '5bccd710f8f3e70477d7078f3411eb0eb1f37f9c'
GAME = Path('games/splatoon-raiders')


def change(path, old, new):
    text = path.read_text(encoding='utf-8')
    if text.count(old) != 1:
        raise ValueError(f'unexpected source: {path}: {old!r}')
    path.write_bytes(text.replace(old, new).encode())


def replace_section(path, first, after, replacement):
    text = path.read_text(encoding='utf-8')
    start = text.index(first)
    end = text.index(after, start + len(first))
    change(path, text[start:end], replacement)


def lazy_framebuffers(out):
    service = out / 'src/runtime/gfx_service.c'
    hooks = out / 'src/runtime/gfx.c'
    header = out / 'include/o2n/gfx.h'
    # Opening a layer must not request a black frame before NVN takes it.
    replace_section(hooks, "/* The game's layer gets its first frame once", '/* --- nv ', '')
    change(hooks, '    show_hook_colour("nvnBootstrapLoader");', '''    if (!__atomic_load_n(&g_o2n_gfx.window, __ATOMIC_ACQUIRE)) {
        open_layer("nvnBootstrapLoader");
    }''')
    change(hooks, '    show_hook_colour(from);\n', '')
    change(hooks, '    *out = g_o2n_gfx.window;',
           '    *out = __atomic_load_n(&g_o2n_gfx.window, __ATOMIC_ACQUIRE);')
    change(hooks, '(uintptr_t)g_o2n_gfx.window);', '(uintptr_t)*out);')
    # Only the service thread owns the optional solid-colour framebuffer.
    replace_section(service, '    if (!g_cur) {', '    u64 start = armGetSystemTick();', '''    if (g_o2n_gfx.nvn_window) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    if (!g_cur) {
        bool game = g_o2n_gfx.window != NULL;
        if (!game && !o2n_gfx_ensure_boot_window()) {
            return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
        }
        NWindow *win = game ? &g_game_win : nwindowGetDefault();
        if (!nwindowIsValid(win)) {
            return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
        }
        Framebuffer *fb = game ? &g_game_fb : &g_boot_fb;
        Result create = framebufferCreate(fb, win, FB_WIDTH, FB_HEIGHT,
                                          PIXEL_FORMAT_RGBA_8888, FB_COUNT);
        if (R_FAILED(create)) {
            O2N_ERR("gfx: optional %s framebuffer: 0x%x", game ? "game" : "boot", create);
            return create;
        }
        g_cur = fb;
    }
''')
    replace_section(service, '    rc = framebufferCreate(&g_game_fb,', "/* The game window's buffer event", '''    if (g_cur == &g_boot_fb) {
        framebufferClose(g_cur);
        g_cur = NULL;
    }
    __atomic_store_n(&g_o2n_gfx.window, &g_game_win, __ATOMIC_RELEASE);
    O2N_INFO("gfx: game layer %lu open (binder %u), uptime %lu ms",
             (unsigned long)layer_id, payload[2], uptime_ms());
    return 0;
}

''')
    replace_section(service, '    NWindow *win = nwindowGetDefault();',
                    '    drop_kept();\n    int core =', '')
    change(service, '        framebufferClose(&g_boot_fb);\n', '')
    change(service, '    g_cur = &g_boot_fb;\n', '')
    replace_section(service, '    O2N_INFO("gfx: aruid 0x%lx;', '    return true;', '''    O2N_INFO("gfx: aruid 0x%lx; framebuffer on demand; service thread up "
             "(priority %d, cores 0x%x, ideal core %d)",
             (unsigned long)g_aruid, SERVICE_PRIORITY, mask, core);
''')
    # The DLC preflight and allocator must use the same startup budget.
    replace_section(service, '    /* framebufferCreate: rows padded', 'uint32_t o2n_nv_status(', '''    *fb = 0;
    *tmem = __nx_nv_transfermem_size;
    return *tmem;
}

static void *g_kept;
static size_t g_kept_size;

bool o2n_gfx_keep_heap(void)
{
    void *p = memalign(0x1000, __nx_nv_transfermem_size);
    if (!p) {
        return false;
    }
    g_kept_size = __nx_nv_transfermem_size;
    __atomic_store_n(&g_kept, p, __ATOMIC_RELEASE);
    return true;
}

bool o2n_gfx_heap_kept(void)
{
    return __atomic_load_n(&g_kept, __ATOMIC_ACQUIRE) != NULL;
}

void *__libnx_aligned_alloc(size_t alignment, size_t size)
{
    size = (size + alignment - 1) & ~(alignment - 1);
    if (alignment <= 0x1000 && size == g_kept_size) {
        void *p = __atomic_exchange_n(&g_kept, NULL, __ATOMIC_ACQ_REL);
        if (p) {
            return p;
        }
    }
    return aligned_alloc(alignment, size);
}

static void drop_kept(void)
{
    free(__atomic_exchange_n(&g_kept, NULL, __ATOMIC_ACQ_REL));
}

''')
    change(header, 'service thread up and the framebuffer configured', 'service thread up')
    replace_section(header, '/* gfx_service.c, on the launcher', 'bool o2n_gfx_heap_kept(void);', '''/* Open driver services before game entry. Only SHOW needs a framebuffer. */
bool o2n_gfx_service_start(void);
/* Startup reserves driver transfer memory only. The framebuffer cost is zero. */
uint64_t o2n_gfx_start_heap(uint64_t *tmem, uint64_t *fb);
bool o2n_gfx_keep_heap(void);
''')


def bounded_pause_lock(out):
    header = out / 'include/o2n/reclaim.h'
    reclaim = out / 'src/runtime/reclaim.c'
    stall = out / 'src/runtime/stall.c'
    change(header, 'void o2n_pause_lock(void);', """void o2n_pause_lock(void);
/* Owner tags must have static storage duration. */
void o2n_pause_lock_as(const char *who);
bool o2n_pause_trylock_ms(uint32_t ms, const char *who);
const char *o2n_pause_owner(void);""")
    change(reclaim, 'static uint32_t g_pause_lock;', """static uint32_t g_pause_lock;
static const char *volatile g_pause_owner = "none";""")
    replace_section(reclaim, 'void o2n_pause_lock(void)',
                    'static uint64_t free_bytes(void)', """void o2n_pause_lock_as(const char *who)
{
    while (__atomic_exchange_n(&g_pause_lock, 1, __ATOMIC_ACQUIRE)) {
        svcSleepThread(1000000);
    }
    __atomic_store_n(&g_pause_owner, who, __ATOMIC_RELEASE);
}

void o2n_pause_lock(void)
{
    o2n_pause_lock_as("unknown");
}

bool o2n_pause_trylock_ms(uint32_t ms, const char *who)
{
    const uint64_t start = armGetSystemTick();
    const uint64_t timeout = armNsToTicks((uint64_t)ms * 1000000ull);
    while (__atomic_exchange_n(&g_pause_lock, 1, __ATOMIC_ACQUIRE)) {
        if (armGetSystemTick() - start >= timeout) {
            return false;
        }
        svcSleepThread(1000000);
        if (armGetSystemTick() - start >= timeout) {
            return false;
        }
    }
    __atomic_store_n(&g_pause_owner, who, __ATOMIC_RELEASE);
    return true;
}

const char *o2n_pause_owner(void)
{
    return __atomic_load_n(&g_pause_owner, __ATOMIC_ACQUIRE);
}

void o2n_pause_unlock(void)
{
    __atomic_store_n(&g_pause_owner, "none", __ATOMIC_RELEASE);
    __atomic_store_n(&g_pause_lock, 0, __ATOMIC_RELEASE);
}

""")
    change(reclaim, '    o2n_pause_lock();', '    o2n_pause_lock_as("reclaim");')
    # Change each pinned function separately, including its unique lock site.
    for tag in ('report', 'gap_sample', 'prof_start', 'prof_tick', 'play_tick',
                'relief_look', 'sv_pause'):
        text = stall.read_text(encoding='utf-8')
        start = text.index(' ' + tag + '(')
        end = text.index('\n}', start) + 2
        body = text[start:end]
        lock = re.compile(r'^( +)o2n_pause_lock\(\);[^\n]*$', re.M)
        if tag in ('relief_look', 'sv_pause'):
            replacement = r'\1o2n_pause_lock_as("' + tag + '");'
        else:
            replacement = (r'\1if (!o2n_pause_trylock_ms(500, "' + tag + r'")) {' + '\n' +
                           r'\1    O2N_INFO("stall: ' + tag +
                           r' skipped after 500 ms waiting for pause lock (owner: %s)", o2n_pause_owner());' + '\n' +
                           r'\1    return;' + '\n' + r'\1}')
        body_new, count = lock.subn(replacement, body)
        if count != 1:
            raise ValueError('unexpected pause lock site: ' + tag)
        change(stall, body, body_new)
    # Count only completed profile sampling rounds.
    change(stall, '    g_prof_ticks++;\n    if (!o2n_pause_trylock_ms(500, "prof_tick")) {',
           '    if (!o2n_pause_trylock_ms(500, "prof_tick")) {')
    change(stall, '    for (uint32_t t = 0; t < g_prof_nthreads; t++) {\n        prof_sample(t);',
           '    g_prof_ticks++;\n    for (uint32_t t = 0; t < g_prof_nthreads; t++) {\n        prof_sample(t);')


def prepare(mirror, out, *, a6=False):
    # Use the exact upstream blobs, not any files in a contributor's checkout.
    parts = ['LICENSE', 'app/Makefile', 'include', 'src/common', 'src/runtime',
             'src/game', GAME.as_posix(), 'third_party/deko3d', 'third_party/libvpx',
             'third_party/stb', 'third_party/limitlessnx', 'third_party/licenses']
    archive = subprocess.check_output(['git', '--git-dir', str(mirror), 'archive',
                                       '--format=tar', REV, '--', *parts])
    out.mkdir(parents=True, exist_ok=False)
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        for item in tar:
            if item.isdir():
                continue
            if not item.isfile() or not (out / item.name).resolve().is_relative_to(out.resolve()):
                raise ValueError(item.name)
            if item.name in ('src/runtime/lend.c', 'src/runtime/lend_stub.s'):
                continue
            dst = out / item.name
            dst.parent.mkdir(parents=True, exist_ok=True)
            with dst.open('xb') as fp:
                shutil.copyfileobj(tar.extractfile(item), fp)
    (out / 'config').mkdir()
    shutil.copyfile(ROOT / 'config/game.npdm.json', out / 'config/game.npdm.json')
    (out / 'scripts').mkdir()
    shutil.copy2(ROOT / 'scripts/runtime-build-id.sh', out / 'scripts/runtime-build-id.sh')
    (out / 'scripts/runtime-build-id.sh').chmod(0o755)
    # Reference build uses 16384 pools, cold pools and cardstore metadata
    # alongside 24 MiB nvdrv transfermem (~43 MiB at boot); 64 MiB gives ~21 MiB
    # headroom for dynamic texture/program blocks while saving 16 MiB vs 80 MiB.
    change(out / 'include/o2n/loader.h', '(80ULL << 20)', '(64ULL << 20)')
    # Keep ExecuteOnlyMemory support and stream NSOs within the 48 MiB heap.
    for module in ('nso', 'codec'):
        for path in (f'include/o2n/{module}.h', f'src/common/{module}.c'):
            shutil.copyfile(ROOT / path, out / path)
    boot = Path('src/runtime/boot.c')
    local_boot = (ROOT / boot).read_text(encoding='utf-8')
    fork_boot = (out / boot).read_text(encoding='utf-8')
    helpers = local_boot[local_boot.index('static FILE *open_input('):
                         local_boot.index('/* Use the same target for every rewrite')]
    marker = 'static uint8_t *read_file('
    change(out / boot, marker, helpers + marker)
    start = fork_boot.rindex('        size_t len;', 0, fork_boot.index('int lrc = o2n_nso_load('))
    end = fork_boot.index('        if (lrc != 0)', start)
    new_start = local_boot.rindex('        uint64_t len;', 0, local_boot.index('int lrc = o2n_nso_load('))
    new_end = local_boot.index('        if (lrc != 0)', new_start)
    change(out / boot, fork_boot[start:end], local_boot[new_start:new_end])
    # Retain the local lazy VI lifecycle rather than opening a layer at launch.
    service = Path('src/runtime/gfx_service.c')
    local = (ROOT / service).read_text(encoding='utf-8')
    wrappers = local[local.index('void __real___nx_win_init(void);'):local.index('/* One solid frame.')]
    declarations = ('static Mutex g_boot_win_lock;\nstatic bool g_boot_win_up, g_win_vi_init;\n')
    change(out / service, '#include "o2n/reclaim.h"',
           '#include "o2n/reclaim.h"\n\n' + declarations + wrappers.rstrip())
    change(out / 'app/Makefile', '-Wl,--wrap=dkMemBlockDestroy ',
           '-Wl,--wrap=__nx_win_init -Wl,--wrap=__nx_win_exit -Wl,--wrap=dkMemBlockDestroy ')
    lazy_framebuffers(out)
    bounded_pause_lock(out)
    for file, key, failure in [('main.c', '        consoleInit(NULL);', 'return;'),
                               ('start_screen.c', '    Framebuffer fb;', 'return O2N_START_GAME;')]:
        indent = key[:len(key) - len(key.lstrip())]
        change(out / 'src/game' / file, key,
               indent + 'extern bool o2n_gfx_ensure_boot_window(void);\n' + indent +
               'if (!o2n_gfx_ensure_boot_window()) { ' + failure + ' }\n' + key)
    # Do not add process creation or menu-memory rights to a game wrapper.
    (out / 'src/runtime/lend.c').write_bytes(b'''#include "o2n/lend.h"
uint64_t g_o2n_lent;
uint64_t o2n_lend_start(const O2nLendPlace *p, uint32_t n) { return 0; }
bool o2n_lend_has(uint64_t addr, uint64_t size) { return false; }
uint64_t o2n_lend_edge(uint64_t lo, uint64_t hi) { return 0; }
''')
    change(out / 'src/runtime/nvn_dk.c', '#define GPU_MAP_SMALL_KEEP (1ull << 20)',
           '#define GPU_MAP_SMALL_KEEP (4ull << 20)')
    # This fork's deferred maps use a separate gate. Guard both edge retries
    # and fresh eager mappings, including a fallback from a failed edge.
    gate = out / 'src/runtime/gate.c'
    change(gate, '#define PHYS_LAZY_TIGHT (32ull << 20)', '#define PHYS_LAZY_TIGHT (1ull << 20)')
    key = 'static uint32_t phys_edge(uint64_t addr, uint64_t size)'
    change(gate, key, '''static bool reference_fits(uint64_t bytes)
{
    const uint64_t total = raw_info(6), used = raw_info(7), reserve = 16ull << 20;
    return !bytes || (used < total && total - used >= reserve && bytes <= total - used - reserve);
}

static uint32_t reference_edge(uint64_t addr, uint64_t size)
{
    return reference_fits(size) ? o2n_commit_svc_map(addr, size) : O2N_COMMIT_RC_LIMIT;
}

''' + key)
    src = gate.read_text(encoding='utf-8')
    body = src[src.index(key):src.index('static bool phys_lazy(')]
    change(gate, body, body.replace('o2n_commit_svc_map(', 'reference_edge('))
    src = gate.read_text(encoding='utf-8')
    body = src[src.index('    uint64_t before = mapped_in(in[0], in[1]);', src.index('static void phys_call(')):]
    body = body[:body.index('    if (tries) {')]
    if body.count('o2n_svc_invoke(r, n);') != 2:
        raise ValueError('unexpected map retry loop')
    change(gate, body, body.replace('o2n_svc_invoke(r, n);',
        'if (n != 0x2C || reference_fits(before == UINT64_MAX ? in[1] : (in[1] > before ? in[1] - before : 0))) {\n'
        '            o2n_svc_invoke(r, n);\n        } else {\n            r[0] = O2N_COMMIT_RC_LIMIT;\n        }'))
    game = out / GAME
    # The installed program ID owns the save. Do not inherit a different ID.
    own = (ROOT / GAME / 'profile.ini').read_text(encoding='utf-8')
    title = re.search(r'^title_id = 0x[0-9a-fA-F]{16}$', own, re.M)[0]
    profile = game / 'profile.ini'
    lines = profile.read_text(encoding='utf-8').splitlines()
    lines = [title if x.startswith('title_id =') else x for x in lines
             if not x.startswith(('menu_memory =', '# The 300 MiB', '# in memory the console', 'name.'))]
    lines.extend(x for x in own.splitlines() if x.startswith('name.'))
    # Cap prefetch in the local 48 MiB launcher. Keep audio in application RAM.
    profile.write_bytes(('\n'.join(lines) + '\n').encode())
    change(profile, 'shader_prefetch_mib = 48', 'shader_prefetch_mib = 8')
    if a6:
        change(profile, 'zram_card_mib = 192', 'zram_card_mib = 512')
        change(profile, 'fourth_core = on', 'fourth_core = service')
        patch = ROOT / 'scripts/raiders-a6.patch'
        # The output can be under build/ in another checkout. Apply at the
        # generated tree root, without discovering that checkout's index.
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(out.resolve().parent))
        subprocess.run(['git', '-c', 'core.autocrlf=false', 'apply',
                        '--whitespace=error', str(patch)],
                       cwd=out, env=env, check=True)
    # Use the local parser, with the extra keys confined to this process.
    sys.path.insert(0, str(ROOT / 'scripts'))
    import sdftp
    extra = ('zram_idle_pools', 'gpu_cold_pools', 'gpu_late_textures', 'zram_own_cold',
             'zram_card_mib', 'audio_pool_parts', 'texture_extra_mib', 'scene_taa', 'dyn_ctl')
    original = sdftp.MEMORY_KEYS
    try:
        sdftp.MEMORY_KEYS = original + tuple(k for k in extra if k not in original)
        _, ini = sdftp.ini_text(str(game))
    finally:
        sdftp.MEMORY_KEYS = original
    for key, count in [('patch', 52), ('code', 9), ('scene_size', 9), ('shader_swap', 5),
                       *[(key, 1) for key in extra]]:
        if sum(row.startswith(key.encode() + b' = ') for row in ini.splitlines()) != count:
            raise ValueError('unexpected Raiders configuration: ' + key)
    (out / 'game.ini').write_bytes(ini)
    # Make the generator available only to this opt-in profile.
    shutil.copyfile(ROOT / 'scripts/raiders-prepare-shaders.py', game / 'prepare_shaders.py')
    (out / 'tools/host').mkdir(parents=True)
    shutil.copyfile(ROOT / 'tools/host/o2n_shpack.py', out / 'tools/host/o2n_shpack.py')
    variant = ' A6 local safety fixes' if a6 else ''
    (out / 'REFERENCE').write_text(f'bl3ff0/Ounce2NX {REV}{variant}\n', encoding='utf-8', newline='\n')


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('mirror', type=Path, help='bare Git mirror of bl3ff0/Ounce2NX')
    cli.add_argument('out', type=Path, help='new, isolated build directory')
    cli.add_argument('--a6', action='store_true', help='apply local safety fixes and use 512 MiB of SD swap')
    args = cli.parse_args()
    prepare(args.mirror, args.out, a6=args.a6)
