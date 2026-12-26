#include "o2n/nvn_vmap.h"

#include <deko3d.h>

#include "o2n/nvn_abi.h"
#include "o2n/nvn_fmt.h"

/* GPU page kinds (libnx nvidia/types.h NvKind; the same values here so this
   file needs no libnx). */
#define KIND_PITCH 0x00u
#define KIND_Z16 0x01u
#define KIND_S8 0x2au
#define KIND_Z24S8 0x46u
#define KIND_ZF32 0x7bu
#define KIND_ZF32_X24S8 0xc3u
#define KIND_GENERIC_16BX2 0xfeu

uint32_t o2n_vmap_check(int64_t voff, uint64_t size, uint64_t vsize, bool has_phys, int64_t poff,
                        uint64_t psize)
{
    if (voff < 0 || !size || (uint64_t)voff > vsize || size > vsize - (uint64_t)voff) {
        return O2N_VMAP_RANGE;
    }
    if (has_phys && (poff < 0 || (uint64_t)poff > psize || size > psize - (uint64_t)poff)) {
        return O2N_VMAP_RANGE;
    }
    if (((uint64_t)voff | size | (has_phys ? (uint64_t)poff : 0)) & (O2N_VMAP_PAGE - 1)) {
        return O2N_VMAP_ALIGN;
    }
    return O2N_VMAP_OK;
}

const char *o2n_vmap_why(uint32_t rc)
{
    switch (rc) {
    case O2N_VMAP_OK:
        return "ok";
    case O2N_VMAP_RANGE:
        return "outside the virtual or the physical pool, or empty";
    case O2N_VMAP_ALIGN:
        return "not whole 64 KiB pages (smaller pages are not mapped on the Switch 1 backend)";
    default:
        return "unknown";
    }
}

bool o2n_vmap_overlaps(const O2nVmapRun *r, uint64_t lo, uint64_t hi)
{
    return lo < hi && r->size && r->voff < hi && lo < r->voff + r->size;
}

uint32_t o2n_vmap_cut(const O2nVmapRun *r, uint64_t lo, uint64_t hi, O2nVmapRun out[2])
{
    if (!o2n_vmap_overlaps(r, lo, hi)) {
        out[0] = *r;
        return 1;
    }
    uint32_t n = 0;
    uint64_t end = r->voff + r->size;
    if (r->voff < lo) {
        out[n] = *r;
        out[n].size = lo - r->voff;
        n++;
    }
    if (end > hi) {
        out[n] = *r;
        out[n].voff = hi;
        out[n].poff = r->poff + (hi - r->voff);
        out[n].size = end - hi;
        n++;
    }
    return n;
}

uint32_t o2n_cpuaddr_in_pool(uint64_t a, uint64_t n, uint64_t cpu, uint64_t size, uint64_t *off)
{
    if (!cpu || !size || a < cpu || a - cpu >= size) {
        return O2N_CPUADDR_OUT;
    }
    *off = a - cpu;
    return (n ? n : 1) <= size - *off ? O2N_CPUADDR_IN : O2N_CPUADDR_CROSS;
}

uint64_t o2n_copy_extent(int32_t width, int32_t height, int32_t depth, uint32_t bw, uint32_t bh,
                         uint32_t bpb, int64_t row, int64_t image)
{
    if (width <= 0 || height <= 0 || !bpb || !bw || !bh) {
        return 0;
    }
    uint64_t line = ((uint64_t)width + bw - 1) / bw * bpb;
    uint64_t rows = ((uint64_t)height + bh - 1) / bh;
    uint64_t r = row > 0 ? (uint64_t)row : line;
    if (r > UINT32_MAX || image > UINT32_MAX || row < 0 || image < 0 || depth < 0) {
        return 0;
    }
    uint64_t im = image > 0 ? (uint64_t)image : r * rows;
    uint64_t d = depth > 0 ? (uint64_t)depth : 1;
    uint64_t plane = (rows - 1) * r + line;
    return d - 1 > (UINT64_MAX - plane) / im ? 0 : (d - 1) * im + plane;
}

/* The newer GPUs' page kinds (NVIDIA's Turing MMU header dev_mmu.h,
   NV_MMU_PTE_KIND_*), as the Switch 2 driver's storage classes carry them. */
