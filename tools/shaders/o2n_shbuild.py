"""Translates a game's shaders for the Switch 1 GPU and builds the shader pack.

usage: o2n_shbuild.py --profile <profile> [options] <extract dir> <work dir>

  Exit status: 0, or 3 when some shaders did not build (failed.txt): the
  pack holds the others, or with --whole there is none. Anything else is an
  error.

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
                  whenever the replaced shader is part of the build. A missing
                  source stops the build before it starts. Its shader_host
                  lines are host answers for the translator, as --host gives
                  them (a --host file's answer wins), its shader_image
                  lines are read as lines of --images files are, each time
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
  --no-profile    build without a profile (a test build): no replacements,
                  no host answers, image lines or trimmed shaders of a
                  profile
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
  --whole         with --pack: no pack when a shader did not build; one that
                  is there stays as it is
  --part-mib N    pack part size (o2n_shpack.py's default otherwise)
  --fix-pack      with --pack naming a pack that is there already, write
                  only the shaders that differ from it, to shaders.fix.pack
                  beside it, and leave its parts as they are (o2n_shpack.py
                  --fix-pack says when the parts are written whole instead).
                  Without it the parts are written and that fix pack removed
  -j N            translator and uam processes at once (default: every CPU
                  thread but two, at least one)
  --timeout S     seconds per uam compile (default 3600)
  --mem-gib N     memory the uam compiles may use at once (default: the
                  memory free when the build starts, less 2 GiB, and at
                  least half of it). Each
                  compile counts 64 MiB plus 500 MiB per MiB of GLSL (the
                  largest shaders of three games peak at 0.1 to 0.9 GB), a
                  compute shader up to 1.1 GiB more, and
                  waits while the sum would pass it (small ones run ahead of
                  it meanwhile); one larger than all of
                  it runs alone. Two builds at once each count only their
                  own compiles: give each a share
  --uam PATH      default external/bin/o2n-uam (o2n-uam.exe on Windows;
                  scripts/build-shader-tools.sh)
  --xlate PATH    default external/xlate/o2n_xlate.dll
  --maxregs FILE  lines '<key> <n>': uam allocates at most n registers for
                  that shader (O2N_UAM_MAXREG; what does not fit is spilled
                  to local memory, weighted to stay out of loops), so more
                  warps of it fit on an SM. Part of each result's memo, so a
                  changed cap compiles again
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
so a build stopped during it goes on where it was. Each compile's record (comp/<key>.json) names the uam that
made it, by its binary's hash and its source id (o2n-uam --o2n-id). A newer
uam compiles again only the sources its changes reach (UamChanges,
tools/shaders/uam/changes.json), and every failed one or one built without
'precise'; after a change without a rule it compiles everything again, and
always what a uam of no listed version made (docs/usage.md, "Shader pack").

Steps, in batches: the code and constant segment of each shader go to in/;
the translator (tools/shaders/xlate) writes glsl/<key>.glsl and
glsl/<key>.json; the GLSL is then kept gzip-compressed (glsl/<key>.glsl.gz,
about a seventh of the size; read it with zcat) and the batch's in/ files
are deleted. Shaders with the same code, constants and options (a quarter of
a game's, at most so far) are translated once. uam compiles each distinct GLSL source, unpacked to tmp/ for the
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
Every shader that still has no module is in failed.txt with its error, and
the next build tries it again.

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
import gzip
import hashlib
import json
import os
import queue
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))
import o2n_inputs as fewer  # noqa: E402
import o2n_weights as weights  # noqa: E402

SHPACK = os.path.join(ROOT, "tools", "host", "o2n_shpack.py")
SOME_FAILED = 3  # the exit status when some shaders did not build
EXE = ".exe" if os.name == "nt" else ""
GSFOLD = os.path.join(ROOT, "tools", "shaders", "o2n_gsfold.py")
UAM_CHANGES = os.path.join(ROOT, "tools", "shaders", "uam", "changes.json")
UAM_STAGE = {"vs": "vert", "ps": "frag", "cs": "comp", "gs": "geom", "hs": "tess_ctrl",
             "ds": "tess_eval"}
NVN2_STAGE_INDEX = {"vs": 0, "hs": 1, "ds": 2, "gs": 3, "ps": 4}
NVN2_STAGE_BANK = 25
PRECISE = re.compile(r"\bprecise\s+")
HOIST_OFF = "QueryHostConditionalHoist"  # the step the second version is built without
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


def file_hash(paths, then=()):
    """The files of paths in path order, then those of then in their order."""
    h = hashlib.sha256()
    for p in sorted(paths) + list(then):
        h.update(os.path.basename(p).encode() + b"\0")
        with open(p, "rb") as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                h.update(block)
    return h.hexdigest()[:16]


def uam_source_id(uam):
    """The source id the uam binary prints (o2n-uam --o2n-id, the stamp
    scripts/build-shader-tools.sh built it from); "" for a uam built before
    it printed one."""
    try:
        r = subprocess.run([uam, "--o2n-id"], capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        return ""
    v = r.stdout.strip()
    return v if r.returncode == 0 and re.fullmatch(r"[0-9a-f]{16}", v) else ""


def tool_hashes(opts):
    """The uam binary and the source it was built from, and every assembly
    next to the translator's."""
    xd = os.path.dirname(os.path.abspath(opts.xlate))
    dlls = [os.path.join(xd, f) for f in os.listdir(xd) if f.endswith(".dll")]
    # The host answers' file last: in path order its place among the
    # assemblies, and so the stamp, would follow the work dir's place.
    return {"uam": file_hash([opts.uam]), "uam_id": uam_source_id(opts.uam),
            "xlate": file_hash(dlls, [opts.host] if opts.host else [])}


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


def write_tools(work, tools):
    path = os.path.join(work, "tools.json")
    with open(path + ".tmp", "w") as f:
        json.dump(tools, f)
    os.replace(path + ".tmp", path)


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


def shader_recipe(profile):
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
    own = sorted(short(to.encode(), b" ".join(COMMENT.sub(b" ", custom_source(src)).split()))
                 for to, (_frms, src) in profile_swaps(profile).items())
    return " ".join([short(b"%d" % SHADERS_MADE, lines.encode())] + own)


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
CALL = re.compile(rb"\w+\((?:\w+\()*")
PRAGMA = re.compile(rb"#pragma \w+")


