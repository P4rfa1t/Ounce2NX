// Ounce2NX settings app (homebrew NRO). Lists the games under
// sdmc:/switch/ounce2nx/games and edits each one's settings.ini. It does not
// start games: every game is its own installed title on the home screen. A
// packed title opens it for its own game ("--title <folder>") and starts
// the game when it closes.
#include <borealis.hpp>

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
    PlFontData standard;
    if (R_FAILED(plGetSharedFontByType(&standard, PlSharedFontType_Standard))) {
        return;
    }
    std::vector<int> fallbacks;
    for (const std::string& name :
         {brls::FONT_CHINESE_SIMPLIFIED, brls::FONT_CHINESE_SIMPLIFIED_EXT,
          brls::FONT_CHINESE_TRADITIONAL, brls::FONT_KOREAN_REGULAR, brls::FONT_SWITCH_ICONS,
          brls::FONT_MATERIAL_ICONS}) {
        int handle = brls::Application::getFont(name);
        if (handle != brls::FONT_INVALID) {
            fallbacks.push_back(handle);
        }
    }
    // The shared font memory is the system's and stays mapped.
    if (!brls::Application::loadFontFromMemory(brls::FONT_CHINESE_SIMPLIFIED, standard.address,
                                               standard.size, false)) {
        return;
    }
    NVGcontext* vg = brls::Application::getNVGContext();
    int font = brls::Application::getFont(brls::FONT_CHINESE_SIMPLIFIED);
    for (int handle : fallbacks) {
        nvgAddFallbackFontId(vg, font, handle);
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

    // The app's own hints (res/i18n) come before borealis's en-US ones,
    // which fill the rest: the question B asks at the top and, opened by a
    // packed title, "Start game" for +, which leaves for the game.
    brls::Platform::APP_LOCALE_DEFAULT = o2n::ui::startedByTitle() ? "o2n-title" : "o2n";
    if (!brls::Application::init()) {
        brls::Logger::error("borealis did not start");
        return EXIT_FAILURE;
    }
    brls::Application::createWindow("Ounce2NX settings");
#ifdef __SWITCH__
    useStandardFont();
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
