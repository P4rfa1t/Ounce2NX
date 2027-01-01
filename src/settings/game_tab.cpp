#include "i18n.hpp"
// One game's screen: its settings.ini as rows, sorted into categories, its
// versions and DLC, and what can be done with its files. Every change is
// saved at once; the game reads it at its next start.
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

extern "C" {
#include "o2n/content.h"
#include "o2n/packed.h"
#include "o2n/settings_model.h"
#include "o2n/util.h"
#ifdef O2N_FG_ABI
#include "limitless_network_abi.h"
#endif
}

namespace o2n::ui
{
std::vector<std::string> rawSpillChoices()
{
    return {tr("o2n/swap/default"), tr("o2n/swap/auto"), trf("o2n/swap/rate", 1),
            trf("o2n/swap/rate", 2), trf("o2n/swap/rate", 4), tr("o2n/swap/experimental")};
}

namespace
{
using Choices = std::vector<std::string>;

// Choices in the order of their values in settings.ini (o2n_level_name and
// the others).
const Choices CONSOLE_MODES = {"Auto", "Handheld", "Docked"};
// 4th CPU core: what runs on it, and each choice's fourth_core value (0 off,
// 1 on, 2 service).
const Choices FOURTH_CORE = {"Off", "Ounce2NX", "Ounce2NX + game"};
const uint32_t FOURTH_CORE_VALUE[] = {0, 2, 1};
// Frame generation: O2nFrameGen; its target: o2n_fg_target_choice.
const Choices FRAME_GEN = {"Off", "Quality", "Performance"};

// What the categories of one game share.
struct Model
{
    explicit Model(int index);

    // The profile's frame generation counts only where its network is.
    void framegenDefault(O2nConfig& c) const
    {
        c.frame_generation = o2n_config_framegen(&c, network != O2N_FG_PACK_MISSING);
    }

    // Writes cfg to settings.ini when it differs from what is there. When
    // that fails, cfg is again what the game will read.
    bool save()
    {
        if (!configLoaded) {
            std::memcpy(&cfg, &saved, sizeof(cfg));
            return false;
        }
        if (std::memcmp(&cfg, &saved, sizeof(cfg)) == 0) {
            return true;
        }
        if (!o2n_config_save_changed(&cfg, &def, path.c_str())) {
            std::memcpy(&cfg, &saved, sizeof(cfg));
            return false;
        }
        std::memcpy(&saved, &cfg, sizeof(cfg));
        return true;
    }

