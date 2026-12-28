"""Protect indirect buffer accesses in verified Elliot compute passes."""

import argparse
import gzip
import hashlib
from pathlib import Path


COPY = "4a6fb9f84e63cce6"
CULL = "45e96dbb2d2dd4ba"
# Normalized translation digest, first address word in bank 3, number of
# {low, high, byte length, auxiliary} rows. Some tables start after six
# words of bindless handles and padding, halfway through a vec4.
LAYOUTS = {
    COPY: ("4e807abb6b333f7a43d3942e319cb3f34bfa81142fb7495aaf24303da105384e", 0, 3),
    CULL: ("5da0a221fca90620dfe45370db86597935509f80922d124f600d11839200c485", 6, 15),
    # The other culling variant and the earlier seven-row pass also
    # start at word six. Check the whole table before any workgroup barrier.
    "dc98128f9dae8ff1": ("3aaea2d6507235b0543704a2511a6df545cab75e8b5230494f5d39744b21905c", 6, 15),
    "baec17211b012730": ("f397008d58f14e407d344773855fd9dc752daa1ac3789e23ee5b07ebe41dbcee", 6, 7),
    # The indirect pass reads rows 3 and 4 before updating rows 0..2.
    # Its successor reads three sources. The clear pass has one destination.
    "0b8b11f58f5f2cd4": ("c7cf63739b1121ac0d597efda6b034bd073543eb02988e6b740f7551439b3f75", 0, 5),
    "fe2c8180ef81a613": ("5e63de7b40e55dd3d5d925b843050305662c7b2be82a81ab27ffc39eb5e87979", 0, 4),
    "450ce3df88f4500d": ("dbc72a4f95de4c0ce79691f5cdd8cf8bc52f6c78b3947b77ed3bdd0de90729b5", 0, 1),
    # Both use row 0 for stores. The 48-byte table reads rows 1 and 2,
    # the 32-byte table reads row 1. Bank 4 contains scalar parameters.
    "527ec0fac20441ad": ("efaed4465b00c2ae82117cf5d8a5b0476e42b07077a3cd7a8998b318f945f234", 0, 3),
    "51d05aa55ccc499a": ("bd728e39812c41db5b515594fb794f60b7ec14d5dfcca602c2b7def0a63bb684", 0, 2),
    # The local fix pack uses three rows from word two: a store and two loads.
    # Word zero holds a separate bindless image handle for the atomic.
    "740169b315faedb9": ("b5494ec4b9d2d9074c80c9d552514e43936f8b2647cae1d7700d278615cdccec", 2, 3),
    # Skip the image handle (word 0) and texture/sampler pair (words 2, 4).
    # Rows 0..3 are store, atomic, atomic, read/write. Rows 4..7 are loads.
    "8caabba313298f52": ("c3421bc428cfedf3f3049c62765301de868c024bfdf7bf8187db7b140df5f71e", 6, 8),
}
ENTRY = b"void main()\n{\n"
# Start of the small-page region returned by GetVARegions on the target.
# Failed pools can leave a nonzero suballocation offset in place of a VA.
GPU_START = 0x04000000


def guard(data, key=COPY):
    data = data.replace(b"\r\n", b"\n")
    digest, first, count = LAYOUTS[key]
    if hashlib.sha256(data).hexdigest() != digest or data.count(ENTRY) != 1:
        raise ValueError(f"{key}: unknown translation, verify the compute buffer layout")
    # Uniform across the entire dispatch. Check before adding offsets or
    # touching any output, including atomics. Keep zero-length rows optional.
    checks = []
    for row in range(count):
        index, lane = divmod(first + row * 4, 4)
        vector = f"cp_c3.data[{index}]"
        fields = (f"{vector}.xyz" if lane == 0 else
                  f"vec3({vector}.zw, cp_c3.data[{index + 1}].x)")
        name = f"o2nRow{row}"
        checks.append(f"    uvec3 {name} = floatBitsToUint({fields});\n"
                      f"    if ({name}.z != 0u && {name}.y == 0u && {name}.x < {GPU_START:#x}u) return;\n")
    return data.replace(ENTRY, ENTRY + "".join(checks).encode("ascii"), 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("glsl_dir", type=Path)
    parser.add_argument("--out", type=Path, default=Path(__file__).parent / "custom_shaders")
    parser.add_argument("--stock-only", nargs="+", choices=tuple(LAYOUTS))
    args = parser.parse_args()
    outputs = {}
    for key in args.stock_only or LAYOUTS:
        with gzip.open(args.glsl_dir / f"{key}.glsl.gz", "rb") as source:
            data = source.read(1 << 20)
            if len(data) == 1 << 20:
                parser.error("unexpected compute source size")
            outputs[key] = guard(data, key)
    args.out.mkdir(parents=True, exist_ok=True)
    for key, result in outputs.items():
        (args.out / f"{key}.glsl").write_bytes(result)


if __name__ == "__main__":
    main()
