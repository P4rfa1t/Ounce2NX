/*
 * The settings app inside a game's title (title.h: o2n_title_run_settings).
 *
 * Ounce2NX.nro is loaded into this process the way a homebrew loader loads
 * an NRO: its image is read into the heap, aliased into the code region
 * with svcMapProcessCodeMemory and given per-segment permissions (through a
 * real handle to this process, o2n/loader.h), and entered on the main
 * thread with libnx's loader config entries: a heap of its own after the
 * image, argv, this process's handles. It runs as this application, and
 * its libnx opens sm, applet, hid, the window and the SD card itself, so
 * the title's own are closed first. When it returns, the main thread's TLS
 * is put back, sm, the SD card and applet are opened again, and the title
 * restarts itself (appletRestartProgram) with O2N_TITLE_BOOT_MARKER: the
 * new run starts the game with the new settings. The game never runs in
 * the process that ran the settings app.
 */

#include <switch.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/hbnro.h"
#include "o2n/loader.h"
#include "o2n/log.h"
#include "o2n/nso.h"
#include "o2n/packed.h"
#include "o2n/util.h"
#include "o2n/version.h"
#include "title.h"

#define NRO_PATH O2N_TITLE_SETTINGS_NRO
/* The settings app's own heap. borealis draws with deko3d, whose memory
   comes from it too. */
#define NRO_HEAP (512ull << 20)
/* TLS + 0x100 to its end: libnx's thread-local slots and ThreadVars (the
   thread, newlib's state, the TLS block), which the NRO's libnx sets up
   for itself on this thread. */
#define TLS_KEPT 0x100u

/* libnx's default window (display/default_window.c), opened before main. */
void __nx_win_init(void);
void __nx_win_exit(void);
extern u32 __nx_applet_exit_mode;
/* The main thread's stack top, as libnx's crt0 kept it. */
extern uint64_t __stack_top;

void o2n_hbnro_enter(const ConfigEntry *entries, uint64_t entry, uint64_t stack_top,
                     void (*back)(uint32_t result)) __attribute__((noreturn));

/* Everything the way back needs: the stack is reused from its top. */
static struct {
    uint64_t src, dst, size; /* image and bss: in the heap, in the code region */
    uint64_t heap;           /* the NRO's heap */
    O2nNsoHeader hdr;        /* its segments, for the permissions */
    uint8_t tls[TLS_KEPT];
    char folder[O2N_NAME_MAX]; /* the game's, for the restart file */
} g_run;

static ConfigEntry g_entries[16];
static char g_argv[O2N_PATH_MAX + O2N_NAME_MAX];
/* An NRO may name the next one to load here; the title only restarts. */
static char g_next_path[512], g_next_argv[2048];
static const char g_info[] = "Ounce2NX title";

/* Reads, maps and protects the NRO. Undoes everything on failure. */
static int load(char *err, size_t errsz)
{
    char why[96];
    FILE *f = fopen(NRO_PATH, "rb");
    if (!f) {
        snprintf(err, errsz, "%s is missing", NRO_PATH);
        return -1;
    }
    uint8_t head[O2N_HBNRO_HEAD];
    O2nHbNro h;
    long end = -1;
    bool ok = fread(head, 1, sizeof(head), f) == sizeof(head) && fseek(f, 0, SEEK_END) == 0 &&
              (end = ftell(f)) > 0;
    if (!ok || o2n_hbnro_parse(head, sizeof(head), (uint64_t)end, &h, why, sizeof(why)) != 0) {
        snprintf(err, errsz, "%s: %s", NRO_PATH, ok ? why : "cannot read it");
        fclose(f);
        return -1;
    }
    uint64_t bss = O2N_ALIGN_UP(h.bss_size, O2N_HBNRO_PAGE);
    uint64_t size = h.size + bss;
    uint64_t at = O2N_ALIGN_UP(size, O2N_HEAP_ALIGN);
    uint64_t src = 0;
    Result rc = o2n_heap_set_extra(at + NRO_HEAP, &src);
    if (R_FAILED(rc)) {
        snprintf(err, errsz, "no memory for the settings app (0x%x)", rc);
        fclose(f);
        return -1;
    }
    ok = fseek(f, 0, SEEK_SET) == 0 && fread((void *)(uintptr_t)src, 1, h.size, f) == h.size;
    fclose(f);
    if (!ok) {
        snprintf(err, errsz, "cannot read %s", NRO_PATH);
        o2n_heap_set_extra(0, NULL);
        return -1;
    }
    memset((void *)(uintptr_t)(src + h.size), 0, bss);

    uint32_t self_rc = 0;
    Handle self = o2n_loader_self(&self_rc);
    if (!self) {
        snprintf(err, errsz, "no handle to this process (0x%x)", self_rc);
        o2n_heap_set_extra(0, NULL);
        return -1;
    }
    virtmemLock();
    uint64_t dst = (uint64_t)(uintptr_t)virtmemFindCodeMemory(size, O2N_HBNRO_PAGE);
    rc = dst ? svcMapProcessCodeMemory(self, dst, src, size)
             : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    virtmemUnlock();
    if (R_FAILED(rc)) {
        snprintf(err, errsz, "cannot map the settings app (0x%x)", rc);
        o2n_heap_set_extra(0, NULL);
        return -1;
    }
    O2nNsoHeader *hd = &g_run.hdr;
    memset(hd, 0, sizeof(*hd));
    for (int k = 0; k < 3; k++) {
        hd->seg[k].file_off = hd->seg[k].mem_off = h.seg_off[k];
        hd->seg[k].size = hd->seg[k].file_size = h.seg_size[k];
    }
    hd->bss_size = h.bss_size;
    /* text RX, ro R, data and bss RW */
    rc = o2n_loader_protect_module(dst, hd, size);
    if (R_FAILED(rc)) {
        snprintf(err, errsz, "cannot set the settings app's permissions (0x%x)", rc);
        if (R_SUCCEEDED(o2n_loader_unmap_module(dst, src, hd, size))) {
            o2n_heap_set_extra(0, NULL);
        }
        return -1;
    }
    g_run.src = src;
    g_run.dst = dst;
    g_run.size = size;
    g_run.heap = src + at;
    O2N_INFO("settings app: %s mapped at 0x%lx (text 0x%x, ro 0x%x, data 0x%x, bss 0x%lx), "
             "its heap 0x%lx, %lu MiB",
             NRO_PATH, (unsigned long)dst, h.seg_size[0], h.seg_size[1], h.seg_size[2],
             (unsigned long)bss, (unsigned long)g_run.heap, (unsigned long)(NRO_HEAP >> 20));
    return 0;
}

