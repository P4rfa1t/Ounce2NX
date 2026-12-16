// One game's tab: what it is, and its settings.ini as setting rows grouped
// by what they change. Every change is saved at once; the game reads it at
// its next start.
#include "i18n.hpp"

#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <vector>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

extern "C" {
#include "o2n/dump.h"
#include "o2n/npdm.h"
#include "o2n/settings_model.h"
#include "o2n/util.h"
}

namespace o2n::ui
{
namespace
{
// Localize the fixed text from settings_model.c. Profile-provided notes
// and labels pass through with their original text.
std::string modelNote(std::string_view note)
{
    const std::pair<std::string_view, std::string (*)()> fixed[] = {
        {"Lower: lighter, blurrier", [] { return tr("o2n/game/render_lower"); }},
        {"3D only, text stays sharp", [] { return tr("o2n/game/sharp_text"); }},
        {"Text gets stretched too", [] { return tr("o2n/game/stretch_text"); }},
        {"Lighter than FSR 1", [] { return tr("o2n/game/scale_lighter"); }},
        {"Sharpest, heaviest", [] { return tr("o2n/game/scale_sharpest"); }},
        {"Drops get a plain stretch", [] { return tr("o2n/game/scale_drops"); }},
        {"Plain stretch, text too", [] { return tr("o2n/game/scale_plain"); }},
        {"Render resolution is already the lowest", [] { return tr("o2n/game/render_at_minimum"); }},
        {"Must be below the render resolution", [] { return tr("o2n/game/floor_below_render"); }},
        {"Lowers 3D resolution to hold the FPS limit", [] { return tr("o2n/game/dynamic_description"); }},
        {"Needs an FPS limit", [] { return tr("o2n/game/dynamic_requires_fps"); }},
        {"Dynamic resolution is off", [] { return tr("o2n/game/dynamic_off"); }},
        {"Dynamic resolution needs an FPS limit", [] { return tr("o2n/game/floor_requires_fps"); }},
        {"Dynamic resolution aims for this", [] { return tr("o2n/game/fps_target"); }},
        {"Dynamic resolution needs a limit", [] { return tr("o2n/game/fps_missing"); }},
        {"Less memory, blurrier textures", [] { return tr("o2n/game/smaller_textures"); }},
    };
    for (const auto& [value, translate] : fixed) {
        if (note == value) {
            return translate();
        }
    }
    return std::string(note);
}

std::string renderSizeNote(const char* note)
{
    unsigned width, height, fps;
    int end = 0;
    if (std::sscanf(note, "No effect at %ux%u%n", &width, &height, &end) == 2 && !note[end]) {
        return trf("o2n/game/scale_no_effect", width, height);
    }
    if (std::sscanf(note, "Lowest resolution must be below %ux%u%n", &width, &height, &end) == 2 &&
        !note[end]) {
        return trf("o2n/game/floor_below_dimensions", width, height);
    }
    if (std::sscanf(note, "Down to %ux%u to hold %u fps%n", &width, &height, &fps, &end) == 3 &&
        !note[end]) {
        return trf("o2n/game/dynamic_target", width, height, fps);
    }
    return modelNote(note);
}

const uint32_t FOURTH_CORE_VALUE[] = {0, 2, 1};

class GameTab : public Page
{
  public:
    explicit GameTab(int index) : index(index)
    {
        Game& g = games()[index];
        path = g.settingsPath();
        o2n_config_load(&cfg, path.c_str());
        gi = g.info.get();
        giLoaded = g.hasInfo ? gi : nullptr;
        if (g.hasInfo) {
            o2n_config_game_defaults(&cfg, gi);
        }
        // Choices for options the game no longer declares are dropped (only
        // when its game.ini loaded, so a missing file loses nothing).
        if (g.hasInfo) {
            o2n_config_prune_options(&cfg, gi);
        }
        nrows = g.hasInfo ? o2n_option_rows(gi, rows, O2N_OPTION_MAX) : 0;
        build(g);
        refreshAll();
    }

  private:
    int index;
    std::string path;
    O2nConfig cfg;
    const O2nGameInfo* gi;
    const O2nGameInfo* giLoaded = nullptr; // gi when its game.ini loaded
    O2nOptionRow rows[O2N_OPTION_MAX];
    uint32_t nrows = 0;
    std::deque<Setting> settings; // rows keep references to their own element

