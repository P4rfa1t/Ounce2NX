// Mewgenics' Flash files (.pswf): draws their pictures again at a smaller
// size. o2n_astc.cpp includes this after its shrink().
//
// A file is a u32 with the unpacked length and one LZ4 block. Unpacked it
// starts with "PSWF" and holds the tags of a Flash file. A picture's tag
// (DefineBitsLossless, 20, or 36 with alpha): u16 tag << 6, u16 id, u16 width,
// u16 height, u32 number, u32 length, data. The data is BC3 in rows of blocks,
// four levels one after the other. The picture lies in a border of 8 texels
// that repeats its edge; each side is then rounded up to 32, with the edge
// again. A shape names a place in a picture as a fraction of its size, so a
// picture may have any size.
#pragma once

namespace pswf {

constexpr uint32_t BORDER = 8, STEP = 32, LEVELS = 4;

inline uint32_t u16(const uint8_t *p) { return p[0] | uint32_t(p[1]) << 8; }
inline uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }
inline void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = uint8_t(v >> 8 * i);
    }
}

inline uint32_t outer(uint32_t v) { return (v + 2 * BORDER + STEP - 1) / STEP * STEP; }

inline size_t data_size(uint32_t w, uint32_t h)
{
    size_t n = 0;
    for (uint32_t k = 0; k < LEVELS; k++) {
        n += size_t(outer(w) >> k) * (outer(h) >> k);
    }
    return n;
}

// --- LZ4 -----------------------------------------------------------------------

inline bool unpack(const uint8_t *s, size_t n, std::vector<uint8_t> &out, size_t size)
{
    out.resize(size);
    size_t i = 0, o = 0;
    const auto length = [&](size_t v) {
        if (v == 15) {
            uint8_t b = 255;
            while (b == 255 && i < n) {
                b = s[i++];
                v += b;
            }
        }
        return v;
    };
    while (i < n) {
        const uint8_t token = s[i++];
        size_t k = length(token >> 4);
        if (k > n - i || k > size - o) {
            return false;
        }
        std::memcpy(&out[o], s + i, k);
        i += k;
        o += k;
        if (i == n) {
            return o == size;
        }
        if (n - i < 2) {
            return false;
        }
        const size_t back = u16(s + i);
        i += 2;
        k = length(token & 15) + 4;
        if (!back || back > o || k > size - o) {
            return false;
        }
        for (; k; k--, o++) {
            out[o] = out[o - back];
        }
    }
    return false;
}

class Packer {
public:
    explicit Packer(const std::vector<uint8_t> &data) : d(data), head(1 << 17, NONE), prev(1 << 16)
    {
    }

    std::vector<uint8_t> pack()
    {
        const size_t n = d.size();
        size_t i = 0, from = 0;
        // The last match starts 12 bytes before the end, the last 5 are plain.
        while (n > 12 && i < n - 12) {
            Match m = find(i);
            if (m.len < 4) {
                i++;
                continue;
            }
            for (Match next; i + 1 < n - 12 && m.len < NICE; m = next, i++) {
                next = find(i + 1);
                if (next.len <= m.len) {
                    break;
                }
            }
            while (i > from && m.at && d[i - 1] == d[m.at - 1]) {
                i--, m.at--, m.len++;
            }
            put(from, i - from, i - m.at, m.len);
            i += m.len;
            from = i;
        }
        put(from, n - from, 0, 0);
        return std::move(out);
    }

private:
    struct Match {
        size_t at = 0, len = 0;
    };
    static constexpr uint32_t NONE = 0xffffffff;
    static constexpr size_t NICE = 4096; // long enough to stop looking
    static constexpr int TRIES = 256;

    Match find(size_t p)
    {
        for (; done <= p; done++) {
            uint32_t &h = head[u32(&d[done]) * 2654435761u >> 15];
            prev[done & 0xffff] = h;
            h = uint32_t(done);
        }
        Match best;
        const size_t most = d.size() - 5 - p;
        uint32_t c = prev[p & 0xffff];
        for (int t = 0; t < TRIES && c != NONE && p - c < 0xffff; t++, c = prev[c & 0xffff]) {
            if (best.len < most && d[c + best.len] == d[p + best.len]) {
                size_t k = 0;
                while (k < most && d[c + k] == d[p + k]) {
                    k++;
                }
                if (k > best.len) {
                    best.at = c;
                    best.len = k;
                    if (k >= NICE) {
                        break;
                    }
                }
            }
        }
        return best;
    }

    void length(size_t v)
    {
        for (; v >= 255; v -= 255) {
            out.push_back(255);
        }
        out.push_back(uint8_t(v));
    }

