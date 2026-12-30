#!/usr/bin/env python3
"""Offline library audit and spill-free register-cap experiments."""
import argparse
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / d) for d in ("scripts", "tools/host", "tools/shaders")]
import o2n_profile
import o2n_shbuild as build
import o2n_shpack as pack

STAGES = ("VS", "PS", "GS", "TCS", "TES", "CS")
UAM = {STAGES[i]: build.UAM_STAGE[k] for k, i in build.DKSH_PROGRAM_TYPE.items()}
KEY = r"[0-9a-f]{16}"


def warps(gpr):
    # Four schedulers, each with 16384 registers in 256-register warp units.
    return 4 * min(16, 64 // max(1, (gpr + 7) // 8))


def dksh(data):
    if len(data) < 24:
        raise ValueError("short DKSH")
    magic, size, ctl, code, po, count = struct.unpack_from("<6I", data)
    if (magic != pack.DKSH_MAGIC or size != 24 or count != 1 or po < size
            or po + 64 > ctl or ctl + code > len(data)):
        raise ValueError("invalid single-program DKSH")
    kind, entry, gpr, cb, length, scratch = struct.unpack_from("<6I", data, po)
    start = entry + (0 if kind == 5 else 80)
    end = cb if length else code
    if kind >= len(STAGES) or end < start + 32 or end + length > code:
        raise ValueError("invalid DKSH code range")
    shared = 0
    if kind == 5:
        shared, pos, neg = struct.unpack_from("<3I", data, po + 36)
    else:
        lo, hi = struct.unpack_from("<2I", data, ctl + entry + 4)
        pos, neg = lo & 0xffffff, hi & 0xffffff
    return dict(stage=STAGES[kind], num_gprs=gpr, warps=warps(gpr), code_size=code,
                instructions=(end - start) // 32 * 3, local_pos_mem_size=pos,
                local_neg_mem_size=neg, shared_mem_size=shared, lmem=pos + neg,
                scratch_per_warp=scratch)


def modules(args):
    original, live = {}, {}
    for path in sorted(args.pack, key=lambda p: ".fix.pack" in p.name):
        parts = pack.pack_files(path)
        if not parts:
            raise FileNotFoundError(path)
        for part in parts:
            with pack.PackFile(part) as stream:
                for key, blob in stream.entries():
                    live[key] = dksh(pack.entry_dksh(blob))
                    if ".fix.pack" not in path.name:
                        original.setdefault(key, live[key])
    if args.dksh_dir:
        for path in args.dksh_dir.rglob("*.dksh"):
            key = path.name.split(".")[0].lower()
            if key not in original:
                original[key] = dksh(path.read_bytes())
            live.setdefault(key, original[key])
    return original, live


def profile(folder):
    swaps, defaults, caps = defaultdict(dict), {"always"}, {}
    if folder:
        for at, line in o2n_profile.lines(str(folder)):
            name, value = line.split("=", 1)
            words = value.split(" #", 1)[0].split()
            if name.strip() == "option" and words[1] == "on":
                defaults.add(words[0])
            if name.strip() == "shader_swap":
                match = build.SWAP.fullmatch(" ".join(words))
                if not match:
                    raise ValueError(at)
                option, src, dst = match.groups()
                swaps[option or "always"][src.lower()] = dst.lower()
        if (folder / "maxregs.txt").exists():
            caps = build.read_maxregs(folder / "maxregs.txt")
    active = {}
    for option, mapping in swaps.items():
        if option in defaults:
            for key, target in mapping.items():
                active.setdefault(key, target)
    return swaps, active, caps


def logs(paths):
    """Mean per reported pass and shader. Keep stages separate for attribution."""
    samples = defaultdict(list)
    windows = defaultdict(set)
    loaded, overrides = set(), {}
    for path in paths:
        current = None
        window = 0
        selected = {}
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if m := re.match(rf"^({KEY})(?:\s|$)", line):
                loaded.add(m[1])
            if m := re.search(rf"shader ({KEY}) (is loaded as|stays; not swapped for) ({KEY})", line):
                if m[2] == "is loaded as":
                    selected[m[1]] = m[3]
                else:
                    selected.setdefault(m[1], m[1])
            if "frame pacing:" not in line:
                continue
            body = line.split("frame pacing:", 1)[1].strip()
            if body.startswith("GPU time by render-target set"):
                window += 1
                current = None
            if m := re.match(r"(.+?): ([\d.]+) ms a frame", body):
                label, ms = m[1], float(m[2])
                if c := re.match(rf"compute shader ({KEY}) on queue (\d+)", label):
                    samples[c[1], "CS", label].append(ms)
                    windows[c[1]].add((path, window))
                    current = None
                else:
                    current = label, ms
            elif current and (m := re.match(r"(pixel|vertex) shaders drawn with most:", body)):
                stage = "PS" if m[1] == "pixel" else "VS"
                for key, pct in re.findall(rf"({KEY})\s+([\d.]+)%", body):
                    samples[key, stage, current[0]].append(current[1] * float(pct) / 100)
                    windows[key].add((path, window))
        overrides.update(selected)
    timings = defaultdict(list)
    for (key, stage, label), values in samples.items():
        # Different resolutions and render targets can describe the same work
        # in disjoint windows. Average their contributions over common windows.
        divisor = max(len(windows[key]), len(values))
        timings[key].append(dict(stage=stage, target=label, samples=len(values),
                                 mean_ms=round(sum(values) / len(values), 6),
                                 ms=round(sum(values) / divisor, 6)))
    return timings, loaded, overrides


CALL = re.compile(r"\b(texture\w*|texelFetch\w*|image(?:Load|Store|Atomic\w*)|atomic\w*|"
                  r"subgroup\w*|ballot\w*|readInvocation\w*|pow|exp2|log2|sin|cos|inversesqrt|"
                  r"if|switch|for|while)\s*\(")
BIND = re.compile(r"layout\s*\(([^)]*)\)\s*(?:\w+\s+)*?(uniform|buffer)\s+(\w+)")
BOUND = re.compile(r"\b(?:for|while)\s*\([^)]*?(<=?)\s*(0x[\da-fA-F]+|\d+)[uU]?\b")


def features(text, stage):
    code = re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)
    calls = CALL.findall(code)
    counts = Counter(calls)
    tex = sum(n for k, n in counts.items() if k.startswith(("texture", "texelFetch")))
    atom = sum(n for k, n in counts.items() if "atomic" in k.lower())
    sub = sum(n for k, n in counts.items() if k.startswith(("subgroup", "ballot", "readInvocation")))
    sfu = sum(counts[k] for k in ("pow", "exp2", "log2", "sin", "cos", "inversesqrt"))
    shared = len(re.findall(r"\bshared\b", code))
    loops = counts["for"] + counts["while"]
    bound = max((int(n, 16 if n.startswith("0x") else 10) + (op == "<=")
                 for op, n in BOUND.findall(code)), default=0)
    bindings = []
    for layout, storage, name in BIND.findall(code):
        slot = re.search(r"\bbinding\s*=\s*(\d+)", layout)
        kind = "SSBO" if storage == "buffer" else name if re.match(
            r"[iu]?(sampler|image)", name) else "UBO"
        bindings.append((kind, int(slot[1]) if slot else -1))
    kinds = {k for k, _ in bindings}
    shadow = "Shadow" in code or "pcf" in code.lower()
    cube = "Cube" in code
    outputs = len(re.findall(r"\bout\s+(?:\w+\s+)?[iu]?vec4\b", code))
    tags = []
    for tag, yes in (
        ("shadow_pcf", shadow and tex >= 2),
        ("raymarch_vol", loops and tex and not cube and (bound >= 16 or counts["exp2"])),
        ("ibl_mc", cube and loops and tex),
        ("dof_mblur", tex >= 4 and loops and stage == "PS" and not cube and not shadow),
        ("multi_tap_filter", tex >= 5),
        ("clustered_cull", stage == "CS" and atom and (shared or sub)),
        ("deferred_light", stage == "PS" and tex >= 4 and sfu >= 3 and outputs <= 1),
        ("gbuffer_mat", stage == "PS" and outputs >= 2),
        ("depth_only", stage == "PS" and not outputs and
         ("gl_FragDepth" in code or "discard" in code)),
        ("post_fx", stage == "PS" and outputs <= 1 and tex and not shadow and not cube)):
        if yes:
            tags.append(tag)
    # Project away identifiers and literals. Keep exact structure alongside
    # coarse resource and control-flow classes to tolerate unrolled variants.
    skeleton = [k for k in calls if k in ("if", "switch", "while", "for")
                or k.startswith(("texture", "texelFetch", "image"))]
    signature = repr((stage, sorted(bindings), skeleton))
    resources = ("image" if any("image" in k for k in kinds) or counts["imageStore"]
                 else "shadow" if shadow else "cube" if cube else "ssbo" if "SSBO" in kinds
                 else "sample" if tex else "ubo" if "UBO" in kinds else "plain")
    flow = "loop" if loops else "branch" if counts["if"] or counts["switch"] else "linear"
    family = f"{stage}-{resources}-{flow}-" + ("many" if tex >= 5 else "few" if tex else "none")
    return dict(stage=stage, lines=len(text.splitlines()), tex=tex, loops=loops,
                max_bound=bound, subgroup=sub, shared=shared, atomic=atom, sfu=sfu,
                image_load=counts["imageLoad"], image_store=counts["imageStore"],
                image_atomic=sum(n for k, n in counts.items() if k.startswith("imageAtomic")),
                calls=dict(counts), tags=tags, family=family,
                fingerprint=hashlib.sha256(signature.encode()).hexdigest()[:16])


