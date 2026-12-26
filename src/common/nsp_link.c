/* Titles from a computer, over USB or the network (o2n/nsp_link.h). */
#include "o2n/nsp_link.h"

#include <errno.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define MSG_NOSIGNAL 0
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#define closesocket close
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define STEP_MS 500    /* a wait's length between two looks at stop */
#define QUIET_S 15     /* so long without a byte: the connection is gone */
#define RESULT_S 5     /* so long at most to say how a title ended */
#define HAVE_MS 500    /* between two words on what the console has */
#define REPLY_MAX 4096

#define CMD_EXIT 0
#define CMD_RANGE 1

static bool stopped(const O2nLink *l) { return l->stop && l->stop(l->ctx); }

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static time_t now(void) { return (time_t)(now_ms() / 1000); }

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

/* Splits the list into titles. */
static bool split(O2nLink *l)
{
    l->titles = 0;
    for (char *s = l->list; *s && l->titles < O2N_LINK_TITLES;) {
        char *e = s + strcspn(s, "\r\n");
        bool last = !*e;
        *e = 0;
        if (*s) {
            l->title[l->titles++] = s;
        }
        s = last ? e : e + 1;
    }
    return l->titles > 0;
}

/* --- USB ------------------------------------------------------------------ */

/* Whether the k bytes that came end with the header of a new list: the
   computer stopped its install and starts another. It is the next wait's. */
static bool new_list(O2nLink *l, const uint8_t *p, size_t k)
{
    if (k < 16 || memcmp(p + k - 16, "TUL0", 4) != 0 ||
        memcmp(p + k - 8, O2N_LINK_MARK, 8) != 0) {
        return false;
    }
    memcpy(l->head, p + k - 16, 16);
    l->head_len = 16;
    return true;
}

/* All n bytes. A request under way is finished even after a stop, so that the
   computer hears how it ended; only silence ends it. */
static int usb_all(O2nLink *l, void *buf, size_t n, bool out)
{
    time_t heard = now();
    for (size_t at = 0; at < n;) {
        uint8_t *p = (uint8_t *)buf + at;
        int k = out ? l->pipe.write(l->pipe.ctx, p, n - at, STEP_MS)
                    : l->pipe.read(l->pipe.ctx, p, n - at, STEP_MS);
        if (k < 0) {
            return -1;
        }
        if (k) {
            heard = now();
        } else if (stopped(l) || now() - heard >= QUIET_S) {
            /* buf is the caller's again, and the computer must not find an
               old request at its next install. */
            l->pipe.read(l->pipe.ctx, NULL, 0, 0);
            l->pipe.write(l->pipe.ctx, NULL, 0, 0);
            return -1;
        }
        at += (size_t)k;
        if (!out && at < n && new_list(l, buf, at)) {
            return -1;
        }
    }
    return 0;
}

/* The head of a request with n bytes after it. The computer reads each part
   of a request with a read of its own, so each is a write of its own. */
static int usb_request(O2nLink *l, uint32_t cmd, uint64_t n)
{
    uint8_t h[32] = "TUC0";
    put32(h + 8, cmd);
    put64(h + 12, n);
    return usb_all(l, h, sizeof(h), true);
}

static int usb_wait(O2nLink *l, unsigned ms)
{
    while (l->head_len < 16) {
        int k = l->pipe.read(l->pipe.ctx, l->head + l->head_len, 16 - l->head_len, ms);
        if (k <= 0) {
            l->head_len = k ? 0 : l->head_len; /* half a header does not count */
            return k;
        }
        l->head_len += (uint32_t)k;
    }
    l->head_len = 0;
    uint32_t n = l->head[4] | l->head[5] << 8 | l->head[6] << 16 | (uint32_t)l->head[7] << 24;
    if (memcmp(l->head, "TUL0", 4) != 0 || n == 0 || n > O2N_LINK_LIST) {
        return -1;
    }
    l->ours = !memcmp(l->head + 8, O2N_LINK_MARK, 8);
    if (usb_all(l, l->list, n, false)) {
        return -1;
    }
    l->list[n] = 0;
    return split(l) ? 1 : -1;
}

/* One request for each read: whatever ends an install, the cable is free
   again after a few megabytes. */