    void put(size_t at, size_t plain, size_t back, size_t match)
    {
        const size_t m = back ? match - 4 : 0;
        out.push_back(uint8_t(std::min<size_t>(plain, 15) << 4 | std::min<size_t>(m, 15)));
        if (plain >= 15) {
            length(plain - 15);
        }
        out.insert(out.end(), d.begin() + ptrdiff_t(at), d.begin() + ptrdiff_t(at + plain));
        if (back) {
            out.push_back(uint8_t(back));
            out.push_back(uint8_t(back >> 8));
            if (m >= 15) {
                length(m - 15);
            }
        }
    }

    const std::vector<uint8_t> &d;
    std::vector<uint32_t> head, prev;
    std::vector<uint8_t> out;
    size_t done = 0;
};

// --- Pictures ------------------------------------------------------------------

struct Picture {
    size_t at, len; // of its width, height, number, length and data; at last what it saves
    uint32_t w, h, nw, nh, number;
    std::vector<uint8_t> data;
    float psnr = 99;
};

// The pictures of an unpacked file whose longest side is at least least.
inline std::vector<Picture> pictures(const std::vector<uint8_t> &d, uint32_t num, uint32_t den,
                                     uint32_t least)
{
    std::vector<Picture> out;
    for (size_t i = 4; i + 16 <= d.size(); i++) {
        if (d[i] || (d[i + 1] != 20 >> 2 && d[i + 1] != 36 >> 2)) {
            continue;
        }
        const uint32_t w = u16(&d[i + 4]), h = u16(&d[i + 6]), len = u32(&d[i + 12]);
        if (!w || !h || w > 16384 || h > 16384 || len != data_size(w, h) ||
            len > d.size() - i - 16) {
            continue;
        }
        if (std::max(w, h) >= least) {
            Picture p;
            p.at = i + 4;
            p.len = 12 + size_t(len);
            p.w = w, p.h = h, p.number = u32(&d[i + 8]);
            p.nw = (w * num + den - 1) / den, p.nh = (h * num + den - 1) / den;
            if (data_size(p.nw, p.nh) < len) {
                out.push_back(std::move(p));
            }
        }
        i += 15 + size_t(len);
    }
    return out;
}

inline void half(const std::vector<uint8_t> &a, uint32_t w, uint32_t h, std::vector<uint8_t> &b)
{
    b.resize(size_t(w / 2) * (h / 2) * 4);
    for (uint32_t y = 0; y < h / 2; y++) {
        for (uint32_t x = 0; x < w / 2; x++) {
            const uint8_t *p = &a[(size_t(2 * y) * w + 2 * x) * 4], *q = p + size_t(w) * 4;
            const uint32_t cover = p[3] + p[7] + q[3] + q[7];
            uint8_t *t = &b[(size_t(y) * (w / 2) + x) * 4];
            for (int c = 0; c < 3; c++) {
                t[c] = uint8_t(cover ? (p[c] * p[3] + p[4 + c] * p[7] + q[c] * q[3] +
                                        q[4 + c] * q[7] + cover / 2) / cover
                                     : 0u);
            }
            t[3] = uint8_t((cover + 2) / 4);
        }
    }
}

inline void draw(const std::vector<uint8_t> &d, Picture &p)
{
    const uint32_t cols = outer(p.w) / 4, ow = outer(p.nw), oh = outer(p.nh);
    std::vector<uint8_t> px(size_t(p.w) * p.h * 4), small, now(size_t(ow) * oh * 4), next;
    const uint8_t *from = &d[p.at + 12];
    for (uint32_t by = BORDER / 4; by * 4 < BORDER + p.h; by++) {
        for (uint32_t bx = BORDER / 4; bx * 4 < BORDER + p.w; bx++) {
            uint8_t t[64];
            bcn::bc3(from + (size_t(by) * cols + bx) * 16, t);
            for (uint32_t i = 0; i < 16; i++) {
                const uint32_t x = bx * 4 + i % 4 - BORDER, y = by * 4 + i / 4 - BORDER;
                if (x < p.w && y < p.h) {
                    std::memcpy(&px[(size_t(y) * p.w + x) * 4], t + 4 * i, 4);
                }
            }
        }
    }
    shrink(px, p.w, p.h, small, p.nw, p.nh, SRGB | COVERAGE);
    const auto edge = [](uint32_t v, uint32_t n) {
        return std::min(v > BORDER ? v - BORDER : 0, n - 1);
    };
    for (uint32_t y = 0; y < oh; y++) {
        for (uint32_t x = 0; x < ow; x++) {
            std::memcpy(&now[(size_t(y) * ow + x) * 4],
                        &small[(size_t(edge(y, p.nh)) * p.nw + edge(x, p.nw)) * 4], 4);
        }
    }
    p.data.resize(data_size(p.nw, p.nh));
    size_t at = 0;
    for (uint32_t k = 0; k < LEVELS; k++) {
        const uint32_t w = ow >> k, h = oh >> k;
        double err = 0;
        for (uint32_t y = 0; y < h; y += 4) {
            for (uint32_t x = 0; x < w; x += 4, at += 16) {
                uint8_t t[64], u[64];
                for (uint32_t r = 0; r < 4; r++) {
                    std::memcpy(t + 16 * r, &now[(size_t(y + r) * w + x) * 4], 16);
                }
                bcn::bc3_write(t, true, &p.data[at]);
                bcn::bc3(&p.data[at], u);
                for (int i = 0; i < 64; i++) {
                    const double c = (t[i] - u[i]) * (i % 4 < 3 ? t[i | 3] / 255.0 : 1.0);
                    err += c * c;
                }
            }
        }
        if (!k && err > 0) {
            p.psnr = float(10 * std::log10(65025.0 * double(now.size()) / err));
        }
        if (k + 1 < LEVELS) {
            half(now, w, h, next);
            now.swap(next);
        }
    }
}

