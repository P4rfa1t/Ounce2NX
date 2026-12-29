/* Link with movie_avc.c, yuv.c and host libavcodec/libavutil.
   Synthetic 16x16 red frame from ffmpeg's color source, libx264,
   keyint=1:bframes=0. Only SPS, PPS and the single IDR are needed. */
#include "movie_avc.h"
#include "o2n/yuv.h"
#include <assert.h>
#include <errno.h>
#include <libavutil/error.h>
#include <stdio.h>
#include <string.h>

static const uint8_t sps[] = {
    0x67, 0x64, 0x10, 0x0a, 0xac, 0xbb, 0xd8, 0x08, 0x80,
    0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x1e, 0x02
};
static const uint8_t pps[] = {0x68, 0xee, 0x0f, 0x2c, 0x8b};
static const uint8_t idr[] = {
    0x65, 0x88, 0x84, 0x04, 0xbf, 0xfe, 0xe8, 0xc9, 0xfc, 0xcb,
    0x2b, 0x2f, 0xe3, 0xd4, 0x37, 0xb3, 0x46, 0x29, 0xb3, 0x4d
};

static void check(O2nAvc *a, const uint8_t *data, size_t len)
{
    assert(a);
    assert(o2n_avc_send(a, data, O2N_AVC_PACKET_MAX + 1u, 0) == AVERROR_INVALIDDATA);
    O2nAvcPicture pic;
    uint8_t dst[16 * 16 * 3 / 2];
    for (int i = 0; i < 2; i++) {
        int64_t pts = i ? 12345678901LL : 0;
        assert(!o2n_avc_send(a, data, len, pts));
        assert(o2n_avc_receive(a, &pic) == 1);
        assert(pic.pts == pts && pic.w == 16 && pic.h == 16);
        o2n_avc_copy(a, dst);
        for (int j = 0; j < 256; j++) {
            assert(dst[j] == 81);
        }
        for (int j = 256; j < 384; j += 2) {
            assert(dst[j] == 90 && dst[j + 1] == 240);
        }
        assert(!o2n_avc_send(a, NULL, 0, 0));
        assert(!o2n_avc_receive(a, &pic));
        o2n_avc_flush(a);
    }
    o2n_avc_close(&a);
    assert(!a);
}

static void check_backpressure(const uint8_t *avcc, size_t n, const uint8_t *packet, size_t len)
{
    for (int eos = 0; eos < 2; eos++) {
        O2nAvc *a = o2n_avc_open(avcc, n);
        O2nAvcPicture pic;
        uint8_t dst[16 * 16 * 3 / 2];
        assert(a);
        int sent = 0;
        while (sent < 64) {
            int rc = o2n_avc_send(a, packet, len, sent);
            if (rc == AVERROR(EAGAIN)) {
                break;
            }
            assert(!rc);
            sent++;
        }
        assert(sent > 0 && sent < 64);
        int got = 0;
        /* Drain before NULL: some FFmpeg versions accept EOS with output pending. */
        if (eos) {
            while (o2n_avc_receive(a, &pic) == 1) {
                assert(pic.pts == got++);
                o2n_avc_copy(a, dst);
            }
        }
        /* The blocked packet or EOS must remain pending until every prior frame is read. */
        for (;;) {
            int rc = o2n_avc_send(a, eos ? NULL : packet, eos ? 0 : len, sent);
            if (rc != AVERROR(EAGAIN)) {
                assert(!rc);
                break;
            }
            assert(o2n_avc_receive(a, &pic) == 1);
            assert(pic.pts == got++);
            o2n_avc_copy(a, dst);
        }
        while (o2n_avc_receive(a, &pic) == 1) {
            assert(pic.pts == got++);
            o2n_avc_copy(a, dst);
        }
        if (!eos) {
            assert(!o2n_avc_send(a, NULL, 0, 0));
            while (o2n_avc_receive(a, &pic) == 1) {
                assert(pic.pts == got++);
                o2n_avc_copy(a, dst);
            }
        }
        if (got != sent + !eos) {
            fprintf(stderr, "backpressure: eos=%d sent=%d got=%d\n", eos, sent, got);
        }
        assert(got == sent + !eos);
        o2n_avc_close(&a);
    }
}