static int usb_read(void *ctx, void *buf, size_t n)
{
    O2nLink *l = ctx;
    uint8_t h[32];
    size_t len = strlen(l->line);
    uint8_t *r = calloc(1, 32 + len);
    if (!r) {
        return -1;
    }
    put64(r, n);
    put64(r + 8, l->at);
    put64(r + 16, len);
    memcpy(r + 32, l->line, len);
    int rc = usb_request(l, CMD_RANGE, 32 + len) || usb_all(l, r, 32, true) ||
             usb_all(l, r + 32, len, true) || usb_all(l, h, sizeof(h), false) ||
             memcmp(h, "TUC0", 4) != 0 || usb_all(l, buf, n, false);
    free(r);
    l->at += n;
    return rc ? -1 : 0;
}

static int usb_open(void *ctx, uint64_t off, uint64_t len)
{
    (void)len;
    ((O2nLink *)ctx)->at = off;
    return 0;
}

/* --- The network ---------------------------------------------------------- */

static bool wait_for(O2nSocket fd, short what, unsigned ms)
{
    struct pollfd p = { .fd = fd, .events = what };
#ifdef _WIN32
    return WSAPoll(&p, 1, (int)ms) > 0;
#else
    return poll(&p, 1, (int)ms) > 0;
#endif
}

static int sock_all(O2nLink *l, O2nSocket fd, void *buf, size_t n, bool out)
{
    time_t heard = now();
    for (size_t at = 0; at < n;) {
        if (!wait_for(fd, out ? POLLOUT : POLLIN, STEP_MS)) {
            if (stopped(l) || now() - heard >= QUIET_S) {
                return -1;
            }
            continue;
        }
        heard = now();
        ssize_t k = out ? send(fd, (char *)buf + at, n - at, MSG_NOSIGNAL)
                        : recv(fd, (char *)buf + at, n - at, 0);
        if (k <= 0) {
            return -1;
        }
        at += (size_t)k;
    }
    return 0;
}

/* The title's address: "[http://]<ip>:<port>/<path>". */
static O2nSocket dial(O2nLink *l, const char *url, const char **path)
{
    if (!strncasecmp(url, "http://", 7)) {
        url += 7;
    }
    char ip[64];
    int port, used = 0;
    struct sockaddr_in a = { .sin_family = AF_INET };
    if (sscanf(url, "%63[0-9.]:%d%n", ip, &port, &used) != 2 || url[used] != '/' || port < 1 ||
        port > 65535 || inet_pton(AF_INET, ip, &a.sin_addr) != 1) {
        return -1;
    }
    if (l->lan && (!l->pairing[0] || a.sin_addr.s_addr != l->peer)) {
        return -1;
    }
    *path = url + used;
    a.sin_port = htons((uint16_t)port);
    O2nSocket fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    /* Not blocking while it connects: a computer that is gone answers never. */
    int err = 0;
    socklen_t n = sizeof(err);
#ifdef _WIN32
    u_long nonblocking = 1;
    if (ioctlsocket(fd, FIONBIO, &nonblocking)) {
        closesocket(fd);
        return -1;
    }
#else
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
    bool ok = connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0;
#ifdef _WIN32
    bool pending = !ok && WSAGetLastError() == WSAEWOULDBLOCK;
#else
    bool pending = !ok && errno == EINPROGRESS;
#endif
    if (pending) {
        for (int i = 0; i < 20 && !ok && !stopped(l); i++) {
            ok = wait_for(fd, POLLOUT, STEP_MS);
        }
        ok = ok && getsockopt(fd, SOL_SOCKET, SO_ERROR, (void *)&err, &n) == 0 && err == 0;
    }
#ifdef _WIN32
    nonblocking = 0;
    ok = ok && !ioctlsocket(fd, FIONBIO, &nonblocking);
#else
    fcntl(fd, F_SETFL, flags);
#endif
    if (!ok) {
        closesocket(fd);
        return -1;
    }
    int window = 1 << 20;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const void *)&window, sizeof(window));
    return fd;
}

