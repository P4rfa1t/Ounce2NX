# libdeflate 1.24

The runtime builds the generic DEFLATE and zlib decoders, Adler-32 and
allocator support from [upstream](https://github.com/ebiggers/libdeflate/tree/96836d7d9d10e3e0d53e6edb54eb908514e336c4).
See [the MIT license](../licenses/libdeflate.txt).

Local changes disable architecture dispatch in lib_common.h and address
compiler warnings in deflate_decompress.c and decompress_template.h.
The runtime allocates 16 decoder slots at boot. Game threads only
borrow slots and never allocate, free or wait for one.
