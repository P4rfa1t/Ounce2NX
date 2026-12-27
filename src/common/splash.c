/* The packed title's start screen: layout, timing and frames
   (o2n/splash.h). Launcher main thread only. */

#include "o2n/splash.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_truetype.h"

/* Sizes (TrueType): the em of each line, in pixels. */
#define HINT_EM 30.0f
#define LINE2_EM 21.0f
#define LOGO_EM 24.0f
#define LOGO_TRACKING 1.5f /* extra space between the letters of "Ounce2NX" */
#define JUMP_EM 0.30f      /* a jump's height, in ems of the corner word */
#define MARK_CAPS 1.36f    /* a button mark's diameter, in capital heights */

/* Where things are: the first line's baseline a little above the middle,
   the second below it, "Ounce2NX" in the bottom-right corner. */
#define HINT_BASELINE 352
#define LINE2_GAP 42 /* baseline to baseline */
#define LOGO_RIGHT 48
#define LOGO_BOTTOM 44
#define LINE_MAX_W 1200
#define PAD 2 /* empty pixels around each mask */

/* Timing, in seconds. */
#define FADE_IN 0.30
#define RISE 0.45 /* the text rises into place while it fades in */
#define RISE_PX 8.0f
#define FADE_OUT 0.30
#define LEAVE_FADE 0.20
#define WAVE_START 0.10 /* the first letter's first jump */
#define WAVE_STAGGER 0.09 /* from one letter's jump to the next one's */
#define WAVE_HOP 0.36   /* one jump, up and down */
/* From one wave to the next: the last letter lands before the first jumps
   again. */
#define WAVE_PERIOD 1.20

/* Colours: the settings app's text colour and mint accent. */
#define TEXT_R 242
#define TEXT_G 244
#define TEXT_B 247
#define LINE2_ALPHA 0.52f
#define ACCENT_R 61
#define ACCENT_G 220
#define ACCENT_B 180
#define LOGO_R 112
#define LOGO_G 117
#define LOGO_B 126

/* Light text on black looks thinner than it is when its coverage is
   blended as is; a gamma below 1 gives the edges back their weight. */
#define COVERAGE_GAMMA 0.80

#define MAX_ITEMS 200

typedef struct {
    bool tt;
    stbtt_fontinfo info;
    float scale; /* font units to pixels (TrueType) */
    int k;       /* pixels per font pixel (16x16 font) */
    const O2nFont *bm;
    float ascent, descent, cap; /* pixels; descent below 0 */
} Face;

typedef struct {
    uint32_t cp; /* 1 and 2: the + and - marks */
    int glyph;
    float x, w; /* where it starts and its advance */
} Item;

static uint8_t g_gamma[256];

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static float smooth(float v)
{
    v = clampf(v, 0.0f, 1.0f);
    return v * v * (3.0f - 2.0f * v);
}

static void mask_free(O2nSplashMask *m)
{
    free(m->a);
    memset(m, 0, sizeof(*m));
}

static bool mask_alloc(O2nSplashMask *m, int w, int h)
{
    m->w = w;
    m->h = h;
    m->a = calloc((size_t)w * (size_t)h, 1);
    return m->a != NULL;
}

/* The next code point of a UTF-8 string (U+FFFD for a bad sequence). */
static uint32_t utf8_next(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t c = *s++;
    int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (c >= 0x80 && c < 0xc0) {
        c = 0xfffd;
    } else if (more) {
        c &= 0x3fu >> more;
        for (int i = 0; i < more; i++, s++) {
            if ((*s & 0xc0) != 0x80) {
                c = 0xfffd;
                break;
            }
            c = c << 6 | (*s & 0x3fu);
        }
    }
    *p = (const char *)s;
    return c;
}

