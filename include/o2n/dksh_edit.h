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

/* Makes the module of a program with an early return from main, as uam
 * builds one (external/uam-src/mesa-imported/codegen/nv50_ir_from_tgsi.cpp,
 * TGSI_OPCODE_RET: a PRET at the program's start naming the epilogue, then
 * a RET wherever the shader returns), into the same program with each RET a
 * BRA to the epilogue (the RET's predicate and condition kept) and the PRET
 * a NOP. The program does the same: a RET goes to where the PRET pointed.
 * Emulators whose shader recompiler has no PRET (Eden: "PRET flow analysis
 * is not implemented"; a pixel or vertex shader with one aborts the
 * emulator) can then run it.
 *
 * ctl and ctl_size as for o2n_dksh_drop_depth; the program header's type
 * (+0: 5 is compute, the rest have the 0x50-byte shader program header
 * before their code), entrypoint (+4) and constbuf1 offset and size (+12,
 * +16) bound the code. Only instruction words are read (one control word,
 * then three instructions, in each 32 bytes). Returns the number of words
 * changed: 0, with nothing changed, unless the program has exactly one
 * PRET, with its target inside the program, and no CAL or JCAL. */
uint32_t o2n_dksh_branch_returns(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                                 uint32_t code_size);

/* Makes each surface load or store of the module's program with a cache hint
   emulators' shader recompilers refuse (Eden: "Cache 3 is not implemented",
   and the pipeline is dropped) take .CG instead: SULD .CI / .CV and SUST
   .CS / .WT. .CG caches them at L2 only, the level every SM shares, so other
   threads' writes stay visible as with the hints it replaces for GPU memory.
   Returns the number of instructions changed: 0, with nothing changed, if
   none has such a hint or ctl / code is not a module of one program. */
uint32_t o2n_dksh_cache_hints(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                              uint32_t code_size);

/* Makes each barrier of the module's program whose ID or thread count is the
   zero register (uam's BAR.SYNC RZ, RZ: nouveau turns the 0s it was built
   with into RZ) take the immediate 0 instead, which reads the same; Eden's
   recompiler takes barriers only with immediates ("Non-immediate input A",
   and the pipeline is dropped). A real register is left as it is. Returns
   the number of instructions changed: 0, with nothing changed, if none has
   such an operand or ctl / code is not a module of one program. */
uint32_t o2n_dksh_barrier_zero(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                               uint32_t code_size);

/* Makes each 32-bit load of a compute program at a fixed offset (0 to 0xFFFC,
 * a multiple of 4) from the address uam loads from bank 0's storage
 * descriptor at byte desc (LDC.64 Ra, c[0x0][desc], then LDG.E Rd,
 * [Ra+offset] while Ra and Ra+1 still hold it) a read of the same word from
 * constant bank `bank` (MOV Rd, c[bank][offset], the load's predicate kept),
 * for a buffer the caller binds at both: a game uniform buffer that Switch 2
 * compute shaders read through global memory (nvn_pack.h
 * O2N_PACK_SBUF_FROM_UBO). A buffer address loaded from it is then one that
 * emulators' recompilers trace to a constant bank and bind (Eden traces a
 * global access to the nearest constant bank read, so a store through an
 * address loaded from the descriptor's buffer went to that buffer, out of its
 * bounds: dropped). The control of each load changed: the most stall cycles,
 * no barriers of its own (a constant bank read has a fixed latency), its
 * waits kept. Registers are followed in order through the program; a branch
 * target, a branch, or a write to Ra or Ra+1 ends the address. Returns the
 * number of loads changed: 0, with nothing changed, if ctl / code is not a
 * module of one compute program, the program has an indirect or absolute
 * jump (JMX, JMP, JCAL, BRX, a branch through a constant bank), or no such
 * load. */
uint32_t o2n_dksh_ubo_loads(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                            uint32_t code_size, uint32_t desc, uint32_t bank);

/* deko3d binds uniform bindings 0 to 5 of a compute job as constant banks 2
 * to 7 and passes every binding's address in bank 0 at
 * O2N_DK_COMPUTE_UBO_ADDR(b); a compute program reads bindings 6 and up
 * through global memory from there (and storage binding b's descriptor,
 * address then size, is at O2N_DK_SBUF_DESC(b)). */
#define O2N_DK_COMPUTE_CBUF_BINDINGS 6u
#define O2N_DK_COMPUTE_UBO_ADDR(b) (0x20u + 8u * (b))
#define O2N_DK_SBUF_DESC(b) (0x140u + 16u * (b))
#define O2N_DK_CBUF_BANK(b) ((b) + 2u)

/* The uniform binding a compute program can read game buffer `bank` (pack
 * bank, nvn_pack.h) at as a constant bank: one below
 * O2N_DK_COMPUTE_CBUF_BINDINGS that already reads it (*add false), else the
 * lowest free one from 1 (0 is the runtime's support block; *add true).
 * pairs: n pairs {binding, bank}. Returns 0, *add false, when none is
 * free. */
uint32_t o2n_compute_cbuf_binding(const uint8_t *pairs, uint32_t n, uint32_t bank, bool *add);

/* How many global memory accesses (LDG, STG, ATOM, RED) of a compute program
 * take the high word of their address from a word it loads as
 * o2n_dksh_ubo_loads would change (desc as there), followed in order
 * through the instructions that write a register from one (an integer add,
 * a move): the reads worth a constant bank, as an emulator that traces an
 * address to a constant bank can then bind what it points at. A rough count
 * for choosing among a program's buffers; 0 if ctl / code is not a module
 * of one compute program. */
uint32_t o2n_dksh_ubo_pointer_uses(const uint8_t *ctl, uint32_t ctl_size, const uint8_t *code,
                                   uint32_t code_size, uint32_t desc);