    void refreshAll()
    {
        for (Setting& s : settings) {
            s.refresh();
        }
    }

    void save()
    {
        if (!o2n_config_save(&cfg, path.c_str())) {
            alert(tr("o2n/game/save_failed"), trf("o2n/system/write_failed", path));
        }
        refreshAll();
    }

    void build(Game& g)
    {
        content->addView(hero(g));
        // No End button: a game ended from here (pm:shell) makes the system
        // say "The software was closed because an error occurred". The
        // HOME menu's own close does not. System keeps its
        // End button for a game stuck after that close.
        if (runningGame() == index) {
            auto c = card();
            c->setMarginTop(16);
            c->setBorderColor(color::warn());
            c->addView(text(tr("o2n/game/running"), 20, color::warn()));
            auto n = note(tr("o2n/game/close_game"));
            n->setMarginTop(4);
            c->addView(n);
            content->addView(c);
        }

        // Graphics: the render resolution (both modes), how it reaches the
        // screen, the FPS limit, dynamic resolution and its floor, the
        // texture size, then the game's other shader swaps.
        content->addView(section(tr("o2n/game/graphics")));
        bool sized = g.hasInfo && o2n_graphics_rows(gi);
        if (sized) {
            addRenderRow();
            addUpscaleRow();
        }
        addFpsRow();
        if (sized && o2n_dynamic_rows(gi)) {
            addDynamicRow();
            addFloorRow();
        }
        addTextureRow();
        addBool(simplifiedChinese() ? "内存压缩" : "RAM compression", &cfg.ram_compression,
                simplifiedChinese() ? "释放更多内存，可能出现短暂停顿" : "More free memory, short pauses");
        addSelector(tr("o2n/game/vibration"),
                    {tr("o2n/game/vibration_on"), tr("o2n/game/vibration_half"),
                     tr("o2n/game/vibration_low"), tr("o2n/game/vibration_soft"),
                     tr("o2n/game/off")},
                    [this] { return (int)cfg.vibration; },
                    [this](int i) { cfg.vibration = (uint32_t)i; },
                    [] { return std::string(tr("o2n/game/vibration_help")); });
        addFourthCore();
        for (uint32_t r = 0; r < nrows; r++) {
            if (rows[r].swaps) {
                addOptionRow(r);
            }
        }

        bool other = false;
        for (uint32_t r = 0; r < nrows; r++) {
            other |= !rows[r].swaps;
        }
        if (other) {
            content->addView(section(tr("o2n/game/options")));
            for (uint32_t r = 0; r < nrows; r++) {
                if (!rows[r].swaps) {
                    addOptionRow(r);
                }
            }
        }

        content->addView(section(tr("o2n/game/extras")));
        addBool(tr("o2n/game/overlay"), &cfg.overlay, tr("o2n/game/overlay_note"));
        addBool(tr("o2n/game/recording"), &cfg.video_capture, tr("o2n/game/recording_note"));

        content->addView(section(tr("o2n/game/troubleshooting")));
        addBool(tr("o2n/game/diagnostics"), &cfg.diagnostics,
                tr("o2n/game/diagnostics_note"));
        addBool(tr("o2n/game/draw_timing"), &cfg.draw_timing,
                tr("o2n/game/draw_timing_note"));
        addBool(tr("o2n/game/glitch_capture"), &cfg.draw_dump_sticks,
                tr("o2n/game/glitch_note"));
        addLogLevel();
        addTrace(tr("o2n/game/svc_log"), &cfg.svc_trace);
        addTrace(tr("o2n/game/ipc_log"), &cfg.ipc_trace);
        addBootStop();
        addRetryStop();

        content->addView(section(tr("o2n/game/reset")));
        content->addView(resetCard(g));

        content->addView(section(tr("o2n/game/details")));
        content->addView(details(g));

        // Not while the game runs: its files are open.
        if (runningGame() != index) {
            content->addView(section(tr("o2n/remove/action")));
            content->addView(removeCard(index));
        }
    }

