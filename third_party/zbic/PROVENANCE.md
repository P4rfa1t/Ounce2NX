# ZBIC host decoder

`zstd.c`, `zstd.h`, `zstd_errors.h`, and `LICENSE` are the exact files from
[Ounce2NX commit 7043edbf97](https://github.com/traumzip/Ounce2NX/commit/7043edbf979e81e9859415b057d31cdc3f165ce7).
That commit imported the copy distributed with Hookshot v3.0.2. The decoder
is Atmosphere-NX's single-file Zstandard port with `ZSTD_ZBIC_SUPPORT`,
mirrored by [kinnay/zbic](https://github.com/kinnay/zbic).

The ZBIC additions are GPL-2.0. The Zstandard portions retain their upstream
notices. The complete executable source is here and in `tools/host/o2n_zbic.c`.
Build it with `bash scripts/build-zbic.sh`. The Python host tools invoke the
standalone executable over binary pipes. The Switch runtime has no link
dependency on this code.
