// Desktop checks: a line-based script of button presses, waits and
// screenshots, read from $O2N_UI_SCRIPT. Screenshots go to
// $O2N_UI_SHOTS/<name>.ppm. Not built into the console's app.
//
//   wait 500          milliseconds
//   press a|b|x|y|l|r|plus|minus|up|down|left|right [count]
//                     waits while input is blocked (a screen moving in,
//                     a removal running), where a player's press is not
//                     read: it goes to what is on screen afterwards
//   to <text>         presses down, then up, until the view with that text
//                     has the focus; an error when there is none
//   expect <text>[ = <value>]
//                     an error when another view has the focus, or its value
//                     (a row's right side) is another one
//   lacks <text>      an error when a view on the screen has that text
//   shot <name>
//   focus             log the focused view and its texts
//   move <from> <to>  renames a file or folder of the test card
//                     ($O2N_SD_ROOT): what happens to it behind the app's back
//   absent <path>     an error when the test card has that file or folder
//   present <path>    an error when it has not
//   quit
//
// A view's text is its first label's. Errors are logged as "script: error".
#include "script.hpp"

#include <borealis.hpp>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <sstream>
#include <vector>

#if defined(O2N_UI_DESKTOP) && defined(BOREALIS_USE_OPENGL)
#include <glad/glad.h>
#endif

