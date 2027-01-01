#pragma once

/*
 * A64 rewriter: makes Switch 2 module text executable on the Cortex-A57
 * (ARMv8.0-A).
 *
 * What changes, and why:
 *
 *   ret_pac  RETAA/RETAB -> RET; BRAA/BLRAA/... -> BR/BLR       in place
 *   nop      register forms of PAC, AUT and XPAC; STG (no writeback); SB -> NOP
 *   rcpc     LDAPR/LDAPRB/LDAPRH -> LDAR/LDARB/LDARH              in place
 *   lse      LD<op>/SWP/CAS (all sizes and orderings) -> LDXR/STXR stub;
 *            CASP (both sizes, all orderings) -> LDXP/STXP stub. With
 *            spin_entry a CAS that fails counts its try (o2n/spinsleep.h)
 *   svc      SVC #imm -> stub that calls the runtime's SVC gate
 *   tick     MRS CNTPCT_EL0/CNTVCT_EL0 -> stub that rescales the counter
 *            (Switch 2 SDKs convert ticks at 31.25 MHz; the Switch 1
 *            counter runs at 19.2 MHz)
 *   pacga    generic PAC -> QARMA5 stub, or NOP for an XZR destination
 *   simd     UDOT, SDOT and half precision FNEG -> SIMD stubs
 *
 * HINT-space instructions (PACIASP, PACIBSP, AUTIASP, AUTIBSP, PACIAZ, ...,
 * XPACLRI, BTI) already execute as NOP on ARMv8.0 and are left untouched.
 *
 * In-place rewrites keep the instruction size. Stubs live in a patch area
 * within B range (+-128 MiB) of every site: the site becomes `b stub`, and
 * the stub ends with `b site+4`. Stubs preserve every live register and the
 * condition flags except the instruction's architectural outputs.
 *
 * Any other ARMv8.1+ encoding the rewriter recognises but cannot translate is
 * counted as unsupported; the caller must refuse to run such a module.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    O2N_SITE_RET_PAC = 0,
    O2N_SITE_NOP,
    O2N_SITE_RCPC,
    O2N_SITE_LSE,
    O2N_SITE_SVC,
    O2N_SITE_TICK,
    O2N_SITE_PACGA,
    O2N_SITE_SIMD,
    O2N_SITE_KINDS,
} O2nSiteKind;

#define O2N_SITE_NONE (-1)
#define O2N_SITE_UNSUPPORTED (-2)

typedef struct {
    bool scale_ticks;    /* rewrite counter reads (Switch 2 modules) */
    uint64_t gate_entry; /* absolute address of o2n_svc_trampoline */
    uint64_t pacga_entry; /* absolute address of o2n_pacga_trampoline */
    uint64_t spin_entry; /* absolute address of o2n_spin_entry: CAS stubs count
                            the tries that fail the same way; 0: they do not */
    uint64_t spin_count; /* for o2n_rewrite_emit: where o2n_rewrite_spin_count
                            put the counter. o2n_rewrite_apply makes its own */
    /* Late text changes invalidate proofs across those word indices. */
    const uint32_t *boundaries;
    size_t boundary_count;
    bool disable_liveness;
} O2nRewriteOptions;

typedef struct {
    uint32_t sites[O2N_SITE_KINDS];
    uint32_t cas; /* the CAS sites among the LSE ones */
    uint32_t unsupported;
    uint32_t first_unsupported_off; /* byte offset into text */
    uint32_t first_unsupported_insn;
    uint64_t patch_words; /* pass 1: upper bound; pass 2: used */
    uint32_t save_free_stubs, total_stubs; /* emission only */
    uint8_t svc_seen[0x100 / 8];
} O2nRewriteStats;

typedef struct O2nRewriteTarget {
    uint32_t *text;      /* writable view of the module text */
    size_t text_words;
    uint64_t text_addr;  /* runtime address of text[0] */
    uint32_t *patch;     /* writable view of the patch area */
    size_t patch_cap;    /* words */
    size_t patch_used;   /* words; advanced by o2n_rewrite_apply */
    uint64_t patch_addr; /* runtime address of patch[0] */
    /* A game larger than a branch reaches has more patch areas (o2n/layout.h):
       the next one (its text fields are not used), or NULL. */
    struct O2nRewriteTarget *next;
    uint64_t spin_count; /* the module's counter in this area (o2n_rewrite_apply) */
} O2nRewriteTarget;