def glsl_calls(data):
    out = set(PRAGMA.findall(data))
    for chain in set(CALL.findall(data.replace(b" (", b"(").replace(b"( ", b"("))):
        names = [n + b"(" for n in chain.split(b"(")]
        out.update(a + b for a, b in zip(names, names[1:-1] + [b""]) if not a[:1].isdigit())
    return sorted(c.decode() for c in out)


def pack_calls(opts, keys):
    """glsl_calls of all these shaders. Each one's are kept with its result
    (Compiler), so that only the new ones are read."""
    out = set()
    for key in keys:
        memo = os.path.join(opts.work, "comp", key + ".json")
        m = read_json(memo)
        if not isinstance(m, dict):
            continue
        if "calls" not in m:
            m["calls"] = glsl_calls(source(opts, key))
            with open(memo + ".tmp", "w") as f:
                json.dump(m, f)
            os.replace(memo + ".tmp", memo)
        out.update(m["calls"])
    return sorted(out)


def write_uam_record(pack, tools, recipe="", calls=()):
    """Names the uam that built the pack at `pack` in shaders.uam.json beside
    it, so a front end can tell a pack to build again wherever it was built,
    and what else it was made of, for the title that takes it
    (scripts/o2n_parts.py). Kept modules and a fix pack's main pack are what
    this uam makes too."""
    path = os.path.join(os.path.dirname(os.path.abspath(pack)), UAM_RECORD)
    with open(path + ".tmp", "w") as f:
        json.dump({"uam": tools["uam"], "uam_id": tools.get("uam_id") or "",
                   "shaders": recipe, "calls": list(calls)}, f)
        f.write("\n")
    os.replace(path + ".tmp", path)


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
        self.also = {}  # a version beside the list: (the one it counts as, its own rule)
        # Binaries without a source id in their results that this build
        # named (id_of found them): they go into tools.json's uam_ids, so
        # the work dir names them wherever it is built next.
        self.learned = {}
        try:
            with open(path or UAM_CHANGES) as f:
                doc = json.load(f)
            for n, c in enumerate(doc["changes"]):
                self.order[c["id"]] = n
                self.rules.append(self.rule(c.get("rule")))
            self.binaries = {str(k): str(v) for k, v in doc.get("binaries", {}).items()}
            self.also = {c["id"]: (c["as"], self.rule(c.get("rule")))
                         for c in doc.get("also", [])}
        except (OSError, ValueError, KeyError, TypeError, AttributeError, re.error):
            self.order, self.rules, self.also = {}, [], {}  # nothing is kept
        # The binaries this computer built (scripts/build-shader-tools.sh).
        try:
            with open(uam + ".history") as f:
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
        what the new uam would make too. A failure and a module built without
        'precise' are compiled again: the new uam may do better."""
        if memo.get("rc") != 0 or memo.get("note"):
            return False
        old_id = self.id_of(memo.get("uam"), memo.get("uam_id"))
        if old_id and not memo.get("uam_id") and memo.get("uam"):
            self.learned[str(memo["uam"])] = old_id
        steps = self.steps(old_id)
        if steps is None:
            return False
        text = None
        for rule in steps:
            for kind, rx in rule:
                if kind == "glsl":
                    if text is None:
                        text = glsl.decode(errors="replace")
                    if rx.search(text):
                        return False
                elif kind == "constant_data":
                    if constant_data(dksh):
                        return False
                elif rx(dksh):
                    return False
        return True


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


def default_jobs():
    """Every CPU thread but two (for the rest of the machine), at least one."""
    return max(1, (os.cpu_count() or 1) - 2)


class Opts:
    def __init__(self, argv):
        self.keys, self.images = [], []
        self.pack = self.part_mib = self.host = self.profile = None
        self.fix_pack = False
        self.whole = False
        self.no_profile = False
        self.second = False
        self.label = ""  # in the progress lines: "second version: " for that build
        self.maxregs = {}
        self.j = default_jobs()
        self.timeout, self.mem = 3600, None
        self.uam = os.path.join(ROOT, "external", "bin", "o2n-uam" + EXE)
        self.xlate = os.path.join(ROOT, "external", "xlate", "o2n_xlate.dll")
        pos = []
        it = iter(argv)
        for a in it:
            if a == "--no-profile":
                self.no_profile = True
            elif a == "--best-of-two":
                self.second = True
            elif a == "--one-version":
                self.second = False
            elif a == "--fix-pack":
                self.fix_pack = True
            elif a == "--whole":
                self.whole = True
            elif a in ("--keys", "--images", "--pack", "--part-mib", "-j", "--timeout",
                       "--mem-gib", "--uam", "--xlate", "--host", "--maxregs", "--profile"):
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
                elif a == "-j":
                    self.j = int(v)
                elif a == "--timeout":
                    self.timeout = int(v)
                elif a == "--mem-gib":
                    self.mem = int(float(v) * (1 << 30))
                elif a == "--uam":
                    self.uam = v
                elif a == "--host":
                    self.host = os.path.abspath(v)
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
        self.extract, self.work = pos
        if not self.profile and not self.no_profile:
            die("pass --profile games/<folder>: the game's shader_swap replacements are part "
                "of its pack (or --no-profile for a test build without them)")
        if self.profile and self.no_profile:
            die("--profile and --no-profile do not go together")
        self.swaps = profile_swaps(self.profile) if self.profile else {}
        self.recipe = shader_recipe(self.profile) if self.profile else ""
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
            if not os.path.exists(path):
                die("%s not found at %s (scripts/build-shader-tools.sh builds it)" % (what, path))


SWAP = re.compile(r"(?:@(\S+) )?([0-9a-fA-F]{16}) ([0-9a-fA-F]{16})(?: .*)?")


def profile_swaps(path):
    """{replacement key: ([replaced keys], source)} from the profile's
    shader_swap lines; each replacement's source is <profile
    folder>/custom_shaders/<replacement key>.glsl. Stops when one is missing."""
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import o2n_profile
    try:
        lines = o2n_profile.lines(path)
    except o2n_profile.ProfileError as e:
        die(str(e))
    folder = path if os.path.isdir(path) else os.path.dirname(path)
    # A profile of several versions: the version's own sources first.
    vdir = o2n_profile.version_dir(path) if o2n_profile.versions(path) else None
    out, missing = {}, []
    for at, line in lines:
        k, v = line.split("=", 1)
        if k.strip() != "shader_swap":
            continue
        m = SWAP.fullmatch(" ".join(v.split(" #", 1)[0].split()))
        if not m:
            die("%s: shader_swap must be '[@<option>] <key> <key> [note]'" % at)
        frm, to = m.group(2).lower(), m.group(3).lower()
        if to in out:
            if frm not in out[to][0]:
                out[to][0].append(frm)
            continue
        src = os.path.join(folder, "custom_shaders", to + ".glsl")
        if vdir and os.path.isfile(os.path.join(vdir, "custom_shaders", to + ".glsl")):
            src = os.path.join(vdir, "custom_shaders", to + ".glsl")
        if not os.path.isfile(src):
            missing.append(src)
        out[to] = ([frm], src)
    if missing:
        die("the profile's shader_swap replacement source(s) %s are missing" %
            ", ".join(sorted(set(missing))))
    for _frms, src in out.values():
        custom_source(src)  # an #include that is missing stops here too
    return out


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
        out.append(job)
        bad = [f for f in here if f in fails or comp.get(f, (1,))[0] != 0]
        if bad:
            fails[to] = ("the shader it replaces did not build", bad[0])
            continue
        res = swap_bindings(gd, to, here)
        res["key"] = to
        with open(os.path.join(gd, to + ".json.tmp"), "w") as f:
            json.dump(res, f, indent=2)
        os.replace(os.path.join(gd, to + ".json.tmp"), os.path.join(gd, to + ".json"))
        data = custom_source(src)
        with open(glsl_gz(opts, to) + ".tmp", "wb") as f:
            f.write(gzip.compress(data, 6, mtime=0))
        os.replace(glsl_gz(opts, to) + ".tmp", glsl_gz(opts, to))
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
            job["tess"] = tess_mode(ctl, [control(h) for h in opts.tess_hulls.get(job["key"], ())])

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
    save_jobs(opts, jobs, old)
    return jobs


def inputs(opts, jobs):
    """(job, instructions, constants or None) of each job, from the
    extraction: what the translator reads."""
    # In the parts' order: one of them open at a time.
    files = PartFiles(opts.extract, keep=1)
    try:
        for j in sorted(jobs, key=lambda j: opts.rows[j["key"]][1:3]):
            _st, part, off, nctl, ncode = opts.rows[j["key"]]
            ctl = files.read(part, off, nctl)
            code = files.read(part, off + nctl, ncode)
            ilen = struct.unpack_from("<I", ctl, 0x38)[0]
            a, e = struct.unpack_from("<II", ctl, 0x40)
            yield j, code[:ilen], code[a:e] if "c1" in j else None
    finally:
        files.close()


def write_inputs(opts, jobs):
    """in/<key>.code and in/<key>.c1 of each job."""
    os.makedirs(os.path.join(opts.work, "in"), exist_ok=True)
    for j, code, c1 in inputs(opts, jobs):
        with open(j["code"], "wb") as g:
            g.write(code)
        if c1 is not None:
            with open(j["c1"], "wb") as g:
                g.write(c1)


def same_inputs(opts, jobs):
    """The jobs in groups the translator would get the same for: equal
    instructions, constants and options. Groups and jobs keep their order."""
    ids = {}
    for j, code, c1 in inputs(opts, jobs):
        options = {k: v for k, v in j.items() if k not in ("key", "code", "c1")}
        ids[j["key"]] = (json.dumps(options, sort_keys=True), hashlib.sha1(code).digest(),
                         c1 is not None and hashlib.sha1(c1).digest())
    groups = {}
    for j in jobs:
        groups.setdefault(ids[j["key"]], []).append(j)
    return list(groups.values())


def drop_inputs(jobs):
    for j in jobs:
        for p in (j["code"], j.get("c1")):
            if p and os.path.exists(p):
                os.unlink(p)


# --- GLSL, kept compressed ------------------------------------------------------

def glsl_gz(opts, key):
    return os.path.join(opts.work, "glsl", key + ".glsl.gz")


def pack_glsl(opts, key):
    """glsl/<key>.glsl -> glsl/<key>.glsl.gz, if the plain file is there."""
    plain = os.path.join(opts.work, "glsl", key + ".glsl")
    if not os.path.exists(plain):
        return
    with open(plain, "rb") as f:
        data = f.read()
    tmp = glsl_gz(opts, key) + ".tmp"
    with open(tmp, "wb") as f:
        f.write(gzip.compress(data, 6, mtime=0))
    os.replace(tmp, glsl_gz(opts, key))
    os.unlink(plain)


def read_glsl(opts, key):
    """The GLSL of key as bytes, or None."""
    p = glsl_gz(opts, key)
    if os.path.exists(p):
        with open(p, "rb") as f:
            return gzip.decompress(f.read())
    plain = os.path.join(opts.work, "glsl", key + ".glsl")
    if os.path.exists(plain):
        with open(plain, "rb") as f:
            return f.read()
    return None


def copy_translation(opts, src, key):
    """The translation of src as key's: the same GLSL (one file of two names
    where the disk has that) and the same bindings under key's name."""
    gd = os.path.join(opts.work, "glsl")
    with open(os.path.join(gd, src + ".json"), "rb") as f:
        head, name, rest = f.read().partition(b'"key": "%s"' % src.encode())
    if not name:
        die("the translator's %s.json does not name its shader" % src)
    tmp = glsl_gz(opts, key) + ".tmp"
    with contextlib.suppress(FileNotFoundError):
        os.unlink(tmp)
    try:
        os.link(glsl_gz(opts, src), tmp)
    except OSError:
        shutil.copyfile(glsl_gz(opts, src), tmp)
    os.replace(tmp, glsl_gz(opts, key))
    with contextlib.suppress(FileNotFoundError):
        os.unlink(os.path.join(gd, key + ".glsl"))  # of an older run
    tmp = os.path.join(gd, key + ".json.tmp")
    with open(tmp, "wb") as f:
        f.write(head + b'"key": "%s"' % key.encode() + rest)
    os.replace(tmp, os.path.join(gd, key + ".json"))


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
    with cf.ThreadPoolExecutor(opts.j) as ex:
        list(ex.map(lambda k: pack_glsl(opts, k), keys))


