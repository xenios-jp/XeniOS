/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Xenia Emulator. All rights reserved.                        *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/xdbf/xdbf_io.h"

#include <algorithm>

namespace xe {
namespace kernel {
namespace xam {

XdbfFile::XdbfFile(const std::span<const uint8_t> buffer) {
  if (buffer.size() <= sizeof(XdbfHeader)) {
    return;
  }

  const uint8_t* ptr = buffer.data();

  if (!LoadHeader(reinterpret_cast<const XdbfHeader*>(ptr))) {
    return;
  }

  // The counts and places come from the file. Without the start of the data it
  // is left as empty as a missing one.
  const uint64_t free_offset =
      sizeof(XdbfHeader) + uint64_t(header_.entry_count) * sizeof(XdbfEntry);
  const uint64_t data_offset =
      free_offset + uint64_t(header_.free_count) * sizeof(XdbfFileLoc);
  if (data_offset > buffer.size()) {
    header_ = {};
    return;
  }

  LoadEntries(reinterpret_cast<const XdbfEntry*>(ptr + sizeof(XdbfHeader)),
              buffer.subspan(size_t(data_offset)));
  if (header_.free_used <= header_.free_count) {
    LoadFreeEntries(reinterpret_cast<const XdbfFileLoc*>(ptr + free_offset));
  }
}

bool XdbfFile::LoadHeader(const XdbfHeader* header) {
  if (!header || header->magic != kXdbfSignatureXdbf) {
    return false;
  }

  memcpy(&header_, header, sizeof(XdbfHeader));
  return true;
}

uint32_t XdbfFile::CalculateEntriesSize() const {
  // XDBF always contains at least 1 free entry that marks EOF. That's why we
  // can use it to get size of data in file.
  return free_entries_.back().offset;
}

void XdbfFile::LoadEntries(const XdbfEntry* table_of_content,
                           std::span<const uint8_t> data) {
  const uint32_t count =
      std::min<uint32_t>(header_.entry_used, header_.entry_count);
  damaged_ = count != header_.entry_used;
  uint64_t total = 0;
  for (uint32_t i = 0; i < count; i++, table_of_content++) {
    const uint32_t size = table_of_content->size;
    if (!size && !table_of_content->section) {
      continue;  // Blank.
    }
    // A wrong size can let entries share data, but not without end.
    if (size && (uint64_t(table_of_content->offset) + size > data.size() ||
                 total + size > uint64_t(data.size()) * 2)) {
      damaged_ = true;
      continue;
    }
    total += size;
    entries_.push_back({table_of_content, data.data()});
  }
  header_.entry_used = static_cast<uint32_t>(entries_.size());
}

void XdbfFile::LoadFreeEntries(const XdbfFileLoc* free_entries) {
  for (uint32_t i = 0; i < header_.free_used; i++) {
    free_entries_.push_back(*free_entries);
    free_entries++;
  }
}

Entry* XdbfFile::GetEntry(uint16_t section, uint64_t id) {
  for (Entry& entry : entries_) {
    if (entry.info.id != id || entry.info.section != section) {
      continue;
    }
    return &entry;
  }
  return nullptr;
}

const Entry* const XdbfFile::GetEntry(uint16_t section, uint64_t id) const {
  for (const Entry& entry : entries_) {
    if (entry.info.id != id || entry.info.section != section) {
      continue;
    }
    return &entry;
  }
  return nullptr;
}

uint32_t XdbfFile::CalculateDataStartOffset() const {
  const uint32_t entry_size = sizeof(XdbfEntry) * header_.entry_count;
  const uint32_t free_size = sizeof(XdbfFileLoc) * header_.free_count;
  return sizeof(XdbfHeader) + entry_size + free_size;
}

}  // namespace xam
}  // namespace kernel
}  // namespace xe
