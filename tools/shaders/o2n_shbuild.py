"""Translates a game's shaders for the Switch 1 GPU and builds the shader pack.

usage: o2n_shbuild.py --profile <profile> [options] <extract dir> <work dir>

  <extract dir>   the output of o2n_shextract.py (shaders.tsv, parts/)
  <work dir>      glsl/, dksh/, comp/, results.tsv, summary.txt,
                  failed.txt; a rerun continues where the last one stopped

options:
  --profile DIR   the game's profile (games/<folder>). Each of its
                  shader_swap lines names a replacement written for the game,
                  <profile folder>/custom_shaders/<replacement key>.glsl (a
                  version's versions/<version>/custom_shaders first); it is
                  compiled with the bindings of the shader it replaces (they
                  must be the same) and goes into the pack under its own key,
                  whenever the replaced shader is part of the build. Missing
                  replacements trigger prepare_shaders.py after translation.
                  Declarative recipes/*.txt can also supply swap destinations
                  from the current translation (see read_recipes below).
                  Unconditional replacements are required. Profile shader_host
                  lines provide translator host answers (--host takes precedence),
                  and shader_image lines are read as lines of --images files are, each time
                  (not written to the extraction's list), and each vertex
                  shader of a shader_trim line is compiled without the
                  outputs no program reads (trim_reads), and those of a
                  shader_fixed line with that line's constant words
                  written in (fix_words). With its shader_camera line the
                  pixel shaders that read the view or the world position
                  work it out from gl_FragCoord, where each vertex shader
                  they are drawn with is part of the build or was
                  (o2n_inputs.py), but for those of its shader_keep_inputs
                  lines. With its shader_skip_weight line a pixel shader that
                  blends textures from three sides skips the sides that weigh
                  next to nothing (o2n_weights.py), with the same exceptions
  --strict-swaps  fail on preparation errors or missing @option replacements
  --no-profile    build without a profile (a test build): no replacements,
                  no host answers or image lines of a profile
  --keys FILE     only these keys (the first word of each line: a key list,
                  or the game's logs/shaders-loaded.txt or
                  logs/shaders-missing.txt); may be given more than once.
                  Default: every shader of the extraction
  --images FILE   the game's logs/shader-images.txt, may be given more
                  than once: the formats the game binds to each shader's
                  images. A shader that loads from an image of another
                  format than the translator assumed is translated again
                  with the bound format (the declared type only: uam's
                  image loads convert by the format bound). The lines of the extraction's
                  shaders go to <extract dir>/shader-images.txt, which
                  every later build reads too, so a new work dir or a
                  build without --images keeps every format seen before
  --pack OUT      write the pack (tools/host/o2n_shpack.py) when done;
                  OUT names its first part (e.g. <folder>/shaders.pack, or
                  shaders.fix.pack for a fix pack of the --keys shaders),
                  and shaders.gsfold beside it (tools/shaders/o2n_gsfold.py)
  --part-mib N    pack part size (o2n_shpack.py's default otherwise)
  --allow-partial report per-shader failures in failed.txt and return success
                  if a pack with compiled shaders was written
  --fix-pack      with --pack naming a pack that is there already, write
                  only the shaders that differ from it, to shaders.fix.pack
                  beside it, and leave its parts as they are (o2n_shpack.py
                  --fix-pack says when the parts are written whole instead).
                  Without it the parts are written and that fix pack removed
  -j N            translator and uam processes at once (default: every CPU
                  thread but two, at least one)
  --timeout S     seconds per uam compile (default 3600)
  --mem-gib N     fixed memory budget for concurrent uam compiles. With 0
                  or by default, check available RAM throughout the build
                  and reserve 2 GiB. Estimates depend on shader stage and
                  GLSL size. At most two sources over 256 KiB run together.
                  A compile can always run alone
  --uam PATH      default external/bin/o2n-uam (.exe on Windows)
  --xlate PATH    default external/xlate/o2n_xlate.dll
  --maxregs FILE  lines '<key> <n>': uam allocates at most n registers for
                  that shader (O2N_UAM_MAXREG; what does not fit is spilled
                  to local memory, weighted to stay out of loops), so more
                  warps of it fit on an SM. Part of each result's memo, so a
                  changed cap compiles again. The profile's maxregs.txt is
                  loaded first if present. Later --maxregs files win per key.
  --auto-maxregs  sweep uncapped PS/VS/CS using 64+ registers. Keep the lowest
                  cap that gains warps with zero graphics scratch or no extra
                  compute scratch and at most 8% code growth plus 256 bytes.
  --auto-maxregs-out FILE
                  write selected automatic caps and measurements as a TSV
                  readable by --maxregs (requires --auto-maxregs)
  --workers N     same bounded memory-aware pool as -j N
  --tune          compare up to seven alternatives against the baseline
  --hot-list FILE restrict --tune to keys in shaders-loaded.txt
  --c1-fold       fold profitable fixed shader constants
  --licm          move safe invariant expressions to loop preheaders
  --prune-varyings  restrict VS generic outputs using complete, direct VS-to-PS links
                    in programs.tsv (also applies to the --tune baseline)
  --compute-cbuf-opt
                  compare eligible compute uniform reads as constant buffers
                  against the normal build, keeping the original on ties
  --packed-fp16   emit packed half arithmetic (requires matching o2n-uam)
  --merge-u16-triples
                  merge eligible triples of 16-bit storage writes
  --relax-frag-precise
                  relax precise on eligible fragment arithmetic
  --best-of-two   also build each shader a second way and keep the better
                  module (see "Second version"); off by default
  --one-version   build each shader one way only (the default)
  --host FILE     a JSON object of host answers for the translator, e.g.
                  {"QueryHostFlushesGraphicsCompareDenormals": false} to
                  keep the flush in front of .FTZ compares (an A/B pack);
                  part of the translator's stamp below. With answers from
                  the profile as well, both go to <work dir>/host.json,
                  which the translator gets instead

A work dir remembers which uam and translator built it (tools.json, by
their files' hashes and the host answers' file's, and uam_ids: the source id of
every uam binary its results come from, as far as a build could name it, so
the work dir carries them to another computer or a fresh checkout whose uam
has no history of them): after a rebuild of the translator every shader is
translated again. Such a pass lists the shaders it finished in xlate_done.txt,
so a build stopped during it goes on where it was. Each source's compile record in comp/by-source/ names the uam that
made it, by its binary's hash and its source id (o2n-uam --o2n-id). A newer
uam compiles again only the sources its changes reach (UamChanges,
tools/shaders/uam/changes.json), and every failed one. Modules built without
'precise' retry unless all intervening changes explicitly keep fallbacks.
A change without a rule or a uam of no listed version compiles
everything again (docs/usage.md, "Shader pack").

Steps, in batches: the code and constant segment of each distinct translation go to in/;
the translator (tools/shaders/xlate) writes glsl/<key>.glsl and
glsl/<key>.json; the GLSL is then kept gzip-compressed (glsl/<key>.glsl.gz,
about a seventh of the size; read it with zcat) and the batch's in/ files
are deleted. uam compiles each distinct GLSL source, unpacked to tmp/ for the
compile, to dksh/<key>.dksh. uam runs without
address space randomisation where setarch exists. The patched uam no longer
orders anything by address (its uses lists did, and its scheduler read
uninitialised memory), so this is only a safeguard. UAM_RA_RETRIES is 16 unless set
(more spill rounds before uam gives up; it changes nothing for shaders
that need 3 or fewer).

Retries, each reported in results.tsv:
  - textureSize on a texture the translator took as 2D: uam rejects the
    swizzle when the texture is really 3D (TXQ has no type); translated again
    with that handle typed 3D (or as the shader's image of that handle);
  - a compute shader with more than 16 storage buffers (Switch 2 compute
    shaders read their uniform buffers through global memory too):
    translated again reading those as uniform buffers;
  - a uam crash or timeout: compiled again without 'precise' (which only
    forbids fusing and reordering float operations). Such modules are
    marked in results.tsv and summary.txt.
Every shader that still has no module is in failed.txt with its error.

Second version: one translator step (short predicated blocks run before
their branch, QueryHostConditionalHoist) makes most shaders shorter, but
uam sometimes does worse with the result: more instructions, or more
registers and so fewer warps. With --best-of-two, every shader is
translated again without it, in <work dir>/b/ (a work dir of its own,
reused like the main one). A GLSL equal to the first is not kept (only its
.json, the mark that it was translated); a different one is compiled, and
its module goes into the pack instead when it is better, in this order:
less local memory per warp (spilling), more warps (from its registers),
fewer instruction bytes; ties keep the first. A shader only the second
version builds takes it too; one that compiled only without 'precise' does
not, while the first version compiled with it. b/pick/ holds the modules taken, ahead of the
first version's in the pack; results.tsv names each and summary.txt counts
them. Off by default: it costs a second translation of every shader and
the compiles of those that differ, and it rarely finds a better one.
"""
import collections
import concurrent.futures as cf
import contextlib
import functools
import gzip
import hashlib
import json
import os
import queue
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))
import o2n_inputs as fewer  # noqa: E402
import o2n_weights as weights  # noqa: E402

SHPACK = os.path.join(ROOT, "tools", "host", "o2n_shpack.py")
CREATE_NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
GSFOLD = os.path.join(ROOT, "tools", "shaders", "o2n_gsfold.py")
UAM_CHANGES = os.path.join(ROOT, "tools", "shaders", "uam", "changes.json")
UAM_STAGE = {"vs": "vert", "ps": "frag", "cs": "comp", "gs": "geom", "hs": "tess_ctrl",
             "ds": "tess_eval"}
DKSH_PROGRAM_TYPE = {"vs": 0, "ps": 1, "gs": 2, "hs": 3, "ds": 4, "cs": 5}
NVN2_STAGE_INDEX = {"vs": 0, "hs": 1, "ds": 2, "gs": 3, "ps": 4}
NVN2_STAGE_BANK = 25
PRECISE = re.compile(r"\bprecise\s+")
HOIST_OFF = "QueryHostConditionalHoist"  # the step the second version is built without
MERGE_U16 = "QueryHostMergeU16Triples"
TUNE_XLATE_FLAGS = ("packed-fp16", "merge-u16-triples", "relax-frag-precise")
TXQ_NAME = re.compile(r"textureSize\((\w+_t_tcb_([0-9A-Fa-f]+))")
KEY = re.compile(r"[0-9a-f]{16}")

# NVN format -> the translator's TextureFormat (src/common/nvn_fmt.c has the
# codes); sRGB RGBA8 loads as unorm (the raw texels).
NVN_FMT = {
    0x01: "R8Unorm", 0x02: "R8Snorm", 0x03: "R8Uint", 0x04: "R8Sint",
    0x05: "R16Float", 0x06: "R16Unorm", 0x07: "R16Snorm", 0x08: "R16Uint", 0x09: "R16Sint",
    0x0A: "R32Float", 0x0B: "R32Uint", 0x0C: "R32Sint",
    0x0D: "R8G8Unorm", 0x0E: "R8G8Snorm", 0x0F: "R8G8Uint", 0x10: "R8G8Sint",
    0x11: "R16G16Float", 0x12: "R16G16Unorm", 0x13: "R16G16Snorm", 0x14: "R16G16Uint",
    0x15: "R16G16Sint", 0x16: "R32G32Float", 0x17: "R32G32Uint", 0x18: "R32G32Sint",
    0x25: "R8G8B8A8Unorm", 0x26: "R8G8B8A8Snorm", 0x27: "R8G8B8A8Uint", 0x28: "R8G8B8A8Sint",
    0x29: "R16G16B16A16Float", 0x2A: "R16G16B16A16Unorm", 0x2B: "R16G16B16A16Snorm",
    0x2C: "R16G16B16A16Uint", 0x2D: "R16G16B16A16Sint",
    0x2E: "R32G32B32A32Float", 0x2F: "R32G32B32A32Uint", 0x30: "R32G32B32A32Sint",
    0x38: "R8G8B8A8Unorm",
    0x3D: "R10G10B10A2Unorm", 0x3E: "R10G10B10A2Uint", 0x3F: "R11G11B10Float",
}
# The format qualifier the translator writes for each (Ryujinx's GLSL names).
GLSL_FMT = {
    "R8Unorm": "r8", "R8Snorm": "r8_snorm", "R8Uint": "r8ui", "R8Sint": "r8i",
    "R16Float": "r16f", "R16Unorm": "r16", "R16Snorm": "r16_snorm", "R16Uint": "r16ui",
    "R16Sint": "r16i", "R32Float": "r32f", "R32Uint": "r32ui", "R32Sint": "r32i",
    "R8G8Unorm": "rg8", "R8G8Snorm": "rg8_snorm", "R8G8Uint": "rg8ui", "R8G8Sint": "rg8i",
    "R16G16Float": "rg16f", "R16G16Unorm": "rg16", "R16G16Snorm": "rg16_snorm",
    "R16G16Uint": "rg16ui", "R16G16Sint": "rg16i", "R32G32Float": "rg32f",
    "R32G32Uint": "rg32ui", "R32G32Sint": "rg32i", "R8G8B8A8Unorm": "rgba8",
    "R8G8B8A8Snorm": "rgba8_snorm", "R8G8B8A8Uint": "rgba8ui", "R8G8B8A8Sint": "rgba8i",
    "R16G16B16A16Float": "rgba16f", "R16G16B16A16Unorm": "rgba16",
    "R16G16B16A16Snorm": "rgba16_snorm", "R16G16B16A16Uint": "rgba16ui",
    "R16G16B16A16Sint": "rgba16i", "R32G32B32A32Float": "rgba32f",
    "R32G32B32A32Uint": "rgba32ui", "R32G32B32A32Sint": "rgba32i",
    "R10G10B10A2Unorm": "rgb10_a2", "R10G10B10A2Uint": "rgb10_a2ui",
    "R11G11B10Float": "r11f_g11f_b10f",
}


def die(msg):
    sys.exit("o2n_shbuild: " + msg)


# Beside a translator that carries the .NET runtime (a self-contained build).
RUNTIME_MARKS = ("libcoreclr.so", "coreclr.dll", "libcoreclr.dylib")


def xlate_argv(dll):
    """How the translator runs: its own executable when it carries the .NET
    runtime, else dotnet with the dll."""
    dll = os.path.abspath(dll)
    exe = os.path.splitext(dll)[0] + (".exe" if os.name == "nt" else "")
    d = os.path.dirname(dll)
    if os.path.isfile(exe) and any(os.path.isfile(os.path.join(d, n)) for n in RUNTIME_MARKS):
        return [exe]
    return ["dotnet", dll]


def file_hash(paths, length=16, then=()):
    """Hash paths in order, followed by the ordered extra files."""
    h = hashlib.sha256()
    for p in sorted(paths) + list(then):
        h.update(os.path.basename(p).encode() + b"\0")
        with open(p, "rb") as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                h.update(block)
    return h.hexdigest()[:length]


def uam_source_id(uam):
    """The source id the uam binary prints (o2n-uam --o2n-id, the stamp
    scripts/build-shader-tools.sh built it from); "" for a uam built before
    it printed one."""
    try:
        r = subprocess.run([uam, "--o2n-id"], capture_output=True, encoding="utf-8",
                           errors="replace", timeout=60, creationflags=CREATE_NO_WINDOW)
    except (OSError, subprocess.SubprocessError):
        return ""
    v = r.stdout.strip()
    return v if r.returncode == 0 and re.fullmatch(r"[0-9a-f]{16}", v) else ""


XLATE_LIBRARIES = ("Ryujinx.Common.dll", "Ryujinx.Graphics.Shader.dll", "Spv.Generator.dll")
# The v0.1.2 Windows build and its output-compatible worker build, before
# --o2n-output-version. Their old stamps hashed all DLLs, with no --host.
XLATE_LEGACY = ("3ac72dbc4a5d293b", "1a7b2da3d2a3529e")
XLATE_LEGACY_LIBRARIES = "f285a5631a7bf3d0a5e14096bda6d96dc93c245b761bf2686563ea9bb0894805"


def xlate_output_version(xlate):
    try:
        r = subprocess.run(xlate_argv(xlate) + ["--o2n-output-version"],
                           capture_output=True, text=True, timeout=15,
                           creationflags=CREATE_NO_WINDOW)
    except (OSError, subprocess.SubprocessError):
        return None
    version = r.stdout.strip()
    return int(version) if r.returncode == 0 and re.fullmatch(r"[1-9][0-9]{0,8}", version) else None


def xlate_output_hash(version, libraries, host):
    return hashlib.sha256(json.dumps([version, libraries, host]).encode("ascii")).hexdigest()


def legacy_xlate_hash(opts):
    xd = os.path.dirname(os.path.abspath(opts.xlate))
    dlls = [os.path.join(xd, f) for f in os.listdir(xd) if f.endswith(".dll")]
    return file_hash(dlls, then=[opts.host] if opts.host else [])


def optimization_flags(opts):
    return tuple("--" + name for name in ("compute-cbuf-opt", *TUNE_XLATE_FLAGS, "c1-fold", "licm")
                 if getattr(opts, name.replace("-", "_"), False))


def translation_options(opts):
    flags = optimization_flags(opts)
    if getattr(opts, "vs_masks", None):
        flags += (sorted(opts.vs_masks.items()),)
    return flags


def translator_identity(opts):
    stamp = base_translator_identity(opts)
    flags = translation_options(opts)
    if not flags:
        return stamp
    key, digest = next(iter(stamp.items()))
    return {key: hashlib.sha256(json.dumps([digest, flags]).encode()).hexdigest()}


def base_translator_identity(opts):
    """Fingerprint code generation and host inputs independently of transport."""
    xd = os.path.dirname(os.path.abspath(opts.xlate))
    libs = [os.path.join(xd, name) for name in XLATE_LIBRARIES]
    if all(os.path.isfile(p) for p in libs):
        version = xlate_output_version(opts.xlate)
        if version is not None:
            host = None
            if opts.host:
                with open(opts.host, "rb") as f:
                    host = hashlib.sha256(f.read()).hexdigest()
            return {"xlate_output": xlate_output_hash(version, file_hash(libs, 64), host)}
    # Older or custom translators can still resume with an exact binary match.
    legacy = legacy_xlate_hash(opts)
    if legacy in XLATE_LEGACY and not opts.host:
        return {"xlate_output": xlate_output_hash(1, XLATE_LEGACY_LIBRARIES, None)}
    return {"xlate": legacy}


def tool_hashes(opts):
    return {"uam": file_hash([opts.uam]), "uam_id": uam_source_id(opts.uam),
            **translator_identity(opts), "xlate_debug": os.environ.get("O2N_DEBUGMODE") == "1"}


def same_translator(before, after):
    if before.get("xlate_debug", False) != after.get("xlate_debug", False):
        return False

    def identity(stamp):
        if "xlate_output" in stamp:
            return stamp["xlate_output"]
        legacy = stamp.get("xlate")
        if legacy in XLATE_LEGACY:
            return xlate_output_hash(1, XLATE_LEGACY_LIBRARIES, None)
        return legacy

    current = identity(after)
    return current is not None and identity(before) == current


HEX16 = re.compile(r"[0-9a-f]{16}")


def known_uams(tools, before):
    """Adds uam_ids to tools: {uam binary hash: source id} of every uam the
    work dir's results may come from, as far as known. That is what its
    tools.json named before (its uam_ids and the uam that built it) and this
    build's uam; a build adds the older binaries it names on the way
    (UamChanges.learned, save_learned). Kept results are never rewritten, so
    an entry is never dropped: the work dir carries the names of its uams to
    another computer or a fresh checkout, whose uam has no history of them."""
    ids = {}
    if isinstance(before, dict):
        old = before.get("uam_ids")
        if isinstance(old, dict):
            ids.update({str(b): str(i) for b, i in old.items()
                        if HEX16.fullmatch(str(b)) and HEX16.fullmatch(str(i))})
        if HEX16.fullmatch(str(before.get("uam") or "")) and \
                HEX16.fullmatch(str(before.get("uam_id") or "")):
            ids[str(before["uam"])] = str(before["uam_id"])
    if tools.get("uam_id"):
        ids[tools["uam"]] = tools["uam_id"]
    tools["uam_ids"] = ids
    return tools


def temp_path(dst):
    return f"{os.fspath(dst)}.{uuid.uuid4().hex}.tmp"


WINDOWS_FILE_ERRORS = (5, 32, 33)
FILE_ATTEMPTS = 12


def remove_temp(path):
    for attempt in range(FILE_ATTEMPTS):
        try:
            os.unlink(path)
            return
        except FileNotFoundError:
            return
        except OSError as exc:
            if getattr(exc, "winerror", None) not in WINDOWS_FILE_ERRORS or attempt == FILE_ATTEMPTS - 1:
                raise
            time.sleep(min(0.01 * 2 ** attempt, 0.25))


def replace_file(src, dst):
    """Publish a closed file. Windows can briefly deny renames of either link."""
    for attempt in range(FILE_ATTEMPTS):
        try:
            os.replace(src, dst)
            return
        except OSError as exc:
            if getattr(exc, "winerror", None) not in WINDOWS_FILE_ERRORS:
                raise
            # Another publisher may have installed the same module. Size
            # alone cannot distinguish it from an older shader.
            identical = False
            with contextlib.suppress(OSError):
                target = os.stat(dst)
                if stat.S_ISREG(target.st_mode):
                    if not target.st_mode & stat.S_IWRITE:
                        os.chmod(dst, 0o666)
                    identical = same_module(src, os.stat(src), dst, target)
            if identical:
                remove_temp(src)
                return
            if attempt == FILE_ATTEMPTS - 1:
                raise
            time.sleep(min(0.01 * 2 ** attempt, 0.25))


@contextlib.contextmanager
def atomic_output(dst, mode="w", **kwargs):
    tmp = temp_path(dst)
    try:
        with open(tmp, mode, **kwargs) as f:
            yield f
        replace_file(tmp, dst)
        tmp = None
    finally:
        if tmp is not None:
            remove_temp(tmp)


def write_tools(work, tools):
    path = os.path.join(work, "tools.json")
    with atomic_output(path, "w") as f:
        json.dump(tools, f)


def save_learned(opts, learned):
    """Adds the binaries a compile pass named (UamChanges.learned) to the
    work dir's tools.json."""
    ids = opts.tools.setdefault("uam_ids", {})
    new = {b: i for b, i in learned.items() if ids.get(b) != i}
    if new:
        ids.update(new)
        write_tools(opts.work, opts.tools)


