#pragma once

/*
 * The per-game shader pack: shaders translated offline to Maxwell code
 * (DKSH modules), looked up by the game shader's key. Written by
 * tools/host/o2n-shpack, read by the runtime (nvn_dk.c) from
 * <game folder>/shaders.pack. The pack is made from a dump of the game and
 * is game data: it is never committed.
 *
 * Layout, little endian:
 *   O2nPackHeader
 *   O2nPackIndex[count], sorted by key
 *   entries, each 8-byte aligned: O2nPackEntry, its binding pairs
 *   (cbuf, tex, img, sbuf; each pair {binding, slot}), its bank 2 texture
 *   records (O2nPackC2Tex[nc2tex]), padding to 8, then one single-program
 *   DKSH module.
 *
 * A compressed pack (O2N_PACK_MAGIC_Z) holds the same entries, each packed on
 * its own: O2nPackIndex[count + 1], the last one only the end of the data
 * (key ~0, size 0), then the entries one behind the other, so an entry's
 * stored bytes end where the next one's start. off is where they start, size
 * the entry's size unpacked. The stored form is a raw deflate stream of the
 * entry with the code section of its module put in another order: of each
 * full O2N_PACK_Z_GROUP bytes (a scheduling word, then three instructions)
 * all the scheduling words first, then all the instructions, then what is
 * left. o2n/packz.h unpacks it.
 *
 * Pair slots: textures, images and storage buffers name the game's slot. A
 * uniform buffer pair names the hardware constant bank the shader reads:
 * banks O2N_PACK_CBUF_GAME and up are the game's uniform buffer slots (bank
 * - O2N_PACK_CBUF_GAME), O2N_PACK_CBUF_OWN is the shader's own constants
 * (the c1 segment of its code: control +0x40..+0x44), bank 0 the driver's,
 * O2N_PACK_CBUF_PUSH the NVN2 push constants of the stage's group (the
 * translator maps every push block there, block b from byte b * 0x100).
 * Storage buffer slots in packs written before tools/host/o2n_shpack.py
 * mapped them are the translator's order; O2N_SBUF_NAME corrects them.
 * A storage pair whose slot has O2N_PACK_SBUF_FROM_UBO set reads the
 * game's uniform buffer slot (slot & 15) of the stage instead: Switch 2
 * compute shaders read uniform buffers through global memory, their
 * address from bank 0's uniform table (0x210 + 16 r once translated).
 * Slots O2N_PACK_SBUF_POOLS, _POOL_LOG, _RAW, _RAW2 and _RAW3 are raw global
 * memory's (an address the shader loaded from memory): the runtime's memory
 * pool table, its write log and up to three windows the table moves addresses
 * into (nvn_dk.c raw_stage; older shaders bind one or two).
 *
 * A texture pair whose slot has O2N_PACK_TEX_FROM_IMAGE set takes the game's
 * image slot (slot & 7) instead: the shader queries an image's size with a
 * texture instruction (TXQ on an image handle). An image handle is a valid
 * texture handle with sampler 0, which a size query does not read.
 *
 * Bank 2 (the driver's texture handle tables, O2N_PACK_C2_*): a texture
 * whose handle the shader builds from words of bank 2 other than one
 * combined slot gets an O2nPackC2Tex record instead of a pair: separate
 * textures and samplers (nvnCommandBufferBindSeparateTexture/Sampler), the
 * texture word alone (a texel fetch), or a combined slot past the pairs'
 * 32. The runtime makes the handle from its copy of the tables. Shaders that
 * index the tables at run time read bank 2 itself: a uniform pair with
 * bank 2 binds the runtime's block of it. The offsets are the ones the
 * translated shaders read, and match nxnative's notes on the Switch 2
 * driver.
 *
 * Key: the first 8 bytes of SHA-256 over the shader's control section bytes
 * 0..0x47 (bytes 0x30..0x33 as zero) and its code area (length at control
 * +0x44), read as a big-endian number.
 */

#include <assert.h>
#include <stdint.h>

#define O2N_PACK_NAME "shaders.pack"
/* A pack too large for one file (FAT32, 32-bit offsets) comes in parts, each
   a complete pack: shaders.pack, then shaders.1.pack, shaders.2.pack, ...
   The runtime reads parts until one is missing and searches them in order. */
#define O2N_PACK_PART_FMT "shaders.%u.pack"
#define O2N_PACK_PARTS 8
/* Optional, one complete pack searched before the parts: modules rebuilt
   after the pack was made (a compiler fix) replace the parts' entries for
   the same keys without sending the whole pack again. */
