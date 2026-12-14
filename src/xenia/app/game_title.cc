/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/game_title.h"

#include <cstring>
#include <memory>
#include <vector>

#include "xenia/base/filesystem.h"
#include "xenia/base/string.h"
#include "xenia/base/utf8.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/kernel/xam/xdbf/spa_info.h"
#include "xenia/vfs/device.h"
#include "xenia/vfs/devices/disc_image_device.h"
#include "xenia/vfs/devices/disc_zarchive_device.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/file.h"

namespace xe {
namespace app {

namespace {

// Larger than any game's executable; the decoder takes no more either.
constexpr size_t kMaxExecutableSize = 128 * 1024 * 1024;

std::vector<uint8_t> ReadEntry(vfs::Entry* entry) {
  if (!entry || !entry->size() || entry->size() > kMaxExecutableSize) {
    return {};
  }
  vfs::File* file = nullptr;
  if (XFAILED(entry->Open(xe::filesystem::FileAccess::kGenericRead, &file)) ||
      !file) {
    return {};
  }
  std::vector<uint8_t> data(entry->size());
  size_t read = 0;
  const bool ok =
      XSUCCEEDED(file->ReadSync(std::span<uint8_t>(data), 0, &read)) &&
      read == data.size();
  file->Destroy();
  return ok ? data : std::vector<uint8_t>();
}

std::vector<uint8_t> ReadExecutable(const std::filesystem::path& game) {
  if (xe::utf8::equal_case(xe::path_to_utf8(game.filename()), "default.xex")) {
    auto file = xe::filesystem::OpenFile(game, "rb");
    if (!file) {
      return {};
    }
    std::vector<uint8_t> data;
    uint8_t buffer[64 * 1024];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0 &&
           data.size() < kMaxExecutableSize) {
      data.insert(data.end(), buffer, buffer + count);
    }
    fclose(file);
    return data.size() < kMaxExecutableSize ? data : std::vector<uint8_t>();
  }
  std::unique_ptr<vfs::Device> device;
  constexpr std::string_view kMount = "\\Device\\GameTitle";
  if (vfs::XContentContainerDevice::IsContainerFile(game)) {
    device = vfs::XContentContainerDevice::CreateContentDevice(kMount, game);
  } else if (xe::utf8::equal_case(xe::path_to_utf8(game.extension()), ".zar")) {
    device = std::make_unique<vfs::DiscZarchiveDevice>(kMount, game);
  } else {
    device = std::make_unique<vfs::DiscImageDevice>(kMount, game);
  }
  if (!device || !device->Initialize()) {
    return {};
  }
  return ReadEntry(device->ResolvePath("default.xex"));
}

}  // namespace

std::string ReadGameTitle(const std::filesystem::path& game,
                          XLanguage language) {
  const std::vector<uint8_t> xex = ReadExecutable(game);
  if (xex.empty()) {
    return {};
  }
  const auto image = cpu::ReadXexHostImage(xex);
  if (!image) {
    return {};
  }
  // The resource database is the resource named for the title ID; a game has
  // one, and it is the only one starting "XDBF".
  for (const xex2_resource& resource : image->resources) {
    std::span<const uint8_t> data = image->Resource(std::string_view(
        resource.name, strnlen(resource.name, sizeof(resource.name))));
    if (data.size() < 4 || std::memcmp(data.data(), "XDBF", 4) != 0) {
      continue;
    }
    std::vector<uint8_t> copy(data.begin(), data.end());
    kernel::xam::SpaInfo spa(copy);
    spa.Load();
    std::string title = spa.title_name(spa.GetExistingLanguage(language));
    while (!title.empty() && title.back() == '\0') {
      title.pop_back();
    }
    if (!title.empty()) {
      return title;
    }
  }
  return {};
}

}  // namespace app
}  // namespace xe
