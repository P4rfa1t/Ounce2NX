#include "i18n.hpp"

#include "widgets.hpp"

#include <cstdio>
#include <cstdlib>

namespace o2n::gui
{
using ui::tr;
using ui::trf;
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

namespace
{
std::string progressPhase(const Progress& p)
{
    if (p.phase == "extract") {
        return tr("gui/progress/shader_find");
    }
    if (p.phase == "translate" || p.phase == "compile") {
        auto phase = p.phase == "translate" ? tr("gui/progress/shader_translate")
                                            : tr("gui/progress/shader_compile");
        return p.text.find("second version") == std::string::npos
                   ? phase : trf("gui/progress/second_pass", phase);
    }
    if (p.phase == "scanning") {
        return tr("gui/progress/movie_scanning");
    }
    if (p.phase == "probing") {
        return tr("gui/progress/movie_probing");
    }
    if (p.phase == "extracting") {
        return tr("gui/progress/movie_extracting");
    }
    if (p.phase == "encoding") {
        return tr("gui/progress/movie_encoding");
    }
    if (p.phase == "packing") {
        return tr("gui/progress/movie_packing");
    }
    return p.text;
}

std::string progressUnit(const Progress& p, double count)
{
    if (p.unitKey == "shaders") {
        return tr("gui/progress/shaders");
    }
    if (p.unitKey == "sources") {
        return tr("gui/progress/sources");
    }
    if (p.unitKey == "files") {
        return count == 1 ? tr("gui/progress/file") : tr("gui/progress/files");
    }
    if (p.unitKey == "movies") {
        return count == 1 ? tr("gui/progress/movie") : tr("gui/progress/movies");
    }
    return p.unit;
}
}

std::string progressText(const Task& t, const std::string& fallback)
{
    const Progress& p = t.progress;
    std::string s = progressPhase(p);
    bool scanning = p.phase == "scanning" && p.done > 0;
    if (p.total > 0 || scanning) {
        std::string n;
        if (p.unit == "bytes") {
            n = trf("gui/progress/amount", sizeText(p.done), sizeText(p.total));
        } else {
            n = scanning ? trf("gui/progress/count", p.done)
                         : trf("gui/progress/number", p.done, p.total);
            std::string unit = progressUnit(p, scanning ? p.done : p.total);
            if (!unit.empty()) {
                n = trf("gui/progress/unit", n, unit);
            }
        }
        s = s.empty() ? n : trf("gui/progress/text", s, n);
    }
    if (s.empty()) {
        s = fallback.empty() ? tr("gui/progress/working") : fallback;
    }
    if (p.etaSec) {
        long long seconds = *p.etaSec;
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
    }
    return s;
}

float progressFraction(const Task& t)
{
    const Progress& p = t.progress;
    if (p.fraction) {
        return static_cast<float>(*p.fraction);
    }
    return p.total > 0 ? (float)(p.done / p.total) : -1.f;
}

std::string checkTitle(const std::string& id, const std::string& fallback)
{
    // IDs are stable across backend versions. Older and newer check types can
    // still display their backend-supplied title.
    if (id == "keys") {
        return tr("gui/checks/keyset");
    }
    if (id == "runtime") {
        return tr("gui/checks/runtime");
    }
    if (id == "settings_app") {
        return tr("gui/console/settings_app");
    }
    if (id == "switch_tools") {
        return tr("gui/checks/switch_tools");
    }
    if (id == "shader_tools") {
        return tr("gui/checks/shader_tools");
    }
    if (id == "dotnet") {
        return tr("gui/checks/dotnet");
    }
    if (id == "shader_python") {
        return tr("gui/checks/shader_python");
    }
    if (id == "memory") {
        return tr("gui/settings/memory");
    }
    if (id == "work") {
        return tr("gui/checks/work");
    }
    if (id == "output") {
        return tr("gui/checks/output");
    }
    if (id == "ffmpeg") {
        return tr("gui/checks/ffmpeg");
    }
    if (id == "usb") {
        return tr("gui/checks/usb");
    }
    if (id == "console") {
        return tr("gui/checks/console");
    }
    return fallback;
}

std::string checkName(const std::string& title)
{
    const json::Value& checks = task("doctor").result["checks"];
    for (size_t i = 0; i < checks.size(); i++) {
        if (checks[i]["title"].str() == title) {
            return checkTitle(checks[i]["id"].str(), title);
        }
    }
    return title;
}

namespace
{
std::string backendLine(std::string_view line)
{
    // The protocol supplies these display messages as English text. Match
    // known messages and leave paths and diagnostics from external tools intact.
    static constexpr std::pair<std::string_view, std::string (*)()> fixed[] = {
        {"not found", [] { return tr("gui/checks/not_found"); }},
        {"found", [] { return tr("gui/checks/found"); }},
        {"unknown", [] { return tr("gui/checks/unknown"); }},
        {"not built yet", [] { return tr("gui/checks/not_built"); }},
        {"Not fetched yet.", [] { return tr("gui/checks/not_fetched"); }},
        {"not set up yet", [] { return tr("gui/checks/not_set_up"); }},
        {"the translator is not built yet", [] { return tr("gui/checks/translator_missing"); }},
        {"the compiler is not built yet", [] { return tr("gui/checks/compiler_missing"); }},
        {"bundled", [] { return tr("gui/checks/bundled"); }},
        {"not available on this system", [] { return tr("gui/checks/usb_unsupported"); }},
        {"Windows Portable Devices (WPD)", [] { return tr("gui/checks/usb_wpd"); }},
        {"o2n-mtp.exe not found", [] { return tr("gui/checks/usb_helper_missing"); }},
        {"set", [] { return tr("gui/checks/set"); }},
        {"not set", [] { return tr("gui/checks/not_set"); }},
        {"set in the checkout's .env", [] { return tr("gui/checks/set_env"); }},
        {"not needed: copies go over USB", [] { return tr("gui/checks/uses_usb"); }},
        {"not needed: copies go to a card folder", [] { return tr("gui/checks/uses_card"); }},
        {"Not built yet.", [] { return tr("gui/console/not_built"); }},
        {"The runtime changed since the last build: build it again.",
         [] { return tr("gui/checks/runtime_changed"); }},
        {"The icon changed since the last build: build it again.",
         [] { return tr("gui/checks/icon_changed"); }},
        {"Built before the icon was recorded, so it may lack it: build it again.",
         [] { return tr("gui/checks/icon_unrecorded"); }},
        {"Not chosen yet: your dump's folder, with base and updates in it.",
         [] { return tr("gui/checks/dump_unset"); }},
        {"The shader compiler changed since the last build: build it again.",
         [] { return tr("gui/checks/compiler_changed"); }},
        {"Python 3.10 or newer: python.org, or your system's package manager",
         [] { return tr("gui/checks/fix_python"); }},
        {"Dump the keyset of your own console (Lockpick_RCM) and choose the file. It never leaves this computer",
         [] { return tr("gui/checks/fix_keys"); }},
        {"devkitPro pacman: devkitpro.org/wiki/Getting_Started, then 'sudo dkp-pacman -S switch-dev deko3d uam'",
         [] { return tr("gui/checks/fix_devkit_unix"); }},
        {"The devkitPro installer from devkitpro.org/wiki/Getting_Started (select Switch development)",
         [] { return tr("gui/checks/fix_devkit_win"); }},
        {"Part of a release's prebuilt tools; or build it from source: Build Ounce2NX itself, or 'make app' (needs devkitPro, cmake and ninja)",
         [] { return tr("gui/checks/fix_apps"); }},
        {"Part of a release's prebuilt tools; or run scripts/build-hacbrewpack.sh (needs git, make and a C compiler)",
         [] { return tr("gui/checks/fix_pack_linux"); }},
        {"Part of a release's prebuilt tools; or build hacBrewPack and set O2N_HACBREWPACK to it",
         [] { return tr("gui/checks/fix_pack"); }},
        {"Part of a release's prebuilt tools; or devkitPro's switch-tools",
         [] { return tr("gui/checks/fix_switch_tools"); }},
        {"Part of a release's prebuilt tools; or build them with 'make shader-tools' (needs meson, a C++ compiler, Python's mako and the .NET 10 SDK)",
         [] { return tr("gui/checks/fix_shaders"); }},
        {"The .NET 10 runtime: your package manager, or dot.net",
         [] { return tr("gui/checks/fix_dotnet_linux"); }},
        {"The .NET 10 runtime from dot.net",
         [] { return tr("gui/checks/fix_dotnet"); }},
        {"Set it up: a Python of its own with the packages in tools/shaders/requirements.txt (downloaded with pip)",
         [] { return tr("gui/checks/fix_shader_python"); }},
        {"A game of 130,000 shaders needs about 25 GB while its pack is built: choose a work folder on a larger drive",
         [] { return tr("gui/checks/fix_work"); }},
        {"Choose a folder outside the checkout, or its private folder",
         [] { return tr("gui/checks/fix_output"); }},
        {"Shader packs need 16 GB of memory; with less, build the shader pack on another computer",
         [] { return tr("gui/checks/fix_memory"); }},
        {"ffmpeg with libvpx (VP9): your package manager",
         [] { return tr("gui/checks/fix_ffmpeg_linux"); }},
        {"ffmpeg with libvpx (VP9) from ffmpeg.org, on the PATH",
         [] { return tr("gui/checks/fix_ffmpeg_win"); }},
        {"ffmpeg with libvpx (VP9): 'brew install ffmpeg'",
         [] { return tr("gui/checks/fix_ffmpeg_mac"); }},
        {"Install glib2 and gvfs-mtp (gio) for copies over USB; FTP needs nothing",
         [] { return tr("gui/checks/fix_usb_linux"); }},
        {"Install the Windows toolkit or run ./scripts/build-mtp.sh in MSYS2 UCRT64",
         [] { return tr("gui/checks/fix_usb_windows"); }},
        {"Use FTP or a card reader on this system",
         [] { return tr("gui/checks/fix_usb"); }},
    };
    for (const auto& [text, translate] : fixed) {
        if (line == text) {
            return translate();
        }
    }
    static constexpr std::pair<std::string_view, std::string (*)(std::string_view)> prefixed[] = {
        {"missing: ", [](std::string_view value) { return trf("gui/checks/missing_list", value); }},
        {"version ", [](std::string_view value) { return trf("gui/checks/version", value); }},
        {"no keyset at ", [](std::string_view value) { return trf("gui/checks/no_keyset", value); }},
        {"no devkitA64 in ", [](std::string_view value) { return trf("gui/checks/no_devkit", value); }},
        {"Icon: ", [](std::string_view value) { return trf("gui/checks/icon", value); }},
    };
    for (const auto& [prefix, format] : prefixed) {
        if (line.substr(0, prefix.size()) == prefix) {
            return format(line.substr(prefix.size()));
        }
    }
    constexpr std::string_view unbuilt = "not built yet (";
    if (line.substr(0, unbuilt.size()) == unbuilt && line.back() == ')') {
        return trf("gui/checks/runtime_missing", line.substr(unbuilt.size(), line.size() - unbuilt.size() - 1));
    }
    constexpr std::string_view freeIn = " GB free in ";
    auto split = line.find(freeIn);
    if (split != std::string_view::npos) {
        return trf("gui/checks/work_free", line.substr(0, split), line.substr(split + freeIn.size()));
    }
    return std::string(line);
}
}

std::string backendDetail(std::string_view text)
{
    std::string result;
    size_t end = text.find('\n');
    while (end != std::string_view::npos) {
        result += backendLine(text.substr(0, end)) + '\n';
        text.remove_prefix(end + 1);
        end = text.find('\n');
    }
    return result + backendLine(text);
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
    char e = s.back();
    if (e != '.' && e != '?' && e != '!' && e != ':' && e != ')') {
        for (std::string_view mark : {"。", "？", "！", "：", "）", "…"}) {
            if (s.size() >= mark.size() && s.compare(s.size() - mark.size(), mark.size(), mark) == 0) {
                return s;
            }
        }
        s += ui::simplifiedChinese() ? "。" : ".";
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
    fix->setMarginTop(gap::xs);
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
}
