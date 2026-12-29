/* New versions of the settings app from GitHub (o2n/app_update.h). */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "o2n/app_update.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#define fsync _commit
#endif

#include "o2n/codec.h"
#include "o2n/config.h"
#include "o2n/one_nro.h"

#define APP_FILE "Ounce2NX.nro"
#define HEAD_MAX 0x8000u /* GitHub's own headers take about 6 KB */
#define URL_MAX 4096u    /* a release file's address carries a signature */
#define PIECE 0x4000u
#define REDIRECTS 5

bool o2n_net_go(const O2nNet *net)
{
    return !net->go || net->go(net->user, net->done, net->total);
}

/* --- HTTPS ----------------------------------------------------------------- */

typedef struct {
    O2nNet *net;
    size_t at, len;
    O2nUpEnd end;
    char buf[PIECE];
} Reader;

static O2nUpEnd failure(int rc)
{
    return rc < 0 && rc >= -(int)O2N_UP_DAMAGED ? (O2nUpEnd)-rc : O2N_UP_LOST;
}

/* More of the answer into the empty buffer: false at its end, or with end
   set. */
static bool more(Reader *r)
{
    if (!o2n_net_go(r->net)) {
        r->end = O2N_UP_STOPPED;
        return false;
    }
    int n = r->net->read(r->net, r->buf, sizeof(r->buf));
    r->at = 0;
    r->len = n > 0 ? (size_t)n : 0;
    if (n < 0) {
        r->end = failure(n);
    }
    return n > 0;
}

/* The next byte, or -1. */
static int byte(Reader *r)
{
    return r->at < r->len || more(r) ? (unsigned char)r->buf[r->at++] : -1;
}

/* A header line's value when it is `name`'s, else NULL. */
static const char *value_of(const char *line, const char *name)
{
    size_t n = strlen(name);
    if (strncasecmp(line, name, n) != 0 || line[n] != ':') {
        return NULL;
    }
    line += n + 1;
    return line + strspn(line, " \t");
}

typedef struct {
    int status;
    bool chunked, sized;
    uint64_t size;
    char location[URL_MAX];
} Head;

static bool number(const char *s, int base, uint64_t *out)
{
    char *end;
    if (!isxdigit((unsigned char)*s) || strlen(s) > 16) {
        return false;
    }
    *out = strtoull(s, &end, base);
    return end != s && (*end == 0 || *end == ';' || *end == ' ');
}

/* Reads a line without its line end; out has as much of it as fits. False
   when the answer ends before it or it is longer than *left, which its
   length goes off. */
static bool line_of(Reader *r, char *out, size_t cap, size_t *left)
{
    size_t n = 0;
    for (int c; (c = byte(r)) != '\n';) {
        if (c <= 0 || !*left) {
            return false;
        }
        --*left;
        if (n + 1 < cap) {
            out[n++] = (char)c;
        }
    }
    out[n - (n && out[n - 1] == '\r')] = 0;
    return true;
}

static bool head_of(Reader *r, Head *h)
{
    char line[URL_MAX + 64];
    size_t left = HEAD_MAX;
    memset(h, 0, sizeof(*h));
    if (!line_of(r, line, sizeof(line), &left) || strncmp(line, "HTTP/1.", 7) != 0 ||
        strlen(line) < 12 || line[8] != ' ') {
        return false;
    }
    h->status = atoi(line + 9);
    while (line_of(r, line, sizeof(line), &left)) {
        const char *v;
        if (!line[0]) {
            return h->status >= 200 && h->status < 600;
        }
        if ((v = value_of(line, "Content-Length")) != NULL) {
            if (!number(v, 10, &h->size)) {
                return false;
            }
            h->sized = true;
        } else if ((v = value_of(line, "Transfer-Encoding")) != NULL) {
            if (strcasecmp(v, "chunked") != 0) {
                return false;
            }
            h->chunked = true;
        } else if ((v = value_of(line, "Location")) != NULL) {
            if (strlen(v) >= sizeof(h->location)) {
                return false;
            }
            strcpy(h->location, v);
        }
    }
    return false;
}

