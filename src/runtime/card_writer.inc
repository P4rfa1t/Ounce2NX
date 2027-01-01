#define CARD_IDLE_NS 50000000
#define CARD_OWNER_NS 200000

/* Only SD workers take this mutex. The physical owner is never held across
   file I/O. The writer alone tracks unflushed writes to the shared FsFile. */
static Mutex g_card_file_lock;
static bool g_card_dirty;
static uint64_t g_card_flushes, g_card_flush_errors;

/* Horizon can reject a second open of a writable SD file with FS
   TargetLocked (0xe02), even on another fsp-srv session. Open once before
   starting either worker and use positional I/O on this file for both. */
static Result card_open_shared(void)
{
    Result rc = fsFsOpenFile(g_card.sd, g_card.path, FsOpenMode_Read | FsOpenMode_Write,
                             &g_card.file);
    if (R_SUCCEEDED(rc)) {
        mutexInit(&g_card_file_lock);
        g_card.open = true;
    }
    return rc;
}

/* Only the I/O call holds the mutex. CRC and publication remain outside it. */
static uint32_t g_card_read_waiting;
static uint64_t g_card_free = UINT64_MAX;
static bool g_card_oom, g_card_write_urgent;
static uint32_t g_write_piece_kib, g_write_batch_limit;

static bool card_waiting(void)
{
    return __atomic_load_n(&g_card_read_waiting, __ATOMIC_ACQUIRE) != 0;
}

static bool card_read_pressure(void)
{
    uint64_t slow = __atomic_load_n(&g_o2n_cardq.slow_demand_tick, __ATOMIC_ACQUIRE);
    uint64_t now = armGetSystemTick();
    return card_waiting() || o2n_cardq_recent_wait(slow, now) ||
           o2n_cardq_write_pressure(&g_o2n_cardq, now);
}

static bool card_oom(void)
{
    return __atomic_load_n(&g_card_oom, __ATOMIC_ACQUIRE) ||
           (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) & O2N_WAIT_PRESSURE);
}

static unsigned card_batch_limit(const O2nZramCard *c)
{
    return o2n_card_write_batch_limit(__atomic_load_n(&g_card_free, __ATOMIC_ACQUIRE),
                                      __atomic_load_n(&g_card_write_urgent, __ATOMIC_ACQUIRE),
                                      card_oom(), g_raw_rate,
                                      __atomic_load_n(&c->raw_pending, __ATOMIC_RELAXED),
                                      card_read_pressure() || o2n_card_pending(c));
}

/* Initial dispatch and every continuation use the latest pressure tick. */
static bool card_begin_batch(O2nZram *z, uint16_t now, bool urgent, bool reclaim)
{
    unsigned batch_limit = card_batch_limit(z->card);
    if (!o2n_zram_card_begin_mode(z, now, urgent, batch_limit, reclaim)) {
        return false;
    }
    __atomic_store_n(&g_write_batch_limit, batch_limit, __ATOMIC_RELAXED);
    return true;
}

static uint64_t g_card_demand_reads, g_card_demand_lock_ticks, g_card_ext_read_yields;
static uint64_t g_card_quiet_yields; /* Writer only. */
static O2nCardMetric g_card_write_lock, g_card_flush_lock, g_card_read_lock;

static uint64_t card_store_end(uint64_t start)
{
    uint64_t end = armGetSystemTick();
    o2n_cardq_store_latency(&g_o2n_cardq, start, end);
    __atomic_store_n(&g_o2n_cardq.store_end, end, __ATOMIC_RELAXED);
    __atomic_store_n(&g_o2n_cardq.writing, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_o2n_cardq.pieces, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_o2n_cardq.piece_ticks, end - start, __ATOMIC_RELAXED);
    return end - start;
}

static void card_yield_to_reads(uint64_t *run_ns);