static bool header_of(const char *reply, const char *name, char *out, size_t outsz)
{
    size_t n = strlen(name);
    for (const char *s = strstr(reply, "\r\n"); s; s = strstr(s, "\r\n")) {
        s += 2;
        if (!strncasecmp(s, name, n) && s[n] == ':') {
            s += n + 1;
            s += strspn(s, " \t");
            snprintf(out, outsz, "%.*s", (int)strcspn(s, "\r\n"), s);
            return true;
        }
    }
    return false;
}

/* Sends a request and reads the answer's head. Returns its status with the
   socket at the first byte of its body, or -1. */
static int ask(O2nLink *l, const char *url, const char *how, const char *path, const char *range,
               const char *body, O2nSocket *sock, char reply[REPLY_MAX])
{
    const char *own;
    O2nSocket fd = dial(l, url, &own);
    if (fd < 0) {
        return -1;
    }
    size_t n = body ? strlen(body) : 0, cap = strlen(own) + 512 + n;
    char *q = malloc(cap);
    int len = !q ? -1
                 : snprintf(q, cap,
                            "%s %s HTTP/1.1\r\nHost: console\r\nUser-Agent: " O2N_LINK_NAME
                            "\r\nX-O2N-Pair: %s\r\n%s%s%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                            how, path ? path : own, l->pairing, range ? "Range: bytes=" : "",
                            range ? range : "", range ? "\r\n" : "", n, body ? body : "");
    int status = -1;
    if (len > 0 && sock_all(l, fd, q, (size_t)len, true) == 0) {
        size_t got = 0;
        /* A byte at a time: what follows the head is the title's. */
        while (got < REPLY_MAX - 1 && sock_all(l, fd, reply + got, 1, false) == 0) {
            reply[++got] = 0;
            if (got >= 4 && !memcmp(reply + got - 4, "\r\n\r\n", 4)) {
                if (sscanf(reply, "HTTP/%*d.%*d %d", &status) != 1) {
                    status = -1;
                }
                break;
            }
        }
    }
    free(q);
    if (status < 0) {
        closesocket(fd);
        return -1;
    }
    *sock = fd;
    return status;
}

static void hang_up(O2nLink *l)
{
    if (l->sock >= 0) {
        closesocket(l->sock);
        l->sock = -1;
    }
}

static int lan_open(void *ctx, uint64_t off, uint64_t len)
{
    O2nLink *l = ctx;
    char range[64], reply[REPLY_MAX], size[32];
    hang_up(l);
    snprintf(range, sizeof(range), "%llu-%llu", (unsigned long long)off,
             (unsigned long long)(off + len - 1));
    int status = ask(l, l->line, "GET", NULL, range, NULL, &l->sock, reply);
    if (status != 206 || !header_of(reply, "Content-Length", size, sizeof(size)) ||
        strtoull(size, NULL, 10) != len) {
        hang_up(l);
        return -1;
    }
    l->left = len;
    return 0;
}

static int lan_read(void *ctx, void *buf, size_t n)
{
    O2nLink *l = ctx;
    if (l->sock < 0 || n > l->left || sock_all(l, l->sock, buf, n, false)) {
        hang_up(l);
        return -1;
    }
    l->left -= n;
    if (!l->left) {
        hang_up(l);
    }
    return 0;
}