/* libnx's loader config for the NRO (runtime/env.c reads it). */
static void make_entries(const char *folder)
{
    uint32_t rc;
    Handle self = o2n_loader_self(&rc);
    uint64_t seed[2];
    randomGet(seed, sizeof(seed));
    snprintf(g_argv, sizeof(g_argv), "\"%s\" --title \"%s\"", NRO_PATH, folder);
    g_next_path[0] = g_next_argv[0] = 0;
    ConfigEntry *e = g_entries;
    *e++ = (ConfigEntry){EntryType_MainThreadHandle, 0, {envGetMainThreadHandle(), 0}};
    *e++ = (ConfigEntry){EntryType_ProcessHandle, 0, {self, 0}};
    *e++ = (ConfigEntry){EntryType_AppletType, 0, {AppletType_Application, 0}};
    *e++ = (ConfigEntry){EntryType_OverrideHeap, EntryFlag_IsMandatory, {g_run.heap, NRO_HEAP}};
    *e++ = (ConfigEntry){EntryType_Argv, 0, {0, (uint64_t)(uintptr_t)g_argv}};
    *e++ = (ConfigEntry){EntryType_NextLoadPath,
                         0,
                         {(uint64_t)(uintptr_t)g_next_path, (uint64_t)(uintptr_t)g_next_argv}};
    *e++ = (ConfigEntry){EntryType_LastLoadResult, 0, {0, 0}};
    /* As libnx assumes for an NSO: the title's own SVCs (its NPDM). */
    *e++ = (ConfigEntry){EntryType_SyscallAvailableHint, 0, {UINT64_MAX, UINT64_MAX}};
    *e++ = (ConfigEntry){EntryType_SyscallAvailableHint2, 0, {UINT64_MAX, 0}};
    *e++ = (ConfigEntry){EntryType_RandomSeed, 0, {seed[0], seed[1]}};
    /* The title's libnx learns the version from set:sys but not that it is
       Atmosphere: the kernel says that. */
    *e++ = (ConfigEntry){EntryType_HosVersion,
                         0,
                         {hosversionGet(), detectMesosphere() ? 0x41544d4f53504852ull : 0}};
    *e++ = (ConfigEntry){EntryType_EndOfList, 0, {(uint64_t)(uintptr_t)g_info, sizeof(g_info)}};
}

/* After the title's applet is closed: appletOE answers again before the
   settings app asks for it (its libnx gives up on a failure). */
static void wait_applet_free(void)
{
    Result rc = 0;
    int tries;
    for (tries = 1; tries <= 40; tries++) {
        Service s;
        rc = smGetService(&s, "appletOE");
        if (R_SUCCEEDED(rc)) {
            serviceClose(&s);
            break;
        }
        svcSleepThread(25000000ULL);
    }
    O2N_INFO("settings app: appletOE after the title's applet closed: 0x%x (try %d)", rc,
             tries > 40 ? 40 : tries);
    svcSleepThread(50000000ULL); /* am sees this probe's close too */
}

/* After smExit: the application's one session slot is free again once sm
   closed its end, which it does in its own time. A session made and closed
   here shows that it is. */
static void wait_session_slot(void)
{
    Result rc = 0;
    int i;
    for (i = 0; i < 200; i++) {
        Handle a, b;
        rc = svcCreateSession(&a, &b, 0, 0);
        if (R_SUCCEEDED(rc)) {
            svcCloseHandle(a);
            svcCloseHandle(b);
            break;
        }
        if (R_VALUE(rc) != KERNELRESULT(OutOfResource)) {
            break;
        }
        svcSleepThread(5000000ULL);
    }
    O2N_INFO("settings app: session slot after closing sm: 0x%x after %d ms", rc, i * 5);
}

