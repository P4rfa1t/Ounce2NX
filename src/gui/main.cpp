// Ounce2NX desktop app: everything from a game dump to a title on the
// console, with the checkout's own tools doing the work
// (tools/engine/o2n_engine.py). Linux first; Windows and macOS build too.
#include <borealis.hpp>

#ifdef _WIN32
#include <SDL_main.h>
#endif

#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "desk.hpp"
#include "engine.hpp"
#include "i18n.hpp"
#include "kit.hpp"
#include "screens.hpp"
#include "script.hpp"
#include "tasks.hpp"

int main(int argc, char* argv[])
{
    using namespace o2n::gui;
    using o2n::ui::tr;
    using o2n::ui::trf;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "-d") == 0) {
            brls::Logger::setLogLevel(brls::LogLevel::LOG_DEBUG);
        }
    }
    loadSettings();
    // O2N_GUI_REPO: a checkout for this run only (tests, screenshots).
#ifdef _WIN32
    if (const wchar_t* r = _wgetenv(L"O2N_GUI_REPO")) {
#else
    if (const char* r = std::getenv("O2N_GUI_REPO")) {
#endif
        settings().repo = std::filesystem::path(r).u8string();
    } else if (enginePath(settings().repo).empty() && payloadDir().empty()) {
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
    if (!brls::Application::init()) {
        brls::Logger::error("borealis did not start");
        return EXIT_FAILURE;
    }
    brls::Application::createWindow(tr("gui/common/brand"));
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
        // Asked already, or another question is open: that one first.
        if (o2n::desk::dialogOpen()) {
            return true;
        }
        o2n::desk::confirm(tr("gui/common/close_title"),
                           trf("gui/common/stop_work", joinAnd(work)),
                           tr("gui/common/stop_close"), [] { o2n::desk::closeWindow(); }, true);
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