static void check_padded_nv12(void)
{
    enum { W = 1920, H = 1088, VISIBLE = 1080, PITCH = 1984 };
    static uint8_t y[PITCH * VISIBLE], u[PITCH * VISIBLE / 4], v[sizeof(u)];
    static uint8_t dst[W * H * 3 / 2 + 1];
    assert(o2n_nv12_size(W, H) == sizeof(dst) - 1);
    memset(y, 99, sizeof(y));
    memset(u, 37, sizeof(u));
    memset(v, 194, sizeof(v));
    dst[sizeof(dst) - 1] = 0xaa;
    o2n_i420_to_nv12(y, PITCH, u, PITCH / 2, v, PITCH / 2, W, VISIBLE, dst, W, H);
    assert(dst[W * VISIBLE - 1] == 99 && dst[W * VISIBLE] == 16);
    assert(dst[W * H - 1] == 16 && dst[W * H] == 37 && dst[W * H + 1] == 194);
    assert(dst[W * H + W * VISIBLE / 2] == 128 && dst[sizeof(dst) - 1] == 0xaa);
}

/* Fixed GOP with three B pictures and a B pyramid. The access units
   arrive as I0 P4 B2 B1 B3 P8 B6 B5 B7 ... (see docs/building.md). */
static void check_reorder(const char *path)
{
    static const uint8_t aud[] = {0, 0, 0, 1, 9};
    static const int order[] = {4, 2, 1, 3};
    uint8_t stream[16384];
    FILE *fp = fopen(path, "rb");
    assert(fp);
    size_t n = fread(stream, 1, sizeof(stream), fp);
    assert(feof(fp) && !ferror(fp));
    fclose(fp);

    O2nAvc *a = o2n_avc_open(NULL, 0);
    assert(a);
    int sent = 0, received = 0;
    O2nAvcPicture pic;
    for (size_t pos = 0; pos < n;) {
        assert(pos + sizeof(aud) <= n && !memcmp(stream + pos, aud, sizeof(aud)));
        size_t end = pos + sizeof(aud);
        while (end + sizeof(aud) <= n && memcmp(stream + end, aud, sizeof(aud))) {
            end++;
        }
        if (end + sizeof(aud) > n) {
            end = n;
        }
        int pts = sent ? ((sent - 1) / 4) * 4 + order[(sent - 1) % 4] : 0;
        assert(!o2n_avc_send(a, stream + pos, end - pos, pts));
        sent++;
        pos = end;
        int got = o2n_avc_receive(a, &pic);
        assert(got >= 0);
        if (got) {
            assert(pic.pts == received);
            received++;
        }
    }
    assert(sent == 45 && received < sent);
    int delayed = sent - received;
    assert(!o2n_avc_send(a, NULL, 0, 0));
    while (received < sent) {
        assert(o2n_avc_receive(a, &pic) == 1 && pic.pts == received);
        received++;
    }
    assert(!o2n_avc_receive(a, &pic));
    o2n_avc_close(&a);
    printf("AVC reorder passed, %d frames including %d drained at EOS\n", received, delayed);
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        check_reorder(argv[1]);
    }
    check_padded_nv12();
    uint8_t avcc[64] = {1, 100, 16, 10, 255, 225, 0, sizeof(sps)};
    memcpy(avcc + 8, sps, sizeof(sps));
    size_t n = 8 + sizeof(sps);
    avcc[n++] = 1;
    avcc[n++] = 0;
    avcc[n++] = sizeof(pps);
    memcpy(avcc + n, pps, sizeof(pps));
    n += sizeof(pps);
    assert(!o2n_avc_open(avcc, n - 1));
    uint8_t packet[4 + sizeof(idr)] = {0, 0, 0, sizeof(idr)};
    memcpy(packet + 4, idr, sizeof(idr));
    check_backpressure(avcc, n, packet, sizeof(packet));
    check(o2n_avc_open(avcc, n), packet, sizeof(packet));
    avcc[4] = 253; /* Two-byte lengths, also accepted alongside Annex B. */
    check(o2n_avc_open(avcc, n), packet + 2, sizeof(packet) - 2);
    packet[3] = 1;
    check(o2n_avc_open(avcc, n), packet, sizeof(packet));
    uint8_t stream[128] = {0, 0, 0, 1};
    memcpy(stream + 4, sps, sizeof(sps));
    n = 4 + sizeof(sps);
    stream[n + 2] = 1;
    memcpy(stream + n + 3, pps, sizeof(pps));
    n += 3 + sizeof(pps);
    memcpy(stream + n, packet, sizeof(packet));
    check(o2n_avc_open(NULL, 0), stream, n + sizeof(packet));
    puts("AVC Annex B, avcC, NV12, PTS, EOS and flush passed");
    return 0;
}
