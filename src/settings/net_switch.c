/* The console's side of an update (net.h). */
#include "net.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdatomic.h>
#include <string.h>
#include <switch.h>
#include <sys/socket.h>
#include <unistd.h>

#define HOME "sdmc:/switch/ounce2nx/Ounce2NX.nro"
#define TURN_MS 200     /* how long a wait goes on before it asks whether to stop */
#define PATIENCE_S 20   /* without an answer */
#define SSL_WAITS MAKERESULT(123, 204) /* nothing to read or no room yet */

static atomic_uint g_lookup; /* the name lookup that runs, 0: none */
static struct {
    int sock;
    bool ssl, context, connection;
    SslContext ctx;
    SslConnection conn;
} g_c = { .sock = -1 };

static void c_close(O2nNet *net)
{
    (void)net;
    if (g_c.connection) {
        sslConnectionClose(&g_c.conn);
    }
    if (g_c.context) {
        sslContextClose(&g_c.ctx);
    }
    if (g_c.ssl) {
        sslExit();
    }
    if (g_c.sock >= 0) {
        close(g_c.sock);
    }
    g_c.connection = g_c.context = g_c.ssl = false;
    g_c.sock = -1;
}

/* Waits a moment for the socket. 0, or a failure: stopped, or no answer
   since `since`. */
static int wait_for(const O2nNet *net, short events, u64 since)
{
    if (!o2n_net_go(net)) {
        return -O2N_UP_STOPPED;
    }
    if (armTicksToNs(armGetSystemTick() - since) > PATIENCE_S * 1000000000ull) {
        return -O2N_UP_LOST;
    }
    struct pollfd p = { .fd = g_c.sock, .events = events };
    if (poll(&p, 1, TURN_MS) < 0) {
        svcSleepThread(TURN_MS * 1000000ll);
    } else if (p.revents) {
        svcSleepThread(1000000); /* ready, and still nothing: no busy loop */
    }
    return 0;
}

/* A TCP connection to one of the host's addresses. */
static int reach(const O2nNet *net, const char *host)
{
    const struct addrinfo want = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *list = NULL;
    int rc = -O2N_UP_OFFLINE;
    atomic_store(&g_lookup, resolverGetCancelHandle());
    /* Stopped before there was a lookup to cancel: the app is closing. */
    bool found = o2n_net_go(net) && getaddrinfo(host, "443", &want, &list) == 0;
    atomic_store(&g_lookup, 0);
    if (!found) {
        return o2n_net_go(net) ? rc : -O2N_UP_STOPPED;
    }
    for (const struct addrinfo *a = list; a && rc == -O2N_UP_OFFLINE; a = a->ai_next) {
        g_c.sock = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (g_c.sock < 0) {
            continue;
        }
        fcntl(g_c.sock, F_SETFL, fcntl(g_c.sock, F_GETFL, 0) | O_NONBLOCK);
        bool ok = connect(g_c.sock, a->ai_addr, a->ai_addrlen) == 0;
        if (!ok && errno == EINPROGRESS) {
            u64 since = armGetSystemTick();
            struct pollfd p = { .fd = g_c.sock, .events = POLLOUT };
            int n = 0, error = 1;
            socklen_t size = sizeof(error);
            while (o2n_net_go(net) && (n = poll(&p, 1, TURN_MS)) == 0 &&
                   armTicksToNs(armGetSystemTick() - since) < PATIENCE_S * 1000000000ull) {
            }
            ok = n > 0 && getsockopt(g_c.sock, SOL_SOCKET, SO_ERROR, &error, &size) == 0 &&
                 error == 0;
        }
        rc = ok ? 0 : !o2n_net_go(net) ? -O2N_UP_STOPPED : rc;
        if (!ok) {
            close(g_c.sock);
            g_c.sock = -1;
        }
    }
    freeaddrinfo(list);
    return rc;
}