/* The patch area for a change to the word at `site`: the first of t's all of
 * which it reaches. t itself when it is the only one or none does; the branch
 * then says so. */
static inline O2nRewriteTarget *o2n_rewrite_area(O2nRewriteTarget *t, uint64_t site)
{
    const uint64_t far = 128ull << 20;
    for (O2nRewriteTarget *a = t->next ? t : NULL; a; a = a->next) {
        const uint64_t end = a->patch_addr + a->patch_cap * 4;
        if (site < a->patch_addr ? end - site <= far : site + 4 - a->patch_addr < far) {
            return a;
        }
    }
    return t;
}

/* First access is a full write (W or X), within a straight-line suffix. */
uint32_t o2n_rewrite_dead_regs(const uint32_t *next, size_t words);

/* Classifies one instruction: an O2nSiteKind, O2N_SITE_NONE or
 * O2N_SITE_UNSUPPORTED. */
int o2n_rewrite_classify(uint32_t insn, const O2nRewriteOptions *opt);

/* Upper bound of patch words one site needs (0 for in-place rewrites). */
size_t o2n_rewrite_stub_words(uint32_t insn, const O2nRewriteOptions *opt);

/* Add one classified site to the sizing pass. */
void o2n_rewrite_spin_budget(O2nRewriteStats *st, const O2nRewriteOptions *opt);
void o2n_rewrite_account(O2nRewriteStats *st, uint32_t insn, int kind,
                         const O2nRewriteOptions *opt);

/* Optional collector for boot. Returning false stops collection, never scanning. */
typedef bool (*O2nCollectSite)(void *ctx, size_t word, unsigned kind);
void o2n_rewrite_collect(const uint32_t *text, size_t words, const O2nRewriteOptions *opt,
                         O2nRewriteStats *st, O2nCollectSite collect, void *ctx);

/* Boot scans two page ranges on workers and one on the calling thread.
   On failure all started workers have exited before the caller retries. */
typedef void (*O2nScanWorker)(void *);
bool o2n_scan_workers(O2nScanWorker scan, void *jobs[3]);

#define O2N_SITE_SHIFT 28
#define O2N_SITE_MASK ((1u << O2N_SITE_SHIFT) - 1)

/* Only for a validated plan over the same unmodified text. */
int o2n_rewrite_planned(O2nRewriteTarget *t, const O2nRewriteOptions *opt, O2nRewriteStats *st,
                         const uint32_t *sites, size_t count, char *err, size_t errsz);

/* Private prefix only. Sites are in increasing text order, as in the plan.
 * Without a plan, count is text_words. No partition metadata is serialized. */
int o2n_rewrite_partitioned(O2nRewriteTarget *t, const O2nRewriteOptions *opt,
                            O2nRewriteStats *st, const uint32_t *sites, size_t count,
                            char *err, size_t errsz);

/* Pass 1: counts sites and patch words. Does not write. */
void o2n_rewrite_scan(const uint32_t *text, size_t words, const O2nRewriteOptions *opt,
                      O2nRewriteStats *st);

/* Pass 2: rewrites text in place and appends stubs to the patch area.
 * Fails without a partial result being usable: on error the caller discards
 * the image. */
int o2n_rewrite_apply(O2nRewriteTarget *t, const O2nRewriteOptions *opt, O2nRewriteStats *st,
                      char *err, size_t errsz);

/* Emits the stub for one site at stub_addr. Returns the entry offset (words)
 * of the stub's first instruction, or -1. *used receives the words written.
 * Exposed for tests. */
long o2n_rewrite_emit(uint32_t insn, uint64_t site_addr, uint64_t stub_addr,
                      const O2nRewriteOptions *opt, uint32_t *out, size_t cap, size_t *used);

/* Writes the counter the CAS stubs of one module call (at most
 * O2N_REWRITE_SPIN_WORDS words) at addr, for opt->spin_entry. Returns its
 * address for opt->spin_count, or 0 if it does not fit. Exposed for tests. */
#define O2N_REWRITE_SPIN_WORDS 25u
uint64_t o2n_rewrite_spin_count(uint64_t addr, const O2nRewriteOptions *opt, uint32_t *out,
                                size_t cap, size_t *used);

/* In-place replacement for RET_PAC / NOP / RCPC and discarded PACGA sites. */
uint32_t o2n_rewrite_inplace(uint32_t insn);

const char *o2n_site_kind_name(int kind);
