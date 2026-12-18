// Games: the game profiles of the checkout, and for one game the steps from
// its dump to a title on the console. Every step stays open; the one to do
// now has the page's one primary button.
#include "i18n.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <thread>
#include <vector>

#include <yoga/Yoga.h>

#include "desk.hpp"
#include "engine.hpp"
#include "icon.hpp"
#include "pick.hpp"
#include "screens.hpp"
#include "widgets.hpp"

namespace o2n::gui
{
using ui::tr;
using ui::trf;
namespace
{
using namespace o2n::desk;


std::string folderOf(const std::string& key)
{
    size_t c = key.find(':');
    if (c == std::string::npos) {
        return "";
    }
    std::string rest = key.substr(c + 1);
    size_t c2        = rest.find(':');
    return c2 == std::string::npos ? rest : rest.substr(0, c2);
}

// After a step changed something, the game's state again.
std::function<void(const Task&)> thenRefresh(const std::string& folder)
{
    return [folder](const Task&) { refreshGame(folder); };
}

// The local.ini changes of each game still to save, and the one saving:
// one at a time, since each run reads and writes the whole file.
std::map<std::string, std::vector<std::pair<std::string, std::string>>> g_setQueue;
std::map<std::string, std::string> g_setNow;
// The value last given for each "folder:key", shown by a choice at once
// (shownChoice) while the save and the state read after it run.
std::map<std::string, std::string> g_wanted;

void nextSet(const std::string& folder)
{
    auto& q = g_setQueue[folder];
    if (q.empty() || running(g_setNow[folder])) {
        return;
    }
    auto [key, value] = q.front();
    q.erase(q.begin());
    std::vector<std::string> args = { "set-local", folder, key + "=" + value };
    std::string id                = key;
    if (key == "dump-root") {
        // A dump folder: the engine chooses the exefs of the profile's
        // version in it (it writes local.ini too, so it waits its turn).
        args = { "dump-root", folder, value };
        id   = "exefs";
    }
    // One task per key, shown on its own step (stepTask).
    g_setNow[folder] = "set:" + folder + ":" + id;
    startTask(g_setNow[folder], args,
              [folder](const Task&) {
                  refreshGame(folder);
                  nextSet(folder);
              });
}

// A path or choice of local.ini; an empty one removes it (a cancelled
// picker gives "": callers only pass that for a removal). A newer value of
// a key still waiting replaces it.
void setLocal(const std::string& folder, const std::string& key, const std::string& path)
{
    auto& q = g_setQueue[folder];
    bool queued = false;
    for (auto& kv : q) {
        if (kv.first == key) {
            kv.second = path;
            queued    = true;
        }
    }
    if (!queued) {
        q.emplace_back(key, path);
    }
    g_wanted[folder + ":" + key] = path;
    nextSet(folder);
}

// The value a choice of local.ini shows: the one just given while it is
// saved and the game's state read again after it, else the saved one (also
// after a failed save, which its step explains). A state read that started
// before the save ended may hold the old value, even when it ended after it.
std::string shownChoice(const std::string& folder, const std::string& key, const std::string& saved)
{
    auto it = g_wanted.find(folder + ":" + key);
    if (it == g_wanted.end()) {
        return saved;
    }
    const Task& set   = task("set:" + folder + ":" + key);
    const Task& state = task("state:" + folder);
    bool queued       = false;
    for (const auto& kv : g_setQueue[folder]) {
        queued = queued || kv.first == key;
    }
    if (queued || set.running || (set.ok && state.answered < set.finished)) {
        return it->second;
    }
    g_wanted.erase(it);
    return saved;
}

// A title ID as dump tools show it, in capitals.
std::string upperId(std::string id)
{
    for (char& c : id) {
        c = (char)std::toupper((unsigned char)c);
    }
    return id;
}

// The DLC turned off (local.ini dlc_off) as the tick boxes show them: the
// last choice while it is saved.
std::vector<std::string> dlcOff(const std::string& folder)
{
    const json::Value& st = task("state:" + folder).result;
    std::string s = shownChoice(folder, "dlc_off", st["game"]["local"]["dlc_off"].str());
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string w; in >> w;) {
        for (char& c : w) {
            c = (char)std::tolower((unsigned char)c);
        }
        out.push_back(w);
    }
    return out;
}

// A DLC ticked or unticked: the list of those turned off, saved in
// local.ini (an empty one removes the line).
void turnDlc(const std::string& folder, const std::string& id, bool on)
{
    std::vector<std::string> off = dlcOff(folder);
    off.erase(std::remove(off.begin(), off.end(), id), off.end());
    if (!on) {
        off.push_back(id);
    }
    std::sort(off.begin(), off.end());
    std::string value;
    for (const auto& w : off) {
        value += (value.empty() ? "" : " ") + w;
    }
    setLocal(folder, "dlc_off", value);
}

void pickedLocal(const std::string& folder, const std::string& key, const std::string& path)
{
    if (!path.empty()) {
        setLocal(folder, key, path);
    } else {
        refreshGame(folder); // an emptied field clears nothing: it shows the choice again
    }
}

// Where the app keeps the icons it made: <data folder>/icons.
std::string iconDir()
{
    return dataDir() + "/icons";
}

// A picture chosen as the icon: one the title builder takes goes in as it
// is, any other is made into one first (icon.cpp), shown on the title step
// while it runs.
void pickedIcon(const std::string& folder, const std::string& path)
{
    if (path.empty()) {
        refreshGame(folder);
        return;
    }
    std::string key        = "set:" + folder + ":icon";
    unsigned long long run = beginLocalTask(key, tr("gui/games/convert_icon"));
    if (!run) {
        return;
    }
    std::string keep = task("state:" + folder).result["game"]["local"]["icon"].str();
    std::string dir  = iconDir();
    std::thread([folder, path, keep, dir, key, run] {
        std::string why;
        std::string file = icon::fileFor(path, dir, folder, keep, why);
        brls::sync([folder, key, run, file, why] {
            std::string error = file.empty() ? trf("gui/games/icon_failed", why) : "";
            if (endLocalTask(key, run, file.empty() ? "bad_icon" : "", error) && !file.empty()) {
                setLocal(folder, "icon", file);
            }
        });
    }).detach();
}

// The dump picked: its dump folder (base/, updates/<version>/) or anything
// in it, from which the engine takes the profile's version; an older engine
// takes only the exefs folder itself.
bool dumpFolders()
{
    return protocolMinor() >= 8;
}

void pickedDump(const std::string& folder, const std::string& path)
{
    pickedLocal(folder, dumpFolders() ? "dump-root" : "exefs", path);
}

// Copies what is not on the card as it is here (the engine's record).
void copyChanged(const std::string& folder)
{
    startTask("push:" + folder + ":changed", { "push", folder, "changed" }, thenRefresh(folder));
}

// The game has DLC to copy, or DLC copied before (the copy step's "DLC"
// part, protocol 1.14), and its DLC folder is there: a missing one (a
// drive not connected) is left out, as Copy changes leaves it.
bool hasDlcPart(const std::string& folder)
{
    const json::Value& parts = task("state:" + folder).result["copy"]["parts"];
    for (size_t i = 0; i < parts.size(); i++) {
        if (parts[i]["id"].str() == "dlc") {
            return parts[i]["status"].str() != "missing";
        }
    }
    return false;
}

// Copies everything again: the game (code, title, game.ini, packs),
// then its data, then its DLC.
void copyAll(const std::string& folder)
{
    bool dlc = hasDlcPart(folder);
    startTask("push:" + folder + ":game", { "push", folder, "game" }, [folder, dlc](const Task& t) {
        if (!t.ok) {
            refreshGame(folder);
            return;
        }
        startTask("push:" + folder + ":romfs", { "push", folder, "romfs" },
                  [folder, dlc](const Task& r) {
                      if (r.ok && dlc) {
                          startTask("push:" + folder + ":dlc", { "push", folder, "dlc" },
                                    thenRefresh(folder));
                      } else {
                          refreshGame(folder);
                      }
                  });
    });
}

// The copy's tasks: what changed, then everything again (the game, its
// data, its DLC).
std::vector<std::string> copyKeys(const std::string& folder)
{
    return { "push:" + folder + ":changed", "push:" + folder + ":game",
             "push:" + folder + ":romfs", "push:" + folder + ":dlc" };
}

// Work of the game that reads its chosen dump while it runs: its copies,
// its modules fetch, its shader build and its movie re-encode.
bool dumpInUse(const std::string& folder)
{
    bool on = running("assets:" + folder) || running("shaders:" + folder) || running("watch:" + folder) ||
              running("movies:" + folder) || running("pull:" + folder + ":modules");
    for (const auto& k : copyKeys(folder)) {
        on = on || running(k);
    }
    return on;
}

// The running task of `keys`, else the one that ended last.
std::string latest(const std::vector<std::string>& keys)
{
    std::string best = keys.empty() ? "" : keys[0];
    unsigned long long at = 0;
    for (const auto& k : keys) {
        if (running(k)) {
            return k;
        }
        if (task(k).ran && task(k).finished > at) {
            at   = task(k).finished;
            best = k;
        }
    }
    return best;
}

std::string stepName(const std::string& id, const std::string& fallback)
{
    if (id == "dump") {
        return tr("gui/games/dump");
    }
    if (id == "nsp") {
        return tr("gui/games/title");
    }
    if (id == "modules") {
        return tr("gui/games/modules");
    }
    if (id == "shaders") {
        return tr("gui/games/shaders");
    }
    if (id == "copy") {
        return tr("gui/games/copy");
    }
    if (id == "dlc") {
        return "DLC";
    }
    return fallback;
}

std::string dirName(const std::string& p)
{
    std::string s = p;
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) {
        s.pop_back();
    }
    size_t at = s.find_last_of("/\\");
    return at == std::string::npos ? "" : at == 0 ? s.substr(0, 1) : s.substr(0, at);
}

// The last name of a path ("327680" of .../updates/327680).
std::string baseName(const std::string& p)
{
    std::string s = p;
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) {
        s.pop_back();
    }
    size_t at = s.find_last_of("/\\");
    return at == std::string::npos ? s : s.substr(at + 1);
}

// A version for people: the base game or the number the console knows the
// update by, after the game's own name of it when the profile has one
// (game_version, protocol 1.13): "Version 1.1.1 (update 327680)".
std::string versionLabel(const json::Value& game, long long v)
{
    std::string name = game["version_names"][std::to_string(v)].str();
    std::string num = v == 0 ? tr("gui/games/base") : trf("gui/games/update", v);
    return name.empty() ? num : trf("gui/games/version_label", name, num);
}

// A version in a sentence: "Version 1.1.1", else "Update 327680" or "Base
// game" (versionLabel without the number in brackets).
std::string shortVersionLabel(const json::Value& game, long long v)
{
    std::string name = game["version_names"][std::to_string(v)].str();
    if (!name.empty()) {
        return "Version " + name;
    }
    return v == 0 ? "Base game" : "Update " + std::to_string(v);
}

// The console starts another version of a game made for several than the
// one chosen here (switched in its settings app), as the last card read
// found it (state's copy.card_version, protocol 1.14): the copy switches it
// back. "" when it starts the chosen one, or it is not known.
std::string consoleRuns(const json::Value& st)
{
    const json::Value& game = st["game"];
    const json::Value& cv   = st["copy"]["card_version"];
    if (!game["several_versions"].truthy() || cv.type != json::Value::Type::Number ||
        game["version"].type != json::Value::Type::Number || game["local"]["exefs"].str().empty()) {
        return "";
    }
    long long on = (long long)cv.num(), chosen = (long long)game["version"].num();
    if (on == chosen) {
        return "";
    }
    return "The console runs " + shortVersionLabel(game, on) + ". Copy switches it to " +
           shortVersionLabel(game, chosen) + ".";
}

std::string version(const json::Value& game)
{
    // A profile whose version cannot be read, or one of several versions
    // before a dump is chosen (none of them is chosen yet).
    if (game["version"].isNull() ||
        (game["several_versions"].truthy() && game["local"]["exefs"].str().empty())) {
        return "";
    }
    return versionLabel(game, (long long)game["version"].num());
}

const json::Value* findStep(const json::Value& st, const std::string& id)
{
    for (size_t i = 0; i < st["steps"].size(); i++) {
        if (st["steps"][i]["id"].str() == id) {
            return &st["steps"][i];
        }
    }
    return nullptr;
}

bool stepDone(const json::Value& st, const std::string& id)
{
    const json::Value* s = findStep(st, id);
    return s && (*s)["status"].str() == "done";
}

// The movie step counts as done: its pack holds every movie that needs it,
// or none needs one (state's "movies", protocol 1.13).
bool moviesDone(const json::Value& st)
{
    std::string ms = st["movies"]["status"].str();
    return ms == "complete" || ms == "not_needed";
}

// The engine keeps one check per game. Remember only the latest key so
// switching back to an earlier size or frame rate checks it again.
std::map<std::string, std::string>& askedChecks()
{
    static std::map<std::string, std::string> m;
    return m;
}

// Starts the engine's movie check (movies-check) for a game whose state does
// not know yet whether its movie pack is complete, once it can run: the
// dump, the modules of a game that loads them, ffprobe.
void checkMoviesFor(const std::string& folder, const json::Value& st)
{
    if (protocolMinor() < 13 || st["movies"]["status"].str() != "unknown" || !stepDone(st, "dump")) {
        return;
    }
    const json::Value* mods = findStep(st, "modules");
    if (mods && (*mods)["status"].str() != "done") {
        return;
    }
    // ffmpeg is known only once the doctor answered: before, a check would
    // fail for want of it and not run again.
    if (!task("doctor").ran) {
        return;
    }
    const json::Value& checks = task("doctor").result["checks"];
    for (size_t i = 0; i < checks.size(); i++) {
        if (checks[i]["id"].str() == "ffmpeg" && checks[i]["status"].str() != "ok") {
            return;
        }
    }
    std::string check = "movies-check:" + folder;
    if (running(check) || running("movies:" + folder)) {
        return;
    }
    // The engine's short id of what a check holds for (the pack file, the
    // dump, its RomFS, the tool): a change checks again without Refresh.
    const json::Value& local = st["game"]["local"];
    std::string key = folder + "\n" + local["exefs"].str() + "\n" + local["movie_pack"].str() +
                      "\n" + st["movies"]["check"].str();
    if (askedChecks()[folder] == key) {
        return;
    }
    askedChecks()[folder] = key;
    startTask(check, { "movies-check", folder }, thenRefresh(folder));
}

// "5 min ago", "3 hours ago", "on 2026-11-30".
std::string whenText(double t)
{
    if (t <= 0) {
        return "";
    }
    std::time_t now = std::time(nullptr);
    double d        = std::difftime(now, (std::time_t)t);
    if (d < 90) {
        return tr("gui/games/just_now");
    }
    if (d < 3600) {
        return trf("gui/games/minutes_ago", (int)(d / 60));
    }
    if (d < 86400) {
        int h = (int)(d / 3600);
        return h == 1 ? trf("gui/games/hour_ago", h) : trf("gui/games/hours_ago", h);
    }
    std::time_t tt = (std::time_t)t;
    char b[32];
    std::strftime(b, sizeof(b), "%Y-%m-%d", std::localtime(&tt));
    return trf("gui/games/copy_date", b);
}

