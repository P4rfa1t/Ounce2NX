#include "parts.hpp"

#include <cstdlib>
#include <regex>
#include <sstream>

extern "C"
{
#include "o2n/hbnro.h"
}

namespace o2n::ui
{
namespace
{
std::vector<std::string> words(const std::string& s)
{
    std::istringstream in(s);
    std::vector<std::string> out;
    for (std::string w; in >> w;) {
        out.push_back(w);
    }
    return out;
}

// The value of "key = value" in the title's text, or "".
std::string valueOf(const std::string& title, const std::string& key)
{
    std::istringstream in(title);
    for (std::string line; std::getline(in, line);) {
        if (line.compare(0, key.size() + 3, key + " = ") == 0) {
            return line.substr(key.size() + 3);
        }
    }
    return "";
}

// Whether the title's part is what the app's line says: the first word is the
// same and the others are there too. A replacement shader that the profile no
// longer has does no harm in a pack.
bool fits(const std::string& have, const std::string& want)
{
    std::vector<std::string> h = words(have), w = words(want);
    if (h.empty() || w.empty() || h[0] != w[0]) {
        return false;
    }
    for (const std::string& one : w) {
        bool found = false;
        for (const std::string& other : h) {
            found = found || one == other;
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

// Whether a later shader compiler makes a shader with one of these calls
// differently.
bool reaches(const std::string& test, const std::vector<std::string>& calls)
{
    if (test == "*" || calls.empty()) {
        return true;
    }
    std::regex rx(test, std::regex::ECMAScript | std::regex::optimize);
    for (const std::string& call : calls) {
        if (std::regex_search(call, rx)) {
            return true;
        }
    }
    return false;
}

// A pragma's two words are one call.
std::vector<std::string> callsOf(const std::string& title)
{
    std::vector<std::string> out;
    for (const std::string& w : words(valueOf(title, "calls"))) {
        if (!out.empty() && out.back() == "#pragma") {
            out.back() += " " + w;
        } else {
            out.push_back(w);
        }
    }
    return out;
}
}

std::vector<Part> partsToRebuild(const std::string& list, uint64_t titleId,
                                 const std::string& title, const std::string& built,
                                 const std::string& app, bool* patches)
{
    static const char* const names[] = { "shaders", "movies", "pictures" };
    *patches = false;
    if (o2n_version_cmp(built.c_str(), app.c_str()) > 0) {
        return {};
    }
    std::string before = valueOf(title, "before");
    before             = before.empty() ? built : before;
    const std::string uam = valueOf(title, "uam");
    const std::vector<std::string> calls = callsOf(title);
    bool any[3] = {}, fit[3] = {}, old[3] = {}, compiler = false;
    std::istringstream in(list);
    for (std::string line; std::getline(in, line);) {
        std::istringstream l(line);
        std::string id, name, rest;
        l >> id >> name >> std::ws;
        std::getline(l, rest);
        if (id == "uam") {
            compiler = compiler || (name == uam && reaches(rest, calls));
            continue;
        }
        if (strtoull(id.c_str(), nullptr, 16) != titleId) {
            continue;
        }
        for (int i = 0; i < 3; i++) {
            if (name != names[i]) {
                continue;
            }
            const std::string have = valueOf(title, name);
            if (rest.compare(0, 7, "before ") == 0) {
                old[i] = old[i] || (have.empty() &&
                                    o2n_version_cmp(before.c_str(), rest.c_str() + 7) < 0);
            } else if (!have.empty() && have != "none") {
                any[i] = true;
                fit[i] = fit[i] || fits(have, rest);
            }
        }
    }
    std::vector<Part> out;
    for (int i = 0; i < 3; i++) {
        old[i] = old[i] || (any[i] && !fit[i]);
    }
    *patches = !old[0];
    old[0]   = old[0] || compiler;
    for (int i = 0; i < 3; i++) {
        if (old[i]) {
            out.push_back((Part)i);
        }
    }
    return out;
}
}
