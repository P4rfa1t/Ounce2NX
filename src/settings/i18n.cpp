#include "i18n.hpp"

#include <borealis.hpp>

#include <algorithm>
#include <cstdlib>

#ifdef __SWITCH__
#include <switch.h>
#else
#include <cstdio>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif
#endif

namespace o2n::ui
{
namespace
{
int activeLanguage = 1;

int systemLanguage()
{
    if (const char* env = std::getenv("O2N_LANG"); env && *env) {
        int language = languageIndex(env);
        if (language) {
            return language;
        }
    }
#ifdef __SWITCH__
    // Borealis's userAppInit owns the set service from before main to exit.
    u64 code;
    SetLanguage language;
    if (R_SUCCEEDED(setGetSystemLanguage(&code)) &&
        R_SUCCEEDED(setMakeLanguage(code, &language))) {
        return language == SetLanguage_ZHCN || language == SetLanguage_ZHHANS ? 2 : 1;
    }
#elif defined(_WIN32)
    LANGID language = GetUserDefaultUILanguage();
    if (PRIMARYLANGID(language) == LANG_CHINESE &&
        (SUBLANGID(language) == SUBLANG_CHINESE_SIMPLIFIED ||
         SUBLANGID(language) == SUBLANG_CHINESE_SINGAPORE)) {
        return 2;
    }
    wchar_t name[LOCALE_NAME_MAX_LENGTH];
    if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH)) {
        std::wstring_view locale(name);
        return std::max(1, languageIndex(std::string(locale.begin(), locale.end())));
    }
#else
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char* env = std::getenv(name); env && *env) {
            return std::max(1, languageIndex(env));
        }
    }
#endif
    return 1;
}

#ifndef __SWITCH__
int systemCjkFont(NVGcontext* vg, bool chineseFirst)
{
    struct Font { std::string path; int index; };
    std::vector<Font> chinese;
    std::vector<Font> other;
#if defined(_WIN32)
    const char* root = std::getenv("SystemRoot");
    std::string fonts = std::string(root ? root : "C:\\Windows") + "\\Fonts\\";
    for (const char* name : {"msyh.ttc", "msyh.ttf", "simhei.ttf"}) {
        chinese.push_back({fonts + name, 0});
    }
    for (const char* name : {"YuGothR.ttc", "meiryo.ttc", "msgothic.ttc", "malgun.ttf"}) {
        other.push_back({fonts + name, 0});
    }
#elif defined(__APPLE__)
    chinese = {{"/System/Library/Fonts/PingFang.ttc", 0},
               {"/System/Library/Fonts/Hiragino Sans GB.ttc", 0},
               {"/System/Library/Fonts/Supplemental/Songti.ttc", 0}};
    other = {{"/System/Library/Fonts/ヒラギノ角ゴシック W3.ttc", 0},
             {"/Library/Fonts/Arial Unicode.ttf", 0}};
#else
    for (const char* dir : {"/usr/share/fonts/noto-cjk/", "/usr/share/fonts/opentype/noto/",
                            "/usr/share/fonts/google-noto-cjk/",
                            "/usr/share/fonts/google-noto-sans-cjk-fonts/"}) {
        std::string path(dir);
        chinese.insert(chinese.end(), {{path + "NotoSansCJKsc-Regular.otf", 0},
                                       {path + "NotoSansSC-Regular.otf", 0},
                                       {path + "NotoSansCJK-Regular.ttc", 2}});
        other.insert(other.end(), {{path + "NotoSansCJKjp-Regular.otf", 0},
                                   {path + "NotoSansCJK-Regular.ttc", 0}});
    }
    chinese.push_back({"/usr/share/fonts/truetype/wqy/wqy-microhei.ttc", 0});
    chinese.push_back({"/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc", 0});
#endif
    auto load = [vg, chineseFirst](const Font& font) {
        const char* name = chineseFirst ? "o2n-cjk-sc" : "o2n-cjk";
        int id = nvgCreateFontAtIndex(vg, name, font.path.c_str(), font.index);
        if (id >= 0) {
            brls::Logger::info("CJK fallback: {} ({})", font.path, font.index);
        }
        return id;
    };
    auto find = [&](const std::vector<Font>& paths, bool chinese) {
        for (const auto& font : paths) {
            int id = load(font);
            if (id >= 0) {
                return id;
            }
        }
#if !defined(_WIN32) && !defined(__APPLE__)
        // Keep the face index reported by fontconfig for regional TTC faces.
        const char* command = chinese
            ? "fc-match -f '%{file}\\n%{index}\\n%{lang}\\n' ':lang=zh-cn' 2>/dev/null"
            : "fc-match -f '%{file}\\n%{index}\\n%{lang}\\n' ':lang=ja' 2>/dev/null";
        if (FILE* stream = popen(command, "r")) {
            char path[4096], index[32], langs[4096];
            bool read = std::fgets(path, sizeof(path), stream) &&
                        std::fgets(index, sizeof(index), stream) &&
                        std::fgets(langs, sizeof(langs), stream);
            pclose(stream);
            if (read && std::string_view(langs).find(chinese ? "zh-cn" : "ja") != std::string_view::npos) {
                std::string file(path);
                if (!file.empty() && file.back() == '\n') {
                    file.pop_back();
                    return load({file, std::atoi(index)});
                }
            }
        }
#endif
        return -1;
    };
    return find(chineseFirst ? chinese : other, chineseFirst);
}
#endif
}

