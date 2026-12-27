/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_SHADER_LIBRARY_CACHE_H_
#define XENIA_GPU_METAL_METAL_SHADER_LIBRARY_CACHE_H_

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "xenia/base/mapped_memory.h"
#include "xenia/gpu/shader.h"

namespace xe {
namespace gpu {
namespace metal {

// What a title's guest shaders were translated to, kept on disk so a later
// launch loads it instead of translating the guest microcode again (to SPIR-V,
// then to AIR): the Metal libraries, and the shaders' texture and sampler
// bindings, the only other result of a translation that draws read. The shader
// storage only keeps the microcode and the pipeline descriptions, which every
// backend shares.
//
// One file per title. A fingerprint of the translation code, its compilers and
// the translator's settings heads it: a file made by a build that translates
// differently, or with other settings, is discarded. Records are appended as
// shaders are translated; a record cut short (the app stopped while writing it)
// is dropped when the file is next opened.
class MetalShaderLibraryCache {
 public:
  struct Key {
    uint64_t low;
    uint64_t high;
    bool operator==(const Key& other) const = default;
  };
  struct KeyHash {
    size_t operator()(const Key& key) const { return size_t(key.low); }
  };

  ~MetalShaderLibraryCache() { Close(); }

  // Reads the file at |path|, or starts it when it is missing or was made with
  // another fingerprint, of which |translator| is the caller's part. Closes any
  // file open before.
  void Open(const std::filesystem::path& path, const std::string& translator);
  void Close();

  // Identifies the translation of |translation|'s shader: its microcode, the
  // host modification and the memory export specialization. Without |states|,
  // the key of the bindings. With them, that of the library with those fetch
  // state constants compiled in, so that creating its function needs no
  // specialization by Metal: that is a compile of its own, which the system
  // shader cache only keeps until the app is updated or the device restarts.
  static Key MakeKey(const Shader::Translation& translation,
                     const std::vector<uint32_t>* states = nullptr);

  // Thread-safe. Only what the file held at Open is found: what is stored later
  // stays loaded for the rest of the run.
  bool Find(const Key& key, std::vector<uint8_t>& data_out);
  void Store(const Key& key, const void* data, size_t size);

 private:
  std::mutex mutex_;
  std::FILE* file_ = nullptr;
  std::unique_ptr<MappedMemory> mapping_;
  // Into mapping_, null for those stored since.
  std::unordered_map<Key, std::span<const uint8_t>, KeyHash> records_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_SHADER_LIBRARY_CACHE_H_
