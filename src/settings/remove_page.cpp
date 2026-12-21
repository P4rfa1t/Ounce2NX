// Remove: a game's files on the SD card by part (Remove files), or all of
// them (Uninstall game). What may go and in which order is o2n/remove.h;
// this file only draws it. The deletes run off the UI thread.
#include <atomic>
#include <deque>
#include <map>
#include <set>
#include <memory>

#include "games.hpp"
#include "i18n.hpp"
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
std::string partName(unsigned part)
{
    const std::string names[] = {
        tr("o2n/remove/part_data"), tr("o2n/remove/part_versions"), tr("o2n/remove/part_dlc"),
        tr("o2n/remove/part_code"), tr("o2n/remove/part_pack"),
        tr("o2n/remove/part_fix"), tr("o2n/remove/part_movies"), tr("o2n/remove/part_logs"),
        tr("o2n/remove/part_settings"), tr("o2n/remove/part_title"),
    };
    return part < sizeof(names) / sizeof(names[0]) ? names[part] : o2n_remove_title(part);
}

std::string titleOf(const Game& g)
{
    if (!g.hasInfo || !g.info) {
        return "";
    }
    char t[O2N_NAME_MAX];
    o2n_title_file_name(g.info->name, g.folder.c_str(), t, sizeof(t));
    return t;
}

// A target's path as the player reads it: from the game's folder, or
// install/<file>.
std::string shortPath(const Game& g, const std::string& path)
{
    std::string game = g.dir() + "/";
    std::string install = root() + "/";
    if (path.rfind(game, 0) == 0) {
        return path.substr(game.size());
    }
    if (path.rfind(install, 0) == 0) {
        return path.substr(install.size());
    }
    return path;
}

struct Job
{
    std::string folder, title;
    O2nRemovePlan plan;
    std::atomic<uint32_t> removed{0};
    std::atomic<bool> finished{false}; // set before the dialog closes
    bool ok = false;
    char err[O2N_PATH_MAX + 64] = "";
};

void tick(std::shared_ptr<Job> job, brls::Label* line);

