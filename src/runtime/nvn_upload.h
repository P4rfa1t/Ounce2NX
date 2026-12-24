#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_UPLOAD_BANK_RECORDS 2048u
#define O2N_UPLOAD_MAX_BYTES 4096u
#define O2N_UPLOAD_SECTORS 128u

typedef struct {
    uint64_t dst, src;
    uint32_t count, flags;
    uint64_t reserved;
} O2nUploadRecord;

/* A workgroup copies up to 256 units. Flag 0 selects 16-byte units with
   an optional word tail in bits 4–5. Flag 1 replaces the source with a fill. */
static inline uint32_t o2n_upload_bytes(const O2nUploadRecord *r)
{
    if (r->count > 256) {
        return 0;
    }
    if (r->flags & 1u) {
        return r->count * 16u + ((r->flags >> 2) & 12u);
    }
    return r->count * 4u;
}

static inline bool o2n_upload_tiled_copy(const O2nUploadRecord *r, uint32_t bytes)
{
    return bytes && bytes <= O2N_UPLOAD_MAX_BYTES && !(r->flags & 2u) &&
           r->src && !((r->src | r->dst | bytes) & (O2N_UPLOAD_SECTORS - 1u));
}

typedef struct {
    uint32_t slot, serial;
    uint64_t offset, length;
} O2nUploadSpan;

static inline bool o2n_upload_alias(uint64_t addr, uint64_t bytes, uint64_t base,
                                    uint64_t size, uint64_t *off)
{
    if (!base || addr < base || !bytes || bytes > size || addr - base > size - bytes) {
        return false;
    }
    *off = addr - base;
    return true;
}

static inline bool o2n_upload_overlap(O2nUploadSpan a, O2nUploadSpan b)
{
    return a.slot == b.slot && a.serial == b.serial &&
           a.offset < b.offset + b.length && b.offset < a.offset + a.length;
}

static inline bool o2n_upload_owner(O2nUploadSpan r, O2nUploadSpan image, bool tiled)
{
    return tiled && r.slot == image.slot && r.serial == image.serial &&
           r.length <= image.length && r.offset >= image.offset &&
           r.offset - image.offset <= image.length - r.length;
}

/* Walk records sorted by virtual texture offset. The caller must still
   verify that each record's current backing matches the recorded one. */
static inline bool o2n_upload_extend(O2nUploadSpan image, O2nUploadSpan record, uint64_t *end)
{
    if (record.offset != *end || !o2n_upload_owner(record, image, true)) {
        return false;
    }
    *end += record.length;
    return true;
}