/* n bytes of the body, or all up to its end. */
static O2nUpEnd body_of(Reader *r, uint64_t n, bool to_end,
                        bool (*put)(void *, const void *, size_t), void *ctx, uint64_t max)
{
    while (to_end || n) {
        if (r->at == r->len && !more(r)) {
            return r->end ? r->end : to_end ? O2N_UP_OK : O2N_UP_LOST;
        }
        size_t k = r->len - r->at;
        k = !to_end && n < k ? (size_t)n : k;
        if (r->net->done + k > max) {
            return O2N_UP_ANSWER;
        }
        if (!put(ctx, r->buf + r->at, k)) {
            return O2N_UP_CARD;
        }
        r->at += k;
        r->net->done += k;
        n -= to_end ? 0 : k;
    }
    return O2N_UP_OK;
}

static O2nUpEnd chunks_of(Reader *r, bool (*put)(void *, const void *, size_t), void *ctx,
                          uint64_t max)
{
    char line[256];
    for (;;) {
        uint64_t n;
        size_t left = sizeof(line);
        if (!line_of(r, line, sizeof(line), &left)) {
            return r->end ? r->end : O2N_UP_LOST;
        }
        if (!number(line, 16, &n)) {
            return O2N_UP_ANSWER;
        }
        if (!n) {
            return O2N_UP_OK;
        }
        O2nUpEnd end = body_of(r, n, false, put, ctx, max);
        if (end) {
            return end;
        }
        if (!line_of(r, line, sizeof(line), &left)) {
            return r->end ? r->end : O2N_UP_LOST;
        }
        if (line[0]) {
            return O2N_UP_ANSWER;
        }
    }
}

static bool ends_with(const char *s, const char *end)
{
    size_t n = strlen(s), k = strlen(end);
    return n > k && strcasecmp(s + n - k, end) == 0;
}

/* The host of an https address, when it is one of GitHub's, and its path. */
static const char *split(const char *url, char *host, size_t cap)
{
    if (strncmp(url, "https://", 8) != 0) {
        return NULL;
    }
    url += 8;
    size_t n = strcspn(url, "/");
    if (url[n] != '/' || n >= cap) {
        return NULL;
    }
    memcpy(host, url, n);
    host[n] = 0;
    for (const char *p = url; *p; p++) {
        if (*p <= ' ' || *p >= 0x7f) {
            return NULL;
        }
    }
    return strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == n &&
                   (strcasecmp(host, "github.com") == 0 || ends_with(host, ".github.com") ||
                    ends_with(host, ".githubusercontent.com"))
               ? url + n
               : NULL;
}

static O2nUpEnd ask(O2nNet *net, const char *host, const char *path, Reader *r, Head *h)
{
    int n = snprintf(r->buf, sizeof(r->buf),
                     "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Ounce2NX\r\n"
                     "Accept: application/vnd.github+json, application/octet-stream, */*\r\n"
                     "Accept-Encoding: identity\r\nConnection: close\r\n\r\n",
                     path, host);
    if (n < 0 || (size_t)n >= sizeof(r->buf)) {
        return O2N_UP_ANSWER;
    }
    int rc = net->write(net, r->buf, (size_t)n);
    if (rc < 0) {
        return failure(rc);
    }
    r->at = r->len = 0;
    r->end = O2N_UP_OK;
    if (!head_of(r, h)) {
        return r->end ? r->end : O2N_UP_ANSWER;
    }
    return O2N_UP_OK;
}

O2nUpEnd o2n_https_get(O2nNet *net, const char *url, uint64_t max,
                       bool (*put)(void *, const void *, size_t), void *ctx)
{
    struct Work {
        Reader r;
        Head h;
        char url[URL_MAX];
    } *w = malloc(sizeof(*w));
    O2nUpEnd end = O2N_UP_ANSWER;
    if (!w || strlen(url) >= sizeof(w->url)) {
        free(w);
        return w ? O2N_UP_ANSWER : O2N_UP_MEMORY;
    }
    strcpy(w->url, url);
    w->r.net = net;
    net->done = net->total = 0;
    for (int hop = 0; hop <= REDIRECTS; hop++) {
        char host[256];
        const char *path = split(w->url, host, sizeof(host));
        if (!path) {
            end = O2N_UP_ANSWER;
            break;
        }
        if (!o2n_net_go(net)) {
            end = O2N_UP_STOPPED;
            break;
        }
        int rc = net->open(net, host);
        if (rc < 0) {
            end = failure(rc);
            break;
        }
        const Head *h = &w->h;
        end = ask(net, host, path, &w->r, &w->h);
        bool next = !end && h->status >= 301 && h->status <= 308 && h->location[0];
        if (!end && !next) {
            if (h->status == 403 || h->status == 429) {
                end = O2N_UP_BUSY;
            } else if (h->status != 200 || (h->sized && h->size > max)) {
                end = O2N_UP_ANSWER;
            } else {
                net->total = h->sized && !h->chunked ? h->size : 0;
                end = h->chunked ? chunks_of(&w->r, put, ctx, max)
                                 : body_of(&w->r, h->size, !h->sized, put, ctx, max);
            }
        }
        net->close(net);
        if (!next) {
            break;
        }
        /* An address on the same host. */
        if (h->location[0] == '/') {
            if ((size_t)snprintf(w->url, sizeof(w->url), "https://%s%s", host, h->location) >=
                sizeof(w->url)) {
                end = O2N_UP_ANSWER;
                break;
            }
        } else {
            strcpy(w->url, h->location);
        }
        end = O2N_UP_ANSWER; /* one redirect too many */
    }
    free(w);
    return end;
}

