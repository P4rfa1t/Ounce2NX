// Ounce2NX settings app (homebrew NRO). Lists the games under
// sdmc:/switch/ounce2nx/games and edits each one's settings.ini. It does not
// start games: every game is its own installed title on the home screen.
#include <borealis.hpp>

#ifdef _WIN32
#include <SDL_main.h>
#endif

#include <cstdlib>
#include <cstring>

#include "games.hpp"
#include "i18n.hpp"
#include "kit.hpp"
#include "screens.hpp"
#include "script.hpp"

#ifdef __SWITCH__
#include <switch.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <vector>

namespace
{
// Start a fresh trace on the first call. Never keep a stream across startup steps.
void bootLog(const char* format, ...) __attribute__((format(printf, 1, 2)));
void bootLog(const char* format, ...)
{
    static bool started = false;
    int savedErrno = errno;
    if (!started) {
        mkdir("sdmc:/switch", 0777);
        mkdir(O2N_SD_ROOT, 0777);
        mkdir(O2N_LOG_DIR, 0777);
    }
    if (FILE* file = std::fopen(O2N_LOG_DIR "/settings-boot.log", started ? "a" : "w")) {
        started = true;
        va_list args;
        va_start(args, format);
        std::vfprintf(file, format, args);
        va_end(args);
        std::fputc('\n', file);
        std::fflush(file);
        std::fclose(file);
    }
    errno = savedErrno;
}

// Borealis uses the Simplified Chinese face as its default text font.
void useStandardFont()
{
    using namespace o2n::ui;
    int chinese = brls::Application::getFont(brls::FONT_CHINESE_SIMPLIFIED);
    if (chinese == brls::FONT_INVALID) {
        return;
    }
    int font = chinese;
    std::vector<int> fallbacks;
    int extra = brls::Application::getFont(brls::FONT_CHINESE_SIMPLIFIED_EXT);
    if (simplifiedChinese()) {
        fallbacks = {extra, brls::Application::getFont(brls::FONT_REGULAR)};
    } else {
        PlFontData standard;
        // The system owns the shared font memory and keeps it mapped.
        if (R_FAILED(plGetSharedFontByType(&standard, PlSharedFontType_Standard)) ||
            !brls::Application::loadFontFromMemory(brls::FONT_CHINESE_SIMPLIFIED, standard.address,
                                                   standard.size, false)) {
            return;
        }
        font = brls::Application::getFont(brls::FONT_CHINESE_SIMPLIFIED);
        fallbacks = {chinese, extra};
    }
    for (const auto& name : {brls::FONT_CHINESE_TRADITIONAL, brls::FONT_KOREAN_REGULAR,
                             brls::FONT_SWITCH_ICONS, brls::FONT_MATERIAL_ICONS,
                             std::string("emoji")}) {
        fallbacks.push_back(brls::Application::getFont(name));
    }
    NVGcontext* vg = brls::Application::getNVGContext();
    nvgResetFallbackFontsId(vg, font);
    for (int handle : fallbacks) {
        if (handle >= 0 && handle != font) {
            nvgAddFallbackFontId(vg, font, handle);
        }
    }
}
}
#else
#define bootLog(...) ((void)0)
#endif

int main(int argc, char* argv[])
{
    using o2n::ui::tr;
#ifdef __SWITCH__
    bootLog("main_enter applet=%d hos=0x%08x argc=%d argv[0]=%.512s",
            static_cast<int>(appletGetAppletType()), static_cast<unsigned>(hosversionGet()),
            argc, argc > 0 && argv && argv[0] ? argv[0] : "(none)");
#endif
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "-d") == 0) {
            brls::Logger::setLogLevel(brls::LogLevel::LOG_DEBUG);
        }
    }
    bootLog("load_games_begin");
    o2n::ui::loadGames();
    bootLog("load_games_ok (count=%u)", static_cast<unsigned>(o2n::ui::games().size()));

    bootLog("i18n_begin");
    o2n::ui::initLocale(o2n::ui::loadUiLanguage());
    bootLog("i18n_ok");
    bootLog("brls_init_begin");
    if (!brls::Application::init()) {
        bootLog("brls_init_fail");
        brls::Logger::error("borealis did not start");
        bootLog("main_exit");
        return EXIT_FAILURE;
    }
    bootLog("brls_init_ok");
    bootLog("create_window_begin");
    brls::Application::createWindow(tr("o2n/common/title"));
    bootLog("create_window_ok");
#ifdef __SWITCH__
    bootLog("standard_font_begin");
    useStandardFont();
    bootLog("standard_font_ok");
#else
    o2n::ui::addDesktopFontFallbacks(brls::Application::getFont(brls::FONT_REGULAR));
#endif
    o2n::ui::applyStyle();
    brls::Application::getPlatform()->setThemeVariant(brls::ThemeVariant::DARK);
    brls::Application::setGlobalQuit(true); // + exits, as in other homebrew

    bootLog("push_activity_begin");
    brls::Application::pushActivity(o2n::ui::mainActivity());
    bootLog("push_activity_ok");
    o2n::ui::script::start();

    bootLog("first_frame_begin");
    if (brls::Application::mainLoop()) {
        bootLog("first_frame_ok");
        while (brls::Application::mainLoop()) {
        }
    }
    bootLog("main_exit");
    return EXIT_SUCCESS;
}