static int lan_wait(O2nLink *l, unsigned ms)
{
    if (!wait_for(l->listener, POLLIN, ms)) {
        return 0;
    }
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);
    O2nSocket fd = accept(l->listener, (struct sockaddr *)&peer, &peer_len);
    if (fd < 0) {
        return -1;
    }
    uint8_t h[4];
    uint32_t n = 0;
    bool ok = sock_all(l, fd, h, 4, false) == 0;
    if (ok) {
        n = (uint32_t)h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3];
        ok = n > 0 && n <= O2N_LINK_LIST && sock_all(l, fd, l->list, n, false) == 0;
    }
    closesocket(fd);
    if (!ok) {
        return 0; /* something else knocked: the port stays open */
    }
    l->list[n] = 0;
    /* Pairing is mandatory: unpaired legacy lists cannot trigger an install. */
    if (n < 43 || memcmp(l->list, "O2NPAIR1 ", 9) || l->list[41] != '\n') {
        return 0;
    }
    for (int i = 9; i < 41; i++) {
        if (!((l->list[i] >= '0' && l->list[i] <= '9') ||
              (l->list[i] >= 'a' && l->list[i] <= 'f'))) {
            return 0;
        }
    }
    memcpy(l->pairing, l->list + 9, 32);
    l->pairing[32] = 0;
    if (l->used_pair_count == 128) {
        l->pairing[0] = 0;
        return 0;
    }
    for (unsigned i = 0; i < l->used_pair_count; i++) {
        if (!strcmp(l->used_pairs[i], l->pairing)) {
            l->pairing[0] = 0;
            return 0;
        }
    }
    memcpy(l->used_pairs[l->used_pair_count++], l->pairing, sizeof(l->pairing));
    l->peer = peer.sin_addr.s_addr;
    if (!inet_ntop(AF_INET, &peer.sin_addr, l->peer_name, sizeof(l->peer_name))) {
        l->pairing[0] = 0;
        return 0;
    }
    memmove(l->list, l->list + 42, n - 41);
    if (!split(l)) {
        l->pairing[0] = 0;
        return 0;
    }
    /* Reject addresses to any host other than the list sender before UI or I/O. */
    for (uint32_t i = 0; i < l->titles; i++) {
        const char *url = l->title[i];
        if (!strncasecmp(url, "http://", 7)) url += 7;
        char ip[64];
        int port, used = 0;
        struct in_addr address;
        if (sscanf(url, "%63[0-9.]:%d%n", ip, &port, &used) != 2 ||
            url[used] != '/' || port < 1 || port > 65535 ||
            inet_pton(AF_INET, ip, &address) != 1 || address.s_addr != l->peer) {
            l->pairing[0] = 0;
            l->titles = 0;
            return 0;
        }
    }
    l->ours = true;
    return 1;
}

/* The name of the file at the end of an address. */
static void name_of(const char *url, char *out, size_t outsz)
{
    const char *s = strrchr(url, '/');
    size_t n = 0;
    for (s = s ? s + 1 : url; *s && n + 1 < outsz; s++) {
        unsigned v;
        if (*s == '%' && s[1] && s[2] && sscanf(s + 1, "%2x", &v) == 1) {
            s += 2;
            out[n++] = (char)v;
        } else {
            out[n++] = *s;
        }
    }
    out[n] = 0;
}

/* --- Both ----------------------------------------------------------------- */

void o2n_link_usb(O2nLink *l, const O2nLinkPipe *pipe, O2nLinkStop stop, void *ctx)
{
    memset(l, 0, sizeof(*l));
    l->pipe = *pipe;
    l->stop = stop;
    l->ctx = ctx;
    l->listener = l->sock = -1;
}

int o2n_link_lan(O2nLink *l, uint16_t port, O2nLinkStop stop, void *ctx)
{
    memset(l, 0, sizeof(*l));
    l->lan = true;
    l->stop = stop;
    l->ctx = ctx;
    l->sock = -1;
#ifdef _WIN32
    WSADATA data;
    l->listener = -1;
    if (WSAStartup(MAKEWORD(2, 2), &data)) {
        return -1;
    }
#endif
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port),
                             .sin_addr.s_addr = htonl(INADDR_ANY) };
    l->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (l->listener < 0) {
#ifdef _WIN32
        WSACleanup();
#endif
        return -1;
    }
#ifndef _WIN32
    int on = 1;
    setsockopt(l->listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#endif
    if (bind(l->listener, (struct sockaddr *)&a, sizeof(a)) || listen(l->listener, 2)) {
        int e = errno;
        o2n_link_close(l);
        errno = e;
        return -1;
    }
    return 0;
}

int o2n_link_wait(O2nLink *l, unsigned ms)
{
    return l->lan ? lan_wait(l, ms) : usb_wait(l, ms);
}

/* Tells the computer of l->had. One that does not take it is not told again. */
static void tell_had(O2nLink *l)
{
    char reply[REPLY_MAX], t[64];
    uint8_t r[32] = { 0 };
    O2nSocket fd = -1;
    bool ok;
    if (!l->had_len || l->had_at < 0) {
        return;
    }
    if (l->lan) {
        snprintf(t, sizeof(t), "%u %llu %llu", l->place, (unsigned long long)l->had,
                 (unsigned long long)l->had_len);
        int status = ask(l, l->line, "POST", "/have", NULL, t, &fd, reply);
        ok = status == 200;
        if (status >= 0) {
            closesocket(fd);
        }
    } else {
        put64(r, l->place);
        put64(r + 8, l->had);
        put64(r + 16, l->had_len);
        ok = usb_request(l, O2N_LINK_HAVE, sizeof(r)) == 0 && usb_all(l, r, sizeof(r), true) == 0;
    }
    l->had_len = 0;
    l->had_at = ok ? now_ms() : -1;
}

