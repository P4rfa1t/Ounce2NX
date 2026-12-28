#include <assert.h>
#include <stdio.h>
#include "o2n/mem_ledger.h"

#define MIB (1ull << 20)
static O2nLedgerStream stream;
static O2nLedgerRoot a = {1, 1, 1}, b = {1, 1, 2};

static O2nLedgerBatch *active(void)
{
    return &stream.bank[stream.active];
}

static O2nLedgerResult finish(uint64_t used)
{
    return o2n_ledger_reconcile(o2n_ledger_flip(&stream), o2n_ledger_query(128 * MIB, used, 0));
}

static O2nLedgerMapping edge(O2nLedgerKind kind, O2nLedgerRoot id, uint64_t start,
                             uint64_t bytes, uint64_t offset)
{
    return (O2nLedgerMapping){7, 8, 9, kind, start, bytes, offset, id, 11, 11, false, true};
}

static bool use(O2nLedgerBacking *roots, size_t nr, O2nLedgerMapping *maps, size_t nm,
                uint64_t start, uint64_t bytes)
{
    O2nLedgerUse u = {7, 8, 9, maps[0].kind, start, bytes, 10, 8};
    return o2n_ledger_use(active(), roots, nr, maps, nm, u);
}

static void views(void)
{
    O2nLedgerSpan pages[] = {{a, 0, 64 * MIB}, {b, 0, 16 * MIB}};
    O2nLedgerBacking roots[] = {{a, 64 * MIB, pages, 1}, {b, 16 * MIB, pages + 1, 1}};
    for (int k = O2N_LEDGER_CPU; k <= O2N_LEDGER_DEPTH; k++) {
        O2nLedgerMapping m = edge(k, a, 0, 64 * MIB, 0);
        assert(use(roots, 2, &m, 1, 0, m.bytes));
    }
    assert(finish(64 * MIB).resident == 64 * MIB);
    for (unsigned i = 0; i < 2; i++) {
        O2nLedgerMapping w = edge(O2N_LEDGER_WINDOW, a, 100, 40 * MIB, i * 24 * MIB);
        assert(use(roots, 2, &w, 1, 100, w.bytes));
    }
    assert(finish(64 * MIB).resident == 64 * MIB);
    /* Dropping both windows does not release the root. */
    assert(o2n_ledger_backing(active(), roots));
    assert(finish(64 * MIB).resident == 64 * MIB);

    O2nLedgerMapping runs[] = {edge(O2N_LEDGER_RUN, a, 0, 8 * MIB, 40 * MIB),
                               edge(O2N_LEDGER_RUN, b, 8 * MIB, 8 * MIB, MIB)};
    assert(use(roots, 2, runs, 2, 4 * MIB, 6 * MIB));
    assert(active()->spans[0].offset == 44 * MIB && active()->spans[1].offset == MIB);
    assert(finish(6 * MIB).resident == 6 * MIB);
    runs[1].pending = true;
    assert(!use(roots, 2, runs, 2, 0, 16 * MIB));
    assert(!active()->count && finish(0).incomplete);
    runs[1].pending = false;
    runs[1].current_serial++;
    assert(!use(roots, 2, runs, 2, 0, 16 * MIB));
    assert(finish(0).incomplete);

    /* Same VA after replacement. The stale edge no longer resolves. */
    O2nLedgerMapping m = edge(O2N_LEDGER_DMA, a, 0, MIB, 0);
    assert(!use(roots + 1, 1, &m, 1, 0, MIB));
    m.root = b;
    assert(use(roots + 1, 1, &m, 1, 0, MIB));
    m.kind = O2N_LEDGER_PITCH;
    assert(use(roots + 1, 1, &m, 1, 0, MIB));
    assert(finish(MIB).resident == MIB);
}

static void residency(void)
{
    O2nLedgerSpan pages[] = {{a, 0, 4096}, {a, 8192, 4096}};
    O2nLedgerBacking root = {a, 65536, pages, 2};
    O2nLedgerMapping m = edge(O2N_LEDGER_GENERIC, a, 0, 65536, 0);
    assert(use(&root, 1, &m, 1, 4096, 61440));
    assert(finish(4096).resident == 4096);

    /* Failed asynchronous write retains the slab. A completed read into
       the card buffer is still not a successful original-page restore. */
    O2nLedgerSpan slab = {b, 0, 8 * MIB};
    pages[0].bytes = 48 * MIB;
    root.size = 64 * MIB;
    root.count = 1;
    assert(o2n_ledger_backing(active(), &root));
    assert(o2n_ledger_append(active(), slab));
    assert(finish(56 * MIB).delta == 0);
    O2nLedgerSpan card = {{1, 2, 1}, 0, MIB};
    assert(o2n_ledger_backing(active(), &root));
    assert(o2n_ledger_append(active(), card));
    assert(finish(49 * MIB).resident == 49 * MIB);
    assert(o2n_ledger_append(active(), card));
    assert(finish(1).delta == 1 - (int64_t)MIB);
}

int main(void)
{
    views();
    residency();
    O2nLedgerQuery q = o2n_ledger_query(0, 0, 7);
    assert(!q.valid && q.rc == 7 && q.free_bytes == UINT64_MAX);
    assert(!o2n_ledger_reconcile(o2n_ledger_flip(&stream), q).valid);
    assert(!o2n_ledger_query(1, 2, 0).valid);
    assert(!o2n_ledger_append(active(), (O2nLedgerSpan){a, UINT64_MAX, 4096}));
    assert(finish(8192).incomplete);
    O2nLedgerSpan s = {a, 0, 4096};
    for (unsigned i = 0; i < O2N_LEDGER_CAP; i++) {
        assert(o2n_ledger_append(active(), s));
    }
    assert(!o2n_ledger_append(active(), s) && active()->dropped == 1);
    active()->dropped = UINT32_MAX;
    assert(!o2n_ledger_append(active(), s) && active()->dropped == UINT32_MAX);
    O2nLedgerResult r = finish(8192);
    assert(r.incomplete && r.resident == 4096 && r.delta == 4096);
    assert(!active()->count && !active()->incomplete && !active()->dropped);
    puts("memory ledger passed");
}
