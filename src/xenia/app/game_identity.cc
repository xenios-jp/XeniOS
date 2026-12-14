/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/game_identity.h"

#include <algorithm>
#include <map>
#include <set>
#include <system_error>

#include "xenia/base/filesystem.h"
#include "xenia/base/string.h"
#include "xenia/vfs/stfs_metadata.h"

namespace xe {
namespace app {

bool IsFileLikeGameTitle(std::string_view name) {
  const std::string lower = xe::utf8::lower_ascii(name);
  if (lower.empty() || lower == "default" || lower == "unknown" ||
      lower == "unknown title") {
    return true;
  }
  static constexpr std::string_view kExtensions[] = {
      ".xex", ".xexp", ".xbe",  ".exe", ".pe",  ".elf",
      ".dll", ".iso",  ".xiso", ".zar", ".xcp", ".god"};
  for (std::string_view extension : kExtensions) {
    if (lower.ends_with(extension)) {
      return true;
    }
  }
  return false;
}

bool ImproveGameTitle(std::string& title, GameTitleSource& source,
                      std::string_view candidate,
                      GameTitleSource candidate_source) {
  if (candidate.empty() || (candidate_source != GameTitleSource::kFileName &&
                            IsFileLikeGameTitle(candidate))) {
    return false;
  }
  // The compatibility list is refetched, so its newer entry replaces its older.
  if (!title.empty() && (candidate_source < source ||
                         (candidate_source == source &&
                          candidate_source != GameTitleSource::kCompatList &&
                          candidate >= title))) {
    return false;
  }
  title = candidate;
  source = candidate_source;
  return true;
}

uint32_t CountGameDiscs(std::span<const GameDiscCopy> copies) {
  // Disc number to the media IDs seen for it, as discs and as packages.
  std::map<uint8_t, std::set<uint32_t>> discs;
  std::map<uint8_t, std::set<uint32_t>> packages;
  std::set<uint8_t> numbers;
  std::set<uint32_t> install_discs;
  for (const GameDiscCopy& copy : copies) {
    if (copy.install_disc) {
      install_discs.insert(copy.media_id);
      continue;
    }
    const uint8_t number =
        copy.disc_count > 1 && copy.disc_number ? copy.disc_number : 1;
    numbers.insert(number);
    (copy.package ? packages : discs)[number].insert(copy.media_id);
  }
  uint32_t count = static_cast<uint32_t>(install_discs.size());
  for (uint8_t number : numbers) {
    // Two of one number and one kind are different discs, such as Halo 3 and
    // its Mythic disc, which are both disc 1 of 1.
    const size_t of_number =
        std::max(discs[number].size(), packages[number].size());
    count += static_cast<uint32_t>(of_number);
  }
  return count;
}

namespace {

// The entry of |folder| with this name in any case.
std::filesystem::path ChildIgnoringCase(const std::filesystem::path& folder,
                                        std::string_view name) {
  std::error_code ec;
  std::filesystem::directory_iterator it(folder, ec);
  for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
    if (xe::utf8::equal_case(xe::path_to_utf8(it->path().filename()), name)) {
      return it->path();
    }
  }
  return {};
}

}  // namespace

uint32_t FindInstallDiscTitleId(const std::filesystem::path& default_xex,
                                uint32_t disc_title_id) {
  // No publisher's title IDs begin with FF.
  if ((disc_title_id >> 24) != 0xFF) {
    return 0;
  }
  std::filesystem::path folder = default_xex.parent_path();
  for (std::string_view name : {"content", "0000000000000000"}) {
    folder = ChildIgnoringCase(folder, name);
    if (folder.empty()) {
      return 0;
    }
  }
  // content/0000000000000000/<title ID>/<content type>/<package>
  constexpr size_t kMaxPackages = 16;
  size_t read = 0;
  uint32_t found = 0;
  std::error_code ec;
  std::filesystem::recursive_directory_iterator it(
      folder, std::filesystem::directory_options::skip_permission_denied, ec);
  for (; !ec && it != std::filesystem::recursive_directory_iterator();
       it.increment(ec)) {
    if (it.depth() >= 2) {
      it.disable_recursion_pending();
    }
    std::error_code entry_ec;
    if (it.depth() != 2 || !it->is_regular_file(entry_ec) ||
        xe::path_to_utf8(it->path().filename()).starts_with('.')) {
      continue;
    }
    if (++read > kMaxPackages) {
      break;
    }
    const auto metadata = vfs::ExtractStfsMetadata(it->path());
    if (!metadata || !metadata->title_id ||
        metadata->title_id == disc_title_id ||
        (metadata->title_id >> 24) == 0xFF) {
      continue;
    }
    if (found && found != metadata->title_id) {
      // Packages of several games: not one game's install disc.
      return 0;
    }
    found = metadata->title_id;
  }
  return found;
}

}  // namespace app
}  // namespace xe
