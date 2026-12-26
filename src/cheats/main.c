#include <switch/display/framebuffer.h>
#include <switch/kernel/svc.h>
#include <switch/result.h>
#include <switch/runtime/devices/console.h>
#include <switch/runtime/pad.h>
#include <switch/services/applet.h>
#include <switch/services/pl.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "storage.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

enum { WIDTH = 1280, HEIGHT = 720, ROWS = 6 };

typedef struct {
    u32 *pixels;
    size_t pitch;
} Canvas;

static stbtt_fontinfo fonts[3];
static size_t font_count;

static void load_font(PlSharedFontType type)
{
    PlFontData font;
    if (font_count < sizeof(fonts) / sizeof(fonts[0]) &&
        R_SUCCEEDED(plGetSharedFontByType(&font, type)) && font.address && font.size >= 16) {
        const unsigned char *data = font.address;
        int offset = stbtt_GetFontOffsetForIndex(data, 0);
        if (offset >= 0 && (unsigned)offset <= font.size - 12 &&
            stbtt_InitFont(&fonts[font_count], data, offset)) {
            ++font_count;
        }
    }
}

/* This renderer takes the NRO's own UTF-8 strings. */
static int next_codepoint(const unsigned char **text)
{
    const unsigned char *pos = *text;
    unsigned first = *pos++;
    if (first < 0x80) {
        *text = pos;
        return (int)first;
    }
    int count = first >= 0xf0 && first <= 0xf4 ? 3 :
                first >= 0xe0 && first < 0xf0 ? 2 :
                first >= 0xc2 && first < 0xe0 ? 1 : 0;
    unsigned codepoint = count ? first & (0x7fU >> (count + 1)) : '?';
    for (int i = 0; i < count; ++i) {
        if ((*pos & 0xc0U) != 0x80U) {
            codepoint = '?';
            break;
        }
        codepoint = (codepoint << 6) | (*pos++ & 0x3fU);
    }
    *text = pos;
    return (int)codepoint;
}

static void fill(Canvas canvas, int x, int y, int w, int h, u32 color)
{
    for (int row = y; row < y + h; ++row) {
        u32 *pixels = canvas.pixels + (size_t)row * canvas.pitch + x;
        for (int col = 0; col < w; ++col) {
            pixels[col] = color;
        }
    }
}

static u32 blend(u32 fg, u32 bg, unsigned alpha)
{
    u32 result = 0xff000000u;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        unsigned f = (fg >> shift) & 255u;
        unsigned b = (bg >> shift) & 255u;
        result |= ((f * alpha + b * (255u - alpha) + 127u) / 255u) << shift;
    }
    return result;
}

static void write_text(Canvas canvas, int x, int baseline, int height, int right, u32 color, const char *s)
{
    const unsigned char *pos = (const unsigned char *)s;
    if (!pos || !font_count) {
        return;
    }
    while (*pos && x < right) {
        int codepoint = next_codepoint(&pos);
        size_t f = 0;
        int glyph = 0;
        for (; f < font_count; ++f) {
            glyph = stbtt_FindGlyphIndex(&fonts[f], codepoint);
            if (glyph) {
                break;
            }
        }
        if (f == font_count) {
            f = 0;
            glyph = stbtt_FindGlyphIndex(&fonts[f], '?');
        }
        const stbtt_fontinfo *font = &fonts[f];
        const float scale = stbtt_ScaleForMappingEmToPixels(font, (float)height);
        int w, h, dx, dy, advance;
        unsigned char *bitmap = stbtt_GetGlyphBitmap(font, scale, scale, glyph, &w, &h, &dx, &dy);
        if (bitmap) {
            for (int row = 0; row < h; ++row) {
                int py = baseline + dy + row;
                if (py < 0 || py >= HEIGHT) {
                    continue;
                }
                for (int col = 0; col < w; ++col) {
                    int px = x + dx + col;
                    unsigned alpha = bitmap[(size_t)row * (size_t)w + (size_t)col];
                    if (px >= 0 && px < right && alpha) {
                        u32 *pixel = &canvas.pixels[(size_t)py * canvas.pitch + (size_t)px];
                        *pixel = blend(color, *pixel, alpha);
                    }
                }
            }
            stbtt_FreeBitmap(bitmap, NULL);
        }
        stbtt_GetGlyphHMetrics(font, glyph, &advance, NULL);
        x += (int)(scale * (float)advance + 0.5f);
    }
}