// The engine's copy record for the game: each part copied, changed since,
// never copied, or missing (nothing to copy yet).
void appendSentence(std::string& line, const std::string& next)
{
    line = line.empty() ? next : trf("gui/games/line_sentence", line, next);
}

std::string copyPartName(const json::Value& part)
{
    std::string id = part["id"].str();
    if (id == "code") {
        return tr("gui/games/part_code");
    }
    if (id == "title" || id == "nsp") {
        return tr("gui/games/title");
    }
    if (id == "ini") {
        return tr("gui/games/part_ini");
    }
    if (id == "romfs") {
        return tr("gui/games/part_romfs");
    }
    if (id == "pack") {
        return tr("gui/games/part_shaders");
    }
    if (id == "movies") {
        return tr("gui/games/movies");
    }
    if (id == "fix") {
        return tr("gui/remove/part_fix");
    }
    if (id == "logs") {
        return tr("gui/remove/part_logs");
    }
    if (id == "settings") {
        return tr("gui/remove/part_settings");
    }
    if (id == "work") {
        return tr("gui/remove/part_work");
    }
    return part["title"].str();
}

struct CopyState
{
    bool known = false; // the engine records copies (protocol 1.2)
    bool any = false;   // something was copied from here
    bool all = false;   // every part is on the card as it is here
    bool game = false;  // what a first start needs: code, title, game.ini, data
    std::vector<std::string> stale; // titles of the parts to copy again
    int sendable = 0;   // parts other than the title that a copy would send now
};

CopyState copyState(const json::Value& st)
{
    CopyState c;
    c.known = st.has("copy");
    const json::Value& parts = st["copy"]["parts"];
    c.all  = c.known && parts.size() > 0;
    c.game = c.known;
    for (size_t i = 0; i < parts.size(); i++) {
        std::string s  = parts[i]["status"].str();
        std::string id = parts[i]["id"].str();
        if (s == "copied" || s == "changed") {
            c.any = true;
        }
        if (s != "copied") {
            c.all = false;
            if (id == "code" || id == "title" || id == "ini" || id == "romfs") {
                c.game = false;
            }
        }
        if (s == "changed" || s == "removed") {
            c.stale.push_back(copyPartName(parts[i]));
        }
        if ((s == "never" || s == "changed" || s == "removed") && id != "title") {
            c.sendable++;
        }
    }
    return c;
}

// The console connection is not set up (Console page).
bool needsConnection(const json::Value& st)
{
    return st["copy"]["needs"].size() > 0;
}

std::string joined(const std::vector<std::string>& items, const std::string& sep)
{
    std::string out;
    for (const auto& s : items) {
        out += (out.empty() ? "" : sep) + s;
    }
    return out;
}

// Some dump names use the Windows-safe modifier colon (U+A789).
// Keep the stored title and file names intact.
std::string displayName(std::string name)
{
    const std::string colon = u8"\uA789";
    for (size_t i = 0; (i = name.find(colon, i)) != std::string::npos; ++i) {
        name.replace(i, colon.size(), ":");
    }
    return name;
}

void profileRemoved(const std::string& folder);

// Console data, generated files and (when offered) the local profile.
void openRemove(const std::string& folder)
{
    const json::Value& st = task("state:" + folder).result;
    const json::Value& rm = st["remove"];
    std::string name      = displayName(st["game"]["name"].str(folder));
    bool noConsole        = needsConnection(st);
    bool console          = !noConsole && !cardBusy();
    // Not while the game's title or packs are made or copied.
    bool here = !running("assets:" + folder) && !running("nsp:" + folder) && !running("movies:" + folder) &&
                !running("nup:" + folder) && !running("shaders:" + folder) &&
                !anyRunning("push:" + folder + ":") && st["job"]["state"].str() != "running";
    struct Choice
    {
        std::string id, title;
        Check* check;
    };
    auto onCard   = std::make_shared<std::vector<Choice>>();
    auto onPc     = std::make_shared<std::vector<Choice>>();
    auto all      = std::make_shared<Check*>(nullptr);
    auto chosen   = std::make_shared<std::vector<Choice>>(); // read on close
    auto everyone = std::make_shared<bool>(false);

    auto column = [](const std::string& head) {
        auto c = vbox();
        c->setWidth(250);
        auto h = text(head, size::body, color::text2(), Face::SemiBold);
        h->setMarginBottom(gap::xs);
        c->addView(h);
        return c;
    };
    auto left = column(tr("gui/remove/console"));
    // The parts, with a box for each parked version and each DLC (protocol
    // 1.15): they scroll when the window holds fewer; Uninstall game stays
    // below them.
    // Room for a box's focus ring, which reaches 7 left of it and 2 above
    // and below: the frame clips what is outside. The frame starts that
    // much further left and up, so the rows stay where they line up with
    // the column.
    const float ring = 7, ringY = 2;
    auto list = vbox();
    list->setWidth(250 + ring);
    list->setPadding(ringY, 0, ringY, ring);
    for (size_t i = 0; i < rm["card"].size(); i++) {
        const json::Value& part = rm["card"][i];
        std::string title = copyPartName(part);
        auto c = new Check(title, false);
        c->setEnabled(console);
        list->addView(c);
        onCard->push_back({ part["id"].str(), std::move(title), c });
    }
    auto rows = new brls::ScrollingFrame();
    rows->setScrollingBehavior(brls::ScrollingBehavior::NATURAL);
    rows->setFocusable(false);
    rows->setWidth(250 + ring);
    rows->setMarginLeft(-ring);
    rows->setMarginTop(-ringY);
    rows->setContentView(list);
    float most = std::max(5 * CONTROL_HEIGHT, brls::Application::contentHeight - 300);
    rows->setHeight(std::min(most, rm["card"].size() * CONTROL_HEIGHT) + 2 * ringY);
    left->addView(rows);
    *all = new Check(tr("gui/remove/uninstall_game"), false, [onCard](bool on) {
        for (auto& c : *onCard) {
            c.check->setEnabled(!on);
        }
    });
    (*all)->setEnabled(console);
    (*all)->setMarginTop(gap::s - ringY);
    left->addView(*all);
    if (!console) {
        auto n = caption(noConsole ? tr("gui/remove/needs_connection") : tr("gui/remove/card_busy"));
        n->setMarginTop(gap::s);
        left->addView(n);
    }
    auto right = column(tr("gui/remove/computer"));
    right->setMarginLeft(gap::xl);
    for (size_t i = 0; i < rm["local"].size(); i++) {
        const json::Value& p = rm["local"][i];
        std::string title = copyPartName(p);
        auto c = new Check(title, false);
        std::vector<std::string> paths;
        for (size_t k = 0; k < p["paths"].size(); k++) {
            paths.push_back(homeShort(p["paths"][k].str()));
        }
        c->tip = joined(paths, "\n");
        c->setEnabled(here);
        right->addView(c);
        onPc->push_back({ p["id"].str(), std::move(title), c });
    }
    if (rm["profile"].truthy()) {
        std::string title = tr("gui/remove/profile");
        auto c = new Check(title, false);
        c->setEnabled(here);
        c->setMarginTop(gap::s);
        right->addView(c);
        onPc->push_back({ "profile", title, c });
        right->addView(caption(tr("gui/remove/profile_detail")));
    } else {
        right->addView(caption(tr("gui/remove/keep_profile")));
    }
    if (onPc->empty()) {
        auto n = caption(tr("gui/remove/nothing"));
        n->setMarginTop(gap::s);
        right->addView(n);
    } else if (!here) {
        auto n = caption(tr("gui/remove/wait_build"));
        n->setMarginTop(gap::s);
        right->addView(n);
    }
    auto content = hbox();
    content->setAlignItems(brls::AlignItems::FLEX_START);
    content->addView(left);
    content->addView(right);

    auto collect = [onCard, onPc, all, chosen, everyone] {
        chosen->clear();
        *everyone = (*all)->isEnabled() && (*all)->isChecked();
        for (auto* list : { onCard.get(), onPc.get() }) {
            for (auto& c : *list) {
                if (c.check->isEnabled() && c.check->isChecked()) {
                    chosen->push_back({ (list == onCard.get() ? "card:" : "pc:") + c.id, c.title,
                                        nullptr });
                }
            }
        }
    };
    auto go = [folder, name, chosen, everyone] {
        std::vector<std::string> card, pc, cardNames, pcNames;
        for (const auto& c : *chosen) {
            bool isCard = c.id.rfind("card:", 0) == 0;
            (isCard ? card : pc).push_back(c.id.substr(isCard ? 5 : 3));
            (isCard ? cardNames : pcNames).push_back(c.title);
        }
        if (*everyone) {
            card      = { "all" };
            cardNames = { tr("gui/remove/all_files") };
        }
        if (card.empty() && pc.empty()) {
            return;
        }
        std::string list;
        if (!card.empty()) {
            list += trf("gui/remove/console_summary", joined(cardNames, tr("gui/remove/list_separator")));
        }
        if (!pc.empty()) {
            list += std::string(list.empty() ? "" : "\n") +
                    trf("gui/remove/computer_summary", joined(pcNames, tr("gui/remove/list_separator")));
        }
        bool uninstall = *everyone;
        confirm(uninstall ? trf("gui/remove/uninstall_confirm", name) : trf("gui/remove/confirm", name), list,
                uninstall ? tr("gui/remove/uninstall") : tr("gui/remove/action"),
                [folder, card, pc, uninstall] {
                    // Card removal still needs the profile and writes copied.json.
                    auto local = [folder, pc] {
                        if (pc.empty()) {
                            refreshGame(folder);
                            return;
                        }
                        startTask("remove-local:" + folder, { "remove-local", folder, joined(pc, ",") },
                                  [folder](const Task& t) {
                                      if (t.ok && t.result["profile_removed"].truthy()) {
                                          profileRemoved(folder);
                                          return;
                                      }
                                      refreshGame(folder);
                                      if (!t.ok) {
                                          refreshGames();
                                          alert(tr("gui/remove/partial"), errorText(t));
                                      }
                                  });
                    };
                    if (card.empty()) {
                        local();
                        return;
                    }
                    startTask("remove:" + folder, { "remove", folder, joined(card, ",") },
                              [folder, uninstall, local](const Task& t) {
                                  if (!t.ok) {
                                      refreshGame(folder);
                                      alert(tr("gui/remove/partial"), errorText(t));
                                      return;
                                  }
                                  local();
                                  if (uninstall) {
                                      alert(tr("gui/remove/uninstalled"), tr("gui/remove/delete_title"));
                                  }
                              });
                },
                true);
    };
    form(trf("gui/remove/title", name), content, 250 * 2 + gap::xl * 3, tr("gui/remove/action"), Kind::Danger, collect, go);
}

// A small round status light.
class Dot : public brls::View
{
  public:
    Dot()
    {
        setWidth(8);
        setHeight(8);
        setShrink(0);
    }
    void setColor(NVGcolor c) { col = c; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
              brls::FrameContext*) override
    {
        nvgBeginPath(vg);
        nvgCircle(vg, x + width / 2, y + height / 2, width / 2);
        nvgFillColor(vg, a(col));
        nvgFill(vg);
    }

  private:
    NVGcolor col{};
};

enum class Mark
{
    Done,
    Now,
    Later,
    Busy,
    Problem,
};

// The step's circle on the rail: a tick, its number, a spinner, a "!". A
// step without a number (0: a choice, or a step a game may not need) has a
// dot in its place.
class StepMarker : public brls::View
{
  public:
    explicit StepMarker(int n)
        : number(n)
    {
        setWidth(24);
        setHeight(24);
        setShrink(0);
    }
    void set(Mark m) { mark = m; }
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
              brls::FrameContext*) override
    {
        float cx = x + width / 2, cy = y + height / 2, r = width / 2;
        auto circle = [&](NVGcolor fill, NVGcolor stroke, float sw) {
            nvgBeginPath(vg);
            nvgCircle(vg, cx, cy, r - sw / 2);
            if (fill.a > 0) {
                nvgFillColor(vg, a(fill));
                nvgFill(vg);
            }
            if (stroke.a > 0) {
                nvgStrokeColor(vg, a(stroke));
                nvgStrokeWidth(vg, sw);
                nvgStroke(vg);
            }
        };
        auto num = [&](NVGcolor c) {
            if (number <= 0) {
                nvgBeginPath(vg);
                nvgCircle(vg, cx, cy, 3);
                nvgFillColor(vg, a(c));
                nvgFill(vg);
                return;
            }
            std::string s = std::to_string(number);
            nvgFontFaceId(vg, fontId(Face::SemiBold));
            nvgFontSize(vg, 12);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, a(c));
            nvgText(vg, cx, cy + 0.5f, s.c_str(), nullptr);
        };
        NVGcolor none = nvgRGBA(0, 0, 0, 0);
        switch (mark) {
        case Mark::Done:
            circle(color::alpha(color::ok(), 0.16f), none, 0);
            drawGlyph(vg, glyph::TICK, cx, cy, 16, a(color::ok()));
            break;
        case Mark::Now:
            circle(color::text(), none, 0);
            num(color::window());
            break;
        case Mark::Later:
            circle(none, color::line(), 1.5f);
            num(color::text3());
            break;
        case Mark::Problem:
            circle(color::alpha(color::bad(), 0.16f), none, 0);
            drawGlyph(vg, glyph::BANG, cx, cy, 16, a(color::bad()));
            break;
        case Mark::Busy: {
            circle(none, color::line(), 2);
            double t = std::fmod(brls::getCPUTimeUsec() / 1e6, 1.2) / 1.2;
            float a0 = (float)(t * 2 * NVG_PI);
            nvgBeginPath(vg);
            nvgArc(vg, cx, cy, r - 1, a0, a0 + NVG_PI * 0.6f, NVG_CW);
            nvgStrokeColor(vg, a(color::accent()));
            nvgStrokeWidth(vg, 2);
            nvgLineCap(vg, NVG_ROUND);
            nvgStroke(vg);
            num(color::text2());
            brls::Application::setActiveEvent(true);
            break;
        }
        }
    }

  private:
    int number;
    Mark mark = Mark::Later;
};

// The steps' panel: draws the rail from each circle to the next one.
class StepsPanel : public brls::Box
{
  public:
    StepsPanel()
        : Box(brls::Axis::COLUMN)
    {
    }
    std::vector<StepMarker*> markers;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override
    {
        for (size_t i = 0; i + 1 < markers.size(); i++) {
            brls::Rect a = markers[i]->getFrame(), b = markers[i + 1]->getFrame();
            float cx = a.getMidX();
            nvgBeginPath(vg);
            nvgRect(vg, cx - 1, a.getMaxY() + 4, 2, b.getMinY() - a.getMaxY() - 8);
            nvgFillColor(vg, this->a(color::line()));
            nvgFill(vg);
        }
        Box::draw(vg, x, y, width, height, style, ctx);
    }
};

// A line of a list inside a step: a mark, a text, a state at the right and
// an optional button (the modules step's first start, the copy step's parts).
struct ListLine
{
    brls::Box* box = nullptr;
    Icon* mark = nullptr;
    Text* label = nullptr;
    Text* state = nullptr;
    Button* button = nullptr;
    Button* stop = nullptr; // in the button's place while its task runs
};

