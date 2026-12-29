#!/usr/bin/env python3
"""Check the Ounce2NX translation catalogs and their C++ lookup sites."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re
from string import Formatter
import sys


ROOT = Path(__file__).resolve().parents[1]
LOCALES = ("en-US", "zh-Hans")
CATALOGS = {"settings": "o2n", "gui": "gui"}
CPP_TOKENS = re.compile(
    r'//[^\n]*|/\*.*?\*/|(?:u8|[uUL])?R"(?P<delimiter>[^\s()\\]{0,16})\(.*?\)(?P=delimiter)"'
    r'|(?:u8|[uUL])?"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\\n])\'|[a-zA-Z_]\w*|[^\s]',
    re.DOTALL,
)
FORMATTER = Formatter()


def unique_object(items):
    result = {}
    for key, value in items:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def flatten(value, prefix, result, *, own):
    if isinstance(value, dict) and value:
        for key, child in value.items():
            if not key or "/" in key or "~" in key:
                raise ValueError(f"invalid key {key!r} under {prefix}")
            flatten(child, f"{prefix}/{key}", result, own=own)
    elif isinstance(value, str) and (value.strip() or not own):
        result[prefix] = value
    else:
        raise ValueError(f"{prefix} must be a nonempty string or object")


def read_catalog(path, *, own):
    raw = path.read_bytes()
    if own and (raw.startswith(b"\xef\xbb\xbf") or b"\r" in raw or not raw.endswith(b"\n")):
        raise ValueError(f"{path}: expected UTF-8 without BOM, LF and a final newline")
    try:
        value = json.loads(raw.decode("utf-8" if own else "utf-8-sig"),
                           object_pairs_hook=unique_object)
        if not isinstance(value, dict):
            raise ValueError("catalog root must be an object")
        result = {}
        flatten(value, path.stem, result, own=own)
        return result
    except ValueError as error:
        raise ValueError(f"{path}: {error}") from error


def placeholders(text):
    counts = Counter()
    for _, field, spec, conversion in FORMATTER.parse(text):
        if field is None:
            continue
        if (not re.fullmatch(r"0|[1-9][0-9]*", field) or conversion or
                not re.fullmatch(r"(?:\.[0-9]+)?[a-zA-Z]?", spec)):
            raise ValueError(f"expected a positional fmt field, got {{{field}:{spec}}}")
        counts[int(field), spec] += 1
    if counts and {index for index, _ in counts} != set(range(max(i for i, _ in counts) + 1)):
        raise ValueError("positional fields must use consecutive indices starting at 0")
    return counts


def call_sites(source):
    tokens = [match for match in CPP_TOKENS.finditer(source)
              if not match.group().startswith(("//", "/*"))]
    for i in range(len(tokens) - 2):
        name = tokens[i].group()
        if name not in {"tr", "trf"} or tokens[i + 1].group() != "(":
            continue
        words = []
        for j in range(i + 2, len(tokens)):
            value = tokens[j].group()
            if not value.startswith('"'):
                break
            words.append(json.loads(value))
        if words:
            yield source.count("\n", 0, tokens[i].start()) + 1, name, "".join(words)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--borealis-dir", type=Path, default=ROOT / "external" / "borealis",
                        help="Borealis checkout used for shared UI labels")
    args = parser.parse_args()

    try:
        inherited = []
        try:
            args.borealis_dir.lstat()
        except FileNotFoundError:
            print(f"check-i18n: Borealis checkout absent at {args.borealis_dir}; "
                  "skipping upstream hints catalog checks")
        else:
            base = args.borealis_dir / "resources" / "i18n"
            chinese = base / "zh-Hans"
            if not chinese.is_dir():
                chinese = base / "zh-CN"
            inherited = [read_catalog(directory / "hints.json", own=False)
                         for directory in (base / "en-US", chinese)]
        errors = []
        for app, catalog in CATALOGS.items():
            source_dir = ROOT / "src" / app
            catalogs = [read_catalog(source_dir / "res" / "i18n" / locale / f"{catalog}.json",
                                     own=True) for locale in LOCALES]
            english, simplified = catalogs
            errors.extend(f"{app}: missing zh-Hans key {key}"
                          for key in sorted(english.keys() - simplified.keys()))
            errors.extend(f"{app}: extra zh-Hans key {key}"
                          for key in sorted(simplified.keys() - english.keys()))
            fields = {}
            for key, value in english.items():
                try:
                    fields[key] = placeholders(value)
                    if key in simplified and fields[key] != placeholders(simplified[key]):
                        errors.append(f"{app}: different format fields for {key}")
                except ValueError as error:
                    errors.append(f"{app}: {key}: {error}")

            files = sorted(p for p in source_dir.rglob("*") if p.suffix in {".cpp", ".hpp", ".h"})
            if app == "gui":
                files.append(ROOT / "src" / "settings" / "kit.cpp")
                files.append(ROOT / "src" / "settings" / "i18n.cpp")
            references = 0
            for path in files:
                for line, name, key in call_sites(path.read_text(encoding="utf-8")):
                    references += 1
                    location = f"{path.relative_to(ROOT)}:{line}"
                    if inherited and all(key in strings and strings[key].strip() for strings in inherited):
                        continue
                    if any(key not in strings for strings in catalogs):
                        errors.append(f"{location}: unknown {app} translation {key!r}")
                    elif (name == "trf") != bool(fields.get(key)):
                        errors.append(f"{location}: {name} does not match the format fields of {key!r}")
            print(f"{app}: {len(english)} en-US, {len(simplified)} zh-Hans, {references} lookup sites")
        if errors:
            raise ValueError("\n".join(errors))
    except (OSError, ValueError) as error:
        print(f"check-i18n: {error}", file=sys.stderr)
        return 1
    print("check-i18n: all translations and literal lookups passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
