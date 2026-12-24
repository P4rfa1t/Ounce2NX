#include "i18n.hpp"
// The desktop app's look and desktop behaviour (desk.hpp).
#include "desk.hpp"

#include <SDL2/SDL.h>
#include <yoga/Yoga.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>

namespace o2n::desk
{
using brls::Application;

namespace color
{
NVGcolor window() { return nvgRGB(18, 23, 26); }
NVGcolor panel() { return nvgRGB(26, 32, 36); }
NVGcolor field() { return nvgRGB(35, 43, 48); }
NVGcolor hover() { return nvgRGBA(255, 255, 255, 12); }
NVGcolor line() { return nvgRGB(42, 51, 56); }
NVGcolor text() { return nvgRGB(230, 235, 237); }
NVGcolor text2() { return nvgRGB(160, 171, 177); }
NVGcolor text3() { return nvgRGB(127, 139, 146); }
NVGcolor accent() { return nvgRGB(60, 207, 171); }
NVGcolor accentHover() { return nvgRGB(92, 222, 190); }
NVGcolor onAccent() { return nvgRGB(6, 35, 28); }
NVGcolor ok() { return accent(); }
NVGcolor warn() { return nvgRGB(227, 174, 74); }
NVGcolor bad() { return nvgRGB(238, 106, 100); }
NVGcolor alpha(NVGcolor c, float a)
{
    c.a *= a;
    return c;
}
} // namespace color

namespace
{
int g_regular = -1, g_semi = -1, g_mono = -1, g_icons = -1;
brls::Point g_mouse{ -1, -1 };
bool g_mouseIn = false;
bool g_keyboard = false; // the last input was keyboard navigation
// The tooltip's view: set by beginFrame and used by drawOverlay in the same
// draw (nothing is deleted while drawing); between frames only compared.
Tipped* g_tipFor = nullptr;
double g_tipSince = 0;
TextField* g_editing = nullptr;
double g_blink = 0;
std::set<SDL_Scancode> g_swallowed; // keys whose KEYDOWN borealis did not see
std::set<Pressable*> g_live;
SDL_Cursor* g_cursors[3] = {};
brls::View* g_parking = nullptr; // setParkingFocus
bool g_parked = false;           // the focus waits there: its control was cleared away
brls::Rect g_focusAt;            // where the focus was last seen
int g_cursor = 0;

struct Dialog
{
    std::function<void()> collect; // reads the dialog's fields, before it closes
    std::function<void()> yes;
    std::function<void()> no;
    std::function<void()> other; // a third answer (choose)
    bool enterYes = true; // Enter says yes; false: Cancel is the default
    brls::View* from = nullptr; // what opened it: the keyboard goes back there
    bool menu = false;
};
std::vector<Dialog> g_dialogs;

double now()
{
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

int face(Face f)
{
    switch (f) {
    case Face::SemiBold:
        return g_semi;
    case Face::Mono:
        return g_mono;
    default:
        return g_regular;
    }
}

brls::View* topRoot()
{
    auto stack = Application::getActivitiesStack();
    return stack.empty() ? nullptr : stack.back()->getContentView();
}

brls::View* deepest(brls::View* v, brls::Point p)
{
    if (!v || v->getVisibility() != brls::Visibility::VISIBLE || v->getAlpha() == 0.0f) {
        return nullptr;
    }
    if (!v->getFrame().pointInside(p)) {
        return nullptr;
    }
    if (auto b = dynamic_cast<brls::Box*>(v)) {
        auto& kids = b->getChildren();
        for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
            if (brls::View* r = deepest(*it, p)) {
                return r;
            }
        }
    }
    return v;
}

bool inside(brls::View* v, brls::View* outer)
{
    for (brls::View* p = v; p; p = p->getParent()) {
        if (p == outer) {
            return true;
        }
    }
    return false;
}

// A control that has not been deleted.
bool alive(brls::View* v)
{
    for (Pressable* p : g_live) {
        if (static_cast<brls::View*>(p) == v) {
            return true;
        }
    }
    return false;
}

void scaleFix()
{
    // One unit is one point: a larger window shows more, it does not
    // magnify (borealis scales a fixed 1280-wide layout to the window).
    float sf = Application::getPlatform()->getVideoContext()->getScaleFactor();
    if (!(sf > 0.0f)) {
        sf = 1.0f;
    }
    unsigned w = (unsigned)std::max(320L, std::lround(Application::windowWidth / sf));
    unsigned h = (unsigned)std::max(240L, std::lround(Application::windowHeight / sf));
    if (Application::ORIGINAL_WINDOW_WIDTH != w || Application::ORIGINAL_WINDOW_HEIGHT != h) {
        Application::ORIGINAL_WINDOW_WIDTH  = w;
        Application::ORIGINAL_WINDOW_HEIGHT = h;
        Application::setWindowSize(Application::windowWidth, Application::windowHeight);
    }
}

brls::Point logical(int x, int y)
{
    // The same as borealis's mouse position.
    float sf = Application::getPlatform()->getVideoContext()->getScaleFactor();
    return { x * sf / Application::windowScale, y * sf / Application::windowScale };
}

void focusables(brls::View* v, std::vector<brls::View*>& out)
{
    if (!v || v->getVisibility() != brls::Visibility::VISIBLE || v->getAlpha() == 0.0f) {
        return;
    }
    if (auto p = dynamic_cast<Pressable*>(v)) {
        // The current one too when it went inactive (Build after Enter):
        // the next key goes on from it.
        if (p->isEnabled() || v == Application::getCurrentFocus()) {
            out.push_back(v);
        }
        return;
    }
    if (dynamic_cast<TextField*>(v)) {
        out.push_back(v);
        return;
    }
    if (auto b = dynamic_cast<brls::Box*>(v)) {
        for (brls::View* c : b->getChildren()) {
            focusables(c, out);
        }
    }
}

void scrollIntoView(brls::View* v)
{
    for (brls::Box* p = v->getParent(); p; p = p->getParent()) {
        if (auto sf = dynamic_cast<brls::ScrollingFrame*>(p)) {
            float top = sf->getY() + gap::l, bottom = sf->getY() + sf->getHeight() - gap::l;
            float off = sf->getContentOffsetY();
            if (v->getY() < top) {
                off -= top - v->getY();
            } else if (v->getY() + v->getHeight() > bottom) {
                off += v->getY() + v->getHeight() - bottom;
            }
            sf->setContentOffsetY(std::max(0.0f, off), true);
            return;
        }
    }
}

void moveFocus(int dir)
{
    std::vector<brls::View*> list;
    focusables(topRoot(), list);
    if (list.empty()) {
        return;
    }
    brls::View* cur = Application::getCurrentFocus();
    int at = -1;
    for (size_t i = 0; i < list.size(); i++) {
        if (inside(cur, list[i])) {
            at = (int)i;
        }
    }
    int n = (int)list.size();
    int next = at < 0 ? (dir > 0 ? 0 : n - 1) : ((at + dir) % n + n) % n;
    Application::giveFocus(list[next]);
    scrollIntoView(list[next]);
}

Pane* paneOf(brls::View* v)
{
    for (; v; v = v->getParent()) {
        if (auto p = dynamic_cast<Pane*>(v)) {
            return p;
        }
    }
    return nullptr;
}

// The last arrow key's move: the opposite arrow leads back.
struct
{
    brls::View* from = nullptr;
    brls::View* to   = nullptr;
    SDL_Keycode key  = 0;
} g_arrow;

SDL_Keycode opposite(SDL_Keycode k)
{
    return k == SDLK_LEFT ? SDLK_RIGHT : k == SDLK_RIGHT ? SDLK_LEFT : k == SDLK_UP ? SDLK_DOWN
                                                                                    : SDLK_UP;
}

struct Span
{
    float lo, hi;

