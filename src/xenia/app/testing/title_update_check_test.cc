/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/title_update_check.h"

#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/filesystem.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/devices/xcontent_devices/stfs_container_device.h"

namespace {

using namespace xe;
using namespace xe::vfs;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

// A title update package holding |xexp|: its header, a hash table, the
// directory and the file.
Bytes Package(const Bytes& xexp) {
  constexpr size_t kBlock = 0x1000;
  constexpr char kName[] = "default.xexp";
  const size_t base = xe::round_up(sizeof(XContentContainerHeader), kBlock);
  const uint32_t blocks = uint32_t(xe::round_up(xexp.size(), kBlock) / kBlock);
  Bytes package(base + (2 + blocks) * kBlock);
  auto& header = *reinterpret_cast<XContentContainerHeader*>(package.data());
  header.content_header.magic = XContentPackageType::kPirs;
  header.content_header.header_size = sizeof(XContentContainerHeader);
  header.content_metadata.volume_type = XContentVolumeType::kStfs;
  auto& stfs = header.content_metadata.volume_descriptor.stfs;
  stfs.descriptor_length = sizeof(StfsVolumeDescriptor);
  stfs.flags.bits.read_only_format = 1;
  stfs.file_table_block_count = 1;
  stfs.set_file_table_block_number(0);
  stfs.total_block_count = 1 + blocks;
  auto& hashes = *reinterpret_cast<StfsHashTable*>(package.data() + base);
  hashes.entries[0].set_level0_next_block(0xFFFFFF);
  auto& file =
      reinterpret_cast<StfsDirectoryBlock*>(package.data() + base + kBlock)
          ->entries[0];
  std::memcpy(file.name, kName, sizeof(kName) - 1);
  file.flags.name_length = uint8_t(sizeof(kName) - 1);
  file.flags.contiguous = 1;
  file.set_valid_data_blocks(blocks);
  file.set_allocated_data_blocks(blocks);
  file.set_start_block_number(1);
  file.directory_index = 0xFFFF;
  file.length = uint32_t(xexp.size());
  std::memcpy(package.data() + base + 2 * kBlock, xexp.data(), xexp.size());
  return package;
}

}  // namespace

TEST_CASE("An update is for one of a title's copies or for none",
          "[title_update_check]") {
  std::random_device rd;
  const fs::path root =
      fs::temp_directory_path() / ("xenia-title-update-check-test-" +
                                   std::to_string(rd()) + std::to_string(rd()));
  auto write = [&](const char* name, const Bytes& bytes) {
    const fs::path path = root / name / "default.xex";
    fs::create_directories(path.parent_path());
    REQUIRE(xe::filesystem::WriteAllBytes(path, bytes));
    return path;
  };
  // Releases differ in their keys.
  cpu::testing::XexFixture release, other_release;
  other_release.aes_key[0] = 1;
  const auto game = write("game", release.Build());
  const auto other = write("other", other_release.Build());
  const auto unreadable = root / "gone" / "default.xex";
  cpu::testing::XexpFixture update;
  update.base_headers = release.Headers();
  const auto package = write("update", Package(update.Build()));

  using Games = std::vector<fs::path>;
  CHECK(app::TitleUpdateFitsGame(package, game) == true);
  CHECK(app::TitleUpdateFitsGame(package, other) == false);
  CHECK_FALSE(app::TitleUpdateFitsGame(package, unreadable).has_value());

  CHECK(app::TitleUpdateFitsAnyGame(package, Games{game}));
  CHECK_FALSE(app::TitleUpdateFitsAnyGame(package, Games{other}));
  CHECK_FALSE(app::TitleUpdateFitsAnyGame(package, Games{other, other}));
  CHECK(app::TitleUpdateFitsAnyGame(package, Games{other, game}));
  CHECK(app::TitleUpdateFitsAnyGame(package, Games{other, unreadable}));
  CHECK(app::TitleUpdateFitsAnyGame(package, Games{}));

  std::error_code ec;
  fs::remove_all(root, ec);
}
