/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GAME_LIBRARY_H_
#define XENIA_UI_IOS_GAME_LIBRARY_H_

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "xenia/app/game_identity.h"
#include "xenia/ui/ios/app/windowed_app_context_ios.h"
#include "xenia/xbox.h"

namespace xe {
namespace ui {

struct IOSDiscoveredGame {
  // Indie games share the XNA launcher's update.
  uint32_t content_title_id() const;

  std::filesystem::path path;
  std::string title;
  xe::app::GameTitleSource title_source = xe::app::GameTitleSource::kFileName;
  IOSGameSystem system = IOSGameSystem::kXbox360;
  // An original Xbox game, which the console's own Xbox emulator runs: found by
  // its default.xbe.
  bool original_xbox = false;
  XContentType content_type = XContentType::kInvalid;
  std::string content_type_name;
  uint32_t title_id = 0;
  uint32_t media_id = 0;
  uint8_t disc_number = 0;
  uint8_t disc_count = 0;
  bool install_disc = false;
  std::vector<uint8_t> icon_data;
  bool has_compat_info = false;
  std::string compat_status;
  std::string compat_perf;
  std::string compat_notes;
  bool has_installed_content = false;
  bool is_external = false;
  std::string external_location_name;
  struct Disc {
    std::filesystem::path path;
    std::string label;
    bool is_external = false;
    bool has_imported_source = false;
    bool has_external_source = false;
    std::string source_label;
    uint32_t media_id = 0;
    uint8_t disc_number = 0;
    uint8_t disc_count = 0;
    bool install_disc = false;
  };
  std::vector<Disc> discs;
};

std::string ToLowerAsciiCopy(std::string value);
bool IsISOPath(const std::filesystem::path& path);
bool IsZarPath(const std::filesystem::path& path);
bool IsDefaultXexPath(const std::filesystem::path& path);
bool IsDefaultXbePath(const std::filesystem::path& path);
bool IsLikelyGodContainerFile(const std::filesystem::path& path);
// Ranks a game container by preferred format (lower = preferred): ZAR, GOD,
// ISO, then folder/loose. Single source of truth for both the library merge
// (pick the best copy to keep) and the disc list sort.
int IOSDiscFormatPriority(const std::filesystem::path& path);
bool IsIOSLaunchableContentType(XContentType content_type);
std::string IOSContentTypeDisplayName(XContentType content_type);
void SortDiscoveredGames(std::vector<IOSDiscoveredGame>* games);
std::string FormatTitleID(uint32_t title_id);
std::string NormalizeGameTitleForUI(const std::string& title);
// The discs the game has, however many copies of each.
uint32_t IOSDiscCount(const IOSDiscoveredGame& game);
// Takes a better name than the game has (see ImproveGameTitle).
void ImproveIOSGameTitle(IOSDiscoveredGame* game, const std::string& title,
                         xe::app::GameTitleSource source);
void EnsureDiscoveredGameDiscList(IOSDiscoveredGame* game);
void MergeDiscoveredGameDisc(IOSDiscoveredGame* game,
                             const IOSDiscoveredGame& disc_game);
// Reads the titles in the executables of the games on this device (not on a
// server) that weren't read before, once per version of each file, and keeps
// them for BuildDiscoveredGameFromPath and NameIOSLocalGameFromMemory. on_named
// gets each game whose name changed. Stops early when |stop| is set. Returns
// the reads. Blocks: call it on a low-priority queue.
size_t FillIOSLocalGameNames(
    const std::vector<IOSDiscoveredGame>& games, const std::atomic<bool>& stop,
    const std::function<void(const IOSDiscoveredGame& named)>& on_named);

// A local game's own name, if FillIOSLocalGameNames read it for this version
// of its file.
void NameIOSLocalGameFromMemory(IOSDiscoveredGame* game);

bool BuildDiscoveredGameFromPath(const std::filesystem::path& path,
                                 IOSDiscoveredGame* game_out);

// A server game's own name, if FillIOSServerGameNames read it for this version
// of its file (size and time as listed). Asks the server nothing.
void NameIOSServerGameFromMemory(IOSDiscoveredGame* game, uint64_t size,
                                 int64_t modified_ns);

// A game on a server with its file's size and time as listed.
struct IOSServerGameFile {
  IOSDiscoveredGame game;
  uint64_t size = 0;
  int64_t modified_ns = 0;
};

// Reads the own name of each server game the title database doesn't name,
// once per version of its file, one game at a time; the names are kept for
// NameIOSServerGameFromMemory. A disc image's or package's executable is
// compressed and encrypted inside it, so the whole executable is read (at most
// 128 MB); nothing else of the game is. on_named gets each game whose name
// changed. Stops early when |stop| is set, or at a read that doesn't answer.
// Returns the reads. Blocks: call it on a low-priority queue.
size_t FillIOSServerGameNames(
    const std::vector<IOSServerGameFile>& games, const std::atomic<bool>& stop,
    const std::function<void(const IOSDiscoveredGame& named)>& on_named);

}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_IOS_GAME_LIBRARY_H_
