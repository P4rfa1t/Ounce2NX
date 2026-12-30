/* Lazy heap spill. The physical owner serializes file slot allocation and
   writer publication. A fault or drop takes only its own record via BUSY. */
#include "o2n/zram.h"
#include "o2n/util.h"
#include "o2n/ztail.h"

#define HEAP_LOOK_SECONDS 15u
#define HEAP_SCAN_LIMIT 1024u

static void reap(O2nZramCard *c)
{
    O2nHeapCard *h = &c->heap;
    for (uint32_t i = 0; i < O2N_CARDLOG_WORDS(c->capacity); i++) {
        uint64_t bits = __atomic_exchange_n(&h->retired[i], 0, __ATOMIC_ACQ_REL);
        while (bits) {
            uint32_t slot = i * 64 + (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1;
            /* A request can arrive after begin's idle check. Its slot stays
               allocated through I/O, even if the fault has been cancelled. */
            bool pending = false;
            for (unsigned j = 0; j < O2N_HEAP_STAGES; ++j) {
                pending |= __atomic_load_n(&h->reads[j].state, __ATOMIC_ACQUIRE) == slot + 1;
            }
            if (pending) {
                __atomic_fetch_or(&h->retired[i], 1ull << (slot % 64), __ATOMIC_RELEASE);
                continue;
            }
            o2n_heap_card_clear(c, O2N_HEAP_CARD_BASE + slot);
            o2n_card_free_record(c, slot, h->bytes[slot]);
            __atomic_sub_fetch(&c->card_bytes, h->bytes[slot], __ATOMIC_RELAXED);
            h->bytes[slot] = 0;
        }
    }
}

void o2n_heap_card_clear(O2nZramCard *c, uint32_t rec)
{
    uint32_t ready = O2N_HEAP_READY | (rec - O2N_HEAP_CARD_BASE + 1);
    for (unsigned i = 0; i < O2N_HEAP_STAGES; ++i) {
        O2nHeapRead *r = &c->heap.reads[i];
        uint32_t state = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
        if ((state & ~O2N_HEAP_HELD) == ready &&
            __atomic_compare_exchange_n(&r->state, &state, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            o2n_card_result(c);
            return;
        }
    }
}

/* The reader owns a requested slot until it publishes the result. A drop
   can retire it meanwhile, but allocation waits for the request to clear. */
void o2n_heap_card_retire(O2nZramCard *c, uint32_t rec)
{
    O2nHeapCard *h = &c->heap;
    if (!o2n_heap_card_record(rec)) {
        for (unsigned i = 0; i < O2N_HEAP_BATCH; i++) {
            uint32_t expected = rec;
            __atomic_compare_exchange_n(&h->writing[i], &expected, 0, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        }
        return;
    }
    uint32_t slot = rec - O2N_HEAP_CARD_BASE;
    o2n_heap_card_clear(c, rec);
    __atomic_fetch_or(&h->retired[slot / 64], 1ull << (slot % 64), __ATOMIC_RELEASE);
}

/* Only the BUSY record's owner may consume the cache. Never block a game
   thread here. The aside path waits for result_seq outside the exception. */
const uint8_t *o2n_heap_card_fetch(O2nZramCard *c, uint32_t rec)
{
    uint32_t id = rec - O2N_HEAP_CARD_BASE + 1;
    if (!c || !o2n_heap_card_record(rec) || id > c->capacity) {
        return NULL;
    }
    O2nHeapCard *h = &c->heap;
    O2nHeapRead *choice = NULL;
    uint32_t expected = 0;
    uint64_t now = c->read_clock ? c->read_clock() : 0;
    uint64_t oldest = 0;
    for (unsigned i = 0; i < O2N_HEAP_STAGES; ++i) {
        O2nHeapRead *r = &h->reads[i];
        uint32_t state = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
        if ((state & ~(O2N_HEAP_READY | O2N_HEAP_HELD)) == id) {
            if (state == (id | O2N_HEAP_READY) &&
                __atomic_compare_exchange_n(&r->state, &state, state | O2N_HEAP_HELD, false,
                                             __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                __atomic_add_fetch(&h->read_hits, 1, __ATOMIC_RELAXED);
                return r->data;
            }
            return NULL;
        }
        if (!state && (!choice || expected)) {
            choice = r;
            expected = 0;
        } else if ((!choice || expected) && (state & O2N_HEAP_READY) && !(state & O2N_HEAP_HELD)) {
            /* Allow 20 ms for an immediate map retry at 19.2 MHz. A new
               result may have been published since the clock sample. */
            uint64_t age = now - __atomic_load_n(&r->ready_at, __ATOMIC_RELAXED);
            if ((!c->read_clock || (age >= 384000 && age < (1ull << 63))) && (!choice || age > oldest)) {
                choice = r;
                expected = state;
                oldest = age;
            }
        }
    }
    bool evict = expected != 0;
    if (choice && __atomic_compare_exchange_n(&choice->state, &expected, id | O2N_HEAP_HELD,
                                               false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        if (evict) {
            __atomic_add_fetch(&h->read_evictions, 1, __ATOMIC_RELAXED);
        }
        choice->queued_at = now;
        __atomic_store_n(&choice->state, id, __ATOMIC_RELEASE);
        o2n_card_signal(c, &c->work_seq);
    }
    return NULL;
}

/* Drop the short consumer lease before releasing the BUSY heap record. */
void o2n_heap_card_put(O2nZramCard *c, uint32_t rec)
{
    uint32_t ready = O2N_HEAP_READY | (rec - O2N_HEAP_CARD_BASE + 1);
    for (unsigned i = 0; i < O2N_HEAP_STAGES; ++i) {
        uint32_t held = ready | O2N_HEAP_HELD;
        if (__atomic_compare_exchange_n(&c->heap.reads[i].state, &held, ready, false,
                                         __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            return;
        }
    }
}

/* One reader, under the physical owner. Physical IDs start at one, so an
   ID of zero identifies a heap read. Both demand classes precede prefetch. */
bool o2n_card_read_next(O2nZram *z, O2nCardRead *r, uint32_t ahead, bool *heap_turn)
{
    O2nZramCard *c = z->card;
    uint32_t id = o2n_heap_card_pending(c);
    if ((!id || !*heap_turn) && o2n_card_read_begin(z, r, id ? 0 : ahead)) {
        *heap_turn = true;
        return true;
    }
    if (!id || id > c->capacity) {
        return false;
    }
    for (unsigned i = 0; i < O2N_HEAP_STAGES; ++i) {
        O2nHeapRead *entry = &c->heap.reads[i];
        if (__atomic_load_n(&entry->state, __ATOMIC_ACQUIRE) == id) {
            uint32_t slot = id - 1;
            *r = (O2nCardRead){.slot = slot, .bytes = c->heap.bytes[slot], .demand = true,
                               .crc = c->crc_or_next[slot], .queued_at = entry->queued_at};
            *heap_turn = false;
            __atomic_store_n(&c->heap.next_read, (i + 1) % O2N_HEAP_STAGES, __ATOMIC_RELAXED);
            return true;
        }
    }
    return false;
}

/* Complete the exact request selected before releasing the physical owner.
   Other faults may have populated earlier entries while the reader did I/O. */
void o2n_heap_card_read_done(O2nZramCard *c, uint32_t id, bool ok)
{
    O2nHeapCard *h = &c->heap;
    if (!id || id > c->capacity) {
        return;
    }
    uint32_t slot = id - 1;
    for (unsigned i = 0; i < O2N_HEAP_STAGES; ++i) {
        O2nHeapRead *r = &h->reads[i];
        if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != id) {
            continue;
        }
        uint32_t state = 0;
        if (!ok || !h->bytes[slot] || h->bytes[slot] > sizeof(r->data)) {
            c->disabled = true;
            __atomic_add_fetch(&c->card_io_errors, 1, __ATOMIC_RELAXED);
        } else {
            o2n_memcpy(r->data, c->input, h->bytes[slot]);
            __atomic_store_n(&r->ready_at, c->read_clock ? c->read_clock() : 0, __ATOMIC_RELAXED);
            state = id | O2N_HEAP_READY;
        }
        __atomic_store_n(&r->state, state, __ATOMIC_RELEASE);
        if (__atomic_load_n(&h->retired[slot / 64], __ATOMIC_ACQUIRE) & (1ull << (slot % 64))) {
            o2n_heap_card_clear(c, O2N_HEAP_CARD_BASE + slot);
        }
        o2n_card_result(c);
        return;
    }
}

/* One bounded slice per tick. A full traversal counts as one look. Reset
   age on every restore/drop, including a restore between two looks. */
bool o2n_heap_card_begin_mode(O2nZramCard *c, uint32_t now, bool emergency)
{
    O2nHeapCard *h = &c->heap;
    if (!__atomic_load_n(&h->age, __ATOMIC_ACQUIRE) || !c->log.nslots ||
        c->write_count) {
        return false;
    }
    reap(c);
    bool early = (int32_t)(now - h->next_scan) < 0;
    bool rescue = emergency && h->restore_rescue;
    uint32_t ceiling = c->capacity * (emergency ? 7 : 3) / (emergency ? 8 : 4);
    if (emergency) {
        __atomic_add_fetch(&h->emergency_scans, 1, __ATOMIC_RELAXED);
    }
    if (o2n_card_pending(c) || c->disabled || c->log.taken + c->raw_pending >= ceiling ||
        h->written >= O2N_HEAP_WRITE_LIMIT || (early && !emergency)) {
        if (emergency) {
            __atomic_add_fetch(&h->emergency_blocked, 1, __ATOMIC_RELAXED);
            if (c->log.taken + c->raw_pending >= ceiling) {
                __atomic_add_fetch(&h->emergency_full, 1, __ATOMIC_RELAXED);
            }
            if (h->written >= O2N_HEAP_WRITE_LIMIT) {
                __atomic_add_fetch(&h->emergency_budget, 1, __ATOMIC_RELAXED);
            }
        }
        return false;
    }
    if (emergency && h->cursor == h->count) {
        h->cursor = 0;
    }
    uint64_t queued_bytes = 0;
    for (unsigned i = 0; i < HEAP_SCAN_LIMIT && h->cursor < h->count; i++) {
        uint32_t idx = h->cursor++;
        uint32_t rec = __atomic_load_n(&h->records[idx], __ATOMIC_ACQUIRE);
        bool shared = o2n_ztail_record(rec);
        if (!rec || (!shared && rec > h->pages) ||
            !__atomic_compare_exchange_n(&h->records[idx], &rec, O2N_ZREC_BUSY, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            continue;
        }
        bool was = (__atomic_load_n(&h->was[idx / 64], __ATOMIC_RELAXED) >> (idx % 64)) & 1;
        uint8_t age = h->age[idx];
        if (age < 5 && !early) {
            h->age[idx] = ++age;
        }
        /* Only ordinary CPU copies share pages. Pool tags index private records. */
        const uint8_t *store = (const uint8_t *)(uintptr_t)h->store;
        O2nZcopy v;
        if ((shared || !h->pool_tags || !h->pool_tags[rec - 1]) &&
            !o2n_card_pending(c) && o2n_zcopy_view(&v, store, h->pages, rec) &&
            (rescue ? v.pages >= 3u : age >= (was ? 5u : 2u))) {
            uint32_t bytes = v.bytes, slot;
            if (bytes <= O2N_ZRAM_LIMIT && bytes <= c->slot_bytes &&
                queued_bytes <= O2N_HEAP_WRITE_LIMIT - h->written &&
                bytes <= O2N_HEAP_WRITE_LIMIT - h->written - queued_bytes &&
                o2n_card_take_record(c, bytes, &slot)) {
                unsigned n = c->write_count;
                o2n_zcopy_read(&v, store, c->buffer + n * c->slot_bytes);
                c->writes[n] = (O2nCardWrite){.slot = slot, .bytes = bytes};
                h->write_active = true;
                h->write_emergency = emergency;
                if (emergency) {
                    __atomic_add_fetch(&h->emergency_queued, 1, __ATOMIC_RELAXED);
                }
                h->write_idx[n] = idx;
                __atomic_store_n(&h->writing[n], rec, __ATOMIC_RELEASE);
                c->write_count = n + 1;
                queued_bytes += bytes;
            }
        }
        __atomic_store_n(&h->records[idx], rec, __ATOMIC_RELEASE);
        if (c->write_count && (c->write_count == O2N_HEAP_BATCH || o2n_card_pending(c) ||
                               c->log.taken + c->raw_pending >= ceiling)) {
            return true;
        }
    }
    if (c->write_count) {
        return true;
    }
    if (h->cursor == h->count) {
        h->cursor = 0;
        if (emergency) {
            __atomic_add_fetch(&h->emergency_empty, 1, __ATOMIC_RELAXED);
        }
        if (!early) {
            h->next_scan = now + HEAP_LOOK_SECONDS;
        }
    }
    return c->write_count != 0;
}

uint64_t o2n_heap_card_finish(O2nZramCard *c, bool durable)
{
    O2nHeapCard *h = &c->heap;
    unsigned count = c->write_count;
    uint64_t total = 0;
    c->write_count = 0;
    h->write_active = false;
    if (!durable) {
        c->disabled = true;
        __atomic_add_fetch(&c->card_io_errors, 1, __ATOMIC_RELAXED);
    }
    for (unsigned i = 0; i < count; i++) {
        O2nCardWrite *w = &c->writes[i];
        uint32_t rec = __atomic_load_n(&h->writing[i], __ATOMIC_ACQUIRE);
        uint32_t *record = &h->records[h->write_idx[i]];
        if (durable) {
            h->written += w->bytes;
        }
        if (durable && !c->disabled && rec &&
            __atomic_compare_exchange_n(record, &rec, O2N_ZREC_BUSY, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            /* The same RAM page can have been freed and reused during I/O. */
            if (__atomic_exchange_n(&h->writing[i], 0, __ATOMIC_ACQ_REL) == rec) {
                h->bytes[w->slot] = w->bytes;
                c->crc_or_next[w->slot] = w->crc;
                uint64_t saved = h->release(rec);
                total += saved;
                __atomic_add_fetch(&h->saved, saved, __ATOMIC_RELAXED);
                __atomic_add_fetch(&h->spilled, 1, __ATOMIC_RELAXED);
                if (h->write_emergency) {
                    __atomic_add_fetch(&h->emergency_spilled, 1, __ATOMIC_RELAXED);
                }
                __atomic_add_fetch(&c->card_bytes, w->bytes, __ATOMIC_RELAXED);
                __atomic_store_n(record, O2N_HEAP_CARD_BASE + w->slot, __ATOMIC_RELEASE);
                continue;
            }
            __atomic_store_n(record, rec, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&h->writing[i], 0, __ATOMIC_RELEASE);
        o2n_card_free_record(c, w->slot, w->bytes);
    }
    return total;
}