    int index;
    std::string folder, path; // of its settings.ini
    bool packed, running, complete, configLoaded;
    std::shared_ptr<O2nGameInfo> info;
    const O2nGameInfo* gi;     // zeroed without a game.ini
    const O2nGameInfo* loaded; // gi, or nullptr without a game.ini
    O2nConfig cfg, def;        // its settings, and its defaults
    O2nConfig saved;           // cfg as settings.ini has it
    O2nFgPack network = O2N_FG_PACK_MISSING; // frame generation's, for its rows
    O2nOptionRow rows[O2N_OPTION_MAX];
    uint32_t nrows = 0;
    O2nContent onCard; // its versions and DLC
    bool versions = false; // two or more to choose from
};

// Frame generation's network pack: in the title when it holds the game's
// files (packed.ini says so), else on the SD card, as far as its header tells.
O2nFgPack networkPack(bool packed, const std::string& folder)
{
    O2nPacked title;
    if (packed &&
        o2n_packed_read((root() + "/games/" + folder + "/" O2N_PACKED_NAME).c_str(), &title) &&
        title.network) {
        return O2N_FG_PACK_OK;
    }
    uint8_t head[O2N_FG_PACK_HEAD];
    size_t len = 0;
    struct stat st = {};
    if (stat(O2N_FG_PACK_PATH, &st) == 0 && S_ISREG(st.st_mode)) {
        if (FILE* f = fopen(O2N_FG_PACK_PATH, "rb")) {
            len = fread(head, 1, sizeof(head), f);
            fclose(f);
        }
    }
#ifdef O2N_FG_ABI
    static const uint8_t abi[32] = LIMITLESS_NETWORK_ABI;
    return o2n_fg_pack_state(head, len, len ? (uint64_t)st.st_size : 0, abi);
#else
    return o2n_fg_pack_state(head, len, len ? (uint64_t)st.st_size : 0, nullptr);
#endif
}

Model::Model(int at) : index(at)
{
    Game& g = games()[index];
    folder = g.folder;
    path = g.settingsPath();
    packed = g.packed;
    running = runningGame() == index;
    repairGame(g, running);
    complete = g.complete;
    info = g.info;
    gi = info.get();
    loaded = g.hasInfo ? gi : nullptr;
    o2n_config_repair(path.c_str());
    configLoaded = o2n_config_load(&cfg, path.c_str());
    o2n_config_defaults(&def);
    if (loaded) {
        o2n_config_game_defaults(&cfg, gi);
        o2n_config_game_defaults(&def, gi);
        if (o2n_framegen_row(gi)) {
            network = networkPack(packed, folder);
            framegenDefault(cfg);
            framegenDefault(def);
        }
        // Choices for options the game no longer declares are dropped (only
        // when its game.ini loaded, so a missing file loses nothing).
        o2n_config_prune_options(&cfg, gi);
        nrows = o2n_option_rows(gi, rows, O2N_OPTION_MAX);
    }
    std::memcpy(&saved, &cfg, sizeof(cfg));
    char err[256];
    int rc = packed ? o2n_content_read_packed(root().c_str(), folder.c_str(), &onCard, err,
                                              sizeof(err))
                    : o2n_content_read(root().c_str(), folder.c_str(), &onCard, err, sizeof(err));
    if (rc != 0) {
        onCard = {};
    }
    versions = !packed && onCard.switchable >= 2;
}

// --- Rows that set something -------------------------------------------------

struct Setting
{
    std::function<Choices()> choices;
    std::function<int(const O2nConfig&)> get; // the choice a configuration has
    std::function<void(int)> set;
    std::function<std::string()> help = {};
    std::function<bool()> inactive = {}; // the choice has no effect now
};

class SettingsPage : public Pane
{
  public:
    explicit SettingsPage(std::shared_ptr<Model> model) : m(model)
    {
        if (!m->configLoaded) {
            addText(o2n::ui::tr("o2n/release/settings_read_failed"), color::warn());
        }
        if (!m->complete) {
            // A packed title puts a missing game.ini back when it starts, but
            // leaves one that does not load.
            struct stat st;
            const Game& g = games()[m->index];
            addText(!m->packed ? o2n::ui::tr("o2n/release/files_are_missing_copy_everything_again_with_the_deskt")
                    : stat((g.dir() + "/" + O2N_GAME_INFO_NAME).c_str(), &st) == 0
                        ? o2n::ui::tr("o2n/release/use_remove_all_then_start_the_game_to_restore_its_file")
                        : o2n::ui::tr("o2n/release/start_the_game_once_to_restore_its_files"),
                    color::warn());
        } else if (m->running) {
            addText(o2n::ui::tr("o2n/release/restart_the_game_to_apply_changes"), color::warn());
        }
    }

  protected:
    std::shared_ptr<Model> m;

    // A press opens the list of choices.
    void addChoice(const std::string& title, Setting setting)
    {
        Setting& s = keep(title, std::move(setting));
        lines.back().first->onPress([this, title, &s] {
            openList(
                title, s.choices(), s.get(m->cfg),
                [this, &s](int i) {
                    s.set(i);
                    save();
                },
                [this](int) { report(); });
        });
    }

    // On or off: a press turns it.
    void addToggle(const std::string& title, Setting setting)
    {
        setting.choices = [] { return Choices{o2n::ui::tr("o2n/opt/label/off"), o2n::ui::tr("o2n/game/vibration_on")}; };
        Setting& s = keep(title, std::move(setting));
        lines.back().first->onPress([this, &s] {
            s.set(s.get(m->cfg) ? 0 : 1);
            save();
            report();
        });
    }

    void addToggle(const std::string& title, bool O2nConfig::*field, const std::string& help)
    {
        addToggle(title, {{},
                          [field](const O2nConfig& c) { return (int)(c.*field); },
                          [this, field](int on) { m->cfg.*field = on != 0; },
                          [help] { return help; }});
    }

    void refresh()
    {
        for (auto& [row, s] : lines) {
            Choices v = s.choices();
            int now = s.get(m->cfg);
            row->setValue(now >= 0 && now < (int)v.size() ? v[now] : "", now != s.get(m->def));
            row->setHelp(s.help ? s.help() : "");
            row->setInactive(s.inactive && s.inactive());
        }
    }

    // What went wrong, told once no list is open any more: it would close
    // with it.
    void trouble(const std::string& what, const std::string& todo)
    {
        problem = what;
        remedy = todo;
    }

    void report()
    {
        if (!problem.empty()) {
            alert(problem, remedy);
            problem.clear();
        }
    }

  private:
    std::deque<std::pair<Row*, Setting>> lines; // a deque: presses keep references
    std::string problem, remedy;

    Setting& keep(const std::string& title, Setting&& s)
    {
        auto r = new Row(title, Row::Kind::Setting);
        lines.emplace_back(r, std::move(s));
        add(r);
        return lines.back().second;
    }