static bool draw(Framebuffer *fb, const O2nCheatCatalog *catalog, const O2nCheatProfile *profile,
                 int game, unsigned row, const O2nCheatSelection selection, const char *status)
{
    u32 stride = 0;
    u32 *pixels = framebufferBegin(fb, &stride);
    if (!pixels || stride < WIDTH * sizeof(u32) || stride % sizeof(u32) != 0) {
        if (pixels) {
            framebufferEnd(fb);
        }
        return false;
    }
    Canvas canvas = {pixels, stride / sizeof(u32)};
    const u32 fg = RGBA8_MAXALPHA(240, 245, 250);
    const u32 secondary = RGBA8_MAXALPHA(157, 181, 207);
    const u32 accent = RGBA8_MAXALPHA(104, 221, 250);
    fill(canvas, 0, 0, WIDTH, HEIGHT, RGBA8_MAXALPHA(17, 24, 36));
    write_text(canvas, 82, 91, 43, 1198, fg, "O2N-Cheats");
    write_text(canvas, 84, 138, 24, 1198, secondary, game < 0 ? "选择游戏" : profile->name);
    unsigned count = game < 0 ? catalog->count : profile->count;
    unsigned first = row / ROWS * ROWS;
    for (unsigned i = first; i < count && i - first < ROWS; ++i) {
        int y = 167 + 59 * (int)(i - first);
        bool active = i == row;
        fill(canvas, 82, y, 1116, 54, active ? RGBA8_MAXALPHA(32, 64, 83) :
                                               RGBA8_MAXALPHA(25, 35, 52));
        if (active) {
            fill(canvas, 82, y, 5, 54, accent);
        }
        const char *name = game < 0 ? catalog->games[i].name : profile->entries[i].name;
        const char *value = game < 0 ? catalog->games[i].folder :
                            profile->entries[i].levels[selection[i]].label;
        write_text(canvas, 110, y + 37, 28, 800, fg, name);
        write_text(canvas, 825, y + 37, 23, 1180, accent, value);
    }
    write_text(canvas, 84, 570, 25, 1198, accent, status);
    write_text(canvas, 84, 632, 25, 1198, fg, game < 0 ? "上下  选择    A  打开    B  退出" :
               "上下  选择    左右 / A  切换    X  全部关闭");
    if (game >= 0) {
        write_text(canvas, 84, 677, 25, 1198, fg, "+  保存或移除区块    B  返回游戏列表");
    }
    framebufferEnd(fb);
    return true;
}


static void font_error(PadState *pad)
{
    consoleInit(NULL);
    puts("O2N-Cheats\nCannot open system font or framebuffer.\nPress B to exit.");
    while (appletMainLoop()) {
        padUpdate(pad);
        if (padGetButtonsDown(pad) & HidNpadButton_B) {
            break;
        }
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
}

int main(void)
{
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    if (R_FAILED(plInitialize(PlServiceType_User))) {
        font_error(&pad);
        return 1;
    }
    load_font(PlSharedFontType_ChineseSimplified);
    load_font(PlSharedFontType_ExtChineseSimplified);
    load_font(PlSharedFontType_Standard);

    Framebuffer fb = {0};
    NWindow *window = nwindowGetDefault();
    if (!font_count || !window ||
        R_FAILED(framebufferCreate(&fb, window, WIDTH, HEIGHT, PIXEL_FORMAT_RGBA_8888, 2)) ||
        R_FAILED(framebufferMakeLinear(&fb))) {
        if (fb.has_init) {
            framebufferClose(&fb);
        }
        plExit();
        font_error(&pad);
        return 1;
    }

    static O2nCheatCatalog catalog;
    static O2nCheatProfile profile;
    O2nCheatsResult result = o2n_cheats_discover(O2N_CHEATS_SD, &catalog);
    const char *catalog_status = result != O2N_CHEATS_OK ? o2n_cheats_error_text(result) :
                                 !catalog.count ? "未找到有效的 cheats.ini。" :
                                 catalog.skipped ? "部分游戏配置加载失败或超出上限。" : "";
    const char *status = catalog_status;
    O2nCheatSelection selection = {0};
    int game = -1;
    unsigned row = 0;
    bool redraw = true;
    bool remove_block = false;
    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 keys = padGetButtonsDown(&pad);
        unsigned count = game < 0 ? catalog.count : profile.count;
        if (count && keys & HidNpadButton_AnyUp) {
            row = (row + count - 1) % count;
        } else if (count && keys & HidNpadButton_AnyDown) {
            row = (row + 1) % count;
        }
        if (keys & HidNpadButton_B) {
            if (game < 0) {
                break;
            }
            o2n_cheats_free_profile(&profile);
            row = (unsigned)game;
            game = -1;
            status = catalog_status;
        } else if (game < 0) {
            if (catalog.count && keys & HidNpadButton_A) {
                const char *folder = catalog.games[row].folder;
                result = o2n_cheats_open(O2N_CHEATS_SD, folder, &profile);
                if (result == O2N_CHEATS_OK) {
                    game = (int)row;
                    row = 0;
                    remove_block = false;
                    int different = 0;
                    result = o2n_cheats_load_sd(O2N_CHEATS_SD, folder, &profile, selection, &different);
                    status = result != O2N_CHEATS_OK ? o2n_cheats_error_text(result) :
                             different ? "基础与更新配置不同，保存时同步。" :
                             "game.ini 区块模式，重启游戏后生效。";
                } else {
                    status = o2n_cheats_error_text(result);
                }
            }
        } else if (keys & HidNpadButton_Plus) {
            int recovery = 0;
            result = o2n_cheats_save_sd(O2N_CHEATS_SD, catalog.games[game].folder,
                                       &profile, remove_block ? NULL : selection, &recovery);
            status = recovery ? "SD 替换未完成，请重新打开检查。" : o2n_cheats_error_text(result);
        } else if (keys & HidNpadButton_X) {
            memset(selection, 0, sizeof(selection));
            remove_block = true;
            status = "已选择全部关闭，按 + 移除区块。";
        } else if (keys & (HidNpadButton_A | HidNpadButton_AnyLeft | HidNpadButton_AnyRight)) {
            const O2nCheatEntry *entry = &profile.entries[row];
            unsigned next = selection[row];
            unsigned step = keys & HidNpadButton_AnyLeft ? entry->count - 1 : 1;
            do {
                next = (next + step) % entry->count;
            } while (next && !entry->levels[next].body);
            selection[row] = (unsigned char)next;
            remove_block = false;
            status = "按 + 保存档位。";
        }
        if ((redraw || keys) && !draw(&fb, &catalog, &profile, game, row, selection, status)) {
            break;
        }
        redraw = false;
        svcSleepThread(16000000);
    }
    o2n_cheats_free_profile(&profile);
    framebufferClose(&fb);
    plExit();
    return 0;
}
