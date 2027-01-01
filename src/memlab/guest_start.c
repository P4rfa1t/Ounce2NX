/* Linked into the synthetic guest only. The launcher already owns the APM
 * session for this process (boot.c:perf_profile). libnx's application path
 * opens another session even when both performance overrides are zero. */
#include <switch.h>
#include <stdio.h>

static void report(const char *stage, Result rc)
{
    char msg[112];
    int len = snprintf(msg, sizeof(msg), "O2N-LAB init %s rc=0x%x", stage, rc);
    if (len > 0 && len < (int)sizeof(msg)) svcOutputDebugString(msg, len);
}

/* No guest APM operations. Refuse an unexpected nonzero request instead of
 * reporting that a performance change took effect. */
Result __wrap_apmInitialize(void)
{
    report("performance owned by host", 0);
    return 0;
}

void __wrap_apmExit(void) {}

Result __wrap_apmSetPerformanceConfiguration(ApmPerformanceMode mode, u32 config)
{
    (void)mode;
    (void)config;
    Result rc = MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    report("unexpected guest performance request", rc);
    return rc;
}

#define TRACE_INIT(name) \
    Result __real_##name(void); \
    Result __wrap_##name(void) \
    { \
        report(#name " begin", 0); \
        Result rc = __real_##name(); \
        report(#name, rc); \
        return rc; \
    }

TRACE_INIT(appletInitialize)
TRACE_INIT(hidInitialize)
TRACE_INIT(timeInitialize)
TRACE_INIT(fsInitialize)
