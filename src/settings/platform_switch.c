#include <switch.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/config.h"
#include "platform.h"

const char *o2n_ui_root(void)
{
    return O2N_SD_ROOT;
}

const char *o2n_ui_parts(void)
{
    return "romfs:/parts.txt";
}

void o2n_ui_running_app(O2nUiApp *out)
{
    memset(out, 0, sizeof(*out));
    u64 self = 0;
    svcGetProcessId(&self, CUR_PROCESS_HANDLE);
    Result rc = pmdmntInitialize();
    if (R_SUCCEEDED(rc)) {
        u64 pid = 0, tid = 0;
        rc = pmdmntGetApplicationProcessId(&pid);
        if (R_SUCCEEDED(rc)) {
            rc = pmdmntGetProgramId(&tid, pid);
            if (R_SUCCEEDED(rc)) {
                out->pid = pid;
                out->tid = tid;
                out->self = pid == self;
            }
        }
        pmdmntExit();
    }
    out->rc = rc;
}

uint32_t o2n_ui_end_app(uint64_t pid)
{
    Result rc = pmshellInitialize();
    if (R_SUCCEEDED(rc)) {
        rc = pmshellTerminateProcess(pid);
        pmshellExit();
    }
    return rc;
}

int o2n_ui_title_installed(uint64_t tid)
{
    if (R_FAILED(nsInitialize())) {
        return -1;
    }
    bool any = false;
    Result rc = nsIsAnyApplicationEntityInstalled(tid, &any);
    nsExit();
    return R_FAILED(rc) ? -1 : any;
}

size_t o2n_ui_title_icon(uint64_t tid, uint8_t *buf, size_t cap)
{
    if (R_FAILED(nsInitialize())) {
        return 0;
    }
    size_t n = 0;
    NsApplicationControlData *d = malloc(sizeof(*d));
    if (d) {
        u64 got = 0;
        Result rc = nsGetApplicationControlData(NsApplicationControlSource_StorageOnly, tid, d,
                                                sizeof(*d), &got);
        if (R_SUCCEEDED(rc) && got > sizeof(NacpStruct) && got <= sizeof(*d) &&
            got - sizeof(NacpStruct) <= cap) {
            n = got - sizeof(NacpStruct);
            memcpy(buf, d->icon, n);
        }
        free(d);
    }
    nsExit();
    return n;
}

/* The home screen takes each title's icon and name from ns's application
   control cache, which keeps them across reinstalls of a title whose version
   stays the same. Every Ounce2NX build is version 0, so a new icon stays
   hidden even after Delete Software and a reboot. Command 401 of
   IApplicationManagerInterface (InvalidateAllApplicationControlCache, the
   name from an emulator's ns tables) takes no arguments: every title's
   control data is read again from storage, and the new icon shows after a
   reboot. */
uint32_t o2n_ui_icon_compare(uint64_t tid, O2nUiIcon *out)
{
    memset(out, 0, sizeof(*out));
    Result rc = nsInitialize();
    if (R_FAILED(rc)) {
        return rc;
    }
    NsApplicationControlData *a = malloc(sizeof(*a)), *b = malloc(sizeof(*b));
    u64 na = 0, nb = 0;
    Result oom = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    out->rc_cache = a ? nsGetApplicationControlData(NsApplicationControlSource_CacheOnly, tid, a,
                                                    sizeof(*a), &na)
                      : oom;
    out->rc_storage = b ? nsGetApplicationControlData(NsApplicationControlSource_StorageOnly, tid,
                                                      b, sizeof(*b), &nb)
                        : oom;
    out->cache_bytes = R_SUCCEEDED(out->rc_cache) && na > sizeof(NacpStruct)
                           ? na - sizeof(NacpStruct) : 0;
    out->storage_bytes = R_SUCCEEDED(out->rc_storage) && nb > sizeof(NacpStruct)
                             ? nb - sizeof(NacpStruct) : 0;
    out->same = out->cache_bytes && out->cache_bytes == out->storage_bytes &&
                memcmp(a->icon, b->icon, out->cache_bytes) == 0;
    free(a);
    free(b);
    nsExit();
    return 0;
}

uint32_t o2n_ui_icon_cache_clear(void)
{
    Result rc = nsInitialize();
    if (R_FAILED(rc)) {
        return rc;
    }
    Service am;
    rc = nsGetApplicationManagerInterface(&am);
    if (R_SUCCEEDED(rc)) {
        rc = serviceDispatch(&am, 401);
        serviceClose(&am);
    }
    nsExit();
    return rc;
}

#define TITLE_DEV "o2ntitle"
static bool g_title_mounted;

uint32_t o2n_ui_title_mount(uint64_t tid, bool own, char *root, size_t rootsz)
{
    o2n_ui_title_unmount();
    FsFileSystem fs;
    Result rc = own ? fsOpenDataFileSystemByCurrentProcess(&fs)
                    : fsOpenDataFileSystemByProgramId(&fs, tid);
    if (R_FAILED(rc)) {
        return rc;
    }
    if (fsdevMountDevice(TITLE_DEV, fs) < 0) { /* it closes fs */
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    g_title_mounted = true;
    snprintf(root, rootsz, "%s:/ounce2nx", TITLE_DEV);
    return 0;
}

void o2n_ui_title_unmount(void)
{
    if (g_title_mounted) {
        fsdevUnmountDevice(TITLE_DEV);
        g_title_mounted = false;
    }
}

void o2n_ui_check_pause(void)
{
}

void o2n_ui_console_language(char out[8])
{
    memset(out, 0, 8);
    u64 code = 0;
    Result rc = setInitialize();
    if (R_SUCCEEDED(rc)) {
        rc = setGetSystemLanguage(&code);
        setExit();
    }
    if (R_SUCCEEDED(rc)) {
        memcpy(out, &code, 7); /* a NUL-padded string in a u64 */
    }
}
