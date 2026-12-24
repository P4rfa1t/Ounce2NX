#include "o2n/dumpscreen.h"

#include <string.h>

#include "o2n/util.h"

/* 0xRRGGBB as the RGBA8 texel in memory (little endian 0xAABBGGRR). */
#define RGB(rgb) (0xff000000u | (((rgb) & 0xffu) << 16) | ((rgb) & 0xff00u) | (((rgb) >> 16) & 0xffu))
#define BLACK RGB(0x000000)

/* Line heights, and the text's left edge: the lines are centred as a block. */
#define LINE_H 22u
#define TITLE_H 40u
#define GAP_H 12u

/* The time with no new module after which it is done. */
static uint32_t wait_s(const O2nDumpView *v)
{
    return v->registered && v->saved >= v->registered ? O2N_DUMP_SETTLE_S : O2N_DUMP_QUIET_S;
}

bool o2n_dump_done(const O2nDumpView *v)
{
    if (v->saved == 0) {
        return false;
    }
    return v->quiet >= wait_s(v);
}

/* "24.8 MB": decimal, as the desktop app gives sizes. */
static void size_text(char *out, size_t n, uint64_t b)
{
    uint64_t tenths = (b + 50000u) / 100000u;
    o2n_snprintf(out, n, "%lu.%lu MB", (unsigned long)(tenths / 10), (unsigned long)(tenths % 10));
}

typedef struct {
    char (*rows)[O2N_DUMP_COLS + 1];
    int *kind;
    size_t n, max;
} Lines;

static void add(Lines *l, int kind, const char *text)
{
    if (l->n >= l->max) {
        return;
    }
    o2n_strlcpy(l->rows[l->n], text, O2N_DUMP_COLS + 1);
    l->kind[l->n++] = kind;
}

size_t o2n_dump_lines(const O2nDumpView *v, char rows[][O2N_DUMP_COLS + 1], int *kind,
                      size_t max)
{
    Lines l = {rows, kind, 0, max};
    char t[O2N_DUMP_COLS + 1], sz[24];
    bool done = o2n_dump_done(v);
    add(&l, O2N_DUMP_TITLE, "Module dump");
    if (v->game[0]) {
        add(&l, O2N_DUMP_DIM, v->game);
    }
    add(&l, O2N_DUMP_GAP, "");
    size_text(sz, sizeof(sz), v->bytes);
    if (v->saved == 0) {
        o2n_snprintf(t, sizeof(t), "Waiting for modules... %u s", v->seconds);
    } else if (v->registered) {
        o2n_snprintf(t, sizeof(t), "Saved %u of %u module%s (%s)", v->saved, v->registered,
                     v->registered == 1 ? "" : "s", sz);
    } else {
        o2n_snprintf(t, sizeof(t), "Saved %u module%s (%s)", v->saved, v->saved == 1 ? "" : "s",
                     sz);
    }
    add(&l, O2N_DUMP_TEXT, t);
    for (uint32_t i = 0; i < v->nlist && i < O2N_DUMP_LIST; i++) {
        size_text(sz, sizeof(sz), v->list[i].size);
        o2n_snprintf(t, sizeof(t), "  %s  %s%s", v->list[i].id, sz,
                     v->list[i].had ? "  (already saved)" : "");
        add(&l, O2N_DUMP_DIM, t);
    }
    if (v->saved > v->nlist && v->nlist >= O2N_DUMP_LIST) {
        o2n_snprintf(t, sizeof(t), "  and %u more", v->saved - v->nlist);
        add(&l, O2N_DUMP_DIM, t);
    }
    if (v->failed) {
        o2n_snprintf(t, sizeof(t), "Could not save %u module%s. Is the SD card full?",
                     v->failed, v->failed == 1 ? "" : "s");
        add(&l, O2N_DUMP_BAD, t);
    }
    add(&l, O2N_DUMP_GAP, "");
    add(&l, O2N_DUMP_DIM, "Saved to");
    add(&l, O2N_DUMP_TEXT, v->dir);
    add(&l, O2N_DUMP_GAP, "");
    if (done) {
        add(&l, O2N_DUMP_GOOD, "Done");
        add(&l, O2N_DUMP_TEXT, "Fetch the modules in the desktop app.");
        add(&l, O2N_DUMP_TEXT, v->input ? "Press any button to exit."
                                        : "Close the game from the HOME menu.");
    } else if (v->saved) {
        uint32_t left = v->quiet < wait_s(v) ? wait_s(v) - v->quiet : 0;
        o2n_snprintf(t, sizeof(t), "Finishing in %u s", left);
        add(&l, O2N_DUMP_DIM, t);
    }
    return l.n;
}

static uint32_t colour(int kind)
{
    switch (kind) {
    case O2N_DUMP_DIM:
        return RGB(0x8A93A0);
    case O2N_DUMP_GOOD:
        return RGB(0x3DDCB4);
    case O2N_DUMP_BAD:
        return RGB(0xFF8A80);
    default:
        return RGB(0xF2F4F7);
    }
}

static uint32_t height(int kind)
{
    return kind == O2N_DUMP_TITLE ? TITLE_H : kind == O2N_DUMP_GAP ? GAP_H : LINE_H;
}

/* text at twice the font's size, each glyph drawn once and doubled. */
static void draw_big(uint32_t *px, uint32_t stride, uint32_t x, uint32_t y, const char *text,
                     const O2nFont *font, uint32_t fg)
{
    uint32_t cell[O2N_GLYPH_W * O2N_GLYPH_H];
    for (; *text && x + 2 * O2N_GLYPH_W <= O2N_DUMP_W; text++, x += 2 * O2N_GLYPH_W) {
        char one[2] = {*text, 0};
        o2n_draw_text(cell, O2N_GLYPH_W, O2N_GLYPH_W, O2N_GLYPH_H, 0, 0, one, font, fg, BLACK);
        for (uint32_t r = 0; r < 2 * O2N_GLYPH_H && y + r < O2N_DUMP_H; r++) {
            uint32_t *row = px + (size_t)(y + r) * stride + x;
            for (uint32_t c = 0; c < 2 * O2N_GLYPH_W; c++) {
                row[c] = cell[(r / 2) * O2N_GLYPH_W + c / 2];
            }
        }
    }
}

void o2n_dump_draw(uint32_t *px, uint32_t stride, const O2nDumpView *v, const O2nFont *font)
{
    char rows[O2N_DUMP_ROWS][O2N_DUMP_COLS + 1];
    int kind[O2N_DUMP_ROWS];
    size_t n = o2n_dump_lines(v, rows, kind, O2N_DUMP_ROWS);
    o2n_fill_rect(px, stride, O2N_DUMP_W, O2N_DUMP_H, 0, 0, O2N_DUMP_W, O2N_DUMP_H, BLACK);
    uint32_t total = 0;
    for (size_t i = 0; i < n; i++) {
        total += height(kind[i]);
    }
    uint32_t x = (O2N_DUMP_W - O2N_DUMP_COLS * O2N_GLYPH_W) / 2;
    uint32_t y = total < O2N_DUMP_H ? (O2N_DUMP_H - total) / 2 : 0;
    for (size_t i = 0; i < n && y < O2N_DUMP_H; i++) {
        if (kind[i] == O2N_DUMP_TITLE) {
            draw_big(px, stride, x, y, rows[i], font, colour(kind[i]));
        } else if (kind[i] != O2N_DUMP_GAP) {
            o2n_draw_text(px, stride, O2N_DUMP_W, O2N_DUMP_H, x, y, rows[i], font,
                          colour(kind[i]), BLACK);
        }
        y += height(kind[i]);
    }
}
