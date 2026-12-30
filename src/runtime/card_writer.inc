#define CARD_IDLE_NS 50000000
#define CARD_OWNER_NS 200000

/* Only SD workers take this mutex. The physical owner is never held across
   file I/O. The writer alone tracks unflushed writes to the shared FsFile. */
static Mutex g_card_file_lock;
static bool g_card_dirty;
static uint64_t g_card_flushes, g_card_flush_errors;

/* Horizon SD FS rejects a second open of the writable swap file with
   ResultFsTargetLocked (module 2, description 7). Share the original
   read/write object for its entire lifetime. Only the I/O call holds
   the mutex; CRC and record publication remain outside it. */
static uint32_t g_card_read_waiting;
static uint64_t g_card_demand_reads, g_card_demand_lock_ticks;

static void card_store_end(uint64_t start)
{
    uint64_t end = armGetSystemTick();
    __atomic_store_n(&g_o2n_cardq.store_end, end, __ATOMIC_RELAXED);
    __atomic_store_n(&g_o2n_cardq.writing, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_o2n_cardq.pieces, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_o2n_cardq.piece_ticks, end - start, __ATOMIC_RELAXED);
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
    card_store_end(start);
    mutexUnlock(&g_card_file_lock);
    if (ok) {
        __atomic_add_fetch(&g_card_flushes, 1, __ATOMIC_RELAXED);
        g_card_dirty = false;
    } else {
        __atomic_add_fetch(&g_card_flush_errors, 1, __ATOMIC_RELAXED);
    }
    return ok;
}

static bool card_read_slot(O2nZramCard *c, uint32_t slot, uint8_t *data,
                           uint32_t bytes, uint32_t crc)
{
    if (!g_card.open || !c || !data || slot >= c->capacity ||
        !o2n_card_payload_valid(bytes, c->slot_bytes) ||
        (bytes - 1) / o2n_card_stride(c) >= c->capacity - slot) {
        return false;
    }
    /* Only the reader uses input. Writer readback and speculative reads
       must not start a quiet window. */
    bool demand = data == c->input && o2n_card_pending(c);
    s64 offset = (s64)slot * o2n_card_stride(c);
    uint64_t queued = 0;
    if (demand) {
        queued = armGetSystemTick();
        __atomic_store_n(&g_card_read_waiting, 1, __ATOMIC_RELEASE);
    }
    u64 got = 0;
    mutexLock(&g_card_file_lock);
    if (demand) {
        __atomic_store_n(&g_card_read_waiting, 0, __ATOMIC_RELEASE);
        o2n_cardq_max(&g_card_demand_lock_ticks, armGetSystemTick() - queued);
    }
    bool ok = R_SUCCEEDED(fsFileRead(&g_card.file, offset, data, bytes, FsReadOption_None, &got)) &&
              got == bytes;
    mutexUnlock(&g_card_file_lock);
    ok = ok && o2n_zram_card_crc(data, bytes) == crc;
    if (demand) {
        __atomic_add_fetch(&g_card_demand_reads, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_o2n_cardq.demand_end, armGetSystemTick(), __ATOMIC_RELEASE);
    }
    return ok;
}

static void card_yield_to_reads(uint64_t *run_ns)
{
    uint64_t paused = 0;
    while (!__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        uint32_t readers = __atomic_load_n(&g_o2n_cardq.readers, __ATOMIC_ACQUIRE);
        bool pending = o2n_card_pending(g_o2n_zram.card);
        uint64_t end = __atomic_load_n(&g_o2n_cardq.demand_end, __ATOMIC_ACQUIRE);
        /* Share the transaction cap across all demand sources, even
           when successive reads overlap or the writer becomes urgent. */
        bool demand = o2n_cardq_demand_busy(pending, end, armGetSystemTick()) ||
                      __atomic_load_n(&g_o2n_cardq.sync_readers, __ATOMIC_ACQUIRE);
        if (!demand && !readers) {
            break;
        }
        bool urgent = __atomic_load_n(&g_card_urgent, __ATOMIC_ACQUIRE) ||
                      (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) & O2N_WAIT_PRESSURE);
        uint64_t delay = demand ? o2n_cardq_demand_pause(urgent, *run_ns)
                                : o2n_cardq_pause(readers, urgent, paused, *run_ns);
        if (!delay) {
            __atomic_add_fetch(&g_o2n_cardq.pause_cut, 1, __ATOMIC_RELAXED);
            /* Even after consuming the transaction's quiet budget, give
               a real mutex waiter one scheduling turn before reacquiring
               the file. This is at most one short handoff per I/O call. */
            if (__atomic_load_n(&g_card_read_waiting, __ATOMIC_ACQUIRE)) {
                uint64_t tick = armGetSystemTick();
                svcSleepThread(O2N_CARDQ_STEP_NS);
                __atomic_add_fetch(&g_o2n_cardq.pause_ticks, armGetSystemTick() - tick, __ATOMIC_RELAXED);
                __atomic_add_fetch(&g_o2n_cardq.pauses, 1, __ATOMIC_RELAXED);
            }
            break;
        }
        uint64_t tick = armGetSystemTick();
        svcSleepThread(delay);
        uint64_t elapsed = armGetSystemTick() - tick;
        uint64_t ns = armTicksToNs(elapsed);
        if (!demand) {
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
        card_yield_to_reads(run_ns);
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            return false;
        }
        uint32_t n = o2n_cardq_shared_piece(bytes - done, g_card_piece);
        mutexLock(&g_card_file_lock);
        uint64_t start = armGetSystemTick();
        g_card_dirty = true; /* A failed write may still have written a prefix. */
        __atomic_store_n(&g_o2n_cardq.writing, 1, __ATOMIC_RELEASE);
        bool ok = R_SUCCEEDED(fsFileWrite(&g_card.file, (s64)slot * o2n_card_stride(c) + done,
                                          data + done, n, 0));
        card_store_end(start);
        mutexUnlock(&g_card_file_lock);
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
    O2N_INFO("zram card: demand reader shares writable file (SD TargetLocked on second open)");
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
                 card_read_slot(c, w->slot, c->buffer, w->bytes, w->crc);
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
        uint64_t freed = c->heap.write_active ? o2n_heap_card_finish(c, ok &&
                         !__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) : o2n_zram_card_finish(z, ok);
        __atomic_add_fetch(&g_card_freed, freed, __ATOMIC_RELAXED);
        o2n_phys_released();
        __atomic_add_fetch(&g_card_done, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_card_io, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_writer_busy, 0, __ATOMIC_RELEASE);
    }
    uint64_t shutdown_pause_ns = 0;
    if (!card_flush(&shutdown_pause_ns)) {
        O2N_ERR("zram card: final swap flush failed");
    }
    O2N_INFO("zram card: shared demand reads=%lu max_file_lock_us=%lu",
             (unsigned long)__atomic_load_n(&g_card_demand_reads, __ATOMIC_RELAXED),
             (unsigned long)(armTicksToNs(__atomic_load_n(&g_card_demand_lock_ticks,
                                                          __ATOMIC_RELAXED)) / 1000));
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
    bool demand = o2n_card_pending(c);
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
    bool urgent = oom || map_pressure || (fast && left < ((g_pack_early ? 384ull : 128ull) << 20));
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
        run = o2n_zram_card_begin_mode(z, now, urgent, O2N_CARD_BATCH, reclaim);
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