#define NKIND_PITCH 0x00u
#define NKIND_Z16 0x01u
#define NKIND_S8 0x02u
#define NKIND_S8Z24 0x03u
#define NKIND_ZF32_X24S8 0x04u
#define NKIND_Z24S8 0x05u
#define NKIND_GENERIC 0x06u
#define NKIND_GENERIC_C 0x08u      /* compressible */
#define NKIND_GENERIC_C_NOPLC 0x09u /* compressible, post-L2 compression off */
#define NKIND_S8_C 0x0au
#define NKIND_Z16_C 0x0bu
#define NKIND_S8Z24_C 0x0cu
#define NKIND_ZF32_X24S8_C 0x0du
#define NKIND_Z24S8_C 0x0eu

static uint32_t dk_image(uint32_t nvn_format)
{
    const O2nNvnFormat *f = o2n_nvn_format(nvn_format);
    return f ? f->image : 0;
}

static bool linear(uint32_t tex_flags, uint32_t target)
{
    return target == NVN_TARGET_BUFFER || (tex_flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET));
}

uint32_t o2n_nvn_storage_class(uint32_t nvn_format, uint32_t tex_flags, uint32_t target)
{
    if (linear(tex_flags, target)) {
        return O2N_NVN_CLASS_DEFAULT;
    }
    switch (dk_image(nvn_format)) {
    case DkImageFormat_S8:
        return O2N_NVN_CLASS_DEFAULT | NKIND_S8;
    case DkImageFormat_Z16:
        return O2N_NVN_CLASS_DEFAULT | NKIND_Z16;
    case DkImageFormat_Z24X8:
    case DkImageFormat_Z24S8:
        return O2N_NVN_CLASS_DEFAULT | NKIND_Z24S8;
    case DkImageFormat_ZF32_X24S8:
        return O2N_NVN_CLASS_DEFAULT | NKIND_ZF32_X24S8;
    default: /* colour, and ZF32 (generic memory on the newer GPUs) */
        return O2N_NVN_CLASS_DEFAULT;
    }
}

uint32_t o2n_nvn_raw_storage_class(uint32_t nvn_format, uint32_t tex_flags)
{
    if (tex_flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET)) {
        return 1;
    }
    switch (nvn_format) {
    case 0x00: /* none */
        return 0;
    case 0x31: /* STENCIL8 */
    case 0x32: /* DEPTH16 */
        return 3;
    case 0x33: /* DEPTH24 */
    case 0x35: /* DEPTH24_STENCIL8 */
        return 4;
    case 0x36: /* DEPTH32F_STENCIL8 */
        return 5;
    default:
        return 2;
    }
}

uint32_t o2n_vmap_kind(int32_t storage_class, bool *known)
{
    uint32_t c = (uint32_t)storage_class;
    *known = (c & ~0x2ffu) == O2N_NVN_CLASS_DEFAULT;
    if (!*known) {
        return KIND_GENERIC_16BX2;
    }
    switch (c & 0xffu) {
    case NKIND_PITCH: /* the default kind (0x100 alone), or pitch: the same class */
    case NKIND_GENERIC:
    case NKIND_GENERIC_C:
    case NKIND_GENERIC_C_NOPLC:
        return KIND_GENERIC_16BX2;
    case NKIND_Z16:
    case NKIND_Z16_C:
        return KIND_Z16;
    case NKIND_S8:
    case NKIND_S8_C:
        return KIND_S8;
    case NKIND_S8Z24:
    case NKIND_S8Z24_C:
    case NKIND_Z24S8:
    case NKIND_Z24S8_C:
        return KIND_Z24S8; /* deko3d's kind for both 24-bit depth formats */
    case NKIND_ZF32_X24S8:
    case NKIND_ZF32_X24S8_C:
        return KIND_ZF32_X24S8;
    default:
        *known = false;
        return KIND_GENERIC_16BX2;
    }
}

uint32_t o2n_nvn_dk_kind(uint32_t nvn_format, uint32_t tex_flags, uint32_t target)
{
    if (linear(tex_flags, target)) {
        return KIND_PITCH;
    }
    switch (dk_image(nvn_format)) {
    case DkImageFormat_S8:
        return KIND_S8;
    case DkImageFormat_Z16:
        return KIND_Z16;
    case DkImageFormat_Z24X8:
    case DkImageFormat_Z24S8:
        return KIND_Z24S8;
    case DkImageFormat_ZF32:
        return KIND_ZF32;
    case DkImageFormat_ZF32_X24S8:
        return KIND_ZF32_X24S8;
    default:
        return KIND_GENERIC_16BX2;
    }
}
