#include <bit>
#include <vector>

#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include "live.h"
#include "storage.h"

namespace o2n::cheats {

namespace {

using tsl::elm::CategoryHeader;
using tsl::elm::List;
using tsl::elm::ListItem;
using tsl::elm::OverlayFrame;
using tsl::elm::Element;

unsigned showGeneration = 0;

class GamePage : public tsl::Gui {
protected:
    explicit GamePage(const std::string &folder) : folder(folder)
    {
        opened = o2n_cheats_open(O2N_CHEATS_SD, folder.c_str(), &profile);
    }

    ~GamePage() override
    {
        o2n_cheats_free_profile(&profile);
    }

    Element *frame(const char *subtitle, List *list) const
    {
        auto *result = new OverlayFrame(opened == O2N_CHEATS_OK ? profile.name : "O2N-Cheats",
                                        subtitle);
        result->setContent(list);
        return result;
    }

    std::string folder;
    O2nCheatProfile profile{};
    O2nCheatsResult opened;
};

class DiskPage final : public GamePage {
public:
    explicit DiskPage(const std::string &folder) : GamePage(folder) {}

    Element *createUI() override
    {
        auto *list = new List();
        const char *text = o2n_cheats_error_text(opened);
        if (opened == O2N_CHEATS_OK) {
            int different = 0;
            O2nCheatsResult loaded = o2n_cheats_load_sd(O2N_CHEATS_SD, folder.c_str(), &profile,
                                                       selection, &different);
            if (loaded != O2N_CHEATS_OK) {
                text = o2n_cheats_error_text(loaded);
            } else {
                text = different ? "基础与更新配置不同，保存时同步。" : "选择档位，保存后重启游戏。";
            }
        }
        status = new CategoryHeader(text);
        list->addItem(status);
        if (opened == O2N_CHEATS_OK) {
            for (unsigned i = 0; i < profile.count; ++i) {
                auto &entry = profile.entries[i];
                bool hasPatch = std::any_of(entry.levels + 1, entry.levels + entry.count,
                                            [](const auto &level) { return level.body != nullptr; });
                if (!hasPatch) {
                    continue;
                }
                auto *item = new ListItem(entry.name, entry.levels[selection[i]].label);
                rows[i] = item;
                item->setClickListener([this, i](u64 keys) {
                    if (!(keys & HidNpadButton_A)) {
                        return false;
                    }
                    const auto &entry = profile.entries[i];
                    unsigned next = selection[i];
                    do {
                        next = (next + 1) % entry.count;
                    } while (next && !entry.levels[next].body);
                    selection[i] = static_cast<unsigned char>(next);
                    rows[i]->setValue(entry.levels[next].label);
                    status->setText("按「保存区块」写入 SD 卡。");
                    return true;
                });
                list->addItem(item);
            }
            auto *save = new ListItem("保存区块");
            save->setClickListener([this](u64 keys) { return apply(keys, false); });
            list->addItem(save);
            auto *remove = new ListItem("移除区块");
            remove->setClickListener([this](u64 keys) { return apply(keys, true); });
            list->addItem(remove);
        }
        return frame("game.ini 区块模式", list);
    }

private:
    bool apply(u64 keys, bool remove)
    {
        if (!(keys & HidNpadButton_A)) {
            return false;
        }
        int recovery = 0;
        O2nCheatsResult result = o2n_cheats_save_sd(O2N_CHEATS_SD, folder.c_str(), &profile,
                                                   remove ? nullptr : selection, &recovery);
        if (remove && result == O2N_CHEATS_OK) {
            std::memset(selection, 0, sizeof(selection));
            for (unsigned i = 0; i < profile.count; ++i) {
                if (rows[i]) {
                    rows[i]->setValue(profile.entries[i].levels[0].label);
                }
            }
        }
        status->setText(recovery ? "SD 替换未完成，请重新打开检查。" :
                        o2n_cheats_error_text(result));
        return true;
    }

    O2nCheatSelection selection{};
    ListItem *rows[O2N_CHEATS_ENTRIES]{};
    CategoryHeader *status = nullptr;
};

class LivePage final : public GamePage {
public:
    explicit LivePage(const std::string &folder) : GamePage(folder) {}

    ~LivePage() override
    {
        o2n_cheats_live_reset(&live);
        o2n_cheats_live_close();
    }

    Element *createUI() override
    {
        auto *list = new List();
        status = new CategoryHeader(opened == O2N_CHEATS_OK ? "game.ini 区块模式" :
                                    o2n_cheats_error_text(opened));
        list->addItem(status);
        if (opened != O2N_CHEATS_OK) {
            return frame("O2N-Cheats", list);
        }
        auto *disk = new ListItem("设置下次启动时的档位");
        disk->setClickListener([this](u64 keys) {
            if (!(keys & HidNpadButton_A)) {
                return false;
            }
            o2n_cheats_live_reset(&live);
            o2n_cheats_live_close();
            nextPoll = {};
            tsl::changeTo<DiskPage>(folder);
            return true;
        });
        list->addItem(disk);
        for (unsigned i = 0; i < profile.count; ++i) {
            auto &entry = profile.entries[i];
            if (entry.slot < 0) {
                continue;
            }
            auto *item = new ListItem(entry.name, "等待控制块");
            rows[i] = item;
            item->setClickListener([this, i](u64 keys) { return changeLevel(i, keys); });
            list->addItem(item);
            hasSlots = true;
        }
        if (hasSlots) {
            auto *rescan = new ListItem("重新扫描控制块");
            rescan->setClickListener([this](u64 keys) {
                if (!(keys & HidNpadButton_A)) {
                    return false;
                }
                o2n_cheats_live_reset(&live);
                nextPoll = {};
                state = O2N_LIVE_UNAVAILABLE;
                return true;
            });
            list->addItem(rescan);
        }
        return frame("实时与存盘设置", list);
    }