ListLine listLine(const std::string& label)
{
    ListLine l;
    l.box = hbox();
    l.box->setAlignItems(brls::AlignItems::FLEX_START);
    l.box->setMarginTop(gap::s);
    l.mark = new Icon(glyph::TODO, 18, color::text3());
    l.mark->setMarginTop(1);
    l.box->addView(l.mark);
    l.label = text(label, size::body, color::text());
    l.label->setMarginLeft(gap::s);
    l.label->setGrow(1);
    l.label->setShrink(1);
    l.box->addView(l.label);
    l.state = text("", 13, color::text3());
    l.state->setMarginLeft(gap::l);
    l.state->setShrink(0);
    l.state->setVisibility(brls::Visibility::GONE);
    l.box->addView(l.state);
    return l;
}

// The state at the right of a line; an empty label is hidden (borealis
// lays out an empty label badly).
void lineState(ListLine& l, const std::string& s, NVGcolor c)
{
    l.state->setText(s);
    l.state->setTextColor(c);
    l.state->setVisibility(s.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
}

// A line's mark: done, the one to do now, or later.
void markLine(ListLine& l, bool done, bool now)
{
    l.mark->setIcon(done ? glyph::CHECK : now ? glyph::NEXT : glyph::TODO,
                    done ? color::ok() : now ? color::accent() : color::text3());
    l.label->setTextColor(done || now ? color::text() : color::text2());
}

struct StepView
{
    std::string id;
    StepMarker* marker = nullptr;
    Text* title = nullptr;
    brls::Box* content = nullptr;
    Text* detail = nullptr;
    brls::Image* icon = nullptr;
    std::string iconFor;
    std::vector<ListLine> lines; // modules: the first start
    brls::Box* parts = nullptr;  // copy: what was copied
    std::vector<ListLine> partLines;
    std::string partsFor;
    // DLC: a line per DLC found, with a tick box for one that can be copied
    // (made again when the DLC found change).
    struct DlcLine
    {
        std::string id;
        Check* check = nullptr;
    };
    brls::Box* dlcList = nullptr;
    std::vector<DlcLine> dlcLines;
    std::string dlcFor;
    // Under the detail, in the warning colour: the DLC's movies (movie
    // pack), the version the console runs (copy).
    Text* warnLine = nullptr;
    Problem* error = nullptr;
    // Under the buttons: progress, then what a finished task means
    // ("Copied. Install …").
    StatusLine* status = nullptr;
    PathField field{};
    ButtonRow* buttonRow = nullptr;
    brls::View* first    = nullptr; // the button shown in the first slot
    std::vector<Button*> buttons; // the step's actions, the main one first
    Button* setup = nullptr;      // Open Setup, or Open Console
    Button* show = nullptr;       // Show in folder
    Button* remove = nullptr;     // Remove the icon
    Button* work = nullptr;       // Change the work folder…
    Button* stop = nullptr;
    std::shared_ptr<std::string> stopKey = std::make_shared<std::string>();
    std::shared_ptr<std::string> showPath = std::make_shared<std::string>();
    std::string task;     // the task the step's buttons start, for progress
    std::string busyText; // progress text while the engine sends none
};

// The game shown, kept while another tab is open (a tab's page is made
// again each time it is shown).
std::string g_shown;

// A home-screen icon into `img`, read again when the file changes (`stamp`
// remembers which); without one the image is hidden but keeps its place.
void loadIcon(brls::Image* img, const std::string& path, std::string& stamp)
{
    std::string now;
    std::error_code ec;
#ifdef _WIN32
    const auto iconPath = std::filesystem::u8path(path);
#else
    const auto& iconPath = path;
#endif
    if (!path.empty()) {
        auto sz = std::filesystem::file_size(iconPath, ec);
        auto mt = std::filesystem::last_write_time(iconPath, ec);
        if (!ec) {
            now = path + ":" + std::to_string(sz) + ":" +
                  std::to_string((long long)mt.time_since_epoch().count());
        }
    }
    if (now != stamp) {
        stamp = now;
        if (!now.empty()) {
            std::ifstream f(iconPath, std::ios::binary);
            std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)),
                                            std::istreambuf_iterator<char>());
            img->setImageFromMem(data.data(), (int)data.size());
        } else {
            img->clear();
        }
    }
    img->setVisibility(now.empty() ? brls::Visibility::INVISIBLE : brls::Visibility::VISIBLE);
}

// A game's steps in the list, as small bars: done, the one to do now,
// later (the copy last).
class StepTrack : public brls::View
{
  public:
    static constexpr float BAR = 18, GAP = 4;
    std::vector<NVGcolor> marks;
    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style,
              brls::FrameContext*) override
    {
        float h  = 6;
        float by = y + std::floor((height - h) / 2);
        for (size_t i = 0; i < marks.size(); i++) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x + i * (BAR + GAP), by, BAR, h, h / 2);
            nvgFillColor(vg, a(marks[i]));
            nvgFill(vg);
        }
    }
};

struct GameRow
{
    std::string folder;
    brls::View* row = nullptr;
    brls::Image* icon = nullptr;
    std::string iconFor;
    Text* sub = nullptr;
    StepTrack* track = nullptr;
    Dot* dot = nullptr;
    Text* status = nullptr;
};

class GamesTab;
GamesTab* g_live = nullptr; // the Games page while it is shown

// The engine can make a profile for a game without one (new-game).
bool canAddGames()
{
    return protocolMinor() >= 10;
}

void profileRemoved(const std::string& folder)
{
    if (g_shown == folder) {
        gamesForget();
    }
    refreshGames();
}

// The name a dump folder suggests for its game: the folder's own name (the
// one a version or exefs folder picked is in), its first letter capital.
std::string nameFor(const std::string& path)
{
    std::string p = path;
    for (int i = 0; i < 3; i++) {
        std::string n = baseName(p), up = baseName(dirName(p));
        bool digits   = !n.empty() && n.find_first_not_of("0123456789") == std::string::npos;
        if (n == "exefs" || n == "base" || n == "updates" || (digits && up == "updates")) {
            p = dirName(p);
        }
    }
    std::string n = baseName(p);
    if (!n.empty() && n[0] >= 'a' && n[0] <= 'z') {
        n[0] = (char)(n[0] - 'a' + 'A');
    }
    return n;
}

void startNewGame();

class GamesTab : public brls::Box
{
  public:
    GamesTab()
        : Box(brls::Axis::COLUMN)
        , listener([this](const std::string& key) { changed(key); })
    {
        Page p = page();
        p.root->setGrow(1);
        addView(p.root);
        header   = p.header;
        col      = p.column;
        scroller = p.scroller;
        showGame(g_shown);
        g_live = this;
    }
    ~GamesTab() override
    {
        if (g_live == this) {
            g_live = nullptr;
        }
    }

    void showList()
    {
        if (!open.empty()) {
            showGame("");
        }
    }

    void openGame(const std::string& folder)
    {
        showGame(folder);
    }

    // The game's NUP extracted on its dump step (a new game's, New game…).
    static void extractNupFor(const std::string& folder, const std::string& nup)
    {
        extractNup(folder, nup, "");
    }

    // The Settings page changed which games are listed.
    void listChanged()
    {
        rowsFor.clear();
        if (open.empty()) {
            fillList();
        }
    }

  private:
    TaskListener listener;
    brls::Box* header;
    brls::Box* col;
    brls::ScrollingFrame* scroller = nullptr;
    std::string open; // the game shown; empty: the list
    Button* refresh = nullptr;
    Button* removeGame = nullptr; // a game's Remove…
    brls::Box* body = nullptr;
    std::vector<GameRow> rows;
    std::string rowsFor;
    std::vector<StepView> steps;
    std::string stepsFor;
    // The step whose button started each game's last copy: its progress
    // shows there (the modules step copies for the first start, the last
    // step after). Kept when the page is left and opened again.
    static std::map<std::string, std::string>& copyFroms()
    {
        static std::map<std::string, std::string> m;
        return m;
    }
    // The NUP file and the folder it went into, last chosen per game: for
    // another folder after a failure, or going on after a stop.
    struct NupRun {
        std::string nup, parent;
    };
    static std::map<std::string, NupRun>& lastNups()
    {
        static std::map<std::string, NupRun> m;
        return m;
    }
    // Writes the profile's update out of a NUP as a dump folder named like
    // the file (beside it, or in `parent`), which becomes the game's dump.
    static void extractNup(const std::string& folder, const std::string& nup,
                           const std::string& parent)
    {
        lastNups()[folder] = { nup, parent };
        std::vector<std::string> args = { "nup", folder, nup };
        if (!parent.empty()) {
            args.push_back(parent);
        }
        startTask("nup:" + folder, args, thenRefresh(folder));
    }
    static bool nupStopped(const std::string& folder)
    {
        const Task& t = task("nup:" + folder);
        return t.ran && !t.ok && !t.running && t.code == "stopped";
    }
    Text* title = nullptr;
    Text* meta  = nullptr;
    // The choices in the clocks step (local.ini handheld_clocks, protocol
    // 1.4) and the movie pack step (local.ini movie_size, movie_fps;
    // protocol 1.6).
    Button* addGame = nullptr;
    Segmented* movieSize = nullptr;
    Segmented* movieFps = nullptr;
    Segmented* clocks    = nullptr;
    // The versions of a profile of several that the dump folder holds, one
    // choice each (rebuilt when they change).
    brls::Box* versionBox  = nullptr;
    Segmented* versionRow  = nullptr;
    std::string versionKey;
    // Above the steps: what the game needs to run that is not there yet
    // (the state's "warnings", protocol 1.13), one line each.
    brls::Box* warnBox = nullptr;
    std::string warnKey;

    void showGame(const std::string& folder)
    {
        std::string from = open;
        open    = folder;
        g_shown = folder;
        rows.clear();
        rowsFor.clear();
        steps.clear();
        stepsFor.clear();
        forgetSections();
        clear(col);
        clear(header);
        // A new page starts at its top (the list was blank below a long
        // game page's offset).
        if (scroller) {
            scroller->setContentOffsetY(0, false);
        }
        // The name from the list until the game's state is read.
        std::string name = folder.empty() ? tr("gui/app/games") : folder;
        const json::Value& games = task("games").result["games"];
        for (size_t i = 0; i < games.size(); i++) {
            if (games[i]["folder"].str() == folder) {
                name = displayName(games[i]["name"].str(folder));
            }
        }
        std::function<void()> goBack;
        if (!folder.empty()) {
            goBack = [this] { showGame(""); };
        }
        PageHead h = pageHead(header, name, !folder.empty(), goBack, tr("gui/app/games"));
        title      = h.title;
        meta       = h.meta;
        brls::View* back = h.back;
        refresh = button(tr("gui/setup/refresh"), Kind::Secondary, [this] {
            // The tools too: a page waits on Setup's checks (ffmpeg for
            // the movies, the keyset for the title).
            refreshDoctor();
            askedChecks().clear();
            if (open.empty()) {
                refreshGames();
            } else {
                refreshGame(open);
            }
        });
        // Shown once the engine says it can (fillList): the page is built
        // before its first answer.
        addGame = nullptr;
        if (folder.empty()) {
            addGame = button(tr("gui/games/new_game_button"), Kind::Secondary, [] { startNewGame(); });
            addGame->setMarginRight(gap::s); // as the Activity page's buttons
            showIf(addGame, canAddGames());
            h.actions->addView(addGame);
        }
        removeGame = nullptr;
        if (!folder.empty()) {
            removeGame = button(tr("gui/remove/open"), Kind::Secondary, [this] { openRemove(open); });
            removeGame->setMarginRight(gap::s);
            showIf(removeGame, protocolMinor() >= 12);
            enable(removeGame, false); // until the state is read
            h.actions->addView(removeGame);
        }
        h.actions->addView(refresh);
        body = vbox();
        col->addView(body);
        if (folder.empty()) {
            fillList();
        } else {
            fillGame();
            // Read again: a drive may have been connected since.
            if (!running("state:" + folder)) {
                refreshGame(folder);
            }
        }
        // With the keyboard, focus stays in the page: on tr("gui/app/games") after
        // opening a game, on the game's row after coming back.
        if (focusVisible()) {
            brls::View* to = back;
            for (const auto& r : rows) {
                if (!to && r.folder == from) {
                    to = r.row;
                }
            }
            if (to) {
                brls::Application::giveFocus(to);
            }
        }
    }

    static Text* body_(const std::string& s) { return o2n::desk::body(s); }

    void changed(const std::string& key)
    {
        if (key.empty()) {
            // Another checkout: its games.
            showGame("");
            return;
        }
        if (open.empty()) {
            if (key == "games" || key == "doctor" || key.rfind("state:", 0) == 0 ||
                key.rfind("watch:", 0) == 0 ||
                key.rfind("push:", 0) == 0 || key.rfind("pull:", 0) == 0) {
                fillList();
            }
        } else if (folderOf(key) == open || key == "doctor" || key == "build-app" ||
                   isCardTask(key)) {
            // Another game's copy, or a card task of the Console page:
            // the card is busy, so this game's card buttons wait.
            fillGame();
        }
    }

    // --- the list -----------------------------------------------------

    void notice(const std::string& head, const std::string& text_, NVGcolor c,
                Button* action = nullptr)
    {
        auto p = panel();
        p->setPadding(gap::xl, gap::xl, gap::xl, gap::xl);
        p->addView(text(head, size::lead, c, Face::SemiBold));
        if (!text_.empty()) {
            auto b = o2n::desk::body(text_);
            b->setMarginTop(gap::s);
            p->addView(b);
        }
        if (action) {
            action->setAlignSelf(brls::AlignSelf::FLEX_START);
            action->setMarginTop(gap::l);
            p->addView(action);
        }
        body->addView(p);
    }