    void save()
    {
        if (!m->save()) {
            trouble(o2n::ui::tr("o2n/release/couldn_t_save_the_settings"),
                    o2n::ui::tr(m->configLoaded ? "o2n/release/check_the_free_space_on_the_sd_card"
                                                : "o2n/release/settings_read_failed"));
        }
        refresh();
    }
};

// Text of a function that writes it into a buffer, translated via the UI layer.
template <typename F> std::string words(F write)
{
    char t[256] = "";
    write(t, sizeof(t));
    return trModel(t);
}

// --- Graphics ----------------------------------------------------------------

class GraphicsPage : public SettingsPage
{
  public:
    explicit GraphicsPage(std::shared_ptr<Model> model) : SettingsPage(model)
    {
        const O2nGameInfo* gi = m->gi;
        bool sized = m->loaded && o2n_graphics_rows(gi);
        if (sized) {
            addChoice(o2n::ui::tr("o2n/game/render_resolution"),
                      {[this] { return sizes(0); },
                       [gi](const O2nConfig& c) { return (int)o2n_render_choice(gi, &c); },
                       [this, gi](int i) { o2n_render_set(gi, &m->cfg, (uint32_t)i); },
                       [this, gi] {
                           return words([&](char* t, size_t n) {
                               o2n_render_note(gi, &m->cfg, t, n);
                           });
                       }});
        }
        // Scene filters can run on the game's own dynamic resolution.
        if (sized || (gi->scene_upscale && gi->upscale_group[0])) {
            addChoice(o2n::ui::tr("o2n/opt/group/upscaling"),
                      {[gi] {
                           Choices v;
                           for (uint32_t i = 0; i < o2n_upscale_choices(gi); i++) {
                               v.push_back(trOpt("label", words([&](char* t, size_t n) {
                                   o2n_upscale_value(gi, i, t, n);
                               })));
                           }
                           return v;
                       },
                       [gi](const O2nConfig& c) { return (int)o2n_upscale_choice(gi, &c); },
                       [this, gi](int i) { o2n_upscale_set(gi, &m->cfg, (uint32_t)i); },
                       [this, gi] {
                           return words([&](char* t, size_t n) {
                               o2n_upscale_note(gi, &m->cfg, t, n);
                           });
                       },
                       [this, gi] { return o2n_upscale_inactive(gi, &m->cfg); }});
        }
        addChoice(o2n::ui::tr("o2n/game/fps_limit"),
                  {[this] {
                       Choices v;
                       for (uint32_t i = 0; i < o2n_fps_choice_count(m->loaded); i++) {
                           uint32_t f = o2n_fps_choice_value(m->loaded, i);
                           v.push_back(f ? std::to_string(f) + " fps" : o2n::ui::tr("o2n/opt/label/off"));
                       }
                       return v;
                   },
                   [this](const O2nConfig& c) {
                       return (int)o2n_fps_choice_index(m->loaded, c.fps_limit);
                   },
                   [this](int i) {
                       m->cfg.fps_limit = o2n_fps_choice_value(m->loaded, (uint32_t)i);
                   }});
        if (m->loaded && o2n_framegen_row(gi)) {
            addChoice(o2n::ui::tr("o2n/release/frame_generation"),
                      {[] { return Choices{o2n::ui::tr("o2n/opt/label/off"), o2n::ui::tr("o2n/release/quality"), o2n::ui::tr("o2n/release/performance")}; },
                       [](const O2nConfig& c) {
                           return c.frame_generation < FRAME_GEN.size() ? (int)c.frame_generation
                                                                        : 0;
                       },
                       [this](int i) {
                           m->cfg.frame_generation = (uint32_t)i;
                           m->cfg.frame_generation_set = true;
                       },
                       [this, gi] {
                           return words([&](char* t, size_t n) {
                               o2n_framegen_note(gi, &m->cfg, m->network, t, n);
                           });
                       },
                       [this, gi] { return o2n_framegen_inactive(gi, &m->cfg, m->network); }});
            addChoice(o2n::ui::tr("o2n/release/frame_generation_target"),
                      {[] { return Choices{"60 fps", o2n::ui::tr("o2n/release/fg_45_fps"),
                                          "30 fps", o2n::ui::tr("o2n/common/auto")}; },
                       [](const O2nConfig& c) { return (int)o2n_fg_target_choice(&c); },
                       [this](int i) { o2n_fg_target_set(&m->cfg, (uint32_t)i); },
                       [this, gi] {
                           return words([&](char* t, size_t n) {
                               o2n_fg_target_note(gi, &m->cfg, m->network, t, n);
                           });
                       },
                       [this, gi] { return o2n_fg_target_inactive(gi, &m->cfg, m->network); }});
        }
        if (sized && o2n_dynamic_rows(gi)) {
            addToggle(o2n::ui::tr("o2n/game/dynamic_resolution"),
                      {{},
                       [](const O2nConfig& c) { return (int)c.dynamic; },
                       [this](int on) {
                           m->cfg.dynamic = on != 0;
                           m->cfg.dynamic_set = true;
                       },
                       [this, gi] {
                           return words([&](char* t, size_t n) {
                               o2n_dynamic_note(gi, &m->cfg, t, n);
                           });
                       },
                       [this, gi] { return o2n_dynamic_inactive(gi, &m->cfg); }});
            addChoice(o2n::ui::tr("o2n/game/lowest_resolution"),
                      {[this] { return sizes(1); },
                       [gi](const O2nConfig& c) { return (int)o2n_floor_choice(gi, &c); },
                       [this, gi](int i) { o2n_floor_set(gi, &m->cfg, (uint32_t)i); },
                       [this, gi] {
                           return words([&](char* t, size_t n) {
                               o2n_floor_note(gi, &m->cfg, t, n);
                           });
                       },
                       [this, gi] { return o2n_floor_inactive(gi, &m->cfg); }});
        }
        addChoice(o2n::ui::tr("o2n/game/texture_size"),
                  {[] {
                       Choices v;
                       for (uint32_t i = 0; i < o2n_texture_choices(); i++) {
                           v.push_back(words([&](char* t, size_t n) {
                               o2n_texture_value(i, t, n);
                           }));
                       }
                       return v;
                   },
                   [](const O2nConfig& c) { return (int)o2n_texture_choice(&c); },
                   [this](int i) { o2n_texture_set(&m->cfg, (uint32_t)i); },
                   [this] {
                       return words([&](char* t, size_t n) { o2n_texture_note(&m->cfg, t, n); });
                   }});
        refresh();
    }

