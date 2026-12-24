#include "i18n.hpp"
// Ounce2NX desktop app: everything from a game dump to a title on the
// console, with the checkout's own tools doing the work
// (tools/engine/o2n_engine.py). Linux first; Windows and macOS build too.
#include <borealis.hpp>

#ifdef BOREALIS_USE_OPENGL
#include <SDL2/SDL.h>
#endif
#ifdef _WIN32
// A Windows program (no console) starts in WinMain: SDL's calls this main.
#include <SDL2/SDL_main.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "desk.hpp"
#include "engine.hpp"
#include "kit.hpp"
#include "screens.hpp"
#include "script.hpp"
#include "tasks.hpp"
#include "usb_driver.hpp"

namespace
{
#ifdef BOREALIS_USE_OPENGL
#if defined(_WIN32) && !defined(_WIN64)
#define O2N_GLAPI __stdcall
#else
#define O2N_GLAPI
#endif

// borealis asks SDL for OpenGL 3.2 (core) and goes on without it, into a
// crash. Without it (Windows' own OpenGL 1.1 where the graphics driver
// brings none: a remote desktop, a virtual machine, no driver; WSL without
// Mesa) the app says so. False and the reason when there is none.
//
// The version is read from the context: on Windows SDL hands out an OpenGL
// 1.1 context when 3.2 cannot be had. SDL's video and the OpenGL library
// stay loaded for borealis, which takes the same ones, instead of being
// unloaded and loaded again (a software driver's threads with them).
bool haveOpenGL(std::string& why)
{
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        why = std::string("SDL could not start: ") + SDL_GetError();
        return false;
    }
    if (SDL_GL_LoadLibrary(nullptr) != 0) {
        why = SDL_GetError();
        return false;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    // The rest of what borealis asks for (sdl_video.cpp): a context without
    // these would pass here and fail there.
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 5);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 6);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 5);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
#ifndef __APPLE__  // left out there (CMakeLists.txt)
    SDL_GL_SetAttribute(SDL_GL_ACCELERATED_VISUAL, 1);
#endif
    SDL_Window* w = SDL_CreateWindow("Ounce2NX", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                     64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    SDL_GLContext c = w ? SDL_GL_CreateContext(w) : nullptr;
    bool ok = false;
    if (!c) {
        why = SDL_GetError();
    } else if (SDL_GL_MakeCurrent(w, c) != 0) {
        why = SDL_GetError();
    } else {
        using GetString = const unsigned char*(O2N_GLAPI*)(unsigned int);
        auto getString = (GetString)SDL_GL_GetProcAddress("glGetString");
        const unsigned char* v = getString ? getString(0x1F02 /* GL_VERSION */) : nullptr;
        int major = 0, minor = 0;
        if (v) {
            std::sscanf((const char*)v, "%d.%d", &major, &minor);
        }
        ok = major > 3 || (major == 3 && minor >= 2);
        if (!ok) {
            why = std::string("OpenGL ") + (v ? (const char*)v : "of an unknown version");
        }
        SDL_GL_MakeCurrent(w, nullptr);
    }
    if (c) {
        SDL_GL_DeleteContext(c);
    }
    if (w) {
        SDL_DestroyWindow(w);
    }
    SDL_GL_ResetAttributes();
    return ok;
}

// The app cannot start: says why in a box of the system's.
int cannotStart(const std::string& text)
{
    brls::Logger::error("{}", text);
    std::fflush(nullptr);  // in the log before the box waits
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Ounce2NX", text.c_str(), nullptr);
    return EXIT_FAILURE;
}
#endif
} // namespace

int main(int argc, char* argv[])
{
    using namespace o2n::gui;
#ifdef _WIN32
    // The run with administrator rights (usb_driver.hpp): that alone, no
    // window.
    if (argc == 2 && std::strcmp(argv[1], DRIVER_ARGUMENT) == 0) {
        return (int)installUsbDriver();
    }
    if (argc == 2 && std::strcmp(argv[1], DRIVER_REMOVE_ARGUMENT) == 0) {
        return (int)uninstallUsbDriver();
    }
#endif
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "-d") == 0) {
            brls::Logger::setLogLevel(brls::LogLevel::LOG_DEBUG);
        }
    }
#ifdef __APPLE__
    // Started from Finder, an app does not see Homebrew's and MacPorts'
    // programs (cmake, ninja: Build Ounce2NX).
    const char* path = std::getenv("PATH");
    std::string dirs = path ? path : "/usr/bin:/bin:/usr/sbin:/sbin";
    for (const char* d : { "/opt/homebrew/bin", "/usr/local/bin", "/opt/local/bin" }) {
        if ((":" + dirs + ":").find(":" + std::string(d) + ":") == std::string::npos) {
            dirs += ":" + std::string(d);
        }
    }
    setenv("PATH", dirs.c_str(), 1);
#endif
    loadSettings();
    // O2N_GUI_REPO: a checkout for this run only (tests, screenshots).
    if (const char* r = std::getenv("O2N_GUI_REPO")) {
        settings().repo = r;
    } else if (enginePath(settings().repo).empty()) {
        std::string found = findRepo();
        if (!found.empty()) {
            settings().repo = found;
            saveSettings();
        }
    }
    // borealis reads ./resources/: the ones next to the executable.
    std::string dir = appDir();
    if (!dir.empty()) {
        std::error_code ec;
        std::filesystem::current_path(std::filesystem::u8path(dir), ec);
    }

    o2n::ui::initLocale(settings().language);
    // borealis loads a font of the Switch's button symbols for its button
    // hints and warns when resources/ has none. The window shows no button
    // hints, so the regular font stands in.
    brls::FontLoader::USER_ICON_PATH = brls::FontLoader::USER_FONT_PATH;
#ifdef BOREALIS_USE_OPENGL
#ifdef _WIN32
    // Opened inside the zip, Windows unpacks the program alone.
    std::error_code ec;
    if (!std::filesystem::is_directory("resources", ec)) {
        return cannotStart("Extract the whole zip first, then start Ounce2NX.exe from its folder.");
    }
#endif
    std::string why;
    if (!haveOpenGL(why)) {
        std::string text = "Ounce2NX needs OpenGL 3.2. Install or update the graphics driver.";
        if (!why.empty()) {
            text += "\n\n(" + why + ")";
        }
        return cannotStart(text);
    }
#endif
    if (!brls::Application::init()) {
        brls::Logger::error("borealis did not start");
        return EXIT_FAILURE;
    }
    brls::Application::createWindow("Ounce2NX");
    o2n::ui::applyStyle();
    brls::Application::getPlatform()->setThemeVariant(brls::ThemeVariant::DARK);
    o2n::desk::install();
    // Closing stops the app's commands (a shader pack build goes on): ask
    // first while one does work.
    o2n::desk::setCloseGuard([] {
        std::vector<std::string> work = o2n::gui::runningWork();
        if (work.empty()) {
            return false;
        }
        // Asked already, or another question is open: that one first. A
        // menu goes.
        if (o2n::desk::dialogOpen()) {
            return true;
        }
        o2n::desk::confirm(o2n::ui::tr("gui/common/close_title"),
                           o2n::gui::joinAnd(work) + " would stop",
                           o2n::ui::tr("gui/common/stop_close"), [] { o2n::desk::closeWindow(); }, true);
        return true;
    });
    o2n::desk::setEscapeHandler([] { o2n::gui::gamesShowList(); });
    brls::Application::pushActivity(mainActivity());
    o2n::ui::script::start();
    refreshDoctor();
    refreshGames();

    while (brls::Application::mainLoop()) {
    }
    shutdown();
    return EXIT_SUCCESS;
}