/* --- GitHub's answer -------------------------------------------------------- */

typedef struct {
    const char *p, *end;
    int depth;
} Json;

static bool space(Json *j)
{
    while (j->p < j->end && strchr(" \t\r\n", *j->p) && *j->p) {
        j->p++;
    }
    return j->p < j->end;
}

static bool eat(Json *j, char c)
{
    if (!space(j) || *j->p != c) {
        return false;
    }
    j->p++;
    return true;
}

static int hex4(Json *j)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        if (j->p >= j->end || !isxdigit((unsigned char)*j->p)) {
            return -1;
        }
        char c = *j->p++;
        v = v * 16 + (c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    }
    return v;
}

static size_t utf8(uint32_t c, char out[4])
{
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    size_t n = c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    for (size_t i = n - 1; i; i--) {
        out[i] = (char)(0x80 | (c & 0x3f));
        c >>= 6;
    }
    out[0] = (char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | c);
    return n;
}

/* A string into out, cut to what fits at the end of a letter. *whole: all of
   it. out NULL: only past it. */
static bool string(Json *j, char *out, size_t cap, bool *whole)
{
    size_t n = 0;
    bool cut = false;
    if (!eat(j, '"')) {
        return false;
    }
    while (j->p < j->end && *j->p != '"') {
        char c = *j->p++, t[4];
        size_t k = 1;
        t[0] = c;
        if ((unsigned char)c < 0x20) {
            return false;
        }
        if (c == '\\') {
            static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
            const char *at;
            if (j->p >= j->end) {
                return false;
            }
            c = *j->p++;
            if (c == 'u') {
                int u = hex4(j), low;
                uint32_t v = (uint32_t)u;
                if (u < 0) {
                    return false;
                }
                if (u >= 0xd800 && u < 0xdc00) {
                    if (j->end - j->p < 6 || j->p[0] != '\\' || j->p[1] != 'u') {
                        return false;
                    }
                    j->p += 2;
                    if ((low = hex4(j)) < 0xdc00 || low > 0xdfff) {
                        return false;
                    }
                    v = 0x10000 + ((v - 0xd800) << 10) + ((uint32_t)low - 0xdc00);
                } else if (u >= 0xdc00 && u <= 0xdfff) {
                    return false;
                }
                k = utf8(v ? v : ' ', t);
            } else if (c && (at = strchr(from, c)) != NULL) {
                t[0] = to[at - from];
            } else {
                return false;
            }
        }
        if (out && !cut) {
            /* A letter of several bytes goes in whole: its first byte says
               how many. */
            unsigned char b = (unsigned char)t[0];
            size_t letter = k > 1 ? k : b >= 0xf0 ? 4 : b >= 0xe0 ? 3 : b >= 0xc0 ? 2 : 1;
            if (n + letter >= cap) {
                cut = true;
            } else {
                memcpy(out + n, t, k);
                n += k;
            }
        }
    }
    if (out) {
        out[n] = 0;
    }
    if (whole) {
        *whole = !cut;
    }
    return eat(j, '"');
}