  private:
    Choices sizes(uint32_t first) const
    {
        Choices v;
        O2nSize list[O2N_RENDER_SIZE_MAX];
        uint32_t n = o2n_render_sizes(m->gi, list, O2N_RENDER_SIZE_MAX);
        for (uint32_t i = first; i < n; i++) {
            v.push_back(words([&](char* t, size_t sz) { o2n_size_text(m->gi, i, t, sz); }));
        }
        return v;
    }
};

// --- Game: its language, its own options, its version and its DLC ---------------

class OptionsPage : public SettingsPage
{
  public:
    explicit OptionsPage(std::shared_ptr<Model> model) : SettingsPage(model)
    {
        // The language the game is told; the first choice is the console's.
        o2n_ui_console_language(console);
        addChoice(o2n::ui::tr("o2n/common/language"),
                  {[this] {
                       Choices v;
                       for (uint32_t i = 0; i < o2n_language_choices(&m->cfg); i++) {
                           v.push_back(words([&](char* t, size_t n) {
                               o2n_language_value(&m->cfg, console, i, t, n);
                           }));
                       }
                       return v;
                   },
                   [](const O2nConfig& c) { return (int)o2n_language_choice(&c); },
                   [this](int i) { o2n_language_set(&m->cfg, (uint32_t)i); }});
        for (uint32_t r = 0; r < m->nrows; r++) {
            addOption(&m->rows[r]);
        }
        refresh();
        bool dlc = m->onCard.dlc_count != 0;
        if (m->versions || dlc) {
            group(m->versions && dlc ? o2n::ui::tr("o2n/game/version_dlc") : dlc ? "DLC" : "");
        }
        if (m->versions) {
            addVersion();
        }
        for (uint32_t k = 0; k < m->onCard.dlc_count; k++) {
            addDlc(m->onCard.dlc[k]);
        }
    }

  private:
    char console[8]; // the console's language code

    void addOption(const O2nOptionRow* row)
    {
        const O2nGameInfo* gi = m->gi;
        std::string title = trOpt("group", words([&](char* t, size_t n) {
            o2n_option_row_title(gi, row, t, n);
        }));
        Setting s = {[this, gi, row] {
                         Choices v;
                         for (uint32_t c = 0; c < o2n_option_row_choices(row); c++) {
                             v.push_back(trOpt("label", words([&](char* t, size_t n) {
                                 o2n_option_row_value(gi, &m->cfg, row, (int)c, t, n);
                             })));
                         }
                         return v;
                     },
                     [gi, row](const O2nConfig& c) { return o2n_option_row_choice(gi, &c, row); },
                     [this, gi, row](int i) {
                         if (!o2n_option_row_set(gi, &m->cfg, row, i)) {
                             trouble(o2n::ui::tr("o2n/release/too_many_options_are_set"),
                                     o2n::ui::tr("o2n/release/reset_all_settings_then_try_again"));
                         }
                     },
                     [this, gi, row] {
                         return words([&](char* t, size_t n) {
                             o2n_option_row_note(gi, &m->cfg, row, t, n);
                         });
                     }};
        if (row->group) {
            addChoice(title, std::move(s));
        } else {
            addToggle(title, std::move(s));
        }
    }