    // How far apart two are, 0 where they overlap.
    float off(const Span& o) const { return std::max({ 0.0f, lo - o.hi, o.lo - hi }); }
};

Span spanOf(brls::View* v, bool horizontal)
{
    brls::Rect r = v->getFrame();
    return horizontal ? Span{ r.getMinX(), r.getMaxX() } : Span{ r.getMinY(), r.getMaxY() };
}

// An arrow key. Up and down: the next row of the pane, there the control
// closest to the current one. Left and right: the next control of the row,
// from its last one the next pane.
void moveFocusBy(SDL_Keycode k)
{
    std::vector<brls::View*> list;
    focusables(topRoot(), list);
    brls::View* cur = Application::getCurrentFocus();
    brls::View* at  = nullptr;
    for (brls::View* v : list) {
        if (inside(cur, v)) {
            at = v;
        }
    }
    bool across = k == SDLK_LEFT || k == SDLK_RIGHT;
    bool ahead  = k == SDLK_RIGHT || k == SDLK_DOWN;
    if (!at) {
        moveFocus(ahead ? 1 : -1);
        return;
    }
    brls::View* to = nullptr;
    if (at == g_arrow.to && k == opposite(g_arrow.key) &&
        std::find(list.begin(), list.end(), g_arrow.from) != list.end()) {
        to = g_arrow.from;
    } else {
        const Span way = spanOf(at, across), line = spanOf(at, !across);
        const Pane* pane = paneOf(at);
        // The gap to `v`, below 0 where it is not in the key's direction.
        auto gapTo = [&](brls::View* v) {
            Span a    = spanOf(v, across);
            float gap = ahead ? a.lo - way.hi : way.lo - a.hi;
            return v == at || gap < -4 ? -1.0f : std::max(0.0f, gap);
        };
        auto pick = [&](auto cost) {
            float best = -1;
            for (brls::View* v : list) {
                float c = gapTo(v) < 0 ? -1.0f : cost(v);
                if (c >= 0 && (best < 0 || c < best)) {
                    best = c;
                    to   = v;
                }
            }
        };
        if (across) {
            pick([&](brls::View* v) {
                return paneOf(v) == pane && spanOf(v, false).off(line) <= 0 ? gapTo(v) : -1.0f;
            });
            if (!to) {
                pick([&](brls::View* v) {
                    return paneOf(v) != pane ? gapTo(v) + 3 * spanOf(v, false).off(line) : -1.0f;
                });
            }
        } else {
            auto here = [&](brls::View* v) {
                return paneOf(v) == pane || spanOf(v, true).off(line) <= 0;
            };
            pick([&](brls::View* v) { return here(v) ? gapTo(v) : -1.0f; });
            if (to) {
                const Span row = spanOf(to, false);
                const float mid = line.lo + line.hi;
                pick([&](brls::View* v) {
                    Span x = spanOf(v, true);
                    return here(v) && spanOf(v, false).off(row) <= 0
                               ? x.off(line) + 0.01f * std::fabs(x.lo + x.hi - mid)
                               : -1.0f;
                });
            }
        }
    }
    if (to) {
        g_arrow.from = at;
        g_arrow.to   = to;
        g_arrow.key  = k;
        Application::giveFocus(to);
        scrollIntoView(to);
    }
}

// The focus is on a control that shows.
bool focusHere()
{
    brls::View* cur = Application::getCurrentFocus();
    if (!cur || (g_parked && cur == g_parking) || !inside(cur, topRoot())) {
        return false;
    }
    for (brls::View* v = cur; v; v = v->getParent()) {
        if (v->getVisibility() != brls::Visibility::VISIBLE) {
            return false;
        }
    }
    return true;
}

// The control nearest to where the focus was: its own went away (another
// step was shown, the page was built again).
void refocus()
{
    std::vector<brls::View*> list;
    focusables(topRoot(), list);
    const Span x{ g_focusAt.getMinX(), g_focusAt.getMaxX() };
    const Span y{ g_focusAt.getMinY(), g_focusAt.getMaxY() };
    brls::View* to = nullptr;
    float best     = 0;
    for (brls::View* v : list) {
        Span a = spanOf(v, true), b = spanOf(v, false);
        float far = std::hypot(a.off(x), b.off(y)) +
                    0.01f * (std::fabs(a.lo + a.hi - x.lo - x.hi) +
                             std::fabs(b.lo + b.hi - y.lo - y.hi));
        if (!to || far < best) {
            to   = v;
            best = far;
        }
    }
    if (to) {
        g_parked = false;
        Application::giveFocus(to);
        scrollIntoView(to);
    }
}

// Every frame: the keyboard never loses its place.
void keepFocus()
{
    if (focusHere()) {
        g_parked  = false;
        g_focusAt = Application::getCurrentFocus()->getFrame();
    } else if (g_keyboard) {
        refocus();
    }
}

// Enter or Space on the keyboard focus.
bool activateFocus()
{
    brls::View* cur = Application::getCurrentFocus();
    if (!cur || !inside(cur, topRoot())) {
        return false;
    }
    if (auto p = dynamic_cast<Pressable*>(cur)) {
        if (p->isEnabled()) {
            p->click();
            return true;
        }
    }
    if (auto t = dynamic_cast<TextField*>(cur)) {
        t->beginEdit();
        return true;
    }
    return false;
}

void closeDialog(bool yes);

std::function<bool()> g_closeGuard;
std::function<void()> g_escape;
bool g_closing = false;

int eventFilter(void*, SDL_Event* e)
{
    switch (e->type) {
    case SDL_QUIT:
        // Work that a close would stop: the app asks first.
        if (!g_closing && g_closeGuard && g_closeGuard()) {
            return 0;
        }
        break;
    case SDL_MOUSEMOTION:
        g_mouse   = logical(e->motion.x, e->motion.y);
        g_mouseIn = true;
        g_keyboard = false;
        break;
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_LEAVE) {
            g_mouseIn = false;
        }
        break;
    case SDL_MOUSEBUTTONDOWN: {
        g_keyboard = false;
        brls::Point p = logical(e->button.x, e->button.y);
        if (g_editing && !g_editing->getFrame().pointInside(p)) {
            g_editing->endEdit(true);
        }
        break;
    }
    case SDL_TEXTINPUT:
        if (g_editing) {
            g_editing->handleText(e->text.text);
            return 0;
        }
        break;
    case SDL_TEXTEDITING:
        if (g_editing) {
            return 0;
        }
        break;
    case SDL_KEYDOWN: {
        SDL_Scancode sc = e->key.keysym.scancode;
        SDL_Keycode k   = e->key.keysym.sym;
        bool shift      = (e->key.keysym.mod & KMOD_SHIFT) != 0;
        if (g_editing) {
            g_swallowed.insert(sc);
            g_editing->handleKey(*e);
            return 0;
        }
        switch (k) {
        case SDLK_TAB:
        case SDLK_UP:
        case SDLK_DOWN:
        case SDLK_LEFT:
        case SDLK_RIGHT: {
            // The first key shows where the focus is.
            if (!focusHere()) {
                refocus();
            } else if (g_keyboard && k == SDLK_TAB) {
                moveFocus(shift ? -1 : 1);
            } else if (g_keyboard) {
                moveFocusBy(k);
            }
            g_keyboard = true;
            break;
        }
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE: {
            if (e->key.repeat) {
                break; // held down: one press
            }
            bool done = g_keyboard && activateFocus();
            if (!done && k != SDLK_SPACE && !g_dialogs.empty()) {
                bool yes = g_dialogs.back().enterYes;
                brls::sync([yes] { closeDialog(yes); });
            }
            break;
        }
        case SDLK_ESCAPE:
            if (!g_dialogs.empty()) {
                brls::sync([] { closeDialog(false); });
            } else if (g_escape) {
                brls::sync([] { g_escape(); });
            }
            break;
        default:
            // Letters and the rest: nothing for borealis to do.
            break;
        }
        g_swallowed.insert(sc);
        return 0;
    }
    case SDL_KEYUP:
        if (g_swallowed.erase(e->key.keysym.scancode)) {
            return 0;
        }
        break;
    default:
        break;
    }
    return 1;
}

// Chinese, Japanese and Korean text: Plex has none of it, and borealis
// looks for a system font only on Windows and macOS (and there for
// Chinese or Korean alone). The first common CJK font found is a fallback.
std::string systemCjkFont()
{
    std::vector<std::string> paths;
#if defined(_WIN32)
    const char* root = std::getenv("SystemRoot");
    std::string fonts = std::string(root ? root : "C:\\Windows") + "\\Fonts\\";
    for (const char* f : { "YuGothR.ttc", "meiryo.ttc", "msgothic.ttc", "msyh.ttc", "malgun.ttf" }) {
        paths.push_back(fonts + f);
    }
#elif defined(__APPLE__)
    paths = { "/System/Library/Fonts/Hiragino Sans GB.ttc",
              "/System/Library/Fonts/\u30d2\u30e9\u30ae\u30ce\u89d2\u30b4\u30b7\u30c3\u30af W3.ttc",
              "/Library/Fonts/Arial Unicode.ttf" };
#else
    for (const char* dir : { "/usr/share/fonts/noto-cjk/", "/usr/share/fonts/opentype/noto/",
                             "/usr/share/fonts/google-noto-cjk/",
                             "/usr/share/fonts/google-noto-sans-cjk-fonts/" }) {
        for (const char* f : { "NotoSansCJK-Regular.ttc", "NotoSansCJKjp-Regular.otf" }) {
            paths.push_back(std::string(dir) + f);
        }
    }
    for (const char* f : { "/usr/share/fonts/droid/DroidSansFallbackFull.ttf",
                           "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
                           "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
                           "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc",
                           "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc" }) {
        paths.push_back(f);
    }
#endif
    for (const auto& p : paths) {
        if (std::ifstream(p, std::ios::binary).good()) {
            return p;
        }
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    // Elsewhere: whatever fontconfig names for Japanese.
    if (FILE* f = popen("fc-match -f '%{file}' ':lang=ja' 2>/dev/null", "r")) {
        char buf[1024];
        std::string out;
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            out.append(buf, n);
        }
        pclose(f);
        if (!out.empty() && std::ifstream(out, std::ios::binary).good()) {
            return out;
        }
    }
#endif
    return "";
}

void everyFrame()
{
    keepFocus();
    if (g_editing || g_tipFor) {
        Application::setActiveEvent(true); // caret blink, tooltip delay
    }
}
} // namespace

// --- install --------------------------------------------------------------

void install()
{
    g_regular = Application::getFont(brls::FONT_REGULAR);
    g_icons   = Application::getFont(brls::FONT_MATERIAL_ICONS);
    if (Application::loadFontFromFile("o2n-semibold", BRLS_ASSET("font/semibold.ttf"))) {
        g_semi = Application::getFont("o2n-semibold");
    }
    if (Application::loadFontFromFile("o2n-mono", BRLS_ASSET("font/mono.ttf"))) {
        g_mono = Application::getFont("o2n-mono");
    }
    if (g_semi < 0) {
        g_semi = g_regular;
    }
    if (g_mono < 0) {
        g_mono = g_regular;
    }
    NVGcontext* vg = Application::getNVGContext();
    // borealis's Korean font (macOS) has few Chinese and Japanese characters.
    if (Application::getFont(brls::FONT_CHINESE_SIMPLIFIED) < 0) {
        std::string cjk = systemCjkFont();
        if (!cjk.empty() && Application::loadFontFromFile("o2n-cjk", cjk)) {
            nvgAddFallbackFontId(vg, g_regular, Application::getFont("o2n-cjk"));
            brls::Logger::info("desk: CJK text from {}", cjk);
        } else {
            brls::Logger::warning("desk: no CJK font found; such text shows as boxes");
        }
    }
    // The other faces fall back like the regular one (nanovg looks one
    // level deep): accents and scripts Plex lacks, icons.
    for (int f : { g_semi, g_mono }) {
        if (f == g_regular) {
            continue;
        }
        nvgAddFallbackFontId(vg, f, g_regular);
        for (const std::string& name :
             { brls::FONT_CHINESE_SIMPLIFIED, brls::FONT_CHINESE_TRADITIONAL,
               brls::FONT_KOREAN_REGULAR, std::string("o2n-cjk"), brls::FONT_EMOJI,
               brls::FONT_MATERIAL_ICONS }) {
            int id = Application::getFont(name);
            if (id >= 0) {
                nvgAddFallbackFontId(vg, f, id);
            }
        }
    }
    ui::addDesktopFontFallbacks(g_regular, {g_semi, g_mono});
    g_cursors[0] = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
    g_cursors[1] = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
    g_cursors[2] = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_IBEAM);
    if (SDL_Window* w = SDL_GL_GetCurrentWindow()) {
        SDL_SetWindowMinimumSize(w, 960, 600);
    }
    SDL_StopTextInput(); // on only while a field is edited
    SDL_SetEventFilter(eventFilter, nullptr);
    scaleFix();
    Application::getWindowSizeChangedEvent()->subscribe([] { scaleFix(); });
    Application::getRunLoopEvent()->subscribe([] { everyFrame(); });
}