/* All published slots have already been flushed by the writer. */
static bool card_flush(uint64_t *run_ns)
{
    if (!g_card_dirty) {
        return true;
    }
    card_yield_to_reads(run_ns);
    mutexLock(&g_card_file_lock);
    uint64_t start = armGetSystemTick();
    __atomic_store_n(&g_o2n_cardq.writing, 1, __ATOMIC_RELEASE);
    bool ok = R_SUCCEEDED(fsFileFlush(&g_card.file));
    uint64_t held = card_store_end(start);
    mutexUnlock(&g_card_file_lock);
    o2n_card_measure(&g_card_flush_lock, held);
    if (ok) {
        __atomic_add_fetch(&g_card_flushes, 1, __ATOMIC_RELAXED);
        g_card_dirty = false;
    } else {
        __atomic_add_fetch(&g_card_flush_errors, 1, __ATOMIC_RELAXED);
    }
    return ok;
}

static bool card_read_slot(O2nZramCard *c, uint32_t slot, uint8_t *data,
                           uint32_t bytes, uint32_t crc, bool demand)
{
    if (!g_card.open || !c || !data || slot >= c->capacity ||
        !o2n_card_payload_valid(bytes, c->slot_bytes) ||
        (bytes - 1) / o2n_card_stride(c) >= c->capacity - slot) {
        return false;
    }
    /* Use the request kind captured under the physical owner. Demand
       arriving after a prefetch was selected cannot change its kind. */
    s64 offset = (s64)slot * o2n_card_stride(c);
    uint64_t queued = 0, waited = 0;
    if (demand) {
        queued = armGetSystemTick();
        __atomic_add_fetch(&g_card_read_waiting, 1u, __ATOMIC_ACQ_REL);
    }
    u64 got = 0;
    mutexLock(&g_card_file_lock);
    if (demand) {
        waited = armGetSystemTick() - queued;
    }
    bool ok = R_SUCCEEDED(fsFileRead(&g_card.file, offset, data, bytes, FsReadOption_None, &got)) &&
              got == bytes;
    if (demand) {
        /* Publish completion before the writer can observe zero demand readers. */
        uint64_t end = armGetSystemTick();
        __atomic_store_n(&g_o2n_cardq.demand_end, end, __ATOMIC_RELAXED);
        o2n_cardq_read_completed(&g_o2n_cardq, end);
        __atomic_sub_fetch(&g_card_read_waiting, 1u, __ATOMIC_ACQ_REL);
    }
    mutexUnlock(&g_card_file_lock);
    ok = ok && o2n_zram_card_crc(data, bytes) == crc;
    if (demand) {
        if (waited >= O2N_CARDQ_WAIT_TICKS) {
            o2n_cardq_max(&g_o2n_cardq.slow_demand_tick, queued + waited);
        }
        o2n_cardq_max(&g_card_demand_lock_ticks, waited);
        o2n_card_measure(&g_card_read_lock, waited);
        __atomic_add_fetch(&g_card_demand_reads, 1, __ATOMIC_RELAXED);
    }
    return ok;
}