UAM_RECORD = "shaders.uam.json"  # tools/host/o2n_shpack.py RECORD_NAME


# A change of the translator or of this build that makes the packs of games
# come out differently, and is worth a new pack, raises it: the settings app
# then recommends a rebuild (scripts/o2n_parts.py). uam's changes have their
# own list (uam/changes.json), and a game's own shaders and lines are seen.
SHADERS_MADE = 1

COMMENT = re.compile(rb"//[^\n]*|/\*.*?\*/", re.S)


def shader_recipe(profile, swaps=None):
    """What the profile makes of a pack, as words: a hash of SHADERS_MADE and
    of its lines that change shaders, then one for each replacement written
    for the game. A pack fits when the first is the same and it has the
    others. Comments do not count."""
    def short(*data):
        return hashlib.sha256(b"\0".join(data)).hexdigest()[:8]

    host, images, trims, fixed = profile_shader_lines(profile)
    camera, kept, least = profile_pixel_lines(profile)
    lines = [sorted(host.items()), sorted(map(str, images)), sorted(trims),
             sorted((k, [sorted(g.items()) for g in v]) for k, v in fixed.items())]
    if camera or least:
        lines.append([camera, sorted(kept), least])
    lines = json.dumps(lines)
    recipes = profile_recipes(profile)
    missing = {}
    if swaps is None:
        folder = profile if os.path.isdir(profile) else os.path.dirname(os.path.abspath(profile))
        swaps = profile_swaps(profile, folder, missing_swaps=missing, recipes=recipes)
    own = [short(to.encode(), b" ".join(COMMENT.sub(b" ", custom_source(src)).split()))
           for to, (_frms, src) in swaps.items() if to not in recipes]
    own.extend(short(b"recipe", json.dumps(r.identity()).encode("utf-8"))
               for r in recipes.values() if r.key in swaps or r.key in missing)
    return " ".join([short(b"%d" % SHADERS_MADE, lines.encode())] + sorted(own))


def record_calls(pack):
    """The calls the record of the pack at `pack` names, or []."""
    try:
        with open(os.path.join(os.path.dirname(os.path.abspath(pack)), UAM_RECORD)) as f:
            return [str(c) for c in json.load(f).get("calls") or []]
    except (OSError, ValueError, AttributeError, TypeError):
        return []


def recipe_changed(pack, profile):
    """Whether the pack was made of other shaders of the game's own, or other
    lines, than the profile has now (shader_recipe); False when it does not
    say (a pack from before 0.1.8)."""
    try:
        with open(os.path.join(os.path.dirname(os.path.abspath(pack)), UAM_RECORD)) as f:
            have = str(json.load(f).get("shaders") or "").split()
    except (OSError, ValueError, AttributeError):
        have = []
    want = shader_recipe(profile).split() if have else []
    return bool(have) and (have[0] != want[0] or not set(want) <= set(have))


# The function calls of a shader, each with the one its arguments begin with
# ("imageLoad(uvec2("), and its pragmas: by these a rule of uam/changes.json is
# looked for in a pack made before it.
# Start at word boundaries to avoid rescanning long words without a call.
CALL = re.compile(rb"\b\w+\((?:\w+\()*")
PRAGMA = re.compile(rb"#pragma \w+")


def glsl_calls(data):
    out = set(PRAGMA.findall(data))
    for chain in set(CALL.findall(data.replace(b" (", b"(").replace(b"( ", b"("))):
        names = [n + b"(" for n in chain.split(b"(")]
        out.update(a + b for a, b in zip(names, names[1:-1] + [b""]) if not a[:1].isdigit())
    return sorted(c.decode() for c in out)


def pack_calls(opts, keys):
    """Collect calls from the effective sources, including profile transformations."""
    out = set()
    cached = getattr(opts, "compiled_calls", {})
    for key in keys:
        calls = cached.get(key)
        if calls is None:
            data = source(opts, key)
            if data is None:
                continue
            calls = glsl_calls(data)
        out.update(calls)
    return sorted(out)


