/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_VFS_GDFX_UTIL_H_
#define XENIA_VFS_GDFX_UTIL_H_

#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include "xenia/base/filesystem.h"
#include "xenia/base/memory.h"

namespace xe {
namespace vfs {

constexpr size_t kGdfxSectorSize = 2048;
constexpr char kGdfxMagic[] = "MICROSOFT*XBOX*MEDIA";
constexpr size_t kGdfxMagicSize = 20;
constexpr uint8_t kGdfxFileAttributeDirectory = 0x10;
// The left offset read from directory padding. An entry never spans sectors,
// so the rest of a sector the next entry doesn't fit in is filled with 0xFF, as
// is the one sector of an empty directory.
constexpr uint16_t kGdfxPaddingOffset = 0xFFFF;

// The ordinal of the entry that padding at |ordinal| stands in for, which
// starts the next sector, or 0 when the padding starts a sector and there is
// no entry.
inline uint32_t GdfxPaddedEntryOrdinal(uint32_t ordinal) {
  const size_t offset = size_t(ordinal) * 4;
  if (offset % kGdfxSectorSize == 0) {
    return 0;
  }
  return uint32_t((offset / kGdfxSectorSize + 1) * kGdfxSectorSize / 4);
}

// Known offsets where the game partition might start.
constexpr size_t kGdfxLikelyOffsets[] = {
    0x00000000, 0x0000FB20, 0x00020600, 0x02080000, 0x0FD90000,
};

struct GdfxPartitionInfo {
  size_t game_offset;
  uint32_t root_sector;
  uint32_t root_size;
};

// Reads all of the buffer, or fails past the end of the image.
inline bool GdfxRead(xe::filesystem::FileHandle& image, size_t offset,
                     void* buffer, size_t length) {
  size_t read = 0;
  return image.Read(offset, buffer, length, &read) && read == length;
}

inline std::optional<GdfxPartitionInfo> GdfxFindPartition(
    xe::filesystem::FileHandle& image) {
  for (size_t offset : kGdfxLikelyOffsets) {
    // Magic is at sector 32 of the game partition.
    uint8_t fs_ptr[kGdfxMagicSize + 8];
    if (GdfxRead(image, offset + (32 * kGdfxSectorSize), fs_ptr,
                 sizeof(fs_ptr)) &&
        std::memcmp(fs_ptr, kGdfxMagic, kGdfxMagicSize) == 0) {
      uint32_t root_sector = xe::load<uint32_t>(fs_ptr + 20);
      uint32_t root_size = xe::load<uint32_t>(fs_ptr + 24);

      if (root_size < 13 || root_size > 32 * 1024 * 1024) {
        continue;
      }

      return GdfxPartitionInfo{offset, root_sector, root_size};
    }
  }
  return std::nullopt;
}

struct GdfxFileLocation {
  size_t offset;
  size_t length;
};

inline bool GdfxEqualsIgnoreCase(const char* a, size_t a_len, const char* b,
                                 size_t b_len) {
  if (a_len != b_len) {
    return false;
  }
  for (size_t i = 0; i < a_len; i++) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') {
      ca += 32;
    }
    if (cb >= 'A' && cb <= 'Z') {
      cb += 32;
    }
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

namespace detail {

inline std::optional<GdfxFileLocation> GdfxFindFileInDirectory(
    size_t game_offset, const uint8_t* dir_buffer, size_t dir_size,
    uint32_t entry_ordinal, const char* target_name, size_t target_len,
    int depth) {
  if (depth > 100) {
    return std::nullopt;
  }

  size_t entry_offset = static_cast<size_t>(entry_ordinal) * 4;
  if (entry_offset + 14 > dir_size) {
    return std::nullopt;
  }

  const uint8_t* p = dir_buffer + entry_offset;
  uint16_t node_l = xe::load<uint16_t>(p + 0);
  uint16_t node_r = xe::load<uint16_t>(p + 2);
  uint32_t sector = xe::load<uint32_t>(p + 4);
  uint32_t length = xe::load<uint32_t>(p + 8);
  uint8_t attributes = p[12];
  uint8_t name_length = p[13];

  if (node_l == kGdfxPaddingOffset) {
    const uint32_t padded_ordinal = GdfxPaddedEntryOrdinal(entry_ordinal);
    if (!padded_ordinal) {
      return std::nullopt;
    }
    return GdfxFindFileInDirectory(game_offset, dir_buffer, dir_size,
                                   padded_ordinal, target_name, target_len,
                                   depth + 1);
  }

  if (entry_offset + 14 + name_length > dir_size) {
    return std::nullopt;
  }

  const char* name = reinterpret_cast<const char*>(p + 14);

  if (node_l != 0) {
    auto result =
        GdfxFindFileInDirectory(game_offset, dir_buffer, dir_size, node_l,
                                target_name, target_len, depth + 1);
    if (result) {
      return result;
    }
  }

  bool is_directory = (attributes & kGdfxFileAttributeDirectory) != 0;
  if (!is_directory &&
      GdfxEqualsIgnoreCase(name, name_length, target_name, target_len)) {
    size_t file_offset =
        game_offset + (static_cast<size_t>(sector) * kGdfxSectorSize);
    return GdfxFileLocation{file_offset, length};
  }

  if (node_r != 0) {
    auto result =
        GdfxFindFileInDirectory(game_offset, dir_buffer, dir_size, node_r,
                                target_name, target_len, depth + 1);
    if (result) {
      return result;
    }
  }

  return std::nullopt;
}

}  // namespace detail

inline std::optional<GdfxFileLocation> GdfxFindFile(
    xe::filesystem::FileHandle& image, const GdfxPartitionInfo& partition,
    const char* filename) {
  size_t root_offset =
      partition.game_offset +
      (static_cast<size_t>(partition.root_sector) * kGdfxSectorSize);

  std::vector<uint8_t> root(partition.root_size);
  if (!GdfxRead(image, root_offset, root.data(), root.size())) {
    return std::nullopt;
  }

  size_t filename_len = std::strlen(filename);

  return detail::GdfxFindFileInDirectory(partition.game_offset, root.data(),
                                         root.size(), 0, filename, filename_len,
                                         0);
}

}  // namespace vfs
}  // namespace xe

#endif  // XENIA_VFS_GDFX_UTIL_H_