def sources(folder):
    if not folder.is_dir():
        raise FileNotFoundError(folder)
    result = {}
    for path in folder.rglob("*"):
        parts = path.name.lower().split(".")
        if re.fullmatch(KEY, parts[0]) and parts[-1] in (
                "glsl", "vert", "frag", "comp", "geom", "tesc", "tese", "gz"):
            if parts[-1] != "gz" or parts[-2] == "glsl":
                result[parts[0]] = path
    if not result:
        raise ValueError("no hash-named GLSL sources")
    return result


def source(path):
    data = path.read_bytes()
    return gzip.decompress(data) if path.suffix == ".gz" else data


def inspect(job):
    key, path, stage = job
    text = source(path).decode("utf-8-sig")
    if not stage:
        meta = path.with_name(key + ".json")
        if meta.exists():
            stage = json.loads(meta.read_bytes()).get("stage", "").upper()
        suffixes = path.name.split(".")[1:]
        for name, compiler in UAM.items():
            short = {"TCS": "tesc", "TES": "tese"}.get(name, compiler)
            if any(x in suffixes for x in (name.lower(), compiler, short)):
                stage = name
        stage = {"HS": "TCS", "DS": "TES"}.get(stage, stage)
    if not stage:
        stage = "CS" if "local_size_" in text else "VS" if "gl_Position" in text else "PS"
    return features(text, stage)