bool focusVisible() { return g_keyboard; }

void setCloseGuard(std::function<bool()> guard) { g_closeGuard = std::move(guard); }

void closeWindow()
{
    g_closing = true;
    SDL_Event e{};
    e.type = SDL_QUIT;
    SDL_PushEvent(&e);
}

void setEscapeHandler(std::function<void()> f) { g_escape = std::move(f); }

bool dialogOpen() { return !g_dialogs.empty() && !g_dialogs.back().menu; }

bool hovered(brls::View* v)
{
    // By geometry, in the top activity only (a dialog covers the window).
    return g_mouseIn && v && v->getFrame().pointInside(g_mouse) && inside(v, topRoot());
}

void beginFrame(brls::View* root)
{
    if (root != topRoot()) {
        return;
    }
    brls::View* hit = g_mouseIn ? deepest(root, g_mouse) : nullptr;
    // O2N_GUI_LAYOUT=1: the frames under the pointer, for layout checks.
    static const bool debug = std::getenv("O2N_GUI_LAYOUT") != nullptr;
    static brls::View* lastHit = nullptr; // compared only
    if (debug && hit != lastHit) {
        for (brls::View* v = hit; v; v = v->getParent()) {
            brls::Rect f = v->getFrame();
            brls::Logger::info("layout {} {:.0f},{:.0f} {:.0f}x{:.0f}", v->describe(), f.getMinX(),
                               f.getMinY(), f.getWidth(), f.getHeight());
        }
    }
    lastHit = hit;
    // Cursor: text over a field, a hand over what can be pressed.
    int want    = 0;
    Tipped* tip = nullptr;
    for (brls::View* v = hit; v; v = v->getParent()) {
        if (!tip) {
            auto t = dynamic_cast<Tipped*>(v);
            if (t && !t->tip.empty()) {
                tip = t;
            }
        }
        if (want == 0) {
            if (auto f = dynamic_cast<TextField*>(v)) {
                want = f->getAlpha() > 0.99f ? 2 : 0;
                if (want) {
                    continue;
                }
            }
            if (auto p = dynamic_cast<Pressable*>(v)) {
                want = p->isEnabled() ? 1 : 0;
            }
        }
    }
    if (want != g_cursor) {
        g_cursor = want;
        if (g_cursors[want]) {
            SDL_SetCursor(g_cursors[want]);
        }
    }
    if (tip != g_tipFor) {
        g_tipFor   = tip;
        g_tipSince = now();
    }
}

void drawFocusRing(NVGcontext* vg, float x, float y, float w, float h, float radius)
{
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x - 3, y - 3, w + 6, h + 6, radius + 3);
    nvgStrokeColor(vg, color::alpha(color::accent(), 0.9f));
    nvgStrokeWidth(vg, 2);
    nvgStroke(vg);
}

void drawRowRing(NVGcontext* vg, float x, float y, float w, float h, float radius)
{
    drawFocusRing(vg, x + 4, y + 4, w - 8, h - 8, radius - 3);
}

void drawOverlay(NVGcontext* vg, brls::View* root)
{
    if (!g_tipFor || root != topRoot() || now() - g_tipSince < 0.6) {
        return;
    }
    const std::string& s = g_tipFor->tip;
    nvgFontFaceId(vg, g_regular);
    nvgFontSize(vg, size::caption);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    float maxW = 520;
    float b[4];
    nvgTextBoxBounds(vg, 0, 0, maxW, s.c_str(), nullptr, b);
    float w = b[2] - b[0] + 20, h = b[3] - b[1] + 12;
    float x = g_mouse.x + 12, y = g_mouse.y + 20;
    float W = Application::contentWidth, H = Application::contentHeight;
    if (x + w > W - 8) {
        x = W - 8 - w;
    }
    if (y + h > H - 8) {
        y = g_mouse.y - h - 8;
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, w, h, 6);
    nvgFillColor(vg, nvgRGB(44, 53, 59));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGB(62, 73, 80));
    nvgStrokeWidth(vg, 1);
    nvgStroke(vg);
    nvgFillColor(vg, color::text());
    nvgTextBox(vg, x + 10, y + 6, maxW, s.c_str(), nullptr);
}

// --- text -------------------------------------------------------------------

int fontId(Face f) { return face(f); }

void drawGlyph(NVGcontext* vg, uint32_t c, float cx, float cy, float sz, NVGcolor col)
{
    char buf[8] = {};
    if (c < 0x10000) {
        buf[0] = (char)(0xe0 | (c >> 12));
        buf[1] = (char)(0x80 | ((c >> 6) & 0x3f));
        buf[2] = (char)(0x80 | (c & 0x3f));
    } else {
        buf[0] = (char)(0xf0 | (c >> 18));
        buf[1] = (char)(0x80 | ((c >> 12) & 0x3f));
        buf[2] = (char)(0x80 | ((c >> 6) & 0x3f));
        buf[3] = (char)(0x80 | (c & 0x3f));
    }
    nvgFontFaceId(vg, g_icons);
    nvgFontSize(vg, sz);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, col);
    nvgText(vg, cx, cy, buf, nullptr);
}

Text::Text(const std::string& value, float size, NVGcolor c, Face f)
{
    setText(value);
    setFontSize(size);
    setTextColor(c);
    setLineHeight(1.45f);
    setAutoAnimate(false);
    setFace(f);
}

void Text::setText(const std::string& value)
{
    if (value != fullText) {
        Label::setText(value);
    }
}

void Text::setFace(Face f)
{
    font = face(f);
    invalidate();
}

Text* text(const std::string& value, float size, NVGcolor c, Face f)
{
    return new Text(value, size, c, f);
}

Text* pageTitle(const std::string& value)
{
    return text(value, size::title, color::text(), Face::SemiBold);
}

Text* heading(const std::string& value)
{
    return text(value, size::lead, color::text(), Face::SemiBold);
}

Text* body(const std::string& value)
{
    auto t = text(value, size::body, color::text2());
    t->setIsWrapping(true);
    return t;
}

Text* caption(const std::string& value)
{
    return text(value, size::caption, color::text3());
}

std::string homeShort(const std::string& path)
{
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (home && *home) {
        std::string h = home;
        while (h.size() > 1 && (h.back() == '/' || h.back() == '\\')) {
            h.pop_back();
        }
        if (path.compare(0, h.size(), h) == 0 &&
            (path.size() == h.size() || path[h.size()] == '/' || path[h.size()] == '\\')) {
            return "~" + path.substr(h.size());
        }
    }
    return path;
}

namespace
{
std::vector<size_t> codepoints(const std::string& s)
{
    std::vector<size_t> at;
    for (size_t i = 0; i < s.size(); i++) {
        if ((s[i] & 0xc0) != 0x80) {
            at.push_back(i);
        }
    }
    return at;
}

float advance(NVGcontext* vg, const std::string& s)
{
    return nvgTextBounds(vg, 0, 0, s.c_str(), nullptr, nullptr);
}

// The middle cut to fit `width`, the end (the file's name) kept longer.
std::string fitMiddle(NVGcontext* vg, const std::string& s, float width)
{
    if (advance(vg, s) <= width) {
        return s;
    }
    std::vector<size_t> at = codepoints(s);
    size_t n = at.size();
    auto cut = [&](size_t keep) {
        size_t tail = std::min(n, keep - keep / 3);
        size_t head = keep - tail;
        std::string a = s.substr(0, head < n ? at[head] : s.size());
        std::string b = tail ? s.substr(at[n - tail]) : "";
        return a + "…" + b;
    };
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        if (advance(vg, cut(mid)) <= width) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return cut(lo);
}

// The start of `s` that fits, with "…" at the end.
std::string fitEnd(NVGcontext* vg, const std::string& s, float width)
{
    if (advance(vg, s) <= width) {
        return s;
    }
    std::vector<size_t> at = codepoints(s); // where each character starts
    size_t n = at.size();
    // The first `keep` characters and "…".
    auto cut = [&](size_t keep) { return s.substr(0, keep < n ? at[keep] : s.size()) + "…"; };
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        if (advance(vg, cut(mid)) <= width) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return cut(lo);
}
} // namespace

float textWidth(const std::string& value, float size)
{
    NVGcontext* vg = Application::getNVGContext();
    nvgFontFaceId(vg, g_regular);
    nvgFontSize(vg, size);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    float box[4]; // the glyphs' box, which is what a label asks for
    nvgTextBounds(vg, 0, 0, value.c_str(), nullptr, box);
    return std::ceil(box[2] - box[0]);
}

PathText::PathText(const std::string& p, float sz, NVGcolor c)
    : fontSize(sz)
    , textColor(c)
{
    // Even, as the rows are: half a pixel would put it below its label.
    setHeight(2 * std::ceil(sz * 0.725f));
    setGrow(1);
    setShrink(1);
    setMinWidth(0);
    setPath(p);
}

void PathText::setPath(const std::string& p)
{
    path = p;
}

void PathText::setColor(NVGcolor c) { textColor = c; }

void PathText::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
                    brls::FrameContext*)
{
    nvgFontFaceId(vg, g_regular);
    nvgFontSize(vg, fontSize);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    std::string s = fitMiddle(vg, homeShort(path), width);
    tip           = s != path ? path : "";
    nvgFillColor(vg, a(textColor));
    nvgText(vg, x, y + height / 2, s.c_str(), nullptr);
}

