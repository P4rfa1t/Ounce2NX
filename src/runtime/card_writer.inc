#define CARD_IDLE_NS 50000000
#define CARD_OWNER_NS 200000

/* Only SD workers take this mutex. The physical owner is never held across
   file I/O. The writer alone tracks unflushed writes to the shared FsFile. */
static Mutex g_card_file_lock;
static bool g_card_dirty;
static uint64_t g_card_flushes, g_card_flush_errors;

static void card_store_end(uint64_t start)
{
    uint64_t end = armGetSystemTick();
    __atomic_store_n(&g_o2n_cardq.store_end, end, __ATOMIC_RELAXED);
    __atomic_store_n(&g_o2n_cardq.writing, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_o2n_cardq.pieces, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_o2n_cardq.piece_ticks, end - start, __ATOMIC_RELAXED);
}

/* All published slots have already been flushed by the writer. */
static bool card_flush(void)
{
    if (!g_card_dirty) {
        return true;
    }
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
        !o2n_card_payload_valid(bytes, c->slot_bytes)) {
        return false;
    }
    u64 got = 0;
    mutexLock(&g_card_file_lock);
    bool ok = R_SUCCEEDED(fsFileRead(&g_card.file, (s64)slot * c->slot_bytes,
                                     data, bytes, FsReadOption_None, &got)) && got == bytes;
    mutexUnlock(&g_card_file_lock);
    return ok && o2n_zram_card_crc(data, bytes) == crc;
}

static void card_yield_to_reads(uint64_t *run_ns)
{
    uint64_t paused = 0;
    uint32_t readers;
    while ((readers = __atomic_load_n(&g_o2n_cardq.readers, __ATOMIC_ACQUIRE)) &&
           !__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        bool urgent = __atomic_load_n(&g_card_urgent, __ATOMIC_ACQUIRE) ||
                      (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) & O2N_WAIT_PRESSURE);
        uint64_t delay = o2n_cardq_pause(readers, urgent, paused, *run_ns);
        if (!delay) {
            __atomic_add_fetch(&g_o2n_cardq.pause_cut, 1, __ATOMIC_RELAXED);
            break;
        }
        uint64_t tick = armGetSystemTick();
        svcSleepThread(delay);
        uint64_t elapsed = armGetSystemTick() - tick;
        uint64_t ns = armTicksToNs(elapsed);
        paused += ns;
        *run_ns += ns;
        __atomic_add_fetch(&g_o2n_cardq.pause_ticks, elapsed, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_o2n_cardq.pauses, 1, __ATOMIC_RELAXED);
    }
}

static bool card_write_pieces(const O2nZramCard *c, uint32_t slot, const uint8_t *data,
                              uint32_t bytes)
{
    if (!g_card.open || !c || !data || !bytes || !c->slot_bytes || slot >= c->capacity ||
        bytes > O2N_CARD_BATCH * c->slot_bytes ||
        (bytes - 1) / c->slot_bytes >= c->capacity - slot) {
        return false;
    }
    uint64_t run_ns = 0;
    for (uint32_t done = 0; done < bytes;) {
        card_yield_to_reads(&run_ns);
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            return false;
        }
        uint32_t n = o2n_cardq_piece(bytes - done, g_card_piece);
        mutexLock(&g_card_file_lock);
        uint64_t start = armGetSystemTick();
        g_card_dirty = true; /* A failed write may still have written a prefix. */
        __atomic_store_n(&g_o2n_cardq.writing, 1, __ATOMIC_RELEASE);
        bool ok = R_SUCCEEDED(fsFileWrite(&g_card.file, (s64)slot * c->slot_bytes + done,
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
    for (;;) {
        uint32_t seq = __atomic_load_n(&c->work_seq, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            break;
        }
        if (!__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE) || o2n_card_pending(c)) {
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
            if (w->slot >= c->capacity || w->slot != slot + i ||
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
        ok = ok && card_write_pieces(c, slot, c->buffer, bytes) && card_flush();
        for (unsigned i = 0; ok && g_card.audit && i < count; i++) {
            const O2nCardWrite *w = &c->writes[i];
            ok = card_read_slot(c, w->slot, c->buffer, w->bytes, w->crc);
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
        uint64_t freed = o2n_zram_card_finish(z, ok);
        __atomic_add_fetch(&g_card_freed, freed, __ATOMIC_RELAXED);
        o2n_phys_released();
        __atomic_add_fetch(&g_card_done, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_card_io, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_writer_busy, 0, __ATOMIC_RELEASE);
    }
    if (!card_flush()) {
        O2N_ERR("zram card: final swap flush failed");
    }
}

/* Queue one bounded write. RAM copies stay live until publication. */
static bool card_tick(bool oom, uint64_t left, bool fast, bool map_pressure)
{
    O2nZram *z = &g_o2n_zram;
    O2nZramCard *c = z->card;
    if (!c) {
        return false;
    }
    __atomic_store_n(&g_card_urgent, oom || map_pressure || (fast && left < (64ull << 20)),
                     __ATOMIC_RELEASE);
    bool demand = o2n_card_pending(c);
    if (demand || __atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE) ||
        !g_reader_live || !g_writer_live ||
        __atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE) ||
        (!map_pressure && !o2n_card_when(left, g_card.below, oom) &&
         !__atomic_load_n(&c->raw_pending, __ATOMIC_RELAXED)) || !card_owner()) {
        return demand;
    }
    bool urgent = oom || map_pressure || (fast && left < ((g_pack_early ? 384ull : 128ull) << 20));
    bool reclaim = map_pressure || (left < O2N_GB_RECLAIM_BELOW && urgent);
    bool run = o2n_zram_card_begin_mode(z, o2n_zram_seconds(), urgent, O2N_CARD_BATCH, reclaim);
    if (run) {
        __atomic_store_n(&g_writer_busy, 1, __ATOMIC_RELEASE);
    }
    o2n_phys_released();
    if (run) {
        o2n_card_signal(c, &c->work_seq);
    }
    return o2n_card_pending(c);
}
