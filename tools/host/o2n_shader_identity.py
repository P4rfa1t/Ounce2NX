"""Index unambiguous, constant-free NVN2 controls for mixed upload pools."""
import argparse
import csv
import hashlib
import struct
from contextlib import ExitStack
from pathlib import Path


def build(root):
    found = {}
    with ExitStack() as stack:
        files = {}
        table = stack.enter_context((root / "shaders.tsv").open(encoding="utf-8"))
        for row in csv.DictReader(table, delimiter="\t"):
            part = row["part"]
            if part not in files:
                files[part] = stack.enter_context((root / "parts" / part).open("rb"))
            f = files[part]
            f.seek(int(row["offset"]))
            ctl, code = f.read(int(row["control"])), f.read(int(row["code"]))
            if len(ctl) < 88 or len(ctl) > 4096 or len(code) != int(row["code"]):
                raise ValueError(row["key"])
            if struct.unpack_from("<I", ctl, 48)[0] != len(ctl):
                continue
            head = ctl[:48] + bytes(4) + ctl[52:72]
            key = hashlib.sha256(head + code).hexdigest()[:16]
            if key != row["key"]:
                raise ValueError(key)
            digest = hashlib.sha256(ctl).digest()
            if digest in found or struct.unpack_from("<II", ctl, 64) != (len(code), len(code)):
                found[digest] = None
            else:
                found[digest] = int(key, 16)
    data = b"".join(struct.pack("<32sQ", d, k) for d, k in sorted(found.items()) if k)
    if not data or len(data) > 4 << 20:
        raise ValueError("empty or oversized identity table")
    return b"O2NSID01" + hashlib.sha256(data).digest() + data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("extract", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    blob = build(args.extract)
    args.output.write_bytes(blob)
    print(len(blob) // 40 - 1, "entries", hashlib.sha256(blob).hexdigest())