#define O2N_PACK_FIX_NAME "shaders.fix.pack"
/* Optional, for measuring shader compiler changes: other builds of some of the
   pack's shaders, up to O2N_PACK_ALTS packs of them. The runtime loads all
   and draws with each in turn, O2N_PACK_ALT_FRAMES frames at a time from the
   first to the last and back (A B B A), and the frame pacing log gives the
   GPU time of each. A shader whose bindings differ from the pack's is left
   out of its pack: the game's own stands in. */
#define O2N_PACK_ALTS 3
#define O2N_PACK_ALT_NAMES {"shaders.alt.pack", "shaders.alt2.pack", "shaders.alt3.pack"}
#define O2N_PACK_ALT_FRAMES 8u
#define O2N_PACK_MAGIC "O2NSHPK1"
/* Same index and scratch metadata. Each indexed span contains the LE32
   decoded size followed by one raw LZ4 block. Keys may share a span. */
#define O2N_PACK_LZ4_MAGIC "O2NSHPK2"
#define O2N_PACK_LZ4_LIMIT (64u << 20)
#define O2N_PACK_MAGIC_Z "O2NSHPK2" /* compressed */
#define O2N_PACK_Z_GROUP 32u
#define O2N_PACK_MAX (1u << 20)
#define O2N_PACK_TEX_FROM_IMAGE 0x80u
#define O2N_PACK_SBUF_FROM_UBO 0x40u
#define O2N_PACK_SBUF_POOLS 0x80u
#define O2N_PACK_SBUF_POOL_LOG 0x81u
#define O2N_PACK_SBUF_RAW 0x82u
#define O2N_PACK_SBUF_RAW2 0x83u
#define O2N_PACK_SBUF_RAW3 0x84u
#define O2N_PACK_CBUF_OWN 1u
#define O2N_PACK_CBUF_C2 2u
#define O2N_PACK_CBUF_GAME 3u
#define O2N_PACK_CBUF_PUSH 24u /* NVN2 push constants (nvn_priv.h RecPush) */

/* Bank 2: one 32-bit handle word every 8 bytes, the second word 0.
   Combined handles (nvnCommandBufferBindTexture) from O2N_PACK_C2_TEX,
   images from O2N_PACK_C2_IMG, separate textures and samplers from
   O2N_PACK_C2_SEPTEX and O2N_PACK_C2_SEPSAMP (O2N_PACK_C2_SEP_SLOTS each),
   up to O2N_PACK_C2_END. */
#define O2N_PACK_C2_TEX 0x20u
#define O2N_PACK_C2_IMG 0x120u
#define O2N_PACK_C2_SEPTEX 0x168u
#define O2N_PACK_C2_SEPSAMP 0x568u
#define O2N_PACK_C2_SEP_SLOTS 128u
#define O2N_PACK_C2_END 0x968u

/* O2nPackC2Tex.kind: how the handle is made from bank 2's word at tex
   (the translator's texture handle types). */
#define O2N_PACK_C2_ALONE 0u    /* that word */
#define O2N_PACK_C2_SAMPLER 1u  /* ORed with the word at samp (a sampler handle) */
#define O2N_PACK_C2_SAMP_ID 2u  /* ORed with the word at samp << 20 (a sampler ID) */
#define O2N_PACK_C2_SAMP_IMM 3u /* ORed with samp << 20 (a constant sampler ID) */

/* O2nPackHeader.gfx_scratch of a shader pack part: O2N_PACK_SCRATCH_SET |
   the most scratch per warp (per_warp_scratch_sz) any graphics module in
   the part needs. 0 in packs written before the field, and in storage slot
   tables. The runtime sizes the queue it draws on from the largest over the
   parts it opens (nvn_dk.c; tools/host/o2n_shpack.py mirrors its limits). */
#define O2N_PACK_SCRATCH_SET 0x80000000u

typedef struct {
    char magic[8];
    uint32_t count;
    uint32_t gfx_scratch;
} O2nPackHeader;

typedef struct {
    uint64_t key;
    uint32_t off;  /* from the start of the file */
    uint32_t size; /* entry header, bindings and DKSH module */
} O2nPackIndex;

/* O2nPackEntry.flags: a pass-through geometry shader (Switch 2 header bit
   24). Translated as a plain one, it copies only the attributes its build
   found the programs it is in pass from the stage before to the pixel
   shader (tools/shaders/o2n_shbuild.py, the extraction's programs.tsv). 0
   in packs written before the field. */
#define O2N_PACK_GS_PASSTHROUGH 0x01u
/* Compute copy batch with 32-byte raw upload records in game UBOs 0 and 1. */
#define O2N_PACK_TILED_UPLOAD 0x02u
typedef struct {
    uint8_t dk_stage; /* DkStage */
    uint8_t ncbuf, ntex, nimg, nsbuf;
    uint8_t flags;  /* O2N_PACK_* entry flags */
    uint8_t nc2tex; /* bank 2 texture records; 0 in packs written before them */
    uint8_t push_buffers; /* compute bank 24: block in high nibble, buffer row count low; 0 absent */
    uint8_t bind[]; /* {binding, slot} pairs, then O2nPackC2Tex records */
} O2nPackEntry;