namespace o2n::ui::script
{
#ifdef O2N_UI_DESKTOP
namespace
{
std::deque<std::string> g_lines;
double g_resume = 0;
// `to`: what had the focus before its last press, and its direction.
std::string g_seen;
bool g_up = false;

double nowMs()
{
    using namespace std::chrono;
    return (double)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool buttonFor(const std::string& n, brls::ControllerButton& b)
{
    static const struct {
        const char* name;
        brls::ControllerButton button;
    } k[] = {
        {"a", brls::BUTTON_A},          {"b", brls::BUTTON_B},
        {"x", brls::BUTTON_X},          {"y", brls::BUTTON_Y},
        {"l", brls::BUTTON_LB},         {"r", brls::BUTTON_RB},
        {"plus", brls::BUTTON_START},   {"minus", brls::BUTTON_BACK},
        {"up", brls::BUTTON_NAV_UP},    {"down", brls::BUTTON_NAV_DOWN},
        {"left", brls::BUTTON_NAV_LEFT}, {"right", brls::BUTTON_NAV_RIGHT},
    };
    for (auto& e : k) {
        if (n == e.name) {
            b = e.button;
            return true;
        }
    }
    return false;
}

void shot(const std::string& name)
{
    const char* dir = std::getenv("O2N_UI_SHOTS");
    std::string path = std::string(dir && *dir ? dir : ".") + "/" + name + ".ppm";
#ifndef BOREALIS_USE_OPENGL
    // Read back from OpenGL only (borealis's Direct3D 11 build has none).
    brls::Logger::error("script: no shot {} (this build does not draw with OpenGL)", path);
#else
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    int w = vp[2], h = vp[3];
    std::vector<unsigned char> px((size_t)w * h * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px.data());
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        return;
    }
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--) {
        std::fwrite(&px[(size_t)y * w * 3], 1, (size_t)w * 3, f);
    }
    std::fclose(f);
    brls::Logger::info("script: shot {}", path);
#endif
}

// The texts of a view as it shows them, from the first label on.
void texts(brls::View* v, std::vector<std::string>& out)
{
    if (!v || v->getVisibility() != brls::Visibility::VISIBLE) {
        return;
    }
    if (auto l = dynamic_cast<brls::Label*>(v)) {
        if (!l->getFullText().empty()) {
            out.push_back(l->getFullText());
        }
    } else if (auto b = dynamic_cast<brls::Box*>(v)) {
        for (brls::View* c : b->getChildren()) {
            texts(c, out);
        }
    }
}

std::vector<std::string> focusTexts()
{
    std::vector<std::string> t;
    texts(brls::Application::getCurrentFocus(), t);
    return t;
}

std::string quoted(const std::vector<std::string>& t)
{
    std::string s;
    for (const std::string& k : t) {
        s += " \"" + k + "\"";
    }
    return s.empty() ? " (no text)" : s;
}

void expect(const std::string& arg)
{
    size_t at = arg.find(" = ");
    std::string title = arg.substr(0, at);
    std::string value = at == std::string::npos ? "" : arg.substr(at + 3);
    std::vector<std::string> t = focusTexts();
    if (t.empty() || t[0] != title ||
        (at != std::string::npos && (t.size() < 2 ? value != "" : t[1] != value))) {
        brls::Logger::error("script: error: expected {}, the focus is on{}", arg, quoted(t));
    }
}

void lacks(const std::string& text)
{
    std::vector<std::string> t;
    texts(brls::Application::getActivitiesStack().back()->getContentView(), t);
    if (std::find(t.begin(), t.end(), text) != t.end()) {
        brls::Logger::error("script: error: {} is on the screen", text);
    }
}

// Only below the test card: no way out of it.
bool onCard(const std::string& rel, std::string& path)
{
    const char* card = std::getenv("O2N_SD_ROOT");
    path = std::string(card ? card : "") + "/" + rel;
    return card && *card && !rel.empty() && rel[0] != '/' && rel.find("..") == std::string::npos;
}

void moveOnCard(const std::string& arg)
{
    std::istringstream a(arg);
    std::string from, to, src, dst;
    a >> from >> to;
    if (!onCard(from, src) || !onCard(to, dst) || std::rename(src.c_str(), dst.c_str()) != 0) {
        brls::Logger::error("script: error: did not move {}", arg);
    }
}

void absent(const std::string& arg)
{
    std::string path;
    struct stat st;
    if (!onCard(arg, path) || stat(path.c_str(), &st) == 0) {
        brls::Logger::error("script: error: the card has {}", arg);
    }
}

void present(const std::string& arg)
{
    std::string path;
    struct stat st;
    if (!onCard(arg, path) || stat(path.c_str(), &st) != 0) {
        brls::Logger::error("script: error: the card lacks {}", arg);
    }
}

void step()
{
    if (g_lines.empty() || nowMs() < g_resume) {
        return;
    }
    std::string line = g_lines.front();
    g_lines.pop_front();
    std::istringstream in(line);
    std::string cmd, arg;
    in >> cmd;
    std::getline(in, arg);
    if (!arg.empty() && arg[0] == ' ') {
        arg.erase(0, 1);
    }
    if (cmd == "wait") {
        g_resume = nowMs() + std::atof(arg.c_str());
    } else if ((cmd == "press" || cmd == "to") && brls::Application::isInputBlocks()) {
        g_lines.push_front(line);
        g_resume = nowMs() + 50;
    } else if (cmd == "press") {
        std::istringstream a(arg);
        std::string name;
        int count = 1;
        a >> name >> count;
        brls::ControllerButton b;
        if (buttonFor(name, b)) {
            // One press a step: presses in the same frame count once.
            brls::Application::onControllerButtonPressed(b, false);
            if (count > 1) {
                g_lines.push_front("press " + name + " " + std::to_string(count - 1));
            }
        } else {
            brls::Logger::error("script: error: no button {}", name);
        }
        g_resume = nowMs() + (count > 1 ? 180 : 350);
    } else if (cmd == "to") {
        std::vector<std::string> t = focusTexts();
        std::string now = quoted(t);
        if (!t.empty() && t[0] == arg) {
            g_seen.clear();
            g_up = false;
            g_resume = nowMs() + 250; // the page scrolls there
            return;
        }
        if (now == g_seen && g_up) {
            brls::Logger::error("script: error: found no {}, the focus is on{}", arg, now);
            g_seen.clear();
            g_up = false;
            return;
        }
        g_up |= now == g_seen; // the last one that way
        g_seen = now;
        brls::Application::onControllerButtonPressed(
            g_up ? brls::BUTTON_NAV_UP : brls::BUTTON_NAV_DOWN, false);
        g_lines.push_front(line);
        g_resume = nowMs() + 60;
    } else if (cmd == "expect") {
        expect(arg);
    } else if (cmd == "lacks") {
        lacks(arg);
    } else if (cmd == "shot") {
        shot(arg);
    } else if (cmd == "focus") {
        brls::View* v = brls::Application::getCurrentFocus();
        brls::Logger::info("script: focus {}{}", v ? v->describe() : "(none)",
                           quoted(focusTexts()));
    } else if (cmd == "move") {
        moveOnCard(arg);
    } else if (cmd == "absent") {
        absent(arg);
    } else if (cmd == "present") {
        present(arg);
    } else if (cmd == "quit") {
        brls::Application::quit();
    }
}
}

void start()
{
    const char* path = std::getenv("O2N_UI_SCRIPT");
    if (!path || !*path) {
        return;
    }
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line[0] != '#') {
            g_lines.push_back(line);
        }
    }
    if (!g_lines.empty()) {
        std::setvbuf(stdout, nullptr, _IONBF, 0); // a crash keeps the log before it
        g_resume = nowMs() + 800; // the first frames and the tab animation
        brls::Application::getRunLoopEvent()->subscribe([] { step(); });
    }
}
#else
void start()
{
}
#endif
}