static bool face_tt(Face *f, const void *ttf, size_t size, float em)
{
    memset(f, 0, sizeof(*f));
    const unsigned char *d = ttf;
    if (!d || size < 12) {
        return false;
    }
    int off = stbtt_GetFontOffsetForIndex(d, 0);
    if (off < 0 || (size_t)off >= size || !stbtt_InitFont(&f->info, d, off)) {
        return false;
    }
    f->tt = true;
    f->scale = stbtt_ScaleForMappingEmToPixels(&f->info, em);
    int asc, desc, gap, x0, y0, x1, y1;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    f->ascent = (float)asc * f->scale;
    f->descent = (float)desc * f->scale;
    if (stbtt_GetCodepointBox(&f->info, 'H', &x0, &y0, &x1, &y1)) {
        f->cap = (float)y1 * f->scale;
    } else {
        f->cap = 0.7f * em;
    }
    return f->ascent > 0.0f;
}

/* The 16x16 console font at k pixels per font pixel. Its glyphs sit on a
   baseline about three rows above the cell's bottom. */
static void face_bitmap(Face *f, const O2nFont *bm, int k)
{
    memset(f, 0, sizeof(*f));
    f->bm = bm;
    f->k = k;
    f->ascent = 13.0f * (float)k;
    f->descent = -3.0f * (float)k;
    f->cap = 10.0f * (float)k;
}

/* The items of a line and their places; the line's width. */
static size_t lay_out(const Face *f, const char *text, float tracking, Item *it, float *width)
{
    size_t n = 0;
    float x = 0.0f;
    int prev = 0;
    const float mark = f->tt ? MARK_CAPS * f->cap : 14.0f * (float)f->k;
    while (*text && n < MAX_ITEMS) {
        uint32_t c = utf8_next(&text);
        Item *t = &it[n];
        t->cp = c;
        t->glyph = 0;
        if (c == 1 || c == 2) {
            t->x = x;
            t->w = mark;
            prev = 0;
        } else if (f->tt) {
            int g = stbtt_FindGlyphIndex(&f->info, (int)c);
            if (!g && c == 0x2212) {
                g = stbtt_FindGlyphIndex(&f->info, '-');
            }
            if (!g) {
                g = stbtt_FindGlyphIndex(&f->info, '?');
            }
            int adv, lsb;
            stbtt_GetGlyphHMetrics(&f->info, g, &adv, &lsb);
            if (prev) {
                x += (float)stbtt_GetGlyphKernAdvance(&f->info, prev, g) * f->scale;
            }
            t->glyph = g;
            t->x = x;
            t->w = (float)adv * f->scale + tracking;
            prev = g;
        } else {
            /* The console font is ASCII; Latin-1 letters lose their marks. */
            static const char latin1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
            if (c >= 0xc0 && c <= 0xff) {
                c = (uint32_t)latin1[c - 0xc0];
            }
            if (c < 0x20 || c > 0x7e || c < f->bm->first || c >= f->bm->first + f->bm->count) {
                c = '?';
            }
            t->glyph = (int)(c - f->bm->first);
            t->x = x;
            t->w = (float)(O2N_GLYPH_W * (uint32_t)f->k) + tracking;
        }
        x += t->w;
        n++;
    }
    *width = n ? x - tracking : 0.0f;
    return n;
}

/* Signed distance from p to a box of half sizes (hx, hy) with fully round
   ends: below 0 inside. */
static float round_box(float px, float py, float hx, float hy)
{
    float r = hx < hy ? hx : hy;
    float qx = fabsf(px) - (hx - r), qy = fabsf(py) - (hy - r);
    float ox = qx > 0.0f ? qx : 0.0f, oy = qy > 0.0f ? qy : 0.0f;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0.0f ? in : 0.0f) - r;
}

