static bool card_write_pieces(s64 offset, uint8_t *data, uint32_t bytes)
{
    uint64_t total = 0;
    for (uint32_t done = 0; done < bytes;) {
        uint64_t paused = 0;
        /* A spill is at most 48 KiB here. Yield before its first piece too. */
        while (g_card_piece) {
            bool urgent = __atomic_load_n(&g_card_urgent, __ATOMIC_ACQUIRE) ||
                          __atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE);
            uint64_t ns = o2n_cardq_pause(__atomic_load_n(&g_o2n_cardq.readers, __ATOMIC_ACQUIRE),
                                          urgent, paused, total);
            if (!ns) {
                break;
            }
            uint64_t tick = armGetSystemTick();
            svcSleepThread(ns);
            uint64_t elapsed = armGetSystemTick() - tick;
            __atomic_add_fetch(&g_o2n_cardq.pause_ticks, elapsed, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_o2n_cardq.pauses, 1, __ATOMIC_RELAXED);
            total += ns;
            paused += ns;
        }
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            return false;
        }
        uint32_t n = o2n_cardq_piece(bytes - done, g_card_piece);
        uint64_t start = armGetSystemTick();
        __atomic_store_n(&g_o2n_cardq.writing, 1, __ATOMIC_RELEASE);
        uint32_t rc = fsFileWrite(&g_card.file, offset + done, data + done, n,
                                  done + n == bytes ? FsWriteOption_Flush : 0);
        uint64_t end = armGetSystemTick();
        __atomic_store_n(&g_o2n_cardq.store_end, end, __ATOMIC_RELAXED);
        __atomic_store_n(&g_o2n_cardq.writing, 0, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_o2n_cardq.pieces, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_o2n_cardq.piece_ticks, end - start, __ATOMIC_RELAXED);
        if (!R_SUCCEEDED(rc)) {
            return false;
        }
        done += n;
    }
    return true;
}

static void card_writer(void *arg)
{
    (void)arg;
    O2nZram *z = &g_o2n_zram;
    O2nZramCard *c = z->card;
    if (!c) {
        return;
    }
    while (!__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&c->request, __ATOMIC_ACQUIRE)) {
            svcSleepThread(1000000);
            continue;
        }
        /* busy reserves slot and buffer until finish, even if active is cleared. */
        uint32_t slot = c->slot, bytes = c->bytes;
        bool valid = slot < c->capacity && bytes && bytes <= sizeof(c->buffer);
        uint32_t expected = valid ? o2n_zram_card_crc(c->buffer, bytes) : 0;
        uint64_t started = armGetSystemTick();
        __atomic_store_n(&g_card_start, started, __ATOMIC_RELEASE);
        __atomic_store_n(&g_card_io, 2, __ATOMIC_RELEASE);
        s64 offset = (s64)slot * O2N_ZRAM_LIMIT;
        u64 got = 0;
        bool ok = valid && card_write_pieces(offset, c->buffer, bytes) &&
                  R_SUCCEEDED(fsFileRead(&g_card.file, offset, c->buffer, bytes,
                                         FsReadOption_None, &got)) && got == bytes;
        uint32_t crc = ok ? o2n_zram_card_crc(c->buffer, bytes) : 0;
        ok = ok && crc == expected;
        __atomic_store_n(&g_card_last_ns, armTicksToNs(armGetSystemTick() - started), __ATOMIC_RELEASE);
        while (!card_owner()) {
            if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
                return; /* terminal shutdown can park the owner permanently */
            }
            svcSleepThread(100000);
        }
        if (__atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
            c->active = 0;
        }
        o2n_zram_card_finish(z, ok, crc);
        o2n_phys_released();
        __atomic_add_fetch(&g_card_done, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_card_io, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_writer_busy, 0, __ATOMIC_RELEASE);
        svcSleepThread(1000000); /* at most one new spill per millisecond */
    }
}

/* Queue one bounded write and return immediately. Demand reads retain priority
   in card_reader, while the RAM copy remains live until card_writer publishes. */
static bool card_tick(bool oom, uint64_t left)
{
    O2nZram *z = &g_o2n_zram;
    O2nZramCard *c = z->card;
    if (!c) {
        return false;
    }
    if (!g_card.open || !g_reader_live || !g_writer_live ||
        __atomic_load_n(&g_writer_stop, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&c->request, __ATOMIC_ACQUIRE) != 0;
    }
    __atomic_store_n(&g_card_urgent, oom, __ATOMIC_RELEASE);
    bool demand = __atomic_load_n(&c->request, __ATOMIC_ACQUIRE) != 0;
    if (demand || __atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) {
        return demand;
    }
    bool spill = o2n_card_when(left, g_card.below, oom);
    if (!spill || !card_owner()) {
        return demand;
    }
    if (__atomic_load_n(&c->request, __ATOMIC_ACQUIRE)) {
        o2n_phys_released();
        return true;
    }
    bool run = o2n_zram_card_begin(z, o2n_zram_spill_ready(z, o2n_zram_seconds(),
        oom || left < ((g_pack_early ? 384ull : 128ull) << 20)));
    if (!run) {
        o2n_phys_released();
        return __atomic_load_n(&c->request, __ATOMIC_ACQUIRE) != 0;
    }
    __atomic_store_n(&g_writer_busy, 1, __ATOMIC_RELEASE);
    o2n_phys_released();
    return false;
}