    void fillList()
    {
        const Task& t = task("games");
        enable(refresh, !t.running);
        if (addGame) {
            showIf(addGame, canAddGames());
            enable(addGame, t.ran && t.ok && !running("new-game") && !running("nup-info:new"));
        }
        const json::Value& games = t.result["games"];
        // "ok:" first: an empty list must differ from the reset value
        // (showGame clears rowsFor), or the page would stay blank.
        std::string ids = showExperimental() ? "ok:+," : "ok:";
        for (size_t i = 0; i < games.size(); i++) {
            if (listed(games[i])) {
                ids += games[i]["folder"].str() + (games[i]["overclocking"].truthy() ? "!," : ",");
            }
        }
        ids += protocolMinor() >= 13 ? "13" : "";
        if (t.ran && !t.ok) {
            ids = "!" + t.error;
        } else if (!t.ran) {
            ids = "?";
        }
        if (ids != rowsFor || (ids.empty() && body->getChildren().empty())) {
            buildList(t, games);
            rowsFor = ids;
        }
        for (auto& r : rows) {
            const Task& s       = task("state:" + r.folder);
            const json::Value& st = s.result;
            if (s.ok) {
                checkMoviesFor(r.folder, st);
            }
            // The engine's steps, and the movie pack after the shader pack
            // (protocol 1.13), as the game's page numbers them.
            std::vector<std::pair<std::string, bool>> seq; // name, done
            for (size_t i = 0; i < st["steps"].size(); i++) {
                const json::Value& step = st["steps"][i];
                seq.push_back({ stepName(step["id"].str(), step["title"].str()),
                                step["status"].str() == "done" });
                if (step["id"].str() == "shaders" && st.has("movies")) {
                    seq.push_back({ tr("gui/games/movies"), moviesDone(st) });
                }
            }
            int done = 0, total = 0;
            std::string next;
            for (const auto& q : seq) {
                total++;
                if (q.second) {
                    done++;
                } else if (next.empty()) {
                    next = q.first;
                }
            }
            CopyState copy = copyState(st);
            const Task& watch = task("watch:" + r.folder);
            bool copying = running("pull:" + r.folder + ":modules");
            for (const auto& k : copyKeys(r.folder)) {
                copying = copying || running(k);
            }
            std::string line  = st.has("game") ? version(st["game"]) : "";
            // The steps' bars: done (a quiet green), the one to do now (the
            // bright accent), later; the copy last, amber when something
            // changed since it.
            NVGcolor doneBar = color::alpha(color::ok(), 0.55f);
            r.track->marks.clear();
            if (s.ok) {
                bool nowSeen = false;
                for (const auto& q : seq) {
                    bool isDone = q.second;
                    r.track->marks.push_back(isDone     ? doneBar
                                             : !nowSeen ? color::accent()
                                                        : color::line());
                    nowSeen = nowSeen || !isDone;
                }
                if (total) {
                    r.track->marks.push_back(copy.all    ? doneBar
                                             : copy.any  ? color::warn()
                                             : !nowSeen  ? color::accent()
                                                         : color::line());
                }
            }
            loadIcon(r.icon, st["game"]["local"]["icon"].str(), r.iconFor);
            auto status = [&](bool dot, NVGcolor c, const std::string& s, NVGcolor tc) {
                r.dot->setVisibility(dot ? brls::Visibility::VISIBLE : brls::Visibility::INVISIBLE);
                r.dot->setColor(c);
                r.status->setText(s);
                r.status->setTextColor(tc);
            };
            if (s.running && !s.ran) {
                status(false, color::text3(), tr("gui/setup/checking"), color::text3());
            } else if (copying) {
                status(true, color::accent(), tr("gui/games/copying"), color::text());
            } else if (watch.running) {
                status(true, color::accent(), tr("gui/games/building_shaders"), color::text());
                if (watch.progress.etaSec) {
                    // Leave room for the ETA on the single-line game row.
                    Task summary;
                    summary.progress = watch.progress;
                    summary.progress.total = 0;
                    appendSentence(line, progressText(summary));
                } else {
                    appendSentence(line, progressText(watch));
                }
            } else if (s.ran && !s.ok) {
                status(true, color::bad(), tr("gui/games/problem"), color::text());
                line = tidy(sentence(s.error));
            } else if (st["warnings"].size() > 0) {
                // A pack the game needs is missing (its step is not done;
                // "Next:" names the first such step).
                status(true, color::warn(), tr("gui/games/pack_missing"), color::text());
            } else if (total && done == total && copy.all) {
                status(true, color::ok(), tr("gui/games/copied"), color::text());
            } else if (total && done == total && copy.any) {
                status(true, color::warn(), tr("gui/games/copy_again"), color::text());
                std::string what;
                for (const auto& p : copy.stale) {
                    what = what.empty() ? p : trf("gui/app/join_items", what, p);
                }
                if (!what.empty()) {
                    appendSentence(line, trf("gui/games/changed_list", what));
                }
            } else if (total && done == total) {
                status(true, color::accent(), tr("gui/games/ready_to_copy"), color::text());
            } else if (total) {
                // The copy is the last step of each game.
                status(false, color::text3(),
                       trf("gui/games/steps_done", done, total + 1),
                       color::text2());
                appendSentence(line, trf("gui/games/next", next));
            }
            if (s.ran || watch.running) {
                // A space keeps the line's height (and the row's).
                r.sub->setText(line.empty() ? " " : line);
            }
        }
    }

    // Experimental games (profiles still being made) are listed unless
    // Settings hides them (shown by default).
    static bool showExperimental()
    {
        return settings().experimental != "off";
    }
    static bool listed(const json::Value& g)
    {
        return showExperimental() || !g["experimental"].truthy();
    }

    void buildList(const Task& t, const json::Value& games)
    {
        rows.clear();
        clear(body);
        if (t.ran && !t.ok && t.code == "no_repo") {
            // The first start: not an error.
            notice(tr("gui/games/no_checkout"),
                   tr("gui/games/choose_checkout"),
                   color::text(), button(tr("gui/console/open_setup"), Kind::Primary, [] { goTo(Screen::Setup); }));
            return;
        }
        if (t.ran && !t.ok) {
            notice(tr("gui/games/list_failed"), errorText(t), color::bad(),
                   button(tr("gui/console/open_setup"), Kind::Secondary, [] { goTo(Screen::Setup); }));
            return;
        }
        size_t shown = 0;
        for (size_t i = 0; i < games.size(); i++) {
            shown += listed(games[i]) ? 1 : 0;
        }
        if (games.size() > 0 && shown == 0) {
            notice(tr("gui/games/no_games"), tr("gui/games/hidden_games"),
                   color::text(), button(tr("gui/games/open_settings"), Kind::Secondary, [] { goTo(Screen::Settings); }));
            return;
        }
        if (games.size() == 0) {
            if (t.running || !t.ran) {
                notice(tr("gui/games/reading_games"), "", color::text2());
            } else {
                notice(tr("gui/games/no_games"), tr("gui/games/no_profiles"),
                       color::text());
            }
            return;
        }
        // Two groups, each under its heading: the games that play well at
        // the console's own clocks, then those that need it overclocked
        // (the profile's overclocking = required, protocol 1.13).
        // An older engine does not say it: one list, no headings.
        bool groups = protocolMinor() >= 13;
        for (int group = 0; group < 2; group++) {
            bool any = false;
            for (size_t i = 0; i < games.size(); i++) {
                any = any || (listed(games[i]) &&
                              (!groups || games[i]["overclocking"].truthy() == (group == 1)));
            }
            if (!any || (!groups && group == 1)) {
                continue;
            }
            if (groups) {
                auto head = heading(group == 0 ? tr("gui/games/standard_clocks") : tr("gui/games/needs_overclock"));
                head->setMarginBottom(gap::m);
                head->setMarginTop(rows.empty() ? 0 : gap::xl);
                body->addView(head);
            }
            auto list = panel();
            list->setPadding(gap::xs + 2, gap::xs + 2, gap::xs + 2, gap::xs + 2);
            bool firstRow = true;
            for (size_t i = 0; i < games.size(); i++) {
                const json::Value& g = games[i];
                std::string folder   = g["folder"].str();
                if (!listed(g) || g["overclocking"].truthy() != (group == 1)) {
                    continue;
                }
                if (!firstRow) {
                    auto d = divider();
                    d->setMarginLeft(gap::l);
                    d->setMarginRight(gap::l);
                    list->addView(d);
                }
                auto r = new Row([this, folder] { showGame(folder); });
                r->setPadding(gap::m, gap::l - 2, gap::m, gap::m);
                GameRow gr;
                gr.folder = folder;
                gr.row    = r;
                // The home-screen icon chosen for the title, over a plain tile
                // while there is none.
                auto tile = new brls::Box(brls::Axis::ROW);
                tile->setWidth(48);
                tile->setHeight(48);
                tile->setShrink(0);
                tile->setJustifyContent(brls::JustifyContent::CENTER);
                tile->setAlignItems(brls::AlignItems::CENTER);
                tile->setBackgroundColor(color::field());
                tile->setCornerRadius(CONTROL_RADIUS);
                tile->addView(new Icon(glyph::GAMES, 24, color::text3()));
                gr.icon = new brls::Image();
                gr.icon->setPositionType(brls::PositionType::ABSOLUTE);
                gr.icon->setPositionTop(0);
                gr.icon->setPositionLeft(0);
                gr.icon->setWidth(48);
                gr.icon->setHeight(48);
                gr.icon->setCornerRadius(CONTROL_RADIUS);
                gr.icon->setVisibility(brls::Visibility::INVISIBLE);
                tile->addView(gr.icon);
                r->addView(tile);
                auto texts = vbox();
                texts->setGrow(1);
                texts->setShrink(1);
                texts->setMinWidth(0);
                texts->setMarginLeft(gap::l);
                firstRow = false;
                auto nameRow = hbox();
                nameRow->setAlignItems(brls::AlignItems::CENTER);
                nameRow->addView(text(displayName(g["name"].str(folder)), size::lead, color::text(), Face::SemiBold));
                if (g["experimental"].truthy()) {
                    auto tag = text(tr("gui/games/experimental"), size::body, color::warn());
                    tag->setMarginLeft(gap::m);
                    nameRow->addView(tag);
                }
                texts->addView(nameRow);
                // The second line has its height before the game's state is
                // read, so the rows never grow.
                std::string err = tidy(g["error"].str());
                gr.sub          = caption(err.empty() ? " " : err);
                gr.sub->setTextColor(color::text3());
                gr.sub->setSingleLine(true);
                gr.sub->setMarginTop(2);
                texts->addView(gr.sub);
                r->addView(texts);
                // The steps, then the state, each in a box of its own width:
                // nothing in the row moves when they fill.
                gr.track = new StepTrack();
                gr.track->setWidth(6 * (StepTrack::BAR + StepTrack::GAP));
                gr.track->setHeight(LINE_HEIGHT);
                gr.track->setShrink(0);
                gr.track->setMarginLeft(gap::xl);
                r->addView(gr.track);
                auto state = hbox();
                state->setWidth(150);
                state->setShrink(0);
                state->setMarginLeft(gap::l);
                gr.dot = new Dot();
                gr.dot->setVisibility(brls::Visibility::INVISIBLE);
                state->addView(gr.dot);
                gr.status = text(" ", size::body, color::text2());
                gr.status->setMarginLeft(gap::s);
                gr.status->setSingleLine(true);
                gr.status->setShrink(1);
                state->addView(gr.status);
                r->addView(state);
                auto chev = new Icon(glyph::CHEVRON, 20, color::text3());
                chev->setMarginLeft(gap::m);
                r->addView(chev);
                list->addView(r);
                rows.push_back(gr);
            }
            body->addView(list);
        }
    }

    // --- one game -----------------------------------------------------

    std::string currentStep(const json::Value& st)
    {
        std::string n = st["next"].str();
        // The movie pack (after the shader pack, protocol 1.13) is not one
        // of the engine's steps: it is next when the engine's next step
        // comes after it, as the list counts it.
        if (protocolMinor() >= 13 && st.has("movies") && !moviesDone(st)) {
            if (n.empty()) {
                return st["steps"].size() ? "movies" : n;
            }
            bool afterShaders = false;
            for (size_t i = 0; i < st["steps"].size(); i++) {
                std::string id = st["steps"][i]["id"].str();
                if (id == n) {
                    return afterShaders ? "movies" : n;
                }
                afterShaders = afterShaders || id == "shaders";
            }
        }
        return n.empty() && st["steps"].size() ? "copy" : n;
    }

    // The modules step shows the copy while the game has never run.
    bool copyInModules(const json::Value& st)
    {
        const std::string& from = copyFroms()[open];
        if (!from.empty()) {
            return from == "modules";
        }
        return findStep(st, "modules") && !stepDone(st, "modules");
    }

    void fillGame()
    {
        const Task& t = task("state:" + open);
        enable(refresh, !t.running);
        const json::Value& st = t.result;
        showIf(removeGame, protocolMinor() >= 12);
        enable(removeGame, st.has("remove") && !running("remove:" + open) &&
                               !running("remove-local:" + open));
        std::string ids;
        for (size_t i = 0; i < st["steps"].size(); i++) {
            ids += st["steps"][i]["id"].str() + ",";
        }
        if (st["steps"].size()) {
            ids += std::string(protocolMinor() >= 5 ? "movies," : "") +
                   (dlcStep(st) ? "dlc," : "");
        }
        if (t.ran && !t.ok) {
            ids = "!";
        }
        if (ids != stepsFor) {
            buildGame(t, st);
            stepsFor = ids;
        }
        if (st.has("game")) {
            title->setText(displayName(st["game"]["name"].str(open)));
            std::string ver = version(st["game"]);
            meta->setText((ver.empty() ? "" : ver + "      ") + trf("gui/games/profile", open));
        }
        fillWarnings(st);
        std::string now = currentStep(st);
        for (auto& s : steps) {
            fillStep(s, st, s.id == now);
        }
    }

    // The game's missing packs, above its steps: needed, though nothing
    // stops a copy without them.
    static std::string movieStatus(const json::Value& st)
    {
        const auto& mv = st["movies"];
        std::string status = mv["status"].str();
        int wanted = (int)mv["wanted"].num();
        int missing = (int)mv["missing"].num();
        if (status == "missing") {
            return trf("gui/games/movie_missing", wanted);
        }
        if (status == "incomplete") {
            return missing ? trf("gui/games/movie_incomplete", missing, wanted)
                           : tr("gui/games/movie_settings");
        }
        if (status == "no_file") {
            return trf("gui/games/movie_file", st["game"]["local"]["movie_pack"].str());
        }
        if (status == "complete") {
            return trf("gui/games/movie_complete", wanted);
        }
        return tr("gui/games/movie_unneeded");
    }

    void fillWarnings(const json::Value& st)
    {
        if (!warnBox) {
            return;
        }
        const json::Value& w = st["warnings"];
        std::string key;
        for (size_t i = 0; i < w.size(); i++) {
            key += w[i]["text"].str() + "\n";
        }
        if (key == warnKey) {
            return;
        }
        warnKey = key;
        clear(warnBox);
        if (w.size() == 0) {
            warnBox->setMarginBottom(0);
            return;
        }
        auto p = panel();
        p->setPadding(gap::l, gap::l, gap::l, gap::l);
        p->setBorderColor(color::warn());
        for (size_t i = 0; i < w.size(); i++) {
            auto r = hbox();
            r->setAlignItems(brls::AlignItems::FLEX_START);
            if (i) {
                r->setMarginTop(gap::s);
            }
            auto ic = new Icon(glyph::WARN, 18, color::warn());
            ic->setMarginRight(gap::m);
            r->addView(ic);
            auto t = o2n::desk::body(w[i]["id"].str() == "movies" ? movieStatus(st)
                                                                  : tr("gui/games/shader_warning"));
            t->setGrow(1);
            t->setShrink(1);
            r->addView(t);
            p->addView(r);
        }
        warnBox->addView(p);
        warnBox->setMarginBottom(gap::l);
    }

    static const std::vector<std::string>& movieSizes()
    {
        // At most 1280x720 (scripts/o2n_profile.py MOVIE_MAX).
        static const std::vector<std::string> ids = { "1280x720", "960x540", "640x360" };
        return ids;
    }

