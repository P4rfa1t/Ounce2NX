# deko3d

Parts of [deko3d](https://github.com/devkitPro/deko3d) 0.5.0 that Ounce2NX
builds with changes. The rest of deko3d comes from devkitPro's `deko3d`
package. The files in `source/` are unmodified; the build applies the
patches.

| File | What it changes |
|---|---|
| `o2n-deko3d.patch` | Clearing a command buffer keeps all of its memory for reuse. In 0.5.0 part of it was lost at each clear |
| `o2n-deko3d-zcull.patch` | Depth targets of 8192x8192 work. Adds drawing into a chosen slice of a 3D texture, conditional rendering, constants the GPU reads from memory, and writing a single 3D engine method |
| `o2n-deko3d-tic.patch` | A 2D view of a cubemap face starts at the selected face's address in the texture image control block |
| `o2n_dk_blit.cpp` | Filtered blits no longer mix in pixels from past the right edge of the source image. Adds an unscaled image copy with the 2D engine and integer views of BC4 and BC5 blocks |
| `o2n_dk_fence.cpp` | Reads the GPU semaphore behind a fence |
| `o2n_dk_queue.cpp` | A queue whose own command memory is full gets more of it, instead of waiting for the GPU without a limit. It takes the place of two functions of `dk_queue.cpp`, which `app/Makefile` makes weak in the library's object |
| `o2n_dk_vtxbuf.cpp` | Binding several vertex buffers with one call asks for as much command memory as it writes. In 0.5.0 it could write past the end, over other commands, and the GPU stopped |

The four `.cpp` files are Ounce2NX's own.

## License

zlib, see [LICENSE](LICENSE).
