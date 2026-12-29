#include "i18n.hpp"
// Ounce2NX settings app (homebrew NRO). Lists the games under
// sdmc:/switch/ounce2nx/games and edits each one's settings.ini. It does not
// start games: every game is its own installed title on the home screen. A
// packed title opens it for its own game ("--title <folder>") and starts
// the game when it closes.
#include <borealis.hpp>

#ifdef _WIN32
// A Windows program (no console) starts in WinMain: SDL's calls this main.
#include <SDL2/SDL_main.h>
#endif

#include <cstdlib>
#include <cstring>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"
#include "script.hpp"

#ifdef __SWITCH__
#include <switch.h>

#include "o2n/one_nro.h"

#include <vector>

namespace
{
// borealis draws labels in its default font, which on the console is the
// Simplified Chinese system font; its punctuation and accented letters are
// the wide CJK forms. The default name is given the Standard system font
// instead, with the other system fonts as fallbacks. Before the first label:
// borealis keeps the default font from its first use.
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
#endif

int main(int argc, char* argv[])
{
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "-d") == 0) {
            brls::Logger::setLogLevel(brls::LogLevel::LOG_DEBUG);
        }
    }
    o2n::ui::setStart(argc, argv);
#ifdef __SWITCH__
    // The app's own file has to be closed for this: borealis opened its RomFS
    // before main (userAppInit). A packed title has done this already, and
    // there is no loader to hand over to.
    if (!o2n::ui::startedByTitle() && argc > 0 && envHasNextLoad()) {
        const char* home = "sdmc:/switch/ounce2nx/Ounce2NX.nro";
        romfsExit();
        bool replaced = o2n_one_nro_update(home); // a new version it fetched
        replaced = o2n_one_nro(home, argv[0]) || replaced;
        if (o2n_one_nro_hand_over(home, argv[0], replaced)) {
            envSetNextLoad(home, home);
            return EXIT_SUCCESS;
        }
        romfsInit();
    }
#endif
    o2n::ui::loadGames();

    o2n::ui::initLocale(o2n::ui::loadUiLanguage());
    if (!brls::Application::init()) {
        brls::Logger::error("borealis did not start");
        return EXIT_FAILURE;
    }
    brls::Application::createWindow(o2n::ui::tr("o2n/common/title"));
#ifdef __SWITCH__
    useStandardFont();
#else
    o2n::ui::addDesktopFontFallbacks(brls::Application::getFont(brls::FONT_REGULAR));
#endif
    o2n::ui::applyStyle();
    brls::Application::getPlatform()->setThemeVariant(brls::ThemeVariant::DARK);
    brls::Application::setGlobalQuit(true); // + exits, as in other homebrew
    // Every way out (+, B at the top, HOME) fires this before the screens
    // go: a file check or an install still running stops, and its thread
    // ends first.
    brls::Application::getExitEvent()->subscribe([] {
        o2n::ui::stopFileCheck();
        o2n::ui::stopInstall();
        o2n::ui::stopTransfer();
        o2n::ui::stopUpdate();
        o2n::ui::stopTitleUpdate();
    });

    o2n::ui::openFirstScreen();
    o2n::ui::startUpdate();
    o2n::ui::script::start();

    while (brls::Application::mainLoop()) {
    }
    o2n::ui::stopFileCheck();
    o2n::ui::stopInstall();
    o2n::ui::stopTransfer();
    o2n::ui::stopUpdate();
    o2n::ui::stopTitleUpdate();
    return EXIT_SUCCESS;
}