static void card_yield_to_reads(uint64_t *run_ns)
{
    uint64_t paused = 0;
    while (!__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        uint32_t readers = __atomic_load_n(&g_o2n_cardq.readers, __ATOMIC_ACQUIRE);
        const O2nZramCard *c = g_o2n_zram.card;
        bool pending = card_waiting() || o2n_card_pending(c);
        /* Share the transaction cap across all demand sources, even
           when successive reads overlap or the writer becomes urgent. */
        bool external = __atomic_load_n(&g_o2n_cardq.sync_readers, __ATOMIC_ACQUIRE) != 0;
        bool urgent = __atomic_load_n(&g_card_urgent, __ATOMIC_ACQUIRE) ||
                      (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) & O2N_WAIT_PRESSURE);
        bool demand = external || pending;
        uint64_t end = __atomic_load_n(&g_o2n_cardq.burst_end, __ATOMIC_ACQUIRE);
        uint64_t quiet = o2n_card_quiet_wait_ns(
            demand, end, armGetSystemTick(), *run_ns,
            urgent || __atomic_load_n(&g_card_write_urgent, __ATOMIC_ACQUIRE),
            __atomic_load_n(&g_card_oom, __ATOMIC_ACQUIRE),
            c ? __atomic_load_n(&c->raw_pending, __ATOMIC_RELAXED) : 0,
            c && c->write_count >= O2N_CARD_BATCH / 2);
        if (!demand && !quiet && !readers) {
            break;
        }
        uint64_t delay = quiet;
        if (!delay) {
            delay = demand ? o2n_cardq_demand_pause(urgent, *run_ns)
                           : o2n_cardq_pause(readers, urgent, paused, *run_ns);
        }
        if (!delay) {
            __atomic_add_fetch(&g_o2n_cardq.pause_cut, 1, __ATOMIC_RELAXED);
            /* Even after consuming the transaction's quiet budget, give
               a real mutex waiter one scheduling turn before reacquiring
               the file. This is at most one short handoff per I/O call. */
            if (card_waiting()) {
                uint64_t tick = armGetSystemTick();
                svcSleepThread(O2N_CARDQ_STEP_NS);
                __atomic_add_fetch(&g_o2n_cardq.pause_ticks, armGetSystemTick() - tick, __ATOMIC_RELAXED);
                __atomic_add_fetch(&g_o2n_cardq.pauses, 1, __ATOMIC_RELAXED);
            }
            break;
        }
        uint64_t tick = armGetSystemTick();
        svcSleepThread(delay);
        if (external) {
            __atomic_add_fetch(&g_card_ext_read_yields, 1, __ATOMIC_RELAXED);
        }
        uint64_t elapsed = armGetSystemTick() - tick;
        uint64_t ns = armTicksToNs(elapsed);
        if (quiet) {
            g_card_quiet_yields++;
        } else if (!demand) {
            paused += ns;
        }
        *run_ns += ns;
        __atomic_add_fetch(&g_o2n_cardq.pause_ticks, elapsed, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_o2n_cardq.pauses, 1, __ATOMIC_RELAXED);
    }
}

static bool card_write_pieces(const O2nZramCard *c, uint32_t slot, const uint8_t *data,
                              uint32_t bytes, uint64_t *run_ns)
{
    if (!g_card.open || !c || !data || !bytes || !c->slot_bytes || slot >= c->capacity ||
        bytes > O2N_CARD_BATCH * c->slot_bytes ||
        (bytes - 1) / o2n_card_stride(c) >= c->capacity - slot) {
        return false;
    }
    for (uint32_t done = 0; done < bytes;) {
        /* Remember contention even when the yield drains the last reader. */
        bool pressure = card_read_pressure() || o2n_card_pending(c);
        card_yield_to_reads(run_ns);
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            return false;
        }
        uint32_t piece = o2n_card_piece_bytes(g_card_piece >> 10,
                                              __atomic_load_n(&g_card_free, __ATOMIC_ACQUIRE),
                                              __atomic_load_n(&g_card_write_urgent, __ATOMIC_ACQUIRE),
                                              card_oom(), pressure || card_read_pressure());
        __atomic_store_n(&g_write_piece_kib, piece >> 10, __ATOMIC_RELAXED);
        uint32_t n = o2n_cardq_piece(bytes - done, piece);
        mutexLock(&g_card_file_lock);
        uint64_t start = armGetSystemTick();
        g_card_dirty = true; /* A failed write may still have written a prefix. */
        __atomic_store_n(&g_o2n_cardq.writing, 1, __ATOMIC_RELEASE);
        bool ok = R_SUCCEEDED(fsFileWrite(&g_card.file, (s64)slot * o2n_card_stride(c) + done,
                                          data + done, n, 0));
        uint64_t held = card_store_end(start);
        mutexUnlock(&g_card_file_lock);
        o2n_card_measure(&g_card_write_lock, held);
        if (!ok) {
            return false;
        }
        done += n;
    }
    return true;
}

