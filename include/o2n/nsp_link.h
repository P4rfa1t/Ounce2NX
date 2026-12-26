#pragma once

/*
 * How a title comes from a computer to the console: Tinfoil's USB protocol,
 * and a paired LAN session (a list on TCP port 2000, then HTTP).
 * Ounce2NX's desktop app speaks both (scripts/o2n_nspinstall.py has the
 * computer's side in words). Between the
 * two Ounce2NX apps the console also says how each title ended, and which
 * bytes it checks as it has them already (o2n/nsp_install.h, have), so that
 * the computer shows how far it is:
 *
 *   USB   the console's product name is O2N_LINK_NAME; the computer then
 *         puts O2N_LINK_MARK where the list's header has 8 zero bytes. The
 *         console sends a request with the command O2N_LINK_RESULT and
 *         "ok" or "failed", a newline, a line and what to do. The command
 *         O2N_LINK_HAVE has four 64-bit numbers after it: the title's place
 *         in the list, the first byte, how many, and 0.
 *   LAN   each side names itself O2N_LINK_NAME (User-Agent, Server); the
 *         console sends the same text with POST /result, and the first three
 *         numbers as text with POST /have.
 */

#include "o2n/nsp_install.h"

#ifdef __cplusplus
extern "C" {
#endif

#define O2N_LINK_NAME "Ounce2NX"
#define O2N_LINK_MARK "O2NLINK1"
#define O2N_LINK_RESULT 0x4E324Fu
#define O2N_LINK_HAVE 0x4E324Eu
#define O2N_LINK_LAN_PORT 2000
#define O2N_LINK_TITLES 32
#define O2N_LINK_LIST 0x8000u

/* The USB cable's two directions. Both give how many bytes went, 0 when none
   did in ms milliseconds, or -1 when the connection is gone. What did not go
   in time may still be under way in buf: the same call again goes on with it,
   and one with buf NULL gives it up. */
typedef struct {
    void *ctx;
    int (*read)(void *ctx, void *buf, size_t n, unsigned ms);
    int (*write)(void *ctx, const void *buf, size_t n, unsigned ms);
} O2nLinkPipe;

#ifdef _WIN32
typedef intptr_t O2nSocket;
#else
typedef int O2nSocket;
#endif

/* True once the person stops: a wait for the computer ends then. */
typedef bool (*O2nLinkStop)(void *ctx);

typedef struct {
    bool lan, ours; /* over the network; from Ounce2NX's desktop app */
    uint32_t peer; /* network byte order */
    char pairing[33];
    char peer_name[16];
    char used_pairs[128][33];
    unsigned used_pair_count;
    O2nLinkPipe pipe;
    O2nLinkStop stop;
    void *ctx;
    O2nSocket listener;                 /* LAN: the port's socket, or -1 */
    char list[O2N_LINK_LIST + 1];       /* the titles' names, or their addresses */
    const char *title[O2N_LINK_TITLES]; /* each one's line */
    uint32_t titles;
    /* The title being read. */
    char name[256];
    const char *line;
    uint64_t at, left;
    O2nSocket sock;
    /* What the computer has not heard yet of the bytes the console has. */
    uint32_t place;
    uint64_t had, had_len;
    int64_t had_at; /* when it heard last; -1: it does not listen */
    uint8_t head[32]; /* the USB list's header so far */
    uint32_t head_len;
} O2nLink;

void o2n_link_usb(O2nLink *l, const O2nLinkPipe *pipe, O2nLinkStop stop, void *ctx);
/* Listens for a list on port. Returns 0, or -1 with errno. */
int o2n_link_lan(O2nLink *l, uint16_t port, O2nLinkStop stop, void *ctx);
/* Waits up to ms for a list: 1 when there is one (l->titles names), 0 not
   yet, -1 the connection is gone. */
int o2n_link_wait(O2nLink *l, unsigned ms);
/* Title i of the list as the source of an install. Returns 0, or -1. */
int o2n_link_open(O2nLink *l, uint32_t i, O2nNspSource *out);
/* Tells the computer how a title ended. */
void o2n_link_result(O2nLink *l, const O2nNspEnd *end);
/* The list is done; installed: every title of it. The next wait takes
   another list. */
void o2n_link_done(O2nLink *l, bool installed);
void o2n_link_close(O2nLink *l);

#ifdef __cplusplus
}
#endif