    // The versions that can be switched to, the one that boots chosen. A
    // choice asks first, then switches and makes the screen anew: the
    // game.ini and with it the options may differ.
    void addVersion()
    {
        Choices names, shortNames, dirs;
        int current = -1; // none when the version that boots is not in the list
        for (uint32_t k = 0; k < m->onCard.count; k++) {
            const O2nContentVersion& v = m->onCard.v[k];
            if (!v.switchable) {
                continue;
            }
            if (v.active) {
                current = (int)names.size();
            }
            names.push_back(words([&](char* t, size_t n) { o2n_content_label(&v, t, n); }));
            shortNames.push_back(
                words([&](char* t, size_t n) { o2n_content_short_label(&v, t, n); }));
            dirs.push_back(v.dir);
        }
        auto r = new Row(o2n::ui::tr("o2n/game/game_version"), Row::Kind::Setting);
        r->setValue(current < 0 ? "" : names[current]);
        r->onPress([=, folder = m->folder] {
            // Asked once the list has closed: a dialog opened while it
            // closes would close with it.
            openList(o2n::ui::tr("o2n/game/game_version"), names, current < 0 ? 0 : current, [](int) {}, [=](int i) {
                if (i != current) {
                    askSwitch(folder, dirs[i], shortNames[i]);
                }
            });
        });
        if (m->running) {
            r->setLocked(o2n::ui::tr("o2n/release/close_the_game_first"));
        }
        add(r);
    }

    static void askSwitch(const std::string& folder, const std::string& dir,
                          const std::string& name)
    {
        confirm(o2n::ui::tr("o2n/release/switch_to") + inSentence(name) + "?",
                o2n::ui::tr("o2n/release/newer_saves_may_not_load_back_up_your_save_first"),
                o2n::ui::tr("o2n/game/switch_btn"), [folder, dir] {
                    char e[256] = "";
                    bool ok = o2n_content_switch(root().c_str(), folder.c_str(), dir.c_str(), e,
                                                 sizeof(e)) == 0;
                    std::string why = e;
                    // The page this was asked on goes with the reload:
                    // nothing of it is used afterwards.
                    brls::sync([folder, ok, why] {
                        reloadGame(folder, categoryGame(), o2n::ui::tr("o2n/game/game_version"));
                        if (!ok) {
                            alert(o2n::ui::tr("o2n/release/couldn_t_switch_the_version"), asSentence(why) + ".");
                        }
                    });
                });
    }