static void card_write_loop(void)
{
    O2nZram *z = &g_o2n_zram;
    O2nZramCard *c = z->card;
    if (!c) {
        return;
    }
    unsigned consecutive = 0;
    for (;;) {
        uint32_t seq = __atomic_load_n(&c->work_seq, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            break;
        }
        /* Once staged, even the first piece uses the bounded demand wait.
           Waiting for an empty queue here could starve urgent writes. */
        if (!__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) {
            card_wait(&c->work_seq, seq, CARD_IDLE_NS);
            continue;
        }
        /* The release/acquire on busy publishes the whole transaction.
           Cancellation can change the IDs while the writer uses the slots. */
        unsigned count = c->write_count;
        uint32_t slot = c->writes[0].slot, bytes = 0;
        bool ok = count && count <= O2N_CARD_BATCH && c->slot_bytes &&
                  c->slot_bytes <= sizeof(c->buffer) / O2N_CARD_BATCH;
        for (unsigned i = 0; ok && i < count; i++) {
            O2nCardWrite *w = &c->writes[i];
            if (w->slot >= c->capacity || (!c->packed_log && !c->heap.write_active && w->slot != slot + i) ||
                !o2n_card_payload_valid(w->bytes, c->slot_bytes)) {
                ok = false;
                break;
            }
            uint32_t offset = i * c->slot_bytes;
            w->crc = o2n_zram_card_crc(c->buffer + offset, w->bytes);
            bytes = offset + w->bytes;
        }
        uint64_t started = armGetSystemTick();
        __atomic_store_n(&g_card_start, started, __ATOMIC_RELEASE);
        __atomic_store_n(&g_card_io, 2, __ATOMIC_RELEASE);
        uint64_t write_pause_ns = 0;
        if (c->packed_log || c->heap.write_active) {
            /* Sparse heap records share a flush. Never write slot padding or
               reset the reader yield budget between records. */
            for (unsigned i = 0; ok && i < count; i++) {
                const O2nCardWrite *w = &c->writes[i];
                ok = card_write_pieces(c, w->slot, c->buffer + i * c->slot_bytes,
                                       w->bytes, &write_pause_ns);
            }
        } else {
            ok = ok && card_write_pieces(c, slot, c->buffer, bytes, &write_pause_ns);
        }
        ok = ok && card_flush(&write_pause_ns);
        for (unsigned i = 0; ok && (g_card.audit || c->heap.write_active) && i < count; i++) {
            const O2nCardWrite *w = &c->writes[i];
            card_yield_to_reads(&write_pause_ns);
            ok = !__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE) &&
                 card_read_slot(c, w->slot, c->buffer, w->bytes, w->crc, false);
        }
        __atomic_store_n(&g_card_last_ns, armTicksToNs(armGetSystemTick() - started), __ATOMIC_RELEASE);
        if (!card_take_owner(&g_writer_stop)) {
            break; /* terminal shutdown can park the owner permanently */
        }
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            for (unsigned i = 0; i < c->write_count && i < O2N_CARD_BATCH; i++) {
                c->writes[i].id = 0;
            }
        }
        bool heap_write = c->heap.write_active;
        uint64_t freed = heap_write ? o2n_heap_card_finish(c, ok &&
                         !__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) : o2n_zram_card_finish(z, ok);
        if (ok && !__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            o2n_card_measure(&c->batch_records, count);
        }
        /* Still under the physical owner. A fragmented log may fit only
           a few records per transaction. Drain up to eight batches per
           dispatch, each with its own CRC, bounded yields and flush. */
        bool again = ok && ++consecutive < 8 && c->raw_pending &&
                     !__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE) &&
                     !__atomic_load_n(&g_o2n_cardq.sync_readers, __ATOMIC_ACQUIRE) &&
                     !card_waiting() && !o2n_card_pending(c) &&
                     card_begin_batch(z, armGetSystemTick() / O2N_CARDQ_TICK_HZ, false, false);
        __atomic_add_fetch(&g_card_freed, freed, __ATOMIC_RELAXED);
        o2n_phys_released();
        /* Heap releases already signal in heap_card_release. Physical
           writes free RAM only when a slab was actually unmapped. */
        if (freed && !heap_write) {
            o2n_commit_oom_freed(&g_o2n_commit);
        }
        __atomic_add_fetch(&g_card_done, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_card_io, 0, __ATOMIC_RELEASE);
        if (!again) {
            consecutive = 0;
            __atomic_store_n(&g_writer_busy, 0, __ATOMIC_RELEASE);
        }
    }
    uint64_t shutdown_pause_ns = 0;
    if (!card_flush(&shutdown_pause_ns)) {
        O2N_ERR("zram card: final swap flush failed");
    }
    O2N_INFO("zram card: shared demand reads=%lu max_file_lock_us=%lu quiet_yields=%lu",
             (unsigned long)__atomic_load_n(&g_card_demand_reads, __ATOMIC_RELAXED),
             (unsigned long)(armTicksToNs(__atomic_load_n(&g_card_demand_lock_ticks,
                                                          __ATOMIC_RELAXED)) / 1000),
             (unsigned long)g_card_quiet_yields);
}