def save_jobs(opts, jobs, old=None):
    merged = dict(old or {})
    merged.update({j["key"]: j for j in jobs})
    tmp = os.path.join(opts.work, "jobs.json.tmp")
    with open(tmp, "w") as f:
        json.dump(sorted(merged.values(), key=lambda j: j["key"]), f)
    os.replace(tmp, os.path.join(opts.work, "jobs.json"))


# --- translation ------------------------------------------------------------------

BATCH = 300  # jobs per translator process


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


def translation_plan(work, jobs, xlate, stamped, fails, todo):
    """(jobs to translate, fails, keys done before) for the translator
    xlate. stamped is the translator tools.json names (None without one);
    todo(job) says whether a job of a work dir that translator made needs
    translating. A new translator translates every job, but a pass of it
    that stopped (read_done) keeps what it finished and its failures, so a
    stopped build goes on where it was. A pass another translator left
    unfinished is translated again."""
    done_hash, done = read_done(work)
    if stamped != xlate:
        if done_hash == xlate:
            return ([j for j in jobs if j["key"] not in done],
                    {k: v for k, v in fails.items() if k in done}, len(done))
        with open(os.path.join(work, DONE_NAME), "w") as f:
            f.write(xlate + "\n")
        return list(jobs), {}, 0
    new = [j for j in jobs if todo(j)]
    if done_hash is not None and done_hash != xlate:
        new += [j for j in jobs if j["key"] in done and not todo(j)]
    return new, fails, 0