int languageIndex(std::string_view value)
{
    size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return 0;
    }
    std::string tag(value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1));
    for (char& c : tag) {
        if (c == '_') {
            c = '-';
        } else if (c >= 'A' && c <= 'Z') {
            c += 'a' - 'A';
        }
    }
    tag.resize(std::min(tag.size(), tag.find_first_of(".@")));
    if (tag == "auto") {
        return 0;
    }
    for (std::string_view simplified : {"zh-cn", "zh-sg", "zh-hans"}) {
        if (tag.compare(0, simplified.size(), simplified) == 0 &&
            (tag.size() == simplified.size() || tag[simplified.size()] == '-')) {
            return 2;
        }
    }
    return 1;
}

const char* normalizeLanguage(std::string_view value)
{
    return LANGUAGES[languageIndex(value)];
}

void initLocale(std::string_view preference)
{
    activeLanguage = languageIndex(preference);
    if (!activeLanguage) {
        activeLanguage = systemLanguage();
    }
    brls::Platform::APP_LOCALE_DEFAULT = LANGUAGES[activeLanguage];
}

bool simplifiedChinese()
{
    return activeLanguage == 2;
}

std::string tr(const char* key)
{
    return brls::internal::getRawStr(key);
}

#ifndef __SWITCH__
void addDesktopFontFallbacks(int regular, std::initializer_list<int> otherFaces)
{
    NVGcontext* vg = brls::Application::getNVGContext();
    bool sc = simplifiedChinese();
    int primary = systemCjkFont(vg, sc);
    int secondary = systemCjkFont(vg, !sc);
    auto add = [&](int face) {
        if (face < 0) {
            return;
        }
        nvgResetFallbackFontsId(vg, face);
        for (int cjk : {primary, secondary}) {
            if (cjk >= 0) {
                nvgAddFallbackFontId(vg, face, cjk);
            }
        }
        if (face != regular && regular >= 0) {
            nvgAddFallbackFontId(vg, face, regular);
        }
        for (const auto& name : {brls::FONT_CHINESE_SIMPLIFIED, brls::FONT_KOREAN_REGULAR,
                                 std::string("default"), brls::FONT_EMOJI,
                                 brls::FONT_SWITCH_ICONS, brls::FONT_MATERIAL_ICONS}) {
            int fallback = brls::Application::getFont(name);
            if (fallback >= 0 && fallback != face) {
                nvgAddFallbackFontId(vg, face, fallback);
            }
        }
    };
    add(regular);
    for (int face : otherFaces) {
        if (face != regular) {
            add(face);
        }
    }
}
#endif
}