Icon::Icon(uint32_t cp, float sz, NVGcolor c)
    : codepoint(cp)
    , iconSize(sz)
    , iconColor(c)
{
    setWidth(sz);
    setHeight(sz);
    setShrink(0);
}

void Icon::setIcon(uint32_t cp, NVGcolor c)
{
    codepoint = cp;
    iconColor = c;
}

void Icon::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
                brls::FrameContext*)
{
    drawGlyph(vg, codepoint, x + width / 2, y + height / 2, iconSize, a(iconColor));
}

// --- controls -----------------------------------------------------------------

Pressable::Pressable(std::function<void()> f)
    : onClick(std::move(f))
{
    g_live.insert(this);
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    addGestureRecognizer(new brls::TapGestureRecognizer(
        [this](brls::TapGestureStatus s, brls::Sound* sound) {
            *sound = brls::SOUND_NONE;
            pressed = enabled && (s.state == brls::GestureState::UNSURE ||
                                  s.state == brls::GestureState::START ||
                                  s.state == brls::GestureState::STAY);
            if (s.state == brls::GestureState::END && enabled) {
                // After the gesture: the click may rebuild the page. The
                // keyboard goes on from what was clicked.
                Pressable* self = this;
                brls::sync([self] {
                    if (g_live.count(self)) {
                        g_parked = false;
                        Application::giveFocus(self);
                        self->click();
                    }
                });
            }
        }));
    // O2N_UI_SCRIPT's "press a" (and a controller's A, which is not
    // supported: no focus ring shows for it); hidden, as the window shows
    // no button hints. Keyboard keys never get here: the event filter
    // handles them.
    registerAction(
        "", brls::BUTTON_A,
        [this](brls::View*) {
            Pressable* self = this;
            brls::sync([self] {
                if (g_live.count(self) && self->isEnabled()) {
                    self->click();
                }
            });
            return true;
        },
        true);
}

Pressable::~Pressable() { g_live.erase(this); }

void Pressable::setEnabled(bool on)
{
    enabled = on;
    setAlpha(on ? 1.0f : 0.4f);
    if (!on) {
        pressed = false;
    }
}

void Pressable::hold(double seconds) { heldUntil = now() + seconds; }

namespace
{
double g_heldUntil = 0;
}

void holdClicks(double seconds) { g_heldUntil = now() + seconds; }

void Pressable::click()
{
    if (!enabled || !onClick || now() < heldUntil || now() < g_heldUntil) {
        return;
    }
    auto f = onClick; // the view may go away while it runs
    f();
}

Button::Button(const std::string& text_, Kind k, std::function<void()> f)
    : Pressable(std::move(f))
    , kind(k)
{
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
    setJustifyContent(brls::JustifyContent::CENTER);
    setShrink(0);
    setHeight(CONTROL_HEIGHT);
    setPadding(0, BUTTON_PAD, 0, BUTTON_PAD);
    label = text(text_, size::body, color::text(), Face::SemiBold);
    label->setSingleLine(true);
    addView(label);
    fit();
    restyle();
}

void Button::fit()
{
    if (!fixed) {
        return;
    }
    NVGcontext* vg = Application::getNVGContext();
    float w        = 0;
    if (vg && g_semi >= 0) {
        nvgSave(vg);
        nvgFontFaceId(vg, g_semi);
        nvgFontSize(vg, size::body);
        w = advance(vg, label->getFullText());
        nvgRestore(vg);
    }
    setWidth(w > BUTTON_WIDTH - 2 * BUTTON_PAD ? BUTTON_WIDTH_WIDE : BUTTON_WIDTH);
}

// Colours only: the size stays (a primary button is as wide as before).
void Button::restyle()
{
    NVGcolor c = color::text();
    switch (kind) {
    case Kind::Primary:
        c = color::onAccent();
        break;
    case Kind::Ghost:
        c = selected ? color::text() : color::text2();
        break;
    case Kind::Danger:
        c = color::bad();
        break;
    default:
        break;
    }
    label->setTextColor(enabled ? c : color::text3());
}

void Button::setEnabled(bool on)
{
    enabled = on;
    if (!on) {
        pressed = false;
    }
    restyle();
}

void Button::setLabel(const std::string& t)
{
    label->setText(t);
    fit();
}

void Button::setKind(Kind k)
{
    kind = k;
    restyle();
}

void Button::setSelected(bool on)
{
    selected = on;
    restyle();
}

void Button::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
                  brls::FrameContext* ctx)
{
    bool hov = enabled && hovered(this);
    NVGcolor bg     = nvgRGBA(0, 0, 0, 0);
    NVGcolor border = nvgRGBA(0, 0, 0, 0);
    switch (kind) {
    case Kind::Primary:
        bg = hov ? color::accentHover() : color::accent();
        if (pressed) {
            bg = color::accent();
        }
        break;
    case Kind::Secondary:
        bg     = hov ? nvgRGB(48, 58, 64) : color::field();
        border = hov ? nvgRGB(62, 73, 80) : color::line();
        break;
    case Kind::Ghost:
        if (selected) {
            bg = nvgRGB(46, 56, 62);
        } else if (hov) {
            bg = color::field();
        }
        break;
    case Kind::Danger:
        bg     = hov ? color::alpha(color::bad(), 0.14f) : color::field();
        border = color::alpha(color::bad(), 0.45f);
        break;
    }
    if (pressed && kind != Kind::Primary) {
        bg = nvgRGB(50, 60, 66);
    }
    if (!enabled && kind != Kind::Ghost) {
        // Waiting: the same box in the quiet colours, the label dim.
        bg     = color::field();
        border = color::line();
    }
    if (bg.a > 0) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, y, width, height, CONTROL_RADIUS);
        nvgFillColor(vg, a(bg));
        nvgFill(vg);
    }
    if (border.a > 0) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x + 0.5f, y + 0.5f, width - 1, height - 1, CONTROL_RADIUS);
        nvgStrokeColor(vg, a(border));
        nvgStrokeWidth(vg, 1);
        nvgStroke(vg);
    }
    Box::draw(vg, x, y, width, height, style, ctx);
    if (isFocused() && focusVisible()) {
        drawFocusRing(vg, x, y, width, height, CONTROL_RADIUS);
    }
}

Button* button(const std::string& label, Kind kind, std::function<void()> onClick)
{
    return new Button(label, kind, std::move(onClick));
}

void showIf(brls::View* v, bool on)
{
    auto want = on ? brls::Visibility::VISIBLE : brls::Visibility::GONE;
    // Only a change lays the page out again.
    if (v && v->getVisibility() != want) {
        v->setVisibility(want);
    }
}

void enable(Pressable* b, bool on)
{
    if (b) {
        b->setEnabled(on);
    }
}

IconButton::IconButton(uint32_t glyph, const std::string& tip_, std::function<void()> f)
    : Pressable(std::move(f))
{
    tip = tip_;
    setAlignItems(brls::AlignItems::CENTER);
    setJustifyContent(brls::JustifyContent::CENTER);
    setWidth(CONTROL_HEIGHT);
    setHeight(CONTROL_HEIGHT);
    setShrink(0);
    addView(new Icon(glyph, CONTROL_HEIGHT - 2 * ICON_INSET, color::text2()));
}

void IconButton::draw(NVGcontext* vg, float x, float y, float width, float height,
                      brls::Style style, brls::FrameContext* ctx)
{
    if (enabled && (hovered(this) || pressed)) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, y, width, height, CONTROL_RADIUS);
        nvgFillColor(vg, a(pressed ? nvgRGBA(255, 255, 255, 22) : nvgRGBA(255, 255, 255, 14)));
        nvgFill(vg);
    }
    Box::draw(vg, x, y, width, height, style, ctx);
    if (isFocused() && focusVisible()) {
        drawFocusRing(vg, x, y, width, height, CONTROL_RADIUS);
    }
}

Toggle::Toggle(bool on_, std::function<void(bool)> f)
    : on(on_)
    , onChange(std::move(f))
{
    setWidth(40);
    setHeight(22);
    setShrink(0);
    setOnClick([this] {
        on = !on;
        if (onChange) {
            auto g = onChange; // the view may go away while it runs
            g(on);
        }
    });
}

void Toggle::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
                  brls::FrameContext*)
{
    bool hov = enabled && hovered(this);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, width, height, height / 2);
    nvgFillColor(vg, a(on ? (hov ? color::accentHover() : color::accent())
                          : (hov ? nvgRGB(78, 91, 99) : nvgRGB(62, 73, 80))));
    nvgFill(vg);
    float r = height / 2 - 3;
    nvgBeginPath(vg);
    nvgCircle(vg, on ? x + width - r - 3 : x + r + 3, y + height / 2, r);
    nvgFillColor(vg, a(on ? color::onAccent() : color::text()));
    nvgFill(vg);
    if (isFocused() && focusVisible()) {
        drawFocusRing(vg, x - 3, y - 3, width + 6, height + 6, height / 2 + 3);
    }
}

Select::Select(const std::vector<std::string>& l, int c, std::function<void(int)> f)
    : labels(l)
    , chosen(c)
    , onChange(std::move(f))
{
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
    setWidth(BUTTON_WIDTH_WIDE);
    setHeight(CONTROL_HEIGHT);
    setShrink(1);
    setMinWidth(0);
    setPadding(0, gap::s, 0, gap::m);
    shown = text(" ", size::body, color::text());
    shown->setSingleLine(true);
    shown->setGrow(1);
    shown->setShrink(1);
    addView(shown);
    addView(new Icon(glyph::EXPAND, 20, color::text2()));
    setChosen(c);
    setOnClick([this] {
        std::vector<MenuItem> items;
        for (size_t i = 0; i < labels.size(); i++) {
            MenuItem m;
            m.label   = labels[i];
            m.checked = (int)i == chosen;
            m.act     = [this, i, here = std::weak_ptr<int>(self)] {
                // The page may have been made anew behind the menu.
                if (!here.expired() && (int)i != chosen) {
                    setChosen((int)i);
                    auto g = onChange; // the view may go away while it runs
                    g((int)i);
                }
            };
            items.push_back(m);
        }
        openMenu(this, items, getWidth());
    });
}

