# deko3d

Parts of [deko3d](https://github.com/devkitPro/deko3d) 0.5.0 that Ounce2NX
builds with changes. The rest of deko3d comes from devkitPro's `deko3d`
package. The files in `source/` are unmodified; the build applies the
patches.

| File | What it changes |
|---|---|
| `o2n-deko3d.patch` | Clearing a command buffer keeps all of its memory for reuse. In 0.5.0 part of it was lost at each clear |
| `o2n-deko3d-zcull.patch` | Depth targets of 8192x8192 work. Adds drawing into a chosen slice of a 3D texture, conditional rendering, and writing a single 3D engine method |
| `o2n_dk_blit.cpp` | Filtered blits no longer mix in pixels from past the right edge of the source image |
| `o2n_dk_fence.cpp` | Reads the GPU semaphore behind a fence |

The two `.cpp` files are Ounce2NX's own.

## License

zlib, see [LICENSE](LICENSE).