/* A new connection checks the host's certificate and name by default. */
static Result secure(const char *host)
{
    Result rc = sslInitialize(1);
    if (R_FAILED(rc)) {
        return rc;
    }
    g_c.ssl = true;
    rc = sslCreateContext(&g_c.ctx, hosversionAtLeast(11, 0, 0)
                                        ? SslVersion_TlsV12 | SslVersion_TlsV13
                                        : SslVersion_TlsV12);
    if (R_FAILED(rc)) {
        return rc;
    }
    g_c.context = true;
    rc = sslContextCreateConnection(&g_c.ctx, &g_c.conn);
    if (R_FAILED(rc)) {
        return rc;
    }
    g_c.connection = true;
    /* The socket stays ours, to wait on. */
    rc = sslConnectionSetOption(&g_c.conn, SslOptionType_DoNotCloseSocket, true);
    if (R_SUCCEEDED(rc)) {
        errno = 0;
        if (socketSslConnectionSetSocketDescriptor(&g_c.conn, g_c.sock) < 0 && errno != ENOENT) {
            rc = socketGetLastResult();
            rc = R_SUCCEEDED(rc) ? MAKERESULT(Module_Libnx, LibnxError_BadInput) : rc;
        }
    }
    if (R_SUCCEEDED(rc)) {
        rc = sslConnectionSetHostName(&g_c.conn, host, (u32)strlen(host));
    }
    if (R_SUCCEEDED(rc)) {
        rc = sslConnectionSetVerifyOption(&g_c.conn,
                                          SslVerifyOption_PeerCa | SslVerifyOption_HostName);
    }
    if (R_SUCCEEDED(rc)) {
        rc = sslConnectionSetIoMode(&g_c.conn, SslIoMode_NonBlocking);
    }
    return rc;
}

static int c_open(O2nNet *net, const char *host)
{
    NifmInternetConnectionType type;
    NifmInternetConnectionStatus status;
    u32 strength;
    if (R_FAILED(nifmGetInternetConnectionStatus(&type, &strength, &status)) ||
        status != NifmInternetConnectionStatus_Connected) {
        return -O2N_UP_OFFLINE;
    }
    int rc = reach(net, host);
    if (rc < 0) {
        return rc;
    }
    if (R_FAILED(secure(host))) {
        c_close(net);
        return -O2N_UP_LOST;
    }
    for (u64 since = armGetSystemTick(); rc == 0; rc = wait_for(net, POLLIN, since)) {
        u32 size, certs;
        Result r = sslConnectionDoHandshake(&g_c.conn, &size, &certs, NULL, 0);
        if (R_SUCCEEDED(r)) {
            return 0;
        }
        if (r != SSL_WAITS) {
            rc = R_FAILED(sslConnectionGetVerifyCertError(&g_c.conn)) ? -O2N_UP_UNSAFE
                                                                      : -O2N_UP_LOST;
            break;
        }
    }
    c_close(net);
    return rc;
}

static int c_read(O2nNet *net, void *buf, size_t n)
{
    int rc = 0;
    for (u64 since = armGetSystemTick(); rc == 0; rc = wait_for(net, POLLIN, since)) {
        u32 got = 0;
        Result r = sslConnectionRead(&g_c.conn, buf, (u32)n, &got);
        if (R_SUCCEEDED(r)) {
            return (int)got;
        }
        if (r != SSL_WAITS) {
            return -O2N_UP_LOST;
        }
    }
    return rc;
}

static int c_write(O2nNet *net, const void *buf, size_t n)
{
    const char *p = buf;
    int rc = 0;
    for (u64 since = armGetSystemTick(); rc == 0;) {
        u32 sent = 0;
        Result r = sslConnectionWrite(&g_c.conn, p, (u32)n, &sent);
        if (R_FAILED(r) && r != SSL_WAITS) {
            return -O2N_UP_LOST;
        }
        if (R_SUCCEEDED(r)) {
            p += sent;
            n -= sent;
            if (!n) {
                return 0;
            }
        }
        rc = wait_for(net, POLLOUT, since);
    }
    return rc;
}

void o2n_ui_net(O2nNet *net)
{
    net->open = c_open;
    net->read = c_read;
    net->write = c_write;
    net->close = c_close;
    net->own = NULL;
}

void o2n_ui_net_cancel(void)
{
    u32 lookup = atomic_load(&g_lookup);
    if (lookup) {
        resolverCancel(lookup);
    }
}

const char *o2n_ui_home(void)
{
    return HOME;
}

bool o2n_ui_can_restart(void)
{
    return envHasNextLoad();
}

void o2n_ui_restart(void)
{
    envSetNextLoad(HOME, HOME);
}
