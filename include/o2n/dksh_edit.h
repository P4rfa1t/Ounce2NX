#pragma once

/*
 * Changes to a deko3d shader module (DKSH, o2n/nvn_pack.h) from the shader
 * pack, made by the runtime before it loads the module.
 */

#include <stdbool.h>
#include <stdint.h>

/* Makes the module of a pixel shader that writes depth into the module uam
 * builds for the same shader without the depth write
 * (external/uam-src/source/compiler_iface.cpp): the depth output bit of the
 * shader program header (word 19 bit 1; the header is the first 0x50 bytes
 * of the program's code), the ZCULL test mask (param_65b: 0x11 with a depth
 * write, else 0) and the 0x0d8 parameter (0x087F6080 with a depth write,
 * else 0x20806080 for three or more colour targets, 0x087F6080 for fewer).
 * The shader still computes its depth, into the register after its colours;
 * the GPU no longer reads it, so each pixel keeps the depth of its triangle
 * and the GPU can test depth before it runs the shader.
 *
 * ctl is the module's control section (the DKSH header, then the program
 * header: type at +0, entrypoint at +4, param_d8 at +44, param_65b at +48),
 * ctl_size its size, code the code section and code_size its size. Returns
 * false, with nothing changed, unless the module holds one pixel shader
 * that writes depth exactly as uam builds one. */
bool o2n_dksh_drop_depth(uint8_t *ctl, uint32_t ctl_size, uint8_t *code, uint32_t code_size);

/* True for a graphics module that may write through an image or a global
 * address. Unrecognized DKSH layouts keep the conservative writeback. */
bool o2n_dksh_graphics_may_store(const uint8_t *module, uint32_t size);
