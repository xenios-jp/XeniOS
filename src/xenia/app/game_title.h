/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_APP_GAME_TITLE_H_
#define XENIA_APP_GAME_TITLE_H_

#include <filesystem>
#include <string>

#include "xenia/xbox.h"

namespace xe {
namespace app {

// The name a game gives itself, in |language| or the nearest one it has: the
// title in the resource database of its default.xex, which is also what it
// reports when it runs. |game| is a disc image, a zarchive, a package (Games
// on Demand, Xbox Live Arcade) or an extracted disc's default.xex. Empty if
// none of those has such a name.
std::string ReadGameTitle(const std::filesystem::path& game,
                          XLanguage language);

}  // namespace app
}  // namespace xe

#endif  // XENIA_APP_GAME_TITLE_H_