    // The movie pack step: the game's movies above the selected limits, re-encoded. The engine checks a pack against the dump
    // (movies-check, protocol 1.13): it runs here by itself once for each
    // pack and dump while the state does not know yet. `t` is the step's
    // task, the re-encode. Above the buttons (`state`): why the button
    // waits, the check, what it found; under them (the status line):
    // progress, then a stop. Returns whether it can run now.
    bool fillMovies(StepView& s, const json::Value& st, const Task& t, bool busy, bool stopped,
                    std::string& state, NVGcolor& stateColor, std::string& showPath)
    {
        const json::Value& local = st["game"]["local"];
        std::string pack = local["movie_pack"].str();
        std::string size = shownChoice(open, "movie_size", local["movie_size"].str());
        std::string fps  = shownChoice(open, "movie_fps", local["movie_fps"].str());
        size             = size.empty() ? "1280x720" : size;
        fps              = fps.empty() ? "30" : fps;
        if (movieSize) {
            int at = -1; // a size typed into local.ini by hand: none lit
            for (size_t i = 0; i < movieSizes().size(); i++) {
                at = movieSizes()[i] == size ? (int)i : at;
            }
            movieSize->setChosen(at);
            movieFps->setChosen(fps == "30" ? 0 : fps == "original" ? 1 : -1);
        }
        const json::Value* mods = findStep(st, "modules");
        std::string ffmpeg;
        const json::Value& checks = task("doctor").result["checks"];
        for (size_t i = 0; i < checks.size(); i++) {
            if (checks[i]["id"].str() == "ffmpeg") {
                ffmpeg = checks[i]["status"].str();
            }
        }
        // Why the button waits, if it does.
        std::string why = !stepDone(st, "dump")                     ? tr("gui/games/needs_dump")
                          : mods && (*mods)["status"].str() != "done" ? tr("gui/games/needs_modules")
                          : !ffmpeg.empty() && ffmpeg != "ok"         ? tr("gui/games/needs_ffmpeg")
                                                                      : "";
        const json::Value& mv = st["movies"];
        std::string status    = mv["status"].str();
        std::string check     = "movies-check:" + open;
        const Task& ct        = task(check);
        // The check, once for each pack and dump the state does not know.
        if (why.empty() && !busy) {
            checkMoviesFor(open, st);
        }
        // After a stop the next run keeps the movies already done: it goes
        // on where it stopped.
        // A run the app was closed on (or that stopped earlier) says so in
        // the state: "unfinished".
        bool unfinished = mv.has("unfinished") ? mv["unfinished"].truthy() : stopped;
        s.buttons[0]->setLabel(unfinished               ? tr("gui/games/continue")
                               : pack.empty()           ? tr("gui/setup/movies_group")
                                                        : tr("gui/games/encode_again"));
        enable(s.buttons[0], !busy && why.empty() && !running(check));
        if (!pack.empty()) {
            showPath = dirName(pack);
        }
        std::string packLine;
        if (!pack.empty()) {
            packLine = homeShort(pack);
            const json::Value& made = st["game"]["movie_pack_made"];
            if (made.has("size")) {
                std::string rate = made["fps"].str();
                packLine = trf("gui/games/movie_pack_info", packLine, made["size"].str(),
                               rate == "original" ? tr("gui/games/original_fps")
                                                  : trf("gui/games/fps", rate));
            }
        }
        // The status line: progress, then the result. A failure says it
        // under it; a stop without a pack says tr("gui/console/stopped").
        stateColor = color::text2();
        bool own  = &t == &task(s.task); // the re-encode's result
        if (busy) {
        } else if (!why.empty()) {
            state = why; // why the button waits, before an old stop
        } else if (running(check)) {
            state = tr("gui/games/checking_movies");
        } else if (stopped && status != "missing" && status != "incomplete") {
            state = packLine; // with a pack, its line says what stays
        } else if (status == "unknown" && ct.ran && !ct.ok) {
            state      = trf("gui/games/check_failed", tidy(sentence(errorText(ct))));
            stateColor = color::bad();
        } else if (status == "missing" || status == "incomplete") {
            state = movieStatus(st);
            stateColor = color::warn();
        } else if (status == "no_file") {
            state      = movieStatus(st);
            stateColor = color::bad();
        } else if (status == "not_needed" || status == "complete") {
            state = movieStatus(st);
            if (!packLine.empty()) {
                appendSentence(state, packLine);
            }
        } else if (own && t.ran && t.ok && t.result["count"].num() == 0 &&
                   t.result.has("movies") && t.result["movies"].num() == 0) {
            state = tr("gui/games/no_movies");
        } else if (own && t.ran && t.ok && t.result["count"].num() == 0) {
            std::string rs = t.result.has("size") ? t.result["size"].str() : size;
            std::string rf = t.result.has("fps") ? t.result["fps"].str() : fps;
            state = rf == "original" ? trf("gui/games/no_big_movie", rs)
                                    : trf("gui/games/no_movie_to_encode", rs, rf);
        } else {
            state = packLine;
        }
        return why.empty();
    }

    static const std::vector<std::string>& clockIds()
    {
        static const std::vector<std::string> ids = { "", "memory_1600", "system" };
        return ids;
    }

    // The DLC step: after the dump, for every game (state "dlc", protocol
    // 1.14).
    static bool dlcStep(const json::Value& st)
    {
        return protocolMinor() >= 14 && st.has("dlc");
    }

    // The DLC step: the folder of the DLC dumps, and a line for each DLC
    // found in it: a tick box with its size and files for one that can be
    // copied (ticked unless local.ini's dlc_off names it), why not for the
    // others. The choices wait while the game's work reads the dump, as the
    // dump's version row does.
    void fillDlc(StepView& s, const json::Value& st, bool& done, std::string& detail,
                 std::string& note, NVGcolor& noteColor, std::string& showPath,
                 std::string& waits)
    {
        const json::Value& d     = st["dlc"];
        const json::Value& items = d["items"];
        std::string status       = d["status"].str();
        std::string root         = d["root"].str();
        bool held                = dumpInUse(open);
        if (s.field.field) {
            std::string chosen = shownChoice(open, "dlc", d["chosen"].str());
            s.field.field->setText(chosen.empty() ? root : chosen);
            s.field.field->setEnabled(!held);
            enable(s.field.browse, !held);
        }
        std::string key;
        for (size_t i = 0; i < items.size(); i++) {
            key += items[i]["id"].str() + " " + items[i]["kind"].str() + " " +
                   items[i]["why"].str() + " " + std::to_string(items[i]["bytes"].num()) + " " +
                   std::to_string(items[i]["files"].num()) + "\n";
        }
        if (key != s.dlcFor) {
            s.dlcFor = key;
            clear(s.dlcList);
            s.dlcLines.clear();
            std::string folder = open;
            for (size_t i = 0; i < items.size(); i++) {
                const json::Value& it = items[i];
                StepView::DlcLine l;
                l.id         = it["id"].str();
                // The game's own, with data or only unlocking content inside
                // the game: copied when ticked.
                bool content = it["kind"].str() != "refused";
                // The game's own by index; one refused by its ID (another
                // game's index says nothing).
                std::string label = "DLC " + (it["kind"].str() == "refused"
                                                  ? upperId(l.id)
                                                  : std::to_string((long long)it["index"].num()));
                auto row = hbox();
                row->setAlignItems(brls::AlignItems::CENTER);
                row->setMinHeight(CONTROL_HEIGHT);
                if (content) {
                    std::string id = l.id;
                    l.check        = new Check(label, it["on"].truthy(),
                                               [folder, id](bool on) { turnDlc(folder, id, on); });
                    row->addView(l.check);
                } else {
                    // No tick box: the label where a tick box's label is.
                    auto t = text(label, size::body, color::text3());
                    t->setMarginLeft(CHECK_INDENT);
                    row->addView(t);
                }
                auto room = new brls::Box();
                room->setGrow(1);
                row->addView(room);
                long long files = (long long)it["files"].num();
                std::string say = content ? sizeText(it["bytes"].num()) + ", " +
                                                std::to_string(files) + (files == 1 ? " file" : " files")
                                          : it["why"].str();
                auto state = text(say, 13, color::text3());
                state->setMarginLeft(gap::l);
                state->setShrink(1);
                row->addView(state);
                s.dlcList->addView(row);
                s.dlcLines.push_back(l);
            }
        }
        std::vector<std::string> off = dlcOff(open);
        // A connection test or a removal can take over a DLC turned on or
        // off on the console (local.ini's dlc_off): the boxes wait for it.
        bool ticksHeld = held || running("card") || running("remove:" + open);
        int content = 0, ticked = 0;
        for (auto& l : s.dlcLines) {
            if (l.check) {
                bool on = std::find(off.begin(), off.end(), l.id) == off.end();
                content++;
                ticked += on ? 1 : 0;
                l.check->setChecked(on);
                l.check->setEnabled(!ticksHeld);
            }
        }
        showIf(s.dlcList, items.size() > 0);
        // Ticked while there is a DLC to copy.
        done = ticked > 0;
        if (status == "missing") {
            note      = "This folder is not there. If it is on another drive, connect it, then "
                        "Refresh.";
            noteColor = color::warn();
        } else if (status != "found" && d["packages"].num() > 0) {
            // NSP files where DLC folders were looked for.
            detail = "No dumped DLC in this folder. NSP files are not read.";
        } else if (status != "found") {
            detail = !root.empty()                              ? "No DLC in this folder."
                     : st["game"]["local"]["exefs"].str().empty() ? "No DLC chosen."
                                                                  : "No DLC in your dump's folder.";
        } else {
            if (content > 0) {
                detail = "Ticked DLC are copied with the game. The shader pack is built for all "
                         "of them, ticked or not.";
            }
            showPath = root;
        }
        if (held && content > 0) {
            waits = "Waits while the game's copy, modules fetch, shader build or movie "
                    "re-encode runs.";
        }
    }

    // The version choices are gone with the page body: a failed state read
    // rebuilds it without them, and later fills must not reach the freed
    // views.
    void forgetSections()
    {
        movieSize = movieFps = nullptr;
        clocks    = nullptr;
        versionBox = nullptr;
        versionRow = nullptr;
        versionKey.clear();
        warnBox = nullptr;
        warnKey.clear();
    }

    // The versions of a profile of several that the dump folder holds: one
    // choice each, the chosen dump's lit; choosing one makes its exefs the
    // dump. Hidden for fewer than two.
    void fillVersions(const json::Value& st, const std::string& exefs, bool busy)
    {
        if (!versionBox) {
            return;
        }
        const json::Value& ch = st["dump_choices"];
        std::vector<std::string> labels, paths;
        std::string key;
        for (size_t i = 0; i < ch.size(); i++) {
            long long v = (long long)ch[i]["version"].num();
            labels.push_back(versionLabel(st["game"], v));
            paths.push_back(ch[i]["exefs"].str());
            key += paths.back() + "\n";
        }
        if (labels.size() < 2) {
            versionBox->setVisibility(brls::Visibility::GONE);
            return;
        }
        if (key != versionKey || !versionRow) {
            clear(versionBox);
            std::string folder = open;
            versionRow = new Segmented(
                labels, -1, [folder, paths](int i) { setLocal(folder, "exefs", paths[i]); },
                Layout::Stacked);
            versionBox->addView(versionRow);
            versionKey = key;
        }
        // The one just chosen shows while it is saved and read again.
        std::string shown = shownChoice(open, "exefs", exefs);
        int at            = -1;
        for (size_t i = 0; i < paths.size(); i++) {
            if (paths[i] == shown) {
                at = (int)i;
            }
        }
        versionRow->setChosen(at);
        versionRow->setEnabled(!busy);
        versionBox->setVisibility(brls::Visibility::VISIBLE);
    }

    void buildGame(const Task& t, const json::Value& st)
    {
        steps.clear();
        forgetSections();
        clear(body);
        if (t.ran && !t.ok) {
            notice(tr("gui/games/state_failed"), errorText(t), color::bad());
            return;
        }
        if (!st["steps"].size()) {
            notice(tr("gui/games/reading_game"), "", color::text2());
            return;
        }
        // The steps on one line: the engine's, the DLC after the dump, the
        // movie pack after the shader pack, the copy last. The DLC has no
        // number: the numbers (and the list's count) are the steps every
        // game needs, the movie pack among them since protocol 1.13. An
        // older checkout's engine knows none of them.
        warnBox = vbox();
        body->addView(warnBox);
        auto p = new StepsPanel();
        p->setBackgroundColor(color::panel());
        p->setBorderColor(color::line());
        p->setBorderThickness(1);
        p->setCornerRadius(RADIUS);
        p->setPadding(gap::s, gap::s, gap::s, gap::s);
        std::vector<std::pair<std::string, std::string>> order; // id, name
        bool moviesStep = protocolMinor() >= 5;
        bool clocksStep = true;
        for (size_t i = 0; i < st["steps"].size(); i++) {
            std::string id = st["steps"][i]["id"].str();
            if (id == "nsp" && clocksStep) {
                order.push_back({ "clocks", tr("gui/games/clocks") });
                clocksStep = false;
            }
            order.push_back({ id, stepName(id, st["steps"][i]["title"].str()) });
            if (id == "dump" && dlcStep(st)) {
                order.push_back({ "dlc", stepName("dlc", "") });
            }
            if (id == "shaders" && moviesStep) {
                order.push_back({ "movies", tr("gui/games/movies") });
                moviesStep = false;
            }
        }
        if (clocksStep) {
            order.push_back({ "clocks", tr("gui/games/clocks") });
        }
        if (moviesStep) {
            order.push_back({ "movies", tr("gui/games/movies") });
        }
        if (protocolMinor() >= 14) {
            order.push_back({ "assets", tr("gui/games/assets") });
        }
        order.push_back({ "copy", stepName("copy", "") });
        int n = 0;
        for (const auto& o : order) {
            // The movie pack is needed as the shader pack is (protocol
            // 1.13): numbered.
            bool numbered = o.first != "dlc" && o.first != "assets" && o.first != "clocks" && (o.first != "movies" || protocolMinor() >= 13);
            addStep(p, numbered ? ++n : 0, o.first, o.second);
        }
        body->addView(p);
    }

    Button* addButton(StepView& s, const std::string& label, Kind kind, std::function<void()> f)
    {
        auto b = button(label, kind, f);
        s.buttonRow->add(b);
        s.buttons.push_back(b);
        return b;
    }

    // Stops the task a step shows (`stopKey`); the shader pack build runs
    // on its own, so the engine is asked to stop it.
    static std::function<void()> stopFor(std::shared_ptr<std::string> stopKey,
                                         const std::string& folder)
    {
        return [stopKey, folder] {
            if (stopKey->rfind("watch:", 0) == 0) {
                startTask("stop:" + folder, { "job-stop", folder });
            } else {
                stopTask(*stopKey);
            }
        };
    }

