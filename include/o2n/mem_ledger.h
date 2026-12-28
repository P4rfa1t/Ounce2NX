#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One snapshot contains only current roots. Every span is half-open, in bytes.
   Offsets belong to the root, never to a pool slot or a device address. */
typedef struct {
    uint32_t boot, source;
    uint64_t serial;
} O2nLedgerRoot;

typedef struct {
    O2nLedgerRoot root;
    uint64_t offset, bytes;
} O2nLedgerSpan;

typedef struct {
    O2nLedgerRoot root;
    uint64_t size;
    const O2nLedgerSpan *resident;
    size_t count;
} O2nLedgerBacking;

typedef enum {
    O2N_LEDGER_CPU, O2N_LEDGER_PITCH, O2N_LEDGER_GENERIC, O2N_LEDGER_DEPTH,
    O2N_LEDGER_WINDOW, O2N_LEDGER_RUN, O2N_LEDGER_DMA
} O2nLedgerKind;

/* One edge per run, flattened by the owner. Unresolved chains, lost imports
   and missing xmaps must not be exported as resolved edges. */
typedef struct {
    uint32_t slot, serial, revision;
    O2nLedgerKind kind;
    uint64_t start, bytes, offset;
    O2nLedgerRoot root;
    uint32_t backing_serial, current_serial;
    bool pending, resolved;
} O2nLedgerMapping;

typedef struct {
    uint32_t slot, serial, revision;
    O2nLedgerKind kind;
    uint64_t start, bytes, submit, complete;
} O2nLedgerUse;

#define O2N_LEDGER_CAP 1024u
typedef struct {
    O2nLedgerSpan spans[O2N_LEDGER_CAP];
    uint32_t count, dropped;
    bool incomplete;
} O2nLedgerBatch;

/* Single supervisor producer. Publish by swapping banks, consume the returned
   bank before the next swap. No cross-thread ownership or fault-path work. */
typedef struct {
    O2nLedgerBatch bank[2];
    unsigned active;
} O2nLedgerStream;

typedef struct {
    uint64_t total, used, free_bytes;
    uint32_t rc;
    bool valid;
} O2nLedgerQuery;

typedef struct {
    uint64_t resident;
    int64_t delta;
    bool valid, incomplete;
} O2nLedgerResult;

O2nLedgerQuery o2n_ledger_query(uint64_t total, uint64_t used, uint32_t rc);
bool o2n_ledger_append(O2nLedgerBatch *b, O2nLedgerSpan span);
bool o2n_ledger_backing(O2nLedgerBatch *b, const O2nLedgerBacking *root);
bool o2n_ledger_use(O2nLedgerBatch *b, const O2nLedgerBacking *roots, size_t nr,
                    const O2nLedgerMapping *maps, size_t nm, O2nLedgerUse use);
O2nLedgerBatch *o2n_ledger_flip(O2nLedgerStream *s);
/* Sorts and merges the sealed bank in place. Missing evidence is never credit. */
O2nLedgerResult o2n_ledger_reconcile(O2nLedgerBatch *b, O2nLedgerQuery q);
