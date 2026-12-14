/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_APP_GAME_IDENTITY_H_
#define XENIA_APP_GAME_IDENTITY_H_

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

// What a game library shows for a game: its name and how many discs it has.

namespace xe {
namespace app {

// Where a game's name came from, worst first.
enum class GameTitleSource : uint8_t {
  kFileName,       // The file's or folder's name: nothing else is known.
  kCompatList,     // The compatibility list's entry for the title ID.
  kCertificate,    // An original Xbox executable's, which may be shortened.
  kTitleDatabase,  // The embedded title database, by title ID.
  kPackage,        // The package header's.
  kGame,           // The game's own, in its default.xex, in the console
                   // language: what it reports when it runs.
};

// A name that is a file's or an executable's rather than a game's, or a
// placeholder such as "default".
bool IsFileLikeGameTitle(std::string_view name);

// Takes |candidate| if it is a better name than |title|. Only the file name
// itself may look like one. Of two names from one source the smaller (bytes)
// stays, so the result doesn't depend on the order the copies were found in.
bool ImproveGameTitle(std::string& title, GameTitleSource& source,
                      std::string_view candidate,
                      GameTitleSource candidate_source);

// One launchable copy of a game.
struct GameDiscCopy {
  uint32_t media_id = 0;
  uint8_t disc_number = 0;
  uint8_t disc_count = 0;
  // An installed or downloaded package, whose media ID can't be compared with
  // a disc's.
  bool package = false;
  bool install_disc = false;
};

// The discs a set of copies holds. A disc image, its archive, its extracted
// folder and its installed package are one disc.
uint32_t CountGameDiscs(std::span<const GameDiscCopy> copies);

// An install disc runs under a placeholder title ID and carries packages of the
// game it installs. That game's title ID, or 0 if |default_xex| isn't one.
uint32_t FindInstallDiscTitleId(const std::filesystem::path& default_xex,
                                uint32_t disc_title_id);

}  // namespace app
}  // namespace xe

#endif  // XENIA_APP_GAME_IDENTITY_H_
