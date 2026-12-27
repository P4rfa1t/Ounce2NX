// Shrinks ASTC, BC3, BC7 and RGBA8 textures: reads jobs on stdin, writes the
// smaller textures on stdout, RGBA8 as RGBA8, the others as ASTC or in
// their own format
// (tools/host/o2n_pictures.py drives it). Uses Arm's astc-encoder (astcenc) as
// a library.
//
// stdin, little endian: u32 count, then for each texture ten u32
//   block width, block height, width, height, block height log2 (GOBs),
//   new width, new height, new block height log2, flags, data size
// and its data: one level, one layer, block-linear as Switch 2 files hold it.
//   flags: 1 = sRGB, 2 = the alpha channel is coverage; what the data is: 4 =
//   BC7, 8 = BC3 (blocks of 4x4), 16 = RGBA8 (blocks of 4x1), else ASTC; bits
//   8-15 and 16-23: the new texture's block width and height, 0 for the data's
//   own; bit 24: a BC7 or BC3 texture keeps its format
// stdout: for each texture, in order: u32 data size, float PSNR in dB of the
// new texture against the shrunk picture it was made from, the data. A texture
// that keeps its size and format is not encoded again.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "astcenc.h"
#include "bcn_write.h"

namespace {

struct Job {
    uint32_t bx, by, w, h, bh, nw, nh, nbh, flags, len, nbx, nby;
    uint32_t kind; // BC7, BC3, RGBA8 or 0 for ASTC
    std::vector<uint8_t> in, out;
    float psnr = 0;
    bool keep = false; // the new texture has the data's BC format
    bool ok = false;
};

constexpr uint32_t SRGB = 1, COVERAGE = 2, BC7 = 4, BC3 = 8, RGBA8 = 16;

[[noreturn]] void die(const char *what)
{
    std::fprintf(stderr, "o2n-astc: %s\n", what);
    std::exit(1);
}

// Where the 16-byte block (x bytes, y rows) lies in a block-linear level, in
// the Switch 2's order inside a GOB (the X1 has offset bits 5 and 6 swapped;
// the runtime exchanges them when the game makes the texture).
size_t tile_at(uint32_t x, uint32_t y, uint32_t pitch_gobs, uint32_t bh)
{
    const uint32_t rows = 8u << bh;
    const size_t block = size_t(y / rows) * pitch_gobs + x / 64;
    const uint32_t gob = ((x % 64) / 32) << 8 | ((y % 8) / 4) << 7 | ((x % 32) / 16) << 6 |
                         (y % 4) << 4 | x % 16;
    return (block << (9 + bh)) + (size_t(y % rows / 8) << 9) + gob;
}

struct Shape {
    uint32_t cols, rows, pitch;
    size_t size;
};

Shape shape(uint32_t w, uint32_t h, uint32_t bx, uint32_t by, uint32_t bh)
{
    Shape s;
    s.cols = (w + bx - 1) / bx;
    s.rows = (h + by - 1) / by;
    s.pitch = (s.cols * 16 + 63) / 64;
    const uint32_t tall = 8u << bh;
    s.size = (size_t((s.rows + tall - 1) / tall) * s.pitch) << (9 + bh);
    return s;
}

float to_linear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float to_srgb(float v)
{
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

// Catmull-Rom, widened by the scale: sharp, with little ringing.
float kernel(float x)
{
    x = std::fabs(x);
    if (x < 1) {
        return (1.5f * x - 2.5f) * x * x + 1;
    }
    return x < 2 ? ((-0.5f * x + 2.5f) * x - 4) * x + 2 : 0;
}

struct Taps {
    int first;
    std::vector<float> w;
};

std::vector<Taps> taps(uint32_t from, uint32_t to)
{
    std::vector<Taps> r(to);
    const float step = float(from) / float(to), wide = std::max(step, 1.0f);
    for (uint32_t i = 0; i < to; i++) {
        const float mid = (float(i) + 0.5f) * step - 0.5f;
        const int a = int(std::ceil(mid - 2 * wide)), b = int(std::floor(mid + 2 * wide));
        r[i].first = a;
        float sum = 0;
        for (int k = a; k <= b; k++) {
            r[i].w.push_back(kernel((float(k) - mid) / wide));
            sum += r[i].w.back();
        }
        for (float &w : r[i].w) {
            w /= sum;
        }
    }
    return r;
}

// In two passes, rows then columns. Transparent texels keep their colour
// out of what shows: where alpha is coverage, colour is weighted by it.
void shrink(const std::vector<uint8_t> &src, uint32_t w, uint32_t h, std::vector<uint8_t> &dst,
            uint32_t nw, uint32_t nh, uint32_t flags)
{
    float lin[256];
    for (int i = 0; i < 256; i++) {
        lin[i] = flags & SRGB ? to_linear(float(i) / 255) : float(i) / 255;
    }
    const auto tx = taps(w, nw), ty = taps(h, nh);
    // Rows first: nw x h, colour times alpha, plain colour, alpha.
    std::vector<float> mid(size_t(nw) * h * 7);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *row = &src[size_t(y) * w * 4];
        for (uint32_t x = 0; x < nw; x++) {
            float s[7] = {};
            for (size_t k = 0; k < tx[x].w.size(); k++) {
                const int at = std::clamp(tx[x].first + int(k), 0, int(w) - 1);
                const float f = tx[x].w[k], a = float(row[at * 4 + 3]) / 255;
                for (int c = 0; c < 3; c++) {
                    const float v = lin[row[at * 4 + c]];
                    s[c] += f * v * a;
                    s[3 + c] += f * v;
                }
                s[6] += f * a;
            }
            std::memcpy(&mid[(size_t(y) * nw + x) * 7], s, sizeof(s));
        }
    }
    dst.resize(size_t(nw) * nh * 4);
    for (uint32_t y = 0; y < nh; y++) {
        for (uint32_t x = 0; x < nw; x++) {
            float s[7] = {};
            for (size_t k = 0; k < ty[y].w.size(); k++) {
                const int at = std::clamp(ty[y].first + int(k), 0, int(h) - 1);
                const float *m = &mid[(size_t(at) * nw + x) * 7];
                for (int c = 0; c < 7; c++) {
                    s[c] += ty[y].w[k] * m[c];
                }
            }
            uint8_t *out = &dst[(size_t(y) * nw + x) * 4];
            // Where nothing shows, the plain colour: the GPU's filter reads it
            // at the edge of what does.
            const bool cover = flags & COVERAGE && s[6] > 1.0f / 255;
            for (int c = 0; c < 3; c++) {
                float v = std::clamp(cover ? s[c] / s[6] : s[3 + c], 0.0f, 1.0f);
                v = flags & SRGB ? to_srgb(v) : v;
                out[c] = uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255));
            }
            out[3] = uint8_t(std::lround(std::clamp(s[6], 0.0f, 1.0f) * 255));
        }
    }
}