    brls::View* hero(Game& g)
    {
        auto c = card();
        auto top = row();
        top->setJustifyContent(brls::JustifyContent::SPACE_BETWEEN);
        auto name = text(g.displayName(), 28);
        name->setSingleLine(true);
        name->setShrink(1);
        top->addView(name);
        brls::Box* state = !g.hasInfo              ? pill(tr("o2n/game/not_set_up"), color::bad())
                           : runningGame() == index ? pill(tr("o2n/game/running"), color::warn())
                                                    : pill(tr("o2n/game/installed"), color::good());
        state->setShrink(0);
        state->setMarginLeft(16);
        top->addView(state);
        c->addView(top);
        auto s = note(g.hasInfo ? trf("o2n/game/title_id", hex16(g.info->title_id))
                                : tr("o2n/game/missing_ini"),
                      17);
        s->setMarginTop(4);
        c->addView(s);
        return c;
    }

    bool antiAliasing(const O2nOptionRow* row) const
    {
        return row->group && std::string_view(gi->option[row->member[0]].name).rfind("aa:", 0) == 0;
    }

    void addOptionRow(uint32_t r)
    {
        settings.emplace_back();
        Setting& s = settings.back();
        char title[96];
        o2n_option_row_title(gi, &rows[r], title, sizeof(title));
        const O2nOptionRow* row = &rows[r];
        if (!row->group) {
            auto cell = new brls::BooleanCell();
            cell->init(title, o2n_option_row_choice(gi, &cfg, row) != 0, [this, row](bool on) {
                if (!o2n_option_row_set(gi, &cfg, row, on ? 1 : 0)) {
                    noRoom();
                }
                save();
            });
            s.cell = cell;
            s.refresh = [this, row, cell, &s] {
                cell->setOn(o2n_option_row_choice(gi, &cfg, row) != 0, false);
                char n[256];
                o2n_option_row_note(gi, &cfg, row, n, sizeof(n));
                setNote(s, n);
            };
        } else {
            auto cell = new brls::SelectorCell();
            cell->init(antiAliasing(row) ? tr("o2n/game/anti_aliasing") : title, choices(row), o2n_option_row_choice(gi, &cfg, row), [this, row](int c) {
                if (!o2n_option_row_set(gi, &cfg, row, c)) {
                    noRoom();
                }
                save();
            });
            s.cell = cell;
            s.refresh = [this, row, cell, &s] {
                cell->setData(choices(row));
                cell->setSelection(o2n_option_row_choice(gi, &cfg, row), true);
                char n[256];
                o2n_option_row_note(gi, &cfg, row, n, sizeof(n));
                setNote(s, n);
            };
        }
        addSetting(content, s);
    }

    std::vector<std::string> choices(const O2nOptionRow* row)
    {
        std::vector<std::string> v;
        for (uint32_t c = 0; c < o2n_option_row_choices(row); c++) {
            char t[64];
            o2n_option_row_value(gi, &cfg, row, (int)c, t, sizeof(t));
            if (c == 0 && row->none_member < 0) {
                v.push_back(tr("o2n/game/default"));
            } else if (antiAliasing(row) && std::strcmp(t, "Forced SMAA 1x") == 0) {
                v.push_back(tr("o2n/game/forced_smaa"));
            } else if (antiAliasing(row) && std::strcmp(t, "Forced SMAA 1x Fast") == 0) {
                v.push_back(tr("o2n/game/forced_smaa_fast"));
            } else if (antiAliasing(row) && std::strcmp(t, "Forced FXAA") == 0) {
                v.push_back(tr("o2n/game/forced_fxaa"));
            } else if (antiAliasing(row) && std::strcmp(t, "FXAA 3.11 Console") == 0) {
                v.push_back(tr("o2n/game/fxaa_console"));
            } else if (antiAliasing(row) && std::strcmp(t, "Game's choice") == 0) {
                v.push_back(tr("o2n/game/game_antialiasing"));
            } else if (antiAliasing(row) && std::strcmp(t, "Off") == 0) {
                v.push_back(tr("o2n/game/off"));
            } else {
                v.push_back(t);
            }
        }
        return v;
    }

