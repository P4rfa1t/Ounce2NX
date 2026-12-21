# Host RomFS images and overlays

The runtime mounts uncompressed v1 images and LZ4-compressed v2 images.
It can merge a matching sparse overlay at boot. Locality ordering and
virtual input work with either image format. The default pack output is
uncompressed v1.

## Building images

Run the examples from the repository root. Use your own dumps and keep
keys and output directories outside the checkout.

```sh
python3 -I tools/host/o2n_romfs_pack.py ROMFS OUT --layout-log access.txt
python3 -I tools/host/o2n_romfs_pack.py --nup GAME.nup OUT --override STAGING
python3 -I tools/host/o2n_romfs_pack.py --nup GAME.nca --keys KEYS OUT
python3 -I tools/host/o2n_romfs_pack.py ROMFS OUT --compress lz4 --block-size 65536
python3 -I tools/host/o2n_romfs_pack.py pack-overlay --base-manifest OUT/manifest.ini --override STAGING --out DELTA
```

OUT is the image directory itself, typically `romfs.o2n-img`. The optional
layout log accepts one relative path per line, `romfs:/` paths and runtime
first-read messages. First occurrence wins. File data begins at logical
offset 512, with 16-byte alignment between files. Hot files continue into
the next chunk if necessary. Cold paths follow in bytewise lexical order.
Directory, file and hash tables follow the data. Normal overrides replace
matching files only. The last override for a path wins.

## Physical layout

The ASCII LF manifest contains one `key = value` per line. Numeric values
are decimal. The 16 lowercase hex digits in `id` name the chunk generation.
Concatenate `<id>.000`, `<id>.001`, ... in order. `chunks` is the physical
count (1 through 64), `chunk_size` the physical limit, and `chunk_0`,
`chunk_1`, ... the actual physical lengths. All chunks except the last
are filled to the limit by the writer. Split any physical read at chunk
boundaries, even a table record. `total_size` is always the uncompressed
Horizon image length in bytes.

- `format = o2n-romfs-img-v1` stores exactly the logical Horizon image.
- `format = o2n-romfs-img-v2` adds `compression = lz4`, `block_size` (a power
  of two from 4096 to 4194304, default 65536) and `table_offset` (absolute
  physical byte offset from the first byte of chunk zero).

For v2, let B be block_size, T be total_size and N be ceil(T / B).
Starting at physical byte 0 are N adjacent payloads without padding or
headers. Starting at table_offset are N little-endian 16-byte records
in logical order. Record i starts at table_offset + 16 * i.

| Byte | Type | Meaning |
| --- | --- | --- |
| 0 | u64 | Absolute physical offset of the payload |
| 8 | u32 | Stored byte count S |
| 12 | u32 | Decoded byte count R, equal to min(B, T - i * B) |

Require offset 0 in the first record and offset + S equal to the next
offset, or table_offset for the final record. Require physical length
table_offset + 16 * N. Check all arithmetic for overflow and reject invalid
records. S = R means copy raw bytes. Otherwise require 0 < S < R - 64 and
decode one independent LZ4 block with no frame, dictionary or size prefix.
Require exactly R output bytes. There is no checksum. Incompressible blocks
have zero extra payload bytes and still use one table record.

For a logical position P, fetch record floor(P / B), decode or copy, and
take bytes from P modulo B up to that block’s end. Repeat across blocks.
The decoded stream includes the ordinary Horizon header, padding and
metadata. The Python reference reader is `ImageReader(manifest_path)`.
Its `read(offset, size)` operates on logical bytes. Install Python `lz4`
or provide the native liblz4 shared library on the loader search path.

## Sparse overlay

`--overlay-only` is equivalent to `pack-overlay`. DELTA contains
`overlay-manifest.ini` and a directory named `romfs.overlay.o2n-img`.
The descriptor has four ASCII LF lines in this order.

```ini
format = o2n-romfs-overlay-v1
base_id = <base image id>
id = <overlay image id>
image = romfs.overlay.o2n-img
```

Place the descriptor and `romfs.overlay.o2n-img/` alongside the base
`romfs.o2n-img/` on the SD card. The runtime validates both generation
IDs and falls back to the base when the overlay is invalid or mismatched.
The overlay image directory contains its own `manifest.ini` and chunks in
the layout above. It is a complete
Horizon filesystem containing only new or changed files and their parent
directories. Same-sized candidates are byte-compared with the base.
Merge by exact relative path, with overlay files first and base files as
fallback. Directory listings use the union. There are no tombstones.
File offsets belong to their own image. A replacement can change length,
so a reader serving raw RomFS offsets needs a merged logical directory
and extent mapping. Host cache and lock files are never part of the format.

## Virtual inputs and restart

```sh
python3 -I tools/host/o2n_nup.py extract GAME.nup DUMP --jobs 4 --resume
python3 -I tools/shaders/o2n_shextract.py -j 4 --nup GAME.nup SHADERS
python3 -I tools/shaders/o2n_shextract.py --nup GAME.nca --keys KEYS EXEFS SHADERS
```

Use `StreamingNupReader(path, keys=None)` as a context manager.
`iter_files()` yields (relative POSIX path, size) pairs. `read(path, offset,
size)` returns bytes and `iter_bytes` streams the same range. Raw reads seek
directly. LZ4B reads decode the needed blocks. Raw and LZ4B work with
Python alone, and `lz4.block` can accelerate the latter. A zstd range
restarts decoding at the member start. Only a full NUP stream verifies
its SHA-256. NUP itself needs no keys. Shader workers
read members directly and use the selected NUP main when present. Provide
an explicit ExeFS directory to include main with a RomFS-only input.

The NCA reader supports a single NCA3 plain or AES-CTR RomFS section.
Encrypted inputs require Python cryptography, a header_key for encrypted
headers and the applicable key_area_key in the supplied local file.
Rights-managed, patch, sparse and compressed sections are unsupported.
It bounds-checks metadata but does not authenticate signatures or IVFC.
See the [NCA layout](https://switchbrew.org/wiki/NCA_Format).

Extraction defaults to at most four workers. `--resume` verifies completed
files by SHA-256 and size in `.o2n-nup-resume.json`. Interrupted partial
files restart from byte zero. The previous ownership marker is retained.

## Media preparation

```sh
python3 -I tools/host/o2n_movies.py --h264 --hwaccel auto INPUT.mp4 OUTPUT.mp4
python3 -I tools/host/o2n_audio_trim.py audit ROMFS
python3 -I tools/host/o2n_audio_trim.py trim-dir ROMFS --out STAGING --verify
```

The WebM movie overlay continues to use VP9. Standalone H.264 output
supports MP4, MOV and Matroska. Auto probes NVENC, QSV and AMF in order
and retries failed GPU encodes with libx264. Use `off` for software,
`--audio aac` to re-encode audio or the default `copy` for passthrough.
Quality numbers are approximate across encoders.

Audio trimming accepts only simple mono/stereo PCM WAV with exactly a
16-byte fmt chunk followed by data. It reduces high bit depths to 16 bits
and caps sample rate at 48000 Hz by default. It skips fractional frame
durations, extra metadata including loops, compressed or proprietary
formats and files that cannot shrink safely. Verification checks decoded
frame count and PCM parameters. Test overrides in game before deployment.