class Codec {
public:
    ~Codec()
    {
        for (auto &c : ctx) {
            astcenc_context_free(c.second);
        }
    }
    bool decode(const std::vector<uint8_t> &d, uint32_t w, uint32_t h, uint32_t bx, uint32_t by,
                uint32_t flags, std::vector<uint8_t> &px)
    {
        astcenc_context *c = get(bx, by, flags);
        px.resize(size_t(w) * h * 4);
        void *slice = px.data();
        astcenc_image img{w, h, 1, ASTCENC_TYPE_U8, &slice};
        const bool ok = c && astcenc_decompress_image(c, d.data(), d.size(), &img, &SWZ, 0) ==
                                 ASTCENC_SUCCESS;
        if (c) {
            astcenc_decompress_reset(c);
        }
        return ok;
    }
    bool encode(std::vector<uint8_t> &px, uint32_t w, uint32_t h, uint32_t bx, uint32_t by,
                uint32_t flags, std::vector<uint8_t> &d)
    {
        astcenc_context *c = get(bx, by, flags);
        d.resize(size_t((w + bx - 1) / bx) * ((h + by - 1) / by) * 16);
        void *slice = px.data();
        astcenc_image img{w, h, 1, ASTCENC_TYPE_U8, &slice};
        const bool ok = c && astcenc_compress_image(c, &img, &SWZ, d.data(), d.size(), 0) ==
                                 ASTCENC_SUCCESS;
        if (c) {
            astcenc_compress_reset(c);
        }
        return ok;
    }

private:
    static constexpr astcenc_swizzle SWZ{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B,
                                         ASTCENC_SWZ_A};
    std::map<uint32_t, astcenc_context *> ctx;
    astcenc_context *get(uint32_t bx, uint32_t by, uint32_t flags)
    {
        const uint32_t key = bx << 16 | by << 8 | flags;
        auto it = ctx.find(key);
        if (it != ctx.end()) {
            return it->second;
        }
        astcenc_config cfg{};
        astcenc_context *c = nullptr;
        const unsigned f = flags & COVERAGE ? ASTCENC_FLG_USE_ALPHA_WEIGHT : 0;
        if (astcenc_config_init(flags & SRGB ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR, bx, by, 1,
                                ASTCENC_PRE_THOROUGH, f, &cfg) != ASTCENC_SUCCESS ||
            astcenc_context_alloc(&cfg, 1, &c, nullptr) != ASTCENC_SUCCESS) {
            c = nullptr;
        }
        ctx[key] = c;
        return c;
    }
};
constexpr astcenc_swizzle Codec::SWZ;

