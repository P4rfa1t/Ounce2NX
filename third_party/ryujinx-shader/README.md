# Ryujinx shader translator

The shader translator of Ryujinx 1.3.2: `Ryujinx.Graphics.Shader`,
`Ryujinx.Common` and `Spv.Generator`. Ounce2NX's shader tools
(`tools/shaders/xlate/`) use it on your PC to translate Switch 2 shaders to
GLSL, which is then compiled for the Switch 1's GPU.

It includes the additions of [nxnative](https://github.com/seedds/nxnative):
the decoder for Switch 2 (Ampere) shader code, and translation fixes.

Ounce2NX's own changes are marked `Ounce2NX:` in the code:

- Fixes for GLSL output: negation, atomics whose result is not used, reads
  from other lanes, and storage buffers at unaligned addresses.
- Support for shaders that read memory through raw addresses.
- Texture lookups whose offset is known only at run time.
- Shorter code for comparisons, logic operations, byte shuffles,
  derivatives, constant buffer reads and small conditional blocks.
- Texture reads are placed where their result is used, which needs fewer
  registers.
- Matrix multiplications of upscaler networks take half the code.
- Loops in compute shaders end after a fixed number of rounds, so a shader
  cannot hang the GPU.

## License

MIT: Ryujinx ([LICENSE.txt](LICENSE.txt),
[Spv.Generator](src/Spv.Generator/LICENSE)) and nxnative's additions
([LICENSE-nxnative.txt](LICENSE-nxnative.txt)).
