#include "i18n.hpp"
#include "widgets.hpp"

#include <SDL2/SDL_clipboard.h>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "usb_driver.hpp"

namespace o2n::gui
{
std::string sizeText(double bytes)
{
    char t[32];
    if (bytes >= 1e9) {
        std::snprintf(t, sizeof(t), "%.2f GB", bytes / 1e9);
    } else if (bytes >= 1e6) {
        std::snprintf(t, sizeof(t), "%.0f MB", bytes / 1e6);
    } else {
        // A small file (a game.ini) in KB, not as "0 MB"; one under 1 KB is 1 KB.
        std::snprintf(t, sizeof(t), "%.0f KB", bytes > 0 && bytes < 1e3 ? 1.0 : bytes / 1e3);
    }
    return t;
}

using ui::tr;
using ui::trf;
namespace
{
std::string progressPhase(const Task& t)
{
    if (t.phase == "extract") {
        return tr("gui/progress/shader_find");
    }
    if (t.phase == "translate" || t.phase == "compile") {
        auto phase = t.phase == "translate" ? tr("gui/progress/shader_translate")
                                            : tr("gui/progress/shader_compile");
        return t.text.find("second version") == std::string::npos
                   ? phase : trf("gui/progress/second_pass", phase);
    }
    if (t.phase == "scanning") {
        return tr("gui/progress/movie_scanning");
    }
    if (t.phase == "probing") {
        return tr("gui/progress/movie_probing");
    }
    if (t.phase == "extracting") {
        return tr("gui/progress/movie_extracting");
    }
    if (t.phase == "encoding") {
        return tr("gui/progress/movie_encoding");
    }
    if (t.phase == "packing") {
        return tr("gui/progress/movie_packing");
    }
    return t.text;
}

std::string progressUnit(const Task& t, double count)
{
    if (t.unitKey == "shaders") {
        return tr("gui/progress/shaders");
    }
    if (t.unitKey == "sources") {
        return tr("gui/progress/sources");
    }
    if (t.unitKey == "files") {
        return count == 1 ? tr("gui/progress/file") : tr("gui/progress/files");
    }
    if (t.unitKey == "movies") {
        return count == 1 ? tr("gui/progress/movie") : tr("gui/progress/movies");
    }
    return t.unit;
}
}

std::string progressText(const Task& t)
{
    std::string s = progressPhase(t);
    bool scanning = t.total <= 0 && t.done > 0 && (t.phase == "scanning" || t.unit == "files");
    if (t.total > 0 || scanning) {
        std::string n;
        if (t.unit == "bytes") {
            n = trf("gui/progress/amount", sizeText(t.done), sizeText(t.total));
        } else if (t.unit == "%") {
            char percent[16];
            std::snprintf(percent, sizeof(percent), "%.0f %%", 100 * t.done / t.total);
            n = percent;
        } else {
            n = scanning ? trf("gui/progress/count", t.done)
                         : trf("gui/progress/number", t.done, t.total);
            std::string unit = progressUnit(t, scanning ? t.done : t.total);
            if (!unit.empty()) {
                n = trf("gui/progress/unit", n, unit);
            }
        }
        s = s.empty() ? n : trf("gui/progress/text", s, n);
    }
    if (s.empty()) {
        if (!t.etaSec) {
            return t.left;
        }
        s = tr("gui/progress/working");
    }
    if (t.etaSec) {
        long long seconds = t.etaSec;
        long long minutes = seconds / 60 + (seconds % 60 >= 30);
        std::string eta;
        if (seconds < 60) {
            eta = tr("gui/progress/eta_under_minute");
        } else if (minutes >= 60) {
            eta = trf("gui/progress/eta_hours", minutes / 60, minutes % 60);
        } else {
            eta = trf("gui/progress/eta_minutes", minutes);
        }
        s = trf("gui/progress/with_eta", s, eta);
    } else if (!t.left.empty()) {
        s = trf("gui/progress/with_eta", s, t.left);
    }
    return s;
}

float progressFraction(const Task& t)
{
    if (t.fraction >= 0) {
        return static_cast<float>(t.fraction);
    }
    return t.total > 0 ? (float)(t.done / t.total) : -1.f;
}

std::string tidy(const std::string& text)
{
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (!home || std::string(home).size() < 2) {
        return text;
    }
    std::string h = home, out;
    while (h.size() > 1 && (h.back() == '/' || h.back() == '\\')) {
        h.pop_back();
    }
    size_t i = 0;
    while (i < text.size()) {
        bool start = i == 0 || text[i - 1] == ' ' || text[i - 1] == '\n' || text[i - 1] == '(';
        if (start && text.compare(i, h.size(), h) == 0 &&
            (i + h.size() == text.size() || text[i + h.size()] == '/' ||
             text[i + h.size()] == '\\')) {
            out += "~";
            i += h.size();
        } else {
            out += text[i++];
        }
    }
    return out;
}

std::string errorText(const Task& t)
{
    return tidy(sentence(t.error) + (t.fix.empty() ? "" : "\n" + sentence(t.fix)));
}

std::string sentence(const std::string& in)
{
    std::string s = in;
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) {
        s.pop_back();
    }
    if (s.empty()) {
        return s;
    }
    if (s[0] >= 'a' && s[0] <= 'z') {
        s[0] = (char)(s[0] - 'a' + 'A');
    }
    // No full stop at the end of a line, as on every label.
    if (s.back() == '.' && (s.size() < 2 || s[s.size() - 2] != '.')) {
        s.pop_back();
    }
    return s;
}