def inspections(files, live):
    jobs = [(k, p, live.get(k, {}).get("stage")) for k, p in sorted(files.items())]
    if len(jobs) < 100:
        yield from map(inspect, jobs)
    else:
        with ProcessPoolExecutor(max_workers=min(os.cpu_count() or 1, 8)) as pool:
            yield from pool.map(inspect, jobs, chunksize=32)


def stats(rows, field):
    data = [r[field] for r in rows if r[field]]
    result = dict(compiled=len(data), spills=sum(d["lmem"] > 0 for d in data))
    for key in ("instructions", "num_gprs", "warps"):
        values = [d[key] for d in data]
        result[key] = summary(values)
    return result


def summary(values):
    return dict(max=max(values, default=None),
                avg=round(sum(values) / len(values), 2) if values else None)


def families(rows, swaps):
    groups = defaultdict(list)
    for row in rows:
        groups[row["family"]].append(row)
    out = []
    for name, members in groups.items():
        keys = {r["hash"] for r in members}
        prints = {r["hash"]: r["fingerprint"] for r in members}
        coverage = {}
        for option, mapping in swaps.items():
            covered = keys.intersection(mapping)
            known = {prints[k] for k in covered}
            coverage[option] = dict(covered=len(covered), uncovered=len(keys - covered),
                                    missing=sorted(keys - covered) if covered else [],
                                    same_structure=sorted(k for k in keys - covered
                                                          if prints[k] in known))
        out.append(dict(name=name, variants=len(keys), coverage=coverage,
                        tex=summary([r["tex"] for r in members]),
                        original=stats(members, "original"), active=stats(members, "active"),
                        gpu_ms=round(sum(r["gpu_ms"] for r in members), 5),
                        score=round(sum(r["score"] for r in members), 4)))
    return sorted(out, key=lambda g: -g["score"])