/* A texture binding whose handle comes from bank 2 (O2N_PACK_C2_*). */
typedef struct {
    uint8_t binding;
    uint8_t kind;  /* O2N_PACK_C2_ALONE .. O2N_PACK_C2_SAMP_IMM */
    uint16_t tex;  /* byte offset of the texture word in bank 2 */
    uint16_t samp; /* byte offset of the sampler word; the sampler ID for O2N_PACK_C2_SAMP_IMM */
} O2nPackC2Tex;

/* Where an entry's module starts: after its header, pairs and bank 2
   records, at a multiple of 8. */
static inline uint32_t o2n_pack_entry_header(const O2nPackEntry *pe)
{
    uint32_t nb = (uint32_t)pe->ncbuf + pe->ntex + pe->nimg + pe->nsbuf;
    return (uint32_t)((sizeof(O2nPackEntry) + nb * 2 + pe->nc2tex * sizeof(O2nPackC2Tex) + 7) &
                      ~7u);
}

_Static_assert(sizeof(O2nPackHeader) == 16, "pack header");
_Static_assert(sizeof(O2nPackIndex) == 16, "pack index");
_Static_assert(sizeof(O2nPackEntry) == 8, "pack entry");
_Static_assert(sizeof(O2nPackC2Tex) == 6, "pack bank 2 texture");

/* Storage buffer slot corrections for a pack (o2n_shpack.py --sbuf-table),
   next to it as shaders.sbuf: an O2nPackHeader with this magic, then
   O2nSbufEntry[count] sorted by key. Each pair {binding, game slot}
   replaces the slot of the shader's pair with that binding; slot
   O2N_SBUF_NONE leaves the binding unbound. */
#define O2N_SBUF_NAME "shaders.sbuf"
#define O2N_SBUF_MAGIC "O2NSBUF1"
#define O2N_SBUF_MAX 16384u
#define O2N_SBUF_NONE 0xFFu
typedef struct {
    uint64_t key;
    uint8_t n;
    uint8_t reserved[7];
    uint8_t pairs[16][2];
} O2nSbufEntry;
static_assert(sizeof(O2nSbufEntry) == 48, "storage slot correction");

/* A placeholder: what the game data on the card has in place of the code of
   a shader the pack holds (tools/host/o2n_placeholders.py). The code area
   keeps its length and the shader's own constants (from control +0x40 on);
   before them stands O2N_PLACEHOLDER_MAGIC, u32 count, u32 0 and count times
   {u64 hash, u64 key}, one for each control section that names this code,
   then zeros. hash: FNV-1a (64 bits) of the control section's bytes the key
   is made of; key: the key of the original. */
#define O2N_PLACEHOLDER_MAGIC "O2NSHKEY"
#define O2N_PLACEHOLDER_HEAD 16u
#define O2N_PLACEHOLDER_ROW 16u

/* The key a placeholder at code (room bytes before the constants) has for
   the control section with this hash: 1 with *key set, 0 when there is no
   placeholder, -1 when it does not name that control section. */
static inline int o2n_placeholder_key(const uint8_t *code, uint32_t room, uint64_t hash,
                                      uint64_t *key)
{
    uint64_t magic, want;
    if (room < O2N_PLACEHOLDER_HEAD + O2N_PLACEHOLDER_ROW) {
        return 0;
    }
    __builtin_memcpy(&magic, code, 8);
    __builtin_memcpy(&want, O2N_PLACEHOLDER_MAGIC, 8);
    if (magic != want) {
        return 0;
    }
    uint32_t n;
    __builtin_memcpy(&n, code + 8, 4);
    for (uint32_t i = 0; i < n && i < (room - O2N_PLACEHOLDER_HEAD) / O2N_PLACEHOLDER_ROW; i++) {
        const uint8_t *row = code + O2N_PLACEHOLDER_HEAD + O2N_PLACEHOLDER_ROW * i;
        uint64_t h;
        __builtin_memcpy(&h, row, 8);
        if (h == hash) {
            __builtin_memcpy(key, row + 8, 8);
            return 1;
        }
    }
    return -1;
}

#define O2N_DKSH_MAGIC 0x48534B44u /* "DKSH" */
typedef struct {
    uint32_t magic;
    uint32_t header_size;
    uint32_t control_size;
    uint32_t code_size;
    uint32_t programs_offset;
    uint32_t program_count;
} O2nDkshHeader;