    void addFpsRow()
    {
        settings.emplace_back();
        Setting& s = settings.back();
        std::vector<std::string> v;
        for (uint32_t i = 0; i < o2n_fps_choice_count(giLoaded); i++) {
            uint32_t f = o2n_fps_choice_value(giLoaded, i);
            v.push_back(f ? trf("o2n/game/fps", f) : tr("o2n/game/off"));
        }
        auto cell = new brls::SelectorCell();
        cell->init(tr("o2n/game/fps_limit"), v, (int)o2n_fps_choice_index(giLoaded, cfg.fps_limit),
                   [this](int i) {
                       cfg.fps_limit = o2n_fps_choice_value(giLoaded, (uint32_t)i);
                       save();
                   });
        s.cell = cell;
        s.refresh = [this, cell, &s] {
            cell->setSelection((int)o2n_fps_choice_index(giLoaded, cfg.fps_limit), true);
            setNote(s, modelNote(o2n_fps_note(giLoaded, &cfg)));
        };
        addSetting(content, s);
    }

    // A selector of the Graphics rows: its choices, the current one, what a
    // choice sets, its note and whether it does nothing now (warning colour).
    void addGraphicsRow(const std::string& title, std::vector<std::string> values,
                        std::function<int()> get, std::function<void(int)> set,
                        std::function<void(char*, size_t)> about, std::function<bool()> idle)
    {
        settings.emplace_back();
        Setting& s = settings.back();
        auto cell = new brls::SelectorCell();
        cell->init(title, values, get(), [this, set](int i) {
            set(i);
            save();
        });
        s.cell = cell;
        s.refresh = [cell, get, about, idle, &s] {
            cell->setSelection(get(), true);
            bool off = idle();
            cell->setDetailTextColor(off ? color::warn() : color::accent());
            char n[256];
            about(n, sizeof(n));
            setNote(s, renderSizeNote(n), off ? color::warn() : color::secondary());
        };
        addSetting(content, s);
    }

    std::vector<std::string> sizes(uint32_t first)
    {
        std::vector<std::string> v;
        O2nSize list[O2N_RENDER_SIZE_MAX];
        uint32_t n = o2n_render_sizes(gi, list, O2N_RENDER_SIZE_MAX);
        for (uint32_t i = first; i < n; i++) {
            char t[16];
            o2n_size_text(gi, i, t, sizeof(t));
            v.push_back(t);
        }
        return v;
    }

    void addRenderRow()
    {
        addGraphicsRow(
            tr("o2n/game/render_resolution"), sizes(0), [this] { return (int)o2n_render_choice(gi, &cfg); },
            [this](int i) { o2n_render_set(gi, &cfg, (uint32_t)i); },
            [this](char* n, size_t sz) { o2n_render_note(gi, &cfg, n, sz); },
            [] { return false; });
    }

    void addUpscaleRow()
    {
        std::vector<std::string> v;
        for (uint32_t i = 0; i < o2n_upscale_choices(gi); i++) {
            char t[64];
            o2n_upscale_value(gi, i, t, sizeof(t));
            if (!i) {
                v.push_back(gi->upscale_group[0] ? tr("o2n/game/none") : tr("o2n/game/bilinear"));
            } else if (std::strcmp(t, "Bilinear") == 0) {
                v.push_back(tr("o2n/game/bilinear"));
            } else if (std::strcmp(t, "Bilinear + sharpening") == 0) {
                v.push_back(tr("o2n/game/bilinear_sharp"));
            } else if (std::strcmp(t, "Bicubic") == 0) {
                v.push_back(tr("o2n/game/bicubic"));
            } else if (std::strcmp(t, "FSR 1 (EASU-only)") == 0) {
                v.push_back(tr("o2n/game/easu"));
            } else if (std::strcmp(t, "5-Tap Catmull-Rom") == 0) {
                v.push_back(tr("o2n/game/catmull_rom"));
            } else if (std::strcmp(t, "5-Tap Catmull-Rom + Sharp") == 0) {
                v.push_back(tr("o2n/game/catrom_sharp"));
            } else if (std::strcmp(t, "AMD CAS") == 0) {
                v.push_back(tr("o2n/game/cas"));
            } else {
                v.push_back(t);
            }
        }
        addGraphicsRow(
            tr("o2n/game/upscaling"), v, [this] { return (int)o2n_upscale_choice(gi, &cfg); },
            [this](int i) { o2n_upscale_set(gi, &cfg, (uint32_t)i); },
            [this](char* n, size_t sz) { o2n_upscale_note(gi, &cfg, n, sz); },
            [this] { return o2n_upscale_inactive(gi, &cfg); });
    }