void Select::setChosen(int i)
{
    chosen = i;
    shown->setText(i >= 0 && i < (int)labels.size() ? labels[i] : o2n::ui::tr("gui/picker/choose"));
}

void Select::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
                  brls::FrameContext* ctx)
{
    bool hov = enabled && hovered(this);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x + 0.5f, y + 0.5f, width - 1, height - 1, CONTROL_RADIUS);
    nvgFillColor(vg, a(hov ? nvgRGB(48, 58, 64) : color::field()));
    nvgFill(vg);
    nvgStrokeColor(vg, a(hov ? nvgRGB(62, 73, 80) : color::line()));
    nvgStrokeWidth(vg, 1);
    nvgStroke(vg);
    Box::draw(vg, x, y, width, height, style, ctx);
    if (isFocused() && focusVisible()) {
        drawFocusRing(vg, x, y, width, height, CONTROL_RADIUS);
    }
}

Check::Check(const std::string& text_, bool on, std::function<void(bool)> f)
    : checked(on)
    , onChange(std::move(f))
{
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
    setAlignSelf(brls::AlignSelf::FLEX_START);
    setHeight(CONTROL_HEIGHT);
    // The box is drawn in the left padding.
    setPadding(0, gap::s, 0, CHECK_INDENT);
    auto label = text(text_, size::body, color::text());
    label->setSingleLine(true);
    addView(label);
    setOnClick([this] {
        setChecked(!checked);
        if (onChange) {
            auto g = onChange; // the view may go away while it runs
            g(checked);
        }
    });
}

void Check::setChecked(bool on) { checked = on; }

void Check::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
                 brls::FrameContext* ctx)
{
    bool hov = enabled && hovered(this);
    float bx = x, by = y + std::floor((height - CHECK_SIZE) / 2);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, bx, by, CHECK_SIZE, CHECK_SIZE, 4);
    if (checked) {
        nvgFillColor(vg, a(hov ? color::accentHover() : color::accent()));
        nvgFill(vg);
    } else {
        nvgFillColor(vg, a(hov ? nvgRGB(48, 58, 64) : color::field()));
        nvgFill(vg);
        nvgBeginPath(vg);
        nvgRoundedRect(vg, bx + 0.5f, by + 0.5f, CHECK_SIZE - 1, CHECK_SIZE - 1, 3.5f);
        nvgStrokeColor(vg, a(hov ? nvgRGB(86, 98, 106) : nvgRGB(70, 82, 90)));
        nvgStrokeWidth(vg, 1);
        nvgStroke(vg);
    }
    if (checked) {
        drawGlyph(vg, glyph::TICK, bx + CHECK_SIZE / 2, by + CHECK_SIZE / 2, 16,
                  a(color::onAccent()));
    }
    Box::draw(vg, x, y, width, height, style, ctx);
    if (isFocused() && focusVisible()) {
        drawFocusRing(vg, x - 3, y + 2, width + 3, height - 4, CONTROL_RADIUS);
    }
}

Row::Row(std::function<void()> f, float o)
    : Pressable(std::move(f))
    , outset(o)
{
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
}

void Row::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
               brls::FrameContext* ctx)
{
    float hx = x - outset, hw = width + 2 * outset;
    if (enabled && (hovered(this) || pressed)) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, hx, y, hw, height, CONTROL_RADIUS);
        nvgFillColor(vg, a(pressed ? nvgRGBA(255, 255, 255, 18) : color::hover()));
        nvgFill(vg);
    }
    Box::draw(vg, x, y, width, height, style, ctx);
    if (isFocused() && focusVisible()) {
        drawRowRing(vg, hx, y, hw, height, CONTROL_RADIUS);
    }
}

// --- text field -----------------------------------------------------------------

TextField::TextField(const std::string& ph)
    : placeholder(ph)
{
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    setHeight(CONTROL_HEIGHT);
    setGrow(1);
    setShrink(1);
    setMinWidth(0);
    addGestureRecognizer(new brls::TapGestureRecognizer(
        [this](brls::TapGestureStatus s, brls::Sound* sound) {
            *sound = brls::SOUND_NONE;
            if (s.state == brls::GestureState::END) {
                beginEdit(s.position.x);
            }
        }));
}

TextField::~TextField()
{
    if (g_editing == this) {
        g_editing = nullptr;
        SDL_StopTextInput();
    }
}

void TextField::setText(const std::string& v)
{
    if (g_editing == this) {
        return; // the user's typing wins
    }
    value = v;
    caret = value.size();
}

void TextField::setSecret(bool s) { secret = s; }
void TextField::setPlaceholder(const std::string& t) { placeholder = t; }
void TextField::onCommit(std::function<void(const std::string&)> f) { commit = std::move(f); }
void TextField::onEnter(std::function<void()> f) { enter = std::move(f); }

void TextField::setEnabled(bool on)
{
    enabled = on;
    setAlpha(on ? 1.0f : 0.4f);
    if (!on && g_editing == this) {
        endEdit(true);
    }
}

bool TextField::isEditing() const { return g_editing == this; }

void TextField::beginEdit(float clickX)
{
    if (!enabled) {
        return;
    }
    if (g_editing && g_editing != this) {
        g_editing->endEdit(true);
    }
    if (g_editing != this) {
        before    = value;
        g_editing = this;
        SDL_StartTextInput();
    }
    Application::giveFocus(this);
    selectAll = clickX < 0 && !value.empty();
    caret     = clickX < 0 ? value.size() : caretFromX(clickX);
    g_blink   = now();
}

void TextField::endEdit(bool keep)
{
    if (g_editing != this) {
        return;
    }
    g_editing = nullptr;
    SDL_StopTextInput();
    selectAll = false;
    scroll    = 0;
    if (!keep) {
        value = before;
        caret = value.size();
        return;
    }
    if (value != before && commit) {
        auto f        = commit;
        std::string v = value;
        brls::sync([f, v] { f(v); });
    }
}

std::string TextField::shown() const
{
    if (!secret) {
        return value;
    }
    std::string s;
    for (size_t i = 0; i < codepoints(value).size(); i++) {
        s += "•";
    }
    return s;
}

namespace
{
size_t prevCp(const std::string& s, size_t at)
{
    if (at == 0) {
        return 0;
    }
    at--;
    while (at > 0 && (s[at] & 0xc0) == 0x80) {
        at--;
    }
    return at;
}

size_t nextCp(const std::string& s, size_t at)
{
    if (at >= s.size()) {
        return s.size();
    }
    at++;
    while (at < s.size() && (s[at] & 0xc0) == 0x80) {
        at++;
    }
    return at;
}

// The byte offset in the shown text for a caret at byte `at` of `value`.
size_t shownOffset(const std::string& value, size_t at, bool secret)
{
    if (!secret) {
        return at;
    }
    size_t n = 0;
    for (size_t i = 0; i < at && i < value.size(); i++) {
        if ((value[i] & 0xc0) != 0x80) {
            n++;
        }
    }
    return n * 3; // "•" is three bytes
}
} // namespace

size_t TextField::caretFromX(float x)
{
    NVGcontext* vg = Application::getNVGContext();
    nvgFontFaceId(vg, g_regular);
    nvgFontSize(vg, size::body);
    std::string s = shown();
    std::vector<NVGglyphPosition> pos(s.size() + 1);
    int n     = nvgTextGlyphPositions(vg, lastX - scroll, 0, s.c_str(), nullptr, pos.data(),
                                      (int)pos.size());
    size_t cp = 0; // the codepoint index
    for (int i = 0; i < n; i++) {
        float mid = (pos[i].minx + pos[i].maxx) / 2;
        if (x > mid) {
            cp = i + 1;
        }
    }
    std::vector<size_t> at = codepoints(value);
    return cp < at.size() ? at[cp] : value.size();
}

bool TextField::handleKey(const SDL_Event& e)
{
    SDL_Keycode k = e.key.keysym.sym;
    // Not AltGr, which Windows reports as Ctrl+Alt: it types letters.
    bool cmd      = (e.key.keysym.mod & (KMOD_CTRL | KMOD_GUI)) != 0 &&
               (e.key.keysym.mod & (KMOD_ALT | KMOD_MODE)) == 0;
    bool shift    = (e.key.keysym.mod & KMOD_SHIFT) != 0;
    // Command with an arrow or Backspace: to the start or the end (macOS).
    bool line     = (e.key.keysym.mod & KMOD_GUI) != 0;
    g_blink       = now();
    auto eraseAll = [this] {
        value.clear();
        caret     = 0;
        selectAll = false;
    };
    switch (k) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER: {
        auto f = enter;
        endEdit(true);
        if (f) {
            brls::sync(f);
        }
        return true;
    }
    case SDLK_ESCAPE:
        endEdit(false);
        return true;
    case SDLK_TAB:
        endEdit(true);
        g_keyboard = true;
        moveFocus(shift ? -1 : 1);
        return true;
    case SDLK_BACKSPACE:
        if (selectAll) {
            eraseAll();
        } else if (line) {
            value.erase(0, caret);
            caret = 0;
        } else if (caret > 0) {
            size_t p = prevCp(value, caret);
            value.erase(p, caret - p);
            caret = p;
        }
        return true;
    case SDLK_DELETE:
        if (selectAll) {
            eraseAll();
        } else if (caret < value.size()) {
            value.erase(caret, nextCp(value, caret) - caret);
        }
        return true;
    case SDLK_LEFT:
        caret     = selectAll || line ? 0 : prevCp(value, caret);
        selectAll = false;
        return true;
    case SDLK_RIGHT:
        caret     = selectAll || line ? value.size() : nextCp(value, caret);
        selectAll = false;
        return true;
    case SDLK_HOME:
        caret     = 0;
        selectAll = false;
        return true;
    case SDLK_END:
        caret     = value.size();
        selectAll = false;
        return true;
    default:
        break;
    }
    if (cmd && k == SDLK_a) {
        selectAll = !value.empty();
    } else if (cmd && (k == SDLK_c || k == SDLK_x) && !secret) {
        SDL_SetClipboardText(value.c_str());
        if (k == SDLK_x) {
            eraseAll();
        }
    } else if (cmd && k == SDLK_v) {
        if (char* clip = SDL_GetClipboardText()) {
            std::string s;
            for (const char* p = clip; *p; p++) {
                if (*p != '\n' && *p != '\r') {
                    s += *p;
                }
            }
            SDL_free(clip);
            handleText(s.c_str());
        }
    }
    return true;
}