    // On or off: a press turns it at once (dlc/<id> and <id>.off; a packed
    // game's in dlc-off.ini).
    void addDlc(O2nContentDlc& d)
    {
        auto r = new Row("DLC " + std::to_string(d.index), Row::Kind::Setting);
        auto show = [r, &d] { r->setValue(d.on ? o2n::ui::tr("o2n/game/vibration_on") : o2n::ui::tr("o2n/opt/label/off"), !d.on); };
        show();
        r->onPress([this, &d, show] {
            char err[256] = "";
            auto set = m->packed ? o2n_content_packed_dlc_set : o2n_content_dlc_set;
            if (set(root().c_str(), m->folder.c_str(), d.id, !d.on, err, sizeof(err)) != 0) {
                alert(o2n::ui::tr("o2n/game/dlc_error"), asSentence(err) + ".");
                return;
            }
            d.on = !d.on;
            show();
        });
        if (m->running) {
            r->setLocked(o2n::ui::tr("o2n/release/close_the_game_first"));
        }
        add(r);
    }
};

// --- Performance -------------------------------------------------------------

class PerformancePage : public SettingsPage
{
  public:
    explicit PerformancePage(std::shared_ptr<Model> model) : SettingsPage(model)
    {
        // The mode the game is told: Auto passes the console's own.
        addChoice(o2n::ui::tr("o2n/game/console_mode"),
                  {[] { return Choices{o2n::ui::tr("o2n/common/auto"), o2n::ui::tr("o2n/game/handheld"), o2n::ui::tr("o2n/game/docked")}; },
                   [](const O2nConfig& c) {
                       return c.console_mode < CONSOLE_MODES.size() ? (int)c.console_mode : 0;
                   },
                   [this](int i) {
                       m->cfg.console_mode = (uint32_t)i;
                       m->cfg.console_mode_set = true;
                   }});
        // The handheld clocks, by the system's name and number of each
        // configuration.
        addChoice(o2n::ui::tr("o2n/game/performance_profile"),
                  {[] {
                       Choices v;
                       for (int i = 0; i < O2N_PERF_PROFILE_COUNT; i++) {
                           char t[64];
                           std::snprintf(t, sizeof(t), "%s (0x%08x)", o2n_perf_profiles[i].name,
                                         (unsigned)o2n_perf_profiles[i].id);
                           v.push_back(t);
                       }
                       return v;
                   },
                   [](const O2nConfig& c) {
                       int i = o2n_perf_profile_index(c.perf_profile);
                       return i >= 0 ? i : 0;
                   },
                   [this](int i) {
                       m->cfg.perf_profile = o2n_perf_profiles[i].id;
                       m->cfg.perf_profile_set = true;
                   }});
        addChoice(o2n::ui::tr("o2n/release/4th_cpu_core"),
                  {[] { return Choices{o2n::ui::tr("o2n/opt/label/off"), o2n::ui::tr("o2n/release/runtime"), o2n::ui::tr("o2n/release/runtime_game")}; },
                   [](const O2nConfig& c) {
                       for (int i = 0; i < (int)FOURTH_CORE.size(); i++) {
                           if (FOURTH_CORE_VALUE[i] == c.fourth_core) {
                               return i;
                           }
                       }
                       return 0;
                   },
                   [this](int i) {
                       m->cfg.fourth_core = FOURTH_CORE_VALUE[i];
                       m->cfg.fourth_core_set = true;
                   }});
        group(tr("o2n/swap/section"));
        addToggle(o2n::ui::tr("o2n/release/ram_compression"),
                  {{},
                   [](const O2nConfig& c) { return (int)c.ram_compression; },
                   [this](int on) {
                       m->cfg.ram_compression = on != 0;
                       m->cfg.ram_compression_set = true;
                   },
                   [] { return o2n::ui::tr("o2n/release/more_free_memory_short_pauses"); }});
        addChoice(tr("o2n/swap/raw_spill_rate"),
                  {rawSpillChoices,
                   [](const O2nConfig& c) { return (int)o2n_raw_spill_choice(&c); },
                   [this](int i) { o2n_raw_spill_set(&m->cfg, i); },
                   [] { return tr("o2n/swap/help"); }});
        refresh();
    }
};

// --- Extras --------------------------------------------------------------------

class ExtrasPage : public SettingsPage
{
  public:
    explicit ExtrasPage(std::shared_ptr<Model> model) : SettingsPage(model)
    {
        addChoice(o2n::ui::tr("o2n/game/vibration"),
                  {[] {
                       return Choices{o2n::ui::tr("o2n/game/vibration_on"),
                                      o2n::ui::tr("o2n/game/vibration_half"),
                                      o2n::ui::tr("o2n/game/vibration_low"),
                                      o2n::ui::tr("o2n/game/vibration_soft"),
                                      o2n::ui::tr("o2n/game/off")};
                   },
                   [](const O2nConfig& c) { return c.vibration < 5 ? (int)c.vibration : 0; },
                   [this](int i) {
                       m->cfg.vibration = (uint32_t)i;
                       m->cfg.vibration_set = true;
                   },
                   [] { return o2n::ui::tr("o2n/game/vibration_help"); }});
        addToggle(o2n::ui::tr("o2n/release/start_screen"), &O2nConfig::start_screen,
                  o2n::ui::tr("o2n/release/press_or_on_it_to_open_the_settings"));
        addToggle(o2n::ui::tr("o2n/game/overlay"), &O2nConfig::overlay, o2n::ui::tr("o2n/release/fps_and_memory_on_screen"));
        addToggle(o2n::ui::tr("o2n/game/recording"), &O2nConfig::video_capture,
                  o2n::ui::tr("o2n/game/recording_note"));
        refresh();
    }
};

// --- Files -----------------------------------------------------------------------

// "shader pack, menu pictures": the desktop app's names of the parts.
std::string partNames(const std::vector<Part>& parts)
{
    const std::string names[] = {tr("o2n/remove/part_pack"), tr("o2n/update/movies"),
                                 tr("o2n/update/pictures")};
    std::string s;
    for (Part p : parts) {
        if (!s.empty()) {
            s += tr("o2n/update/separator");
        }
        s += names[(int)p];
    }
    return s;
}

// What to do on the computer: the desktop app's steps for these parts, of
// which the title is always the last.
void askRebuild(const Game& g)
{
    alert(trf("o2n/update/rebuild_game", g.displayName()), tr("o2n/update/reinstall"));
}

class FilesPage : public SettingsPage
{
  public:
    explicit FilesPage(std::shared_ptr<Model> model) : SettingsPage(model)
    {
        const Game& g = games()[m->index];
        int at = m->index;
        // The files of a packed game's title are open only to that title.
        bool all = !g.packed || (startedByTitle() && titleGame() == at);
        if (!g.rebuild.empty()) {
            const std::string rebuild = tr("o2n/update/rebuild");
            addAction(rebuild, Row::Kind::Action, "",
                      [at] { askRebuild(games()[at]); });
            std::string parts = partNames(g.rebuild);
            find(rebuild)->setValue(parts);
            find(rebuild)->setWarning(true);
        }
        if (g.installed == 1 && g.old && canUpdateTitles()) {
            addAction(ROW_UPDATE_TITLE, Row::Kind::Action, "",
                      [at] { updateTitle(at); });
            find(ROW_UPDATE_TITLE)->setValue(trf("o2n/update/available", O2N_UI_VERSION), true);
        }
        addAction(ROW_CHECK_FILES, Row::Kind::Action,
                  all ? o2n::ui::tr("o2n/release/finds_missing_and_damaged_files") : o2n::ui::tr("o2n/release/only_the_files_on_the_sd_card"),
                  [at] { startCheck(at); });
        addAction(o2n::ui::tr("o2n/remove/files"), Row::Kind::Action, o2n::ui::tr("o2n/release/choose_what_to_delete_from_the_sd_card"),
                  [at] { openRemoveFiles(at); });
        addAction(uninstallTitle(g), Row::Kind::Danger,
                  g.packed ? o2n::ui::tr("o2n/release/the_game_itself_stays_installed")
                           : o2n::ui::tr("o2n/release/deletes_everything_this_game_has_on_the_sd_card"),
                  [at] { uninstallGame(at); });

        group(o2n::ui::tr("o2n/game/details"));
        if (m->loaded) {
            addFact(o2n::ui::tr("o2n/release/title_id"), hex16(m->gi->title_id));
        }
        if (!g.built.empty()) {
            addFact(tr("o2n/update/title_built"), g.built, g.old);
        }
        // With versions to choose from, Game shows the one that boots.
        for (uint32_t k = 0; !g.packed && !m->versions && k < m->onCard.count; k++) {
            const O2nContentVersion& v = m->onCard.v[k];
            if (v.active) {
                addFact(o2n::ui::tr("o2n/game/game_version"),
                        words([&](char* t, size_t n) { o2n_content_label(&v, t, n); }));
            }
        }
        addFact(o2n::ui::tr("o2n/release/folder"), cardPath(g.dir()));
        if (!g.problem.empty()) {
            addFact(o2n::ui::tr("o2n/release/problem"), g.problem);
        }
        if (g.packed) {
            addFact(o2n::ui::tr("o2n/release/game_files"), o2n::ui::tr("o2n/release/in_the_installed_title"));
        }
    }