inline bool read_file(const char *path, std::vector<uint8_t> &d)
{
    std::FILE *f = std::fopen(path, "rb");
    if (!f) {
        return false;
    }
    std::vector<uint8_t> part(1 << 20);
    for (size_t n; (n = std::fread(part.data(), 1, part.size(), f)) > 0;) {
        d.insert(d.end(), part.begin(), part.begin() + ptrdiff_t(n));
    }
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

// o2n-astc --pswf <num> <den> <least> <in> <out>: the pictures from least
// texels on at num/den of their size. Prints the file's unpacked bytes before
// and after, then a line for each picture: its number, width and height, the
// new ones, the bytes less and the PSNR. Without a picture it writes nothing.
inline int main(int argc, char **argv)
{
    if (argc != 7) {
        die("usage: o2n-astc --pswf <num> <den> <least> <in> <out>");
    }
    const auto number = [&](int i) { return uint32_t(std::strtoul(argv[i], nullptr, 10)); };
    const uint32_t num = number(2), den = number(3), least = number(4);
    std::vector<uint8_t> z, d;
    if (!num || num > den || den > 65536) {
        die("not a size");
    }
    if (!read_file(argv[5], z) || z.size() < 8 || !unpack(&z[4], z.size() - 4, d, u32(z.data())) ||
        d.size() < 16 || std::memcmp(d.data(), "PSWF\1", 5)) {
        die("not a .pswf file");
    }
    std::vector<uint8_t>().swap(z);
    std::vector<Picture> all = pictures(d, num, den, least);
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    const size_t want = std::max<size_t>(1, std::thread::hardware_concurrency());
    for (size_t t = 0; t < std::min(want, all.size()); t++) {
        pool.emplace_back([&] {
            for (size_t i; (i = next++) < all.size();) {
                draw(d, all[i]);
            }
        });
    }
    for (auto &t : pool) {
        t.join();
    }
    std::vector<uint8_t> out;
    const size_t before = d.size();
    size_t from = 0;
    for (Picture &p : all) {
        out.insert(out.end(), d.begin() + ptrdiff_t(from), d.begin() + ptrdiff_t(p.at));
        uint8_t head[12];
        put32(head, p.nw | p.nh << 16);
        std::memcpy(head + 4, &d[p.at + 4], 4);
        put32(head + 8, uint32_t(p.data.size()));
        out.insert(out.end(), head, head + 12);
        out.insert(out.end(), p.data.begin(), p.data.end());
        from = p.at + p.len;
        p.len -= 12 + p.data.size();
        std::vector<uint8_t>().swap(p.data);
    }
    if (!all.empty()) {
        out.insert(out.end(), d.begin() + ptrdiff_t(from), d.end());
        std::vector<uint8_t>().swap(d);
        std::vector<uint8_t> packed = Packer(out).pack(), back;
        if (!unpack(packed.data(), packed.size(), back, out.size()) || back != out) {
            die("the new file does not read back");
        }
        uint8_t size[4];
        put32(size, uint32_t(out.size()));
        std::FILE *f = std::fopen(argv[6], "wb");
        if (!f || std::fwrite(size, 1, 4, f) != 4 ||
            std::fwrite(packed.data(), 1, packed.size(), f) != packed.size() || std::fclose(f)) {
            die("cannot write the new file");
        }
    }
    std::printf("%llu %llu\n", static_cast<unsigned long long>(before),
                static_cast<unsigned long long>(all.empty() ? before : out.size()));
    for (const Picture &p : all) {
        std::printf("%u %u %u %u %u %llu %.1f\n", p.number, p.w, p.h, p.nw, p.nh,
                    static_cast<unsigned long long>(p.len), double(p.psnr));
    }
    return std::fflush(stdout) == 0 ? 0 : 1;
}

} // namespace pswf
