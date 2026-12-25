#include "i18n.hpp"
// Remove files: a game's files on the SD card, by part. Uninstall game, or
// Remove all for a packed game, whose game stays in its installed title:
// all of them. What may go and in which order is o2n/remove.h; this file
// only draws it. The deletes run off the UI thread.
#include <atomic>
#include <cstring>
#include <deque>
#include <memory>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

extern "C" {
#include "o2n/content.h"
#include "o2n/dlc.h"
#include "o2n/remove.h"
}

namespace o2n::ui
{
namespace
{
// A packed game: what an earlier install without the game's files left on
// the card. Everything those parts hold but modules/ and the warm list,
// which the runtime writes for a packed title too.
const uint32_t UNPACKED_PARTS = O2N_RM_BIT(O2N_RM_ROMFS) | O2N_RM_BIT(O2N_RM_OTHER) |
                                O2N_RM_BIT(O2N_RM_DLC) | O2N_RM_BIT(O2N_RM_CODE) |
                                O2N_RM_BIT(O2N_RM_PACK) | O2N_RM_BIT(O2N_RM_FIX) |
                                O2N_RM_BIT(O2N_RM_MOVIES);

// Takes modules/ and shaders-warm.txt of the game's folder out of a plan,
// each only when asked.
void keepRuntimeFiles(O2nRemovePlan& p, const std::string& dir, bool modules, bool warm)
{
    uint32_t n = 0;
    for (uint32_t k = 0; k < p.count; k++) {
        std::string path = p.t[k].path;
        if ((modules && path == dir + "/modules") || (warm && path == dir + "/shaders-warm.txt")) {
            continue;
        }
        p.t[n++] = p.t[k];
    }
    p.count = n;
}

std::string fileName(const std::string& path)
{
    size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Whether a plan holds this one file or folder of the game's, and nothing
// else.
bool only(const O2nRemovePlan& p, const char* name)
{
    for (uint32_t k = 0; k < p.count; k++) {
        if (fileName(p.t[k].path) != name) {
            return false;
        }
    }
    return p.count > 0;
}

// The file name of the game's title in install/, "" when not known.
std::string titleOf(const Game& g)
{
    if (!g.hasInfo) {
        return "";
    }
    char t[O2N_NAME_MAX];
    o2n_title_file_name(g.info->name, g.folder.c_str(), t, sizeof(t));
    return t;
}

// --- The deletes -------------------------------------------------------------

struct Job
{
    std::string folder, title;
    O2nRemovePlan plan;
    std::atomic<uint32_t> removed{0};
    std::atomic<bool> finished{false}; // set before the dialog closes
    bool ok = false;
    char err[O2N_PATH_MAX + 64] = "";
};

// The count, every 200 ms while the job runs (delays run on the UI thread,
// so the label is still there while `finished` is false).
void tick(std::shared_ptr<Job> job, brls::Label* count)
{
    brls::delay(200, [job, count] {
        if (job->finished) {
            return;
        }
        uint32_t n = job->removed;
        count->setText(std::to_string(n) + (n == 1 ? " file" : " files"));
        tick(job, count);
    });
}

// Runs the job with a dialog that counts the files, then `after` on the UI
// thread once the dialog has closed.
void runJob(std::shared_ptr<Job> job, std::function<void(Job&)> after)
{
    auto box = column();
    box->setAlignItems(brls::AlignItems::CENTER);
    box->addView(text(o2n::ui::tr("o2n/release/removing"), 24));
    auto count = text(o2n::ui::tr("o2n/release/0_files"), 18, color::secondary());
    count->setMarginTop(14);
    box->addView(count);
    auto d = workDialog(box, "", nullptr);
    // No input until the files are gone: a button could close the screens
    // under the dialog while the count still writes to it. Muted: borealis
    // plays its refusal sound each frame input is blocked.
    brls::Application::blockInputs(true);
    d->open();
    brls::async([job, d, after] {
        job->ok = o2n_remove_run(
                      root().c_str(), job->folder.c_str(), job->title.c_str(), &job->plan,
                      [](void* ctx, uint32_t n) {
                          auto j = static_cast<Job*>(ctx);
                          j->removed = n;
                      },
                      job.get(), job->err, sizeof(job->err)) == 0;
        job->finished = true;
        brls::sync([job, d, after] {
            brls::Application::unblockInputs();
            d->close([job, after] { after(*job); });
        });
    });
    tick(job, count);
}

// The job stopped at a file: its message is "<path>: <reason>".
void tellStopped(const Job& j)
{
    std::string err = j.err;
    size_t at = err.rfind(": ");
    alert(at == std::string::npos ? std::string(o2n::ui::tr("o2n/release/couldn_t_remove_everything"))
                                  : o2n::ui::tr("o2n/release/couldn_t_remove") + fileName(err.substr(0, at)) + " (" +
                                        err.substr(at + 2) + ")",
          o2n::ui::tr("o2n/release/check_the_sd_card_then_remove_again"));
}

// --- Remove files ------------------------------------------------------------

// One line of the page: a part, a parked version, a DLC, or a packed game's
// files from before it was packed.
struct Item
{
    enum Kind { Part, Version, Dlc, Unpacked } kind;
    uint64_t id; // the part (O2N_RM_*), the version's number or the DLC's ID
    std::string label;
    bool ticked = false;
};

// What the line's title does not say. A packed game has its code, data and
// shader pack in its title: on the card they are what the runtime wrote
// (named for that), or from before.
std::string itemHelp(const Item& i, bool packed, bool runtimeFile)
{
    if (runtimeFile) {
        return o2n::ui::tr("o2n/release/made_again_when_the_game_runs");
    }
    if (i.kind == Item::Unpacked) {
        return o2n::ui::tr("o2n/release/from_before_the_game_was_packed");
    }
    if (i.kind == Item::Version) {
        return o2n::ui::tr("o2n/release/not_in_use");
    }
    if (i.kind == Item::Dlc) {
        return "";
    }
    switch (i.id) {
    case O2N_RM_ROMFS:
    case O2N_RM_CODE:
    case O2N_RM_PACK:
        return packed ? o2n::ui::tr("o2n/release/from_before_the_game_was_packed") : o2n::ui::tr("o2n/release/needed_to_play");
    case O2N_RM_LOGS:
        return o2n::ui::tr("o2n/release/logs_and_glitch_captures");
    case O2N_RM_SETTINGS:
        return o2n::ui::tr("o2n/release/the_game_starts_with_its_defaults");
    case O2N_RM_TITLE:
        return o2n::ui::tr("o2n/release/the_file_to_install_not_the_installed_game");
    }
    return "";
}

// A parked version as the Game version row names it: "Version 2.0.1a", else
// "Update 131072" or "Base game".
std::string versionName(const O2nContent& c, uint32_t number)
{
    O2nContentVersion v = {};
    v.update = number != 0;
    v.number = number;
    for (uint32_t k = 0; k < c.count; k++) {
        if (c.v[k].parked && c.v[k].number == number && c.v[k].update == (number != 0)) {
            v = c.v[k];
            break;
        }
    }
    char t[96];
    o2n_content_short_label(&v, t, sizeof(t));
    return t;
}

class RemovePage : public Pane
{
  public:
    explicit RemovePage(int index) : folder(games()[index].folder)
    {
        std::string why;
        if (!list(games()[index], why)) {
            addResult(o2n::ui::tr("o2n/release/couldn_t_read_the_game_s_folder"), color::bad(), why);
            return;
        }
        if (items.empty()) {
            addResult(o2n::ui::tr("o2n/remove/nothing"), color::text());
            return;
        }
        group("");
        remove = new Row(o2n::ui::tr("o2n/remove/confirm_btn"), Row::Kind::Danger);
        remove->onPress([this] { ask(); });
        add(remove);
        count();
    }

  private:
    std::string folder;
    std::deque<Item> items; // a deque: presses keep references
    Row* remove = nullptr;

    // The lines are what the card holds. A plan for each part: the shader
    // pack's list holds the fix pack too, and the fix pack still gets its
    // own line. False when the card cannot be read, and why.
    bool list(const Game& g, std::string& why)
    {
        static O2nRemovePlan plan;
        static O2nContent onCard;
        O2nRemoveItems all;
        char err[256];
        std::string title = titleOf(g);
        if (g.packed && o2n_remove_plan(root().c_str(), folder.c_str(), title.c_str(),
                                        UNPACKED_PARTS, &plan, err, sizeof(err)) == 0) {
            keepRuntimeFiles(plan, g.dir(), true, true);
            if (plan.count) {
                addItem({Item::Unpacked, 0, o2n::ui::tr("o2n/release/unpacked_data")}, true, false);
            }
        }
        if (o2n_remove_items(root().c_str(), folder.c_str(), &all, err, sizeof(err)) != 0) {
            why = asSentence(err);
            return false;
        }
        if (o2n_content_read(root().c_str(), folder.c_str(), &onCard, err, sizeof(err)) != 0) {
            onCard = {};
        }
        for (unsigned part = 0; part < O2N_RM_PARTS; part++) {
            uint32_t n = part == O2N_RM_OTHER ? all.versions : part == O2N_RM_DLC ? all.dlcs : 1;
            for (uint32_t k = 0; k < n; k++) {
                O2nRemoveItems one = {};
                Item item = {Item::Part, part, o2n_remove_title(part)};
                if (part == O2N_RM_OTHER) {
                    uint32_t v = one.version[one.versions++] = all.version[k];
                    item = {Item::Version, v, versionName(onCard, v)};
                } else if (part == O2N_RM_DLC) {
                    uint64_t id = one.dlc[one.dlcs++] = all.dlc[k];
                    item = {Item::Dlc, id, "DLC " + std::to_string(o2n_dlc_index(id))};
                } else if (all.versions && (part == O2N_RM_ROMFS || part == O2N_RM_CODE)) {
                    item.label += o2n::ui::tr("o2n/release/all_versions"); // of the ones not in use too
                }
                if (o2n_remove_plan_items(root().c_str(), folder.c_str(), title.c_str(),
                                          O2N_RM_BIT(part), &one, &plan, err, sizeof(err)) != 0) {
                    why = asSentence(err);
                    return false;
                }
                bool modules = part == O2N_RM_CODE && only(plan, "modules");
                bool warm = part == O2N_RM_PACK && only(plan, "shaders-warm.txt");
                if (modules || warm) {
                    item.label = modules ? o2n::ui::tr("o2n/release/saved_modules") : o2n::ui::tr("o2n/release/shader_warm_up_list");
                }
                if (plan.count) {
                    addItem(item, g.packed, modules || warm);
                }
            }
        }
        return true;
    }

    void addItem(const Item& item, bool packed, bool runtimeFile)
    {
        items.push_back(item);
        Item& i = items.back();
        auto r = new Row(i.label, Row::Kind::Check);
        r->setHelp(itemHelp(i, packed, runtimeFile));
        r->onPress([this, r, &i] {
            i.ticked = !i.ticked;
            r->setTicked(i.ticked);
            count();
        });
        add(r);
    }

    void count()
    {
        int n = 0;
        for (const Item& i : items) {
            n += i.ticked;
        }
        remove->setValue(n ? std::to_string(n) + " selected" : "");
        remove->setLocked(n ? "" : o2n::ui::tr("o2n/release/choose_what_to_remove_first"));
    }

    void ask()
    {
        // Each version and each DLC by name, even when every line is ticked:
        // the page lists O2N_RM_ITEM_MAX at most, and the card may hold more.
        // The dlc folder goes once it is empty.
        std::vector<std::string> names;
        uint32_t parts = 0;
        O2nRemoveItems some = {};
        bool unpacked = false;
        for (const Item& i : items) {
            if (!i.ticked) {
                continue;
            }
            names.push_back(i.label);
            if (i.kind == Item::Unpacked) {
                unpacked = true;
            } else if (i.kind == Item::Version) {
                parts |= O2N_RM_BIT(O2N_RM_OTHER);
                some.version[some.versions++] = (uint32_t)i.id;
            } else if (i.kind == Item::Dlc) {
                parts |= O2N_RM_BIT(O2N_RM_DLC);
                some.dlc[some.dlcs++] = i.id;
            } else {
                parts |= O2N_RM_BIT((unsigned)i.id);
            }
        }
        bool one = names.size() == 1;
        confirm(one ? o2n::ui::tr("o2n/release/remove") + inSentence(names[0]) + "?"
                    : o2n::ui::tr("o2n/release/remove") + std::to_string(names.size()) + " items?",
                one ? "" : dialogList("", names), o2n::ui::tr("o2n/remove/confirm_btn"),
                [folder = folder, parts, some, unpacked] {
                    removeParts(folder, parts, some, unpacked);
                },
                true);
    }

    // unpacked: what a packed game has from before it was packed too, every
    // version and DLC with it; modules/ and the warm list go only with their
    // own lines.
    static void removeParts(const std::string& folder, uint32_t parts, const O2nRemoveItems& some,
                            bool unpacked)
    {
        const Game& g = games()[gameIndex(folder)];
        auto job = std::make_shared<Job>();
        job->folder = folder;
        job->title = titleOf(g);
        static const O2nRemoveItems every = {};
        if (o2n_remove_plan_items(root().c_str(), folder.c_str(), job->title.c_str(),
                                  parts | (unpacked ? UNPACKED_PARTS : 0), unpacked ? &every : &some,
                                  &job->plan, job->err, sizeof(job->err)) != 0) {
            alert(o2n::ui::tr("o2n/remove/failed"), asSentence(job->err) + ".");
            return;
        }
        if (unpacked) {
            keepRuntimeFiles(job->plan, g.dir(), !(parts & O2N_RM_BIT(O2N_RM_CODE)),
                             !(parts & O2N_RM_BIT(O2N_RM_PACK)));
        }
        runJob(job, [job](Job&) {
            // Back to the game's screen, read again from the card.
            brls::Application::popActivity(brls::TransitionAnimation::FADE, [job] {
                reloadGame(job->folder, categoryFiles(), o2n::ui::tr("o2n/remove/files"));
                if (job->ok) {
                    toast(o2n::ui::tr("o2n/release/removed"));
                } else {
                    tellStopped(*job);
                }
            });
        });
    }
};
}

void openRemoveFiles(int index)
{
    openGamePage(index, o2n::ui::tr("o2n/remove/files"), new RemovePage(index));
}

std::string uninstallTitle(const Game& game)
{
    return game.packed ? o2n::ui::tr("o2n/release/remove_all") : o2n::ui::tr("o2n/remove/uninstall_game");
}

void uninstallGame(int index)
{
    const Game& g = games()[index];
    auto job = std::make_shared<Job>();
    job->folder = g.folder;
    job->title = titleOf(g);
    if (o2n_remove_plan(root().c_str(), job->folder.c_str(), job->title.c_str(),
                        O2N_RM_BIT(O2N_RM_GAME), &job->plan, job->err, sizeof(job->err)) != 0) {
        alert(o2n::ui::tr("o2n/remove/failed"), asSentence(job->err) + ".");
        return;
    }
    // A packed game's title stays installed and puts its game.ini back at
    // its next start: the game itself goes only with Delete Software.
    bool packed = g.packed, installed = g.installed != 0;
    std::string row = uninstallTitle(g);
    auto run = [job, packed, installed, row] {
        runJob(job, [job, packed, installed, row](Job&) {
            reloadGame(job->folder, categoryFiles(), row);
            if (!job->ok) {
                tellStopped(*job);
            } else if (packed) {
                alert(o2n::ui::tr("o2n/release/all_files_removed"), o2n::ui::tr("o2n/release/the_game_stays_on_the_home_menu_delete_it_there"));
            } else if (installed) {
                alert(o2n::ui::tr("o2n/release/uninstalled"), o2n::ui::tr("o2n/release/its_icon_stays_on_the_home_menu_delete_it_there"));
            } else {
                toast(o2n::ui::tr("o2n/release/uninstalled"));
            }
        });
    };
    if (packed) {
        confirm(question(o2n::ui::tr("o2n/release/remove_all_files_of"), g.displayName()),
                o2n::ui::tr("o2n/release/its_settings_and_logs_too_the_game_stays_installed"), o2n::ui::tr("o2n/release/remove_all"), run, true);
    } else {
        confirm(question(o2n::ui::tr("o2n/release/uninstall"), g.displayName()), o2n::ui::tr("o2n/release/deletes_all_its_files_on_the_sd_card"),
                o2n::ui::tr("o2n/remove/uninstall"), run, true);
    }
}
}