  private:
    void addAction(const std::string& title, Row::Kind kind, const std::string& help,
                   std::function<void()> press)
    {
        auto r = new Row(title, kind);
        r->setHelp(help);
        r->onPress(press);
        if (m->running) {
            r->setLocked(o2n::ui::tr("o2n/release/close_the_game_first")); // its files are open
        }
        add(r);
    }

    void addFact(const std::string& title, const std::string& value, bool warning = false)
    {
        auto r = new Row(title, Row::Kind::Fact);
        r->setValue(value);
        r->setWarning(warning);
        add(r);
    }
};

// --- Advanced ----------------------------------------------------------------

class AdvancedPage : public SettingsPage
{
  public:
    explicit AdvancedPage(std::shared_ptr<Model> model) : SettingsPage(model)
    {
        // The list starts with Off (O2N_LOG_OFF, -1).
        addChoice(o2n::ui::tr("o2n/game/log_detail"), {[] { return Choices{o2n::ui::tr("o2n/opt/label/off"), o2n::ui::tr("o2n/game/errors_only"), o2n::ui::tr("o2n/game/normal"), o2n::ui::tr("o2n/game/debug"), o2n::ui::tr("o2n/game/everything")}; },
                                 [](const O2nConfig& c) { return c.log_level + 1; },
                                 [this](int i) {
                                     m->cfg.log_level = i - 1;
                                     m->cfg.log_level_set = true;
                                 }});
        addToggle(o2n::ui::tr("o2n/game/diagnostics"), &O2nConfig::diagnostics, o2n::ui::tr("o2n/release/tests_and_gpu_timings_in_the_log_slow"));
        addToggle(o2n::ui::tr("o2n/game/draw_timing"), &O2nConfig::draw_timing,
                  o2n::ui::tr("o2n/release/times_every_draw_now_and_then_slow"));
        addToggle(o2n::ui::tr("o2n/game/glitch_capture"), &O2nConfig::draw_dump_sticks,
                  o2n::ui::tr("o2n/release/press_both_sticks_at_a_glitch_to_save_it"));
        addTrace(o2n::ui::tr("o2n/game/svc_log"), &O2nConfig::svc_trace);
        addTrace(o2n::ui::tr("o2n/game/ipc_log"), &O2nConfig::ipc_trace);
        addChoice(o2n::ui::tr("o2n/game/start_mode"), {[] { return Choices{o2n::ui::tr("o2n/game/self_test"), o2n::ui::tr("o2n/game/load_only"), o2n::ui::tr("o2n/game/normal")}; },
                                 [](const O2nConfig& c) { return (int)c.boot_stop; },
                                 [this](int i) { m->cfg.boot_stop = (O2nBootStop)i; },
                                 [] { return o2n::ui::tr("o2n/release/only_normal_starts_the_game"); }});
        addChoice(o2n::ui::tr("o2n/game/stop_errors"),
                  {[] {
                       Choices v;
                       for (uint32_t i = 0; i < o2n_retry_choice_count(); i++) {
                           uint32_t n = o2n_retry_choice_value(i);
                           v.push_back(n ? o2n::ui::tr("o2n/release/after") + std::to_string(n) : o2n::ui::tr("o2n/opt/label/off"));
                       }
                       return v;
                   },
                   [](const O2nConfig& c) { return (int)o2n_retry_choice_index(c.retry_stop); },
                   [this](int i) { m->cfg.retry_stop = o2n_retry_choice_value((uint32_t)i); },
                   [] { return o2n::ui::tr("o2n/release/closes_the_game_after_this_many_errors_in_a_row"); }});
        refresh();

        group("");
        auto r = new Row(o2n::ui::tr("o2n/release/reset_all_settings"), Row::Kind::Danger);
        r->setHelp(o2n::ui::tr("o2n/release/only_for_this_game"));
        r->onPress([this] {
            confirm(
                o2n::ui::tr("o2n/release/reset_all_settings_2"), "", o2n::ui::tr("o2n/game/reset"), [this] { reset(); }, true);
        });
        add(r);
    }