/* A button mark: a disc of diameter d with + (plus) or - cut out of it. */
static bool make_mark(O2nSplashMask *m, float d, bool plus)
{
    int size = (int)ceilf(d) + 2 * PAD;
    if (!mask_alloc(m, size, size)) {
        return false;
    }
    float c = (float)size * 0.5f, r = d * 0.5f;
    float bar = fmaxf(1.6f, d * 0.115f), len = d * 0.50f;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            float px = (float)x + 0.5f - c, py = (float)y + 0.5f - c;
            float disc = sqrtf(px * px + py * py) - r;
            float sym = round_box(px, py, len * 0.5f, bar * 0.5f);
            if (plus) {
                sym = fminf(sym, round_box(px, py, bar * 0.5f, len * 0.5f));
            }
            float dist = fmaxf(disc, -sym);
            m->a[y * size + x] = (uint8_t)lrintf(255.0f * clampf(0.5f - dist, 0.0f, 1.0f));
        }
    }
    return true;
}

static void add_coverage(O2nSplashMask *m, int x, int y, const uint8_t *src, int w, int h,
                         int stride)
{
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= m->h) {
            continue;
        }
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= m->w || !src[j * stride + i]) {
                continue;
            }
            unsigned v = m->a[yy * m->w + xx] + src[j * stride + i];
            m->a[yy * m->w + xx] = (uint8_t)(v > 255 ? 255 : v);
        }
    }
}

/* Rasterises a line into m (its glyphs only; the marks' places go to
   marks[0] and marks[1] when given), starting shift (0 to 1) pixels from
   the left. m's x and y are left to the caller; *baseline: the baseline's
   row in m. */
static bool make_line(O2nSplashMask *m, const Face *f, const char *text, float tracking,
                      O2nSplashMask *marks, int *baseline, float shift0)
{
    static Item it[MAX_ITEMS];
    float width;
    size_t n = lay_out(f, text, tracking, it, &width);
    int top = (int)ceilf(f->ascent);
    *baseline = PAD + top;
    if (!mask_alloc(m, (int)ceilf(width) + 2 * PAD + 1, top + (int)ceilf(-f->descent) + 2 * PAD)) {
        return false;
    }
    uint8_t *scratch = NULL;
    int sw = 0, sh = 0;
    if (f->tt) {
        int x0, y0, x1, y1;
        stbtt_GetFontBoundingBox(&f->info, &x0, &y0, &x1, &y1);
        sw = (int)ceilf((float)(x1 - x0) * f->scale) + 4;
        sh = (int)ceilf((float)(y1 - y0) * f->scale) + 4;
        scratch = malloc((size_t)sw * (size_t)sh);
        if (!scratch) {
            mask_free(m);
            return false;
        }
    }
    int mark_i = 0;
    for (size_t k = 0; k < n; k++) {
        const Item *t = &it[k];
        float x = (float)PAD + shift0 + t->x;
        if (t->cp == 1 || t->cp == 2) {
            if (marks && mark_i < 2) {
                O2nSplashMask *mk = &marks[mark_i++];
                if (!make_mark(mk, t->w, t->cp == 1)) {
                    free(scratch);
                    return false;
                }
                /* Centred on the capitals' middle. */
                mk->x = (int)lrintf(x + t->w * 0.5f - (float)mk->w * 0.5f);
                mk->y = (int)lrintf((float)*baseline - f->cap * 0.5f - (float)mk->h * 0.5f);
            }
            continue;
        }
        if (f->tt) {
            float ix = floorf(x), shift = x - ix;
            int gx0, gy0, gx1, gy1;
            stbtt_GetGlyphBitmapBoxSubpixel(&f->info, t->glyph, f->scale, f->scale, shift, 0.0f,
                                            &gx0, &gy0, &gx1, &gy1);
            int gw = gx1 - gx0, gh = gy1 - gy0;
            if (gw <= 0 || gh <= 0 || gw > sw || gh > sh) {
                continue;
            }
            memset(scratch, 0, (size_t)gw * (size_t)gh);
            stbtt_MakeGlyphBitmapSubpixel(&f->info, scratch, gw, gh, gw, f->scale, f->scale,
                                          shift, 0.0f, t->glyph);
            add_coverage(m, (int)ix + gx0, *baseline + gy0, scratch, gw, gh, gw);
        } else {
            const uint16_t *rows = f->bm->glyphs + (size_t)t->glyph * O2N_GLYPH_H;
            int k2 = f->k, ox = (int)lrintf(x), oy = *baseline - 13 * k2;
            for (int r = 0; r < (int)O2N_GLYPH_H * k2; r++) {
                int yy = oy + r;
                if (yy < 0 || yy >= m->h) {
                    continue;
                }
                uint16_t bits = rows[r / k2];
                for (int c = 0; c < (int)O2N_GLYPH_W * k2; c++) {
                    int xx = ox + c;
                    if (xx >= 0 && xx < m->w && (bits & (0x8000u >> (c / k2)))) {
                        m->a[yy * m->w + xx] = 255;
                    }
                }
            }
        }
    }
    free(scratch);
    return true;
}