def scan(args):
    files = sources(args.glsl_dir)
    base, live = modules(args)
    swaps, active, caps = profile(args.profile)
    times, loaded, overrides = logs(args.log)
    active.update(overrides)
    rows = []
    for key, row in zip(sorted(files), inspections(files, live)):
        requested = active.get(key, key)
        target = requested if requested in live else key
        current = live.get(target)
        samples = times.get(key) or times.get(target, [])
        ms = round(sum(s["ms"] for s in samples), 6)
        seen = key in loaded or target in loaded
        cost = (current or {}).get("instructions", row["lines"]) + 20 * row["tex"] + 8 * row["sfu"]
        score = 1000 * ms + (1 + 4 * seen) * cost / 10000
        row.update(hash=key, original=base.get(key), active=current, active_hash=target,
                   requested_hash=requested,
                   cap=caps.get(target), loaded=seen, timings=samples, gpu_ms=ms,
                   score=round(score, 5))
        if current and (current["lmem"] or (current["warps"] <= 20 and current["num_gprs"] >= 48)):
            row["tier"] = 0
        elif cost >= 500 or row["tags"] or ms:
            row["tier"] = 2
        else:
            row["tier"] = None
        rows.append(row)
    rows.sort(key=lambda r: -r["score"])
    groups = families(rows, swaps)
    report = dict(shaders=rows, families=groups, options=swaps, logged_rules=len(overrides),
                  unmatched_timings=sorted(times.keys() - files.keys() - set(active.values())))
    if args.out_json:
        args.out_json.write_text(json.dumps(report, separators=(",", ":")) + "\n", encoding="utf8",
                                 newline="\n")
    write(args.out_md, markdown(report, args.top))


def metrics(data):
    if not data:
        return "?"
    return "/".join(str(data[k]) for k in ("instructions", "num_gprs", "warps", "lmem"))


def shader_table(rows):
    lines = ["|Shader|Stage|Active key|ms|Base I/R/W/L|Active I/R/W/L|Tags|",
             "|---|---|---|---:|---|---|---|"]
    for r in rows:
        lines.append(f"|{r['hash']}|{r['stage']}|{r['active_hash']}|{r['gpu_ms']:.4f}|"
                     f"{metrics(r['original'])}|{metrics(r['active'])}|{', '.join(r['tags'])}|")
    return lines