    void update() override
    {
        if (!hasSlots) {
            return;
        }
        if (generation != showGeneration) {
            generation = showGeneration;
            o2n_cheats_live_reset(&live);
            nextPoll = {};
        }
        auto now = std::chrono::steady_clock::now();
        if (now < nextPoll) {
            return;
        }
        state = o2n_cheats_live_step(&live, &profile);
        if (state != O2N_LIVE_SCANNING) {
            nextPoll = now + std::chrono::milliseconds(600);
        }
        status->setText(state == O2N_LIVE_READY ? "实时模式（立即生效）" :
                        state == O2N_LIVE_SCANNING ? "正在扫描实时控制块…" :
                        "区块模式 · 实时控制块不可用");
        for (unsigned i = 0; i < profile.count; ++i) {
            if (!rows[i]) {
                continue;
            }
            unsigned level = currentLevel(i);
            const auto &entry = profile.entries[i];
            rows[i]->setValue(state != O2N_LIVE_READY ? "等待控制块" :
                              level == entry.count ? "未知档位" : entry.levels[level].label,
                              state != O2N_LIVE_READY);
        }
    }

private:
    unsigned currentLevel(unsigned i) const
    {
        const auto &entry = profile.entries[i];
        unsigned level = 0;
        while (level < entry.count && entry.levels[level].slot_value != live.values[entry.slot]) {
            ++level;
        }
        return level;
    }

    bool changeLevel(unsigned i, u64 keys)
    {
        if (!(keys & HidNpadButton_A) || state != O2N_LIVE_READY) {
            return false;
        }
        const auto &entry = profile.entries[i];
        unsigned current = currentLevel(i);
        unsigned next = current == entry.count ? 0 : (current + 1) % entry.count;
        if (o2n_cheats_live_write(&live, &profile, i, next)) {
            rows[i]->setValue(entry.levels[next].label);
        } else {
            status->setText("实时写入未确认，请检查控制块。");
            state = O2N_LIVE_UNAVAILABLE;
        }
        nextPoll = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
        return true;
    }

    O2nCheatLive live{};
    O2nCheatLiveState state = O2N_LIVE_UNAVAILABLE;
    ListItem *rows[O2N_CHEATS_ENTRIES]{};
    CategoryHeader *status = nullptr;
    std::chrono::steady_clock::time_point nextPoll{};
    unsigned generation = 0;
    bool hasSlots = false;
};

class GamesPage final : public tsl::Gui {
public:
    Element *createUI() override
    {
        auto *frame = new OverlayFrame("O2N-Cheats", "选择游戏");
        auto *list = new List();
        auto catalog = std::make_unique<O2nCheatCatalog>();
        O2nCheatsResult result = o2n_cheats_discover(O2N_CHEATS_SD, catalog.get());
        if (result != O2N_CHEATS_OK) {
            list->addItem(new CategoryHeader(o2n_cheats_error_text(result)));
        } else if (!catalog->count) {
            list->addItem(new CategoryHeader("未找到有效的 cheats.ini"));
        }
        if (catalog->skipped) {
            list->addItem(new CategoryHeader("载入失败或超出上限的配置", false));
        }
        for (unsigned i = 0; i < catalog->count; ++i) {
            const auto &game = catalog->games[i];
            auto *item = new ListItem(game.name, game.folder);
            item->setClickListener([folder = std::string(game.folder)](u64 keys) {
                if (!(keys & HidNpadButton_A)) {
                    return false;
                }
                tsl::changeTo<LivePage>(folder);
                return true;
            });
            list->addItem(item);
        }
        frame->setContent(list);
        return frame;
    }
};

} // namespace

class Overlay final : public tsl::Overlay {
public:
    void initServices() override { mounted = R_SUCCEEDED(fsdevMountSdmc()); }

    void exitServices() override
    {
        o2n_cheats_live_close();
        if (mounted) {
            fsdevUnmountDevice("sdmc");
        }
    }

    void onShow() override { ++showGeneration; }
    void onHide() override { o2n_cheats_live_close(); }

    std::unique_ptr<tsl::Gui> loadInitialGui() override
    {
        return std::make_unique<GamesPage>();
    }

private:
    bool mounted = false;
};

} // namespace o2n::cheats

/* The plugin UI uses Simplified Chinese on every console. Keep Tesla's
 * native shared-font renderer and select its Simplified Chinese fallback. */
extern "C" Result __wrap_setMakeLanguage(u64, SetLanguage *language)
{
    if (!language) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    *language = SetLanguage_ZHHANS;
    return 0;
}

int main(int argc, char **argv)
{
    return tsl::loop<o2n::cheats::Overlay>(argc, argv);
}