    // A toggle: when on but idle, only its note takes the warning colour
    // (the cell's own on/off text sets its colour after each toggle).
    void addDynamicRow()
    {
        settings.emplace_back();
        Setting& s = settings.back();
        auto cell = new brls::BooleanCell();
        cell->init(tr("o2n/game/dynamic_resolution"), cfg.dynamic, [this](bool on) {
            cfg.dynamic = on;
            save();
        });
        s.cell = cell;
        s.refresh = [this, cell, &s] {
            cell->setOn(cfg.dynamic, false);
            char n[256];
            o2n_dynamic_note(gi, &cfg, n, sizeof(n));
            setNote(s, renderSizeNote(n),
                    o2n_dynamic_inactive(gi, &cfg) ? color::warn() : color::secondary());
        };
        addSetting(content, s);
    }

    void addFloorRow()
    {
        addGraphicsRow(
            tr("o2n/game/lowest_resolution"), sizes(1), [this] { return (int)o2n_floor_choice(gi, &cfg); },
            [this](int i) { o2n_floor_set(gi, &cfg, (uint32_t)i); },
            [this](char* n, size_t sz) { o2n_floor_note(gi, &cfg, n, sz); },
            [this] { return o2n_floor_inactive(gi, &cfg); });
    }

    void addTextureRow()
    {
        std::vector<std::string> v;
        for (uint32_t i = 0; i < o2n_texture_choices(); i++) {
            char t[16];
            o2n_texture_value(i, t, sizeof(t));
            v.push_back(i ? t : tr("o2n/game/full"));
        }
        addGraphicsRow(
            tr("o2n/game/texture_size"), v, [this] { return (int)o2n_texture_choice(&cfg); },
            [this](int i) { o2n_texture_set(&cfg, (uint32_t)i); },
            [this](char* n, size_t sz) { o2n_texture_note(&cfg, n, sz); },
            [] { return false; });
    }

    void addBool(const std::string& title, bool* value, const std::string& about)
    {
        settings.emplace_back();
        Setting& s = settings.back();
        auto cell = new brls::BooleanCell();
        cell->init(title, *value, [this, value](bool on) {
            *value = on;
            save();
        });
        s.cell = cell;
        s.refresh = [cell, value, about, &s] {
            cell->setOn(*value, false);
            setNote(s, about);
        };
        addSetting(content, s);
    }

    void addSelector(const std::string& title, std::vector<std::string> values,
                     std::function<int()> get, std::function<void(int)> set,
                     std::function<std::string()> about)
    {
        settings.emplace_back();
        Setting& s = settings.back();
        auto cell = new brls::SelectorCell();
        cell->init(title, values, get(), [this, set](int i) {
            set(i);
            save();
        });
        s.cell = cell;
        s.refresh = [cell, get, about, &s] {
            cell->setSelection(get(), true);
            setNote(s, about());
        };
        addSetting(content, s);
    }

    void addFourthCore()
    {
        addSelector(simplifiedChinese() ? "第 4 个 CPU 核心" : "4th CPU core",
                    {tr("o2n/game/off"), simplifiedChinese() ? "仅服务" : "Service",
                     simplifiedChinese() ? "开启" : "On"},
                    [this] {
                        for (int i = 0; i < (int)std::size(FOURTH_CORE_VALUE); i++) {
                            if (FOURTH_CORE_VALUE[i] == cfg.fourth_core) {
                                return i;
                            }
                        }
                        return 0;
                    },
                    [this](int i) {
                        cfg.fourth_core = FOURTH_CORE_VALUE[i];
                        cfg.fourth_core_set = true;
                    },
                    [] { return std::string(); });
    }

    void addLogLevel()
    {
        /* The list starts with Off (O2N_LOG_OFF, -1). */
        addSelector(tr("o2n/game/log_detail"),
                    {tr("o2n/game/off"), tr("o2n/game/errors_only"), tr("o2n/game/normal"),
                     tr("o2n/game/debug"), tr("o2n/game/everything")},
                    [this] { return cfg.log_level + 1; },
                    [this](int i) { cfg.log_level = i - 1; },
                    [] {
                        return std::string(tr("o2n/game/no_logs"));
                    });
    }

