"""Measure Maxwell register caps against single-program UAM output."""
from pathlib import Path
import re
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "host"))
import o2n_shpack  # noqa: E402


_TIERS = ((32, 64), (40, 48), (48, 40), (56, 36), (64, 32), (72, 28),
          (80, 24), (96, 20), (128, 16), (168, 12))
_PROGRAM_TYPES = {"vs": 0, "ps": 1, "cs": 5}


def maxwell_warps(gprs):
    """Register-limited resident warps per Maxwell SM."""
    for ceiling, warps in _TIERS:
        if gprs <= ceiling:
            return warps
    return 8


def candidate_caps(orig_gprs):
    """Try successively tighter tiers, starting at most at 128 registers."""
    original = maxwell_warps(orig_gprs)
    return [cap for cap, warps in reversed(_TIERS) if cap <= 128 and warps > original]


def dksh_gpr_code_scratch(dksh_bytes):
    """Return (register count, code bytes, per-warp scratch bytes) or raise ValueError."""
    if not o2n_shpack.valid_dksh(dksh_bytes):
        raise ValueError("invalid DKSH module")
    control, code, po = struct.unpack_from("<3I", dksh_bytes, 8)
    # scratch_of falls back to zero for a short program header. Require all
    # six fields to reside in the control section before trusting that zero.
    if po < 24 or po + 24 > control:
        raise ValueError("invalid DKSH program offset")
    gprs, = struct.unpack_from("<I", dksh_bytes, po + 8)
    if not 1 <= gprs <= 255:
        raise ValueError("invalid DKSH register count")
    return gprs, code, o2n_shpack.scratch_of(dksh_bytes)


def _measure(stage, module):
    metrics = dksh_gpr_code_scratch(module)
    po, = struct.unpack_from("<I", module, 16)
    if struct.unpack_from("<I", module, po)[0] != _PROGRAM_TYPES[stage]:
        raise ValueError("unexpected DKSH program type")
    return metrics


def auto_cap_shader(compile_fn, stage, orig_dksh, max_code_ratio=1.08, max_code_slack=256):
    """Return (lowest winning cap, its module, measurements) or None.

    compile_fn(cap) returns DKSH bytes or None on compiler failure. Only
    measured scratch or size regressions terminate the downward search.
    """
    if stage not in _PROGRAM_TYPES:
        return None
    try:
        gprs, code, scratch = _measure(stage, orig_dksh)
    except ValueError:
        return None
    if gprs < 64:
        return None
    scratch_limit = scratch if stage == "cs" else 0
    code_limit = int(code * max_code_ratio) + max_code_slack
    warps = maxwell_warps(gprs)
    best = None
    for cap in candidate_caps(gprs):
        module = compile_fn(cap)
        if not module:
            continue
        try:
            new_gprs, new_code, new_scratch = _measure(stage, module)
        except ValueError:
            continue
        if new_scratch > scratch_limit or new_code > code_limit:
            break
        new_warps = maxwell_warps(new_gprs)
        if new_gprs <= cap and new_warps > warps:
            stats = dict(orig_gprs=gprs, orig_warps=warps, orig_code=code, orig_scratch=scratch,
                         new_gprs=new_gprs, new_warps=new_warps, new_code=new_code,
                         new_scratch=new_scratch)
            best = cap, module, stats
    return best


def classify_glsl_family(stage, glsl_text):
    """Heuristic reporting labels only. No family is excluded from the sweep."""
    text = re.sub(r"//[^\n]*|/\*.*?\*/", " ", glsl_text, flags=re.S).lower()
    loop = re.search(r"\b(?:for|while)\s*\(", text)
    if stage == "cs":
        return "compute_loop" if loop else "other"
    if stage != "ps":
        return "other"
    if re.search(r"\b[ui]?sampler3d\b", text):
        return "translucency_3d"
    outputs = re.findall(r"\bout\s+(?:(?:highp|mediump|lowp)\s+)?[ui]?vec4\s+\w+\s*;", text)
    if len(outputs) >= 2 or re.search(r"\bgl_fragdata\s*\[\s*[1-9]", text):
        return "gbuffer_mrt"
    samples = len(re.findall(r"\b(?:texture(?!size)\w*|texelfetch\w*)\s*\(", text))
    if loop and re.search(r"\brefract\s*\(|glass|refraction", text):
        return "forward_glass_loop"
    if samples and re.search(r"subsurface|ssss|diffusionprofile", text):
        return "subsurface_ssss"
    if loop and samples and (re.search(r"raymarch|raystep|hiz|\bssr\b", text) or
                             ("break" in text and ("depth" in text or "texturelod" in text))):
        return "screenspace_raymarch"
    if loop and re.search(r"\breflect\s*\(|samplercube|reflection", text):
        return "deferred_reflect_loop"
    if samples and (loop or samples >= 2) and (re.search(r"blur|kernel|weight|gaussian", text) or
                                              ("+" in text and "-" in text)):
        return "separable_blur"
    return "other"
