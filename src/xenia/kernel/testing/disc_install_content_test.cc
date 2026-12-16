/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <cstdint>
#include <filesystem>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "xenia/base/filesystem.h"
#include "xenia/kernel/xam/content_manager.h"

#include "third_party/catch/include/catch.hpp"

namespace {

using xe::kernel::xam::ContentManager;
namespace fs = std::filesystem;

// A folder of its own under the temp directory, removed at the end.
struct TempFolder {
  TempFolder() {
    std::random_device rd;
    path = fs::temp_directory_path() /
           ("xenia-disc-install-test-" + std::to_string(rd()) + "-" +
            std::to_string(rd()));
    fs::create_directories(path);
  }
  ~TempFolder() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  fs::path path;
};

void WriteBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
  fs::create_directories(path.parent_path());
  REQUIRE(xe::filesystem::WriteAllBytes(path, std::span<const uint8_t>(bytes)));
}

// A file that starts as a PIRS package does, as big as a package header.
void WritePackage(const fs::path& path) {
  std::vector<uint8_t> bytes(0x1000, 0);
  bytes[0] = 'P';
  bytes[1] = 'I';
  bytes[2] = 'R';
  bytes[3] = 'S';
  WriteBytes(path, bytes);
}

constexpr uint32_t kTitleId = 0x545408A7;
constexpr auto kInstallType = xe::XContentType::kMarketplaceContent;

// Install disc layout: Disc 1/content/0000000000000000/545408A7/00000002/.
fs::path InstallFolder(const fs::path& disc) {
  return disc / "content" / "0000000000000000" / "545408A7" / "00000002";
}

}  // namespace

TEST_CASE("A disc folder or its executable leads to its content folder",
          "[disc_install_content]") {
  TempFolder temp;
  const fs::path disc = temp.path / "Disc 1";
  WritePackage(InstallFolder(disc) / "545408A700000000");
  WriteBytes(disc / "default.xex", {'X', 'E', 'X', '2'});

  REQUIRE(ContentManager::DiscContentRoot(disc) == disc / "content");
  REQUIRE(ContentManager::DiscContentRoot(disc / "default.xex") ==
          disc / "content");

  // A disc without content, and a disc image, have none to read in place.
  const fs::path play_disc = temp.path / "Disc 2";
  WriteBytes(play_disc / "default.xex", {'X', 'E', 'X', '2'});
  REQUIRE(ContentManager::DiscContentRoot(play_disc / "default.xex").empty());
  WriteBytes(temp.path / "Disc 1.iso", {0});
  REQUIRE(ContentManager::DiscContentRoot(temp.path / "Disc 1.iso").empty());
}

TEST_CASE("An install package is found on the disc where it is",
          "[disc_install_content]") {
  TempFolder temp;
  const fs::path disc = temp.path / "Disc 1";
  const fs::path folder = InstallFolder(disc);
  WritePackage(folder / "545408A700000000");
  // The copy macOS keeps of a file's attributes on exFAT is no package.
  WriteBytes(folder / "._545408A700000001", std::vector<uint8_t>(0x1000, 0));
  const fs::path content_root = ContentManager::DiscContentRoot(disc);

  const auto found = ContentManager::FindPackageInContentRoot(
      content_root, 0, kTitleId, kInstallType, "545408A700000000");
  REQUIRE(found.has_value());
  REQUIRE(*found == folder / "545408A700000000");

  // Names match in any case, as FATX does.
  REQUIRE(ContentManager::FindPackageInContentRoot(
              content_root, 0, kTitleId, kInstallType, "545408a700000000")
              .has_value());

  // Another package, type, title or user isn't there.
  REQUIRE_FALSE(ContentManager::FindPackageInContentRoot(
                    content_root, 0, kTitleId, kInstallType, "545408A700000001")
                    .has_value());
  REQUIRE_FALSE(ContentManager::FindPackageInContentRoot(
                    content_root, 0, kTitleId, xe::XContentType::kSavedGame,
                    "545408A700000000")
                    .has_value());
  REQUIRE_FALSE(
      ContentManager::FindPackageInContentRoot(content_root, 0, 0x4D5307E6,
                                               kInstallType, "545408A700000000")
          .has_value());
  REQUIRE_FALSE(ContentManager::FindPackageInContentRoot(
                    content_root, 0xE030000012345678ULL, kTitleId, kInstallType,
                    "545408A700000000")
                    .has_value());
}

TEST_CASE("Only packages stand in for an install", "[disc_install_content]") {
  TempFolder temp;
  const fs::path folder = InstallFolder(temp.path);
  // A file that is no package is left alone.
  WriteBytes(folder / "545408A700000002", std::vector<uint8_t>(0x1000, 0));
  // An extracted package is a folder.
  fs::create_directories(folder / "545408A700000003");
  const fs::path content_root = temp.path / "content";

  REQUIRE_FALSE(ContentManager::FindPackageInContentRoot(
                    content_root, 0, kTitleId, kInstallType, "545408A700000002")
                    .has_value());
  REQUIRE(ContentManager::FindPackageInContentRoot(
              content_root, 0, kTitleId, kInstallType, "545408A700000003")
              .has_value());
}