def finish_translation(work, tools):
    """Every job translated: tools.json names the tools, the unfinished
    pass is over."""
    write_tools(work, tools)
    with contextlib.suppress(OSError):
        os.unlink(os.path.join(work, DONE_NAME))


def translate(opts, jobs, fails, log=False):
    """Runs the translator on jobs, J processes at once, BATCH jobs each (or
    fewer, so that J processes have work). Jobs with the same input
    (same_inputs) are translated once.
    Each chunk is a task of its own: its inputs are written, the translator
    run, its GLSL compressed and its inputs deleted, so the file work of one
    chunk runs while the translators of the others do (no step waits for the
    slowest translator of a batch, and the inputs are not written by one
    thread while every translator waits). Fills fails with {key: (message,
    where)} and removes the keys it translated. With log, each finished
    chunk's keys are added to the work dir's unfinished pass
    (translation_plan)."""
    if not jobs:
        return
    gd = os.path.join(opts.work, "glsl")
    os.makedirs(gd, exist_ok=True)
    groups = same_inputs(opts, jobs)
    size = min(BATCH, -(-len(groups) // opts.j))
    chunks = [groups[i:i + size] for i in range(0, len(groups), size)]
    # Chunks take about the same time: the time left goes by the count.
    left = TimeLeft([1] * len(groups), after=0)
    show = len(jobs) > BATCH * opts.j
    done, ended, shown = 0, 0, 0.0
    if show and len(groups) < len(jobs):
        print("o2n_shbuild: %s%d shaders to translate, %d of them the same as another" % (
            getattr(opts, "label", ""), len(jobs), len(jobs) - len(groups)), flush=True)

    def run(i, chunk):
        firsts = [g[0] for g in chunk]
        write_inputs(opts, firsts)
        try:
            out = translate_chunk(opts, i, firsts)
        finally:
            drop_inputs(firsts)
        for g in chunk:
            first = g[0]["key"]
            pack_glsl(opts, first)
            for j in g[1:]:
                if first in out:
                    out[j["key"]] = out[first]
                else:
                    copy_translation(opts, first, j["key"])
        return [j for g in chunk for j in g], len(chunk), out

    ex = cf.ThreadPoolExecutor(min(opts.j, len(chunks)))
    try:
        futs = [ex.submit(run, i, c) for i, c in enumerate(chunks)]
        for fu in cf.as_completed(futs):
            chunk, n, out = fu.result()
            for j in chunk:
                fails.pop(j["key"], None)
            fails.update(out)
            write_fails(opts, fails)
            if log:
                with open(os.path.join(opts.work, DONE_NAME), "a") as f:
                    f.write("".join(j["key"] + "\n" for j in chunk))
            done += len(chunk)
            ended += n
            left.done(n)
            now = time.monotonic()
            # From one chunk of each process on: the first few alone say
            # nothing about the time left.
            if show and (done == len(jobs) or ended >= size * opts.j and now - shown >= 2):
                shown = now
                print("o2n_shbuild: %stranslated %d of %d%s" % (
                    getattr(opts, "label", ""), done, len(jobs), left.text()), flush=True)
    except BaseException:
        ex.shutdown(wait=True, cancel_futures=True)
        raise
    ex.shutdown(wait=True)


def translate_chunk(opts, i, jobs):
    """One translator process over jobs: {key: (message, where)} of those
    that failed."""
    gd = os.path.join(opts.work, "glsl")
    jp = os.path.join(opts.work, "xlate.%d.json" % i)
    with open(jp, "w") as f:
        json.dump(jobs, f)
    r = subprocess.run(xlate_argv(opts.xlate) + ["glsl", jp, gd] +
                       ([opts.host] if opts.host else []), capture_output=True, text=True,
                       encoding="utf-8", errors="replace")
    os.unlink(jp)
    out = {}
    for line in r.stderr.splitlines():
        if line.startswith("FAIL\t"):
            _f, key, _st, msg, where = (line.split("\t") + [""] * 5)[:5]
            out[key] = (msg, where)
    if r.returncode not in (0, 1) and not out:
        die("the translator failed: %s" % r.stderr.strip()[-500:])
    return out


def write_fails(opts, fails):
    with open(os.path.join(opts.work, "xlate_fails.tsv"), "w") as f:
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
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            f.write("".join(ln + "\n" for ln in sorted(have | new)))
        os.replace(tmp, path)
    prof = {ln for ln in getattr(opts, "profile_images", ()) if ln.split()[0] in rows}
    return sorted(have | new | prof), len(new)


def sph(opts, k):
    """A Switch 2 shader's program header: the first 0x50 bytes of its code
    area (not a compute shader's)."""
    _st, part, off, nctl, _ncode = opts.rows[k]
    with open(os.path.join(opts.extract, "parts", part), "rb") as f:
        f.seek(off + nctl)
        return f.read(0x50)


def sph_passthrough(h):
    """A geometry shader's header names it a pass-through one."""
    return bool(struct.unpack_from("<I", h)[0] >> 24 & 1)


def sph_masks(opts, k):
    """The generic attributes (bit = location) a Switch 2 shader's header says
    it writes (vertex, domain, geometry: output map at +0x36, 4 bits each) or
    reads (pixel: input map at +0x18, one byte each)."""
    st = opts.rows[k][0]
    h = sph(opts, k)
    if st == "ps":
        return sum(1 << i for i in range(32) if h[0x18 + i])
    return sum(1 << i for i in range(32) if (h[0x36 + i // 2] >> (i & 1) * 4) & 15)


def gs_programs(opts, rows):
    """{pass-through geometry shader key: the attributes it forwards}: over
    the programs of <extract dir>/programs.tsv it is in, what the stage
    before it (domain, else vertex) writes and the pixel shader reads. The
    hardware forwards what the program links; the translator, which sees one
    shader, copies all 32 attributes without this, which costs GPU time.
    One not in any program keeps all 32. Returns ({}, None) without
    programs.tsv (an extraction made before it was written)."""
    path = os.path.join(opts.extract, "programs.tsv")
    if not os.path.exists(path):
        return {}, None
    masks, cache = {}, {}

    def m(k):
        if k == "-" or k not in rows:
            return 0
        if k not in cache:
            cache[k] = sph_masks(opts, k)
        return cache[k]

    n = 0
    with open(path) as f:
        for line in f:
            w = line.split()
            if len(w) != 5 or w[0] == "vs" or w[3] == "-" or w[3] not in rows:
                continue
            if not sph_passthrough(sph(opts, w[3])):
                continue
            n += 1
            before = w[2] if w[2] != "-" else w[0]
            masks[w[3]] = masks.get(w[3], 0) | (m(before) & m(w[4]))
    return masks, n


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
    h = sph(opts, k)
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
            if w[3] != "-" and w[4] != "-" and sph_passthrough(sph(opts, w[3])):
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


def nonempty(path):
    try:
        return os.path.getsize(path) > 0
    except OSError:
        return False


def crashed(rc, nt=os.name == "nt"):
    """Whether uam's exit status rc is a crash or a timeout (Compiler.run's
    -1): a signal (negative) on Linux. On Windows an exception code (an
    NTSTATUS error, 0xC0000000 and up: 0xC0000005 for an access violation,
    0xC00000FD for a stack overflow) or 3, abort's exit status (a failed
    assert, an uncaught exception); uam's own errors exit with 1."""
    return rc < 0 or (nt and (rc == 3 or rc >= 0xC0000000))


def compile_memory(size, stage=""):
    """Bytes one uam compile of a GLSL source of `size` bytes is counted as:
    64 MiB plus 500 bytes per byte of source, above the peaks of the
    largest known shaders (30 MB plus 340 bytes per byte). Compute shaders
    need up to 2450 bytes per byte (0.9 GB for 370 KB): 2200 more for each
    of the first 512 KB."""
    need = (64 << 20) + size * 500
    return need + min(size, 512 << 10) * 2200 if stage == "cs" else need


def vm_stat_free(text):
    """The free, inactive, speculative and purgeable pages of macOS' vm_stat,
    in bytes; 0 when it says something else."""
    page = re.search(r"page size of (\d+) bytes", text)
    pages = re.findall(r"^Pages (?:free|inactive|speculative|purgeable):\s+(\d+)\.", text, re.M)
    return int(page.group(1)) * sum(map(int, pages)) if page else 0


def open_files_limit():
    """Every part of the extraction is open at once, one per RomFS file with
    shaders; macOS allows a program 256 files until it asks for more, and
    refuses more than its own limit where it says "unlimited"."""
    try:
        import resource
    except ImportError:
        return  # Windows
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    want = 10240 if hard == resource.RLIM_INFINITY else min(hard, 10240)
    if soft != resource.RLIM_INFINITY and soft < want:
        try:
            resource.setrlimit(resource.RLIMIT_NOFILE, (want, hard))
        except (ValueError, OSError):
            pass


def free_memory():
    """The memory available (Linux: MemAvailable, Windows: the physical
    memory available; on macOS the pages it hands out without swapping) in
    bytes, or 0 when unknown."""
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
    if os.name == "nt":
        try:
            import ctypes

            class Status(ctypes.Structure):  # MEMORYSTATUSEX
                _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong),
                            ("total_phys", ctypes.c_ulonglong), ("avail_phys", ctypes.c_ulonglong),
                            ("total_page", ctypes.c_ulonglong), ("avail_page", ctypes.c_ulonglong),
                            ("total_virtual", ctypes.c_ulonglong),
                            ("avail_virtual", ctypes.c_ulonglong),
                            ("avail_extended", ctypes.c_ulonglong)]
            s = Status()
            s.length = ctypes.sizeof(Status)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s)):
                return int(s.avail_phys)
        except (OSError, AttributeError):
            pass
        return 0
    try:
        with open("/proc/meminfo") as f:
            for line in f:
                if line.startswith("MemAvailable:"):
                    return int(line.split()[1]) * 1024
    except OSError:
        pass
    return 0


def memory_budget(free):
    """The memory for compiles where `free` bytes are available: all but 2 GiB,
    and at least half. 0 (no limit) only when it is not known."""
    return max(free - (2 << 30), free // 2)


def compile_cost(size):
    """How long uam takes for a GLSL source of `size` bytes, in relative
    units: size^1.6, plus 2 for each start of uam (it counts in builds of
    many small sources). The time left runs long at the start, while the
    largest sources compile first."""
    return 2 + (size / 1e4) ** 1.6


class TimeLeft:
    """The time left of work whose parts cost `costs` (any unit), from the
    time it took so far: shown after `after` seconds and 1% of the work."""

    def __init__(self, costs, after=60):
        self.total, self.spent, self.t0 = float(sum(costs)), 0.0, time.monotonic()
        self.after = after

    def done(self, cost):
        self.spent += cost

    def text(self, now=None):
        """", about N s left" for the progress line, or ""."""
        took = (now if now is not None else time.monotonic()) - self.t0
        if took < self.after or self.total <= 0 or self.spent < 0.01 * self.total or \
                self.spent >= self.total:
            return ""
        return ", about %d s left" % round(took * max(self.total - self.spent, 0) / self.spent)


def run_in_memory(workers, total, work, fn):
    """fn(item)'s results as they end, for work = [(bytes, item)], the most
    bytes first: `workers` at once, while their bytes fit in `total` (<= 0: no
    limit). When the next one does not fit, items from the end of the list run
    meanwhile, but only as many as leave it its room (and a worker) once those
    before it have ended. One that needs more than `total` runs alone."""
    todo = collections.deque(work)
    running = {}  # future -> (bytes, whether it runs ahead of its turn)
    used = ahead = n_ahead = 0

    def start(need, item, early):
        nonlocal used, ahead, n_ahead
        running[ex.submit(fn, item)] = need, early
        used += need
        if early:
            ahead += need
            n_ahead += 1

    ex = cf.ThreadPoolExecutor(workers)
    try:
        while todo or running:
            while todo and len(running) < workers:
                need = todo[0][0]
                if total <= 0 or not running or used + need <= total:
                    start(*todo.popleft(), False)
                    # Those that ran ahead of it are in no one's way now.
                    running.update((f, (b, False)) for f, (b, _early) in list(running.items()))
                    ahead = n_ahead = 0
                    continue
                small = todo[-1][0]
                if n_ahead + 1 >= workers or used + small > total or ahead + small > total - need:
                    break
                start(*todo.pop(), True)
            ended, _ = cf.wait(running, return_when=cf.FIRST_COMPLETED)
            for f in ended:
                need, early = running.pop(f)
                used -= need
                if early:
                    ahead -= need
                    n_ahead -= 1
                yield f.result()
    finally:
        ex.shutdown(wait=True, cancel_futures=True)


UAM_READY = b"O2N UAM BATCH 1"
UAM_RECYCLE = 250
UAM_LARGE = 256 << 10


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
                                         stderr=self.stderr, env=self.env)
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


class Compiler:
    def __init__(self, opts):
        self.opts = opts
        self.uam_hash = opts.tools["uam"]
        self.uam_id = opts.tools.get("uam_id", "")
        self.changes = UamChanges(opts.uam, self.uam_id, known=opts.tools.get("uam_ids"))
        self.kept = 0  # results of an earlier uam its changes do not reach
        self.kept_lock = threading.Lock()
        self.env = dict(os.environ)
        self.env.setdefault("UAM_RA_RETRIES", "16")
        self.prefix = ["setarch", "-R"] if shutil.which("setarch") else []
        self.batch_argv = self.prefix + [opts.uam, "--batch"]
        self.batch_supported = None
        self.workers_lock = threading.Lock()
        self.workers = {}
        self.memory = opts.mem if opts.mem else memory_budget(free_memory())

    def close(self):
        for worker in self.workers.values():
            worker.close()
        self.workers.clear()

    def run(self, st, dst, src, cap=0):
        with self.workers_lock:
            if self.batch_supported is None:
                self.batch_supported = worker_supported(self.batch_argv, UAM_READY, self.env)
            worker = None
            if self.batch_supported:
                tid = threading.get_ident()
                if tid not in self.workers:
                    self.workers[tid] = FramedWorker(self.batch_argv, UAM_READY, self.env, UAM_RECYCLE)
                worker = self.workers[tid]
        if worker is None:
            return self.single_shot(st, dst, src, cap)

        with open(src, "rb") as f:
            data = f.read()
        path = os.path.abspath(dst).encode("utf-8")
        header = "%s %d -1 -1 -1 %d %d\n" % (UAM_STAGE[st], cap or -1, len(path), len(data))
        with contextlib.suppress(FileNotFoundError):
            os.unlink(dst)
        try:
            line, diagnostics = worker.exchange((header.encode("ascii"), path, data),
                                                self.opts.timeout, last=len(data) > UAM_LARGE)
            if re.fullmatch(rb"OK [0-9]+", line) and int(line[3:]) == os.path.getsize(dst) > 0:
                return 0, diagnostics
            error = re.fullmatch(rb"ERR 1 (.*)", line)
            if error:
                return 1, diagnostics or error[1].decode("utf-8", errors="replace")
            raise WorkerError("invalid uam batch response")
        except (WorkerError, OSError) as e:
            worker.close(kill=True)
            return getattr(e, "rc", -1), "error: uam batch: %s" % e

    def single_shot(self, st, dst, src, cap):
        """(rc, text): crashed(rc) for a crash or a timeout. cap: the
        register limit (0: uam's own)."""
        env = self.env
        if cap:
            env = dict(env, O2N_UAM_MAXREG=str(cap))
        try:
            r = subprocess.run(self.prefix + [self.opts.uam, "-s", UAM_STAGE[st], "-o", dst, src],
                               capture_output=True, text=True, errors="replace",
                               timeout=self.opts.timeout, env=env)
            return r.returncode, (r.stderr + r.stdout).strip()
        except subprocess.TimeoutExpired:
            return -1, "error: uam timeout after %d s" % self.opts.timeout

    def compile(self, job):
        """(key, rc, error, seconds, note) for one job; the result is kept in
        comp/<key>.json with the GLSL's hash, and reused while that matches
        and uam is the same, or the changes of a newer uam do not reach it
        (UamChanges). uam reads the source unpacked to tmp/, deleted after."""
        return self.reused(job) or self.fresh(job)

    def reused(self, job, h=None):
        """compile()'s answer from the saved result, or None when the
        source has to be compiled. h: the GLSL's SHA-1 when the caller has
        it already (compile_all), so the source is not unpacked again; it
        is read only when a newer uam's changes have to be checked."""
        key = job["key"]
        w = self.opts.work
        m = read_json(os.path.join(w, "comp", key + ".json"))
        if not isinstance(m, dict):
            return None
        data = None
        if h is None:
            data = source(self.opts, key)
            h = hashlib.sha1(data).hexdigest()
        dst = os.path.join(w, "dksh", key + ".dksh")
        cap = self.opts.maxregs.get(key, 0)
        # A result that cannot be read, or a shader file left empty, is
        # compiled again: a machine that stopped before they reached the
        # disk (WSL shutting down) leaves such files. So is one that
        # failed: too little memory or a virus scanner may have been why.
        if m.get("glsl") == h and m.get("maxreg", 0) == cap and \
                m.get("rc") == 0 and nonempty(dst):
            same = m.get("uam") == self.uam_hash
            if not same and data is None:
                data = source(self.opts, key)
            if same or self.changes.keeps(m, data, dst):
                if not same:
                    with self.kept_lock:
                        self.kept += 1
                return key, m["rc"], m.get("err", ""), m.get("secs", 0), m.get("note", "")
        return None

    def fresh(self, job, h=None):
        """compile() running uam. h: the GLSL's SHA-1 when the caller has
        it already."""
        key, st = job["key"], job["stage"]
        w = self.opts.work
        data = source(self.opts, key)
        dst = os.path.join(w, "dksh", key + ".dksh")
        memo = os.path.join(w, "comp", key + ".json")
        if h is None:
            h = hashlib.sha1(data).hexdigest()
        cap = self.opts.maxregs.get(key, 0)
        src = os.path.join(w, "tmp", key + ".glsl")
        with open(src, "wb") as f:
            f.write(data)
        try:
            return self._compile(key, st, src, dst, memo, h, data, cap)
        finally:
            os.unlink(src)

    def _compile(self, key, st, src, dst, memo, h, data, cap):
        t0 = time.time()
        rc, err = self.run(st, dst, src, cap)
        note = ""
        if crashed(rc):
            npsrc = os.path.join(self.opts.work, "tmp", key + ".np.glsl")
            with open(npsrc, "w") as g:
                g.write(PRECISE.sub("", data.decode(errors="replace")))
            try:
                rc2, err2 = self.run(st, dst, npsrc, cap)
            finally:
                os.unlink(npsrc)
            if rc2 == 0:
                last = err.splitlines()[-1] if err.strip() else "no message"
                rc, note = 0, "compiled without 'precise' (%s)" % last[:120]
            else:
                err = err + "; without precise: " + err2[:300]
        if rc != 0 and os.path.exists(dst):
            os.unlink(dst)
        out = {"glsl": h, "uam": self.uam_hash, "rc": rc, "err": err[:2000],
               "secs": round(time.time() - t0, 2), "note": note, "calls": glsl_calls(data)}
        if self.uam_id:
            out["uam_id"] = self.uam_id
        if cap:
            out["maxreg"] = cap
        with open(memo + ".tmp", "w") as f:
            json.dump(out, f)
        os.replace(memo + ".tmp", memo)
        return key, rc, out["err"], out["secs"], note


def compile_all(opts, comp, todo):
    """Each distinct GLSL source (and register cap) once, largest first,
    copied to the keys that share it. comp: key -> (rc, err, secs, note)."""
    c = Compiler(opts)
    os.makedirs(os.path.join(opts.work, "tmp"), exist_ok=True)
    groups = collections.defaultdict(list)
    size, sha = {}, {}

    def measure(j):
        data = source(opts, j["key"])
        return len(data), hashlib.sha1(data).hexdigest()

    # Each source unpacked and hashed once, on every thread (zlib and
    # hashlib release the GIL): reused() and fresh() take the hash from here.
    with cf.ThreadPoolExecutor(opts.j) as ex:
        for j, (n, h) in zip(todo, ex.map(measure, todo)):
            size[j["key"]], sha[j["key"]] = n, h
    for j in todo:
        groups[(sha[j["key"]], opts.maxregs.get(j["key"], 0))].append(j)
    reps = sorted((g[0] for g in groups.values()), key=lambda j: -size[j["key"]])
    lab = getattr(opts, "label", "")
    print("o2n_shbuild: %s%d shaders, %d distinct GLSL sources (compiled once each; earlier "
          "results with the same source and uam are reused)" % (lab, len(todo), len(reps)),
          flush=True)
    # Progress: each source counted when it is done, at most a line every 2
    # s. The largest go first and take minutes each, so a count in the order
    # handed out would show nothing for a long time.
    done, shown = 0, time.monotonic()
    print("o2n_shbuild: %scompiled 0 of %d" % (lab, len(reps)), flush=True)
    with cf.ThreadPoolExecutor(opts.j) as ex:
        # Saved results first: they take no time, so the time left is
        # judged by the sources uam really compiles.
        todo_c = []
        for j, r in zip(reps, ex.map(lambda j: c.reused(j, sha[j["key"]]), reps)):
            if r:
                comp[r[0]] = r[1:]
                done += 1
            else:
                todo_c.append(j)
        if done:
            # The saved results counted at once: the first new source (the
            # largest) can take minutes.
            print("o2n_shbuild: %scompiled %d of %d" % (lab, done, len(reps)), flush=True)
    left = TimeLeft([compile_cost(size[j["key"]]) for j in todo_c])
    work = sorted(((compile_memory(size[j["key"]], j["stage"]), j) for j in todo_c),
                  key=lambda w: -w[0])
    try:
        for key, rc, err, secs, note in run_in_memory(opts.j, c.memory, work,
                                                      lambda j: c.fresh(j, sha[j["key"]])):
            comp[key] = (rc, err, secs, note)
            done += 1
            left.done(compile_cost(size[key]))
            now = time.monotonic()
            if done == len(reps) or now - shown >= 2:
                shown = now
                print("o2n_shbuild: %scompiled %d of %d%s" % (lab, done, len(reps), left.text()),
                      flush=True)

    finally:
        c.close()

    save_learned(opts, c.changes.learned)
    if c.kept:
        print("o2n_shbuild: %s%d of %d sources kept from an earlier uam: its changes do not "
              "reach them (tools/shaders/uam/changes.json)" % (lab, c.kept, len(reps)),
              flush=True)
    dk = os.path.join(opts.work, "dksh")
    for g in groups.values():
        rep = g[0]["key"]
        rc, err, _secs, note = comp[rep]
        for j in g[1:]:
            k = j["key"]
            if rc == 0:
                shutil.copyfile(os.path.join(dk, rep + ".dksh"), os.path.join(dk, k + ".dksh"))
            comp[k] = (rc, err, 0.0, note)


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


def second_version(opts, jobs, comp, fails, redo):
    """Translates jobs again without the predicated block step in <work>/b,
    compiles each GLSL that differs from the first version's and picks the
    better module (see "Second version" above). redo: keys the first version
    translated in this run (their second version is made again too).
    Returns {key: why} of the modules taken, linked into b/pick/; a shader
    only the second version builds moves from fails to comp."""
    bo = Opts.__new__(Opts)
    bo.__dict__.update(opts.__dict__)
    bo.work, bo.label = os.path.join(opts.work, "b"), "second version: "
    for sub in ("glsl", "dksh", "comp"):
        os.makedirs(os.path.join(bo.work, sub), exist_ok=True)
    host = dict(opts.host_answers)
    host[HOIST_OFF] = False
    bo.host = write_host(os.path.join(bo.work, HOST_NAME), host)
    bo.tools = tool_hashes(bo)
    ind = os.path.join(bo.work, "in")
    shutil.rmtree(ind, ignore_errors=True)
    bjobs = []
    for j in jobs:
        c = dict(j, code=os.path.join(ind, j["key"] + ".code"))
        if "c1" in j:
            c["c1"] = os.path.join(ind, j["key"] + ".c1")
        bjobs.append(c)
    stamp = os.path.join(bo.work, "tools.json")
    before = read_json(stamp)
    known_uams(bo.tools, before)
    bfails = load_fails(bo)
    gd = os.path.join(bo.work, "glsl")
    stamped = before.get("xlate") if isinstance(before, dict) else None
    new, bfails, resumed = translation_plan(
        bo.work, bjobs, bo.tools["xlate"], stamped, bfails,
        lambda j: j["key"] in redo or j["key"] in bfails or
        not os.path.exists(os.path.join(gd, j["key"] + ".json")))
    print("o2n_shbuild: second version (without the predicated block step): %d to translate%s" %
          (len(new), " (%d done before a stop)" % resumed if resumed else ""), flush=True)
    translate(bo, new, bfails, log=stamped != bo.tools["xlate"])
    finish_translation(bo.work, bo.tools)

    def same(j):  # a GLSL equal to the first version's is not kept
        k = j["key"]
        b = read_glsl(bo, k)
        if b is not None and k not in fails and b == read_glsl(opts, k):
            for p in (glsl_gz(bo, k), os.path.join(bo.work, "dksh", k + ".dksh"),
                      os.path.join(bo.work, "comp", k + ".json")):
                with contextlib.suppress(OSError):
                    os.unlink(p)
    with cf.ThreadPoolExecutor(opts.j) as ex:  # all of them: the first version may have changed too
        list(ex.map(same, [j for j in bjobs if j["key"] not in bfails and
                           os.path.exists(glsl_gz(bo, j["key"]))]))
    todo = [j for j in bjobs if j["key"] not in bfails and os.path.exists(glsl_gz(bo, j["key"]))]
    bcomp = {}
    compile_all(bo, bcomp, todo)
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
        if k in fails or comp.get(k, (1,))[0] != 0 or not nonempty(ad):
            why = "only this version builds"
        else:
            ca, cb = dksh_cost(ad), dksh_cost(bd)
            if cb >= ca:
                continue
            why = ("less local memory" if cb[0] < ca[0] else "more warps" if cb[1] < ca[1]
                   else "fewer instructions")
        try:
            os.link(bd, os.path.join(pick_dir, k + ".dksh"))
        except OSError:
            shutil.copyfile(bd, os.path.join(pick_dir, k + ".dksh"))
        picked[k] = why
        if why == "only this version builds":
            fails.pop(k, None)
            comp[k] = bcomp[k]
    opts.second_stats = (len(todo), len(bjobs))
    for sub in ("in", "tmp"):
        with contextlib.suppress(OSError):
            os.rmdir(os.path.join(bo.work, sub))
    return picked


def norm(msg):
    msg = re.sub(r"0x[0-9a-fA-F]+|\b[0-9a-f]{16}\b|\b\d+\b", "N", msg)
    return re.sub(r"'[^']*'", "'X'", msg)[:160]


def main():
    open_files_limit()
    opts = Opts(sys.argv[1:])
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
    opts.gs_masks, nprog = gs_programs(opts, rows)
    if nprog is None:
        print("o2n_shbuild: no programs.tsv in the extraction (made before it was written): "
              "pass-through geometry shaders copy all 32 attributes; extract again",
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
    new_xlate = before.get("xlate") != opts.tools["xlate"]
    new, fails, resumed = translation_plan(
        opts.work, jobs, opts.tools["xlate"], before.get("xlate"), fails,
        lambda j: not os.path.exists(os.path.join(gd, j["key"] + ".json")) or j["key"] in fails)
    if resumed:
        print("o2n_shbuild: going on with the translation a stopped build began (%d shaders "
              "done)" % resumed, flush=True)
    elif new_xlate and before:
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
    translate(opts, new, fails, log=new_xlate)
    redo = {j["key"] for j in new}
    finish_translation(opts.work, opts.tools)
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
    opts.roles = position_roles(opts, rows, [j["key"] for j in jobs if j["key"] not in fails])
    comp = {}
    compile_all(opts, comp, [j for j in jobs if j["key"] not in fails])
    retried = txq_retry(opts, jobs, comp, fails) | sbuf_retry(opts, jobs, comp, fails)
    picked = second_version(opts, jobs, comp, fails, redo | retried) if opts.second else {}
    jobs = jobs + build_swaps(opts, jobs, comp, fails)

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
                    if k in picked:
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

    built = tot["ok"] == sum(tot.values())
    if opts.pack and (built or not opts.whole):
        os.makedirs(os.path.dirname(os.path.abspath(opts.pack)), exist_ok=True)
        cmd = [sys.executable, "-I", "-X", "utf8", SHPACK]
        if opts.part_mib:
            cmd += ["--part-mib", opts.part_mib]
        if opts.fix_pack:
            cmd.append("--fix-pack")
        cmd.append(opts.pack)
        if picked:  # the second version's modules taken, ahead of the first version's
            cmd.append("%s:%s" % (os.path.join(opts.work, "b", "pick"),
                                  os.path.join(opts.work, "b", "glsl")))
        cmd.append("%s:%s" % (os.path.join(opts.work, "dksh"), gd))
        r = subprocess.call(cmd)
        if r:
            die("o2n_shpack.py failed (%d)" % r)
        if not few_beside_pack(opts):
            write_uam_record(opts.pack, opts.tools, opts.recipe,
                             pack_calls(opts, [j["key"] for j in jobs]))
        # The pass-through geometry shaders the replay can fold into plain
        # draws, beside the pack (entries for shaders not in this work dir
        # stay).
        listed = os.path.join(opts.work, "gs-keys.txt")
        with open(listed, "w") as f:
            f.writelines(j["key"] + "\n" for j in jobs if j["stage"] == "gs")
        r = subprocess.call([sys.executable, "-I", "-X", "utf8", GSFOLD, "--update",
                             os.path.join(os.path.dirname(os.path.abspath(opts.pack)), "shaders.gsfold"),
                             "--keys", listed, gd])
        if r:
            die("o2n_gsfold.py failed (%d)" % r)
    # Everything written to the disk now: a machine that stops soon after
    # (WSL shutting down when its last program ends) would otherwise lose
    # the newest files and leave them empty. (Windows has no os.sync, and
    # keeps them.)
    if hasattr(os, "sync"):
        os.sync()
    return 0 if built else SOME_FAILED


if __name__ == "__main__":
    sys.exit(main())