    void addStep(StepsPanel* p, int n, const std::string& id, const std::string& name)
    {
        StepView s;
        s.id = id;
        auto header = hbox();
        header->setHeight(48);
        header->setPadding(0, gap::m, 0, gap::s);
        s.marker = new StepMarker(n);
        header->addView(s.marker);
        p->markers.push_back(s.marker);
        s.title = text(name, size::lead, color::text(), Face::SemiBold);
        s.title->setMarginLeft(gap::m);
        s.title->setShrink(1);
        header->addView(s.title);
        p->addView(header);

        // Under the header: the step's content, beside the rail.
        auto stepBody = new brls::Box(brls::Axis::ROW);
        stepBody->setAlignItems(brls::AlignItems::STRETCH);
        auto railRoom = new brls::Box();
        railRoom->setWidth(24);
        railRoom->setMarginLeft(gap::s);
        railRoom->setShrink(0);
        stepBody->addView(railRoom);

        s.content = vbox();
        s.content->setGrow(1);
        s.content->setShrink(1);
        s.content->setMinWidth(0);
        s.content->setMarginLeft(gap::m);
        s.content->setPadding(0, gap::m, 0, 0);
        auto top = new brls::Box(brls::Axis::ROW);
        top->setAlignItems(brls::AlignItems::FLEX_START);
        s.detail = o2n::desk::body("");
        s.detail->setGrow(1);
        s.detail->setShrink(1);
        top->addView(s.detail);
        s.content->addView(top);
        if (id == "movies") {
            s.detail->setMinHeight(LINE_HEIGHT);
        }
        if (id == "movies" || id == "copy") {
            s.warnLine = o2n::desk::body("");
            s.warnLine->setTextColor(color::warn());
            s.content->addView(s.warnLine);
            showIf(s.warnLine, false);
        }
        if (id == "nsp") {
            // The home-screen icon as chosen, at the top right beside the
            // title and the text (out of the flow: the gap to the buttons
            // is the same as in the other steps).
            s.icon = new brls::Image();
            s.icon->setPositionType(brls::PositionType::ABSOLUTE);
            s.icon->setPositionTop(-40);
            s.icon->setPositionRight(gap::m);
            s.icon->setWidth(64);
            s.icon->setHeight(64);
            s.icon->setCornerRadius(CONTROL_RADIUS);
            s.icon->setVisibility(brls::Visibility::INVISIBLE);
            s.content->addView(s.icon);
            s.detail->setMarginRight(64 + gap::l);
            top->setMinHeight(LINE_HEIGHT + gap::xs);
        }

        std::string folder = open;
        if (id == "modules") {
            for (int i = 0; i < 3; i++) {
                s.lines.push_back(listLine(" "));
                s.content->addView(s.lines.back().box);
            }
            s.lines[0].button = button(tr("gui/games/copy"), Kind::Secondary, [this, folder] {
                const json::Value& st = task("state:" + folder).result;
                if (needsConnection(st)) {
                    goTo(Screen::Console);
                    return;
                }
                copyFroms()[folder] = "modules";
                if (copyState(st).known) {
                    copyChanged(folder);
                } else {
                    copyAll(folder); // an engine from before the copy record
                }
            });
            s.lines[2].button = button(tr("gui/games/fetch_modules"), Kind::Secondary, [folder] {
                startTask("pull:" + folder + ":modules", { "pull", folder, "modules" },
                          thenRefresh(folder));
            });
            for (int i : { 0, 2 }) {
                s.lines[i].button->setMarginLeft(gap::l);
                s.lines[i].box->addView(s.lines[i].button);
                s.lines[i].stop = button(tr("gui/setup/stop"), Kind::Danger, stopFor(s.stopKey, folder));
                s.lines[i].stop->setMarginLeft(gap::l);
                s.lines[i].stop->setVisibility(brls::Visibility::GONE);
                s.lines[i].box->addView(s.lines[i].stop);
            }
            // Every line as tall as a button, whether it has one or not.
            for (auto& l : s.lines) {
                l.box->setMinHeight(CONTROL_HEIGHT);
                l.box->setAlignItems(brls::AlignItems::CENTER);
                l.mark->setMarginTop(0);
            }
            s.lines[0].box->setMarginTop(gap::m);
        }
        if (id == "copy") {
            s.parts = vbox();
            s.parts->setMarginTop(gap::m);
            s.content->addView(s.parts);
        }
        if (id == "dump") {
            s.field = pathField(
                dumpFolders() ? tr("gui/games/dump_folder") : tr("gui/games/dump_exefs_field"),
                [this](std::function<void(const std::string&)> done) {
                    // Opens where the dump chosen now is.
                    const json::Value& game = task("state:" + open).result["game"];
                    std::string root        = game["dump_root"].str();
                    std::string at          = root.empty() ? game["local"]["exefs"].str() : root;
                    pickFolder(dumpFolders() ? tr("gui/games/dump_folder") : tr("gui/games/dump_exefs_picker"), at,
                               done);
                },
                [folder](const std::string& p) { pickedDump(folder, p); });
            s.field.box->setMarginTop(gap::m);
            s.content->addView(s.field.box);
            versionBox = hbox();
            versionBox->setAlignSelf(brls::AlignSelf::FLEX_START);
            versionBox->setMarginTop(gap::s);
            versionBox->setVisibility(brls::Visibility::GONE);
            s.content->addView(versionBox);
            s.task     = "set:" + folder + ":exefs";
            s.busyText = tr("gui/games/checking_dump");
        }
        if (id == "clocks") {
            // One choice per game, in local.ini; the copy takes it to the
            // console in the game's settings file.
            clocks = new Segmented({ tr("gui/games/retail_performance"), tr("gui/games/ram_1600"), tr("gui/games/system_default") },
                                   0, [folder](int i) {
                                       setLocal(folder, "handheld_clocks",
                                                i == 0 ? "retail" : clockIds()[i]);
                                   });
            clocks->setAlignSelf(brls::AlignSelf::FLEX_START);
            clocks->setMarginTop(gap::xs);
            s.content->addView(clocks);
            s.task = "set:" + folder + ":handheld_clocks";
        }
        if (id == "dlc") {
            // Where the DLC dumps are: local.ini dlc, else the dump
            // folder's dlc/ (the engine's choice, shown in the field).
            s.field = pathField(
                "The folder of your DLC dumps",
                [this](std::function<void(const std::string&)> done) {
                    const json::Value& st = task("state:" + open).result;
                    std::string at        = st["dlc"]["root"].str();
                    if (at.empty()) {
                        at = st["game"]["dump_root"].str();
                    }
                    pickFolder("The folder of your DLC dumps", at, done);
                },
                [folder](const std::string& p) { pickedLocal(folder, "dlc", p); });
            s.field.box->setMarginTop(gap::m);
            s.content->addView(s.field.box);
            s.dlcList = vbox();
            s.dlcList->setMarginTop(gap::s);
            s.content->addView(s.dlcList);
            s.task = "set:" + folder + ":dlc";
        }
        auto maxSize = std::make_shared<int>(512);
        if (id == "assets") {
            auto sizes = new Segmented({ "256", "512", "1024" }, 1, [maxSize](int i) {
                *maxSize = 256 << i;
            });
            sizes->setAlignSelf(brls::AlignSelf::FLEX_START);
            sizes->setMarginTop(gap::s);
            s.content->addView(sizes);
        }
        if (id == "movies" && protocolMinor() >= 6) {
            movieSize = new Segmented(movieSizes(), 0, [folder](int i) {
                setLocal(folder, "movie_size", movieSizes()[i]);
            });
            movieSize->setAlignSelf(brls::AlignSelf::FLEX_START);
            movieSize->setMarginTop(gap::xs);
            s.content->addView(movieSize);
            movieFps = new Segmented({ trf("gui/games/fps", 30), tr("gui/games/original_rate") }, 0, [folder](int i) {
                setLocal(folder, "movie_fps", i == 0 ? "30" : "original");
            });
            movieFps->setAlignSelf(brls::AlignSelf::FLEX_START);
            movieFps->setMarginTop(gap::s);
            s.content->addView(movieFps);
            if (protocolMinor() >= 14) {
                int chosen = 0;
                for (size_t i = 0; i < movieEncoders().size(); ++i) {
                    if (movieEncoders()[i] == settings().movieEncoder) {
                        chosen = (int)i;
                    }
                }
                auto caption = o2n::desk::body(tr("gui/games/movie_encoder"));
                caption->setMarginTop(gap::s);
                s.content->addView(caption);
                auto encoder = new Segmented({ tr("gui/games/encoder_auto"), "NVENC", "QSV", "AMF", "CPU" },
                                             chosen, [](int i) {
                    settings().movieEncoder = movieEncoders()[i];
                    saveSettings();
                });
                encoder->setAlignSelf(brls::AlignSelf::FLEX_START);
                encoder->setMarginTop(gap::xs);
                s.content->addView(encoder);
            }
        }
        // The buttons on one grid (all one width): first a slot for the
        // main action, which Open Setup (Open Console) takes while the step
        // needs setup and Stop while its task runs; then the other actions,
        // the optional ones last. The row keeps the room of its cells, so
        // nothing below moves when a button shows or hides.
        bool nups   = id == "dump" && protocolMinor() >= 7;
        int cells   = id == "nsp" || id == "shaders" ? 4
                      : id == "dump"                 ? (nups ? 3 : 1)
                      : id == "dlc"                  ? 1
                                                     : 2;
        s.buttonRow = new ButtonRow(cells);
        s.buttonRow->setMarginTop(gap::m);
        s.stop = button(tr("gui/setup/stop"), Kind::Danger, stopFor(s.stopKey, folder));
        s.stop->setVisibility(brls::Visibility::GONE);
        s.buttonRow->add(s.stop);
        bool console = id == "copy";
        s.setup = button(console ? tr("gui/setup/open_console") : tr("gui/console/open_setup"), Kind::Secondary,
                         [console] { goTo(console ? Screen::Console : Screen::Setup); });
        s.buttonRow->add(s.setup);
        if (id == "nsp") {
            addButton(s, tr("gui/games/build_title"), Kind::Primary, [folder] {
                startTask("nsp:" + folder, { "build-nsp", folder }, thenRefresh(folder));
            });
            addButton(s, tr("gui/games/choose_icon"), Kind::Secondary, [this, folder] {
                // Opens where the icon chosen now is; for one the app made,
                // at the dump's folder (where a dump's own icon often is).
                const json::Value& game = task("state:" + open).result["game"];
                std::string at          = game["local"]["icon"].str();
                if (at.empty() || at.rfind(iconDir(), 0) == 0) {
                    at = game["dump_root"].str();
                    if (at.empty()) {
                        at = game["local"]["exefs"].str();
                    }
                }
                pickFile(tr("gui/games/icon_picker"), at,
                         { tr("gui/games/picture"), "*.jpg *.jpeg *.png *.bmp *.gif *.psd *.JPG *.JPEG *.PNG *.BMP "
                                      "*.GIF *.PSD" },
                         [folder](const std::string& p) { pickedIcon(folder, p); });
            });
            s.remove = button(tr("gui/games/remove_icon"), Kind::Secondary,
                              [folder] { setLocal(folder, "icon", ""); });
            s.buttonRow->add(s.remove);
            s.task     = "nsp:" + folder;
            s.busyText = tr("gui/games/building_title");
        } else if (nups) {
            addButton(s, tr("gui/games/extract_nup"), Kind::Secondary, [this, folder] {
                // Where the last NUP was, else next to the dump.
                const std::string& last = lastNups()[folder].nup;
                std::string at = dirName(last.empty()
                                             ? task("state:" + open).result["game"]["local"]["exefs"].str()
                                             : last);
                pickFile(tr("gui/games/nup_picker"), at, { tr("gui/games/nup_file"), "*.nup" },
                         [folder](const std::string& p) {
                             if (!p.empty()) {
                                 extractNup(folder, p, "");
                             }
                         });
            });
            // After a stop it goes on; after a failure another folder may
            // help (no room, one there, or one that cannot be written).
            addButton(s, tr("gui/games/extract_to"), Kind::Secondary, [folder] {
                NupRun last = lastNups()[folder];
                if (last.nup.empty()) {
                    return;
                }
                if (nupStopped(folder)) {
                    extractNup(folder, last.nup, last.parent);
                    return;
                }
                pickFolder(tr("gui/games/extract_folder"), dirName(last.nup), [folder, last](const std::string& p) {
                    if (!p.empty()) {
                        extractNup(folder, last.nup, p);
                    }
                });
            });
        } else if (id == "modules") {
            addButton(s, tr("gui/games/fetch_again"), Kind::Secondary, [folder] {
                startTask("pull:" + folder + ":modules", { "pull", folder, "modules" },
                          thenRefresh(folder));
            });
            s.task     = "pull:" + folder + ":modules";
            s.busyText = tr("gui/games/fetching_modules");
        } else if (id == "shaders") {
            addButton(s, tr("gui/games/build_pack"), Kind::Primary, [folder] { buildShaders(folder); });
            addButton(s, tr("gui/games/choose_pack"), Kind::Secondary, [this, folder] {
                const json::Value& st = task("state:" + open).result;
                std::string at        = st["game"]["local"]["shader_pack"].str();
                pickFile(tr("gui/games/pack_picker"), at.empty() ? st["work"].str() : at,
                         { tr("gui/games/shaders"), "*.pack" },
                         [folder](const std::string& p) { pickedLocal(folder, "shader_pack", p); });
            });
            // Where the pack is built: a roomy drive.
            s.work = button(tr("gui/games/work_folder"), Kind::Secondary, [folder] {
                std::string at = settings().work.empty()
                                     ? dirName(task("state:" + folder).result["work"].str())
                                     : settings().work;
                pickFolder(tr("gui/setup/work_folder"), at, [folder](const std::string& p) {
                    if (!p.empty()) {
                        settings().work = p;
                        saveSettings();
                        refreshDoctor();
                        refreshGame(folder);
                    }
                });
            });
            s.buttonRow->add(s.work);
            s.task     = "watch:" + folder;
            s.busyText = tr("gui/games/building");
        } else if (id == "movies") {
            addButton(s, tr("gui/setup/movies_group"), Kind::Secondary, [folder] {
                std::vector<std::string> args = { "movies", folder };
                if (protocolMinor() >= 14) {
                    args.insert(args.end(), { "--hwaccel", settings().movieEncoder });
                }
                startTask("movies:" + folder, args, thenRefresh(folder));
            });
            s.task = "movies:" + folder;
        } else if (id == "assets") {
            addButton(s, tr("gui/games/audit_assets"), Kind::Secondary, [folder] { runAssets(folder); });
            addButton(s, tr("gui/games/slim_assets"), Kind::Secondary, [folder, maxSize] {
                runAssets(folder, *maxSize);
            });
            s.task = "assets:" + folder;
            s.busyText = tr("gui/games/assets_busy");
        } else if (id == "copy") {
            addButton(s, tr("gui/games/copy_changes"), Kind::Primary, [this, folder] {
                copyFroms()[folder] = "copy";
                copyChanged(folder);
            });
            addButton(s, tr("gui/games/copy_all"), Kind::Secondary, [this, folder] {
                copyFroms()[folder] = "copy";
                copyAll(folder);
            });
            s.task     = "push:" + folder;
            s.busyText = tr("gui/games/copying_now");
        }
        auto showPath = s.showPath;
        s.show = button(id == "shaders" ? tr("gui/games/show_work") : tr("gui/console/show_folder"), Kind::Secondary,
                        [showPath] { openFolder(*showPath); });
        s.buttonRow->add(s.show);
        if (cells == 0) {
            s.buttonRow->setVisibility(brls::Visibility::GONE);
        }
        s.content->addView(s.buttonRow);
        // Progress, then the result: two lines that are always there (a
        // copy's note says what to do on the console, a pack's path is
        // long). They also part each step from the next by the same room.
        s.status = new StatusLine(2);
        s.status->setMarginTop(gap::s);
        s.content->addView(s.status);
        // A failure under it (it pushes only the steps below).
        s.error = new Problem();
        s.error->setMarginTop(gap::s);
        s.error->setMarginBottom(gap::l);
        s.content->addView(s.error);
        stepBody->addView(s.content);
        p->addView(stepBody);
        steps.push_back(s);
    }

