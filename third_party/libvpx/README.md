# libvpx

The VP8 and VP9 decoders of [libvpx](https://chromium.googlesource.com/webm/libvpx)
v1.17.0 (commit `6df3ec3`), unmodified. Ounce2NX plays games' movies with
them.

Only the files a decoder needs are here. `config/` holds the files libvpx's
`configure` makes for arm64 with NEON. The build leaves out
`vpx_util/vpx_thread.c`: Ounce2NX has its own worker threads
(`src/runtime/movie_vpx.c`).

## License

BSD 3-Clause, see [LICENSE](LICENSE). The patent grant is in
[PATENTS](PATENTS), the authors are in [AUTHORS](AUTHORS).
