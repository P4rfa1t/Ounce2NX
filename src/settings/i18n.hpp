#pragma once

#include <fmt/format.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

namespace o2n::ui
{
inline constexpr const char* LANGUAGES[] = {"auto", "en-US", "zh-Hans"};

const char* normalizeLanguage(std::string_view value);
int languageIndex(std::string_view value);
void initLocale(std::string_view preference);
bool simplifiedChinese();

std::string tr(const char* key);

template <typename... Args>
std::string trf(const char* key, Args&&... args)
{
    return fmt::format(fmt::runtime(tr(key)), std::forward<Args>(args)...);
}

#ifndef __SWITCH__
// Install the same system CJK face on each desktop text font.
void addDesktopFontFallbacks(int regular, std::initializer_list<int> otherFaces = {});
#endif
}