    // The task a step shows: its own, or for copying whichever part runs.
    std::string stepTask(const StepView& s, const json::Value& st)
    {
        // A path chosen on this step (the icon, a pack) that was refused
        // shows until the step's own task ends again.
        // The step's own task, while it runs, comes first (its last end is
        // older than the refused path's).
        std::vector<std::string> paths;
        if (s.id == "nsp") {
            paths = { "icon" };
        } else if (s.id == "shaders") {
            paths = { "shader_pack" };
        } else if (s.id == "movies") {
            paths = { "movie_size", "movie_fps" };
        }
        bool choice = s.id == "movies";
        for (const auto& path : paths) {
            std::string set = "set:" + open + ":" + path;
            const Task& t   = task(set);
            bool refused    = t.ran && !t.ok && t.finished > task(s.task).finished;
            if (!running(s.task) &&
                (choice ? refused && !running(set) : running(set) || refused)) {
                return set;
            }
        }
        if (s.id == "shaders") {
            // Starting (a moment), then following the build; a refused
            // start shows until the next follow ends.
            std::string start = "shaders:" + open;
            const Task& t     = task(start);
            return running(start) || (t.ran && !t.ok && t.finished > task(s.task).finished)
                       ? start
                       : s.task;
        }
        if (s.id == "modules") {
            std::vector<std::string> keys = { s.task };
            if (copyInModules(st)) {
                for (const auto& k : copyKeys(open)) {
                    keys.push_back(k);
                }
            }
            return latest(keys);
        }
        if (s.id == "copy") {
            // A removal from the console shows here too.
            std::vector<std::string> keys = copyKeys(open);
            keys.push_back("remove:" + open);
            return latest(keys);
        }
        if (s.id == "dump") {
            return latest({ s.task, "nup:" + open });
        }
        if (s.id == "dlc") {
            return latest({ s.task, "set:" + open + ":dlc_off" });
        }
        return s.task;
    }

