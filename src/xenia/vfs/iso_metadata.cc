/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/vfs/iso_metadata.h"

#include "xenia/base/mapped_memory.h"
#include "xenia/vfs/gdfx_util.h"

namespace xe {
namespace vfs {

std::optional<XexMetadata> ExtractIsoMetadata(
    const std::filesystem::path& path) {
  auto image = xe::filesystem::FileHandle::OpenExisting(
      path, xe::filesystem::FileAccess::kGenericRead);
  if (!image) {
    return std::nullopt;
  }

  // Find the game partition.
  auto partition = GdfxFindPartition(*image);
  if (!partition) {
    return std::nullopt;
  }

  // Find default.xex in the root directory.
  auto location = GdfxFindFile(*image, *partition, "default.xex");
  if (!location || !location->length) {
    return std::nullopt;
  }

  // Validate the file location.
  std::error_code ec;
  if (location->offset + location->length >
          std::filesystem::file_size(path, ec) ||
      ec) {
    return std::nullopt;
  }

  // Extract XEX metadata from the file data.
  auto xex = xe::MappedMemory::Open(path, xe::MappedMemory::Mode::kRead,
                                    location->offset, location->length);
  if (!xex) {
    return std::nullopt;
  }
  return ExtractXexMetadata(xex->data(), xex->size());
}

}  // namespace vfs
}  // namespace xe
