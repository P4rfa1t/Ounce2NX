# stb_image, stb_image_write and stb_truetype

`stb_image.h` (2.34), `stb_image_write.h` (1.19) and `stb_truetype.h` (1.28)
from <https://github.com/nothings/stb> at commit
`6b5799bae8a1fe3792691ef4b72ae26434c3e799`, unmodified. Licence: MIT or
public domain, at the end of each file (`third_party/licenses/stb.txt`).

| File | SHA-256 |
|---|---|
| `stb_image.h` | `dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020` |
| `stb_image_write.h` | `5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b` |
| `stb_truetype.h` | `428cfe93520f2aed5e413a220b0db5bba5b17e2ebe5a64e4a8efa9eeeb67ec5f` |

The desktop app's icon converter (`src/gui/icon.cpp`) builds them, as
static copies of its own: it reads a picture with stb_image and writes the
icon with stb_image_write. borealis carries its own stb_image for nanovg.

The runtime builds stb_truetype (`src/common/splash_tt.c`): a packed
title's start screen draws its text in the console's system font with it.
The start screen's host tests and preview (`make splash-preview`) build it
too, with stb_image_write for the preview's pictures.