std::string capital(const std::string& in)
{
    size_t n = 0;
    while (n < in.size() && in[n] >= 'a' && in[n] <= 'z') {
        n++;
    }
    if (n == 0 || (n < in.size() && in[n] != ' ' && in[n] != ',')) {
        return in;
    }
    std::string s = in;
    s[0]          = (char)(s[0] - 'a' + 'A');
    return s;
}

Problem::Problem()
    : Box(brls::Axis::COLUMN)
{
    using namespace o2n::desk;
    what = body("");
    what->setTextColor(color::bad());
    addView(what);
    fix = body("");
    fix->setTextColor(color::text());
    fix->setMarginTop(gap::s);
    addView(fix);
    setVisibility(brls::Visibility::GONE);
}

void Problem::set(const Task* t)
{
    if (!t) {
        setText("", "");
    } else {
        setText(t->error, t->fix);
    }
}

void Problem::setText(const std::string& w, const std::string& f)
{
    what->setText(tidy(sentence(w)));
    fix->setText(tidy(sentence(f)));
    fix->setVisibility(f.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
    setVisibility(w.empty() && f.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
}

ByHand::ByHand(std::function<void()> d)
    : Box(brls::Axis::COLUMN)
    , done(std::move(d))
{
    timer.setCallback([this] { look(); });
    using namespace o2n::desk;
    auto head = new ListRow(o2n::ui::tr("gui/release/run_this_in_a_terminal_then_connect_the_cable_again"), 0);
    head->setMark(glyph::TODO, color::text3()); // in line with the rows around it
    copy = button(o2n::ui::tr("gui/release/copy_command"), Kind::Secondary, [this] {
        if (SDL_SetClipboardText(command.c_str()) == 0) {
            copy->setLabel(o2n::ui::tr("gui/games/copied"));
        }
    });
    head->add(copy);
    addView(head);
    shown = text(" ", size::note, color::text2());
    shown->setMarginLeft(18 + gap::m); // under the text, past the mark
    shown->setMarginBottom(gap::m);
    addView(shown);
    setVisibility(brls::Visibility::GONE);
}

ByHand::~ByHand()
{
    *alive = false;
    timer.stop();
}

void ByHand::look()
{
    if (looking) {
        return;
    }
    looking = true;
    std::thread([this, a = alive] {
        bool there = usbDriverThere();
        brls::sync([this, a, there] {
            if (!*a) { // the page is gone
                return;
            }
            looking = false;
            if (!command.empty() && there != remove) {
                done();
            }
        });
    }).detach();
}

void ByHand::set(const std::string& c, bool r)
{
    if (c.empty() != command.empty()) {
        c.empty() ? timer.stop() : timer.start(2000);
    }
    remove = r;
    if (c != command) {
        command = c;
        copy->setLabel(o2n::ui::tr("gui/release/copy_command"));
        if (!c.empty()) {
            shown->setText(c);
        }
    }
    o2n::desk::showIf(this, !c.empty());
}
}
