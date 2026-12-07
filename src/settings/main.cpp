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

#include <vector>

namespace
{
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
#endif

int main(int argc, char* argv[])
{
    using o2n::ui::tr;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "-d") == 0) {
            brls::Logger::setLogLevel(brls::LogLevel::LOG_DEBUG);
        }
    }
    o2n::ui::loadGames();

    o2n::ui::initLocale(o2n::ui::loadUiLanguage());
    if (!brls::Application::init()) {
        brls::Logger::error("borealis did not start");
        return EXIT_FAILURE;
    }
    brls::Application::createWindow(tr("o2n/common/title"));
#ifdef __SWITCH__
    useStandardFont();
#else
    o2n::ui::addDesktopFontFallbacks(brls::Application::getFont(brls::FONT_REGULAR));
#endif
    o2n::ui::applyStyle();
    brls::Application::getPlatform()->setThemeVariant(brls::ThemeVariant::DARK);
    brls::Application::setGlobalQuit(true); // + exits, as in other homebrew

    brls::Application::pushActivity(o2n::ui::mainActivity());
    o2n::ui::script::start();

    while (brls::Application::mainLoop()) {
    }
    return EXIT_SUCCESS;
}