def markdown(report, top):
    rows, groups = report["shaders"], report["families"]
    missing = sum(not r["active"] for r in rows)
    fallback = [r["hash"] for r in rows if r["requested_hash"] != r["active_hash"]]
    spills = sum(bool(r["active"] and r["active"]["lmem"]) for r in rows)
    lines = ["# Shader library audit", "",
             f"{len(rows)} variants in {len(groups)} families. {missing} missing active modules, "
             f"{spills} using local memory. {report['logged_rules']} logged rules override defaults.",
             "", "Missing swap targets, using source keys: " + (", ".join(fallback) or "none"),
             "", "I/R/W/L = estimated instructions including padding, GPRs, register-limited "
             "warps per SM, local bytes per thread. Local memory can include explicit arrays.",
             "", "Graphics ms weight pass times by draw share, averaged over reporting windows "
             "where the shader appears. VS and PS overlap. Compute uses reported queue times. "
             "Zero includes unobserved shaders. "
             "These scores cannot be summed into frame time. Static features describe source GLSL.",
             "", "## Tier 0 — Lossless hardware candidates", "",
             "Check local memory and low occupancy first. Caps require separate verification.", ""]
    lines.extend(shader_table([r for r in rows if r["tier"] == 0][:top]))
    if spills:
        lines += ["", "### Local memory users", ""]
        lines.extend(shader_table([r for r in rows if r["active"] and r["active"]["lmem"]][:top]))
    lines += ["", "## Tier 1 — Heavy families and coverage gaps", "",
              "Family groups are coarse. Check structural fingerprints and semantics before "
              "extending any option. Values show max/average. Coverage shows covered + missing "
              "(missing with identical structure).",
              "", "|Family|Variants|ms|I|R|W|Local count|TEX|Partial options|",
              "|---|---:|---:|---|---|---|---:|---|---|"]
    for g in groups[:top]:
        d = g["active"]
        pairs = [f"{x['max']}/{x['avg']}" for x in
                 (d["instructions"], d["num_gprs"], d["warps"], g["tex"])]
        gaps = ", ".join(f"{k} {v['covered']}+{v['uncovered']} ({len(v['same_structure'])})"
                         for k, v in g["coverage"].items()
                         if v["covered"] and v["uncovered"])
        lines.append(f"|{g['name']}|{g['variants']}|{g['gpu_ms']:.4f}|{pairs[0]}|{pairs[1]}|"
                     f"{pairs[2]}|{d['spills']}|{pairs[3]}|{gaps}|")
    lines += ["", "### Uncovered variants matching a covered fingerprint", "",
              "|Shader|Family|Option|ms|Active I/R/W/L|", "|---|---|---|---:|---|"]
    matches = defaultdict(list)
    for group in groups:
        for option, info in group["coverage"].items():
            for key in info["same_structure"]:
                matches[key].append(option)
    for r in [row for row in rows if row["hash"] in matches][:top]:
        lines.append(f"|{r['hash']}|{r['family']}|{', '.join(matches[r['hash']])}|"
                     f"{r['gpu_ms']:.4f}|{metrics(r['active'])}|")
    lines += ["", "## Tier 2 — Compute, shadows, raymarch and post-processing", ""]
    lines.extend(shader_table([r for r in rows if r["tier"] == 2][:top]))
    return lines


def write(path, lines):
    text = "\n".join(lines).rstrip() + "\n"
    if path:
        path.write_text(text, encoding="utf8", newline="\n")
    else:
        print(text, end="")


def ladder(gpr):
    return [n for n in range(128, 31, -8)
            if n < gpr and warps(n) > warps(n + 1) and warps(n) > warps(gpr)]


def win(before, after, growth):
    return (before["num_gprs"] >= 36 and not before["lmem"] and not after["lmem"]
            and after["warps"] > before["warps"]
            and after["instructions"] <= growth * before["instructions"])


def trial(job):
    key, path, stage, cap, packed, args = job
    with tempfile.TemporaryDirectory() as folder:
        src, dst = Path(folder) / "in.glsl", Path(folder) / "out.dksh"
        src.write_bytes(source(path))

        def compile_cap(limit):
            env = os.environ.copy()
            env.pop("O2N_UAM_MAXREG", None)
            if limit:
                env["O2N_UAM_MAXREG"] = str(limit)
            dst.unlink(missing_ok=True)
            try:
                proc = subprocess.run([args.uam, "-s", UAM[stage], "-o", dst, src],
                                      env=env, capture_output=True, timeout=90)
            except subprocess.TimeoutExpired:
                return None
            if not proc.returncode and dst.exists():
                return dksh(dst.read_bytes())
            return None

        before = compile_cap(cap)
        if not before:
            return key, None, None, "baseline failed"
        if before["lmem"] or before["num_gprs"] < 36:
            return key, before, None, "ineligible"
        choices = []
        failed = 0
        for limit in ladder(before["num_gprs"]):
            if cap and limit >= cap:
                continue
            after = compile_cap(limit)
            if not after:
                failed += 1
            elif (after["num_gprs"] <= limit and win(before, after, args.max_inst_growth)
                  and (not packed or win(packed, after, args.max_inst_growth))):
                choices.append((limit, after))
        best = max(choices, key=lambda c: (c[1]["warps"], -c[1]["instructions"]), default=None)
        note = f"{failed} failed trials" if failed else ""
        if packed and metrics(packed) != metrics(before):
            note += " packed " + metrics(packed)
        return key, before, best, note.strip()