/* Queue one bounded write. RAM copies stay live until publication. */
static bool card_tick(bool oom, uint64_t left, bool fast, bool map_pressure,
                      const O2nReclaimPlan *plan)
{
    O2nZram *z = &g_o2n_zram;
    O2nZramCard *c = z->card;
    if (!c) {
        return false;
    }
    if (left > O2N_GB_FAULT_RESERVE) {
        if (c->heap.emergency_request) {
            __atomic_add_fetch(&c->heap.emergency_recovered, 1, __ATOMIC_RELAXED);
        }
        c->heap.emergency_request = 0;
    } else if (oom) {
        __atomic_add_fetch(&c->heap.emergency_requests, 1, __ATOMIC_RELAXED);
        c->heap.emergency_request = 1;
    }
    __atomic_store_n(&g_card_urgent, oom || map_pressure || (fast && left < (64ull << 20)),
                     __ATOMIC_RELEASE);
    bool urgent = oom || map_pressure || (fast && left < ((g_pack_early ? 384ull : 128ull) << 20));
    __atomic_store_n(&g_card_free, left, __ATOMIC_RELEASE);
    __atomic_store_n(&g_card_write_urgent, urgent, __ATOMIC_RELEASE);
    __atomic_store_n(&g_card_oom, oom, __ATOMIC_RELEASE);
    bool demand = card_waiting() || o2n_card_pending(c);
    if (demand || __atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE) ||
        !g_reader_live || !g_writer_live ||
        __atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE) ||
        (!map_pressure && !o2n_card_when(left, g_card.below, oom) &&
         !__atomic_load_n(&c->raw_pending, __ATOMIC_RELAXED)) || !card_owner()) {
        if (c->heap.emergency_request) {
            __atomic_add_fetch(&c->heap.emergency_deferred, 1, __ATOMIC_RELAXED);
        }
        return demand;
    }
    bool reclaim = map_pressure || (left < O2N_GB_RECLAIM_BELOW && urgent);
    /* Heap scan deadlines use full seconds. Physical page ages wrap at 16 bits. */
    uint32_t now = (uint32_t)(armGetSystemTick() / 19200000ull);
    /* Give the heap a bounded turn even when physical writes are continuous.
       Raw copies are already the only surviving source and go first. */
    bool emergency = c->heap.emergency_request &&
                     c->log.taken + c->raw_pending >= c->capacity * 3 / 4;
    /* One writer dispatch at most per tick. The caller logs the grant. */
    bool heap_budget = plan->budget[c->heap.restore_rescue ? O2N_SCHED_RESCUE : O2N_SCHED_SPILL] != 0;
    bool heap_turn = heap_budget && (emergency || !(__atomic_load_n(&g_card_done, __ATOMIC_RELAXED) % 4));
    bool run = !c->raw_pending && heap_turn && o2n_heap_card_begin_mode(c, now, emergency);
    /* Keep a deferred request across raw writes or an incomplete scan.
       A queued batch consumes it. A later pressure tick may request more. */
    if (!emergency || (!c->raw_pending &&
        (run || !c->heap.cursor || c->disabled || c->heap.written >= O2N_HEAP_WRITE_LIMIT ||
         c->log.taken >= c->capacity * 7 / 8 || !__atomic_load_n(&c->heap.age, __ATOMIC_ACQUIRE)))) {
        c->heap.emergency_request = 0;
    }
    if (!run) {
        run = card_begin_batch(z, now, urgent, reclaim);
    }
    if (!run && heap_budget && !c->raw_pending && !heap_turn) {
        run = o2n_heap_card_begin(c, now);
    }
    if (run) {
        __atomic_store_n(&g_writer_busy, 1, __ATOMIC_RELEASE);
    }
    o2n_phys_released();
    if (run) {
        o2n_card_signal(c, &c->work_seq);
    }
    return o2n_card_pending(c);
}