/* Past any value. */
static bool skip(Json *j)
{
    if (!space(j)) {
        return false;
    }
    char c = *j->p;
    if (c == '"') {
        return string(j, NULL, 0, NULL);
    }
    if (c == '{' || c == '[') {
        char close = c == '{' ? '}' : ']';
        j->p++;
        if (eat(j, close)) {
            return true;
        }
        if (++j->depth > 32) {
            return false;
        }
        do {
            if ((c == '{' && (!string(j, NULL, 0, NULL) || !eat(j, ':'))) || !skip(j)) {
                return false;
            }
        } while (eat(j, ','));
        j->depth--;
        return eat(j, close);
    }
    const char *from = j->p;
    while (j->p < j->end && (isalnum((unsigned char)*j->p) || strchr("+-.", *j->p)) && *j->p) {
        j->p++;
    }
    return j->p > from;
}

/* The next name of an object, which *first opens. 0 at its end, -1 when it
   is broken. */
static int name_of(Json *j, bool *first, char *name, size_t cap)
{
    bool whole;
    if (*first ? !eat(j, '{') : !eat(j, ',')) {
        return !*first && eat(j, '}') ? 0 : -1;
    }
    if (*first && eat(j, '}')) {
        return 0;
    }
    *first = false;
    if (!string(j, name, cap, &whole) || !eat(j, ':')) {
        return -1;
    }
    if (!whole) {
        name[0] = 0;
    }
    return 1;
}

typedef struct {
    char name[64], url[512], digest[80];
    uint64_t size;
} Asset;

static bool asset_of(Json *j, Asset *a)
{
    char name[32];
    bool first = true, whole = true;
    int is;
    memset(a, 0, sizeof(*a));
    while ((is = name_of(j, &first, name, sizeof(name))) > 0) {
        bool ok, null = space(j) && *j->p == 'n';
        if (!strcmp(name, "name")) {
            ok = string(j, a->name, sizeof(a->name), NULL);
        } else if (!strcmp(name, "browser_download_url")) {
            ok = string(j, a->url, sizeof(a->url), &whole);
            if (!whole) {
                a->url[0] = 0;
            }
        } else if (!strcmp(name, "digest") && !null) {
            ok = string(j, a->digest, sizeof(a->digest), NULL);
        } else if (!strcmp(name, "size")) {
            char t[24];
            const char *from = (space(j), j->p);
            ok = skip(j) && j->p - from < (ptrdiff_t)sizeof(t);
            if (ok) {
                memcpy(t, from, (size_t)(j->p - from));
                t[j->p - from] = 0;
                ok = number(t, 10, &a->size);
            }
        } else {
            ok = skip(j);
        }
        if (!ok) {
            return false;
        }
    }
    return is == 0;
}

static bool digest_of(const char *s, uint8_t out[32])
{
    if (strncmp(s, "sha256:", 7) != 0 || strlen(s) != 7 + 64) {
        return false;
    }
    Json j = { s + 7, s + 7 + 64, 0 };
    for (int i = 0; i < 32; i += 2) {
        int v = hex4(&j);
        if (v < 0) {
            return false;
        }
        out[i] = (uint8_t)(v >> 8);
        out[i + 1] = (uint8_t)v;
    }
    return true;
}

bool o2n_release_read(const char *json, size_t len, O2nRelease *out)
{
    Json j = { json, json + len, 0 };
    char name[32], tag[32] = "", host[64];
    bool first = true, app = false;
    int is;
    memset(out, 0, sizeof(*out));
    while ((is = name_of(&j, &first, name, sizeof(name))) > 0) {
        bool ok;
        if (!strcmp(name, "tag_name")) {
            ok = string(&j, tag, sizeof(tag), NULL);
        } else if (!strcmp(name, "body") && space(&j) && *j.p == '"') {
            ok = string(&j, out->notes, sizeof(out->notes), NULL);
        } else if (!strcmp(name, "assets")) {
            ok = eat(&j, '[');
            if (ok && !eat(&j, ']')) {
                Asset a;
                do {
                    ok = asset_of(&j, &a);
                    if (ok && !strcmp(a.name, APP_FILE)) {
                        app = a.size && a.size <= O2N_APP_MAX && digest_of(a.digest, out->sha256) &&
                              split(a.url, host, sizeof(host));
                        memcpy(out->url, a.url, sizeof(out->url));
                        out->size = a.size;
                    }
                } while (ok && eat(&j, ','));
                ok = ok && eat(&j, ']');
            }
        } else {
            ok = skip(&j);
        }
        if (!ok) {
            return false;
        }
    }
    const char *v = tag + (tag[0] == 'v');
    if (is != 0 || !app || !isdigit((unsigned char)v[0]) || strlen(v) >= sizeof(out->version)) {
        return false;
    }
    strcpy(out->version, v);
    return true;
}

