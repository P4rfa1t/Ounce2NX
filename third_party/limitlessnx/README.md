# limitlessNX

Frame generation for deko3d: it makes extra frames between a game's own
frames. Ounce2NX uses it for the **Frame generation** setting.

| Part | Files |
|---|---|
| Library | `include/limitless/fg.h`, `src/fg.cpp` |
| Compute shaders | `src/shaders/` |
| Embeds the compiled shaders into the library | `tools/embed_shaders.py` |
| Makes the network file | `tools/lsfg_convert.py`, `tools/lsfg_convert/` |

## The network file

The neural network comes from Lossless Scaling and is not included here or
in any build. You make `limitlessnx-network.pack` from your own
`Lossless.dll` (after `make shader-tools`):

```bash
python3 third_party/limitlessnx/tools/lsfg_convert.py \
    --dll "<Lossless Scaling folder>/Lossless.dll" --out limitlessnx-network.pack
```

The desktop app does this for you when you choose your `Lossless.dll` in its
settings. Do not share the file.

## License

MIT, see [LICENSE](LICENSE).