static void bake_gamma(O2nSplashMask *m)
{
    for (size_t i = 0, n = (size_t)m->w * (size_t)m->h; i < n; i++) {
        m->a[i] = g_gamma[m->a[i]];
    }
}

void o2n_splash_line2(char *out, size_t outsz, const char *game)
{
    if (game && game[0] && strlen(game) <= 64) {
        snprintf(out, outsz, O2N_SPLASH_STARTS, game);
    } else {
        snprintf(out, outsz, "%s", O2N_SPLASH_STARTS_ANY);
    }
}

void o2n_splash_free(O2nSplash *s)
{
    mask_free(&s->hint);
    mask_free(&s->line2);
    for (int i = 0; i < 2; i++) {
        mask_free(&s->mark[i]);
    }
    for (int i = 0; i < O2N_SPLASH_LETTERS; i++) {
        mask_free(&s->letter[i]);
    }
}

/* Puts a line's mask centred, with its baseline at row y. */
static void place_centred(O2nSplashMask *m, int baseline_in_mask, int y)
{
    m->x = (O2N_SPLASH_W - m->w) / 2;
    m->y = y - baseline_in_mask;
}

static int build(O2nSplash *s, const O2nSplashSetup *in, bool tt)
{
    Face hint, line2, logo;
    if (tt) {
        if (!face_tt(&hint, in->ttf, in->ttf_size, HINT_EM) ||
            !face_tt(&line2, in->ttf, in->ttf_size, LINE2_EM) ||
            !face_tt(&logo, in->ttf, in->ttf_size, LOGO_EM)) {
            return 1;
        }
    } else {
        face_bitmap(&hint, in->bitmap, 2);
        face_bitmap(&line2, in->bitmap, 1);
        face_bitmap(&logo, in->bitmap, 1);
    }
    s->ttf = tt;
    s->settings = in->settings;
    s->leave = -1.0;
    int base;

    /* The first line; in the 16x16 font at half size when too wide. */
    bool marks = in->settings && !in->line1;
    const char *first = in->line1      ? in->line1
                        : in->settings ? O2N_SPLASH_HINT
                                       : O2N_SPLASH_NO_SETTINGS;
    if (!make_line(&s->hint, &hint, first, 0.0f, marks ? s->mark : NULL, &base, 0.0f)) {
        return -1;
    }
    if (!tt && s->hint.w > LINE_MAX_W) {
        o2n_splash_free(s);
        face_bitmap(&hint, in->bitmap, 1);
        if (!make_line(&s->hint, &hint, first, 0.0f, marks ? s->mark : NULL, &base, 0.0f)) {
            return -1;
        }
    }
    bake_gamma(&s->hint);
    place_centred(&s->hint, base, HINT_BASELINE);
    for (int i = 0; i < 2 && marks; i++) {
        s->mark[i].x += s->hint.x;
        s->mark[i].y += s->hint.y;
    }

    /* The second line; without the name when it does not fit. */
    char text[160];
    if (in->line2) {
        snprintf(text, sizeof(text), "%s", in->line2);
    } else {
        o2n_splash_line2(text, sizeof(text), in->game);
    }
    if (!make_line(&s->line2, &line2, text, 0.0f, NULL, &base, 0.0f)) {
        return -1;
    }
    if (s->line2.w > LINE_MAX_W && !in->line2) {
        mask_free(&s->line2);
        if (!make_line(&s->line2, &line2, O2N_SPLASH_STARTS_ANY, 0.0f, NULL, &base, 0.0f)) {
            return -1;
        }
    }
    bake_gamma(&s->line2);
    place_centred(&s->line2, base, HINT_BASELINE + (tt ? LINE2_GAP : 40));

    /* "Ounce2NX": each letter its own mask, so that each can jump. */
    static Item it[MAX_ITEMS];
    float width;
    size_t n = lay_out(&logo, O2N_SPLASH_LOGO, tt ? LOGO_TRACKING : 0.0f, it, &width);
    int left = O2N_SPLASH_W - LOGO_RIGHT - (int)ceilf(width);
    int baseline = O2N_SPLASH_H - LOGO_BOTTOM;
    for (size_t i = 0; i < n && i < O2N_SPLASH_LETTERS; i++) {
        char one[2] = {(char)it[i].cp, 0};
        O2nSplashMask *m = &s->letter[i];
        float x = floorf(it[i].x);
        if (!make_line(m, &logo, one, 0.0f, NULL, &base, it[i].x - x)) {
            return -1;
        }
        bake_gamma(m);
        m->x = left + (int)x - PAD;
        m->y = baseline - base;
    }
    s->jump = tt ? JUMP_EM * LOGO_EM : 5.0f;
    return 0;
}

