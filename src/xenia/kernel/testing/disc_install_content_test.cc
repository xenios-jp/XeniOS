/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "xenia/base/filesystem.h"
#include "xenia/base/memory.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xam/xam_content_device.h"
#include "xenia/vfs/devices/xcontent_container_device.h"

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

// A whole STFS package: a header, then content of the size it says.
std::vector<uint8_t> PackageBytes(const size_t content_size) {
  using namespace xe::vfs;
  std::vector<uint8_t> bytes(
      xe::round_up(sizeof(XContentContainerHeader),
                   size_t(XContentContainerDevice::kBlockSize)) +
      content_size);
  auto& header = *reinterpret_cast<XContentContainerHeader*>(bytes.data());
  header.content_header.magic = XContentPackageType::kPirs;
  header.content_header.header_size = uint32_t(sizeof(XContentContainerHeader));
  header.content_metadata.content_size = content_size;
  header.content_metadata.volume_type = XContentVolumeType::kStfs;
  return bytes;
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

TEST_CASE("A package that ends before its content is cut short",
          "[disc_install_content]") {
  using xe::vfs::XContentContainerDevice;
  constexpr size_t kContentSize = 0x3000;
  std::vector<uint8_t> bytes = PackageBytes(kContentSize);

  TempFolder temp;
  const fs::path package = temp.path / "545408A700000003";
  const auto is_cut_short_at = [&](const size_t size) {
    WriteBytes(package, {bytes.begin(), bytes.begin() + size});
    return XContentContainerDevice::IsCutShort(package);
  };
  REQUIRE_FALSE(is_cut_short_at(bytes.size()));
  REQUIRE(is_cut_short_at(bytes.size() - 1));
  REQUIRE(is_cut_short_at(bytes.size() - kContentSize));
  // Within the header.
  REQUIRE(is_cut_short_at(0x1000));

  // The content of an SVOD package isn't in this file.
  reinterpret_cast<xe::vfs::XContentContainerHeader*>(bytes.data())
      ->content_metadata.volume_type = xe::vfs::XContentVolumeType::kSvod;
  REQUIRE_FALSE(is_cut_short_at(bytes.size() - kContentSize));

  // Neither a missing file nor one that is no package.
  REQUIRE_FALSE(XContentContainerDevice::IsCutShort(temp.path / "none"));
  WriteBytes(package, std::vector<uint8_t>(0x1000, 0));
  REQUIRE_FALSE(XContentContainerDevice::IsCutShort(package));
}

TEST_CASE("A cache is stale when a package is newer or cut short",
          "[disc_install_content]") {
  TempFolder temp;
  const fs::path package = InstallFolder(temp.path) / "545408A700000003";
  const fs::path cache = temp.path / "cache";
  const auto is_stale = [&] {
    return ContentManager::IsCacheStale(temp.path / "content", kTitleId, cache);
  };
  const auto write_cache = [&](const char* name, const std::chrono::hours age) {
    WriteBytes(cache / name, {1});
    fs::last_write_time(cache / name, fs::file_time_type::clock::now() - age);
  };
  std::vector<uint8_t> bytes = PackageBytes(0x3000);
  WriteBytes(package, bytes);
  REQUIRE_FALSE(is_stale());

  write_cache("index.dat", std::chrono::hours(-1));
  REQUIRE_FALSE(is_stale());
  // Repaired in place.
  const auto write_time = fs::last_write_time(package);
  fs::last_write_time(package, write_time + std::chrono::hours(2));
  REQUIRE(is_stale());
  fs::last_write_time(package, write_time);
  REQUIRE_FALSE(is_stale());
  // One old file is enough, whatever else the title cached since.
  write_cache("old.dat", std::chrono::hours(1));
  REQUIRE(is_stale());

  fs::remove(cache / "old.dat");
  bytes.pop_back();
  WriteBytes(package, bytes);
  REQUIRE(is_stale());

  // Only packages count.
  WriteBytes(package, {1});
  REQUIRE_FALSE(is_stale());
  write_cache("old.dat", std::chrono::hours(1));
  REQUIRE_FALSE(is_stale());
}

TEST_CASE("An install that was cut short isn't used",
          "[disc_install_content]") {
  using namespace xe;
  TempFolder temp;
  // Packages differ in size, so that a size tells which one was read.
  constexpr size_t kDiscSize = 0x1000;
  constexpr size_t kInstalledSize = 0x3000;
  const std::string whole = "545408A700000000";
  const std::string cut_short = "545408A700000001";
  const std::string cut_short_only = "545408A700000002";
  const fs::path disc = temp.path / "Disc 1";
  WriteBytes(InstallFolder(disc) / whole, PackageBytes(kDiscSize));
  WriteBytes(InstallFolder(disc) / cut_short, PackageBytes(kDiscSize));
  const fs::path installed = InstallFolder(temp.path);
  std::vector<uint8_t> package = PackageBytes(kInstalledSize);
  const size_t whole_size = package.size();
  WriteBytes(installed / whole, package);
  package.pop_back();
  WriteBytes(installed / cut_short, package);
  WriteBytes(installed / cut_short_only, package);

  // A running title, which only its own content is read from a disc for.
  Emulator emulator({}, temp.path / "storage", temp.path / "content",
                    temp.path / "cache");
  REQUIRE(emulator.Setup(nullptr, nullptr, false, nullptr, nullptr, nullptr) ==
          X_STATUS_SUCCESS);
  emulator.set_disc_provider([&](uint32_t) {
    return std::vector<Emulator::TitleDisc>{{"Disc 1", disc, 1}};
  });
  kernel::KernelState* kernel_state = emulator.kernel_state();
  cpu::testing::XexFixture xex;
  xex.title_id = kTitleId;
  const std::vector<uint8_t> xex_bytes = xex.Build();
  auto module = kernel::object_ref<kernel::UserModule>(
      new kernel::UserModule(kernel_state));
  REQUIRE(module->LoadFromMemoryNamed("title.xex", xex_bytes.data(),
                                      xex_bytes.size()) == X_STATUS_PENDING);
  REQUIRE(module->LoadContinue() == X_STATUS_SUCCESS);
  kernel_state->SetExecutableModule(module);
  REQUIRE(kernel_state->title_id() == kTitleId);

  ContentManager manager(kernel_state, temp.path / "content");
  const auto listed = manager.ListContent(
      uint32_t(kernel::xam::DummyDeviceId::HDD), 0, kTitleId, kInstallType);
  // The one the disc has is listed from there, the other not at all.
  REQUIRE(listed.size() == 2);
  const auto size_read = [&](const std::string& file_name) {
    const auto data = std::ranges::find(
        listed, file_name, &kernel::xam::XCONTENT_AGGREGATE_DATA::file_name);
    REQUIRE(data != listed.end());
    kernel::xam::ContentAttributes attributes = {};
    REQUIRE(manager.GetContentAttributes(0, *data, &attributes) ==
            X_ERROR_SUCCESS);
    return attributes.size;
  };
  REQUIRE(size_read(whole) == whole_size);
  REQUIRE(size_read(cut_short) == whole_size - kInstalledSize + kDiscSize);
}
