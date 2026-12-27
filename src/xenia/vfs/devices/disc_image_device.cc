/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/vfs/devices/disc_image_device.h"

#include "xenia/base/literals.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/vfs/devices/disc_image_entry.h"
#include "xenia/vfs/gdfx_util.h"

namespace xe {
namespace vfs {

using namespace xe::literals;

DiscImageDevice::DiscImageDevice(const std::string_view mount_path,
                                 const std::filesystem::path& host_path)
    : Device(mount_path), name_("GDFX"), host_path_(host_path) {}

DiscImageDevice::~DiscImageDevice() = default;

bool DiscImageDevice::Initialize() {
  image_ = xe::filesystem::FileHandle::OpenExisting(
      host_path_, xe::filesystem::FileAccess::kGenericRead);
  std::error_code ec;
  image_size_ = size_t(std::filesystem::file_size(host_path_, ec));
  if (!image_ || ec) {
    XELOGE("Disc image could not be opened");
    return false;
  } else {
    XELOGFS("DiscImageDevice::Initialize");
  }

  ParseState state = {0};
  auto result = Verify(&state);
  if (result != Error::kSuccess) {
    XELOGE("Failed to verify disc image header: {}",
           static_cast<int32_t>(result));
    return false;
  }

  result = ReadAllEntries(&state);
  if (result != Error::kSuccess) {
    XELOGE("Failed to read all GDFX entries: {}", static_cast<int32_t>(result));
    return false;
  }

  return true;
}

void DiscImageDevice::Dump(StringBuffer* string_buffer) {
  auto global_lock = global_critical_region_.Acquire();
  root_entry_->Dump(string_buffer, 0);
}

Entry* DiscImageDevice::ResolvePath(const std::string_view path) {
  // The filesystem will have stripped our prefix off already, so the path will
  // be in the form:
  // some\PATH.foo
  XELOGFS("DiscImageDevice::ResolvePath({})", path);
  return root_entry_->ResolvePath(path);
}

DiscImageDevice::Error DiscImageDevice::Verify(ParseState* state) {
  // Use shared GDFX utility to find the game partition.
  auto partition = GdfxFindPartition(*image_);
  if (!partition) {
    return Error::kErrorFileMismatch;
  }

  state->game_offset = partition->game_offset;
  state->root_sector = partition->root_sector;
  state->root_size = partition->root_size;
  state->root_offset =
      state->game_offset + (state->root_sector * kGdfxSectorSize);

  return Error::kSuccess;
}

DiscImageDevice::Error DiscImageDevice::ReadAllEntries(ParseState* state) {
  auto root_entry = new DiscImageEntry(this, nullptr, "", image_.get());
  root_entry->attributes_ = kFileAttributeDirectory;
  root_entry_ = std::unique_ptr<Entry>(root_entry);

  if (!ReadEntry(state, state->root_offset, 0, root_entry)) {
    return Error::kErrorOutOfMemory;
  }

  return Error::kSuccess;
}

bool DiscImageDevice::ReadEntry(ParseState* state, size_t directory,
                                uint32_t entry_ordinal,
                                DiscImageEntry* parent) {
  // The image can end before its directories do: a copy that was cut short.
  const size_t offset = directory + size_t(entry_ordinal) * 4;
  // The fields and the longest name.
  uint8_t p[14 + UINT8_MAX];
  size_t read = 0;
  if (!image_->Read(offset, p, sizeof(p), &read) || read < 14) {
    XELOGE("GDFX directory entry at 0x{:X} is past the end of the image",
           offset);
    return false;
  }

  uint16_t node_l = xe::load<uint16_t>(p + 0);
  uint16_t node_r = xe::load<uint16_t>(p + 2);
  size_t sector = xe::load<uint32_t>(p + 4);
  size_t length = xe::load<uint32_t>(p + 8);
  uint8_t attributes = xe::load<uint8_t>(p + 12);
  uint8_t name_length = xe::load<uint8_t>(p + 13);
  auto name_buffer = reinterpret_cast<const char*>(p + 14);

  if (node_l == kGdfxPaddingOffset) {
    const uint32_t padded_ordinal = GdfxPaddedEntryOrdinal(entry_ordinal);
    return !padded_ordinal ||
           ReadEntry(state, directory, padded_ordinal, parent);
  }

  if (read < size_t(14) + name_length) {
    XELOGE("GDFX name at 0x{:X} goes past the end of the image", offset + 14);
    return false;
  }

  // A damaged directory can lead back into itself.
  if (!state->open_entries.emplace(directory, entry_ordinal).second) {
    XELOGE("GDFX directory entry at 0x{:X} leads back to itself", offset);
    return false;
  }

  if (node_l && !ReadEntry(state, directory, node_l, parent)) {
    return false;
  }

  // Filename is stored as Windows-1252, convert it to UTF-8.
  auto ansi_name = std::string(name_buffer, name_length);
  auto name = xe::win1252_to_utf8(ansi_name);

  auto entry = DiscImageEntry::Create(this, parent, name, image_.get());
  entry->attributes_ = attributes | kFileAttributeReadOnly;
  entry->size_ = length;
  entry->allocation_size_ = xe::round_up(length, bytes_per_sector());

  // Set to January 1, 1970 (UTC) in 100-nanosecond intervals
  entry->create_timestamp_ = 10000 * 11644473600000LL;
  entry->access_timestamp_ = 10000 * 11644473600000LL;
  entry->write_timestamp_ = 10000 * 11644473600000LL;

  if (attributes & kFileAttributeDirectory) {
    // Folder.
    entry->data_offset_ = 0;
    entry->data_size_ = 0;
    if (length) {
      // Not a leaf - read in children.
      if (image_size_ < state->game_offset + (sector * kGdfxSectorSize)) {
        // Out of bounds read.
        XELOGE("GDFX directory {} is past the end of the image", name);
        return false;
      }
      // Read child list.
      if (!ReadEntry(state, state->game_offset + (sector * kGdfxSectorSize), 0,
                     entry.get())) {
        return false;
      }
    }
  } else {
    // File.
    entry->data_offset_ = state->game_offset + (sector * kGdfxSectorSize);
    entry->data_size_ = length;
  }

  // Add to parent.
  parent->children_.emplace_back(std::move(entry));

  // Read next file in the list.
  if (node_r && !ReadEntry(state, directory, node_r, parent)) {
    return false;
  }

  state->open_entries.erase({directory, entry_ordinal});
  return true;
}

}  // namespace vfs
}  // namespace xe