int o2n_splash_init(O2nSplash *s, const O2nSplashSetup *in, char *err, size_t errsz)
{
    memset(s, 0, sizeof(*s));
    if (!g_gamma[255]) {
        for (int i = 0; i < 256; i++) {
            g_gamma[i] = (uint8_t)lrint(255.0 * pow(i / 255.0, COVERAGE_GAMMA));
        }
    }
    int rc = 1;
    if (in->ttf) {
        rc = build(s, in, true);
        if (rc != 0) {
            o2n_splash_free(s);
        }
    }
    if (rc != 0 && in->bitmap) {
        rc = build(s, in, false);
    }
    if (rc != 0) {
        o2n_splash_free(s);
        snprintf(err, errsz, "%s", rc < 0 ? "no memory for the start screen" : "no usable font");
        return -1;
    }
    return 0;
}

float o2n_splash_lift(double t, int i)
{
    if (i < 0 || i >= O2N_SPLASH_LETTERS) {
        return 0.0f;
    }
    double u = t - WAVE_START - WAVE_STAGGER * i;
    if (u < 0.0) {
        return 0.0f;
    }
    u = fmod(u, WAVE_PERIOD);
    if (u >= WAVE_HOP) {
        return 0.0f;
    }
    /* sin^2: it leaves and lands with no speed, so the wave runs smoothly. */
    double v = sin(M_PI * u / WAVE_HOP);
    return (float)(v * v);
}

static double end_time(const O2nSplash *s, double *fade)
{
    if (s->leave >= 0.0 && s->leave + LEAVE_FADE < O2N_SPLASH_SECONDS) {
        *fade = LEAVE_FADE;
        return s->leave + LEAVE_FADE;
    }
    *fade = FADE_OUT;
    return O2N_SPLASH_SECONDS;
}

float o2n_splash_opacity(const O2nSplash *s, double t)
{
    double fade;
    double end = end_time(s, &fade);
    float in = smooth((float)(t / FADE_IN));
    float out = smooth((float)((end - t) / fade));
    return in < out ? in : out;
}