typedef struct {
    char *p;
    size_t n;
} Text;

static bool put_text(void *ctx, const void *data, size_t n)
{
    Text *t = ctx;
    memcpy(t->p + t->n, data, n); /* o2n_https_get keeps to its max */
    t->n += n;
    return true;
}

O2nUpEnd o2n_release_latest(O2nNet *net, O2nRelease *out)
{
    Text t = { malloc(O2N_RELEASE_MAX), 0 };
    if (!t.p) {
        return O2N_UP_MEMORY;
    }
    O2nUpEnd end = o2n_https_get(net, O2N_RELEASE_URL, O2N_RELEASE_MAX, put_text, &t);
    if (!end && !o2n_release_read(t.p, t.n, out)) {
        end = O2N_UP_ANSWER;
    }
    free(t.p);
    return end;
}

/* --- Its text ---------------------------------------------------------------- */

/* s up to end, without **, ` and a link's address. */
static size_t plain(const char *s, const char *end, char *out, size_t n, size_t cap)
{
    for (const char *from = s; s < end; s++) {
        if (*s == '\r' || *s == '`' ||
            (*s == '*' && ((s + 1 < end && s[1] == '*') || (s > from && s[-1] == '*')))) {
            continue;
        }
        if (*s == '[' || (*s == ']' && s + 1 < end && s[1] == '(')) {
            const char *close = *s == '[' ? memchr(s, ']', (size_t)(end - s)) : NULL;
            if (*s == ']') {
                const char *after = memchr(s, ')', (size_t)(end - s));
                s = after ? after : s;
                continue;
            }
            if (close && close + 1 < end && close[1] == '(') {
                continue;
            }
        }
        if (n + 1 < cap) {
            out[n++] = *s;
        }
    }
    while (n && (out[n - 1] & 0xc0) == 0x80 && n + 1 >= cap) {
        n--; /* not in the middle of a letter */
    }
    out[n] = 0;
    return n;
}

O2nNoteKind o2n_release_note(const char **at, char *out, size_t outsz)
{
    const char *s = *at;
    O2nNoteKind kind = O2N_NOTE_END;
    size_t n = 0;
    out[0] = 0;
    while (*s) {
        const char *end = s + strcspn(s, "\n"), *next = end + (*end == '\n');
        const char *t = s + strspn(s, " \t");
        bool blank = t >= end || *t == '\r', item = (*t == '-' || *t == '*') && t[1] == ' ';
        if (kind == O2N_NOTE_END) {
            if (strncmp(t, "Files:", 6) == 0) {
                break;
            }
            if (!blank) {
                kind = *t == '#' ? O2N_NOTE_HEADING : item ? O2N_NOTE_ITEM : O2N_NOTE_TEXT;
                t += kind == O2N_NOTE_HEADING ? strspn(t, "# ") : item ? 2 : 0;
                n = plain(t, end, out, 0, outsz);
            }
        } else if (blank || item || *t == '#' || kind == O2N_NOTE_HEADING) {
            break;
        } else {
            if (n + 1 < outsz) {
                out[n++] = ' ';
            }
            n = plain(t, end, out, n, outsz);
        }
        s = next;
    }
    *at = s;
    return kind;
}

/* --- The app ------------------------------------------------------------------ */

typedef struct {
    FILE *f;
    O2nSha256 sha;
} Fetched;

static bool put_file(void *ctx, const void *data, size_t n)
{
    Fetched *x = ctx;
    o2n_sha256_update(&x->sha, data, n);
    return fwrite(data, 1, n, x->f) == n;
}