// BC7, BC3 or RGBA8 data to texels.
void read_blocks(const std::vector<uint8_t> &d, uint32_t kind, uint32_t w, uint32_t h,
                 std::vector<uint8_t> &px)
{
    const uint32_t cols = (w + 3) / 4, tall = kind == RGBA8 ? 1 : 4;
    px.resize(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y += tall) {
        for (uint32_t x = 0; x < w; x += 4) {
            uint8_t t[64];
            const uint8_t *from = &d[(size_t(y / tall) * cols + x / 4) * 16];
            if (kind == RGBA8) {
                std::memcpy(t, from, 16);
            } else {
                (kind == BC7 ? bcn::bc7 : bcn::bc3)(from, t);
            }
            for (uint32_t r = 0; r < std::min(tall, h - y); r++) {
                std::memcpy(&px[(size_t(y + r) * w + x) * 4], t + 16 * r, std::min(4u, w - x) * 4);
            }
        }
    }
}

void write_blocks(const std::vector<uint8_t> &px, uint32_t kind, uint32_t w, uint32_t h,
                  bool cover, std::vector<uint8_t> &d)
{
    const uint32_t cols = (w + 3) / 4;
    d.resize(size_t(cols) * ((h + 3) / 4) * 16);
    for (uint32_t y = 0; y < h; y += 4) {
        for (uint32_t x = 0; x < w; x += 4) {
            uint8_t t[64];
            for (uint32_t i = 0; i < 16; i++) { // past the edge: the edge's texels
                std::memcpy(t + 4 * i, &px[(size_t(std::min(y + i / 4, h - 1)) * w +
                                            std::min(x + i % 4, w - 1)) * 4], 4);
            }
            (kind == BC7 ? bcn::bc7_write : bcn::bc3_write)(
                t, cover, &d[(size_t(y / 4) * cols + x / 4) * 16]);
        }
    }
}

void run(Job &j, Codec &codec)
{
    const Shape a = shape(j.w, j.h, j.bx, j.by, j.bh), b = shape(j.nw, j.nh, j.nbx, j.nby, j.nbh);
    if (a.size > j.in.size()) {
        return;
    }
    std::vector<uint8_t> flat(size_t(a.cols) * a.rows * 16), px, small, back, enc;
    for (uint32_t y = 0; y < a.rows; y++) {
        for (uint32_t x = 0; x < a.cols; x++) {
            std::memcpy(&flat[(size_t(y) * a.cols + x) * 16],
                        &j.in[tile_at(x * 16, y, a.pitch, j.bh)], 16);
        }
    }
    const bool same = j.nw == j.w && j.nh == j.h;
    if (same && (!j.kind || j.kind == RGBA8) && j.nbx == j.bx && j.nby == j.by) {
        enc = flat; // only the layout changes
        j.psnr = 99;
    } else {
        if (j.kind) {
            read_blocks(flat, j.kind, j.w, j.h, px);
        } else if (!codec.decode(flat, j.w, j.h, j.bx, j.by, j.flags, px)) {
            return;
        }
        if (same) {
            small = px;
        } else {
            shrink(px, j.w, j.h, small, j.nw, j.nh, j.flags);
        }
        if (j.kind == RGBA8) {
            enc.resize(size_t(b.cols) * b.rows * 16);
            for (uint32_t y = 0; y < j.nh; y++) {
                std::memcpy(&enc[size_t(y) * b.cols * 16], &small[size_t(y) * j.nw * 4],
                            size_t(j.nw) * 4);
            }
            back = small;
        } else if (j.keep) {
            write_blocks(small, j.kind, j.nw, j.nh, j.flags & COVERAGE, enc);
            read_blocks(enc, j.kind, j.nw, j.nh, back);
        } else if (!codec.encode(small, j.nw, j.nh, j.nbx, j.nby, j.flags, enc) ||
                   !codec.decode(enc, j.nw, j.nh, j.nbx, j.nby, j.flags, back)) {
            return;
        }
        // As shown: colour counts as far as it is covered.
        double err = 0;
        for (size_t i = 0; i < small.size(); i += 4) {
            const double cover = j.flags & COVERAGE ? double(small[i + 3]) / 255 : 1;
            for (int c = 0; c < 4; c++) {
                const double d = (double(small[i + c]) - back[i + c]) * (c < 3 ? cover : 1);
                err += d * d;
            }
        }
        j.psnr = float(err > 0 ? 10 * std::log10(65025.0 * double(small.size()) / err) : 99);
    }
    j.out.assign(b.size, 0);
    for (uint32_t y = 0; y < b.rows; y++) {
        for (uint32_t x = 0; x < b.cols; x++) {
            std::memcpy(&j.out[tile_at(x * 16, y, b.pitch, j.nbh)],
                        &enc[(size_t(y) * b.cols + x) * 16], 16);
        }
    }
    j.ok = true;
}