void TextField::handleText(const char* utf8)
{
    if (selectAll) {
        value.clear();
        caret     = 0;
        selectAll = false;
    }
    std::string s = utf8;
    value.insert(caret, s);
    caret += s.size();
    g_blink = now();
}

void TextField::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
                     brls::FrameContext*)
{
    bool editing = g_editing == this;
    bool hov     = enabled && hovered(this);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, width, height, CONTROL_RADIUS);
    nvgFillColor(vg, a(nvgRGB(17, 21, 24)));
    nvgFill(vg);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x + 0.5f, y + 0.5f, width - 1, height - 1, CONTROL_RADIUS);
    nvgStrokeColor(vg, a(editing ? color::accent() : hov ? nvgRGB(70, 82, 89) : color::line()));
    nvgStrokeWidth(vg, editing ? 1.5f : 1);
    nvgStroke(vg);

    float pad = 10, inner = width - 2 * pad;
    lastX = x + pad;
    nvgSave(vg);
    nvgIntersectScissor(vg, x + pad - 2, y, inner + 4, height);
    nvgFontFaceId(vg, g_regular);
    nvgFontSize(vg, size::body);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    std::string s = shown();
    float mid     = y + height / 2;
    if (!editing && !secret && !s.empty()) {
        // Not being edited: a path as everywhere else (~, the middle cut).
        s = fitMiddle(vg, homeShort(s), inner);
        nvgFillColor(vg, a(color::text()));
        nvgText(vg, lastX, mid, s.c_str(), nullptr);
    } else if (s.empty() && !editing) {
        nvgFillColor(vg, a(color::text3()));
        nvgText(vg, lastX, mid, fitMiddle(vg, placeholder, inner).c_str(), nullptr);
    } else {
        size_t so = shownOffset(value, caret, secret);
        float cx  = nvgTextBounds(vg, 0, 0, s.c_str(), s.c_str() + std::min(so, s.size()), nullptr);
        if (!editing) {
            scroll = 0;
        } else if (cx - scroll > inner) {
            scroll = cx - inner;
        } else if (cx - scroll < 0) {
            scroll = cx;
        }
        float tx = lastX - scroll;
        if (editing && selectAll) {
            float w = nvgTextBounds(vg, 0, 0, s.c_str(), nullptr, nullptr);
            nvgBeginPath(vg);
            nvgRect(vg, tx, mid - 10, w, 20);
            nvgFillColor(vg, color::alpha(color::accent(), 0.35f));
            nvgFill(vg);
        }
        nvgFillColor(vg, a(color::text()));
        nvgText(vg, tx, mid, s.c_str(), nullptr);
        if (editing && !selectAll && std::fmod(now() - g_blink, 1.0) < 0.6) {
            nvgBeginPath(vg);
            nvgRect(vg, std::round(tx + cx), mid - 9, 1.5f, 18);
            nvgFillColor(vg, color::text());
            nvgFill(vg);
        }
    }
    nvgRestore(vg);
    if (editing) {
        SDL_Rect r{ (int)x, (int)y, (int)width, (int)height };
        SDL_SetTextInputRect(&r);
    }
    if (isFocused() && focusVisible() && !editing) {
        drawFocusRing(vg, x, y, width, height, CONTROL_RADIUS);
    }
}

PathField pathField(const std::string& placeholder,
                    std::function<void(std::function<void(const std::string&)>)> pick,
                    std::function<void(const std::string&)> commit)
{
    PathField p;
    p.box   = hbox();
    p.field = new TextField(placeholder);
    p.field->onCommit(commit);
    p.box->addView(p.field);
    p.browse = button(o2n::ui::tr("gui/controls/browse"), Kind::Secondary, [pick, commit] {
        pick([commit](const std::string& path) {
            if (!path.empty()) {
                commit(path);
            }
        });
    });
    p.browse->setMarginLeft(gap::s);
    p.box->addView(p.browse);
    return p;
}

// --- progress, choices ------------------------------------------------------------

StatusLine::StatusLine(bool r)
    : right(r)
{
    setHeight(LINE_HEIGHT);
}

void StatusLine::setText(const std::string& t, NVGcolor c)
{
    value     = t;
    textColor = c;
}

void StatusLine::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
                      brls::FrameContext*)
{
    nvgFontFaceId(vg, g_regular);
    nvgFontSize(vg, size::body);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    std::string s = fitEnd(vg, value, width);
    tip           = s != value ? value : "";
    nvgFillColor(vg, a(textColor));
    float in = right ? std::floor(width - advance(vg, s)) : 0;
    nvgText(vg, x + in, y + height / 2, s.c_str(), nullptr);
}

Segmented::Segmented(const std::vector<std::string>& labels, int c, std::function<void(int)> f)
    : chosen(c)
    , onChange(std::move(f))
{
    // The frame: 3 points inside it.
    constexpr float PAD = 3;
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
    setAlignSelf(brls::AlignSelf::FLEX_START);
    setPadding(PAD, PAD, PAD, PAD);
    setShrink(0);
    float n   = (float)std::max<size_t>(labels.size(), 1);
    float sep = 2;
    float tab = std::floor((columns((int)n) - 2 * PAD - (n - 1) * sep) / n);
    setWidth(columns((int)n));
    for (size_t i = 0; i < labels.size(); i++) {
        int idx = (int)i;
        auto b  = button(labels[i], Kind::Ghost, [this, idx] {
            if (idx != chosen) {
                setChosen(idx);
                if (onChange) {
                    onChange(idx);
                }
            }
        });
        // Inside the frame: the whole control is CONTROL_HEIGHT (a row).
        // The chosen one shows by its background, in the same weight.
        b->fixed = false;
        b->setWidth(tab);
        b->setHeight(CONTROL_HEIGHT - 2 * PAD);
        b->setMinWidth(0);
        b->setPadding(0, gap::m, 0, gap::m);
        b->label->setFace(Face::Regular);
        b->label->setShrink(1);
        b->label->setMinWidth(0);
        if (i) {
            b->setMarginLeft(sep);
        }
        addView(b);
        buttons.push_back(b);
    }
    setChosen(c);
}

// The frame inside the box, as a field's: its edges are those of the
// buttons and fields above and below.
void Segmented::draw(NVGcontext* vg, float x, float y, float width, float height,
                     brls::Style style, brls::FrameContext* ctx)
{
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, width, height, CONTROL_RADIUS + 2);
    nvgFillColor(vg, a(nvgRGB(17, 21, 24)));
    nvgFill(vg);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x + 0.5f, y + 0.5f, width - 1, height - 1, CONTROL_RADIUS + 2);
    nvgStrokeColor(vg, a(color::line()));
    nvgStrokeWidth(vg, 1);
    nvgStroke(vg);
    Box::draw(vg, x, y, width, height, style, ctx);
}

void Segmented::setEnabled(bool on)
{
    for (auto* b : buttons) {
        b->setEnabled(on);
    }
}

void Segmented::setChosen(int i)
{
    chosen = i;
    for (size_t k = 0; k < buttons.size(); k++) {
        buttons[k]->setSelected((int)k == i);
    }
}

// --- layout -------------------------------------------------------------------------

brls::Box* vbox()
{
    auto b = new brls::Box(brls::Axis::COLUMN);
    b->setAlignItems(brls::AlignItems::STRETCH);
    return b;
}

brls::Box* hbox()
{
    auto b = new brls::Box(brls::Axis::ROW);
    b->setAlignItems(brls::AlignItems::CENTER);
    return b;
}

brls::View* spacer()
{
    auto b = new brls::Box();
    b->setGrow(1);
    b->setShrink(1);
    b->setMinWidth(0);
    return b;
}

List::List()
    : Box(brls::Axis::COLUMN)
{
    setAlignItems(brls::AlignItems::STRETCH);
}

void List::setProgress(bool on, float f)
{
    progress = on;
    fraction = f;
}

void List::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
                brls::FrameContext* ctx)
{
    Box::draw(vg, x, y, width, height, style, ctx);
    bool first = true;
    for (brls::View* v : getChildren()) {
        if (v->getVisibility() != brls::Visibility::VISIBLE) {
            continue;
        }
        float top = std::floor(v->getY());
        bool bar  = first && progress;
        first     = false;
        nvgBeginPath(vg);
        nvgRect(vg, x, bar ? top - 1 : top, width, bar ? 3 : 1);
        nvgFillColor(vg, a(color::line()));
        nvgFill(vg);
        if (!bar) {
            continue;
        }
        float x0 = x, w = width * std::clamp(fraction, 0.0f, 1.0f);
        if (fraction < 0) {
            double t = std::fmod(now(), 1.6) / 1.6;
            w        = width * 0.28f;
            x0       = x - w + (float)t * (width + w);
            Application::setActiveEvent(true);
        }
        nvgSave(vg);
        nvgIntersectScissor(vg, x, top - 1, width, 3);
        nvgBeginPath(vg);
        nvgRect(vg, x0, top - 1, w, 3);
        nvgFillColor(vg, a(color::accent()));
        nvgFill(vg);
        nvgRestore(vg);
    }
}

PathLink::PathLink(std::function<void(const std::string&)> open)
    : Pressable([this, open] {
        if (!path.empty() && open) {
            open(path);
        }
    })
{
    setAxis(brls::Axis::ROW);
    setAlignItems(brls::AlignItems::CENTER);
    setHeight(CONTROL_HEIGHT);
    setGrow(1);
    setShrink(1);
    setMinWidth(0);
    shown = new PathText("", size::body, color::text2());
    addView(shown);
    icon = new Icon(glyph::OPEN, 14, color::text3());
    icon->setMarginLeft(gap::s);
    addView(icon);
}

void PathLink::setPath(const std::string& p)
{
    path = p;
    shown->setPath(p);
}

