/* Changes to a DKSH shader module before the runtime loads it
   (o2n/dksh_edit.h). */

#include "o2n/dksh_edit.h"

#include <string.h>

#include "o2n/nvn_pack.h"

bool o2n_dksh_graphics_may_store(const uint8_t *module, uint32_t size)
{
    O2nDkshHeader dh;
    if (!module || size < sizeof(dh)) {
        return true;
    }
    memcpy(&dh, module, sizeof(dh));
    uint32_t ph[5]; /* type, entrypoint, num_gprs, constbuf1 offset and size */
    if (dh.magic != O2N_DKSH_MAGIC || dh.header_size != sizeof(dh) || dh.program_count != 1 ||
        dh.programs_offset < sizeof(dh) ||
        (uint64_t)dh.programs_offset + sizeof(ph) > dh.control_size ||
        (uint64_t)dh.control_size + dh.code_size > size) {
        return true;
    }
    memcpy(ph, module + dh.programs_offset, sizeof(ph));
    /* UAM stores an 0x50-byte graphics header at entrypoint, followed by
       aligned Maxwell bundles. The optional constant data follows the code. */
    const uint32_t start = 0x80, bundle = 32;
    uint32_t end = ph[4] ? ph[3] : dh.code_size;
    if (ph[0] >= 5 || ph[1] != start - 0x50 || end < start + bundle || end % bundle ||
        (uint64_t)end + ph[4] > dh.code_size) {
        return true;
    }

    const uint8_t *code = module + dh.control_size;
    for (uint32_t at = start; at < end; at += bundle) {
        /* Slot zero is scheduling data. Inspect all three instructions,
           including subroutines after the main program's EXIT. */
        for (uint32_t slot = 8; slot < bundle; slot += 8) {
            uint32_t op;
            memcpy(&op, code + at + slot + 4, sizeof(op));
            if ((op & 0xe0000000) == 0xa0000000 || /* ST (generic address) */
                (op & 0xfff80000) == 0xeed80000 || /* STG */
                (op & 0xff000000) == 0xed000000 || /* ATOM */
                (op & 0xfff00000) == 0xeef00000 || /* ATOM.CAS */
                (op & 0xfff80000) == 0xebf80000) { /* RED */
                return true;
            }
            switch (op & 0xffe00000) {
            case 0xeb200000: /* SUST */
            case 0xeb400000: /* SURED */
            case 0xea600000: /* SUATOM */
            case 0xeac00000: /* SUATOM.CAS */
            case 0xea000000: /* SUATOM.D, bit 53 belongs to the handle */
            case 0xea200000:
            case 0xea800000: /* SUATOM.D.CAS */
            case 0xeaa00000:
                return true;
            }
        }
    }
    return false;
}

bool o2n_dksh_drop_depth(uint8_t *ctl, uint32_t ctl_size, uint8_t *code, uint32_t code_size)
{
    O2nDkshHeader dh;
    if (!ctl || !code || ctl_size < sizeof(dh)) {
        return false;
    }
    memcpy(&dh, ctl, sizeof(dh));
    if (dh.magic != O2N_DKSH_MAGIC || dh.program_count != 1 || dh.control_size > ctl_size ||
        dh.code_size > code_size || (uint64_t)dh.programs_offset + 64 > dh.control_size) {
        return false;
    }
    uint8_t *ph = ctl + dh.programs_offset;
    uint32_t type, entry, d8, sph[20];
    uint16_t zcull;
    memcpy(&type, ph, 4);
    memcpy(&entry, ph + 4, 4);
    memcpy(&d8, ph + 44, 4);
    memcpy(&zcull, ph + 48, 2);
    if (type != 1 || (uint64_t)entry + sizeof(sph) > dh.code_size) {
        return false;
    }
    memcpy(sph, code + entry, sizeof(sph));
    /* sph_type 2 (a pixel shader), the depth output bit, and the two
       parameters as uam sets them for a depth write. */
    if ((sph[0] & 31) != 2 || !(sph[19] & 2) || zcull != 0x11 || d8 != 0x087F6080u) {
        return false;
    }
    uint32_t targets = 0;
    for (uint32_t i = 0; i < 8; i++) {
        targets += (sph[18] >> (4 * i) & 15) != 0;
    }
    sph[19] &= ~2u;
    zcull = 0;
    d8 = targets >= 3 ? 0x20806080u : 0x087F6080u;
    memcpy(code + entry, sph, sizeof(sph));
    memcpy(ph + 44, &d8, 4);
    memcpy(ph + 48, &zcull, 2);
    return true;
}

bool o2n_dksh_set_subtiling(uint8_t *ctl, uint32_t ctl_size, uint32_t value)
{
    O2nDkshHeader dh;
    if (ctl_size < sizeof(dh)) {
        return false;
    }
    memcpy(&dh, ctl, sizeof(dh));
    if (dh.magic != O2N_DKSH_MAGIC || dh.program_count != 1 || dh.control_size > ctl_size ||
        (uint64_t)dh.programs_offset + 64 > dh.control_size) {
        return false;
    }
    uint8_t *ph = ctl + dh.programs_offset;
    uint32_t type;
    memcpy(&type, ph, 4);
    if (type != 1) {
        return false;
    }
    memcpy(ph + 44, &value, 4);
    return true;
}
