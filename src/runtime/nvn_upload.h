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

/* The service thread owns the pending set. Keep it independent of dispatch
   scratch, in virtual order even when physical pages run backwards. */
#define O2N_UPLOAD_CAPACITY (2u * O2N_UPLOAD_BANK_RECORDS)

typedef struct {
    O2nUploadSpan back, view;
    uint64_t gpu;
} O2nUploadPending;

typedef struct {
    uint32_t count;
    bool exhausted;
    O2nUploadPending items[O2N_UPLOAD_CAPACITY];
} O2nUploadSet;

typedef enum {
    O2N_UPLOAD_NONE, O2N_UPLOAD_COMPLETE, O2N_UPLOAD_GAP, O2N_UPLOAD_STALE, O2N_UPLOAD_REMAP,
    O2N_UPLOAD_OWNER, O2N_UPLOAD_SHADER, O2N_UPLOAD_PROGRAM, O2N_UPLOAD_REASONS
} O2nUploadStatus;

static inline void o2n_upload_reset(O2nUploadSet *set)
{
    set->count = 0;
    set->exhausted = false;
}

static inline bool o2n_upload_conflict(const O2nUploadSet *set, O2nUploadPending write)
{
    for (uint32_t i = 0; i < set->count; i++) {
        const O2nUploadPending *p = &set->items[i];
        if ((write.back.slot == p->back.slot && write.back.serial != p->back.serial) ||
            (write.view.slot == p->view.slot && write.view.serial != p->view.serial) ||
            o2n_upload_overlap(write.back, p->back) || o2n_upload_overlap(write.view, p->view)) {
            return true;
        }
    }
    return false;
}

/* The caller checks every write (including fills and buffers) against
   earlier dispatches before inserting disjoint records from this batch. */
static inline bool o2n_upload_insert(O2nUploadSet *set, O2nUploadPending p, bool eligible)
{
    if (!eligible || set->exhausted || !p.gpu || !p.back.slot || !p.view.slot ||
        !p.view.length || p.view.length != p.back.length ||
        (p.gpu | p.view.length) & (O2N_UPLOAD_SECTORS - 1u)) {
        return false;
    }
    if (set->count == O2N_UPLOAD_CAPACITY) {
        set->count = 0;
        set->exhausted = true;
        return false;
    }
    uint32_t i = set->count++;
    while (i) {
        O2nUploadSpan prev = set->items[i - 1].view;
        if (prev.slot < p.view.slot || (prev.slot == p.view.slot && prev.offset <= p.view.offset)) {
            break;
        }
        set->items[i] = set->items[i - 1];
        i--;
    }
    set->items[i] = p;
    return true;
}

typedef O2nUploadStatus (*O2nUploadCheck)(const O2nUploadPending *, void *);

/* A miss leaves unrelated images intact. Remove the matching interval
   on either success or rejection, so no prefix survives a failed check. */
static inline O2nUploadStatus o2n_upload_take(O2nUploadSet *set, O2nUploadSpan image,
                                            O2nUploadCheck check, void *ctx, uint32_t *records)
{
    uint64_t end = image.offset;
    O2nUploadStatus status = O2N_UPLOAD_NONE;
    uint32_t out = 0;
    for (uint32_t i = 0; i < set->count; i++) {
        const O2nUploadPending *p = &set->items[i];
        if (p->view.slot == image.slot && p->view.serial != image.serial) {
            status = O2N_UPLOAD_STALE;
        } else if (!o2n_upload_overlap(p->view, image)) {
            if (out != i) {
                set->items[out] = *p;
            }
            out++;
        } else if (status == O2N_UPLOAD_NONE || status == O2N_UPLOAD_COMPLETE) {
            status = o2n_upload_extend(image, p->view, &end) ? check(p, ctx) : O2N_UPLOAD_GAP;
        }
    }
    *records = set->count - out;
    set->count = out;
    return status == O2N_UPLOAD_COMPLETE && end - image.offset != image.length ? O2N_UPLOAD_GAP : status;
}