void PathLink::draw(NVGcontext* vg, float x, float y, float width, float height,
                    brls::Style style, brls::FrameContext* ctx)
{
    bool over = hovered(this);
    shown->setColor(over ? color::accent() : color::text2());
    icon->setIcon(glyph::OPEN, over ? color::accent() : color::text3());
    Box::draw(vg, x, y, width, height, style, ctx);
    if (isFocused() && focusVisible()) {
        drawFocusRing(vg, x - gap::xs, y, width + 2 * gap::xs, height, CONTROL_RADIUS);
    }
}

namespace
{
// Where a text in a row stands on the title's line, also when it wraps.
constexpr float TEXT_INSET = (CONTROL_HEIGHT - size::body) / 2;
constexpr float MARK_SIZE  = 18;
} // namespace

ListRow::ListRow(const std::string& t, float l)
    : Box(brls::Axis::ROW)
    , label(l)
{
    setAlignItems(brls::AlignItems::FLEX_START);
    setPadding(9, 0, 9, 0);
    name = hbox();
    name->setMinHeight(CONTROL_HEIGHT);
    title = text(t, size::body, color::text());
    if (label > 0) {
        name->setWidth(label);
        name->setShrink(0);
        title->setSingleLine(true);
        title->setMarginRight(gap::m);
    } else {
        name->setGrow(1);
        name->setShrink(1);
        name->setMinWidth(0);
        name->setMarginRight(gap::l);
    }
    // The whole width: a text in just its own is cut when that is rounded.
    title->setGrow(1);
    title->setShrink(1);
    name->addView(title);
    addView(name);
    value = vbox();
    value->setGrow(label > 0 ? 1 : 0);
    value->setShrink(1);
    value->setMinWidth(0);
    addView(value);
}

ListRow* ListRow::add(brls::View* control)
{
    if (!controls) {
        controls = hbox();
        controls->setHeight(CONTROL_HEIGHT);
        controls->setShrink(0);
        addView(controls);
        place();
    }
    if (!controls->getChildren().empty()) {
        control->setMarginLeft(gap::s);
    }
    controls->addView(control);
    return this;
}

ListRow* ListRow::fill(brls::View* control)
{
    control->setMinWidth(0);
    value->addView(control);
    return this;
}

void ListRow::setNote(const std::string& what, NVGcolor c)
{
    if (!note) {
        note = text(" ", size::body, c);
        note->setMarginTop(TEXT_INSET);
        note->setMarginBottom(TEXT_INSET);
        value->addView(note);
    }
    note->setText(what);
    note->setTextColor(c);
    showIf(note, !what.empty());
    place();
}

// The note stands on the title's line, or under the value there is. It and
// a path keep off the controls; without controls they end at the row's edge.
void ListRow::place()
{
    float off = controls ? gap::l : 0;
    for (brls::View* v : { (brls::View*)path, (brls::View*)note }) {
        if (v && v->getMarginRight() != off) {
            v->setMarginRight(off);
        }
    }
    bool under = false;
    for (brls::View* v : value->getChildren()) {
        if (v == note) {
            break;
        }
        under = under || v->getVisibility() == brls::Visibility::VISIBLE;
    }
    if (note && under != noteUnder) {
        noteUnder = under;
        note->setMarginTop(under ? gap::xs : TEXT_INSET);
        note->setMarginBottom(under ? gap::xs : TEXT_INSET);
    }
}

void ListRow::setPath(const std::string& where, std::function<void(const std::string&)> open)
{
    if (!path) {
        path = new PathLink(std::move(open));
        value->addView(path);
    }
    path->setPath(where);
    showIf(path, !where.empty());
    place();
}

void ListRow::setMark(uint32_t glyph, NVGcolor c)
{
    if (!mark) {
        mark = new Icon(glyph, MARK_SIZE, c);
        mark->setMarginRight(gap::m);
        name->addView(mark, 0);
    }
    mark->setIcon(glyph, c);
}

Text* groupTitle(const std::string& what, bool first)
{
    auto t = text(what, size::lead, color::text(), Face::SemiBold);
    t->setMarginTop(first ? 0 : gap::xxl + gap::xs);
    t->setMarginBottom(gap::m);
    return t;
}

void add(brls::Box* box, brls::View* v, float before)
{
    if (!box->getChildren().empty() && before > 0) {
        if (box->getAxis() == brls::Axis::ROW) {
            v->setMarginLeft(before);
        } else {
            v->setMarginTop(before);
        }
    }
    box->addView(v);
}

void clear(brls::Box* box, brls::View* keep)
{
    if (inside(Application::getCurrentFocus(), box)) {
        g_parked = !keep;
        Application::giveFocus(keep ? keep : g_parking);
    }
    if (g_editing && inside(g_editing, box)) {
        g_editing->endEdit(true);
    }
    box->clearViews(true);
    g_tipFor = nullptr;
}

static void measureAgain(brls::View* v)
{
    if (YGNodeHasMeasureFunc(v->getYGNode())) {
        YGNodeMarkDirty(v->getYGNode());
    }
    if (auto box = dynamic_cast<brls::Box*>(v)) {
        for (brls::View* child : box->getChildren()) {
            measureAgain(child);
        }
    }
    if (v->isDetached()) {
        v->invalidate(); // a layout of its own (what a page scrolls)
    }
}

void addPage(brls::Box* box, brls::View* page)
{
    box->addView(page);
    measureAgain(page);
    page->invalidate();
}

namespace
{
// The width of a page's content: PAGE_WIDTH, or PAGE_WIDTH_SMALL where that
// does not fit. No width between them, which would leave the grid. The
// header has the same, so both share their edges.
float pageWidth(float width)
{
    return width >= PAGE_WIDTH + 2 * gap::xl ? PAGE_WIDTH : PAGE_WIDTH_SMALL;
}

// A page's header or body. (Yoga keeps a child at 100% width with a max
// width full width: the side padding does it instead, set before drawing
// when the width changed.)
class PageBody : public brls::Box
{
  public:
    PageBody(float top, float bottom, bool rule)
        : Box(brls::Axis::COLUMN)
        , rule(rule)
    {
        setAlignItems(brls::AlignItems::STRETCH);
        setPadding(top, gap::xxl, bottom, gap::xxl);
    }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        if (width != laidOut) {
            laidOut    = width;
            float room = std::max(2.0f * gap::l, width - pageWidth(width));
            float left = std::floor(room / 2);
            setPaddingLeft(left);
            setPaddingRight(room - left);
        }
        Box::draw(vg, x, y, width, height, style, ctx);
        if (rule) {
            // The header's lower edge, across the whole page.
            nvgBeginPath(vg);
            nvgRect(vg, x, y + height - 1, width, 1);
            nvgFillColor(vg, a(color::line()));
            nvgFill(vg);
        }
    }

  private:
    bool rule;
    float laidOut = 0; // the width the padding is for
};
} // namespace

namespace
{
// A page's scroller that never shows the space below its content: when a
// page gets shorter (a list after a long game page, a step list swapped for
// a notice), borealis keeps the old offset until the next wheel event.
class PageScroller : public brls::ScrollingFrame
{
  public:
    explicit PageScroller(bool stick)
        : stick(stick)
    {
    }

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        float most = std::max(0.0f, getContentHeight() - getScrollingAreaHeight());
        // A log follows its new lines while it is read at its end (a
        // scroll up by hand stops that until the end is reached again).
        bool grew = most > lastMost + 0.5f;
        if (getContentOffsetY() > most + 0.5f || (stick && atEnd && grew)) {
            setContentOffsetY(most, false);
        }
        lastMost = most;
        atEnd    = getContentOffsetY() >= most - 4;
        brls::ScrollingFrame::draw(vg, x, y, width, height, style, ctx);
    }

  private:
    bool stick;
    bool atEnd     = true;
    float lastMost = -1;
};
} // namespace

Page page(bool stickToEnd)
{
    auto root = vbox();
    root->setGrow(1);
    root->setAlignSelf(brls::AlignSelf::STRETCH);
    auto head = new PageBody(gap::xl, gap::l, true);
    head->setShrink(0);
    root->addView(head);
    auto sf = new PageScroller(stickToEnd);
    sf->setScrollingBehavior(brls::ScrollingBehavior::NATURAL);
    sf->setGrow(1);
    sf->setShrink(1);
    sf->setAlignSelf(brls::AlignSelf::STRETCH);
    sf->setFocusable(false);
    auto col = new PageBody(gap::xl, gap::xxl, false);
    sf->setContentView(col);
    root->addView(sf);
    return { root, head, col, sf };
}

GameIcon gameIcon()
{
    auto tile = new brls::Box(brls::Axis::ROW);
    tile->setWidth(HEAD_HEIGHT);
    tile->setHeight(HEAD_HEIGHT);
    tile->setShrink(0);
    tile->setJustifyContent(brls::JustifyContent::CENTER);
    tile->setAlignItems(brls::AlignItems::CENTER);
    tile->setBackgroundColor(color::field());
    tile->setCornerRadius(CONTROL_RADIUS);
    tile->addView(new Icon(glyph::GAMES, 24, color::text3()));
    auto picture = new brls::Image();
    picture->setPositionType(brls::PositionType::ABSOLUTE);
    picture->setPositionTop(0);
    picture->setPositionLeft(0);
    picture->setWidth(HEAD_HEIGHT);
    picture->setHeight(HEAD_HEIGHT);
    picture->setCornerRadius(CONTROL_RADIUS);
    picture->setVisibility(brls::Visibility::INVISIBLE);
    tile->addView(picture);
    return { tile, picture };
}

