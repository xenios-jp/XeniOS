/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_DRAW_EXACTNESS_CACHE_H_
#define XENIA_GPU_METAL_DRAW_EXACTNESS_CACHE_H_

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "xenia/gpu/spirv_shader_translator.h"

namespace xe {
namespace gpu {
namespace metal {

// What the draws of each vertex shader have proven about its arithmetic
// (SpirvShaderTranslator::DrawExactAnalysis), and the analyses themselves.
// Entries are neither moved nor removed until Clear, so a shader keeps where
// its own are and a draw takes no lock and searches no map.
class DrawExactnessCache {
 public:
  using Analysis = SpirvShaderTranslator::DrawExactAnalysis;

  // The flags all the draws of a shader have had, by the hash of its ucode.
  // Written by draws, and by the shader storage with no draw running, but
  // atomic so that nothing depends on that.
  struct StableFlags {
    std::atomic<uint32_t> flags{UINT32_MAX};
    std::atomic<uint32_t> settled_draws{0};
  };

  // Draws in a row that must agree before their flags key pipelines.
  static constexpr uint32_t kSettledDraws = 32;

  // Held by the shader, and only touched on the thread that draws. Not valid
  // after a Clear, which the generation tells.
  struct Kept {
    const Analysis* analysis = nullptr;
    // Null if the analysis has no flags.
    StableFlags* stable = nullptr;
    uint64_t generation = 0;
  };

  // Any thread. |analyze| fills the analysis of a shader seen for the first
  // time, outside the lock: threads that meet do it twice, the first one's
  // stays.
  template <typename Analyze>
  const Analysis& GetAnalysis(const Shader& shader, Analyze&& analyze) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (last_shader_ == &shader) {
        return *last_analysis_;
      }
      auto found = analyses_.find(&shader);
      if (found != analyses_.end()) {
        last_shader_ = &shader;
        last_analysis_ = &found->second;
        return found->second;
      }
    }
    Analysis analysis;
    analyze(analysis);
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = analyses_.emplace(&shader, std::move(analysis)).first;
    last_shader_ = &shader;
    last_analysis_ = &found->second;
    return found->second;
  }

  // The thread that draws. The entries of |shader|, looked up only the first
  // time and after a Clear.
  template <typename Analyze>
  const Kept& Get(const Shader& shader, uint64_t ucode_hash, Kept& kept,
                  Analyze&& analyze) {
    if (kept.generation != generation_) {
      kept.analysis = &GetAnalysis(shader, std::forward<Analyze>(analyze));
      kept.stable =
          kept.analysis->flag_count ? &GetStableFlags(ucode_hash) : nullptr;
      kept.generation = generation_;
    }
    return kept;
  }

  // The flags pipelines are keyed by after a draw that proved |draw_flags|.
  // They only ever lose bits.
  static uint32_t NoteDraw(StableFlags& stable, uint32_t draw_flags) {
    uint32_t flags = stable.flags.load(std::memory_order_relaxed);
    uint32_t settled_draws =
        stable.settled_draws.load(std::memory_order_relaxed);
    if (flags & ~draw_flags) {
      flags = stable.flags.fetch_and(draw_flags, std::memory_order_relaxed) &
              draw_flags;
      settled_draws = 0;
      stable.settled_draws.store(0, std::memory_order_relaxed);
    } else if (settled_draws < kSettledDraws) {
      stable.settled_draws.store(++settled_draws, std::memory_order_relaxed);
    }
    return settled_draws >= kSettledDraws ? flags : 0;
  }

  // What the draws of the shader had proven when a pipeline of it was stored:
  // settled already.
  void NoteStored(uint64_t ucode_hash, uint32_t stored_flags) {
    StableFlags& stable = GetStableFlags(ucode_hash);
    stable.flags.fetch_and(stored_flags, std::memory_order_relaxed);
    stable.settled_draws.store(UINT32_MAX, std::memory_order_relaxed);
  }

  // No other thread may be using the cache. The flags outlive the shaders, as
  // they go by the ucode.
  void Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    analyses_.clear();
    last_shader_ = nullptr;
    last_analysis_ = nullptr;
    ++generation_;
  }

 private:
  StableFlags& GetStableFlags(uint64_t ucode_hash) {
    std::lock_guard<std::mutex> lock(mutex_);
    return stable_flags_[ucode_hash];
  }

  std::mutex mutex_;
  std::unordered_map<const Shader*, Analysis> analyses_;
  const Shader* last_shader_ = nullptr;
  const Analysis* last_analysis_ = nullptr;
  std::unordered_map<uint64_t, StableFlags> stable_flags_;
  uint64_t generation_ = 1;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_DRAW_EXACTNESS_CACHE_H_