#include "pswf.h"

} // namespace

int main(int argc, char **argv)
{
    if (argc > 1 && !std::strcmp(argv[1], "--pswf")) {
        return pswf::main(argc, argv);
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    uint32_t n = 0;
    if (std::fread(&n, 4, 1, stdin) != 1 || n > 1u << 16) {
        die("no jobs on stdin");
    }
    std::vector<Job> jobs(n);
    for (Job &j : jobs) {
        uint32_t f[10];
        if (std::fread(f, 4, 10, stdin) != 10) {
            die("the jobs end early");
        }
        j.bx = f[0], j.by = f[1], j.w = f[2], j.h = f[3], j.bh = f[4];
        j.nw = f[5], j.nh = f[6], j.nbh = f[7], j.flags = f[8] & 0xff, j.len = f[9];
        j.nbx = f[8] >> 8 & 0xff ? f[8] >> 8 & 0xff : j.bx;
        j.nby = f[8] >> 16 & 0xff ? f[8] >> 16 & 0xff : j.by;
        j.kind = j.flags & (BC7 | BC3 | RGBA8);
        j.keep = f[8] >> 24 & 1;
        j.flags &= SRGB | COVERAGE;
        const auto side = [](uint32_t v) { return v > 0 && v <= 16384; };
        const auto foot = [](uint32_t x, uint32_t y) {
            return x >= 4 && x <= 12 && y >= 4 && y <= 12;
        };
        const bool shapes = j.kind == RGBA8 ? j.bx == 4 && j.by == 1 && j.nbx == 4 && j.nby == 1
                            : j.kind        ? (j.kind == BC7 || j.kind == BC3) && j.bx == 4 &&
                                           j.by == 4 && foot(j.nbx, j.nby)
                                            : foot(j.bx, j.by) && foot(j.nbx, j.nby);
        const bool bc = j.kind == BC7 || j.kind == BC3;
        if (!side(j.w) || !side(j.h) || !side(j.nw) || !side(j.nh) || !shapes || j.bh > 5 ||
            (j.keep && (!bc || j.nbx != 4 || j.nby != 4)) ||
            j.nbh > 5 || j.nw > j.w || j.nh > j.h || j.len > 1u << 30) {
            die("a job is not valid");
        }
        j.in.resize(j.len);
        if (std::fread(j.in.data(), 1, j.len, stdin) != j.len) {
            die("the jobs end early");
        }
    }
    std::vector<size_t> order(n);
    for (size_t i = 0; i < n; i++) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return jobs[a].len > jobs[b].len; // the long ones first
    });
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    const size_t want = std::max<size_t>(1, std::thread::hardware_concurrency());
    for (size_t t = 0; t < std::min(want, order.size()); t++) {
        pool.emplace_back([&] {
            Codec codec;
            for (size_t i; (i = next++) < order.size();) {
                run(jobs[order[i]], codec);
            }
        });
    }
    for (auto &t : pool) {
        t.join();
    }
    for (const Job &j : jobs) {
        if (!j.ok) {
            die("a texture could not be read or written");
        }
        const uint32_t len = uint32_t(j.out.size());
        if (std::fwrite(&len, 4, 1, stdout) != 1 || std::fwrite(&j.psnr, 4, 1, stdout) != 1 ||
            std::fwrite(j.out.data(), 1, len, stdout) != len) {
            die("cannot write the result");
        }
    }
    return std::fflush(stdout) == 0 ? 0 : 1;
}