PageHead pageHead(brls::Box* header, const std::string& title, bool withMeta,
                  std::function<void()> back, const std::string& backTip)
{
    PageHead h{};
    auto row = hbox();
    // The same height on every page, whatever it holds.
    row->setHeight(HEAD_HEIGHT);
    if (back) {
        auto b = new Row(std::move(back));
        b->setWidth(CONTROL_HEIGHT);
        b->setHeight(CONTROL_HEIGHT);
        b->setJustifyContent(brls::JustifyContent::CENTER);
        b->setAlignItems(brls::AlignItems::CENTER);
        b->setMarginLeft(-ICON_INSET);
        b->setMarginRight(gap::xs);
        b->tip = backTip;
        b->addView(new Icon(glyph::BACK, 20, color::text2()));
        row->addView(b);
        h.back = b;
    }
    h.title = pageTitle(title);
    h.title->setSingleLine(true);
    h.title->setShrink(1);
    if (withMeta) {
        GameIcon game = gameIcon();
        game.tile->setMarginRight(gap::m);
        row->addView(game.tile);
        h.icon = game.picture;
        auto names = vbox();
        names->setShrink(1);
        names->setMinWidth(0);
        names->addView(h.title);
        // A space, not "": borealis lays out an empty label badly.
        h.meta = text(" ", size::note, color::text2());
        h.meta->setSingleLine(true);
        h.meta->setMarginTop(2);
        names->addView(h.meta);
        row->addView(names);
    } else {
        row->addView(h.title);
    }
    row->addView(spacer());
    h.actions = hbox();
    h.actions->setShrink(0);
    row->addView(h.actions);
    header->addView(row);
    return h;
}

// --- dialogs ----------------------------------------------------------------------------

namespace
{
class DialogRoot : public brls::Box
{
  public:
    DialogRoot()
        : Box(brls::Axis::COLUMN)
    {
        setJustifyContent(brls::JustifyContent::CENTER);
        setAlignItems(brls::AlignItems::CENTER);
        setWidthPercentage(100);
        setHeightPercentage(100);
        setBackgroundColor(nvgRGBA(5, 8, 10, 150));
    }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        beginFrame(this);
        Box::draw(vg, x, y, width, height, style, ctx);
        drawOverlay(vg, this);
    }
};

class DialogActivity : public brls::Activity
{
  public:
    using brls::Activity::Activity;
    bool isTranslucent() override { return true; }
};

// 0: Cancel, 1: yes, 2: the other answer of choose().
void closeDialogWith(int answer)
{
    if (g_dialogs.empty()) {
        return;
    }
    Dialog d = g_dialogs.back();
    if (d.collect) {
        d.collect();
    }
    g_dialogs.pop_back();
    if (g_editing && inside(g_editing, topRoot())) {
        g_editing->endEdit(false);
    }
    Application::popActivity(brls::TransitionAnimation::NONE, [d, answer] {
        // The page may have been made anew behind it.
        if (alive(d.from) && inside(d.from, topRoot())) {
            Application::giveFocus(d.from);
        }
        const std::function<void()>& f = answer == 1 ? d.yes : answer == 2 ? d.other : d.no;
        if (f) {
            f();
        }
    });
}

void closeDialog(bool yes)
{
    closeDialogWith(yes ? 1 : 0);
}

void openDialog(const std::string& title, const std::string& message, brls::View* extra,
                const std::string& yes, Kind yesKind, const std::string& no, Dialog d,
                const std::string& other = "", float width = 0)
{
    if (!g_dialogs.empty() && g_dialogs.back().menu) {
        closeDialog(false); // a menu goes first
    }
    auto root = new DialogRoot();
    auto box  = vbox();
    // Three buttons need the room of three.
    box->setWidth(width > 0       ? width
                  : other.empty() ? 460
                                  : 3 * BUTTON_WIDTH + 2 * gap::s + 2 * gap::xl);
    box->setBackgroundColor(color::panel());
    box->setBorderColor(nvgRGB(58, 68, 74));
    box->setBorderThickness(1);
    box->setCornerRadius(10);
    box->setPadding(gap::xl, gap::xl, gap::xl, gap::xl);
    box->addView(heading(title));
    if (!message.empty()) {
        auto m = body(message);
        m->setMarginTop(gap::s);
        box->addView(m);
    }
    if (extra) {
        extra->setMarginTop(gap::l);
        box->addView(extra);
    }
    auto buttons = hbox();
    buttons->setJustifyContent(brls::JustifyContent::FLEX_END);
    buttons->setMarginTop(gap::xl);
    Button* cancel = nullptr;
    if (!no.empty()) {
        cancel = button(no, Kind::Secondary, [] { closeDialog(false); });
        buttons->addView(cancel);
    }
    if (!other.empty()) {
        auto o = button(other, Kind::Secondary, [] { closeDialogWith(2); });
        o->setMarginLeft(gap::s);
        buttons->addView(o);
    }
    auto ok = button(yes, yesKind, [] { closeDialog(true); });
    ok->setMarginLeft(gap::s);
    buttons->addView(ok);
    box->addView(buttons);
    root->addView(box);
    d.from = Application::getCurrentFocus();
    g_dialogs.push_back(d);
    // borealis keeps the focused view while the dialog is open and gives
    // the focus back to it: park it on a view that stays.
    if (g_parking) {
        Application::giveFocus(g_parking);
    }
    if (g_editing) {
        g_editing->endEdit(true);
    }
    Application::pushActivity(new DialogActivity(root), brls::TransitionAnimation::NONE);
    if (extra && dynamic_cast<TextField*>(extra)) {
        static_cast<TextField*>(extra)->beginEdit();
    } else {
        // A question with a risk starts on Cancel.
        Application::giveFocus(!d.enterYes && cancel ? (brls::View*)cancel : ok);
    }
}
} // namespace

void openMenu(brls::View* anchor, const std::vector<MenuItem>& items, float width, float inset)
{
    // The whole window takes the click that closes it; the menu lies on it.
    auto root = new DialogRoot();
    root->setBackgroundColor(nvgRGBA(0, 0, 0, 0));
    auto outside = new Pressable([] { closeDialog(false); });
    outside->setFocusable(false);
    outside->setPositionType(brls::PositionType::ABSOLUTE);
    outside->setPositionTop(0);
    outside->setPositionLeft(0);
    outside->setWidthPercentage(100);
    outside->setHeightPercentage(100);
    root->addView(outside);
    auto box = vbox();
    float w  = width > 0 ? width : 220;
    float h  = items.size() * (float)CONTROL_HEIGHT + 2 * gap::xs + 2;
    box->setPositionType(brls::PositionType::ABSOLUTE);
    box->setWidth(w);
    box->setPadding(gap::xs, gap::xs, gap::xs, gap::xs);
    box->setBackgroundColor(nvgRGB(35, 43, 48));
    box->setBorderColor(nvgRGB(58, 68, 74));
    box->setBorderThickness(1);
    box->setCornerRadius(RADIUS);
    brls::Rect at = anchor->getFrame();
    float left    = std::max((float)gap::s, at.getMaxX() - inset - w);
    float top     = at.getMaxY() + gap::xs;
    if (top + h > Application::contentHeight - gap::s) {
        top = std::max((float)gap::s, at.getMinY() - gap::xs - h);
    }
    box->setPositionLeft(left);
    box->setPositionTop(top);
    Pressable* start = nullptr;
    for (const auto& it : items) {
        auto r = new Row([act = it.act] {
            Dialog d = g_dialogs.back();
            d.no     = act; // after the menu is gone
            g_dialogs.back() = d;
            closeDialog(false);
        });
        r->setHeight(CONTROL_HEIGHT);
        r->setPadding(0, gap::s, 0, gap::m - gap::xs);
        auto l = text(it.label, size::body, it.danger ? color::bad() : color::text());
        l->setSingleLine(true);
        l->setGrow(1);
        l->setShrink(1);
        r->addView(l);
        if (it.checked) {
            r->addView(new Icon(glyph::TICK, 18, color::accent()));
        }
        r->setEnabled(it.enabled);
        box->addView(r);
        if (it.enabled && (!start || it.checked)) {
            start = r;
        }
    }
    root->addView(box);
    Dialog d;
    d.enterYes = false;
    d.from     = anchor;
    d.menu     = true;
    g_dialogs.push_back(d);
    if (g_parking) {
        Application::giveFocus(g_parking);
    }
    if (g_editing) {
        g_editing->endEdit(true);
    }
    Application::pushActivity(new DialogActivity(root), brls::TransitionAnimation::NONE);
    if (start) {
        Application::giveFocus(start);
    }
}

void setParkingFocus(brls::View* v) { g_parking = v; }

void confirm(const std::string& title, const std::string& message, const std::string& yes,
             std::function<void()> onYes, bool danger, bool enterYes)
{
    Dialog d;
    d.yes      = std::move(onYes);
    d.enterYes = enterYes && !danger;
    openDialog(title, message, nullptr, yes, danger ? Kind::Danger : Kind::Primary, o2n::ui::tr("gui/controls/cancel"), d);
}

void choose(const std::string& title, const std::string& message, const std::string& other,
            std::function<void()> onOther, const std::string& yes, std::function<void()> onYes)
{
    Dialog d;
    d.yes   = std::move(onYes);
    d.other = std::move(onOther);
    openDialog(title, message, nullptr, yes, Kind::Primary, o2n::ui::tr("gui/controls/cancel"), d, other);
}

void alert(const std::string& title, const std::string& message)
{
    openDialog(title, message, nullptr, o2n::ui::tr("gui/controls/ok"), Kind::Primary, "", Dialog{});
}

void ask(const std::string& title, const std::string& message, const std::string& current,
         const std::string& ok, std::function<void(const std::string&)> done)
{
    auto field = new TextField();
    field->setText(current);
    field->setGrow(0);
    field->onEnter([] { closeDialog(true); });
    auto text = std::make_shared<std::string>(current);
    Dialog d;
    d.collect = [field, text] { *text = field->getText(); };
    d.yes     = [text, done] { done(*text); };
    openDialog(title, message, field, ok, Kind::Primary, o2n::ui::tr("gui/controls/cancel"), d);
}

void form(const std::string& title, brls::View* content, float width, const std::string& yes,
          Kind yesKind, std::function<void()> collect, std::function<void()> onYes)
{
    Dialog d;
    d.collect  = std::move(collect);
    d.yes      = std::move(onYes);
    d.enterYes = yesKind != Kind::Danger;
    openDialog(title, "", content, yes, yesKind, o2n::ui::tr("gui/controls/cancel"), d, "", width);
}
} // namespace o2n::desk