void o2n_splash_leave(O2nSplash *s, double t)
{
    if (s->leave < 0.0) {
        s->leave = t;
    }
}

bool o2n_splash_over(const O2nSplash *s, double t)
{
    double fade;
    return t >= end_time(s, &fade);
}

/* Blends colour (r, g, b) through mask m, moved up by lift pixels (a
   fraction moves it between two rows), at opacity alpha. */
static void blend(uint32_t *px, uint32_t stride, const O2nSplashMask *m, float lift, int r, int g,
                  int b, float alpha)
{
    if (!m->a || alpha <= 0.0f) {
        return;
    }
    float top = (float)m->y - lift;
    int y0 = (int)floorf(top);
    float f = top - (float)y0; /* row y0 + j shows mask rows j - 1 and j */
    int a_scale = (int)lrintf(alpha * 256.0f);
    for (int j = 0; j <= m->h; j++) {
        int y = y0 + j;
        if (y < 0 || y >= O2N_SPLASH_H) {
            continue;
        }
        const uint8_t *lo = j - 1 >= 0 ? m->a + (size_t)(j - 1) * m->w : NULL;
        const uint8_t *hi = j < m->h ? m->a + (size_t)j * m->w : NULL;
        int wl = (int)lrintf(f * 256.0f), wh = 256 - wl;
        uint32_t *row = px + (size_t)y * stride;
        for (int i = 0; i < m->w; i++) {
            int x = m->x + i;
            if (x < 0 || x >= O2N_SPLASH_W) {
                continue;
            }
            int cov = ((lo ? lo[i] : 0) * wl + (hi ? hi[i] : 0) * wh) >> 8;
            int a = (cov * a_scale) >> 8;
            if (a <= 0) {
                continue;
            }
            uint32_t d = row[x];
            int dr = (int)(d & 0xff), dg = (int)(d >> 8 & 0xff), db = (int)(d >> 16 & 0xff);
            dr += ((r - dr) * a) / 255;
            dg += ((g - dg) * a) / 255;
            db += ((b - db) * a) / 255;
            row[x] = 0xff000000u | (uint32_t)db << 16 | (uint32_t)dg << 8 | (uint32_t)dr;
        }
    }
}

void o2n_splash_draw(const O2nSplash *s, double t, uint32_t *px, uint32_t stride)
{
    for (int y = 0; y < O2N_SPLASH_H; y++) {
        uint32_t *row = px + (size_t)y * stride;
        for (int x = 0; x < O2N_SPLASH_W; x++) {
            row[x] = 0xff000000u;
        }
    }
    float op = o2n_splash_opacity(s, t);
    if (op <= 0.0f) {
        return;
    }
    /* Eased out: fast at first, settling into place. */
    float left = 1.0f - clampf((float)(t / RISE), 0.0f, 1.0f);
    float rise = -RISE_PX * left * left * left;
    blend(px, stride, &s->hint, rise, TEXT_R, TEXT_G, TEXT_B, op);
    for (int i = 0; i < 2; i++) {
        blend(px, stride, &s->mark[i], rise, ACCENT_R, ACCENT_G, ACCENT_B, op);
    }
    blend(px, stride, &s->line2, rise, TEXT_R, TEXT_G, TEXT_B, op * LINE2_ALPHA);
    for (int i = 0; i < O2N_SPLASH_LETTERS; i++) {
        float l = o2n_splash_lift(t, i);
        /* A jumping letter lights up in the accent colour. */
        int r = LOGO_R + (int)lrintf((float)(ACCENT_R - LOGO_R) * l);
        int g = LOGO_G + (int)lrintf((float)(ACCENT_G - LOGO_G) * l);
        int b = LOGO_B + (int)lrintf((float)(ACCENT_B - LOGO_B) * l);
        blend(px, stride, &s->letter[i], l * s->jump, r, g, b, op);
    }
}