  private:
    void addTrace(const std::string& title, O2nTraceMode O2nConfig::*mode)
    {
        addChoice(title, {[] { return Choices{o2n::ui::tr("o2n/opt/label/off"), o2n::ui::tr("o2n/game/trace_first"), o2n::ui::tr("o2n/game/trace_all")}; },
                          [mode](const O2nConfig& c) { return (int)(c.*mode); },
                          [this, mode](int i) { m->cfg.*mode = (O2nTraceMode)i; },
                          [] { return o2n::ui::tr("o2n/release/first_a_few_calls_of_each_kind_all_every_call_slow"); }});
    }

    // Its settings.ini is deleted: it starts as after a fresh install.
    void reset()
    {
        if (!o2n_config_reset(&m->cfg, m->loaded, m->path.c_str())) {
            alert(o2n::ui::tr("o2n/game/reset_failed"), o2n::ui::tr("o2n/release/check_the_sd_card_then_try_again"));
            return;
        }
        m->framegenDefault(m->cfg);
        std::memcpy(&m->saved, &m->cfg, sizeof(m->cfg));
        refresh();
        toast(o2n::ui::tr("o2n/game/reset_done"));
    }
};
}

Tabs* gameTabs(int index, bool first)
{
    auto m = std::make_shared<Model>(index);
    auto tabs = new Tabs();
    tabs->add(o2n::ui::tr("o2n/game/graphics"), [m] { return new GraphicsPage(m); });
    tabs->add(categoryGame(), [m] { return new OptionsPage(m); });
    tabs->add(o2n::ui::tr("o2n/release/performance"), [m] { return new PerformancePage(m); });
    tabs->add(o2n::ui::tr("o2n/game/extras"), [m] { return new ExtrasPage(m); });
    tabs->add(categoryFiles(), [m] { return new FilesPage(m); });
    tabs->add(o2n::ui::tr("o2n/release/advanced"), [m] { return new AdvancedPage(m); });
    if (first) {
        tabs->separate();
        addAppTabs(tabs);
    }
    return tabs;
}
}