// Runs the job with a dialog that counts the files, then `after` on the UI
// thread once the dialog has closed.
void runJob(std::shared_ptr<Job> job, std::function<void(Job&)> after)
{
    auto box = column();
    box->setPadding(40, 40, 40, 40);
    auto line = text(tr("o2n/remove/working"), 22);
    box->addView(line);
    auto d = new brls::Dialog(box);
    d->setCancelable(false);
    // No input until the files are gone: a button could close the screens
    // under the dialog while the count still writes to it. Muted: borealis
    // plays its refusal sound each frame input is blocked.
    brls::Application::blockInputs(true);
    d->open();
    brls::async([job, line, d, after] {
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
    tick(job, line);
}

// The count, every 200 ms while the job runs (delays run on the UI thread,
// so the label is still there while `finished` is false).
void tick(std::shared_ptr<Job> job, brls::Label* line)
{
    brls::delay(200, [job, line] {
        if (job->finished) {
            return;
        }
        line->setText(trf("o2n/remove/progress", job->removed.load()));
        tick(job, line);
    });
}

// A parked version as the game's Version row names it: "Version 2.0.1a",
// else "Update 131072" or "Base game".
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

class RemovePage : public Page
{
  public:
    // y: where the game's tab was scrolled to; it opens there again after a
    // removal.
    RemovePage(int index, float y) : index(index), tabY(y)
    {
        Game& g = games()[index];
        title = titleOf(g);
        content->addView(section(tr("o2n/remove/on_card")));
        // A plan for each part: the shader pack's list holds the fix pack
        // too, and the fix pack still gets its own row. Other versions and
        // DLC: a row and a plan for each version and each DLC.
        static O2nRemovePlan plan;
        static O2nContent onCard;
        char err[256];
        if (o2n_remove_items(root().c_str(), g.folder.c_str(), &items, err, sizeof(err)) != 0) {
            content->addView(text(err, 19));
            return;
        }
        if (o2n_content_read(root().c_str(), g.folder.c_str(), &onCard, err, sizeof(err)) != 0) {
            onCard = {};
        }
        auto names = [&g](const O2nRemovePlan& p) {
            std::vector<std::string> out;
            for (uint32_t k = 0; k < p.count; k++) {
                out.push_back(shortPath(g, p.t[k].path));
            }
            return out;
        };
        for (unsigned part = 0; part < O2N_RM_PARTS; part++) {
            uint32_t n = part == O2N_RM_OTHER ? items.versions : part == O2N_RM_DLC ? items.dlcs : 1;
            for (uint32_t k = 0; k < n; k++) {
                O2nRemoveItems only = {};
                if (part == O2N_RM_OTHER) {
                    only.version[only.versions++] = items.version[k];
                } else if (part == O2N_RM_DLC) {
                    only.dlc[only.dlcs++] = items.dlc[k];
                }
                if (o2n_remove_plan_items(root().c_str(), g.folder.c_str(), title.c_str(),
                                          O2N_RM_BIT(part), &only, &plan, err,
                                          sizeof(err)) != 0) {
                    content->addView(text(err, 19));
                    return;
                }
                if (plan.count == 0) {
                    continue;
                }
                if (part == O2N_RM_OTHER) {
                    uint32_t v = items.version[k];
                    versionLabels[v] = versionName(onCard, v);
                    addItemRow(versionLabels[v], names(plan), [this, v](bool on) {
                        on ? (void)versions.insert(v) : (void)versions.erase(v);
                    });
                } else if (part == O2N_RM_DLC) {
                    uint64_t id = items.dlc[k];
                    dlcLabels[id] = trf("o2n/game/dlc_item", o2n_dlc_index(id));
                    addItemRow(dlcLabels[id], names(plan), [this, id](bool on) {
                        on ? (void)dlcs.insert(id) : (void)dlcs.erase(id);
                    });
                } else {
                    addRow(part, names(plan));
                }
            }
        }
        if (settings.empty()) {
            content->addView(note(tr("o2n/remove/nothing"), 17));
            return;
        }
        auto buttons = row();
        buttons->setMarginTop(24);
        auto b = button(tr("o2n/remove/action"), ButtonKind::Danger, [this] { ask(); });
        b->setWidth(240);
        buttons->addView(b);
        content->addView(buttons);
    }

  private:
    int index;
    float tabY;
    std::string title;
    uint32_t parts = 0;   // the parts ticked, but single versions and DLC
    O2nRemoveItems items; // the parked versions and DLC on the card
    std::set<uint32_t> versions; // ticked
    std::set<uint64_t> dlcs;
    std::map<uint32_t, std::string> versionLabels;
    std::map<uint64_t, std::string> dlcLabels;
    std::deque<Setting> settings;

    void addRow(unsigned part, const std::vector<std::string>& names)
    {
        addItemRow(partName(part), names, [this, part](bool on) {
            parts = on ? parts | O2N_RM_BIT(part) : parts & ~O2N_RM_BIT(part);
        });
    }

    void addItemRow(const std::string& label, const std::vector<std::string>& names,
                    std::function<void(bool)> toggle)
    {
        settings.emplace_back();
        Setting& s = settings.back();
        auto cell = new brls::BooleanCell();
        cell->init(label, false, toggle);
        s.cell = cell;
        addSetting(content, s);
        std::string n;
        for (size_t k = 0; k < names.size() && k < 4; k++) {
            n += (k ? ", " : "") + names[k];
        }
        if (names.size() > 4) {
            n = trf("o2n/remove/more", n, names.size() - 4);
        }
        setNote(s, n);
    }

    void ask()
    {
        if (!parts && versions.empty() && dlcs.empty()) {
            toast(tr("o2n/remove/choose"));
            return;
        }
        Game& g = games()[index];
        std::vector<std::string> names;
        for (unsigned part = 0; part < O2N_RM_PARTS; part++) {
            if (part == O2N_RM_OTHER) {
                for (uint32_t v : versions) {
                    names.push_back(versionLabels[v]);
                }
            } else if (part == O2N_RM_DLC) {
                for (uint64_t d : dlcs) {
                    names.push_back(dlcLabels[d]);
                }
            } else if (parts & O2N_RM_BIT(part)) {
                names.push_back(partName(part));
            }
        }
        // Seven lines at most: the dialog holds about ten below a long game
        // name, and a text taller than it shows as one cut line.
        std::string list;
        size_t shown = names.size() > 7 ? 6 : names.size();
        for (size_t k = 0; k < shown; k++) {
            list += "\n" + names[k];
        }
        if (shown < names.size()) {
            list += "\n" + trf("o2n/remove/remaining", names.size() - shown);
        }
        // Each version and each DLC by name, even when every row is ticked:
        // the rows list O2N_RM_ITEM_MAX at most, and the card may hold more.
        // The dlc folder goes once it is empty.
        uint32_t all = parts;
        O2nRemoveItems only = {};
        if (!versions.empty()) {
            all |= O2N_RM_BIT(O2N_RM_OTHER);
            for (uint32_t v : versions) {
                only.version[only.versions++] = v;
            }
        }
        if (!dlcs.empty()) {
            all |= O2N_RM_BIT(O2N_RM_DLC);
            for (uint64_t d : dlcs) {
                only.dlc[only.dlcs++] = d;
            }
        }
        int at = index;
        float y = tabY;
        confirm(trf("o2n/remove/confirm_msg", g.displayName(), list), tr("o2n/remove/confirm_btn"),
                [at, all, only, y] { removeParts(at, all, only, y); }, true);
    }

    static void removeParts(int index, uint32_t parts, const O2nRemoveItems& only, float y)
    {
        Game& g = games()[index];
        auto job = std::make_shared<Job>();
        job->folder = g.folder;
        job->title = titleOf(g);
        if (o2n_remove_plan_items(root().c_str(), job->folder.c_str(), job->title.c_str(), parts,
                                  &only, &job->plan, job->err, sizeof(job->err)) != 0) {
            alert(tr("o2n/remove/failed"), job->err);
            return;
        }
        runJob(job, [index, y](Job& j) {
            bool ok = j.ok;
            std::string err = j.err;
            // Back to the game's tab, read again from the card, where it was.
            brls::Application::popActivity(brls::TransitionAnimation::FADE, [index, ok, err, y] {
                reloadTabs(index);
                backToRemoveFiles(index, y);
                if (ok) {
                    toast(tr("o2n/remove/done"));
                } else {
                    alert(tr("o2n/remove/partial"), trf("o2n/remove/retry", err));
                }
            });
        });
    }
};

void uninstall(int index)
{
    Game& g = games()[index];
    auto job = std::make_shared<Job>();
    job->folder = g.folder;
    job->title = titleOf(g);
    if (o2n_remove_plan(root().c_str(), job->folder.c_str(), job->title.c_str(),
                        O2N_RM_BIT(O2N_RM_GAME), &job->plan, job->err, sizeof(job->err)) != 0) {
        alert(tr("o2n/remove/uninstall_failed"), job->err);
        return;
    }
    std::string what;
    for (uint32_t k = 0; k < job->plan.count; k++) {
        std::string path = shortPath(g, job->plan.t[k].path);
        what = k ? trf("o2n/remove/combine", what, path) : path;
    }
    if (what == "") {
        what = "games/" + g.folder;
    }
    confirm(trf("o2n/remove/uninstall_confirm", g.displayName(), what),
            tr("o2n/remove/uninstall"), [index, job] {
                runJob(job, [index](Job& j) {
                    reloadTabs(index);
                    if (j.ok) {
                        alert(tr("o2n/remove/uninstalled"),
                              tr("o2n/remove/delete_title"));
                    } else {
                        alert(tr("o2n/remove/uninstall_partial"),
                              trf("o2n/remove/uninstall_retry", j.err));
                    }
                });
            },
            true);
}
}

brls::View* removeCard(int index, brls::View** filesButton)
{
    auto c = card();
    c->addView(note(tr("o2n/remove/help"), 17));
    auto buttons = row();
    buttons->setMarginTop(14);
    auto files = button(tr("o2n/remove/files"), ButtonKind::Plain, [index] {
        auto page = new RemovePage(index, shownGameOffset());
        auto frame = new brls::AppletFrame(page);
        frame->setTitle(trf("o2n/remove/title", games()[index].displayName()));
        brls::Application::pushActivity(new brls::Activity(frame));
    });
    files->setWidth(240);
    buttons->addView(files);
    *filesButton = files;
    auto all = button(tr("o2n/remove/uninstall_game"), ButtonKind::Danger, [index] { uninstall(index); });
    all->setWidth(240);
    all->setMarginLeft(16);
    buttons->addView(all);
    c->addView(buttons);
    return c;
}
}