/* What the settings app's libnx opens itself. The application has one
   appletOE session and one session slot for sm:, and vi opens the default
   display only once per process. */
static void close_services(void)
{
    O2N_INFO("settings app: closing the title's RomFS, hid, window, time, SD card, applet, sm");
    o2n_title_log_close(); /* the SD card closes below; the ring keeps the rest */
    romfsExit();
    hidExit();
    __nx_win_exit();
    timeExit();
    fsdevUnmountAll();
    fsExit();
    /* An NSO's libnx closes applet only at the process's exit (mode 0);
       mode 2 closes it now. */
    __nx_applet_exit_mode = 2;
    /* A second user of either would keep it open (libnx counts them): the
       settings app's libnx stops the process when it cannot open them. */
    for (int i = 0; i < 4 && serviceIsActive(appletGetServiceSession_Proxy()); i++) {
        appletExit();
    }
    wait_applet_free();
    for (int i = 0; i < 4 && serviceIsActive(smGetServiceSession()); i++) {
        smExit();
    }
    wait_session_slot();
}

static Result reopen_applet(void)
{
    Result rc = 0;
    int tries;
    for (tries = 1; tries <= 40; tries++) {
        rc = appletInitialize();
        if (R_SUCCEEDED(rc)) {
            break;
        }
        svcSleepThread(25000000ULL);
    }
    O2N_INFO("after the settings app: applet 0x%x (try %d)", rc, tries > 40 ? 40 : tries);
    return rc;
}

/* The restart's mark as a file (title.h, O2N_TITLE_RESTART_FILE). */
static void mark_restart(void)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/%s", O2N_GAMES_DIR, g_run.folder, O2N_TITLE_RESTART_FILE);
    FILE *f = fopen(path, "w");
    bool ok = f && fprintf(f, "%llu\n", (unsigned long long)armGetSystemTick()) > 0;
    if (f && fclose(f) != 0) {
        ok = false;
    }
    O2N_INFO("settings app: restart file %s", ok ? "written" : "not written");
}

static void __attribute__((noreturn)) back(uint32_t result)
{
    /* First: libnx and newlib here use the thread's TLS. */
    memcpy((uint8_t *)armGetTls() + 0x100, g_run.tls, TLS_KEPT);
    o2n_sm_reopen();
    Result rc = fsInitialize();
    if (R_SUCCEEDED(rc)) {
        fsdevMountSdmc();
        o2n_title_log_open();
    }
    O2N_INFO("settings app: returned 0x%x; SD card 0x%x", result, rc);
    if (R_SUCCEEDED(rc)) {
        mark_restart();
    }
    /* The settings app stays mapped: a thread of it could still be
       running, and the process ends with the restart. */
    __nx_applet_exit_mode = 0;
    rc = reopen_applet();
    if (R_SUCCEEDED(rc)) {
        O2N_INFO("settings app: restarting the title to start the game");
        o2n_title_log_close();
        rc = appletRestartProgram(O2N_TITLE_BOOT_MARKER, O2N_TITLE_BOOT_MARKER_LEN);
        if (R_SUCCEEDED(rc)) {
            /* am ends this process and starts the title again; if it asks
               the title to exit first, that is the normal exit. */
            for (int i = 0; i < 200; i++) {
                if (!appletMainLoop()) {
                    exit(0);
                }
                svcSleepThread(50000000ULL);
            }
            rc = MAKERESULT(Module_Libnx, LibnxError_Timeout);
            o2n_title_log_open();
            O2N_ERR("settings app: the restart was accepted, but the title still runs");
        } else {
            o2n_title_log_open();
            O2N_ERR("settings app: the restart was refused: 0x%x", rc);
        }
    }
    char text[200];
    snprintf(text, sizeof(text),
             "The game could not restart after the settings app (0x%x).\n"
             "Start it again from the HOME menu.",
             rc);
    hidInitialize();
    __nx_win_init();
    o2n_title_log_close();
    o2n_title_message("Ounce2NX " O2N_VERSION, text, O2N_TITLE_LOG);
    exit(0);
}

int o2n_title_run_settings(const char *folder, char *err, size_t errsz)
{
    o2n_title_log_open();
    if (!envIsNso()) {
        snprintf(err, errsz, "needs the installed title");
        return -1;
    }
    O2N_INFO("settings app: loading %s for %s", NRO_PATH, folder);
    if (load(err, errsz) != 0) {
        O2N_ERR("settings app: %s", err);
        o2n_title_log_close();
        return -1;
    }
    snprintf(g_run.folder, sizeof(g_run.folder), "%s", folder);
    make_entries(folder);
    O2N_INFO("settings app: argv %s; entering it at 0x%lx", g_argv, (unsigned long)g_run.dst);
    close_services();
    memcpy(g_run.tls, (const uint8_t *)armGetTls() + 0x100, TLS_KEPT);
    o2n_hbnro_enter(g_entries, g_run.dst, __stack_top, back);
}
