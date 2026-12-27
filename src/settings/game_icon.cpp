#include "game_icon.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <vector>

#include "kit.hpp"

#include <stb_image.h>

namespace o2n::ui
{
namespace
{
using Pixels = std::vector<unsigned char>; // RGBA

// A title's icon by the width it was made for; none: the title has no icon.
std::map<uint64_t, std::map<int, Pixels>> g_read;
std::deque<GameIcon*> g_waiting;
bool g_reading = false;

int pixels(float size)
{
    return std::max(1, (int)std::lround(size * brls::Application::windowScale));
}

// The picture at px x px: each new pixel is the mean of the area it covers.
// Drawn from the large picture, the graphics chip would read four of the
// dozen pixels under each of its own and leave the rest out.
Pixels shrink(const unsigned char* from, int w, int h, int px)
{
    Pixels to((size_t)px * px * 4);
    for (int y = 0; y < px; y++) {
        float y0 = (float)y * h / px, y1 = (float)(y + 1) * h / px;
        for (int x = 0; x < px; x++) {
            float x0 = (float)x * w / px, x1 = (float)(x + 1) * w / px;
            float sum[4] = {}, all = 0;
            for (int j = (int)y0; j < h && j < y1; j++) {
                float dy = std::min(y1, j + 1.0f) - std::max(y0, (float)j);
                for (int i = (int)x0; i < w && i < x1; i++) {
                    float part = dy * (std::min(x1, i + 1.0f) - std::max(x0, (float)i));
                    const unsigned char* p = from + ((size_t)j * w + i) * 4;
                    for (int c = 0; c < 4; c++) {
                        sum[c] += p[c] * part;
                    }
                    all += part;
                }
            }
            for (int c = 0; c < 4 && all > 0; c++) {
                to[((size_t)y * px + x) * 4 + c] = (unsigned char)std::lround(sum[c] / all);
            }
        }
    }
    return to;
}

void read(uint64_t title)
{
    auto& icon = g_read[title];
    icon.clear();
    std::vector<unsigned char> jpeg(O2N_UI_TITLE_ICON_MAX);
    size_t n = o2n_ui_title_icon(title, jpeg.data(), jpeg.size());
    int w = 0, h = 0, parts = 0;
    std::unique_ptr<unsigned char, void (*)(void*)> rgba(
        n ? stbi_load_from_memory(jpeg.data(), (int)n, &w, &h, &parts, 4) : nullptr,
        stbi_image_free);
    if (!rgba || w <= 0 || h <= 0) {
        return;
    }
    for (float size : {LIST_ICON, HEADER_ICON}) {
        icon[pixels(size)] = shrink(rgba.get(), w, h, pixels(size));
    }
}

// The name's first letter as a capital.
std::string firstLetter(const std::string& name)
{
    size_t n = name.empty() ? 0 : 1;
    while (n < name.size() && ((unsigned char)name[n] & 0xc0) == 0x80) {
        n++; // the rest of a letter of several bytes
    }
    std::string s = name.substr(0, n);
    if (n == 1 && s[0] >= 'a' && s[0] <= 'z') {
        s[0] = (char)(s[0] - 'a' + 'A');
    }
    return s;
}
}

void forgetIcons()
{
    g_read.clear();
}

GameIcon::GameIcon(const Game& game, float size)
    : title(game.hasInfo && game.installed != 0 ? game.info->title_id : 0), size(size),
      letter(firstLetter(game.displayName()))
{
    setDimensions(size, size);
    setShrink(0);
    setCornerRadius(8);
    setScalingType(brls::ImageScalingType::FILL);
    if (!title || showRead()) {
        return;
    }
    waiting = true;
    g_waiting.push_back(this);
    if (!g_reading) {
        g_reading = true;
        brls::delay(250, step); // the screen has faded in by then
    }
}

GameIcon::~GameIcon()
{
    g_waiting.erase(std::remove(g_waiting.begin(), g_waiting.end(), this), g_waiting.end());
}

// Shows what was read of the title. False when nothing was yet.
bool GameIcon::showRead()
{
    auto icon = g_read.find(title);
    if (icon == g_read.end()) {
        return false;
    }
    if (icon->second.empty()) {
        return true;
    }
    int px = pixels(size);
    auto made = icon->second.find(px);
    if (made == icon->second.end()) {
        return false; // the screen's resolution changed
    }
    int texture = nvgCreateImageRGBA(brls::Application::getNVGContext(), px, px, 0,
                                     made->second.data());
    if (texture) {
        innerSetImage(texture); // freed with this view
        picture = true;
    }
    return true;
}

// One title's icon, for every view that waits for it; the next one in the
// next frame.
void GameIcon::step()
{
    if (g_waiting.empty()) {
        g_reading = false;
        return;
    }
    uint64_t title = g_waiting.front()->title;
    read(title);
    for (size_t k = 0; k < g_waiting.size();) {
        GameIcon* v = g_waiting[k];
        if (v->title == title) {
            v->showRead();
            v->waiting = false;
            g_waiting.erase(g_waiting.begin() + (long)k);
        } else {
            k++;
        }
    }
    brls::sync(step);
}

void GameIcon::draw(NVGcontext* vg, float x, float y, float width, float height,
                    brls::Style style, brls::FrameContext* ctx)
{
    if (picture) {
        brls::Image::draw(vg, x, y, width, height, style, ctx);
        return;
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, width, height, getCornerRadius());
    nvgFillColor(vg, a(color::card())); // seen on the page and on the row in focus
    nvgFill(vg);
    if (waiting) {
        return;
    }
    nvgFontSize(vg, size * 0.5f);
    nvgFontFaceId(vg, brls::Application::getDefaultFont());
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, a(color::secondary()));
    nvgText(vg, x + width / 2, y + height / 2, letter.c_str(), nullptr);
}
}