def write_uam_record(pack, tools, recipe="", calls=()):
    """Names the uam that built the pack at `pack` in shaders.uam.json beside
    it, so a front end can tell a pack to build again wherever it was built,
    and what else it was made of, for the title that takes it
    (scripts/o2n_parts.py). Kept modules and a fix pack's main pack are what
    this uam makes too."""
    path = os.path.join(os.path.dirname(os.path.abspath(pack)), UAM_RECORD)
    with atomic_output(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump({"uam": tools["uam"], "uam_id": tools.get("uam_id") or "",
                   "shaders": recipe, "calls": list(calls)}, f)
        f.write("\n")


def few_beside_pack(opts):
    """Whether the build made a few shaders only (--keys), into a pack beside
    the game's: the record there stays the game's pack's."""
    main = os.path.join(os.path.dirname(os.path.abspath(opts.pack)), "shaders.pack")
    return bool(opts.keys) and main != os.path.abspath(opts.pack) and os.path.exists(main)


def read_uam_record(pack):
    """(uam hash, uam source id) of shaders.uam.json beside the pack at
    `pack`; (None, None) without one."""
    try:
        with open(os.path.join(os.path.dirname(os.path.abspath(pack)), UAM_RECORD)) as f:
            rec = json.load(f)
        return (str(rec["uam"]) or None), (str(rec.get("uam_id") or "") or None)
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return None, None


def uam_reaches(uam, old_hash, old_id=None, calls=None):
    """True if the uam at `uam` would build a pack made by the uam old_hash
    (source old_id) differently: another binary whose changes since then
    reach some shader (UamChanges: a rule that is not empty, or none), or
    one whose version is not known. calls: the pack's (pack_calls), when its
    record names them: a rule for GLSL must match one. The front end shows it
    as a pack to build again (tools/engine/o2n_engine.py)."""
    if old_hash == file_hash([uam]):
        return False
    ch = UamChanges(uam, uam_source_id(uam))
    steps = ch.steps(ch.id_of(old_hash, old_id))
    return steps is None or any(
        kind != "glsl" or not calls or any(rx.search(c) for c in calls)
        for rule in steps for kind, rx in rule)


def constant_data(path):
    """True if the single-program uam module at path has constant data (its
    program's constbuf1), or cannot be read."""
    try:
        with open(path, "rb") as f:
            b = f.read(4096)
        poff = struct.unpack_from("<I", b, 16)[0]
        return struct.unpack_from("<I", b, poff + 16)[0] != 0
    except (OSError, struct.error):
        return True


def module_code(path):
    """(first code byte, its bytes) of the code section of the
    single-program uam module at path; None if it cannot be read. The code
    starts after the program's 0x50-byte header (compute has none)."""
    try:
        with open(path, "rb") as f:
            b = f.read()
        code_at, size, poff = struct.unpack_from("<III", b, 8)
        ptype, entry = struct.unpack_from("<II", b, poff)
        seg = b[code_at:code_at + size]
        if len(seg) != size or size % 8 or entry >= size:
            return None
        return entry + (0 if ptype == 5 else 0x50), seg
    except (OSError, struct.error):
        return None


ANY_INSTRUCTION = re.compile(rb"..", re.S)


def instructions(start, code, top=ANY_INSTRUCTION):
    """(byte, word) of each instruction of a module's code (module_code)
    whose two highest bytes match top. Each 32-byte bundle's first word is
    its scheduling word. The bytes are searched, not the words one by one:
    every build looks at every shader it keeps from an earlier uam."""
    for m in top.finditer(code):
        at = m.start() - 6
        if at >= start and at % 8 == 0 and (at - start) % 32:
            yield at, int.from_bytes(code[at:at + 8], "little")


# The two highest bytes of an ISCADD with its shifted operand negated and of
# an IADD with both operands negated (register, constant bank, immediate).
NEG_ADD = re.compile(rb"[\x1a\x1b\x13][\x5c\x4c\x38]")


def neg_add(path):
    """True if the module at path has an ISCADD with its shifted operand
    negated or an IADD with both operands negated (IADD.PO), or cannot be
    read. Before uam 072606bc63f4bb18, integer multiplies by negative
    constants became these, with wrong results."""
    m = module_code(path)
    return m is None or any(True for _ in instructions(*m, NEG_ADD))


# The two highest bytes of the branches with a 24-bit offset from the next
# word (bits 20-43): BRA 0xE24, CAL 0xE26, PRET 0xE27, SSY 0xE29, PBK 0xE2A,
# PCNT 0xE2B.
BRANCH = re.compile(rb"[\x40-\x4f\x60-\x7f\x90-\xbf]\xe2")


def branch_to_start(path):
    """True if a branch of the module at path goes to its first code bundle,
    or the module cannot be read. Before uam 072606bc63f4bb18, uam left
    out a block it never queued, and branches to it went there."""
    m = module_code(path)
    if m is None:
        return True
    start = m[0]
    for at, w in instructions(*m, BRANCH):
        d = (w >> 20) & 0xFFFFFF
        if at + 8 + d - ((d & 0x800000) << 1) in (start, start + 8):
            return True
    return False


# The module tests a rule may name ({"module": name}).
MODULE_TESTS = {"neg_add": neg_add, "branch_to_start": branch_to_start}


class UamChanges:
    """Which compiled shaders of an earlier uam a newer one leaves as they
    are (tools/shaders/uam/changes.json): a result is kept when every change
    after the version that made it has a rule and none reaches the shader.
    Results are never rewritten, so a later uam judges them from the version
    that really made them."""

    def __init__(self, uam, new_id, path=None, known=None):
        """known: {binary hash: source id} the work dir's tools.json names
        (uam_ids), after changes.json's and this computer's history."""
        self.new_id = new_id
        self.order, self.rules, self.binaries = {}, [], {}
        self.keep_fallbacks = set()
        self.also = {}  # a version beside the list: (the one it counts as, its own rule)
        # Binaries without a source id in their results that this build
        # named (id_of found them): they go into tools.json's uam_ids, so
        # the work dir names them wherever it is built next.
        self.learned = {}
        try:
            with open(path or UAM_CHANGES, encoding="utf-8") as f:
                doc = json.load(f)
            for n, c in enumerate(doc["changes"]):
                self.order[c["id"]] = n
                self.rules.append(self.rule(c.get("rules", c.get("rule"))))
                if c.get("keep_fallbacks") is True and self.rules[-1] == []:
                    self.keep_fallbacks.add(n)
            self.binaries = {str(k): str(v) for k, v in doc.get("binaries", {}).items()}
            self.also = {c["id"]: (c["as"], self.rule(c.get("rule")))
                         for c in doc.get("also", [])}
        except (OSError, ValueError, KeyError, TypeError, AttributeError, re.error):
            self.order, self.rules, self.also = {}, [], {}  # nothing is kept
        # The binaries this computer built (scripts/build-shader-tools.sh).
        try:
            with open(uam + ".history", encoding="utf-8") as f:
                for line in f:
                    w = line.split()
                    if len(w) == 2:
                        self.binaries.setdefault(w[0], w[1])
        except OSError:
            pass
        for b, i in (known or {}).items():
            self.binaries.setdefault(b, i)

    @staticmethod
    def rule(tests):
        """[(kind, regex or module test or None)] of a rule; None (every
        shader) for a missing rule or one with a test this code does not
        know."""
        if not isinstance(tests, list):
            return None
        out = []
        for t in tests:
            if isinstance(t, dict) and set(t) == {"glsl"}:
                out.append(("glsl", re.compile(t["glsl"])))
            elif t == {"constant_data": True}:
                out.append(("constant_data", None))
            elif isinstance(t, dict) and set(t) == {"module"} and t["module"] in MODULE_TESTS:
                out.append(("module", MODULE_TESTS[t["module"]]))
            else:
                return None
        return out

    def steps(self, old_id):
        """The rules of the changes from old_id to the new uam; None when one
        of them has none, an id is not known, or the new uam is older. A
        version beside the list (also) has the rules of the one it counts as
        and its own."""
        own = []
        if old_id in self.also:
            old_id, rule = self.also[old_id]
            own = [rule]
        a, b = self.order.get(old_id), self.order.get(self.new_id)
        if a is None or b is None or a > b:
            return None
        rules = own + self.rules[a + 1:b + 1]
        return None if any(r is None for r in rules) else rules

    def id_of(self, binary, source_id=None):
        return source_id or self.binaries.get(binary)

    def keeps(self, memo, glsl, dksh):
        """True if the module at dksh, made from glsl by the uam of memo, is
        safe to reuse. Failures always retry on a compiler change."""
        if memo.get("rc") != 0:
            return False
        old_id = self.id_of(memo.get("uam"), memo.get("uam_id"))
        if old_id and not memo.get("uam_id") and memo.get("uam"):
            self.learned[str(memo["uam"])] = old_id
        steps = self.steps(old_id)
        if steps is None:
            return False
        if memo.get("note"):
            return old_id in self.order and bool(steps) and all(i in self.keep_fallbacks for i in
                                       range(self.order[old_id] + 1, self.order[self.new_id] + 1))
        text = None
        for rule in steps:
            for kind, rx in rule:
                if kind == "glsl":
                    if text is None:
                        text = (glsl() if callable(glsl) else glsl).decode(errors="replace")
                    if rx.search(text):
                        return False
                elif kind == "constant_data":
                    if constant_data(dksh):
                        return False
                elif rx(dksh):
                    return False
        return True


def select_auto_win(opts, key, win):
    """Report only the variant chosen for packing, including on cache hits."""
    if getattr(opts, "auto_maxregs", False):
        if win is None:
            opts.auto_wins.pop(key, None)
        else:
            opts.auto_wins[key] = win


def write_auto_maxregs(path, wins):
    """Comment the measurements so read_maxregs can consume the same TSV."""
    fields = ("stage", "family", "orig_gprs", "new_gprs", "orig_warps", "new_warps",
              "orig_code", "new_code", "orig_scratch", "new_scratch")
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with atomic_output(path, encoding="utf-8", newline="\n") as f:
        print("#key", "cap", "#", *fields, sep="\t", file=f)
        for key, win in sorted(wins.items()):
            print(key, win["cap"], "#", *(win[field] for field in fields), sep="\t", file=f)


def read_maxregs(path):
    """{key: register cap} from '<key> <n>' lines ('#' starts a comment)."""
    caps = {}
    with open(path) as f:
        for n, line in enumerate(f, 1):
            w = line.split("#", 1)[0].split()
            if not w:
                continue
            if len(w) != 2 or not re.fullmatch(r"[0-9a-f]{16}", w[0]) or not w[1].isdigit() \
                    or not 16 <= int(w[1]) <= 254:
                die("%s line %d: want '<16-hex-digit key> <registers 16..254>'" % (path, n))
            caps[w[0]] = int(w[1])
    return caps


RECIPE_HEADER = re.compile(
    r"= ([0-9a-f]{16}) (vert|frag|geom|comp) from ([0-9a-f]{16}|-)(?: registers ([0-9]+))?")
RECIPE_SLICE = re.compile(r"([0-9]+) ([0-9]+)")


class ShaderRecipe:
    """A checked, line-oriented derivation from a local translated shader."""

    def __init__(self, header, location):
        self.key, self.stage, base, cap = header.groups()
        self.base = None if base == "-" else base
        self.registers = int(cap) if cap else None
        self.location = location
        self.assembly = []
        self.edits = []
        if self.key == self.base:
            raise ValueError(f"{location}: recipe destination must differ from its base")
        if cap and not 16 <= self.registers <= 254:
            raise ValueError(f"{location}: registers must be in 16..254")

    def apply(self, data):
        """Return UTF-8 GLSL with LF endings; anchors must match exactly once."""
        if self.base and data is None:
            raise ValueError(f"{self.location}: missing base translation {self.base}")
        source = data.decode("utf-8").splitlines() if data is not None else []
        lines = [] if self.assembly else source.copy()
        for at, op, value in self.assembly:
            if op == "+":
                lines.append(value)
            else:
                start, count = value
                if start + count > len(source):
                    raise ValueError(f"{at}: slice {start} {count} out of bounds ({len(source)} lines)")
                lines.extend(source[start:start + count])
        for at, op, anchor, inserted in self.edits:
            matches = [i for i, line in enumerate(lines) if line == anchor]
            if len(matches) != 1:
                reason = "missing" if not matches else "ambiguous"
                raise ValueError(f"{at}: {reason} anchor in recipe {self.key}")
            i = matches[0]
            if op == "after":
                i += 1
            lines[i:i + (op == "replace")] = inserted
        if not lines:
            raise ValueError(f"{self.location}: empty recipe output")
        return ("\n".join(lines).rstrip("\n") + "\n").encode("utf-8")

    def identity(self):
        return (self.key, self.stage, self.base, self.registers,
                [(op, value) for _, op, value in self.assembly],
                [(op, anchor, inserted) for _, op, anchor, inserted in self.edits])


def read_recipes(path):
    """Read one UTF-8 recipe file, with the following line format:

        = <dst_key> vert|frag|geom|comp from <base_key|-> [registers N]
        <start> <count>             # zero-based base slice, positive count
        +<line>                    # append literal GLSL, including indentation
        @before <exact line>       # one or more subsequent + lines
        @after <exact line>        # one or more subsequent + lines
        @replace <old> => <new>    # one whole line; omit new to delete

    Blank lines and lines starting with # are comments (use + for GLSL
    preprocessor directives). Slices and initial + lines assemble an output
    in order; without them the entire base is copied. Anchor edits follow
    assembly and run in order on its result. Anchor whitespace is literal,
    including indentation after the directive's single separating space.
    A base of - starts empty and permits no slices. Each destination is
    a stable replacement key named by shader_swap, with bindings inherited
    from the replaced shader. Recipe keys need not hash the resulting GLSL.
    Register ceilings combine with maxregs.txt and --maxregs by taking the
    lowest specified limit. Recipe definitions override cached replacements;
    derived files go to the work directory's custom_shaders/recipes/.
    """
    recipes = {}
    current = None
    with open(path, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            line = raw.rstrip("\r\n")
            at = f"{path}:{n}"
            if not line.strip() or line.startswith("#"):
                continue
            if line.startswith("="):
                header = RECIPE_HEADER.fullmatch(" ".join(line.split()))
                if not header:
                    raise ValueError(f"{at}: invalid recipe header")
                current = ShaderRecipe(header, at)
                if current.key in recipes:
                    raise ValueError(f"{at}: duplicate recipe {current.key}")
                recipes[current.key] = current
                continue
            if current is None:
                raise ValueError(f"{at}: recipe directive before header")
            if line.startswith("+"):
                if current.edits:
                    _, op, _, inserted = current.edits[-1]
                    if op == "replace":
                        raise ValueError(f"{at}: + after @replace")
                    inserted.append(line[1:])
                else:
                    current.assembly.append((at, "+", line[1:]))
                continue
            span = RECIPE_SLICE.fullmatch(" ".join(line.split()))
            if span:
                start, count = map(int, span.groups())
                if current.edits or not current.base or not count:
                    raise ValueError(f"{at}: slice requires a base, positive count and precedes anchors")
                current.assembly.append((at, "slice", (start, count)))
                continue
            directive, _, anchor = line.partition(" ")
            if directive in ("@before", "@after") and anchor:
                current.edits.append((at, directive[1:], anchor, []))
            elif directive == "@replace":
                old, sep, new = anchor.partition(" => ")
                if not sep and anchor.endswith(" =>"):
                    old, sep = anchor[:-3], " =>"
                if not sep or not old or " => " in new:
                    raise ValueError(f"{at}: expected @replace <old> => <new>")
                current.edits.append((at, "replace", old, [new] if new else []))
            else:
                raise ValueError(f"{at}: invalid recipe directive")
    for recipe in recipes.values():
        if not recipe.assembly and not recipe.edits:
            raise ValueError(f"{recipe.location}: recipe has no directives")
        for at, op, _, inserted in recipe.edits:
            if op != "replace" and not inserted:
                raise ValueError(f"{at}: @{op} needs at least one + line")
    return recipes


def profile_recipes(profile):
    """Version definitions override root definitions; reject duplicates within a tier."""
    recipes = {}
    for base in reversed(swap_dirs(profile)):
        tier = {}
        folder = os.path.join(base, "recipes")
        if not os.path.isdir(folder):
            continue
        for name in sorted(os.listdir(folder)):
            if not name.endswith(".txt"):
                continue
            path = os.path.join(folder, name)
            for key, recipe in read_recipes(path).items():
                if key in tier:
                    raise ValueError(f"{recipe.location}: duplicate recipe {key}")
                tier[key] = recipe
        recipes.update(tier)
    for recipe in recipes.values():
        if recipe.base in recipes:
            raise ValueError(f"{recipe.location}: base must be an original translation")
    return recipes


def uam_path(root, path=None):
    """Resolve the host compiler, including a Windows path without its .exe suffix."""
    if path is None:
        default = os.path.join(root, "external", "bin", "o2n-uam")
        if os.name == "nt" and (os.path.isfile(default + ".exe") or not os.path.isfile(default)):
            return default + ".exe"
        return default
    if os.name == "nt" and not path.lower().endswith(".exe") and os.path.isfile(path + ".exe"):
        return path + ".exe"
    return path


def default_jobs():
    """Every CPU thread but two (for the rest of the machine), at least one."""
    return max(1, (os.cpu_count() or 1) - 2)


class Opts:
    def __init__(self, argv):
        self.keys, self.images = [], []
        self.pack = self.part_mib = self.host = self.profile = None
        self.fix_pack = False
        self.strict_swaps = False
        self.allow_partial = False
        self.no_profile = False
        self.tune = self.c1_fold = self.licm = self.prune_varyings = False
        self.hot_list = None
        self.second = False
        self.compute_cbuf_opt = self.packed_fp16 = self.merge_u16_triples = self.relax_frag_precise = False
        self.label = ""  # in the progress lines: "second version: " for that build
        self.maxregs = {}
        self.auto_maxregs = False
        self.auto_maxregs_out = None
        self.auto_wins = {}
        self.j = default_jobs()
        self.timeout, self.mem = 3600, None
        self.uam = uam_path(ROOT)
        self.xlate = os.path.join(ROOT, "external", "xlate", "o2n_xlate.dll")
        pos = []
        it = iter(argv)
        for a in it:
            if a in ("--tune", "--c1-fold", "--licm", "--prune-varyings", "--strict-swaps",
                     "--auto-maxregs", "--packed-fp16", "--merge-u16-triples", "--relax-frag-precise"):
                setattr(self, a[2:].replace("-", "_"), True)
            elif a == "--hot-list":
                self.hot_list = next(it, None)
                if not self.hot_list or not os.path.isfile(self.hot_list):
                    die("--hot-list requires a readable file")
            elif a == "--no-profile":
                self.no_profile = True
            elif a == "--compute-cbuf-opt":
                self.compute_cbuf_opt = True
            elif a == "--best-of-two":
                self.second = True
            elif a == "--one-version":
                self.second = False
            elif a == "--fix-pack":
                self.fix_pack = True
            elif a == "--allow-partial":
                self.allow_partial = True
            elif a in ("--keys", "--images", "--pack", "--part-mib", "-j", "--workers", "--timeout",
                       "--mem-gib", "--uam", "--xlate", "--host", "--maxregs", "--profile",
                       "--auto-maxregs-out"):
                v = next(it, None)
                if v is None:
                    die("%s needs a value" % a)
                if a == "--keys":
                    self.keys.append(v)
                elif a == "--images":
                    self.images.append(v)
                elif a == "--pack":
                    self.pack = v
                elif a == "--part-mib":
                    self.part_mib = v
                elif a in ("-j", "--workers"):
                    if not v.isdecimal() or int(v) < 1:
                        die("%s requires a positive integer" % a)
                    self.j = int(v)
                elif a == "--timeout":
                    self.timeout = int(v)
                elif a == "--mem-gib":
                    gib = float(v)
                    self.mem = max(1, int(gib * (1 << 30))) if gib > 0 else 0
                elif a == "--uam":
                    self.uam = uam_path(ROOT, v)
                elif a == "--host":
                    self.host = os.path.abspath(v)
                elif a == "--auto-maxregs-out":
                    self.auto_maxregs_out = v
                elif a == "--maxregs":
                    self.maxregs.update(read_maxregs(v))
                elif a == "--profile":
                    self.profile = v
                else:
                    self.xlate = v
            elif a.startswith("-"):
                die("unknown option %s\n\n%s" % (a, __doc__))
            else:
                pos.append(a)
        if len(pos) != 2:
            sys.exit(__doc__)
        if self.auto_maxregs_out and not self.auto_maxregs:
            die("--auto-maxregs-out requires --auto-maxregs")
        if self.hot_list and not self.tune:
            die("--hot-list requires --tune")
        if self.tune:
            self.compute_cbuf_opt = self.second = False  # included in the tournament
        self.extract, self.work = pos
        if not self.profile and not self.no_profile:
            die("pass --profile games/<folder>: the game's shader_swap replacements are part "
                "of its pack (or --no-profile for a test build without them)")
        if self.profile and self.no_profile:
            die("--profile and --no-profile do not go together")
        self.recipes = {}
        self.recipe_sources = {}
        if self.profile:
            defaults = os.path.join(self.profile, "maxregs.txt")
            if os.path.isfile(defaults):
                self.maxregs = {**read_maxregs(defaults), **self.maxregs}
            try:
                self.recipes = profile_recipes(self.profile)
            except (OSError, ValueError) as e:
                die(str(e))
            for key, recipe in self.recipes.items():
                if recipe.registers is not None:
                    self.maxregs[key] = min(recipe.registers, self.maxregs.get(key, recipe.registers))
        # The GUI puts its extract and build caches under the game's work directory.
        work_dir = os.path.normpath(self.work)
        parent = os.path.dirname(work_dir)
        if (os.path.basename(work_dir) == "build" and
                os.path.normpath(self.extract) == os.path.join(parent, "extract") and
                not os.path.isdir(os.path.join(work_dir, "custom_shaders")) and
                not os.path.isfile(os.path.join(work_dir, "shaders.fix.pack"))):
            work_dir = parent
        self.swap_dir = work_dir
        self.swap_pack = os.path.join(work_dir, "shaders.fix.pack")
        self.load_swaps()
        self.recipe = shader_recipe(self.profile, self.swaps) if self.profile else ""
        prof_host, self.profile_images, self.trims, self.fixed = (
            profile_shader_lines(self.profile) if self.profile else ({}, set(), set(), {}))
        self.camera, self.keep_inputs, self.skip_weight = (
            profile_pixel_lines(self.profile) if self.profile else (None, set(), None))
        self.lighter_done = {}  # {pixel shader: what skip_sides changed}
        self.roles = {}  # {pixel shader: what its inputs hold} (position_roles)
        self.fewer_done = set()  # the pixel shaders source() gave fewer inputs
        self.host_answers = {}
        if self.host:
            try:
                with open(self.host) as f:
                    host = json.load(f)
            except (OSError, ValueError) as e:
                die("--host %s: %s" % (self.host, e))
            if not isinstance(host, dict):
                die("--host %s: not a JSON object" % self.host)
            self.host_answers = host
        if prof_host:
            # The profile's answers and the --host file's (which win) in one
            # file: the translator reads one, and the work dir's stamp
            # follows that one.
            self.host_answers = {**prof_host, **self.host_answers}
            self.host = write_host(os.path.abspath(os.path.join(self.work, HOST_NAME)),
                                   self.host_answers)
        if self.host_answers.get(HOIST_OFF, True) is False:
            self.second = False  # the first version is already built without the step
        for path, what in ((self.uam, "uam"), (self.xlate, "the translator")):
            if not os.path.isfile(path):
                die("%s not found at %s (scripts/build-shader-tools.sh builds it)" % (what, path))

    def load_swaps(self):
        self.from_fix_pack = []
        self.missing_swaps = {}
        self.swaps = profile_swaps(self.profile, self.swap_dir, self.from_fix_pack,
                                   self.missing_swaps, self.recipes,
                                   self.recipe_sources) if self.profile else {}


SWAP = re.compile(r"(?:@(\S+) )?([0-9a-fA-F]{16}) ([0-9a-fA-F]{16})(?: .*)?")


def swap_dirs(path):
    scripts = os.path.join(ROOT, "scripts")
    if scripts not in sys.path:
        sys.path.insert(0, scripts)
    import o2n_profile
    folder = path if os.path.isdir(path) else os.path.dirname(path)
    vdir = o2n_profile.version_dir(path)
    return [vdir, folder] if vdir else [folder]


def profile_swaps(path, work_dir, from_fix_pack=None, missing_swaps=None,
                  recipes=None, recipe_sources=None):
    """Collect sources and fix keys. A missing_swaps dict defers validation."""
    dirs = swap_dirs(path)
    import o2n_profile
    try:
        lines = o2n_profile.lines(path)
    except o2n_profile.ProfileError as e:
        die(str(e))
    out, missing = {}, {}
    recipes = profile_recipes(path) if recipes is None else recipes
    recipe_sources = {} if recipe_sources is None else recipe_sources
    for at, line in lines:
        k, v = line.split("=", 1)
        if k.strip() != "shader_swap":
            continue
        m = SWAP.fullmatch(" ".join(v.split(" #", 1)[0].split()))
        if not m:
            die("%s: shader_swap must be '[@<option>] <key> <key> [note]'" % at)
        frm, to = m.group(2).lower(), m.group(3).lower()
        required = m.group(1) is None
        if to in missing:
            # An unconditional use wins even if an option named this key first.
            if required:
                missing[to] = (missing[to][0], True)
            continue
        if to in out:
            if frm not in out[to][0]:
                out[to][0].append(frm)
            continue
        name = os.path.join("custom_shaders", to + ".glsl")
        if to in recipes:
            # A recipe owns its output. Cached sources and fix-pack entries
            # must not mask a changed recipe or a new base translation.
            if to in recipe_sources:
                out[to] = ([frm], recipe_sources[to])
            else:
                missing[to] = (os.path.join(work_dir, "custom_shaders", "recipes", to + ".glsl"), required)
            continue
        for base in [*dirs, work_dir]:
            src = os.path.join(base, name)
            if os.path.isfile(src):
                out[to] = ([frm], src)
                break
        else:
            missing[to] = (os.path.join(dirs[-1], name), required)
    fix = os.path.join(work_dir, "shaders.fix.pack")
    if missing and os.path.isfile(fix):
        sys.path.insert(0, os.path.dirname(SHPACK))
        import o2n_shpack
        try:
            keys = set(o2n_shpack.read_pack(fix)[0])
        except (OSError, ValueError, struct.error) as e:
            die(str(e))
        supplied = sorted(keys.intersection(missing).difference(recipes))
        if supplied:
            for key in supplied:
                del missing[key]
            if from_fix_pack is not None:
                from_fix_pack.extend(supplied)
            print("o2n_shbuild: %d shader_swap replacement(s) supplied by shaders.fix.pack" %
                  len(supplied), flush=True)
    if missing_swaps is not None:
        missing_swaps.update(missing)
    else:
        check_swaps(missing)
    return out


def check_swaps(missing, strict=False):
    fatal = [src for src, required in missing.values() if strict or required]
    if fatal:
        die("the profile's shader_swap replacement source(s) %s are missing" %
            ", ".join(sorted(fatal)))
    if missing:
        print("o2n_shbuild: warning: skipping %d missing optional shader_swap replacement(s); "
              "original game shaders will be used" % len(missing), file=sys.stderr, flush=True)


def prepare_recipes(opts, glsl_dir, jobs=None):
    """Resolve declared swaps from current local translations into private work."""
    recipes = opts.recipes
    opts.recipe_sources.clear()
    opts.load_swaps()
    originals = getattr(opts, "rows", None)
    if originals is None:
        originals = {j["key"] for j in jobs} if jobs is not None else set()
    collisions = set(originals).intersection(recipes)
    if collisions:
        die("shader recipe destination is an original shader key: " + min(collisions))
    # A profile script can run in the same build for other missing swaps.
    # Keep its output directory independent from the recipe's output.
    out = os.path.join(opts.swap_dir, "custom_shaders", "recipes")
    for key, (_, required) in sorted(opts.missing_swaps.items()):
        if key not in recipes:
            continue
        recipe = recipes[key]
        try:
            data = None
            if recipe.base:
                meta = read_json(os.path.join(glsl_dir, recipe.base + ".json"))
                if meta is not None and (not isinstance(meta, dict) or
                                         UAM_STAGE.get(meta.get("stage")) != recipe.stage):
                    raise ValueError(f"{recipe.location}: base translation stage differs from recipe")
                src = os.path.join(glsl_dir, recipe.base + ".glsl")
                if os.path.isfile(src + ".gz"):
                    with gzip.open(src + ".gz", "rb") as f:
                        data = f.read()
                elif os.path.isfile(src):
                    with open(src, "rb") as f:
                        data = f.read()
            result = recipe.apply(data)
            os.makedirs(out, exist_ok=True)
            target = os.path.join(out, key + ".glsl")
            with atomic_output(target, "wb") as f:
                f.write(result)
            opts.recipe_sources[key] = target
        except (OSError, ValueError, EOFError) as e:
            msg = f"shader recipe {key}: {e}"
            if required or opts.strict_swaps:
                die(msg)
            # Packing enumerates the module directory, including old builds.
            # An invalidated recipe must not leave a stale replacement there.
            remove_temp(os.path.join(opts.work, "dksh", key + ".dksh"))
            remove_temp(os.path.join(glsl_dir, key + ".json"))
            print("o2n_shbuild: warning: " + msg, file=sys.stderr, flush=True)
    opts.load_swaps()


def prepare_swaps(opts, glsl_dir, jobs=None):
    if opts.recipes:
        prepare_recipes(opts, glsl_dir, jobs)
    if not opts.missing_swaps:
        opts.recipe = shader_recipe(opts.profile, opts.swaps) if opts.profile else ""
        return
    script_dirs = swap_dirs(opts.profile) if set(opts.missing_swaps).difference(opts.recipes) else []
    for base in script_dirs:
        script = os.path.join(base, "prepare_shaders.py")
        if not os.path.isfile(script):
            continue
        out = os.path.join(opts.swap_dir, "custom_shaders")
        try:
            subprocess.run([sys.executable, "-I", "-B", script, glsl_dir, "--out", out],
                           check=True, creationflags=CREATE_NO_WINDOW)
        except (OSError, subprocess.CalledProcessError) as e:
            msg = "prepare_shaders.py failed: %s" % e
            if opts.strict_swaps:
                die(msg)
            print("o2n_shbuild: warning: " + msg, file=sys.stderr, flush=True)
        opts.load_swaps()
        break
    opts.recipe = shader_recipe(opts.profile, opts.swaps)
    check_swaps(opts.missing_swaps, opts.strict_swaps)


INCLUDE = re.compile(rb'^#include "([\w.-]+)"\r?$', re.M)


def custom_source(path):
    """A replacement's source, with the file beside it in place of each
    '#include "<file>"' line: what several replacements of a game share."""
    def included(m):
        name = os.path.join(os.path.dirname(path), m.group(1).decode())
        try:
            with open(name, "rb") as f:
                return f.read()
        except OSError as e:
            die("%s: #include: %s" % (path, e))

    with open(path, "rb") as f:
        return INCLUDE.sub(included, f.read())


HOST_NAME = "host.json"  # the host answers' file the translator gets, in a work dir
HOST_ANSWER = re.compile(r"(Query\w+) (true|false)")
FIXED = re.compile(r"((?:[0-9a-f]{16} )+)((?:c\d+\[\d+\]\.[xyzw]=0x[0-9a-f]{1,8}(?: |$))+)"
                   r"(?:\+ ((?:c\d+\[\d+\]\.[xyzw]=0x[0-9a-f]{1,8}(?: |$))+))?")
FIXED_WORD = re.compile(r"c(\d+)\[(\d+)\]\.([xyzw])=0x([0-9a-f]+)")


def profile_shader_lines(path):
    """The profile's shader_host answers ({name: bool}), its shader_image
    lines (as image_line gives them), the keys of its shader_trim lines and
    its shader_fixed lines' groups of words ({key: [{(bank, 4 * row +
    component): value}]}). Stops at a line of another form."""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import o2n_profile
    try:
        lines = o2n_profile.lines(path)
    except o2n_profile.ProfileError as e:
        die(str(e))
    host, images, trims, fixed = {}, set(), set(), {}
    for at, line in lines:
        k, v = line.split("=", 1)
        k, v = k.strip(), " ".join(v.split(" #", 1)[0].split())
        if k == "shader_host":
            m = HOST_ANSWER.fullmatch(v)
            if not m:
                die("%s: shader_host must be '<host answer> true|false'" % at)
            host[m.group(1)] = m.group(2) == "true"
        elif k == "shader_image":
            ln = image_line(v.lower())
            if ln is None:
                die("%s: shader_image must be '<key> t<binding> pitch' or "
                    "'<key> <slot> 0x<NVN format> [<texel buffer>]'" % at)
            images.add(ln)
        elif k == "shader_trim":
            if not KEY.fullmatch(v.lower()):
                die("%s: shader_trim must be '<vertex shader key>'" % at)
            trims.add(v.lower())
        elif k == "shader_fixed":
            m = FIXED.fullmatch(v.lower())
            if not m:
                die("%s: shader_fixed must be '<key> [<key> ...] c<bank>[<row>].<x|y|z|w>=0x<value> "
                    "... [+ c<bank>[<row>].<x|y|z|w>=0x<value> ...]'" % at)
            words = [{(int(b), 4 * int(r) + "xyzw".index(c)): int(x, 16)
                      for b, r, c, x in FIXED_WORD.findall(g)} for g in m.groups()[1:] if g]
            for key in m.group(1).split():
                if key in fixed:
                    die("%s: %s is in another shader_fixed line" % (at, key))
                fixed[key] = words
    return host, images, trims, fixed


def profile_pixel_lines(path):
    """The profile's shader_camera line (o2n_inputs.py Camera, None without
    one), the keys of its shader_keep_inputs lines and the number of its
    shader_skip_weight line (None without one). Stops at a line of another
    form."""
    try:
        return (*fewer.profile_camera(path), weights.profile_least(path))
    except ValueError as e:
        die(str(e))


def write_host(path, answers):
    """The host answers to path, unless it holds them already. Returns path."""
    if read_json(path) != answers:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path + ".tmp", "w") as f:
            json.dump(answers, f, sort_keys=True)
        os.replace(path + ".tmp", path)
    return path


def swap_bindings(gd, to, frms):
    """The bindings of a replacement: those of the shader it replaces. One
    that replaces several shaders (the same pass in several builds) needs
    the same textures, images and storage buffers in all of them, and gets
    the uniform buffers they all have at the same binding and slot."""
    res = []
    for frm in frms:
        with open(os.path.join(gd, frm + ".json")) as f:
            res.append(json.load(f))
    for k in ("textures", "images", "sbufs"):
        if any(r.get(k) != res[0].get(k) for r in res[1:]):
            die("shader_swap replacement %s replaces shaders with other %s (%s); one module "
                "takes the same bindings in all of them" % (to, k, " ".join(frms)))
    if len(res) > 1 and "cbufs" in res[0]:
        res[0]["cbufs"] = [c for c in res[0]["cbufs"] if all(c in r.get("cbufs", []) for r in res)]
    return res[0]


def compile_stock_overrides(opts, jobs, comp, fails):
    """Keep original translation inputs intact. Return only this build's pack input."""
    if not opts.profile:
        return None
    for base in swap_dirs(opts.profile):
        path = os.path.join(base, 'stock.tsv')
        if os.path.isfile(path):
            break
    else:
        return None
    caps = {}
    pinned = set()
    with open(path, encoding='utf-8') as rows:
        for line in rows:
            fields = line.split()
            # Profiles may pin the input, output and transform between the key and cap.
            if (len(fields) not in (2, 5) or not KEY.fullmatch(fields[0])
                    or fields[0] in caps or not fields[-1].isdigit()
                    or not 0 <= int(fields[-1]) <= 255):
                die('invalid stock override in ' + path)
            key, cap = fields[0], int(fields[-1])
            if len(fields) == 5:
                if not all(KEY.fullmatch(pin) for pin in fields[1:3]):
                    die('invalid stock override pins in ' + path)
                pinned.add(key)
            caps[key] = cap
    todo = [j for j in jobs if j['key'] in caps and j['key'] not in fails]
    if not todo:
        return None
    stock = Opts.__new__(Opts)
    stock.__dict__.update(opts.__dict__)
    stock.compiled_calls = {}
    stock.work = os.path.join(opts.work, 'stock')
    stock.sources = SourceManifest(stock)
    stock.maxregs = caps
    stock.pool = None
    stock.stock_pass = True
    stock.auto_maxregs = False
    gd = os.path.join(opts.work, 'glsl')
    for sub in ('glsl', 'dksh', 'comp'):
        os.makedirs(os.path.join(stock.work, sub), exist_ok=True)
    with tempfile.TemporaryDirectory(dir=stock.work) as out:
        subprocess.run([sys.executable, '-I', '-B', os.path.join(base, 'prepare_shaders.py'),
                        gd, '--out', out, '--stock-only', *(j['key'] for j in todo)],
                       check=True, creationflags=CREATE_NO_WINDOW)
        for job in todo:
            key = job['key']
            stages = DKSH_PROGRAM_TYPE if key in pinned else ('ps', 'cs')
            if job['stage'] not in stages or comp.get(key, (1,))[0]:
                die('invalid original shader for stock override ' + key)
            with open(os.path.join(out, key + '.glsl'), 'rb') as f:
                stock.sources.record(key, write_glsl(stock, key, f.read()))
    results = {}
    compile_all(stock, results, todo)
    stock.sources.save()
    # The persistent compiler cache may include keys omitted from a partial build.
    selected = tempfile.TemporaryDirectory(dir=stock.work)
    for job in todo:
        key = job['key']
        module = os.path.join(stock.work, 'dksh', key + '.dksh')
        if results[key][0] or module_stage(module) != DKSH_PROGRAM_TYPE[job['stage']]:
            die('stock override failed for ' + key)
        if key in pinned and job['stage'] != 'cs':
            import o2n_shpack
            with open(module, 'rb') as data:
                dksh = data.read()
            if not o2n_shpack.valid_dksh(dksh) or o2n_shpack.scratch_of(dksh) != 0:
                die('stock override requires a valid zero-scratch module for ' + key)
        shutil.copyfile(module, os.path.join(selected.name, key + '.dksh'))
        select_auto_win(opts, key, None)
    return selected


def build_swaps(opts, jobs, comp, fails):
    """The profile's shader_swap replacements whose replaced shader is in
    this build: glsl/<key>.glsl.gz from the source, glsl/<key>.json from the
    replaced shader's (same bindings), then compiled like the others into
    dksh/<key>.dksh. Returns their jobs ({key, stage, swap_of}: the first
    shader it replaces in this build)."""
    stage = {j["key"]: j["stage"] for j in jobs}
    gd = os.path.join(opts.work, "glsl")
    out, ok, skipped = [], [], []
    for to, (frms, src) in sorted(opts.swaps.items()):
        if to in stage:
            die("shader_swap replacement %s is the key of one of the game's own shaders; "
                "give it another" % to)
        here = sorted(f for f in frms if f in stage)
        if not here:
            skipped.append(to)
            continue
        if len({stage[f] for f in here}) > 1:
            die("shader_swap replacement %s replaces shaders of several stages" % to)
        job = {"key": to, "stage": stage[here[0]], "swap_of": here[0]}
        recipe = opts.recipes.get(to)
        if recipe and recipe.stage != UAM_STAGE[job["stage"]]:
            die("shader recipe %s stage %s does not match shader_swap stage %s" %
                (to, recipe.stage, job["stage"]))
        out.append(job)
        bad = [f for f in here if f in fails or comp.get(f, (1,))[0] != 0]
        if bad:
            fails[to] = ("the shader it replaces did not build", bad[0])
            continue
        res = swap_bindings(gd, to, here)
        res["key"] = to
        with atomic_output(os.path.join(gd, to + ".json")) as f:
            json.dump(res, f, indent=2)
        data = custom_source(src)
        sources = source_manifest(opts)
        sources.record(to, write_glsl(opts, to, data))
        ok.append(job)
    if skipped:
        print("o2n_shbuild: %d shader_swap replacement(s) left out: the shaders they replace "
              "are not in this build (%s)" % (len(skipped), " ".join(skipped)), flush=True)
    if ok:
        print("o2n_shbuild: %d shader_swap replacement(s) from the profile" % len(ok),
              flush=True)
        compile_all(opts, comp, ok)
    return out


# --- jobs --------------------------------------------------------------------------

def load_extract(d):
    rows = {}
    with open(os.path.join(d, "shaders.tsv")) as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            if p[0] == "key" or len(p) < 6:
                continue
            rows[p[0]] = (p[1], p[2], int(p[3]), int(p[4]), int(p[5]))
    return rows


def wanted(opts, rows):
    if not opts.keys:
        return sorted(rows), []
    want = set()
    for path in opts.keys:
        with open(path) as f:
            for line in f:
                w = line.split()
                if w and KEY.fullmatch(w[0]):
                    want.add(w[0])
    return sorted(k for k in want if k in rows), sorted(k for k in want if k not in rows)


class PartFiles:
    """The extraction's part files, `keep` of them open at once: a game can
    have more than 800, and a program on macOS may open 256 files."""

    def __init__(self, extract, keep=32):
        self.dir, self.keep, self.open = os.path.join(extract, "parts"), keep, {}

    def read(self, part, off, n):
        f = self.open.pop(part, None)
        if f is None:
            if len(self.open) >= self.keep:
                self.open.pop(next(iter(self.open))).close()  # the one unused for longest
            f = open(os.path.join(self.dir, part), "rb")
        self.open[part] = f
        f.seek(off)
        return f.read(n)

    def close(self):
        while self.open:
            self.open.popitem()[1].close()


def tess_mode(ctl, hulls=()):
    """What a domain shader's patches are cut into: {"domain": "isolines",
    "triangles" or "quads", "spacing": "equal", "odd" or "even", "order":
    "ccw" or "cw", "points": bool}. The control sections of a domain and of
    a hull shader have the same fields: +0x58 domain, +0x5c spacing, +0x60
    points, +0x64 order (OpenGL's numbers), and at +0x68 a word each that
    says whether the shader gives it. The Switch 2 driver takes the domain
    shader's, else the hull shader's (hulls: those of its programs), else
    triangles, equal, no points, ccw."""
    mode = [4, 0x202, 0, 0x901]  # GL_TRIANGLES, GL_EQUAL, GL_FALSE, GL_CCW
    for i in range(4):
        for c in (ctl, *hulls):
            if len(c) >= 0x78 and struct.unpack_from("<I", c, 0x68 + 4 * i)[0]:
                mode[i] = struct.unpack_from("<I", c, 0x58 + 4 * i)[0]
                break
    domain, spacing, points, order = mode
    return {"domain": {4: "triangles", 0x8E7A: "isolines"}.get(domain, "quads"),
            "spacing": {0x8E7B: "odd", 0x8E7C: "even"}.get(spacing, "equal"),
            "order": "ccw" if order == 0x901 else "cw", "points": points != 0}


TESS_DEFAULT = tess_mode(b"")


def make_jobs(opts, rows, keys):
    """The translator job for each key; its inputs, in/<key>.code
    (instructions, SPH included) and in/<key>.c1 (the shader's own
    constants), are written just before it is translated (write_inputs). NVN2
    control section: +0x38 instruction length, +0x40 the c1 segment's start
    in the code area (it ends at +0x44, the code area's length), compute:
    +0x58 thread group, +0x64 shared memory, +0x68 local memory per thread,
    +0xa9.. +0xba the c0 layout. A geometry shader with byte +0x5a set gets
    "gs_viewport_relative" (the translator: each viewport's copy of a
    primitive goes to the layer of that viewport); a domain shader gets
    "tess" (tess_mode)."""
    ind = os.path.join(opts.work, "in")
    saved = os.path.join(opts.work, "jobs.json")
    old = {}
    prev = read_json(saved)
    if isinstance(prev, list):  # one that cannot be read: as if there were none
        old = {j["key"]: j for j in prev if isinstance(j, dict) and "key" in j}
    jobs = []
    files = PartFiles(opts.extract)

    def control(k):
        _st, part, off, nctl, _ncode = rows[k]
        return files.read(part, off, nctl)

    def stage_fields(job, ctl):
        if job["stage"] == "gs" and len(ctl) > 0x5a and ctl[0x5a]:
            job["gs_viewport_relative"] = True
        else:
            job.pop("gs_viewport_relative", None)
        m = opts.gs_masks.get(job["key"]) if job["stage"] == "gs" else None
        if m is None:
            job.pop("gs_attributes", None)
        else:
            job["gs_attributes"] = [i for i in range(32) if m >> i & 1]
        if job["stage"] == "ds":
            job["tess"] = tess_mode(ctl, [control(h) for h in getattr(opts, "tess_hulls", {}).get(job["key"], ())])

    for k in keys:
        if k in old:
            # The inputs are this work dir's, also in a copy of another one
            # (the saved paths name the dir it was made in).
            j = dict(old[k])
            j["code"] = os.path.join(ind, k + ".code")
            if "c1" in j:
                j["c1"] = os.path.join(ind, k + ".c1")
            if j["stage"] in ("gs", "ds"):
                stage_fields(j, control(k))
            jobs.append(j)
            continue
        st, _part, _off, _nctl, ncode = rows[k]
        ctl = control(k)
        a, e = struct.unpack_from("<II", ctl, 0x40)
        job = {"key": k, "stage": st, "code": os.path.join(ind, k + ".code")}
        if a < e <= ncode:
            job["c1"] = os.path.join(ind, k + ".c1")
        if st == "cs":
            x, y, z = struct.unpack_from("<3I", ctl, 0x58)
            job["local"] = [x, y, z]
            job["shared"] = (struct.unpack_from("<I", ctl, 0x64)[0] + 15) // 16 * 16
            job["lmem"] = struct.unpack_from("<I", ctl, 0x68)[0]
            job["nvn2_cs"] = [ctl[0xB1], ctl[0xB2], ctl[0xB3],
                              struct.unpack_from("<H", ctl, 0xBA)[0], ctl[0xA9] * 4,
                              ctl[0xB4], ctl[0xB5], ctl[0xAA] * 4]
        else:
            job["stage_bank"] = NVN2_STAGE_BANK + NVN2_STAGE_INDEX[st]
            stage_fields(job, ctl)
        jobs.append(job)
    files.close()
    vs_masks = getattr(opts, "vs_masks", None) or {}
    for job in jobs:
        job.pop("used_outputs_mask", None)
        if job["stage"] == "vs" and job["key"] in vs_masks:
            job["used_outputs_mask"] = vs_masks[job["key"]]
    save_jobs(opts, jobs, old)
    return jobs


def input_slices(f, off, nctl, ncode, has_c1):
    """Exactly the instruction and optional constant bytes the translator reads."""
    f.seek(off)
    ctl = f.read(nctl)
    ilen = struct.unpack_from("<I", ctl, 0x38)[0]
    code = f.read(min(ilen, ncode))
    if not has_c1:
        return code, None
    a, e = struct.unpack_from("<II", ctl, 0x40)
    e = min(e, ncode)
    if e <= len(code) or a >= e:
        return code, code[a:e]
    f.seek(off + nctl + a)
    return code, f.read(e - a)


def write_inputs(job, code, c1):
    with open(job["code"], "wb") as f:
        f.write(code)
    if c1 is not None:
        with open(job["c1"], "wb") as f:
            f.write(c1)


def drop_inputs(jobs):
    for j in jobs:
        for p in (j["code"], j.get("c1")):
            if p and os.path.exists(p):
                os.unlink(p)


# --- GLSL, kept compressed ------------------------------------------------------

def glsl_gz(opts, key):
    return os.path.join(opts.work, "glsl", key + ".glsl.gz")


def write_glsl(opts, key, data):
    path = glsl_gz(opts, key)
    with atomic_output(path, "wb") as f:
        f.write(gzip.compress(data, compresslevel=3, mtime=0))
    return hashlib.sha1(data).hexdigest(), len(data), os.stat(path)


def pack_glsl(opts, key):
    """glsl/<key>.glsl -> glsl/<key>.glsl.gz, if the plain file is there."""
    plain = os.path.join(opts.work, "glsl", key + ".glsl")
    try:
        with open(plain, "rb") as f:
            data = f.read()
    except FileNotFoundError:
        return
    entry = write_glsl(opts, key, data)
    os.unlink(plain)
    return entry


def read_glsl(opts, key):
    """The GLSL of key as bytes, or None."""
    try:
        with open(glsl_gz(opts, key), "rb") as f:
            return gzip.decompress(f.read())
    except FileNotFoundError:
        pass
    plain = os.path.join(opts.work, "glsl", key + ".glsl")
    try:
        with open(plain, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return None


def scan_metadata(path, suffix):
    """Snapshot directory metadata for a read-only phase of the build."""
    stats = {}
    try:
        with os.scandir(path) as entries:
            for entry in entries:
                if entry.name.endswith(suffix):
                    with contextlib.suppress(FileNotFoundError):
                        stats[entry.name] = entry.stat()
    except FileNotFoundError:
        pass
    return stats


OUT_SET = re.compile(r"(\s*)out_attr(\d+)\.([xyzw]) = (.*);")
OUT_DECL = re.compile(r"layout \(location = \d+\).* out .*out_attr(\d+);")


def glsl_text(data):
    """A translated source as text; the translator ends lines as its system does."""
    return data.decode().replace("\r\n", "\n")


def trim_outputs(data, reads):
    """(GLSL, count): a vertex shader's GLSL without the output components
    outside reads (bit 4 * location + component), and how many statements
    wrote one. Each of those writes a plain global nothing reads instead, so
    uam drops the statement and what only it needed: arithmetic, buffer reads
    and vertex inputs. An output left without a component is not declared.
    (data, 0) for a source that uses its outputs in another way."""
    lines, n = [], 0
    for line in glsl_text(data).split("\n"):
        if "out_attr" in line and not line.startswith("layout"):
            m = OUT_SET.fullmatch(line)
            if not m or "out_attr" in m.group(4):
                return data, 0
            if not reads >> (4 * int(m.group(2)) + "xyzw".index(m.group(3))) & 1:
                line = "%so2n_unread = %s;" % (m.group(1), m.group(4))
                n += 1
        lines.append(line)
    if not n:
        return data, 0
    left = {m.group(2) for m in map(OUT_SET.fullmatch, lines) if m}
    lines = [ln for ln in lines
             if not (m := OUT_DECL.fullmatch(ln)) or m.group(1) in left]
    at = next(i for i, ln in enumerate(lines)
              if ln.startswith("layout (location") or ln.startswith("void main"))
    lines.insert(at, "float o2n_unread;")
    return "\n".join(lines).encode(), n


def position_roles(opts, rows, keys):
    """{pixel shader of keys: its inputs that are the view or the world
    position} (o2n_inputs.py). Read from the GLSL of the vertex shaders it is
    drawn with, so after the translation: a build without one of them leaves
    the pixel shader as it is, as does a vertex shader with a replacement.
    Pixel shaders with the same GLSL count as one, with the vertex shaders of
    all: the replay may take one's key for another whose code is the same
    (shader_cache_by_cpu in nvn.c)."""
    if opts.camera is None:
        return {}
    try:
        pairs, between = fewer.programs(os.path.join(opts.extract, "programs.tsv"))
    except (OSError, ValueError):
        return {}
    replaced = {f for frms, _src in getattr(opts, "swaps", {}).values() for f in frms}
    keep, same = set(opts.keep_inputs), collections.defaultdict(list)
    for k in rows:
        data = read_glsl(opts, k) if rows[k][0] == "ps" else None
        if data is not None:
            same[hashlib.sha256(data).digest()].append(k)
    for alike in same.values():
        if len(alike) > 1:
            if between.intersection(alike) or any(k not in pairs for k in alike):
                between.update(alike)
            if keep.intersection(alike):
                keep.update(alike)
            drawn = set().union(*(pairs.get(k, ()) for k in alike))
            pairs.update((k, drawn) for k in alike)

    def glsl(vs):
        data = None if vs in replaced else read_glsl(opts, vs)
        return None if data is None else glsl_text(data)
    all_roles, out = fewer.Roles(pairs, between, opts.camera, glsl, keep), {}
    for k in keys:
        if rows[k][0] == "ps":
            with contextlib.suppress(fewer.Refused):
                out[k] = all_roles.of(k)
    return out


def fewer_inputs(data, roles, camera):
    """(GLSL, whether it changed): a pixel shader that works the positions in
    roles out from gl_FragCoord, one that cannot as it is."""
    try:
        return fewer.reconstruct(glsl_text(data), roles, camera).encode(), True
    except fewer.Refused:
        return data, False


FIXED_READ = re.compile(r"(floatBitsTo(?:Int|Uint)\()?\b([a-z]p_c(\d+)\.data\[(0[xX][0-9a-fA-F]+|\d+)\]"
                        r"\.([xyzw]))\b(?(1)\))")
MAIN = "\nvoid main()\n{"


VOTE = re.compile(r"\b(?:any|all)Invocations?ARB(?=\()")
NAME = re.compile(r"\b[A-Za-z_]\w*")


def drop_votes(body):
    """A vote on a constant is that constant: the call goes, for uam works
    out no vote itself."""
    out, pos = [], 0
    for m in VOTE.finditer(body):
        end, depth = m.end() + 1, 1
        while depth and end < len(body):
            depth += {"(": 1, ")": -1}.get(body[end], 0)
            end += 1
        if set(NAME.findall(body[m.end():end])) <= {"uintBitsToFloat", "int"}:
            out.append(body[pos:m.start()])
            pos = m.end()
    return "".join(out) + body[pos:]


def words_hold(words, read):
    """The GLSL test that the words of read ({word: its source text}) hold
    their values of words. One OR over the bits that differ, turned over at
    every step (~a & ~b, then ~(that) | c): the compiler rebalances a plain
    row of ORs and then loads half of the words on their own. This way each
    word that has to be 0 costs the pixels one instruction. A single word is
    compared as it is."""
    test, zero = None, "0x%xu" % (words[min(read)] if len(read) == 1 else 0)
    for w in sorted(read, key=lambda w: (not words[w], w)):
        got = "floatBitsToUint(%s)" % read[w]
        if words[w] and len(read) > 1:
            got = "(%s ^ 0x%xu)" % (got, words[w])
        if test is None:
            test = got
        elif zero == "0x0u":
            test, zero = "(~%s & ~%s)" % (test, got), "0xffffffffu"
        else:
            test, zero = "(~%s | %s)" % (test, got), "0x0u"
    return "%s == %s" % (test, zero)


def fix_words(data, groups):
    """(GLSL, count): a shader's GLSL with a second main for the time its
    constant words hold the values of the first of groups ({(bank, 4 * row +
    component): value}), written in there, a third for the time those of the
    second hold as well, and how many words it reads. Tests of those words
    pick the main, so the shader computes the same whatever they hold.
    (data, 0) when it reads none of them, or for a source of another form."""
    head, main, body = glsl_text(data).rpartition(MAIN)
    if not main or FIXED_READ.search(head):
        return data, 0
    words, count, names, tests = {}, 0, ["o2n_main"], []
    mains = ["void o2n_main()\n{" + body]
    for group in groups:
        words = {**words, **group}
        read = {}

        def value(m):
            w = int(m.group(3)), 4 * int(m.group(4), 0) + "xyzw".index(m.group(5))
            v = words.get(w)
            if v is None:
                return m.group(0)
            if w in group:
                read[w] = m.group(2)
            if not m.group(1):
                return "uintBitsToFloat(0x%xu)" % v
            return ("0x%xu" if "Uint" in m.group(1) else "int(0x%xu)") % v

        fixed = drop_votes(FIXED_READ.sub(value, body))
        if read:
            count += len(read)
            names.append("o2n_fixed%s" % (len(tests) + 1 if tests else ""))
            tests.append(words_hold(words, read))
            mains.append("void %s()\n{%s" % (names[-1], fixed))
    if not tests:
        return data, 0

    def pick(i):
        call = names[i] + "();"
        if i == len(tests):
            return [call]
        return ["if (%s)" % tests[i], "{"] + ["    " + ln for ln in pick(i + 1)] + \
            ["}", "else", "{", "    " + call, "}"]

    return ("%s\n%s\nvoid main()\n{\n%s}\n" %
            (head, "\n".join(mains), "".join("    %s\n" % ln for ln in pick(0)))).encode(), count


def skip_weights(opts, key, data, least):
    """The GLSL of a pixel shader with o2n_weights.py's steps, but for those
    of the profile's shader_keep_inputs lines."""
    if b"gl_Position" in data or key in getattr(opts, "keep_inputs", ()):
        return data
    text, stats = weights.lighter(glsl_text(data), least)
    if not stats:
        return data
    opts.lighter_done[key] = stats
    return text.encode()


def source(opts, key):
    """The GLSL uam compiles for key: the translator's, trimmed for a
    vertex shader of a shader_trim line, without the work for a texture side
    that weighs nothing (shader_skip_weight) and without the inputs a pixel
    shader can work out (position_roles), with the constant words of a
    shader_fixed line written in. glsl/ keeps the translator's."""
    data = read_glsl(opts, key)
    reads = getattr(opts, "trim", {}).get(key)
    if reads is not None and data is not None:
        data = trim_outputs(data, reads)[0]
    # First of the two: it knows the translator's form only.
    least = getattr(opts, "skip_weight", None)
    if least and data is not None and b"out vec4 out_attr" in data:
        data = skip_weights(opts, key, data, least)
    roles = getattr(opts, "roles", {}).get(key)
    if roles and data is not None:
        data, changed = fewer_inputs(data, roles, opts.camera)
        if changed:
            opts.fewer_done.add(key)
    groups = getattr(opts, "fixed", {}).get(key)
    if groups and data is not None:
        data = fix_words(data, groups)[0]
    return data


def pack_all_glsl(opts, keys):
    names = set(os.listdir(os.path.join(opts.work, "glsl")))
    pack_glsl_batch(opts, [key for key in keys if key + ".glsl" in names])
    source_manifest(opts).save()


def pack_glsl_batch(opts, keys):
    keys = list(dict.fromkeys(keys))
    if not keys:
        return
    with cf.ThreadPoolExecutor(opts.j) as ex:
        for key, entry in zip(keys, ex.map(lambda k: pack_glsl(opts, k), keys)):
            if entry is not None:
                source_manifest(opts).record(key, entry)


class SourceManifest:
    VERSION = 1

    def __init__(self, opts):
        self.path = os.path.join(opts.work, "glsl-manifest.json")
        doc = read_json(self.path)
        self.entries = {}
        if isinstance(doc, dict) and doc.get("version") == self.VERSION:
            if isinstance(doc.get("sources"), dict):
                self.entries = doc["sources"]
        self.dirty = False

    def record(self, key, entry):
        digest, size, stat = entry
        self.entries[key] = [digest, size, stat.st_size, stat.st_mtime_ns]
        self.dirty = True

    def forget(self, key):
        if key in self.entries:
            del self.entries[key]
            self.dirty = True

    def info(self, opts, key, metadata=None):
        if metadata is None:
            try:
                stat = os.stat(glsl_gz(opts, key))
            except FileNotFoundError:
                stat = None
        else:
            stat = metadata.get(key + ".glsl.gz")
        entry = self.entries.get(key)
        if stat is not None and isinstance(entry, list) and len(entry) == 4:
            digest, size, gz_size, mtime = entry
            if (gz_size, mtime) == (stat.st_size, stat.st_mtime_ns) and \
                    isinstance(digest, str) and re.fullmatch(r"[0-9a-f]{40}", digest) and \
                    isinstance(size, int) and size >= 0:
                return digest, size
        data = read_glsl(opts, key)
        if data is None:
            raise FileNotFoundError(glsl_gz(opts, key))
        digest, size = hashlib.sha1(data).hexdigest(), len(data)
        if stat is not None:
            self.record(key, (digest, size, stat))
        return digest, size

    def save(self):
        if self.dirty:
            write_json(self.path, {"version": self.VERSION, "sources": self.entries})
            self.dirty = False


def source_manifest(opts):
    if not hasattr(opts, "sources"):
        opts.sources = SourceManifest(opts)
    return opts.sources


def link_or_copy(src, dst):
    """Publish a shared file without changing any old links to the destination."""
    tmp = temp_path(dst)
    try:
        try:
            os.link(src, tmp)
        except OSError:
            shutil.copyfile(src, tmp)
        replace_file(tmp, dst)
    finally:
        # POSIX rename can succeed without consuming a same-inode link.
        remove_temp(tmp)


def save_jobs(opts, jobs, old=None):
    merged = dict(old or {})
    merged.update({j["key"]: j for j in jobs})
    with atomic_output(os.path.join(opts.work, "jobs.json")) as f:
        json.dump(sorted(merged.values(), key=lambda j: j["key"]), f)


# --- translation ------------------------------------------------------------------

BATCH = 300  # jobs per legacy translator process and batch
XLATE_RECYCLE = 2000
UAM_DEFAULT_RA_RETRIES = "16"
UAM_RECYCLE = 250
UAM_LARGE = 256 << 10
XLATE_READY = b'{"ready":1}'
UAM_READY = b"O2N UAM BATCH 1"


class BuildPool(contextlib.ExitStack):
    """Share threads and their UAM processes across retries and tuning rounds."""
    def __init__(self, count):
        super().__init__()
        self.uam = {}
        self.batch = None
        self.translators = []
        self.translation_stack = self.enter_context(contextlib.ExitStack())
        self.argv = None
        self.callback(self.close_workers)
        self.executor = self.enter_context(cf.ThreadPoolExecutor(count))

    def close_workers(self):
        for worker in self.uam.values():
            worker.close()

    def translators_for(self, argv, n):
        if argv != self.argv:
            self.translation_stack.close()
            self.translators.clear()
            self.argv = argv
        while len(self.translators) < n:
            worker = FramedWorker(argv, XLATE_READY, limit=XLATE_RECYCLE)
            self.translators.append(self.translation_stack.enter_context(worker))
        return self.translators[:n]


class WorkerError(RuntimeError):
    def __init__(self, message, rc=-1):
        super().__init__(message)
        self.rc = rc


class FramedWorker:
    """One request at a time. The I/O thread allows a deadline on pipe writes
    as well as reads, including on Windows and for a child that stops reading."""

    def __init__(self, argv, ready, env=None, limit=0):
        self.argv, self.ready, self.env, self.limit = argv, ready, env, limit
        self.proc = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def _io(self, proc, requests, replies):
        try:
            while True:
                line = proc.stdout.readline(65536)
                if not line.endswith(b"\n"):
                    raise EOFError("worker closed its protocol pipe or sent an incomplete line")
                replies.put(line.rstrip(b"\r\n"))
                chunks = requests.get()
                if chunks is None:
                    return
                for chunk in chunks:
                    proc.stdin.write(chunk)
                proc.stdin.flush()
        except (OSError, EOFError) as e:
            replies.put(e)

    def _diagnostics(self):
        # The child has flushed and is awaiting its next request (or exited).
        self.stderr.seek(0)
        err = self.stderr.read(8000).decode("utf-8", errors="replace").strip()
        self.stderr.seek(0)
        self.stderr.truncate()
        return err

    def _receive(self, timeout):
        try:
            line = self.replies.get(timeout=timeout)
        except queue.Empty:
            self.close(kill=True)
            raise WorkerError("worker timeout after %g s" % timeout) from None
        if isinstance(line, Exception):
            try:
                rc = self.proc.wait(timeout=0.1)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                rc = self.proc.wait()
            err = self._diagnostics()
            self.close(kill=True)
            raise WorkerError(err or str(line), rc if rc < 0 or rc >= 0x80000000 else -1)
        return line, self._diagnostics()

    def start(self):
        self.stderr = tempfile.TemporaryFile(buffering=0)
        try:
            self.proc = subprocess.Popen(self.argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                         stderr=self.stderr, env=self.env, creationflags=CREATE_NO_WINDOW)
        except OSError as e:
            self.stderr.close()
            raise WorkerError(str(e)) from e
        self.requests, self.replies = queue.SimpleQueue(), queue.SimpleQueue()
        self.thread = threading.Thread(target=self._io, args=(self.proc, self.requests, self.replies),
                                       daemon=True)
        self.thread.start()
        self.jobs = 0
        if self._receive(15)[0] != self.ready:
            self.close(kill=True)
            raise WorkerError("unsupported worker protocol")

    def close(self, *, kill=False):
        proc = self.proc
        if proc is None:
            return
        self.proc = None
        self.requests.put(None)
        if kill:
            proc.kill()
        else:
            proc.stdin.close()
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        self.thread.join()
        with contextlib.suppress(OSError):
            proc.stdin.close()
        proc.stdout.close()
        self.stderr.close()

    def exchange(self, chunks, timeout, *, last=False):
        if self.proc is None:
            self.start()
        self.requests.put(chunks)
        reply = self._receive(timeout)
        self.jobs += 1
        if last or (self.limit and self.jobs >= self.limit):
            self.close()
        return reply


def worker_supported(argv, ready, env=None):
    with FramedWorker(argv, ready, env) as worker:
        try:
            worker.start()
        except WorkerError:
            return False
    return True


def share_translation(opts, rep, key, fails, output):
    if rep in fails:
        fails[key] = fails[rep]
        return
    directory = os.path.join(opts.work, "glsl")
    sources = source_manifest(opts)
    digest, size, meta = output(rep)
    gz = glsl_gz(opts, key)
    link_or_copy(glsl_gz(opts, rep), gz)
    sources.record(key, (digest, size, os.stat(gz)))
    with contextlib.suppress(FileNotFoundError):
        os.unlink(os.path.join(directory, key + ".glsl"))
    # The translator emits "key" first. Preserve its formatting, escaping and all
    # remaining fields byte for byte, even if another field contains the same key.
    pattern = rb'^(\s*\{\s*"key"\s*:\s*")' + rep.encode("ascii") + rb'(")'
    meta, count = re.subn(pattern, lambda m: m[1] + key.encode("ascii") + m[2], meta, count=1)
    if count != 1:
        raise ValueError("invalid translator bindings for " + rep)
    path = os.path.join(directory, key + ".json")
    with atomic_output(path, "wb") as f:
        f.write(meta)
    fails.pop(key, None)


def translation_groups(opts, jobs, stack):
    """Group semantic inputs up front so aliases never enter the ETA."""
    if not hasattr(opts, "input_hashes"):
        opts.input_hashes = {}
    files, groups = {}, {}
    context = (json.dumps(opts.host_answers, sort_keys=True), opts.second, optimization_flags(opts),
               os.environ.get("O2N_DEBUGMODE") == "1")
    for job in jobs:
        _st, part, off, nctl, ncode = opts.rows[job["key"]]
        has_c1 = "c1" in job
        loc = (part, off, nctl, ncode, has_c1)
        if part not in files:
            files[part] = stack.enter_context(open(os.path.abspath(os.path.join(
                opts.extract, "parts", part)), "rb"))
        f = files[part]

        hashes = opts.input_hashes.get(loc)
        if hashes is None:
            code, c1 = input_slices(f, off, nctl, ncode, has_c1)
            hashes = (hashlib.sha256(code).digest(),
                      hashlib.sha256(c1).digest() if c1 is not None else None)
            opts.input_hashes[loc] = hashes
        options = {k: v for k, v in job.items() if k not in ("key", "stage", "code", "c1")}
        signature = (job["stage"], *hashes, (context, json.dumps(options, sort_keys=True)))
        if signature in groups:
            groups[signature][3].append(job["key"])
        else:
            groups[signature] = (job, f, (off, nctl, ncode, has_c1), [])
    return list(groups.values())


def translation_request(job, gd, f, loc):
    off, nctl, ncode, has_c1 = loc
    f.seek(off)
    ctl = f.read(nctl)
    start = off + nctl
    ilen = min(struct.unpack_from("<I", ctl, 0x38)[0], ncode)
    available = max(0, os.fstat(f.fileno()).st_size - start)
    code_len = min(ilen, available)
    key = job["key"]
    request = dict(job, code_part=f.name, code_off=start, code_len=code_len,
                   bindings=os.path.join(gd, key + ".json"),
                   glsl_gz=os.path.join(gd, key + ".glsl.gz"))
    if has_c1:
        a, e = struct.unpack_from("<II", ctl, 0x40)
        c1_len = max(0, min(e, ncode, available) - a)
        request.update(c1_part=f.name, c1_off=start + a, c1_len=c1_len)
    return request


def shader_progress(opts, action, done, total, eta=None):
    suffix = ""
    if eta is not None:
        minutes, seconds = divmod(eta, 60)
        hours, minutes = divmod(minutes, 60)
        if hours:
            suffix = ", ~%dh %02dm %02ds left" % (hours, minutes, seconds)
        elif minutes:
            suffix = ", ~%dm %02ds left" % (minutes, seconds)
        else:
            suffix = ", ~%ds left" % seconds
    print("o2n_shbuild: %s%s %d of %d%s" %
          (getattr(opts, "label", ""), action, done, total, suffix), flush=True)


def translation_progress(opts, done, total, fresh_done, remaining_fresh, elapsed):
    eta = None
    if elapsed >= 15 and fresh_done >= 10 and remaining_fresh:
        eta = max(1, round(remaining_fresh * elapsed / fresh_done))
    shader_progress(opts, "translated", done, total, eta)


def translate_work(opts, groups, total, fails, argv, output, checkpoint):
    """Keep a bounded queue shared by workers and publish aliases on completion."""
    gd = os.path.abspath(os.path.join(opts.work, "glsl"))
    os.makedirs(gd, exist_ok=True)
    sources = source_manifest(opts)
    available = queue.SimpleQueue()
    pending = {}
    done = fresh_done = 0
    started = shown = time.monotonic()

    def run(request):
        worker = available.get()
        try:
            for attempt in range(2):
                # xlate closes and moves its own .tmp files before replying.
                # Give those moves private targets and publish bindings last.
                gz, bindings = temp_path(request["glsl_gz"]), temp_path(request["bindings"])
                staged = dict(request, glsl_gz=gz, bindings=bindings)
                payload = json.dumps(staged).encode("utf-8") + b"\n"
                with contextlib.ExitStack() as cleanup:
                    for path in (gz, bindings):
                        cleanup.callback(remove_temp, path)
                        cleanup.callback(remove_temp, path + ".tmp")
                    try:
                        line, _ = worker.exchange((payload,), opts.timeout)
                        result = json.loads(line)
                        if "error" in result:
                            worker.close()
                            return None, (result["error"], result["where"])
                        digest, size = result["sha1"], result["raw_len"]
                        if not re.fullmatch(r"[0-9a-f]{40}", digest) or not isinstance(size, int) or size < 0:
                            raise ValueError("invalid translator source metadata")
                        if not nonempty(gz) or not nonempty(bindings):
                            raise ValueError("missing translator output")
                    except (WorkerError, ValueError, TypeError, KeyError, OSError) as e:
                        worker.close(kill=True)
                        if attempt:
                            return None, ("translator worker: %s" % e, "")
                        continue
                    replace_file(gz, request["glsl_gz"])
                    replace_file(bindings, request["bindings"])
                    # Successful moves consumed both files and xlate cleaned its own temps.
                    cleanup.pop_all()
                    remove_temp(request["glsl_gz"][:-3])
                    return (digest, size, os.stat(request["glsl_gz"])), None
        finally:
            available.put(worker)

    def finish():
        nonlocal done, fresh_done, shown
        ready, _ = cf.wait(pending, return_when=cf.FIRST_COMPLETED)
        for future in ready:
            key, keys = pending.pop(future)
            entry, failure = future.result()
            if failure is None:
                sources.record(key, entry)
                fails.pop(key, None)
            else:
                fails[key] = failure
            for alias in keys:
                share_translation(opts, key, alias, fails, output)
            checkpoint([key, *keys])
            done += 1 + len(keys)
        fresh_done += len(ready)
        now = time.monotonic()
        if ready and done < total and now - shown >= 2:
            translation_progress(opts, done, total, fresh_done, len(groups) - fresh_done,
                                 now - started)
            save_fails(opts, fails)
            shown = now

    with contextlib.ExitStack() as stack:
        n = min(opts.j, len(groups))
        pool = getattr(opts, "pool", None) or stack.enter_context(BuildPool(n))
        for worker in pool.translators_for(argv, n):
            available.put(worker)
        ex = pool.executor
        for job, f, loc, keys in groups:
            if len(pending) >= 2 * n:
                finish()
            future = ex.submit(run, translation_request(job, gd, f, loc))
            pending[future] = job["key"], keys
        while pending:
            finish()


DONE_NAME = "xlate_done.txt"  # a translator's pass over every shader, so far


def read_done(work):
    """(translator hash, keys) of the work dir's unfinished pass: the keys
    a pass with a translator new to the work dir finished before it
    stopped. (None, empty) without one."""
    try:
        with open(os.path.join(work, DONE_NAME)) as f:
            words = f.read().split()
    except OSError:
        return None, set()
    return (words[0], set(words[1:])) if words else (None, set())


def translation_plan(opts, jobs, before, fails, redo=()):
    """Resume a translator change using only completed jobs of the same identity."""
    journal = os.path.join(opts.work, DONE_NAME)
    marker, done = read_done(opts.work)
    if not os.path.exists(journal) and same_translator(before, opts.tools):
        if not redo:
            return pending_translations(opts, jobs, fails), fails, None, 0
        needed = {j["key"] for j in pending_translations(opts, jobs, fails)}
        return [j for j in jobs if j["key"] in redo or j["key"] in needed], fails, None, 0

    identity = opts.tools.get("xlate_output") or opts.tools["xlate"]
    # Upstream's first line was the DLL/host hash. The optimized path also
    # identifies generated code independently of transport, and tracks debug mode.
    token = "o2n:%s:%s" % (int(opts.tools.get("xlate_debug", False)), identity)
    if marker != token:
        legacy = marker and not translation_options(opts) and not opts.tools.get("xlate_debug", False) and (
            marker == opts.tools.get("xlate") or
            (not marker.startswith("o2n:") and marker == legacy_xlate_hash(opts)))
        if not legacy:
            done = set()
    done = {j["key"] for j in jobs if j["key"] in done}
    # Replace the journal before removing old files. A stop at any point
    # can only reuse a checkpoint whose identity and outputs both match.
    with atomic_output(journal, "w", encoding="ascii", newline="\n") as f:
        f.write(token + "\n")
        f.writelines(key + "\n" for key in sorted(done))
    reset_translations(opts, keep=done)
    fails = {k: v for k, v in fails.items() if k in done}
    new = pending_translations(opts, jobs, fails)
    return new, fails, journal, len(jobs) - len(new)


def finish_translation(opts):
    write_tools(opts.work, opts.tools)
    with contextlib.suppress(FileNotFoundError):
        os.unlink(os.path.join(opts.work, DONE_NAME))


def translator_args(opts):
    args = [opts.host] if opts.host else []
    args.extend(flag for flag in optimization_flags(opts) if flag != "--compute-cbuf-opt")
    return args


def unique_jobs(jobs):
    by_key = {}
    for job in jobs:
        key = job["key"]
        if by_key.setdefault(key, job) != job:
            raise ValueError("conflicting shader jobs for " + key)
    return list(by_key.values())


def translate(opts, jobs, fails, journal=None):
    """Translate one representative per semantic input and share its outputs."""
    if not jobs:
        return
    sources = source_manifest(opts)

    @functools.lru_cache(maxsize=128)
    def output(key):
        digest, size = sources.info(opts, key)
        with open(os.path.join(opts.work, "glsl", key + ".json"), "rb") as f:
            return digest, size, f.read()

    completed = []

    def checkpoint(keys, flush=False):
        if journal is None:
            return
        completed.extend(keys)
        if completed and (flush or len(completed) >= BATCH):
            # Failures must reach disk before the journal can skip their keys.
            save_fails(opts, fails)
            with open(journal, "a", encoding="ascii", newline="\n") as f:
                f.writelines(key + "\n" for key in completed)
            completed.clear()

    # Job-driven alternatives share the baseline worker. CLI-driven alternatives
    # use their own argv, just as they do with legacy glsl batches.
    baseline = getattr(opts, "baseline", None) or opts
    argv = xlate_argv(opts.xlate) + ["worker"] + translator_args(baseline)
    if not hasattr(opts, "xlate_worker"):
        opts.xlate_worker = worker_supported(argv, XLATE_READY)
    jobs = unique_jobs(jobs)
    total = len(jobs)
    shader_progress(opts, "translated", 0, total)
    with contextlib.ExitStack() as stack:
        groups = translation_groups(opts, jobs, stack)
        if opts.xlate_worker:
            translate_work(opts, groups, total, fails, argv, output, checkpoint)
        else:
            translate_legacy(opts, groups, total, fails, output, checkpoint)
    checkpoint((), flush=True)
    save_fails(opts, fails)
    sources.save()
    shader_progress(opts, "translated", total, total)


def translate_legacy(opts, groups, total, fails, output, checkpoint):
    step = BATCH * opts.j
    os.makedirs(os.path.join(opts.work, "in"), exist_ok=True)
    done = 0
    started = time.monotonic()
    for offset in range(0, len(groups), step):
        chunk = groups[offset:offset + step]
        batch = [job for job, _, _, _ in chunk]
        for job, f, loc, _ in chunk:
            write_inputs(job, *input_slices(f, *loc))
        try:
            new = translate_batch(opts, batch)
        finally:
            drop_inputs(batch)
        for job in batch:
            fails.pop(job["key"], None)
        fails.update(new)
        keys_done = [job["key"] for job in batch]
        pack_glsl_batch(opts, [key for key in keys_done if key not in fails])
        for job, _, _, keys in chunk:
            for key in keys:
                share_translation(opts, job["key"], key, fails, output)
            keys_done.extend(keys)
        checkpoint(keys_done)
        save_fails(opts, fails)
        done += len(keys_done)
        fresh_done = offset + len(batch)
        if done < total:
            translation_progress(opts, done, total, fresh_done, len(groups) - fresh_done,
                                 time.monotonic() - started)


def translate_batch(opts, jobs):
    gd = os.path.join(opts.work, "glsl")
    os.makedirs(gd, exist_ok=True)
    n = min(opts.j, len(jobs))
    chunks = [jobs[i::n] for i in range(n)]

    def run(chunk):
        with tempfile.TemporaryDirectory(dir=opts.work, prefix="xlate.") as stage:
            jp = os.path.join(stage, "jobs.json")
            with open(jp, "w") as f:
                json.dump(chunk, f)
            r = subprocess.run(xlate_argv(opts.xlate) + ["glsl", jp, stage] +
                               translator_args(opts), capture_output=True,
                               encoding="utf-8", errors="replace", creationflags=CREATE_NO_WINDOW)
            for job in chunk:
                key = job["key"]
                if nonempty(os.path.join(stage, key + ".json")):
                    for suffix in (".glsl", ".json"):
                        name = key + suffix
                        replace_file(os.path.join(stage, name), os.path.join(gd, name))
        out = {}
        for line in r.stderr.splitlines():
            if line.startswith("FAIL\t"):
                _f, key, _st, msg, where = (line.split("\t") + [""] * 5)[:5]
                out[key] = (msg, where)
        if r.returncode not in (0, 1) and not out:
            die("the translator failed: %s" % r.stderr.strip()[-500:])
        return out

    with cf.ThreadPoolExecutor(n) as ex:
        new = {}
        for out in ex.map(run, chunks):
            new.update(out)
    return new


def save_fails(opts, fails):
    path = os.path.join(opts.work, "xlate_fails.tsv")
    with atomic_output(path, "w") as f:
        for key, (msg, where) in sorted(fails.items()):
            f.write("%s\t%s\t%s\n" % (key, msg.replace("\t", " "), where.replace("\t", " ")))


def load_fails(opts):
    fails = {}
    p = os.path.join(opts.work, "xlate_fails.tsv")
    if os.path.exists(p):
        with open(p) as f:
            for line in f:
                key, msg, where = (line.rstrip("\n").split("\t") + ["", ""])[:3]
                fails[key] = (msg, where)
    return fails


def pending_translations(opts, jobs, fails):
    files = set(os.listdir(os.path.join(opts.work, "glsl")))
    return [j for j in jobs if j["key"] not in fails and
            (j["key"] + ".json" not in files or
             (j["key"] + ".glsl.gz" not in files and j["key"] + ".glsl" not in files))]


def reset_translations(opts, keep=()):
    """Remove incompatible outputs, including keys outside the current selection."""
    directory = os.path.join(opts.work, "glsl")
    for name in os.listdir(directory):
        key, _, ext = name.partition(".")
        if KEY.fullmatch(key) and key not in keep and ext in ("json", "glsl", "glsl.gz"):
            os.unlink(os.path.join(directory, name))
    if not keep:
        with contextlib.suppress(FileNotFoundError):
            os.unlink(os.path.join(opts.work, "xlate_fails.tsv"))
    with contextlib.suppress(FileNotFoundError):
        os.unlink(os.path.join(opts.work, "glsl-manifest.json"))
    opts.sources = SourceManifest(opts)


def image_line(text):
    """A '<key> <slot> 0x<NVN format> <texel buffer>' line of a runtime
    logs/shader-images.txt, or a '<key> t<binding> pitch' line (a texture
    binding given a pitch-linear texture), normalised; None for another."""
    p = text.split()
    if len(p) == 3 and KEY.fullmatch(p[0]) and p[1][:1] == "t" and p[2] == "pitch":
        with contextlib.suppress(ValueError):
            return "%s t%d pitch" % (p[0], int(p[1][1:]))
    elif len(p) >= 3 and KEY.fullmatch(p[0]):
        with contextlib.suppress(ValueError):
            return "%s %d 0x%x %s" % (p[0], int(p[1]), int(p[2], 16), p[3] if len(p) > 3 else "0")
    return None


def image_lines(path):
    """The lines of a shader-images.txt (image_line), normalised."""
    with open(path) as f:
        return {ln for ln in map(image_line, f) if ln}


def known_images(opts, rows):
    """Every image format line the extraction's shaders were ever bound with:
    <extract dir>/shader-images.txt plus the --images files, and the
    profile's shader_image lines. Lines of other games' shaders (the shared
    logs/ of older titles) are left out. New lines of --images files are
    added to the file, so a pack built later, in another work dir or without
    --images, still translates those loads with their formats; the
    profile's are not (it gives them to every build). Returns (lines, how
    many were new)."""
    path = os.path.join(opts.extract, "shader-images.txt")
    have = image_lines(path) if os.path.exists(path) else set()
    given = set()
    for p in opts.images:
        given |= image_lines(p)
    given = {ln for ln in given if ln.split()[0] in rows}
    new = given - have
    if new:
        with atomic_output(path) as f:
            f.write("".join(ln + "\n" for ln in sorted(have | new)))
    prof = {ln for ln in getattr(opts, "profile_images", ()) if ln.split()[0] in rows}
    return sorted(have | new | prof), len(new)


def program_links(opts):
    """Read a complete programs.tsv, or return None when it cannot be trusted."""
    extract = getattr(opts, "extract", None)
    if not extract:
        return None
    try:
        with open(os.path.join(extract, "programs.tsv"), encoding="utf-8") as f:
            text = f.read()
    except (OSError, UnicodeError):
        return None
    lines = text.splitlines()
    if not lines or not text.endswith("\n") or lines[0].split() != list(NVN2_STAGE_INDEX):
        return None
    links = [line.split() for line in lines[1:]]
    if any(len(row) != 5 or any(k != "-" and not KEY.fullmatch(k) for k in row) for row in links):
        return None
    # An interrupted copy may end on a row boundary. The extractor reports
    # the full count in summary.txt when it records program links.
    try:
        with open(os.path.join(extract, "summary.txt"), "rb") as f:
            for line in f:
                if line.startswith(b"graphics programs of two or more stages in the containers:"):
                    if line.split(b":", 1)[1].strip() != str(len(links)).encode("ascii"):
                        return None
                    break
    except FileNotFoundError:
        pass
    except OSError:
        return None
    return links


def sph_header(opts, row):
    _st, part, off, nctl, ncode = row
    if not part or off < 0 or nctl < 0 or ncode < 0x50:
        raise ValueError("missing or short SPH")
    with open(os.path.join(opts.extract, "parts", part), "rb") as f:
        start = off + nctl
        if start > os.fstat(f.fileno()).st_size - 0x50:
            raise ValueError("SPH outside its part")
        f.seek(start)
        header = f.read(0x50)
    if len(header) != 0x50:
        raise ValueError("short SPH")
    return header


def sph_mask(st, h):
    """The generic attributes (bit = location) a Switch 2 shader's header says
    it writes (vertex, domain, geometry: output map at +0x36, 4 bits each) or
    reads (pixel: input map at +0x18, one byte each). Its code area starts
    with the 0x50-byte header."""
    if st == "ps":
        return sum(1 << i for i in range(32) if h[0x18 + i])
    return sum(1 << i for i in range(32) if (h[0x36 + i // 2] >> (i & 1) * 4) & 15)


def linked_outputs(opts, rows):
    """Union direct PS inputs. Any unsafe link vetoes pruning for that VS."""
    links = program_links(opts)
    if not rows or not links:
        return {}
    masks, blocked, inputs = {}, set(), {}
    for vs, hs, ds, gs, ps in links:
        vs_row, ps_row = rows.get(vs), rows.get(ps)
        if vs == "-" or not vs_row or vs_row[0] != "vs" or vs in blocked:
            continue
        if (hs, ds, gs) != ("-", "-", "-") or ps == "-" or not ps_row or ps_row[0] != "ps":
            blocked.add(vs)
            continue
        try:
            if vs not in masks:
                word, = struct.unpack_from("<I", sph_header(opts, vs_row))
                stage = word >> 10 & 15
                # SPH stream-out mask and the older GLSLC vertex header encoding.
                if word >> 28 or not (stage == 1 or (stage == 0 and word & 31 == 1)):
                    blocked.add(vs)
                    continue
            if ps not in inputs:
                header = sph_header(opts, ps_row)
                if (struct.unpack_from("<I", header)[0] >> 10 & 15) != 5:
                    raise ValueError("invalid fragment SPH stage")
                inputs[ps] = sph_mask("ps", header)
            masks[vs] = masks.get(vs, 0) | inputs[ps]
        except (OSError, ValueError):
            blocked.add(vs)
    return {k: v for k, v in masks.items() if k not in blocked}


def gs_programs(opts, rows):
    """{pass-through geometry shader key: the attributes it forwards}: over
    the programs of <extract dir>/programs.tsv it is in, what the stage
    before it (domain, else vertex) writes and the pixel shader reads. The
    hardware forwards what the program links; the translator, which sees one
    shader, copies all 32 attributes without this, which costs GPU time.
    One not in any program keeps all 32. Returns ({}, None) without
    usable programs.tsv."""
    links = program_links(opts)
    if links is None or rows is None:
        return {}, None
    masks, cache, blocked = {}, {}, set()

    def m(k, stage):
        row = rows.get(k)
        if not row or row[0] != stage:
            raise ValueError("missing or mismatched linked shader")
        if k not in cache:
            cache[k] = sph_mask(stage, sph_header(opts, row))
        return cache[k]

    n = 0
    for vs, _hs, ds, gs, ps in links:
        row = rows.get(gs)
        if gs == "-" or not row or row[0] != "gs" or gs in blocked:
            continue
        try:
            if not sph_header(opts, row)[3] & 1:
                continue
            before = ds if ds != "-" else vs
            masks[gs] = masks.get(gs, 0) | (m(before, "ds" if ds != "-" else "vs") & m(ps, "ps"))
            n += 1
        except (OSError, ValueError):
            blocked.add(gs)
    return {k: v for k, v in masks.items() if k not in blocked}, n


def tess_programs(opts, rows):
    """{domain shader key: the hull shaders (sorted) of its programs in
    <extract dir>/programs.tsv}."""
    path = os.path.join(opts.extract, "programs.tsv")
    hulls = collections.defaultdict(set)
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                w = line.split()
                if len(w) == 5 and w[0] != "vs" and w[1] in rows and w[2] in rows:
                    hulls[w[2]].add(w[1])
    return {k: sorted(v) for k, v in hulls.items()}


def sph_reads(opts, k):
    """The components of the generic attributes (bit 4 * location +
    component) a Switch 2 shader's header says it reads: the input map at
    +0x18, 2 bits a component in a pixel shader's, 1 in the others'."""
    h = sph_header(opts, opts.rows[k])
    if opts.rows[k][0] != "ps":
        return int.from_bytes(h[0x18:0x28], "little")
    return sum(1 << (4 * i + c) for i in range(32) for c in range(4) if h[0x18 + i] >> 2 * c & 3)


def trim_reads(opts, rows, keys):
    """({vertex shader: components read}, {vertex shader: why it stays
    whole}) for the shader_trim lines' shaders among keys: over the programs
    of <extract dir>/programs.tsv each is in, what the next stage reads,
    and behind a pass-through geometry shader what the pixel shader reads
    too. One stays whole when a program's reads are not known: a shader that
    is not in the extraction, or one the profile replaces (the replacement
    may read more)."""
    keys = sorted(opts.trims.intersection(keys))
    for k in keys:
        if rows[k][0] != "vs":
            die("shader_trim = %s: not a vertex shader (%s)" % (k, rows[k][0]))
    if not keys:
        return {}, {}
    path = os.path.join(opts.extract, "programs.tsv")
    if not os.path.exists(path):
        return {}, dict.fromkeys(keys, "no programs.tsv in the extraction: extract again")
    swapped = {f for frms, _src in opts.swaps.values() for f in frms}
    reads, whole, cache = {}, {}, {}

    def of(k):
        if k not in cache:
            cache[k] = sph_reads(opts, k)
        return cache[k]

    with open(path) as f:
        for line in f:
            w = line.split()
            if len(w) != 5 or w[0] not in opts.trims or w[0] not in rows:
                continue
            after = [k for k in w[1:] if k != "-"]
            bad = [k for k in after if k not in rows or k in swapped]
            if bad:
                whole[w[0]] = "a program's %s is %s" % (
                    bad[0], "replaced by the profile" if bad[0] in rows else "not extracted")
                continue
            m = of(after[0]) if after else 0
            if w[3] != "-" and w[4] != "-" and sph_header(opts, rows[w[3]])[3] & 1:
                m |= of(w[4])
            reads[w[0]] = reads.get(w[0], 0) | m
    for k in keys:
        if k not in reads:
            whole.setdefault(k, "in no program of programs.tsv")
    return ({k: reads[k] for k in keys if k not in whole},
            {k: whole[k] for k in keys if k in whole})


def stage_stale(opts, jobs):
    """The geometry and domain shader jobs translated with other fields of
    their stage (gs_viewport_relative, gs_attributes, tess) than the job has
    now: translated again."""
    out = []
    for j in jobs:
        if j["stage"] not in ("gs", "ds"):
            continue
        try:
            with open(os.path.join(opts.work, "glsl", j["key"] + ".json")) as f:
                r = json.load(f)
        except (OSError, ValueError):
            continue
        if bool(r.get("gs_viewport_relative")) != bool(j.get("gs_viewport_relative")) or \
                r.get("gs_attributes") != j.get("gs_attributes") or \
                (r.get("tess") or TESS_DEFAULT) != (j.get("tess") or TESS_DEFAULT):
            out.append(j)
    return out


def image_formats(opts, jobs):
    """The jobs whose image loads need the bound format: (key, slot) -> NVN
    formats from opts.image_lines (known_images); image slot r is translator
    handle 72 + 2r. Returns the jobs changed (to translate again) and notes."""
    seen = collections.defaultdict(set)
    for line in opts.image_lines:
        p = line.split()
        if p[2] != "pitch":
            seen[(p[0], int(p[1]))].add(int(p[2], 16))
    byk = {j["key"]: j for j in jobs}
    changed, notes = {}, []
    for (key, slot), fmts in sorted(seen.items()):
        j = byk.get(key)
        data = read_glsl(opts, key) if j else None
        if data is None:
            continue
        handle = 72 + 2 * slot
        src = data.decode(errors="replace")
        m = re.search(r"layout \(binding = \d+(?:, (\w+))?\) uniform \w*image\w+ (\w*_i_tcb_%X_\w*);"
                      % handle, src)
        if not m or not re.search(r"image(?:Load|Atomic\w*)\(%s\b" % re.escape(m.group(2)), src):
            continue  # stores are converted from the descriptor's format
        names = {NVN_FMT.get(x) for x in fmts}
        if None in names:
            notes.append("%s image slot %d: NVN format(s) %s have no translator format" % (
                key, slot, ", ".join(hex(x) for x in sorted(fmts))))
            continue
        if len(names) > 1:
            notes.append("%s image slot %d: bound with %d formats (%s); one module cannot "
                         "load all of them" % (key, slot, len(names), ", ".join(sorted(names))))
            continue
        name = names.pop()
        if GLSL_FMT.get(name) == m.group(1):
            continue
        fm = j.setdefault("image_formats", {})
        if fm.get(str(handle)) != name:
            fm[str(handle)] = name
            changed[key] = j
            notes.append("%s image slot %d: declared %s, bound %s" % (key, slot, m.group(1), name))
    return list(changed.values()), notes


def layer_clamps(opts, jobs):
    """The jobs with a texture binding given a pitch-linear texture (the
    't<binding> pitch' lines of opts.image_lines) that samples it as an
    array: "layer_clamp" names those handles, whose array samples the
    translator clamps to the bound texture's last layer, 0 for one that reports
    no layers (Switch 2 hardware clamps the layer; the Switch 1 does not and
    reads past it). Returns the jobs changed (to translate again)."""
    byk = {j["key"]: j for j in jobs}
    binds = collections.defaultdict(set)
    for line in opts.image_lines:
        p = line.split()
        if p[2] == "pitch" and p[0] in byk:
            binds[p[0]].add(int(p[1][1:]))
    changed = []
    for key, bs in sorted(binds.items()):
        info = read_json(os.path.join(opts.work, "glsl", key + ".json")) or {}
        hs = sorted({t["handle"] for t in info.get("textures", []) if t.get("binding") in bs and
                     "Array" in t.get("type", "") and t.get("cbuf_slot", -1) < 0})
        if hs and byk[key].get("layer_clamp") != hs:
            byk[key]["layer_clamp"] = hs
            changed.append(byk[key])
    return changed


# --- compiling -------------------------------------------------------------------------

def read_json(path):
    """A work dir file's JSON, or None: missing, or cut short (empty or
    zeros after the machine stopped before it reached the disk)."""
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def write_json(path, data):
    with atomic_output(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f)


def nonempty(path):
    try:
        return os.path.getsize(path) > 0
    except OSError:
        return False


def compile_memory(size, stage):
    """Estimated working set in bytes. Pixel shaders can hit 1.4 GiB at 1.9 MiB."""
    base, slope = {"ps": (24, 768), "cs": (32, 320)}.get(stage.lower(), (16, 256))
    # Large compute kernels have reached 600 MiB below 768 KiB of input.
    # Keep small-worker estimates stable and grow the tail continuously.
    extra = {"cs": 640, "ps": 96}.get(stage.lower(), 0) * max(0, size - (128 << 10))
    return min(1792 << 20, (base << 20) + size * slope + extra)


MEMORY_HEADROOM = 2 << 30
MEMORY_SAMPLE_SECONDS = 2.0
MEMORY_DROP = 1 << 30
MAX_LARGE_COMPILES = 2


def vm_stat_free(text):
    """The free, inactive, speculative and purgeable pages of macOS' vm_stat,
    in bytes; 0 when it says something else."""
    page = re.search(r"page size of (\d+) bytes", text)
    pages = re.findall(r"^Pages (?:free|inactive|speculative|purgeable):\s+(\d+)\.", text, re.M)
    return int(page.group(1)) * sum(map(int, pages)) if page else 0


def crashed(rc, nt=None):
    """Whether uam's exit status rc is a crash or a timeout (Compiler.run's
    -1): a signal (negative) on Linux. On Windows an exception code (an
    NTSTATUS error, 0x80000000 and up: 0xC0000005 for an access violation,
    0xC00000FD for a stack overflow) or 3, abort's exit status (a failed
    assert, an uncaught exception); uam's own errors exit with 1."""
    if nt is None:
        nt = os.name == "nt"
    return rc < 0 or (nt and (rc == 3 or rc >= 0x80000000))


def free_memory():
    """Available physical memory in bytes, or 0 when unknown."""
    if sys.platform == "darwin":
        try:
            free = vm_stat_free(subprocess.run(["/usr/bin/vm_stat"], capture_output=True,
                                               text=True, timeout=10).stdout)
            # It makes room by compressing what other programs do not use.
            whole = subprocess.run(["/usr/sbin/sysctl", "-n", "hw.memsize"], capture_output=True,
                                   text=True, timeout=10).stdout.strip()
            return max(free, int(whole) // 3 if whole.isdigit() else 0)
        except (OSError, subprocess.SubprocessError):
            return 0
    try:
        with open("/proc/meminfo") as f:
            for line in f:
                if line.startswith("MemAvailable:"):
                    return int(line.split()[1]) * 1024
    except OSError:
        pass
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        class MemoryStatus(ctypes.Structure):
            _fields_ = [
                ("dwLength", wintypes.DWORD),
                ("dwMemoryLoad", wintypes.DWORD),
                ("ullTotalPhys", ctypes.c_ulonglong),
                ("ullAvailPhys", ctypes.c_ulonglong),
                ("ullTotalPageFile", ctypes.c_ulonglong),
                ("ullAvailPageFile", ctypes.c_ulonglong),
                ("ullTotalVirtual", ctypes.c_ulonglong),
                ("ullAvailVirtual", ctypes.c_ulonglong),
                ("ullAvailExtendedVirtual", ctypes.c_ulonglong),
            ]

        status = MemoryStatus(dwLength=ctypes.sizeof(MemoryStatus))
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            return status.ullAvailPhys
    return 0


def compile_cost(size):
    """How long uam takes for a GLSL source of `size` bytes, in relative
    units: size^1.6, plus 2 for each start of uam (it counts in builds of
    many small sources). The time left runs long at the start, while the
    largest sources compile first."""
    return 2 + (size / 1e4) ** 1.6


class MemBudget:
    """Admission for direct Compiler.run callers such as o2n_uamcheck."""

    def __init__(self, total):
        self.total, self.used, self.cond = total or None, 0, threading.Condition()

    def take(self, need):
        with self.cond:
            if self.total is None:
                free = free_memory()
                self.total = max(1, free - MEMORY_HEADROOM) if free else 0
            if self.total <= 0:
                return
            while self.used and self.used + need > self.total:
                self.cond.wait()
            self.used += need

    def give(self, need):
        if self.total <= 0:
            return
        with self.cond:
            self.used -= need
            self.cond.notify_all()


def admitted_compiles(ex, workers, budget, queue, compile_group, *,
                      sample_memory=None, clock=None, large_queue=(), stats=None, heartbeat=None):
    """Prefer long jobs, with at most two large sources and small jobs filling gaps."""
    automatic = not budget
    sample_memory = sample_memory or free_memory
    clock = clock or time.monotonic
    next_sample = None
    epoch = headroom = sampled = previous = 0
    paused = False
    pending = collections.deque(queue)
    large = collections.deque(large_queue)
    running, backfill = {}, set()
    used = borrowed = active_large = 0
    while pending or large or running:
        while (pending or large) and len(running) < workers:
            if automatic:
                now = clock()
                if next_sample is None or now >= next_sample:
                    free = sample_memory()
                    paused = previous - free >= MEMORY_DROP
                    previous = free
                    sampled = headroom = max(0, free - MEMORY_HEADROOM)
                    epoch += 1
                    next_sample = now + MEMORY_SAMPLE_SECONDS
                elif large and active_large < MAX_LARGE_COMPILES and not paused:
                    # A live check may tighten this epoch, never replenish it.
                    free = sample_memory()
                    paused = previous - free >= MEMORY_DROP
                    if paused:
                        previous = free  # Do not count the same drop again next epoch.
                    sampled = min(sampled, max(0, free - MEMORY_HEADROOM))
                    headroom = min(headroom, sampled)
                budget = used + headroom
            take_large = bool(large) and active_large < MAX_LARGE_COMPILES and not paused
            candidates = large if take_large else pending
            if not candidates:
                break
            need, group = candidates[0]
            if not running or used + need <= budget:
                candidates.popleft()
                backfill.clear()
                borrowed = 0
                future = ex.submit(compile_group, *group)
            else:
                if not pending:
                    break
                small, group = pending[-1]
                if used + small > budget or borrowed + small > budget - need:
                    break
                pending.pop()
                take_large = False
                need = small
                future = ex.submit(compile_group, *group)
                backfill.add(future)
                borrowed += need
            if take_large:
                active_large += 1
            running[future] = need, epoch, take_large
            used += need
            if automatic:
                headroom = max(0, headroom - need)
        timeout = None
        if len(running) < workers and (pending or (large and active_large < MAX_LARGE_COMPILES)):
            if stats is not None:
                stats["waits"] += 1
            if automatic:
                timeout = max(0, next_sample - clock())
        if heartbeat:
            heartbeat(len(pending) + len(large), active_large)
            timeout = 15 if timeout is None else min(15, timeout)
        if not running:
            # A sharp drop suspended the only remaining class of work.
            time.sleep(timeout)
            continue
        done, _ = cf.wait(running, timeout=timeout, return_when=cf.FIRST_COMPLETED)
        for future in done:
            need, admitted_epoch, was_large = running.pop(future)
            used -= need
            if was_large:
                active_large -= 1
            # Older jobs' RSS was already reflected in the current sample.
            if automatic and admitted_epoch == epoch:
                headroom = min(sampled, headroom + need)
            if future in backfill:
                backfill.remove(future)
                borrowed -= need
            yield future.result()


def same_module(src, stat, dst, target):
    if target is None or stat.st_size != target.st_size:
        return False
    if stat.st_ino and os.path.samestat(stat, target):
        return True
    try:
        with open(src, "rb") as a, open(dst, "rb") as b:
            return all(block == b.read(len(block)) for block in iter(lambda: a.read(65536), b""))
    except OSError:
        return False


def module_stage(path):
    """DKSH program type of a legacy success, or None if it cannot be read."""
    try:
        with open(path, "rb") as f:
            header = f.read(24)
            if header[:4] != b"DKSH":
                return None
            f.seek(struct.unpack_from("<I", header, 16)[0])
            return struct.unpack("<I", f.read(4))[0]
    except (OSError, struct.error):
        return None


@functools.cache
def setarch_prefix():
    if not sys.platform.startswith("linux") or not shutil.which("setarch"):
        return []
    try:
        r = subprocess.run(["setarch", "-R", "true"], capture_output=True, timeout=5)
    except (OSError, subprocess.TimeoutExpired):
        return []
    return ["setarch", "-R"] if r.returncode == 0 else []


class Compiler:
    auto_maxregs = False

    def __init__(self, opts):
        self.opts = opts
        if not hasattr(opts, "compiled_calls"):
            opts.compiled_calls = {}
        self.auto_maxregs = getattr(opts, "auto_maxregs", False)
        if self.auto_maxregs and not hasattr(opts, "auto_wins"):
            opts.auto_wins = {}
        self.uam_hash = opts.tools["uam"]
        self.uam_id = opts.tools.get("uam_id", "")
        self.changes = UamChanges(opts.uam, self.uam_id, known=opts.tools.get("uam_ids"))
        self.kept = 0  # results of an earlier uam its changes do not reach
        self.kept_lock = threading.Lock()
        self.env = dict(os.environ)
        # Both one-shot and batch compilation inherit the same retry policy.
        self.env.setdefault("UAM_RA_RETRIES", UAM_DEFAULT_RA_RETRIES)
        if getattr(opts, "stock_pass", False):
            self.env.pop("O2N_UAM_MAXREG", None)
        self.prefix = setarch_prefix()
        self.batch_argv = self.prefix + [self.opts.uam, "--batch"]
        self.pool = getattr(opts, "pool", None)
        self.batch_supported = self.pool.batch if self.pool else None
        self.workers_lock = threading.Lock()
        self.workers = self.pool.uam if self.pool else {}
        self.env_options = tuple(sorted((k, v) for k, v in self.env.items() if k.startswith(
            ("O2N_UAM_", "UAM_", "NV50_PROG_", "GLSL_TO_TGSI_", "GALLIUM_"))))
        self.legacy_options = (3600, tuple(self.prefix), (("UAM_RA_RETRIES", "16"),))
        self.budget = MemBudget(opts.mem)

    @contextlib.contextmanager
    def slot(self, src, stage):
        """The source's share of the memory budget while uam runs."""
        need = compile_memory(os.path.getsize(src), stage)
        self.budget.take(need)
        try:
            yield
        finally:
            self.budget.give(need)

    def run(self, st, dst, src, cap=0, *, admitted=False):
        """(rc, text): rc < 0 for a signal (crash) or a timeout. cap: the
        register limit (0: uam's own)."""
        env = self.env
        if cap:
            env = dict(env, O2N_UAM_MAXREG=str(cap))
        try:
            with contextlib.nullcontext() if admitted else self.slot(src, st):
                r = subprocess.run(self.prefix + [self.opts.uam, "-s", UAM_STAGE[st], "-o", dst,
                                                  src], capture_output=True, encoding="utf-8",
                                   errors="replace", creationflags=CREATE_NO_WINDOW,
                                   timeout=self.opts.timeout, env=env)
            return r.returncode, (r.stderr + r.stdout).strip()
        except subprocess.TimeoutExpired:
            return -1, "error: uam timeout after %d s" % self.opts.timeout

    def close(self):
        if self.pool:
            return
        for worker in self.workers.values():
            worker.close()
        self.workers.clear()

    def run_source(self, st, dst, src, data, cap):
        with self.workers_lock:
            if self.batch_supported is None:
                self.batch_supported = worker_supported(self.batch_argv, UAM_READY, self.env)
                if self.pool:
                    self.pool.batch = self.batch_supported
            worker = None
            if self.batch_supported:
                tid = threading.get_ident()
                if tid not in self.workers:
                    self.workers[tid] = FramedWorker(self.batch_argv, UAM_READY, self.env, UAM_RECYCLE)
                worker = self.workers[tid]
        remove_temp(dst)
        if worker is None:
            with open(src, "wb") as f:
                f.write(data)
            return self.run(st, dst, src, cap, admitted=True)

        path = os.fsencode(os.path.abspath(dst))
        header = "%s %d -1 -1 -1 %d %d\n" % (UAM_STAGE[st], cap or -1, len(path), len(data))
        try:
            line, diagnostics = worker.exchange((header.encode("ascii"), path, data),
                                                self.opts.timeout, last=len(data) > UAM_LARGE)
            if re.fullmatch(rb"OK [0-9]+", line) and int(line[3:]) == os.path.getsize(dst) > 0:
                return 0, diagnostics
            error = re.fullmatch(rb"ERR ([1-9][0-9]*) (.*)", line)
            if error:
                return int(error[1]), diagnostics or error[2].decode("utf-8", errors="replace")
            raise WorkerError("invalid uam batch response")
        except (WorkerError, OSError) as e:
            worker.close(kill=True)
            return getattr(e, "rc", -1), "error: uam batch: %s" % e

    def should_sweep(self, stage, cap):
        return self.auto_maxregs and not cap and stage in ("ps", "vs", "cs")

    def signature(self, job, digest):
        cap = self.opts.maxregs.get(job["key"], 0)
        env = tuple((k, v) for k, v in self.env_options if not cap or k != "O2N_UAM_MAXREG")
        options = (self.opts.timeout, tuple(self.prefix), env)
        if self.should_sweep(job["stage"], cap):
            # An ordinary or legacy cache hit cannot stand in for a completed sweep.
            options += ("auto-maxregs-v1",)
        return digest, job["stage"], cap, options

    @staticmethod
    def cache_key(signature):
        return hashlib.sha256(json.dumps(signature).encode("utf-8")).hexdigest()

    def cached_txq_failures(self, groups):
        """Find unfinished textureSize recovery work without reading success memos."""
        cache = os.path.join(self.opts.work, "comp", "by-source")
        failed = {}
        for sig, group in groups.items():
            key = self.cache_key(sig)
            if key + ".json" not in self.cached or key + ".dksh" in self.cached:
                continue
            memo = read_json(os.path.join(cache, key + ".json"))
            if (isinstance(memo, dict) and memo.get("glsl") == sig[0] and
                    memo.get("uam") == self.uam_hash and memo.get("rc") and
                    "invalid swizzle" in (memo.get("err") or "")):
                for job in group:
                    failed[job["key"]] = (memo["rc"], memo["err"], memo.get("secs", 0),
                                          memo.get("note", ""))
        return failed

    def reusable(self, memo, data, dst, modules=None):
        if not isinstance(memo, dict) or "rc" not in memo:
            return False
        if memo["rc"] == 0:
            if modules is None:
                if not nonempty(dst):
                    return False
            else:
                stat = modules.get(os.path.basename(dst))
                if stat is None or not stat.st_size:
                    return False
        if memo.get("uam") == self.uam_hash:
            return True
        if not self.changes.keeps(memo, data, dst):
            return False
        with self.kept_lock:
            self.kept += 1
        return True

    def compile(self, signature, group, *, cache_only=False):
        """Compile or reuse one source, then publish its module under each key."""
        h, st, cap, options = signature
        key = group[0]["key"]
        w = self.opts.work
        cache_key = self.cache_key(signature)
        cache = os.path.join(w, "comp", "by-source", cache_key)
        dst, memo = cache + ".dksh", cache + ".json"
        dk = os.path.join(w, "dksh")
        legacy = os.path.join(w, "comp")

        @functools.cache
        def data():
            return source(self.opts, key)

        fresh = False
        m = read_json(memo) if cache_key + ".json" in self.cached else None
        stat = self.cached.get(cache_key + ".dksh")
        if not isinstance(m, dict) or m.get("glsl") != h or not self.reusable(m, data, dst, self.cached):
            # Old records have only a key, source and cap. A successful DKSH
            # also carries its stage. An unsigned Windows crash was not retried
            # by the old builder, so give it the new fallback.
            m = None
            if options == self.legacy_options:
                for job in group:
                    k = job["key"]
                    if k + ".json" not in self.legacy:
                        continue
                    old = read_json(os.path.join(legacy, k + ".json"))
                    mod = os.path.join(dk, k + ".dksh")
                    if not isinstance(old, dict) or old.get("glsl") != h or \
                            old.get("maxreg", 0) != cap or "rc" not in old:
                        continue
                    rc = old["rc"]
                    if rc == 0 and module_stage(mod) != DKSH_PROGRAM_TYPE[st]:
                        continue
                    if os.name == "nt" and rc >= 0 and crashed(rc):
                        continue
                    if self.reusable(old, data, mod, self.aliases):
                        m = old
                        self.store(dst, memo, m, mod)
                        break
            if m is None:
                if cache_only:
                    return None
                fresh = True
                m = self._compile(key, st, dst, memo, h, data(), cap)
                if m["rc"] != 0:
                    for path in (os.path.join(legacy, key + ".json"),
                                 os.path.join(dk, key + ".dksh")):
                        with contextlib.suppress(FileNotFoundError):
                            os.unlink(path)
            stat = os.stat(dst) if m["rc"] == 0 else None
        if m["rc"] == 0:
            for job in group:
                k = job["key"]
                target = os.path.join(dk, k + ".dksh")
                if not same_module(dst, stat, target, self.aliases.get(k + ".dksh")):
                    with contextlib.suppress(FileNotFoundError):
                        os.unlink(os.path.join(legacy, k + ".json"))
                    link_or_copy(dst, target)
        calls = m.get("calls")
        for job in group:
            self.opts.compiled_calls[job["key"]] = calls
            if self.auto_maxregs:
                select_auto_win(self.opts, job["key"], m.get("auto_win"))
        return signature, group, fresh, m["rc"], m.get("err", ""), m.get("secs", 0), m.get("note", "")

    @staticmethod
    def store(dst, memo, result, module, *, move=False):
        with contextlib.suppress(FileNotFoundError):
            os.unlink(memo)
        if result["rc"] == 0:
            if move:
                replace_file(module, dst)
            else:
                link_or_copy(module, dst)
        else:
            with contextlib.suppress(FileNotFoundError):
                os.unlink(dst)
        write_json(memo, result)

    def sweep(self, st, module, src, data):
        """Keep the initial module intact until a verified winner is available."""
        import o2n_maxregs

        trial = module + ".trial"

        def compile_cap(limit):
            rc, _ = self.run_source(st, trial, src, data, limit)
            if rc == 0 and nonempty(trial):
                with open(trial, "rb") as f:
                    return f.read()
            return None

        try:
            with open(module, "rb") as f:
                result = o2n_maxregs.auto_cap_shader(compile_cap, st, f.read())
            if result is None:
                return None
            cap, winner, stats = result
            with open(module, "wb") as f:
                f.write(winner)
            family = o2n_maxregs.classify_glsl_family(st, data.decode(errors="replace"))
            return dict(cap=cap, stage=st, family=family, **stats)
        finally:
            remove_temp(trial)

    def _compile(self, key, st, dst, memo, h, data, cap):
        t0 = time.time()
        base = temp_path(os.path.join(self.opts.work, "tmp", key))
        src, npsrc, module = base + ".glsl", base + ".np.glsl", base + ".dksh"
        moved = retry = False
        try:
            rc, err = self.run_source(st, module, src, data, cap)
            note = ""
            if crashed(rc):
                no_precise = PRECISE.sub("", data.decode(errors="replace")).encode("utf-8")
                retry = True
                rc2, err2 = self.run_source(st, module, npsrc, no_precise, cap)
                if rc2 == 0:
                    last = err.splitlines()[-1] if err.strip() else "no message"
                    rc, note = 0, "compiled without 'precise' (%s)" % last[:120]
                else:
                    err = err + "; without precise: " + err2[:300]
            win = None
            if rc == 0 and self.should_sweep(st, cap) is True:
                win = self.sweep(st, module, npsrc if retry else src, no_precise if retry else data)
            out = {"glsl": h, "stage": st, "calls": glsl_calls(data), "uam": self.uam_hash, "rc": rc,
                   "err": err[:2000], "secs": round(time.time() - t0, 2), "note": note}
            if self.uam_id:
                out["uam_id"] = self.uam_id
            if win:
                out["auto_win"] = win
                cap = win["cap"]
            if cap:
                out["maxreg"] = cap
            self.store(dst, memo, out, module, move=True)
            moved = rc == 0
            return out
        finally:
            paths = [] if moved else [module]
            if not self.batch_supported:
                paths.append(src)
                if retry:
                    paths.append(npsrc)
            for path in paths:
                remove_temp(path)


def compile_all(opts, comp, todo, *, resume_retry=None):
    """Each distinct compiler input once, largest first."""
    c = Compiler(opts)
    os.makedirs(os.path.join(opts.work, "tmp"), exist_ok=True)
    cache = os.path.join(opts.work, "comp", "by-source")
    os.makedirs(cache, exist_ok=True)
    c.cached = scan_metadata(cache, (".json", ".dksh"))
    c.legacy = scan_metadata(os.path.join(opts.work, "comp"), ".json")
    c.aliases = scan_metadata(os.path.join(opts.work, "dksh"), ".dksh")
    sources = source_manifest(opts)
    metadata = scan_metadata(os.path.join(opts.work, "glsl"), ".glsl.gz")
    groups = collections.defaultdict(list)
    sizes = {}
    todo = unique_jobs(todo)
    for j in todo:
        key = j["key"]
        if (key in getattr(opts, "trim", {}) or key in getattr(opts, "fixed", {}) or
                key in getattr(opts, "roles", {}) or getattr(opts, "skip_weight", None)):
            data = source(opts, key)
            digest, size = hashlib.sha1(data).hexdigest(), len(data)
        else:
            digest, size = sources.info(opts, key, metadata)
        signature = c.signature(j, digest)
        groups[signature].append(j)
        sizes[signature] = size
    sources.save()
    retried = set()
    if resume_retry is not None:
        failed = c.cached_txq_failures(groups)
        if failed:
            # A stopped run may have reached the failure but never the retry pass.
            retried = resume_retry(failed)
            if retried:
                comp.update((key, failed[key]) for key in retried)
                groups = {sig: [j for j in group if j["key"] not in retried]
                          for sig, group in groups.items()}
                c.cached = scan_metadata(cache, (".json", ".dksh"))

    groups = {sig: group for sig, group in groups.items() if group}
    count = len(groups)
    lab = getattr(opts, "label", "")
    print("o2n_shbuild: %s%d shaders, %d distinct compiler inputs (checking reuse)" %
          (lab, len(todo) - len(retried), count), flush=True)

    def record(result):
        sig, group, fresh, rc, err, secs, note = result
        for i, job in enumerate(group):
            comp[job["key"]] = (rc, err, 0.0 if i else secs, note)
        return sig, fresh, rc

    # Cached modules only need alias publication. Even a huge cache hit
    # must never wait for a compiler memory reservation or large-job slot.
    cached = failed = 0
    checked_at = time.perf_counter()
    for index, (sig, group) in enumerate(list(groups.items()), 1):
        if c.cache_key(sig) + ".json" in c.cached:
            result = c.compile(sig, group, cache_only=True)
            if result is not None:
                _, _, rc = record(result)
                cached += 1
                failed += int(rc != 0)
                del groups[sig]
        if index % 128 == 0 and time.perf_counter() - checked_at >= 5:
            print(f"o2n_shbuild: {lab}cache checked {index}/{count}, reused {cached}", flush=True)
            checked_at = time.perf_counter()
    print(f"o2n_shbuild: {lab}reused {cached} sources ({failed} failed), "
          f"{len(groups)} to compile, {len(retried)} keys retried", flush=True)

    def priority(sig):
        return sizes[sig] * {"cs": 3, "ps": 2}.get(sig[1], 1)

    queue, large = [], []
    for sig in sorted(groups, key=priority, reverse=True):
        target = large if sizes[sig] > UAM_LARGE else queue
        target.append((compile_memory(sizes[sig], sig[1]), (sig, groups[sig])))
    # Progress: each source counted when it is done, at most a line every 2
    # s. The largest go first and take minutes each, so counting in the
    # order handed out (and a line per 1000) showed nothing for an hour or
    # more (12-03).
    done = cached
    fresh_done = done_fresh_cost = 0
    # Persistent workers amortize startup on small shaders. Use the
    # nonlinear estimate when the queue includes large compiles.
    cost = compile_cost if large else float
    remaining_cost = sum(cost(sizes[sig]) for sig in groups if groups[sig])
    stats = dict(waits=0, active=0, peak=0, busy=0.0)
    lock = threading.Lock()

    active = {}
    reported = time.perf_counter()

    def heartbeat(pending, heavy):
        nonlocal reported
        now = time.perf_counter()
        if now - reported < 15:
            return
        reported = now
        with lock:
            slow = sorted((now - start, sig[1], sig[0][:12]) for sig, start in active.items())
        details = ", ".join(f"{stage}/{digest} {age:.0f}s" for age, stage, digest in slow[-3:])
        print(f"o2n_shbuild: {lab}fresh {fresh_done}, reused {done - fresh_done}, failed {failed}, "
              f"pending {pending}, active {len(slow)} ({heavy} large), available {free_memory() >> 20} MiB, "
              f"memory waits {stats['waits']} {details}", flush=True)

    def timed_compile(*args):
        with lock:
            active[args[0]] = time.perf_counter()
            stats["active"] += 1
            stats["peak"] = max(stats["peak"], stats["active"])
        start = time.perf_counter()
        try:
            return c.compile(*args)
        finally:
            elapsed = time.perf_counter() - start
            with lock:
                active.pop(args[0])
                stats["active"] -= 1
                stats["busy"] += elapsed

    wall = time.perf_counter()
    started = shown = time.monotonic()
    shader_progress(opts, "compiled", done, count)
    pool = getattr(opts, "pool", None)
    executor = contextlib.nullcontext(pool.executor) if pool else cf.ThreadPoolExecutor(opts.j)
    with contextlib.closing(c), executor as ex:
        for result in admitted_compiles(
                ex, opts.j, opts.mem, queue, timed_compile, large_queue=large, stats=stats, heartbeat=heartbeat):
            sig, fresh, rc = record(result)
            failed += int(rc != 0)
            done += 1
            size = sizes[sig]
            remaining_cost -= cost(size)
            if fresh:
                fresh_done += 1
                done_fresh_cost += cost(size)
            now = time.monotonic()
            if done == count or now - shown >= 2:
                shown = now
                elapsed = now - started
                eta = None
                if done < count and remaining_cost > 0 and done_fresh_cost and (
                        elapsed >= 30 or (elapsed >= 15 and fresh_done >= 3)):
                    eta = max(1, round(remaining_cost * elapsed / done_fresh_cost))
                shader_progress(opts, "compiled", done, count, eta)
    average = stats["busy"] / max(1e-9, time.perf_counter() - wall)
    print("o2n_shbuild: %sscheduler: average concurrency %.2f, peak workers %d, memory waits %d"
          % (lab, average, stats["peak"], stats["waits"]), flush=True)
    print(f"o2n_shbuild: {lab}fresh {fresh_done}, reused {done - fresh_done}, failed {failed}", flush=True)
    save_learned(opts, c.changes.learned)
    if c.kept:
        print("o2n_shbuild: %s%d of %d sources kept from an earlier uam: its changes do not "
              "reach them (tools/shaders/uam/changes.json)" % (lab, c.kept, count),
              flush=True)
    return retried


def txq_retry(opts, jobs, comp, fails, rounds=4):
    """uam rejects textureSize(sampler2D).b when the texture is really 3D: the
    translator could not know (TXQ has no type) and took 2D. The handle is
    typed as the shader's image of that handle, else Texture3D, and the
    shader translated again, up to `rounds` times."""
    byk = {j["key"]: j for j in jobs}
    gd = os.path.join(opts.work, "glsl")
    retried = set()
    for rnd in range(rounds):
        todo = []
        for k, (rc, err, _s, _n) in list(comp.items()):
            if rc == 0 or "invalid swizzle" not in err:
                continue
            elines = [int(m.group(1)) - 1
                      for m in re.finditer(r"0:(\d+)\(\d+\): error: invalid swizzle", err)]
            if not elines:
                continue
            lines = read_glsl(opts, k).decode(errors="replace").splitlines()
            img_type = {}
            try:
                with open(os.path.join(gd, k + ".json")) as f:
                    for im in json.load(f).get("images", []):
                        img_type[str(im["handle"])] = im["type"]
            except (OSError, ValueError, KeyError):
                pass
            j = byk[k]
            types = j.setdefault("sampler_types", {})
            added = False
            for ln in elines:
                for _name, hx in TXQ_NAME.findall(lines[ln] if ln < len(lines) else ""):
                    hk = str(int(hx, 16))
                    want = img_type.get(hk, "Texture3D")
                    if want.startswith("Texture2D") and "Array" not in want:
                        want = "Texture3D"
                    if types.get(hk) != want:
                        types[hk] = want
                        added = True
            if added:
                todo.append(j)
        if not todo:
            break
        translate(opts, todo, fails)
        save_jobs(opts, jobs)
        ok = [j for j in todo if j["key"] not in fails]
        compile_all(opts, comp, ok)
        retried.update(j["key"] for j in todo)
        print("o2n_shbuild: textureSize retry %d: %d translated again, %d compile now" % (
            rnd + 1, len(todo), sum(comp[j["key"]][0] == 0 for j in ok)), flush=True)
    return retried


SBUF_LIMIT = "exceeds the maximum number of SSBO binding points"


def sbuf_retry(opts, jobs, comp, fails):
    """A compute shader with more storage buffers than uam and deko3d bind
    (16): Switch 2 compute shaders read their uniform buffers through global
    memory too, each one a storage binding. Translated again with those reads
    as uniform buffer reads ("ubo_table_cbuf"), which frees their bindings."""
    todo = [j for j in jobs if j["stage"] == "cs" and not j.get("ubo_table_cbuf") and
            j["key"] in comp and comp[j["key"]][0] != 0 and SBUF_LIMIT in comp[j["key"]][1]]
    if not todo:
        return set()
    for j in todo:
        j["ubo_table_cbuf"] = True
    translate(opts, todo, fails)
    save_jobs(opts, jobs)
    ok = [j for j in todo if j["key"] not in fails]
    compile_all(opts, comp, ok)
    print("o2n_shbuild: storage binding retry: %d translated again, %d compile now" % (
        len(todo), sum(comp[j["key"]][0] == 0 for j in ok)), flush=True)
    return {j["key"] for j in todo}


# --- second version (without the predicated block step) --------------------------

def warps(gprs):
    """Warps of a shader on an SM by its registers (uam's own estimate)."""
    g = (max(gprs, 4) + 7) & ~7
    return 4 * min(16, 16384 // (g * 32))


def dksh_cost(path):
    """(local memory per warp, -warps, code bytes) of a single-program uam
    module: the smaller, the better."""
    with open(path, "rb") as f:
        b = f.read(4096)
    _magic, _hs, _cs, codes, poff, _np = struct.unpack_from("<6I", b, 0)
    _type, _entry, gprs, _c1off, _c1size, scratch = struct.unpack_from("<6I", b, poff)
    return scratch, -warps(gprs), codes


Metrics = collections.namedtuple("Metrics", "scratch warps instructions textures waits gprs")


def dksh_metrics(path):
    """Single-program UAM DKSH, Maxwell bundles of one scheduler word and three ops."""
    with open(path, "rb") as f:
        data = f.read()
    magic, header, control, size, offset, count = struct.unpack_from("<6I", data)
    if (magic != 0x48534B44 or count != 1 or not 24 <= header <= offset or
            offset + 24 > control or control + size > len(data)):
        raise ValueError("invalid DKSH header")
    stage, entry, gprs, c1, length, scratch = struct.unpack_from("<6I", data, offset)
    start = entry + (0 if stage == 5 else 0x50)  # skip graphics SPH
    end = c1 if length else size
    if (stage > 5 or end + length > size or start >= end or (end - start) % 32):
        raise ValueError("invalid DKSH program")
    active = textures = waits = 0
    for pos in range(control + start, control + end, 32):
        sched, *ops = struct.unpack_from("<4Q", data, pos)
        for slot, op in enumerate(ops):
            # UAM fills the final bundle with a self-branch and NOPs.
            if not op or op >> 52 == 0x50b or op in (0xe2400fffff07000f, 0xe2400fffff87000f):
                continue
            active += 1
            waits += bool((sched >> (21 * slot + 11)) & 63)
            # GM107 TEX, TLD4, TEXS/TLDS, TLD, TXD and bindless forms.
            # DF58/DF60 (LOD) and DF4x (TXQ) are queries, not fetches.
            top = op >> 56
            textures += (0xc0 <= top <= 0xc1 or 0xc8 <= top <= 0xcb or
                         0xd8 <= top <= 0xde or op >> 54 == 0x37c)
    if not active:
        raise ValueError("empty DKSH program")
    return Metrics(scratch, warps(gprs), active, textures, waits, gprs)


def tune_winner(variants):
    base = variants["baseline"]

    def cost(m):
        return m.scratch, -m.warps, m.instructions, m.textures, m.waits, m.gprs

    eligible = {name: cost(m) for name, m in variants.items()
                if not (m.scratch and not base.scratch)
                and not (m.warps < base.warps and m.instructions > base.instructions)
                and not (name == "licm" and m.warps < base.warps)}
    frontier = [name for name, score in eligible.items()
                if not any(other != score and all(a <= b for a, b in zip(other, score))
                           for other in eligible.values())]
    return min(frontier, key=eligible.get)  # stable ties retain baseline


def tune_shaders(opts, jobs, comp, fails, redo):
    hot = None
    if opts.hot_list:
        with open(opts.hot_list, encoding="utf-8-sig") as f:
            hot = {line.split()[0].lower() for line in f if line.split()}
    scores = {}
    for job in jobs:
        k = job["key"]
        result = comp.get(k)
        if (hot is not None and k not in hot) or k in fails or not result or result[0]:
            continue
        try:
            scores[k] = {"baseline": dksh_metrics(os.path.join(opts.work, "dksh", k + ".dksh"))}
        except (OSError, ValueError, struct.error):
            continue
    focus = [j for j in jobs if j["key"] in scores]
    merge_u16 = opts.merge_u16_triples or opts.host_answers.get(MERGE_U16) is True
    rounds = {"no-conditional-hoist": focus if opts.host_answers.get(HOIST_OFF, True) else [],
              "compute-cbuf-opt": list(compute_candidates(opts, focus, comp, fails)),
              "c1-fold": [j for j in focus if "c1" in j and not opts.c1_fold],
              "licm": focus if not opts.licm else [],
              "packed-fp16": focus if not opts.packed_fp16 else [],
              "merge-u16-triples": focus if not merge_u16 else [],
              "relax-frag-precise": [j for j in focus if j["stage"] == "ps" and
                                     not opts.relax_frag_precise]}
    variant_wins = {}
    for name, subset in rounds.items():
        if subset:
            variant_wins[name] = second_version(opts, subset, comp, fails, redo, tuning=name, scores=scores)

    out = os.path.join(opts.work, "tuned")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    picked = {}
    with open(os.path.join(out, "metrics.tsv"), "w", encoding="ascii", newline="\n") as f:
        print("key", "variant", *Metrics._fields, "selected", sep="\t", file=f)
        for key, variants in scores.items():
            winner = tune_winner(variants)
            for name, metrics in variants.items():
                print(key, name, *metrics, int(name == winner), sep="\t", file=f)
            if winner != "baseline":
                picked[key] = winner
                if getattr(opts, "auto_maxregs", False):
                    select_auto_win(opts, key, variant_wins[winner].get(key))
                for sub, ext in (("dksh", ".dksh"), ("glsl", ".json")):
                    link_or_copy(os.path.join(opts.work, "tune-" + winner, sub, key + ext),
                                 os.path.join(out, key + ext))
    return picked


def compute_candidates(opts, jobs, comp, fails):
    """Only compare successful baselines with a proven uniform-table load."""
    for job in jobs:
        k = job["key"]
        result = comp.get(k)
        if (job["stage"] == "cs" and not job.get("ubo_table_cbuf") and
                k not in fails and result and result[0] == 0):
            meta = read_json(os.path.join(opts.work, "glsl", k + ".json"))
            if isinstance(meta, dict) and meta.get("ubo_table_candidate"):
                yield dict(job, ubo_table_cbuf=True)


def second_version(opts, jobs, comp, fails, redo, *, cbuf=False, previous=(), tuning=None, scores=None):
    """Build an isolated alternative and link strictly better modules into pick/.
    The cbuf pass competes against any earlier hoist winner as well as baseline.
    Only the hoist pass may rescue a failed baseline.
    """
    bo = Opts.__new__(Opts)
    bo.__dict__.update(opts.__dict__)
    bo.compiled_calls = {}
    bo.auto_wins = {}
    variant = "cbuf" if cbuf else "b"
    if tuning:
        variant = "tune-" + tuning
        cbuf = tuning == "compute-cbuf-opt"
    bo.work = os.path.join(opts.work, variant)
    bo.label = "compute cbuf: " if cbuf else "second version: "
    for sub in ("glsl", "dksh", "comp"):
        os.makedirs(os.path.join(bo.work, sub), exist_ok=True)
    host = dict(opts.host_answers)
    if tuning:
        bo.label = tuning + ": "
        if tuning not in TUNE_XLATE_FLAGS:
            bo.baseline = opts
    if tuning in ("c1-fold", "licm", *TUNE_XLATE_FLAGS):
        setattr(bo, tuning.replace("-", "_"), True)
    elif tuning == "no-conditional-hoist" or (tuning is None and not cbuf):
        host[HOIST_OFF] = False
    bo.host = os.path.join(bo.work, "host.json")
    bo.host_answers = host
    bo.sources = SourceManifest(bo)
    if read_json(bo.host) != host:
        with atomic_output(bo.host, "w") as f:
            json.dump(host, f, sort_keys=True)
    bo.tools = tool_hashes(bo)
    ind = os.path.join(bo.work, "in")
    shutil.rmtree(ind, ignore_errors=True)
    bjobs = []
    for j in jobs:
        c = dict(j, code=os.path.join(ind, j["key"] + ".code"))
        if tuning:
            c["tune_variant"] = tuning
        if "c1" in j:
            c["c1"] = os.path.join(ind, j["key"] + ".c1")
        bjobs.append(c)
    stamp = os.path.join(bo.work, "tools.json")
    before = read_json(stamp)
    known_uams(bo.tools, before)
    bfails = load_fails(bo)
    gd = os.path.join(bo.work, "glsl")
    new, bfails, journal, resumed = translation_plan(
        bo, bjobs, before if isinstance(before, dict) else {}, bfails, redo)
    # Identical second-version GLSL is discarded after the comparison.
    # Its binding metadata is enough to skip it outside a translator change.
    if journal is None and not tuning:
        outputs = set(os.listdir(gd))
        new = [j for j in new if j["key"] in redo or j["key"] + ".json" not in outputs]
    print("o2n_shbuild: %s%d to translate%s" %
          (bo.label, len(new), " (%d done before a stop)" % resumed if resumed else ""), flush=True)
    translate(bo, new, bfails, journal)
    finish_translation(bo)

    def same(k):  # a GLSL equal to the first version's is not kept
        return read_glsl(bo, k) == read_glsl(opts, k)

    # Look up source fingerprints once in the coordinator, then compare the
    # bytes only when the fingerprints match.
    outputs = scan_metadata(gd, ".glsl.gz")
    candidates = [j for j in bjobs if j["key"] not in bfails and
                  j["key"] + ".glsl.gz" in outputs]
    sources = source_manifest(opts)
    first_outputs = scan_metadata(os.path.join(opts.work, "glsl"), ".glsl.gz")
    checks = [j["key"] for j in candidates if j["key"] not in fails and
              bo.sources.info(bo, j["key"], outputs) == sources.info(opts, j["key"], first_outputs)]
    with cf.ThreadPoolExecutor(opts.j) as ex:
        equal = {k for k, match in zip(checks, ex.map(same, checks)) if match}
    # Tuning keeps identical sources so hot-list changes can compare
    # them again without respawning translation or reusing stale metrics.
    for k in (() if tuning else equal):
        bo.sources.forget(k)
        for p in (glsl_gz(bo, k), os.path.join(bo.work, "dksh", k + ".dksh"),
                  os.path.join(bo.work, "comp", k + ".json")):
            with contextlib.suppress(OSError):
                os.unlink(p)
    sources.save()
    remaining = set(os.listdir(gd)) if equal else outputs
    todo = [j for j in candidates if j["key"] not in equal and j["key"] + ".glsl.gz" in remaining]
    bcomp = {}
    compile_all(bo, bcomp, todo)
    if tuning:
        for job in todo:
            key = job["key"]
            if bcomp[key][0] or bcomp[key][3]:
                continue
            with contextlib.suppress(OSError, ValueError, struct.error):
                scores[key][tuning] = dksh_metrics(os.path.join(bo.work, "dksh", key + ".dksh"))
        for key in equal:
            scores[key][tuning] = scores[key]["baseline"]
        return bo.auto_wins

    pick_dir = os.path.join(bo.work, "pick")
    shutil.rmtree(pick_dir, ignore_errors=True)
    os.makedirs(pick_dir)
    picked = {}
    for j in todo:
        k = j["key"]
        if bcomp[k][0] != 0 or (bcomp[k][3] and k not in fails and comp.get(k, (1,))[0] == 0):
            continue  # failed, or built only without 'precise' where the first version did not need that
        bd = os.path.join(bo.work, "dksh", k + ".dksh")
        ad = os.path.join(opts.work, "dksh", k + ".dksh")
        if k in previous:
            ad = os.path.join(opts.work, "b", "pick", k + ".dksh")
        if k in fails or comp.get(k, (1,))[0] != 0 or not nonempty(ad):
            if cbuf:
                continue
            why = "only this version builds"
        else:
            try:
                ca, cb = dksh_cost(ad), dksh_cost(bd)
            except (OSError, struct.error):
                continue
            if cb >= ca:
                continue
            why = ("less local memory" if cb[0] < ca[0] else "more warps" if cb[1] < ca[1]
                   else "fewer instructions")
        try:
            os.link(bd, os.path.join(pick_dir, k + ".dksh"))
        except OSError:
            shutil.copyfile(bd, os.path.join(pick_dir, k + ".dksh"))
        picked[k] = why
        select_auto_win(opts, k, bo.auto_wins.get(k))
        if why == "only this version builds":
            fails.pop(k, None)
            comp[k] = bcomp[k]
    if not cbuf:
        opts.second_stats = (len(todo), len(bjobs))
    for sub in ("in", "tmp"):
        with contextlib.suppress(OSError):
            os.rmdir(os.path.join(bo.work, sub))
    return picked


def norm(msg):
    msg = re.sub(r"0x[0-9a-fA-F]+|\b[0-9a-f]{16}\b|\b\d+\b", "N", msg)
    return re.sub(r"'[^']*'", "'X'", msg)[:160]


def main():
    opts = Opts(sys.argv[1:])
    with BuildPool(opts.j) as opts.pool:
        return build(opts)


def build(opts):
    for sub in ("glsl", "dksh", "comp"):
        os.makedirs(os.path.join(opts.work, sub), exist_ok=True)
    rows = load_extract(opts.extract)
    keys, unknown = wanted(opts, rows)
    if unknown:
        print("o2n_shbuild: %d listed key(s) are not in the extraction (first: %s)" % (
            len(unknown), unknown[0]), flush=True)
    opts.rows = rows
    if opts.host_answers:
        print("o2n_shbuild: host answers for the translator: %s" % ", ".join(
            "%s %s" % (k, json.dumps(v)) for k, v in sorted(opts.host_answers.items())),
            flush=True)
    opts.image_lines, img_new = known_images(opts, rows)
    if opts.image_lines:
        print("o2n_shbuild: %d image format line(s) known for this extraction (%d new; "
              "%s)" % (len(opts.image_lines), img_new,
                       os.path.join(opts.extract, "shader-images.txt")), flush=True)
    opts.vs_masks = linked_outputs(opts, rows) if opts.prune_varyings else {}
    opts.gs_masks, nprog = gs_programs(opts, rows)
    if nprog is None:
        print("o2n_shbuild: no usable programs.tsv in the extraction: "
              "pass-through geometry shaders copy all 32 attributes",
              flush=True)
    elif opts.gs_masks:
        print("o2n_shbuild: %d pass-through geometry shader(s) forward what %d program(s) of "
              "programs.tsv pass on" % (len(opts.gs_masks), nprog), flush=True)
    opts.tess_hulls = tess_programs(opts, rows)
    opts.trim, whole = trim_reads(opts, rows, keys)
    if opts.trim:
        print("o2n_shbuild: %d vertex shader(s) build without the outputs their programs do "
              "not read (shader_trim)" % len(opts.trim), flush=True)
    for k, why in sorted(whole.items()):
        print("o2n_shbuild: shader_trim = %s left out: %s" % (k, why), flush=True)
    n = len(opts.fixed.keys() & set(keys))
    if n:
        print("o2n_shbuild: %d shader(s) build with constant words written in (shader_fixed)" % n,
              flush=True)
    jobs = make_jobs(opts, rows, keys)
    # Inputs are written per batch; ones left by a stopped run go.
    shutil.rmtree(os.path.join(opts.work, "in"), ignore_errors=True)
    opts.tools = tool_hashes(opts)
    stamp = os.path.join(opts.work, "tools.json")
    before = read_json(stamp)
    if not isinstance(before, dict):  # none, or one that cannot be read: built again
        before = {}
    known_uams(opts.tools, before)
    fails = load_fails(opts)
    gd = os.path.join(opts.work, "glsl")
    new, fails, journal, resumed = translation_plan(opts, jobs, before, fails)
    if resumed:
        print("o2n_shbuild: going on with the translation a stopped build began (%d shaders "
              "done)" % resumed, flush=True)
    elif journal and before:
        print("o2n_shbuild: the translator changed since this work dir was built: every "
              "shader is translated again (one whose GLSL stays the same is not compiled "
              "for that)", flush=True)
    if before and before.get("uam") != opts.tools["uam"]:
        ch = UamChanges(opts.uam, opts.tools["uam_id"], known=opts.tools["uam_ids"])
        if ch.steps(ch.id_of(before.get("uam"), before.get("uam_id"))) is None:
            print("o2n_shbuild: uam changed since this work dir was built, and "
                  "tools/shaders/uam/changes.json does not cover the change: what that uam "
                  "compiled is compiled again", flush=True)
        else:
            print("o2n_shbuild: uam changed since this work dir was built: a source is "
                  "compiled again where its changes reach it (tools/shaders/uam/changes.json)",
                  flush=True)
    print("o2n_shbuild: %d shaders, %d to translate" % (len(jobs), len(new)), flush=True)
    translate(opts, new, fails, journal)
    # Recheck the alternate variant for all outputs of a translator change,
    # including checkpoints made before this invocation.
    redo = {j["key"] for j in (jobs if journal else new)}
    finish_translation(opts)
    pack_all_glsl(opts, [j["key"] for j in jobs])  # plain GLSL of older runs
    stale = stage_stale(opts, [j for j in jobs if j["key"] not in fails])
    if stale:
        print("o2n_shbuild: %d geometry or domain shader(s) translated again with their new "
              "fields" % len(stale), flush=True)
        translate(opts, stale, fails)
        redo.update(j["key"] for j in stale)
    again, img_notes = image_formats(opts, jobs)
    if again:
        print("o2n_shbuild: %d shader(s) translated again with their bound image formats" %
              len(again), flush=True)
        translate(opts, again, fails)
        redo.update(j["key"] for j in again)
        save_jobs(opts, jobs)
    clamped = layer_clamps(opts, jobs)
    if clamped:
        print("o2n_shbuild: %d shader(s) translated again clamping the layer of a pitch-linear "
              "texture" % len(clamped), flush=True)
        translate(opts, clamped, fails)
        redo.update(j["key"] for j in clamped)
        save_jobs(opts, jobs)
    prepare_swaps(opts, gd, jobs)
    opts.roles = position_roles(opts, rows, [j["key"] for j in jobs if j["key"] not in fails])
    comp = {}
    retried = compile_all(opts, comp, [j for j in jobs if j["key"] not in fails],
                          resume_retry=lambda cached: txq_retry(opts, jobs, cached, fails))
    retried.update(txq_retry(opts, jobs, comp, fails))
    retried.update(sbuf_retry(opts, jobs, comp, fails))
    tuned = tune_shaders(opts, jobs, comp, fails, redo | retried) if opts.tune else {}
    picked = second_version(opts, jobs, comp, fails, redo | retried) if opts.second else {}
    cbuf_picked = {}
    if opts.compute_cbuf_opt:
        candidates = list(compute_candidates(opts, jobs, comp, fails))
        cbuf_picked = second_version(opts, candidates, comp, fails, redo | retried,
                                     cbuf=True, previous=picked)
    stock = compile_stock_overrides(opts, jobs, comp, fails)
    jobs = jobs + build_swaps(opts, jobs, comp, fails)
    if getattr(opts, "auto_maxregs_out", None):
        write_auto_maxregs(opts.auto_maxregs_out, opts.auto_wins)

    stat = collections.defaultdict(collections.Counter)
    xclass, cclass = collections.Counter(), collections.Counter()
    no_precise = []
    with open(os.path.join(opts.work, "results.tsv"), "w") as f, \
            open(os.path.join(opts.work, "failed.txt"), "w") as bad:
        f.write("key\tstage\tresult\tdetail\n")
        for j in jobs:
            k, st = j["key"], j["stage"]
            if k in fails:
                res, det = "translate_failed", "%s @ %s" % fails[k]
                xclass[(st, norm(fails[k][0]))] += 1
            else:
                rc, err, secs, note = comp[k]
                if rc == 0:
                    extra = [note] if note else []
                    if j.get("swap_of"):
                        extra.append("replaces %s (shader_swap)" % j["swap_of"])
                    if k in retried:
                        extra.append("textureSize types %s" % json.dumps(j.get("sampler_types")))
                    if j.get("image_formats"):
                        extra.append("image formats %s" % json.dumps(j["image_formats"]))
                    if j.get("layer_clamp"):
                        extra.append("layer clamp %s" % json.dumps(j["layer_clamp"]))
                    if k in opts.trim:
                        extra.append("%d output(s) nothing reads left out" %
                                     trim_outputs(read_glsl(opts, k), opts.trim[k])[1])
                    if k in opts.fewer_done:
                        extra.append("positions from the pixel's place")
                    if k in opts.lighter_done:
                        extra.append("%(reads)d read(s) by weight, %(twice)d double one(s)" %
                                     opts.lighter_done[k])
                    if k in opts.fixed:
                        extra.append("%d constant word(s) written in" %
                                     fix_words(read_glsl(opts, k), opts.fixed[k])[1])
                    if k in getattr(opts, "auto_wins", ()):
                        extra.append("auto maxregs %d" % opts.auto_wins[k]["cap"])
                    if k in tuned:
                        extra.append("tuned: " + tuned[k])
                    if k in cbuf_picked:
                        extra.append("compute cbuf: %s" % cbuf_picked[k])
                    elif k in picked:
                        extra.append("second version: %s" % picked[k])
                    res, det = "ok", "; ".join(["uam %.1f s" % secs] + extra)
                    if note:
                        no_precise.append(k)
                else:
                    first = next((ln for ln in err.splitlines() if "rror" in ln), err[:200])
                    res, det = "uam_failed", first
                    cclass[(st, norm(first))] += 1
            stat[st][res] += 1
            det = det.replace("\t", " ").replace("\n", " ")
            f.write("%s\t%s\t%s\t%s\n" % (k, st, res, det))
            if res != "ok":
                bad.write("%s\t%s\t%s\t%s\n" % (k, st, res, det))
                with contextlib.suppress(FileNotFoundError):
                    os.unlink(os.path.join(opts.work, "dksh", k + ".dksh"))
    lines = []
    if unknown:
        lines.append("listed keys not in the extraction: %d" % len(unknown))
    tot = collections.Counter()
    for st in sorted(stat):
        c = stat[st]
        n = sum(c.values())
        tot.update(c)
        lines.append("%s: %d, ok %d, translation failed %d, uam failed %d" % (
            st, n, c["ok"], c["translate_failed"], c["uam_failed"]))
    lines.append("all: %d, ok %d, failed %d (failed.txt)" % (
        sum(tot.values()), tot["ok"], sum(tot.values()) - tot["ok"]))
    if opts.tune:
        lines.append("tuning: selected %d alternatives (tuned/metrics.tsv)" % len(tuned))
    if opts.compute_cbuf_opt:
        lines.append("compute cbuf: selected %d of %d eligible shaders" % (len(cbuf_picked), len(candidates)))
    if opts.second:
        why = collections.Counter(picked.values())
        lines.append("second version (without the predicated block step): %d of %d shaders "
                     "differ; taken for %d (%s)" % (
                         opts.second_stats[0], opts.second_stats[1], len(picked),
                         ", ".join("%s %d" % (w, why[w]) for w in (
                             "less local memory", "more warps", "fewer instructions",
                             "only this version builds")) or "none"))
    if opts.fewer_done:
        lines.append("positions worked out from the pixel's place (shader_camera): %d pixel shaders" %
                     len(opts.fewer_done))
    if opts.lighter_done:
        lines.append("texture sides skipped where they weigh nothing (shader_skip_weight): %d "
                     "pixel shaders" % len(opts.lighter_done))
    if no_precise:
        lines.append("compiled without 'precise' after a uam crash or timeout: %d (%s)" % (
            len(no_precise), " ".join(no_precise[:20])))
    if img_notes:
        lines.append("image formats:")
        lines += ["  " + n for n in img_notes]
    if xclass:
        lines.append("translation failures:")
        lines += ["  %5d %s %s" % (c, st, m) for (st, m), c in xclass.most_common(40)]
    if cclass:
        lines.append("uam failures:")
        lines += ["  %5d %s %s" % (c, st, m) for (st, m), c in cclass.most_common(40)]
    with open(os.path.join(opts.work, "summary.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines), flush=True)

    for sub in ("in", "tmp"):
        with contextlib.suppress(OSError):
            os.rmdir(os.path.join(opts.work, sub))

    if opts.pack:
        os.makedirs(os.path.dirname(os.path.abspath(opts.pack)), exist_ok=True)
        cmd = [sys.executable, "-I", "-X", "utf8", SHPACK]
        if opts.profile:
            for folder in reversed(swap_dirs(opts.profile)):
                layout = os.path.join(folder, "push-buffers.json")
                if os.path.isfile(layout):
                    cmd += ["--push-buffers", layout]
                uploads = os.path.join(folder, "tiled-uploads.txt")
                if os.path.isfile(uploads):
                    cmd += ["--tiled-uploads", uploads]
        if opts.part_mib:
            cmd += ["--part-mib", opts.part_mib]
        if opts.fix_pack:
            cmd.append("--fix-pack")
        if opts.from_fix_pack:
            cmd += ["--swap-pack", opts.swap_pack, ",".join(opts.from_fix_pack)]
        cmd.append(opts.pack)
        if stock:
            cmd.append("%s:%s" % (stock.name, gd))
        if tuned:
            directory = os.path.join(opts.work, "tuned")
            cmd.append("%s:%s" % (directory, directory))
        if cbuf_picked:
            cmd.append("%s:%s" % (os.path.join(opts.work, "cbuf", "pick"),
                                  os.path.join(opts.work, "cbuf", "glsl")))
        if picked:  # the second version's modules taken, ahead of the first version's
            cmd.append("%s:%s" % (os.path.join(opts.work, "b", "pick"),
                                  os.path.join(opts.work, "b", "glsl")))
        cmd.append("%s:%s" % (os.path.join(opts.work, "dksh"), gd))
        r = subprocess.run(cmd, encoding="utf-8", errors="replace",
                           creationflags=CREATE_NO_WINDOW)
        if r.returncode:
            die("o2n_shpack.py failed (%d)" % r.returncode)
        if not few_beside_pack(opts):
            write_uam_record(opts.pack, opts.tools, opts.recipe,
                             pack_calls(opts, [j["key"] for j in jobs]))
        # The pass-through geometry shaders the replay can fold into plain
        # draws, beside the pack (entries for shaders not in this work dir
        # stay).
        r = subprocess.call([sys.executable, "-I", GSFOLD, "--update",
                             os.path.join(os.path.dirname(os.path.abspath(opts.pack)), "shaders.gsfold"),
                             gd])
        if r:
            die("o2n_gsfold.py failed (%d)" % r)
    # Everything written to the disk now: a machine that stops soon after
    # (WSL shutting down when its last program ends) would otherwise lose
    # the newest files and leave them empty.
    if hasattr(os, "sync"):
        os.sync()
    if opts.allow_partial and opts.pack and tot["ok"]:
        return 0
    return 0 if tot["ok"] == sum(tot.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