    static void showIf(brls::View* v, bool on)
    {
        v->setVisibility(on ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }

    // After a copy: what to do on the console.
    std::string copiedText(const std::string& key, const std::string& nsp)
    {
        const json::Value& r = task(key).result;
        if (r.has("pushed") && r["pushed"].size() == 0) {
            return tr("gui/games/nothing_to_copy");
        }
        // Copy everything ends with the game data or its DLC; the title
        // went with the game before.
        const json::Value& g = task(copyKeys(open)[1]).result;
        bool chain = key == copyKeys(open)[2] || key == copyKeys(open)[3];
        std::string s = tr("gui/console/copied");
        if (r["reinstall"].truthy() || (chain && g["reinstall"].truthy())) {
            bool first = r["first_title"].truthy() || (chain && g["first_title"].truthy());
            s += ' ' + (first ? trf("gui/games/install", nsp)
                              : trf("gui/games/reinstall", nsp));
        }
        if (r["icon_changed"].truthy() || (chain && g["icon_changed"].truthy())) {
            s += ' ' + tr("gui/games/icon_changed");
        }
        return s;
    }

    static std::string removedText(const Task& t)
    {
        if (t.result["removed"].size() == 0) {
            return tr("gui/remove/already_absent");
        }
        return t.result["title_note"].truthy() ? tr("gui/remove/card_uninstalled")
                                               : tr("gui/remove/card_removed");
    }

    void fillStep(StepView& s, const json::Value& st, bool isNow)
    {
        const json::Value* step = findStep(st, s.id);
        std::string key         = stepTask(s, st);
        const Task& t           = task(key);
        // The copy shows on the modules step while the game never ran (a
        // removal from the console on the copy step all the same).
        bool hidden = s.id == "copy" && copyInModules(st) && key.rfind("remove:", 0) != 0;
        // Saving a choice is no work to show: the choice shows at once.
        bool busy = t.running && !hidden && s.id != "dlc";
        // A stop asked for is no failure (the shader step says it stopped).
        bool stopped = t.ran && !t.ok && !busy && !hidden && t.code == "stopped";
        bool failed  = t.ran && !t.ok && !busy && !hidden && t.code != "job_stopped" && !stopped;
        std::string status = step ? (*step)["status"].str() : "";
        bool done = status == "done";
        bool blocked = status == "blocked";
        // A step done before whose tools are gone since (a keyset moved):
        // building it again waits, and says for what.
        bool rebuildBlocked = done && step && (*step)["needs"].size() > 0;
        bool card = cardBusy(); // one card task at a time
        std::string detail, note, showPath;
        NVGcolor noteColor   = color::ok();
        NVGcolor detailColor = color::text2();
        std::string waits;   // a passing wait, in the status line ("SD card busy.")
        std::string warning; // after the progress ("Little free space.")
        const json::Value& local = st["game"]["local"];
        std::string nsp = st["game"]["name"].str(open) + ".nsp";
        CopyState copy  = copyState(st);
        // A built title is enough for a copy (a new title or game.ini
        // needs no dump); the first start needs the dump as well.
        bool canCopy    = stepDone(st, "nsp");
        bool canStart   = canCopy && stepDone(st, "dump");
        bool noConsole  = needsConnection(st);
        // The page's one primary button: the step to do now (for a step
        // that needs setup first, going there).
        int primary = isNow && !done && !blocked ? 0 : -1;
        bool ready  = false; // the movie pack: can run now
        // Which of the step's buttons show, set once at the end (a change
        // lays the page out again; the first slot is shared, below).
        std::vector<bool> want(s.buttons.size(), true);

        if (s.id == "copy") {
            done    = copy.all;
            blocked = noConsole;
            primary = isNow && !done && !blocked ? 0 : -1;
            if (!copy.known) {
                detail = tr("gui/games/no_copy_history");
            } else if (!canCopy && !copy.any && !copy.sendable) {
                detail = tr("gui/games/after_title");
            } else if (!canCopy && copy.any) {
                // What changed can go; all of it waits (the dim button).
                detail = tr("gui/games/copy_all_needs_title");
            } else if (canCopy && !stepDone(st, "dump")) {
                detail = tr("gui/games/needs_dump_for_data");
            }
            std::string lack;
            for (size_t i = 0; i < st["warnings"].size(); i++) {
                std::string id = st["warnings"][i]["id"].str();
                std::string what = id == "shaders" ? tr("gui/games/shaders") : tr("gui/games/movies");
                lack = lack.empty() ? what : trf("gui/games/both_packs", lack, what);
            }
            if (!lack.empty()) {
                detail += std::string(detail.empty() ? "" : "\n") + trf("gui/games/pack_warning", lack);
            }
            if (noConsole) {
                detail += std::string(detail.empty() ? "" : "\n") + tr("gui/games/needs_connection");
            } else if (card && !busy) {
                waits = tr("gui/console/busy");
            }
            fillParts(s, st);
            // Another version on the console: the code and game.ini are
            // due (the engine counts them as changed).
            std::string runs = consoleRuns(st);
            s.warnLine->setText(runs);
            showIf(s.warnLine, !runs.empty());
            s.buttons[0]->setLabel(copy.any ? tr("gui/games/copy_changes") : tr("gui/games/copy"));
            // A new pack or game.ini can go without a title. With
            // everything copied it stays on: another SD card gets it all
            // (the engine finds out), the same one hears "Nothing to copy."
            enable(s.buttons[0], (canCopy || copy.sendable > 0 || copy.any) && copy.known &&
                                     !card && !noConsole);
            enable(s.buttons[1], canStart && !card && !noConsole); // all of it needs the dump
            want[0] = copy.known;
            want[1] = copy.any || !copy.known;
            if (!copy.known) {
                s.buttons[1]->setLabel(tr("gui/games/copy"));
                primary = isNow && !blocked ? 1 : -1;
            }
            if (t.ran && t.ok && !busy && !hidden) {
                note = key.rfind("remove:", 0) == 0 ? removedText(t) : copiedText(key, nsp);
            }
        } else if (s.id == "assets") {
            detail = tr("gui/games/assets_help");
            ready = stepDone(st, "dump") && !running("nup:" + open);
            enable(s.buttons[0], ready && !busy);
            enable(s.buttons[1], ready && !busy && !card);
            done = t.ran && t.ok && !busy;
            if (done && t.result.has("override")) {
                note = trf("gui/games/assets_saved", (long long)t.result["count"].num(),
                           (long long)t.result["max_size"].num(), t.result["saved_mib"].num());
            } else if (done) {
                note = trf("gui/games/assets_report", t.result["total_mib"].num(),
                           (long long)t.result["candidate_count"].num(),
                           (long long)t.result["protected_count"].num(), t.result["estimated_savings_mib"].num());
            }
        } else if (s.id == "clocks") {
            done          = true; // a choice is always in effect, the default too
            std::string v = shownChoice(open, "handheld_clocks", local["handheld_clocks"].str());
            if (clocks) {
                // A value typed into local.ini by hand (system): none lit.
                clocks->setChosen(v == "memory_1600" ? 1 : v == "system" ? 2 : 0);
            }
        } else if (s.id == "movies") {
            // Checked: all in the pack, or none needs it; an engine before
            // the check: a pack chosen.
            done  = st.has("movies") ? moviesDone(st) : !local["movie_pack"].str().empty();
            ready = fillMovies(s, st, t, busy, stopped, detail, detailColor, showPath);
            // The DLC's movies, which the pack does not hold.
            std::string dlcMovies = st["movies"]["dlc_text"].str();
            s.warnLine->setText(dlcMovies);
            showIf(s.warnLine, !dlcMovies.empty());
        } else if (s.id == "dlc") {
            fillDlc(s, st, done, detail, note, noteColor, showPath, waits);
        } else if (step) {
            detail = tidy(backendDetail((*step)["detail"].str()));
            if (s.id == "dump") {
                std::string exefs = local["exefs"].str();
                std::string root  = dumpFolders() ? st["game"]["dump_root"].str() : "";
                // An extraction's dump shows at once, before the state is read again.
                const Task& nt = task("nup:" + open);
                if (nt.ran && nt.ok && nt.finished > task("state:" + open).answered &&
                    nt.result.has("exefs")) {
                    exefs = nt.result["exefs"].str();
                    root  = dumpFolders() ? nt.result["root"].str() : "";
                }
                // A profile of several versions: the dump (and with it the
                // version) waits while the game's work reads it, so a copy
                // or a pack is all of one version and its step shows it.
                bool held = st["game"]["several_versions"].truthy() && dumpInUse(open);
                bool wait = busy || held;
                if (s.field.field) {
                    // The dump folder, or an exefs that is in none.
                    s.field.field->setText(root.empty() ? exefs : root);
                    s.field.field->setEnabled(!held);
                    enable(s.field.browse, !wait);
                }
                fillVersions(st, exefs, wait);
                if (done && root.empty()) {
                    detail   = tr("gui/games/dump_exefs_help");
                    showPath = dirName(exefs);
                } else if (done) {
                    // base/exefs or updates/<version>/exefs of the dump folder.
                    std::string ver = baseName(dirName(exefs));
                    bool digits = !ver.empty() && ver.find_first_not_of("0123456789") == std::string::npos;
                    detail = ver == "base" ? tr("gui/games/dump_base")
                             : digits && ver.size() <= 18
                                 ? trf("gui/games/dump_version", versionLabel(st["game"], std::stoll(ver)))
                                 : trf("gui/games/dump_update", ver);
                    showPath = root;
                }
                // Browse is the step's primary action; a NUP is the other way.
                primary = -1;
                if (s.buttons.size() >= 2) {
                    enable(s.buttons[0], !wait);
                    enable(s.buttons[1], !wait);
                    bool nup = key.rfind("nup:", 0) == 0;
                    const std::string& code = t.code;
                    bool known  = !lastNups()[open].nup.empty();
                    bool goOn   = nup && stopped && known;
                    s.buttons[1]->setLabel(goOn ? tr("gui/games/continue") : tr("gui/games/extract_to"));
                    want[1] = goOn || (nup && failed && known &&
                                       (code == "no_room" || code == "exists" ||
                                        code == "no_write" || code == "io"));
                    if (nup && t.ran && t.ok && !busy) {
                        note = tr("gui/games/extracted");
                    }
                }
            } else if (s.id == "nsp") {
                std::string icon = local["icon"].str();
                // Building Ounce2NX itself rewrites the runtime the title holds.
                bool building = task("build-app").running;
                enable(s.buttons[0], !busy && !blocked && !rebuildBlocked && !building); // no dump needed
                if (building) {
                    waits = tr("gui/games/wait_build_app");
                }
                enable(s.buttons[1], !busy); // an icon needs no tools
                s.buttons[0]->setLabel(done ? tr("gui/games/build_again") : tr("gui/games/build_title"));
                s.buttons[1]->setLabel(icon.empty() ? tr("gui/games/choose_icon") : tr("gui/games/change_icon"));
                showIf(s.remove, !icon.empty());
                enable(s.remove, !busy);
                if (done) {
                    showPath = dirName(st["nsp"].str());
                }
                showIcon(s, icon);
            } else if (s.id == "modules") {
                fillModules(s, st, isNow, done, busy, card, canStart, noConsole, copy, nsp,
                            busy && key.rfind("push:", 0) == 0);
                if (done) {
                    showPath = (*step)["detail"].str();
                }
                // While the game never ran, the actions are on the lines.
                primary = -1;
                want[0] = done;
                enable(s.buttons[0], !card && !noConsole);
                if (done && noConsole) {
                    detail += '\n' + tr("gui/games/needs_connection");
                }
                if (t.ran && t.ok && !busy && key == s.task) {
                    long long n = (long long)t.result["count"].num();
                    note = n == 1 ? trf("gui/games/fetched_one", n) : trf("gui/games/fetched_many", n);
                } else if (t.ran && t.ok && !busy) {
                    note = copiedText(key, nsp);
                }
            } else if (s.id == "shaders") {
                fillShaders(s, st, *step, done, blocked || rebuildBlocked, busy, detail, showPath,
                            waits, warning);
                if (primary == 0 && (*step)["waits"].size() > 0) {
                    primary = -1;
                }
            }
            if (blocked || rebuildBlocked) {
                std::string needs;
                for (size_t i = 0; i < (*step)["needs"].size(); i++) {
                    auto name = checkName((*step)["needs"][i].str());
                    needs = needs.empty() ? name : trf("gui/app/join_items", needs, name);
                }
                detail += '\n' + (rebuildBlocked ? trf("gui/games/rebuild_needs", needs)
                                                 : trf("gui/games/setup_needs", needs));
            }
        }

        s.marker->set(busy ? Mark::Busy : failed ? Mark::Problem : done ? Mark::Done
                      : isNow ? Mark::Now : Mark::Later);
        // The movie pack is lit once it can run.
        bool lit = done || isNow || ready;
        s.title->setTextColor(lit ? color::text() : color::text2());

        s.detail->setText(detail);
        s.detail->setTextColor(detailColor);
        // The movie pack's line is there from the start: the check's answer
        // does not move its buttons.
        showIf(s.detail, !detail.empty() || s.id == "movies");
        // A failure stays while the step runs again, until its result: the
        // steps below do not jump up and down.
        if (!busy) {
            s.error->set(failed ? &t : nullptr);
        }
        if (stopped && note.empty()) {
            note      = tr("gui/console/stopped");
            noteColor = color::text2();
        }
        if (s.id == "shaders" && busy) {
            // A stop the engine could not do (the build goes on).
            const Task& stp = task("stop:" + open);
            if (stp.ran && !stp.ok && !stp.running &&
                stp.finished > task("shaders:" + open).finished) {
                note      = errorText(stp);
                noteColor = color::bad();
            }
        }
        if (busy && note.empty()) {
            s.status->setProgress(progressFraction(t), progressText(t, s.busyText) + warning);
        } else if (note.empty() && !waits.empty()) {
            s.status->setText(waits, color::text2());
        } else {
            s.status->setText(note, noteColor);
        }

        for (size_t i = 0; i < s.buttons.size(); i++) {
            // While the step runs its buttons stay where they are, waiting.
            s.buttons[i]->setKind((int)i == primary ? Kind::Primary : Kind::Secondary);
            if (busy) {
                enable(s.buttons[i], false);
            }
        }
        s.setup->setKind(isNow && blocked ? Kind::Primary : Kind::Secondary);
        if (s.field.browse) {
            s.field.browse->setKind(isNow && !done ? Kind::Primary : Kind::Secondary);
        }
        *s.showPath = showPath;
        showIf(s.show, !showPath.empty());
        // Not while a pack build is starting: stopping the starter would
        // leave the build itself running.
        bool canStop = busy && (s.id != "dump" || key.rfind("nup:", 0) == 0) &&
                       key.rfind("set:", 0) != 0 && key.rfind("shaders:", 0) != 0;
        bool onLines = s.id == "modules" && !done; // the first start: Stop on its line
        // The first slot: Stop while the step's task runs, else Open Setup
        // while it needs setup, else the main action (one width: nothing
        // moves).
        bool stops = canStop && !onLines;
        showIf(s.stop, stops);
        showIf(s.setup, blocked && !stops);
        if ((blocked || stops) && !onLines) {
            for (size_t i = 0; i < want.size(); i++) {
                if (want[i]) {
                    want[i] = false;
                    break;
                }
            }
        }
        for (size_t i = 0; i < want.size(); i++) {
            showIf(s.buttons[i], want[i]);
        }
        if (onLines) {
            // The copy runs on the first line, the fetch on the third.
            for (int i : { 0, 2 }) {
                ListLine& l = s.lines[i];
                bool runs   = canStop && key.rfind(i == 0 ? "push:" : "pull:", 0) == 0;
                bool was    = l.stop->getVisibility() == brls::Visibility::VISIBLE;
                if (i == 2) {
                    showIf(l.button, !runs); // the first line's: fillModules
                }
                showIf(l.stop, runs);
                if (runs != was) {
                    (runs ? (Pressable*)l.stop : l.button)->hold(0.4);
                }
            }
        }
        // A button new in the first slot waits a moment for clicks.
        Pressable* first = nullptr;
        for (auto* v : s.buttonRow->getChildren()) {
            if (v->getVisibility() == brls::Visibility::VISIBLE) {
                first = dynamic_cast<Pressable*>(v);
                break;
            }
        }
        if (first && first != s.first) {
            if (s.first) {
                first->hold(0.4);
            }
            s.first = first;
        }
        // Focus on a button that went away goes to the one in its place
        // (Enter on Start: then Stop), not off the page with the next Tab.
        brls::View* focus = brls::Application::getCurrentFocus();
        auto refocus      = [focus](brls::View* gone, brls::View* to) {
            if (focus == gone && to && gone->getVisibility() == brls::Visibility::GONE &&
                to->getVisibility() == brls::Visibility::VISIBLE) {
                brls::Application::giveFocus(to);
            }
        };
        for (auto* v : s.buttonRow->getChildren()) {
            refocus(v, first);
        }
        if (s.lines.size() == 3) {
            for (int i : { 0, 2 }) {
                ListLine& l = s.lines[i];
                // After a copy the first line's button may stay hidden: then
                // the fetch on the third line is next.
                brls::View* back = l.button->getVisibility() == brls::Visibility::VISIBLE
                                       ? (brls::View*)l.button
                                       : (brls::View*)s.lines[2].button;
                refocus(l.button, onLines ? (brls::View*)l.stop : first);
                refocus(l.stop, onLines ? back : first);
            }
        }
        bool stopping = s.id == "shaders" && running("stop:" + open);
        enable(s.stop, !stopping);
        s.stop->setLabel(stopping ? tr("gui/games/stopping") : tr("gui/setup/stop"));
        // The row keeps its room (ButtonRow); not the modules step's while
        // its lines, with their own buttons, take the place.
        bool noRow = onLines || (s.id == "dlc" && showPath.empty());
        s.buttonRow->setVisibility(noRow ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
        *s.stopKey = key;
    }

    // The NSP step's icon preview, read again when the file changes.
    void showIcon(StepView& s, const std::string& path)
    {
        // Its place stays while there is none: the text beside it keeps
        // its width.
        loadIcon(s.icon, path, s.iconFor);
    }

    // The game's first start, for its modules: copy, run it on the console,
    // fetch what it saved.
    // copying: the copy runs (its Stop takes the copy button's place).
    void fillModules(StepView& s, const json::Value& st, bool isNow, bool done, bool busy,
                     bool card, bool canCopy, bool noConsole, const CopyState& copy,
                     const std::string& nsp, bool copying)
    {
        for (auto& l : s.lines) {
            showIf(l.box, !done);
        }
        if (done) {
            return;
        }
        ListLine& c = s.lines[0];
        ListLine& r = s.lines[1];
        ListLine& f = s.lines[2];
        bool copied = copy.known && copy.game;
        c.label->setText(tr("gui/games/copy_game"));
        r.label->setText(trf("gui/games/run_game", nsp));
        f.label->setText(tr("gui/games/get_saved_modules"));
        markLine(c, copied, isNow && !copied);
        markLine(r, false, isNow && copied);
        markLine(f, false, false);
        std::string cs = copied              ? tr("gui/games/copied")
                         : !canCopy          ? tr("gui/games/after_dump_title")
                         : noConsole         ? tr("gui/games/connect_first")
                         : copy.stale.size() ? tr("gui/games/changed")
                                             : "";
        lineState(c, cs, copied ? color::ok() : color::text3());
        c.button->setLabel(noConsole ? tr("gui/setup/open_console") : copied ? tr("gui/games/copy_again") : tr("gui/games/copy"));
        c.button->setKind(isNow && !copied && canCopy ? Kind::Primary : Kind::Secondary);
        enable(c.button, canCopy && (noConsole || (!card && !busy)));
        c.button->setVisibility(copying ? brls::Visibility::GONE
                                : !copied || copy.stale.size() > 0 || !copy.known
                                    ? brls::Visibility::VISIBLE
                                    : brls::Visibility::INVISIBLE);
        f.button->setKind(isNow && copied ? Kind::Primary : Kind::Secondary);
        enable(f.button, !card && !noConsole && !busy && stepDone(st, "dump"));
    }

    // passing: a wait for the status line; warning: said after the progress.
    void fillShaders(StepView& s, const json::Value& st, const json::Value& step, bool done,
                     bool blocked, bool busy, std::string& detail, std::string& showPath,
                     std::string& passing, std::string& warning)
    {
        int failedShaders = (int)step["failed"].num();
        const json::Value& job = st["job"];
        std::string js         = job["state"].str();
        const Task& watch      = task(s.task);
        std::string work       = tidy(st["work"].str());
        bool waits             = step["waits"].size() > 0;
        s.buttons[0]->setLabel(js == "stopped" || js == "failed" ? tr("gui/games/continue")
                               : done                           ? tr("gui/games/build_again")
                                                                : tr("gui/games/build_pack"));
        enable(s.buttons[0], !busy && !blocked && !waits);
        enable(s.buttons[1], !busy); // a ready pack needs no tools
        if (!js.empty()) {
            showPath = st["work"].str();
        }
        // The lines here stay while a build runs (it would move the steps
        // below); what is only true for a while goes to the status line.
        if (waits && !done) {
            detail += '\n' + tr("gui/games/needs_modules");
        }
        if (!busy && js == "stopped") {
            passing = tr("gui/console/stopped");
        } else if (!busy && js == "failed" && !watch.ran) {
            detail += '\n' + trf("gui/games/last_build_failed", tidy(job["error"].str()));
        }
        if (job["skipped"].num() > 0) {
            detail += '\n' + trf("gui/games/skipped_shaders", (long long)job["skipped"].num(), work);
        }
        // The work folder: the extraction and the build; the pack goes
        // there too, or into the output folder (Setup).
        std::string target = st["pack_target"].str();
        detail += '\n' + trf("gui/games/shader_work", work);
        std::string current = st["game"]["local"]["shader_pack"].str();
        if (!target.empty() && tidy(dirName(target)) != work && tidy(target) != tidy(current)) {
            detail += '\n' + trf("gui/games/shader_target", tidy(target));
        }
        enable(s.work, !busy);
        if (done && failedShaders > 0 && !busy) {
            bool one = failedShaders == 1;
            detail += '\n' + (one ? trf("gui/games/shader_failed_one", failedShaders, work)
                                      : trf("gui/games/shader_failed_many", failedShaders, work));
        }
        // Found when the build starts: said after its progress.
        const Task& start = task("shaders:" + open);
        if (start.ok && start.result["low_space"].truthy() && busy) {
            warning += ' ' + tr("gui/games/low_space");
        }
        if (start.ok && start.result["low_memory"].truthy() && busy) {
            warning += ' ' + tr("gui/games/low_memory");
        }
    }

    // The copy step's list: each part and whether the card has it as here.
    void fillParts(StepView& s, const json::Value& st)
    {
        const json::Value& parts = st["copy"]["parts"];
        std::string ids;
        for (size_t i = 0; i < parts.size(); i++) {
            ids += parts[i]["id"].str() + ",";
        }
        if (ids != s.partsFor) {
            s.partsFor = ids;
            clear(s.parts);
            s.partLines.clear();
            for (size_t i = 0; i < parts.size(); i++) {
                s.partLines.push_back(listLine(copyPartName(parts[i])));
                s.parts->addView(s.partLines.back().box);
            }
            if (!s.partLines.empty()) {
                s.partLines[0].box->setMarginTop(0); // the list's own gap is above it
            }
        }
        for (size_t i = 0; i < parts.size() && i < s.partLines.size(); i++) {
            ListLine& l      = s.partLines[i];
            std::string stat = parts[i]["status"].str();
            std::string id   = parts[i]["id"].str();
            std::string say;
            NVGcolor c = color::text3();
            if (stat == "copied") {
                say = trf("gui/games/copied_when", whenText(parts[i]["time"].num()));
                c    = color::ok();
                l.mark->setIcon(glyph::CHECK, color::ok());
            } else if (stat == "changed" || stat == "removed") {
                say = stat == "changed" ? tr("gui/games/changed") : tr("gui/games/removed");
                c    = color::warn();
                l.mark->setIcon(glyph::WARN, color::warn());
            } else {
                bool dumpSet = !st["game"]["local"]["exefs"].str().empty();
                say = stat == "never"   ? tr("gui/games/not_copied")
                       : id == "title"   ? tr("gui/games/not_built")
                       : id == "ini"     ? tr("gui/games/bad_profile")
                       : !dumpSet        ? tr("gui/games/dump_not_chosen")
                       : id == "dlc"     ? "DLC not found"
                       : dumpSet         ? tr("gui/games/dump_missing")
                                         : tr("gui/games/dump_not_chosen");
                l.mark->setIcon(glyph::TODO, color::text3());
            }
            l.label->setTextColor(stat == "missing" ? color::text2() : color::text());
            lineState(l, say, c);
        }
        showIf(s.parts, parts.size() > 0);
    }
};

// The name a NUP file suggests: its own name without .nup and bracketed
// parts ("Game [v65536].nup": "Game").
std::string nameForNup(const std::string& path)
{
    std::string n = baseName(path), out;
    if (n.size() > 4 && (n.compare(n.size() - 4, 4, ".nup") == 0 || n.compare(n.size() - 4, 4, ".NUP") == 0)) {
        n.resize(n.size() - 4);
    }
    int depth = 0;
    for (char c : n) {
        depth += c == '[' ? 1 : 0;
        if (!depth) {
            out += c;
        }
        depth -= c == ']' && depth ? 1 : 0;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out.empty() ? n : out;
}

// The name, then the engine makes the profile (new-game) and the game's page
// opens; a NUP is extracted there, on its dump step.
void addGame(const std::string& path, const std::string& guess, bool nup)
{
    ask(tr("gui/games/new_game"), tr("gui/games/game_name_prompt"), guess, tr("gui/games/add"), [path, nup](const std::string& name) {
        startTask("new-game", { "new-game", path, name }, [path, nup](const Task& t) {
            if (!t.ok) {
                alert(tr("gui/games/add_failed"), errorText(t));
                return;
            }
            std::string folder = t.result["folder"].str();
            g_shown            = folder;
            refreshGames();
            if (g_live) {
                g_live->openGame(folder);
            }
            if (nup) {
                GamesTab::extractNupFor(folder, path);
            }
        });
    });
}

// A game without a profile: from its dump folder or a NUP file.
void startNewGame()
{
    // Opens beside the dump folders chosen so far.
    std::string at;
    const json::Value& games = task("games").result["games"];
    for (size_t i = 0; i < games.size() && at.empty(); i++) {
        std::string root = task("state:" + games[i]["folder"].str()).result["game"]["dump_root"].str();
        at               = root.empty() ? "" : dirName(root);
    }
    auto folder = [at] {
        pickFolder(tr("gui/games/new_dump_picker"), at, [](const std::string& path) {
            if (!path.empty()) {
                addGame(path, nameFor(path), false);
            }
        });
    };
    if (protocolMinor() < 11) { // an engine without NUPs in new-game
        folder();
        return;
    }
    choose(
        tr("gui/games/new_game"), tr("gui/games/dump_location_prompt"), tr("gui/games/nup_choice"),
        [at] {
            pickFile(tr("gui/games/new_nup_picker"), at, { tr("gui/games/nup_file"), "*.nup" }, [](const std::string& path) {
                if (path.empty()) {
                    return;
                }
                // The name the NUP gives, else the file's.
                startTask("nup-info:new", { "nup-info", path }, [path](const Task& t) {
                    if (!t.ok) {
                        alert(tr("gui/games/add_failed"), errorText(t));
                        return;
                    }
                    std::string name = t.result["name"].str();
                    addGame(path, name.empty() ? nameForNup(path) : name, true);
                });
            });
        },
        tr("gui/games/folder_choice"), folder);
}
} // namespace

brls::View* makeGamesTab()
{
    return new GamesTab();
}

void gamesShowList()
{
    if (g_live) {
        g_live->showList();
    }
}

void gamesChanged()
{
    if (g_live) {
        g_live->listChanged();
    }
}

void gamesForget()
{
    g_shown.clear();
    gamesShowList();
}
} // namespace o2n::gui