    void addTrace(const std::string& title, O2nTraceMode* mode)
    {
        addSelector(title, {tr("o2n/game/off"), tr("o2n/game/trace_first"), tr("o2n/game/trace_all")}, [mode] { return (int)*mode; },
                    [mode](int i) { *mode = (O2nTraceMode)i; },
                    [] {
                        return std::string(tr("o2n/game/trace_note"));
                    });
    }

    void addBootStop()
    {
        addSelector(tr("o2n/game/start_mode"),
                    {tr("o2n/game/self_test"), tr("o2n/game/load_only"), tr("o2n/game/normal")},
                    [this] { return (int)cfg.boot_stop; },
                    [this](int i) { cfg.boot_stop = (O2nBootStop)i; },
                    [] { return std::string(); });
    }

    void addRetryStop()
    {
        std::vector<std::string> v;
        for (uint32_t i = 0; i < o2n_retry_choice_count(); i++) {
            uint32_t n = o2n_retry_choice_value(i);
            v.push_back(n ? trf("o2n/game/retry_count", n) : tr("o2n/game/off"));
        }
        addSelector(tr("o2n/game/stop_errors"), v,
                    [this] { return (int)o2n_retry_choice_index(cfg.retry_stop); },
                    [this](int i) { cfg.retry_stop = o2n_retry_choice_value((uint32_t)i); },
                    [this] {
                        return std::string(cfg.retry_stop
                                               ? tr("o2n/game/retry_note")
                                               : "");
                    });
    }

    brls::View* details(Game& g)
    {
        auto c = card();
        char err[160];
        static O2nDump d;
        std::string lines = trf("o2n/game/folder", g.folder);
        if (o2n_dump_discover(g.dir().c_str(), &d, err, sizeof(err)) != 0) {
            lines += '\n' + trf("o2n/game/game_files", err);
        } else {
            lines += '\n' + trf("o2n/game/dump_details", d.exefs_version,
                                d.romfs[0] ? tr("o2n/game/found") : tr("o2n/game/missing"));
            for (uint32_t k = 0; k < d.module_count; k++) {
                lines += std::string(" ") + d.modules[k];
            }
            std::string np = std::string(d.exefs) + "/main.npdm";
            static uint8_t buf[0x4000];
            FILE* f = std::fopen(np.c_str(), "rb");
            size_t n = f ? std::fread(buf, 1, sizeof(buf), f) : 0;
            if (f) {
                std::fclose(f);
            }
            O2nNpdm npdm;
            if (n && o2n_npdm_parse(buf, n, &npdm, err, sizeof(err)) == 0) {
                lines += '\n' + trf("o2n/game/npdm", npdm.switch2 ? "Switch 2" : "Switch 1",
                                    npdm.main_priority, npdm.main_core, npdm.main_stack_size);
            } else {
                lines += '\n' + trf("o2n/game/npdm_error", n ? err : tr("o2n/game/cannot_read"));
            }
        }
        c->addView(note(lines, 17));
        return c;
    }

    // Every setting of the game back to its default: its settings.ini is
    // deleted, so it starts as after a fresh install (o2n_config_reset).
    brls::View* resetCard(Game& g)
    {
        auto c = card();
        c->addView(note(tr("o2n/game/reset_help"), 17));
        auto buttons = row();
        buttons->setMarginTop(14);
        auto b = button(tr("o2n/game/reset_defaults"), ButtonKind::Plain, [this, name = g.displayName()] {
            confirm(
                trf("o2n/game/reset_confirm", name), tr("o2n/game/reset"),
                [this] {
                    if (!o2n_config_reset(&cfg, giLoaded, path.c_str())) {
                        alert(tr("o2n/game/reset_failed"), trf("o2n/game/reset_delete_failed", path));
                        return;
                    }
                    refreshAll();
                    toast(tr("o2n/game/reset_done"));
                },
                true);
        });
        b->setWidth(240);
        buttons->addView(b);
        c->addView(buttons);
        return c;
    }

    void noRoom()
    {
        alert(tr("o2n/game/too_many_options"), trf("o2n/game/options_limit", O2N_OPTION_MAX));
    }

};
}

brls::View* makeGameTab(int index)
{
    return new GameTab(index);
}
}