O2nUpEnd o2n_app_fetch(O2nNet *net, const O2nRelease *r, const char *home)
{
    char part[O2N_PATH_MAX], done[O2N_PATH_MAX], version[O2N_HBNRO_VERSION_MAX];
    uint8_t sha[32];
    Fetched x;
    if (snprintf(part, sizeof(part), "%s.part", home) >= (int)sizeof(part) ||
        snprintf(done, sizeof(done), "%s" O2N_ONE_NRO_NEW, home) >= (int)sizeof(done) ||
        !(x.f = fopen(part, "wb"))) {
        return O2N_UP_CARD;
    }
    o2n_sha256_init(&x.sha);
    O2nUpEnd end = o2n_https_get(net, r->url, r->size, put_file, &x);
    uint64_t got = net->done;
    bool kept = fflush(x.f) == 0 && fsync(fileno(x.f)) == 0; /* before it takes a name */
    if ((fclose(x.f) != 0 || !kept) && !end) {
        end = O2N_UP_CARD;
    }
    o2n_sha256_final(&x.sha, sha);
    if (!end && (got != r->size || memcmp(sha, r->sha256, sizeof(sha)) != 0 ||
                 !o2n_one_nro_is(part, version) || o2n_version_cmp(version, r->version) != 0)) {
        end = O2N_UP_DAMAGED;
    }
    if (!end) {
        /* With no app at home (the one that runs is in another folder) it
           goes there at once: the restart needs one. */
        const char *to = access(home, F_OK) == 0 ? done : home;
        unlink(done);
        end = rename(part, to) == 0 ? O2N_UP_OK : O2N_UP_CARD;
    }
    if (end) {
        unlink(part);
    }
    return end;
}

void o2n_up_words(O2nUpEnd end, const char **what, const char **todo)
{
    static const char *const words[][2] = {
        [O2N_UP_OK] = { "", "" },
        [O2N_UP_STOPPED] = { "Update cancelled", "" },
        [O2N_UP_OFFLINE] = { "Couldn't reach GitHub",
                             "Check the internet connection, then try again." },
        [O2N_UP_UNSAFE] = { "No secure connection to GitHub",
                            "Check the console's date and its internet connection." },
        [O2N_UP_LOST] = { "The connection was lost", "" },
        [O2N_UP_BUSY] = { "GitHub takes no more requests for now", "Try again in an hour." },
        [O2N_UP_ANSWER] = { "Couldn't read GitHub's answer",
                            "Get Ounce2NX.nro from GitHub on your computer." },
        [O2N_UP_MEMORY] = { "Not enough memory for the update",
                            "Close the app, then try again." },
        [O2N_UP_CARD] = { "Couldn't write the update to the SD card",
                          "Check its free space, then try again." },
        [O2N_UP_DAMAGED] = { "The download is damaged", "" },
    };
    size_t k = (size_t)end < sizeof(words) / sizeof(words[0]) ? (size_t)end : O2N_UP_LOST;
    *what = words[k][0];
    *todo = words[k][1];
}

/* --- app.ini ------------------------------------------------------------------ */

void o2n_app_ini_read(const char *path, O2nAppIni *out)
{
    char line[O2N_APP_INI_PATH + 32];
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "r");
    if (!f && snprintf(line, sizeof(line), "%s.new", path) < (int)sizeof(line)) {
        f = fopen(line, "r"); /* o2n_app_ini_write stopped between its last two steps */
    }
    if (!f) {
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char key[32], value[sizeof(line)];
        if (sscanf(line, " %31[a-z_] = %543[^\r\n]", key, value) != 2) {
            continue;
        }
        if (!strcmp(key, "keys")) { /* a path: it can have spaces */
            if (strlen(value) < sizeof(out->keys)) {
                strcpy(out->keys, value);
            }
            continue;
        }
        value[strcspn(value, " \t")] = 0;
        if (!strcmp(key, "auto_update")) {
            out->auto_update = !strcmp(value, "on");
        } else if (!strcmp(key, "updated_from") && strlen(value) < sizeof(out->updated_from)) {
            strcpy(out->updated_from, value);
        }
    }
    fclose(f);
}

bool o2n_app_ini_write(const char *path, const O2nAppIni *in)
{
    char next[O2N_PATH_MAX];
    FILE *f;
    if (snprintf(next, sizeof(next), "%s.new", path) >= (int)sizeof(next) ||
        !(f = fopen(next, "w"))) {
        return false;
    }
    bool ok = fprintf(f, "# The Ounce2NX settings app's own settings\nauto_update = %s\n",
                      in->auto_update ? "on" : "off") > 0;
    if (in->updated_from[0]) {
        ok = fprintf(f, "updated_from = %s\n", in->updated_from) > 0 && ok;
    }
    if (in->keys[0]) {
        ok = fprintf(f, "keys = %s\n", in->keys) > 0 && ok;
    }
    ok = fclose(f) == 0 && ok;
    if (ok) {
        unlink(path); /* the console's rename does not write over a file */
        ok = rename(next, path) == 0;
    } else {
        unlink(next);
    }
    return ok;
}
