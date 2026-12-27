/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_shader_library_cache.h"

#include <cstring>
#include <system_error>

#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/xxhash.h"
#include "xenia/gpu/metal/shader_cache_version.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

// Followed by the data.
struct RecordHeader {
  MetalShaderLibraryCache::Key key;
  uint64_t size;
};

// What a file has to begin with. The number changes with the records' layout.
std::string MakeFileHeader(const std::string& translator) {
  // The translation sources and compilers (shader_cache_version.cmake), not the
  // executable, so an update that leaves translation alone keeps the libraries.
  std::string header = std::string("XEMTLLB6 src=") +
                       XE_METAL_SHADER_CACHE_SOURCE + " " + translator;
  // Every GPU and Metal option, so none that changes the translation is missed.
  // Changing an unrelated one only costs one translation of the stored shaders.
  if (cvar::ConfigVars) {
    for (const auto& [name, config_var] : *cvar::ConfigVars) {
      const std::string& category = config_var->category();
      if (category == "GPU" || category == "Metal") {
        header += " " + name + "=" + config_var->config_value();
      }
    }
  }
  return header + '\n';
}

void AddToHash(XXH3_state_t& state, const auto&... values) {
  (XXH3_128bits_update(&state, &values, sizeof(values)), ...);
}

}  // namespace

MetalShaderLibraryCache::Key MetalShaderLibraryCache::MakeKey(
    const Shader::Translation& translation,
    const std::vector<uint32_t>* states) {
  const Shader& shader = translation.shader();
  XXH3_state_t state;
  XXH3_128bits_reset(&state);
  AddToHash(state, uint64_t(shader.ucode_data_hash()),
            uint64_t(shader.ucode_dword_count()), uint32_t(shader.type()),
            uint64_t(translation.modification()), uint32_t(states != nullptr));
  if (states) {
    AddToHash(state, uint64_t(states->size()));
    XXH3_128bits_update(&state, states->data(),
                        states->size() * sizeof(uint32_t));
  }
  if (const Shader::Specialization* specialization =
          translation.specialization()) {
    for (const auto& format : specialization->memexport_formats) {
      AddToHash(state, format.instruction_address, format.format_word);
    }
  }
  const XXH128_hash_t hash = XXH3_128bits_digest(&state);
  return Key{hash.low64, hash.high64};
}

void MetalShaderLibraryCache::Open(const std::filesystem::path& path,
                                   const std::string& translator) {
  Close();
  std::lock_guard<std::mutex> lock(mutex_);
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  const std::string header = MakeFileHeader(translator);
  mapping_ = MappedMemory::Open(path, MappedMemory::Mode::kRead);
  if (mapping_ && mapping_->size() >= header.size() &&
      !std::memcmp(mapping_->data(), header.data(), header.size())) {
    size_t offset = header.size();
    RecordHeader record;
    while (mapping_->size() - offset >= sizeof(record)) {
      std::memcpy(&record, mapping_->data() + offset, sizeof(record));
      const size_t data_offset = offset + sizeof(record);
      if (record.size > mapping_->size() - data_offset) {
        break;
      }
      records_[record.key] = {mapping_->data() + data_offset,
                              size_t(record.size)};
      offset = data_offset + size_t(record.size);
    }
    // Drop a record cut short, then add to the file.
    if (offset != mapping_->size()) {
      std::filesystem::resize_file(path, offset, ec);
    }
    file_ = xe::filesystem::OpenFile(path, "ab");
  } else {
    mapping_.reset();
    // Not truncated, as another instance may have it mapped.
    std::filesystem::remove(path, ec);
    file_ = xe::filesystem::OpenFile(path, "wb");
    if (file_) {
      std::fwrite(header.data(), 1, header.size(), file_);
      std::fflush(file_);
    }
  }
  if (!file_) {
    XELOGW("Metal shader library cache: can't open {}",
           xe::strip_pii(xe::path_to_utf8(path)));
  }
  XELOGI("Metal shader library cache: {} records on disk{}", records_.size(),
         mapping_ ? "" : " (new file for this build)");
}

void MetalShaderLibraryCache::Close() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (file_) {
    std::fclose(file_);
    file_ = nullptr;
  }
  records_.clear();
  mapping_.reset();
}

bool MetalShaderLibraryCache::Find(const Key& key,
                                   std::vector<uint8_t>& data_out) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = records_.find(key);
  if (it == records_.end() || !it->second.data()) {
    return false;
  }
  data_out.assign(it->second.begin(), it->second.end());
  return true;
}

void MetalShaderLibraryCache::Store(const Key& key, const void* data,
                                    size_t size) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!file_ || !records_.try_emplace(key).second) {
    return;
  }
  const RecordHeader record{key, size};
  std::fwrite(&record, sizeof(record), 1, file_);
  std::fwrite(data, 1, size, file_);
  std::fflush(file_);
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