static void link_have(void *ctx, uint64_t off, uint64_t len)
{
    O2nLink *l = ctx;
    if (l->had + l->had_len != off) {
        tell_had(l);
        l->had = off;
        l->had_len = 0;
    }
    l->had_len += len;
    if (now_ms() - l->had_at >= HAVE_MS) {
        tell_had(l);
        l->had = off + len;
    }
}

int o2n_link_open(O2nLink *l, uint32_t i, O2nNspSource *out)
{
    if (i >= l->titles) {
        return -1;
    }
    l->line = l->title[i];
    l->place = i;
    l->had = l->had_len = 0;
    l->had_at = 0;
    name_of(l->line, l->name, sizeof(l->name));
    *out = (O2nNspSource){ .ctx = l, .name = l->name, .open = usb_open, .read = usb_read,
                           /* Not told: the computer refuses a read past it. */
                           .size = INT64_MAX };
    if (!l->lan) {
        out->have = l->ours ? link_have : NULL;
        return 0;
    }
    out->open = lan_open;
    out->read = lan_read;
    char reply[REPLY_MAX], v[64];
    O2nSocket fd;
    int status = ask(l, l->line, "HEAD", NULL, NULL, NULL, &fd, reply);
    if (status < 0) {
        return -1;
    }
    closesocket(fd);
    if (status != 200 || !header_of(reply, "Content-Length", v, sizeof(v))) {
        return -1;
    }
    out->size = strtoull(v, NULL, 10);
    l->ours = header_of(reply, "Server", v, sizeof(v)) &&
              !strncmp(v, O2N_LINK_NAME, strlen(O2N_LINK_NAME));
    out->have = l->ours ? link_have : NULL;
    return 0;
}

static bool too_late(void *until) { return now() >= *(time_t *)until; }

void o2n_link_result(O2nLink *l, const O2nNspEnd *end)
{
    if (!l->ours || l->head_len) { /* or nobody waits for it any more */
        return;
    }
    char what[128], todo[128], t[300], reply[REPLY_MAX];
    o2n_nsp_words(end, what, sizeof(what), todo, sizeof(todo));
    snprintf(t, sizeof(t), "%s\n%s\n%s", end->kind == O2N_NSP_OK ? "ok" : "failed", what, todo);
    /* Also after a stop, as the computer still waits; not for long, as it may
       be gone. */
    time_t until = now() + RESULT_S;
    O2nLinkStop stop = l->stop;
    void *ctx = l->ctx;
    l->stop = too_late;
    l->ctx = &until;
    tell_had(l);
    O2nSocket fd;
    if (!l->lan) {
        if (usb_request(l, O2N_LINK_RESULT, strlen(t)) == 0) {
            usb_all(l, t, strlen(t), true);
        }
    } else if (ask(l, l->line, "POST", "/result", NULL, t, &fd, reply) >= 0) {
        closesocket(fd);
    }
    l->stop = stop;
    l->ctx = ctx;
}

void o2n_link_done(O2nLink *l, bool installed)
{
    char reply[REPLY_MAX];
    O2nSocket fd;
    if (l->ours) {
        /* The result was the end: the computer reads nothing after it, and its
           next install would take an exit for its own. */
    } else if (!l->lan) {
        if (installed) {
            usb_request(l, CMD_EXIT, 0);
        }
    } else if (l->titles && ask(l, l->title[0], "DROP", "/", NULL, NULL, &fd, reply) >= 0) {
        closesocket(fd);
    }
    hang_up(l);
    l->titles = 0;
}

void o2n_link_close(O2nLink *l)
{
    hang_up(l);
    if (l->listener >= 0) {
        closesocket(l->listener);
#ifdef _WIN32
        WSACleanup();
#endif
        l->listener = -1;
    }
}
