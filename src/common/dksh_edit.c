/* Changes to a DKSH shader module before the runtime loads it
   (o2n/dksh_edit.h). */

#include "o2n/dksh_edit.h"

#include <string.h>

#include "o2n/nvn_pack.h"

bool o2n_dksh_drop_depth(uint8_t *ctl, uint32_t ctl_size, uint8_t *code, uint32_t code_size)
{
    O2nDkshHeader dh;
    if (ctl_size < sizeof(dh)) {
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
