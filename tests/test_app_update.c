#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/app_update.h"

static void test_versions(void)
{
    const char *ordered[] = {
        "0.1.7", "0.1.7.1", "0.1.8", "0.1.8-r1", "0.1.8-r2",
        "0.1.8-r10", "0.1.9",
    };
    for (size_t i = 0; i < sizeof(ordered) / sizeof(ordered[0]); i++) {
        assert(o2n_version_cmp(ordered[i], ordered[i]) == 0);
        for (size_t j = 0; j < i; j++) {
            assert(o2n_version_cmp(ordered[i], ordered[j]) > 0);
            assert(o2n_version_cmp(ordered[j], ordered[i]) < 0);
        }
    }
    assert(o2n_version_cmp("v0.1.8-r2", "0.1.8-r2") == 0);
    assert(o2n_version_cmp("0.1.8-r1", "v0.1.8-r2") < 0);
    assert(o2n_version_cmp("0.1.8.0-r2", "0.1.8-r2") == 0);
    assert(o2n_version_cmp("0.1.8-r1-dev", "0.1.8-r1") == 0);
    assert(o2n_version_cmp("0.1.8-dev", "0.1.8") == 0);
    assert(o2n_version_cmp("0.1.8-r0", "0.1.8") == 0);
    assert(o2n_version_cmp("", "v0.1.8") < 0);
    assert(o2n_version_cmp(NULL, "invalid") == 0);

    O2nHbNro older = { .built = 20 }, newer = { .built = 10 };
    assert(o2n_hbnro_cmp(&newer, "0.1.8-r2", &older, "0.1.8-r1") > 0);
    assert(o2n_hbnro_cmp(&newer, "0.1.8-r2", &older, "0.1.8-r2") < 0);
}

static const char asset_url[] =
    "https://github.com/P4rfa1t/Ounce2NX/releases/download/v0.1.8-r2/Ounce2NX.nro";
static const char response[] =
    "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n"
    "{\"tag_name\":\"v0.1.8-r2\",\"assets\":[{\"name\":\"Ounce2NX.nro\",\"size\":4096,"
    "\"browser_download_url\":\"https://github.com/P4rfa1t/Ounce2NX/releases/download/v0.1.8-r2/Ounce2NX.nro\","
    "\"digest\":\"sha256:0000000000000000000000000000000000000000000000000000000000000000\"}]}";

static int open_latest(O2nNet *net, const char *host)
{
    assert(strcmp(host, "api.github.com") == 0);
    *(size_t *)net->own = 0;
    return 0;
}

static int read_latest(O2nNet *net, void *buf, size_t n)
{
    size_t *at = net->own;
    size_t left = sizeof(response) - 1 - *at;
    if (n > left) {
        n = left;
    }
    memcpy(buf, response + *at, n);
    *at += n;
    return (int)n;
}

static int write_latest(O2nNet *net, const void *buf, size_t n)
{
    (void)net;
    const char request[] = "GET /repos/P4rfa1t/Ounce2NX/releases/latest HTTP/1.1\r\n";
    assert(n >= sizeof(request) - 1 && memcmp(buf, request, sizeof(request) - 1) == 0);
    return 0;
}

static void close_latest(O2nNet *net)
{
    (void)net;
}

static void test_fork_release(void)
{
    size_t at = 0;
    O2nNet net = {
        .open = open_latest, .read = read_latest, .write = write_latest,
        .close = close_latest, .own = &at,
    };
    O2nRelease release;
    assert(o2n_release_latest(&net, &release) == O2N_UP_OK);
    assert(strcmp(release.version, "0.1.8-r2") == 0);
    assert(strcmp(release.url, asset_url) == 0);
    assert(release.size == 4096);
    assert(o2n_version_cmp(release.version, "0.1.8-r1") > 0);
}

int main(void)
{
    test_versions();
    test_fork_release();
    puts("app update version and fork release tests passed");
    return 0;
}
