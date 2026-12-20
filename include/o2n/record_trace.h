#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Versioned main-module sites and register layout supplied only by a game
   profile. A node ends in {external:u64, count:u32, capacity:u32}. */
typedef struct {
    char build[33];
    uint32_t put, put_word, read, read_word, fault, fault_word;
    uint32_t index, dest, source, root, data, cursor, bytes, object;
    uint32_t table, node_sp, inline_bytes, stride, version;
    bool hold;
} O2nRecordTrace;

static inline bool o2n_record_matches(const O2nRecordTrace *t, const uint8_t *module_id,
                                      const uint8_t *image, uint64_t size)
{
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 16; ++i) {
        if (t->build[2 * i] != hex[module_id[i] >> 4] || t->build[2 * i + 1] != hex[module_id[i] & 15]) {
            return false;
        }
    }
    uint32_t sites[] = {t->put, t->read, t->fault};
    uint32_t words[] = {t->put_word, t->read_word, t->fault_word};
    for (unsigned i = 0; i < 3; i++) {
        uint64_t a = sites[i];
        if ((a & 3) || a + 4 > size) {
            return false;
        }
        for (unsigned j = 0; j < 4; j++) {
            if (image[a + j] != (uint8_t)(words[i] >> (8 * j))) {
                return false;
            }
        }
    }
    return true;
}

typedef bool (*O2nTraceRead)(uint64_t addr, void *out, uint32_t size);

typedef struct {
    uint64_t root, data, current, container, external, node;
    uint32_t count, index, num, capacity;
    bool valid, header, consistent;
} O2nRecordView;

/* Reconstruct the bounds observed by the loop independently of the header
   now in memory. The stack index and table pointer may be unavailable. */
static inline O2nRecordView o2n_record_view(const O2nRecordTrace *t, const uint64_t *r,
                                            O2nTraceRead read)
{
    O2nRecordView v = {.root = r[t->root], .data = r[t->data]};
    uint64_t off = r[t->cursor], bytes = r[t->bytes], sp = r[31];
    if (!v.data || !t->stride || bytes / t->stride > INT32_MAX || off >= bytes ||
        off % t->stride || bytes % t->stride || bytes > UINT64_MAX - v.data) {
        return v;
    }
    v.valid = true;
    v.current = v.data + off;
    v.count = (uint32_t)(bytes / t->stride);
    v.index = (uint32_t)(off / t->stride);
    uint64_t slot[2], table[2], header[2];
    if (sp > UINT64_MAX - t->node_sp || v.root > UINT64_MAX - t->table ||
        !read(sp + t->node_sp, slot, sizeof(slot)) || slot[0] > INT32_MAX ||
        !read(v.root + t->table, table, sizeof(table)) || !table[0] ||
        slot[0] >= (uint32_t)table[1]) {
        return v;
    }
    uint64_t span = (uint64_t)t->inline_bytes + 16;
    if (slot[0] + 1 > (UINT64_MAX - table[0]) / span) {
        return v;
    }
    v.node = slot[0];
    v.container = table[0] + span * v.node;
    if (!read(v.container + t->inline_bytes, header, sizeof(header))) {
        return v;
    }
    v.header = true;
    v.external = header[0];
    v.num = (uint32_t)header[1];
    v.capacity = (uint32_t)(header[1] >> 32);
    v.consistent = (v.external ? v.external : v.container) == v.data && v.num == v.count &&
                   v.capacity >= v.num && v.capacity <= INT32_MAX &&
                   (v.external || v.capacity <= t->inline_bytes / t->stride);
    return v;
}
