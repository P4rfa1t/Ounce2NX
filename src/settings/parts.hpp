// Which parts of an installed title are worth building again on the computer
// (scripts/o2n_parts.py): Update title does not bring these.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace o2n::ui
{
enum class Part
{
    Shaders,
    Movies,
    Pictures,
};

// list: the app's own facts (parts.txt in its RomFS). title: the title's
// (O2N_PARTS_NAME), "" when it has none. built, app: the Ounce2NX that built
// the title and the one of the app; a newer title's parts are not judged.
// patches: whether the shader pack holds what the app's patches of the game
// ask for; one that only an older shader compiler made does.
std::vector<Part> partsToRebuild(const std::string& list, uint64_t titleId,
                                 const std::string& title, const std::string& built,
                                 const std::string& app, bool* patches);
}
