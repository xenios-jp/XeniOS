/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LIBRARY_WALK_H_
#define XENIA_UI_IOS_LIBRARY_WALK_H_

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace xe {
namespace ui {

struct IOSLibraryWalkEntry {
  enum class Type { kFolder, kFile, kOther };
  std::filesystem::path path;
  Type type;
  bool is_symlink;
};

// The entries of one folder, as far as they can be read.
inline std::error_code ListIOSLibraryFolder(
    const std::filesystem::path& folder,
    std::vector<IOSLibraryWalkEntry>* entries) {
  std::error_code ec;
  std::filesystem::directory_iterator it(folder, ec);
  for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
    // A single unreadable entry doesn't stop the listing.
    std::error_code entry_ec;
    auto type = IOSLibraryWalkEntry::Type::kOther;
    if (it->is_directory(entry_ec)) {
      type = IOSLibraryWalkEntry::Type::kFolder;
    } else if (it->is_regular_file(entry_ec)) {
      type = IOSLibraryWalkEntry::Type::kFile;
    }
    entries->push_back({it->path(), type, it->is_symlink(entry_ec)});
  }
  return ec;
}

struct IOSLibraryWalkStats {
  size_t folders_listed = 0;
  size_t entries_seen = 0;
  size_t files_seen = 0;
  size_t folders_seen = 0;
  size_t folders_pruned = 0;
  size_t game_folders = 0;
  size_t folder_errors = 0;
  std::error_code last_error;
};

// The folders of an extracted game that can hold packages of their own, such as
// another title in Content/0000000000000000/<title ID>/<content type>.
inline bool IsIOSContentPackageFolder(const std::filesystem::path& folder) {
  std::string name = folder.filename().string();
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return name == "content" ||
         ((name.size() == 8 || name.size() == 16) &&
          std::all_of(name.begin(), name.end(),
                      [](unsigned char c) { return std::isxdigit(c); }));
}

// Calls on_file for every file below root, except in folders prune_folder
// refuses. A folder holding a file is_game_executable accepts (default.xex,
// default.xbe) is one game: its own files are reported, but of the folders in
// it only its content packages are listed, because an extracted game can have
// thousands and each listing is a round trip on a network share. The root is
// never taken for a game folder, so a stray default.xex beside the games
// doesn't hide them. A folder that can't be listed is skipped, not the end of
// the walk.
template <typename ListFolder, typename PruneFolder, typename IsGameExecutable,
          typename OnFile>
void WalkIOSLibraryFolder(const std::filesystem::path& root,
                          bool follow_folder_symlinks, ListFolder&& list_folder,
                          PruneFolder&& prune_folder,
                          IsGameExecutable&& is_game_executable,
                          OnFile&& on_file, IOSLibraryWalkStats* stats) {
  constexpr size_t kMaxDepth = 64;
  struct Folder {
    std::filesystem::path path;
    size_t depth;
    bool in_game;
  };
  std::vector<Folder> pending;
  pending.push_back({root, 0, false});
  std::vector<IOSLibraryWalkEntry> entries;
  std::vector<std::filesystem::path> files;
  std::vector<std::filesystem::path> folders;
  while (!pending.empty()) {
    const Folder folder = std::move(pending.back());
    pending.pop_back();
    files.clear();
    folders.clear();
    bool holds_game = false;
    entries.clear();
    ++stats->folders_listed;
    const std::error_code ec = list_folder(folder.path, &entries);
    stats->entries_seen += entries.size();
    for (IOSLibraryWalkEntry& entry : entries) {
      if (entry.type == IOSLibraryWalkEntry::Type::kFolder) {
        ++stats->folders_seen;
        if (follow_folder_symlinks || !entry.is_symlink) {
          folders.push_back(std::move(entry.path));
        }
      } else if (entry.type == IOSLibraryWalkEntry::Type::kFile) {
        ++stats->files_seen;
        holds_game |= is_game_executable(entry.path);
        files.push_back(std::move(entry.path));
      }
    }
    if (ec) {
      ++stats->folder_errors;
      stats->last_error = ec;
    }
    for (const std::filesystem::path& file : files) {
      on_file(file);
    }
    const bool in_game = folder.in_game || (holds_game && folder.depth);
    if (in_game && !folder.in_game) {
      ++stats->game_folders;
    }
    if (folder.depth >= kMaxDepth) {
      continue;
    }
    // Last in, first out: pushed backwards so they are walked in listed order.
    for (auto sub = folders.rbegin(); sub != folders.rend(); ++sub) {
      if (prune_folder(*sub)) {
        ++stats->folders_pruned;
        continue;
      }
      if (in_game && !IsIOSContentPackageFolder(*sub)) {
        continue;
      }
      pending.push_back({std::move(*sub), folder.depth + 1, in_game});
    }
  }
}

}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_IOS_LIBRARY_WALK_H_