def maxregs(args):
    files = sources(args.glsl_dir)
    if args.swap_dir:
        files.update(sources(args.swap_dir))
    caps = profile(args.profile)[2]
    rows = {}
    if args.scan_json:
        for r in json.loads(args.scan_json.read_bytes())["shaders"]:
            rows.setdefault(r["active_hash"], r)
    if args.hashes:
        keys = list(dict.fromkeys(k.strip().lower() for k in args.hashes.split(",")))
        missing = set(keys) - files.keys()
        if missing:
            raise ValueError("missing GLSL: " + ", ".join(sorted(missing)))
    else:
        keys = list(rows) if args.scan_json else sorted(files)
    jobs = []
    skipped = 0
    for key in keys:
        row = rows.get(key, {})
        data = row.get("active")
        if not args.hashes and row and (not data or data["lmem"] or data["num_gprs"] < 36):
            continue
        if key not in files:
            skipped += 1
            continue
        stage = row.get("stage") or inspect((key, files[key], None))["stage"]
        jobs.append((key, files[key], stage, caps.get(key), data, args))
        if not args.hashes and len(jobs) == args.top:
            break
    lines = ["# Register cap trials", "",
             f"{len(jobs)} baselines, {skipped} missing sources skipped. "
             f"Growth limit {args.max_inst_growth:g}x. I/R/W/L = estimated instructions, "
             "GPRs, register-limited warps, local bytes. Recompilation checks resource use only.",
             "", "|Shader|ms|Baseline|Cap|Result|Notes|", "|---|---:|---|---:|---|---|"]
    hits = []
    with ThreadPoolExecutor(max_workers=5) as pool:
        for key, before, best, note in pool.map(trial, jobs):
            cap, result = best or ("-", None)
            if best:
                hits.append(f"{key} {cap}")
            ms = rows.get(key, {}).get("gpu_ms", 0)
            lines.append(f"|{key}|{ms:.4f}|{metrics(before)}|{cap}|"
                         f"{metrics(result) if result else '-'}|{note}|")
    lines += ["", f"## maxregs.txt candidates ({len(hits)})", "", "~~~text", *hits, "~~~"]
    write(args.out, lines)
    if jobs and all("baseline failed" in line for line in lines[6:6 + len(jobs)]):
        raise SystemExit("no successful baseline compilation")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    commands = cli.add_subparsers(dest="action", required=True)
    audit = commands.add_parser("scan")
    explore = commands.add_parser("maxregs")
    for cmd, limit in ((audit, 40), (explore, 30)):
        cmd.add_argument("--glsl-dir", type=Path, required=True)
        cmd.add_argument("--profile", type=Path)
        cmd.add_argument("--top", type=int, default=limit)
    for flag in ("--pack", "--log"):
        audit.add_argument(flag, type=Path, action="append", default=[])
    for flag in ("--dksh-dir", "--out-md", "--out-json"):
        audit.add_argument(flag, type=Path)
    explore.add_argument("--uam", type=Path, required=True)
    explore.add_argument("--scan-json", type=Path)
    explore.add_argument("--swap-dir", type=Path)
    explore.add_argument("--hashes")
    explore.add_argument("--max-inst-growth", type=float, default=1.08)
    explore.add_argument("--out", type=Path)
    args = cli.parse_args()
    if args.top <= 0:
        cli.error("--top must be positive")
    if args.action == "scan":
        scan(args)
    else:
        maxregs(args)


if __name__ == "__main__":
    main()
