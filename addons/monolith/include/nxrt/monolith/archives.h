// SPDX-License-Identifier: GPL-3.0-or-later
// Mods for games whose files are in Monolith Soft's archives (the Xenoblade Chronicles games). A port links nxrt_monolith and calls
// install_archives() in its register_game. What a mod folder may then hold, on top of plain romfs files:
//   romfs/<path>                    a file of the main archive (bf2 / bf3) is replaced in place, no repacking. A Switch 1 model gets the
//                                   Switch 2 build's shaders ([mods] wismt_strict, wismt_donor)
//   romfs/bf2.arh, .ard/append.bin  a changed index and the data appended to the archive; several mods are merged
//   .ard/<name>.rec                 a ready-made archive record
//   .ard/<archive>/<offset>.bin     bytes that replace those of /<archive>.ard at a hexadecimal offset
//   wardrobe/                       costume mods mounted into free model slots
#pragma once
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace nxrt::monolith {

void install_archives();

// What the last build of the game's files found: costumes the mods replace {"bl/bl150201", mod folder} and those mounted into new slots
// {source model, slot model, folder}.
const std::vector<std::pair<std::string, std::string>>& costume_mods();
const std::vector<std::array<std::string, 3>>& wardrobe_mods();

}  // namespace nxrt::monolith
