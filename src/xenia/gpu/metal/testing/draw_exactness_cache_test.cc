/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/draw_exactness_cache.h"
#include "xenia/gpu/spirv_shader.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

using Analysis = DrawExactnessCache::Analysis;
constexpr uint32_t kSettledDraws = DrawExactnessCache::kSettledDraws;

static std::unique_ptr<SpirvShader> NewShader(uint64_t hash) {
  static const uint32_t kUcode[3] = {};
  return std::make_unique<SpirvShader>(xenos::ShaderType::kVertex, hash, kUcode,
                                       3);
}

// Draws |shader| and returns the flags its pipeline is keyed by.
struct Draws {
  DrawExactnessCache& cache;
  uint32_t analyzed = 0;
  uint32_t flag_count = 3;

  uint32_t operator()(const SpirvShader& shader, DrawExactnessCache::Kept& kept,
                      uint32_t flags) {
    cache.Get(shader, shader.ucode_data_hash(), kept, [&](Analysis& analysis) {
      ++analyzed;
      analysis.flag_count = flag_count;
    });
    REQUIRE(kept.analysis->flag_count == flag_count);
    return DrawExactnessCache::NoteDraw(*kept.stable, flags);
  }
};

TEST_CASE("Draw exactness: flags key pipelines once settled",
          "[draw_exactness_cache]") {
  DrawExactnessCache cache;
  Draws draw{cache};
  auto shader = NewShader(1);
  DrawExactnessCache::Kept kept;
  // The first draw narrows the flags, the count starts after it.
  for (uint32_t i = 0; i < kSettledDraws; ++i) {
    REQUIRE(draw(*shader, kept, 0b111) == 0);
  }
  REQUIRE(draw(*shader, kept, 0b111) == 0b111);
  // Proving more than the flags have left changes nothing.
  REQUIRE(draw(*shader, kept, 0b1111) == 0b111);
  // Proving less takes the bit for good, and settling starts again.
  REQUIRE(draw(*shader, kept, 0b101) == 0);
  for (uint32_t i = 1; i < kSettledDraws; ++i) {
    REQUIRE(draw(*shader, kept, 0b111) == 0);
  }
  REQUIRE(draw(*shader, kept, 0b111) == 0b101);
  REQUIRE(draw.analyzed == 1);
}

TEST_CASE("Draw exactness: kept entries after the cache is cleared",
          "[draw_exactness_cache]") {
  DrawExactnessCache cache;
  Draws draw{cache};
  auto shader = NewShader(1);
  DrawExactnessCache::Kept kept;
  draw(*shader, kept, 0b111);
  cache.Clear();
  // The analysis may come out differently now, the old one is freed.
  draw.flag_count = 2;
  draw(*shader, kept, 0b111);
  REQUIRE(draw.analyzed == 2);
  // Another shader where a destroyed one was: its own entries.
  cache.Clear();
  shader = NewShader(2);
  kept = {};
  draw.flag_count = 1;
  draw(*shader, kept, 0b1);
  REQUIRE(draw.analyzed == 3);
  // No flags, nothing to settle.
  auto flagless = NewShader(3);
  DrawExactnessCache::Kept flagless_kept;
  cache.Get(*flagless, 3, flagless_kept, [](Analysis&) {});
  REQUIRE(flagless_kept.analysis->flag_count == 0);
  REQUIRE(flagless_kept.stable == nullptr);
}

TEST_CASE("Draw exactness: storage loaded after the entries were kept",
          "[draw_exactness_cache]") {
  DrawExactnessCache cache;
  Draws draw{cache};
  auto shader = NewShader(1);
  DrawExactnessCache::Kept kept;
  REQUIRE(draw(*shader, kept, 0b111) == 0);
  // A stored pipeline of this shader: settled at once, with fewer flags.
  cache.NoteStored(1, 0b110);
  REQUIRE(draw(*shader, kept, 0b111) == 0b110);
  // The storage of another title, and of the same one again.
  cache.NoteStored(2, 0b001);
  REQUIRE(draw(*shader, kept, 0b111) == 0b110);
  cache.NoteStored(1, 0b011);
  REQUIRE(draw(*shader, kept, 0b111) == 0b010);
  // A shader first drawn after the storage was loaded, and one after a clear,
  // which the stored flags outlive.
  auto other = NewShader(2);
  DrawExactnessCache::Kept other_kept;
  REQUIRE(draw(*other, other_kept, 0b111) == 0b001);
  cache.Clear();
  REQUIRE(draw(*shader, kept, 0b111) == 0b010);
}

TEST_CASE("Draw exactness: entries kept while other threads add theirs",
          "[draw_exactness_cache]") {
  DrawExactnessCache cache;
  Draws draw{cache};
  auto shader = NewShader(1);
  DrawExactnessCache::Kept kept;
  draw(*shader, kept, 0b111);
  const Analysis* const analysis = kept.analysis;
  constexpr uint32_t kThreads = 4;
  constexpr uint32_t kShaders = 2000;
  std::vector<std::vector<std::unique_ptr<SpirvShader>>> shaders(kThreads);
  std::vector<std::thread> threads;
  std::atomic<uint32_t> wrong{0};
  std::atomic<uint32_t> running{kThreads};
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t]() {
      for (uint32_t i = 0; i < kShaders; ++i) {
        // Hashes shared by the threads, shaders of their own.
        shaders[t].push_back(NewShader(2 + i));
        const uint32_t count = 1 + (t + i) % 7;
        const Analysis& added = cache.GetAnalysis(
            *shaders[t].back(),
            [&](Analysis& analysis_out) { analysis_out.flag_count = count; });
        wrong += added.flag_count != count;
        cache.NoteStored(2 + i, 0b11);
        // The compile threads ask for the drawn shader too.
        wrong += &cache.GetAnalysis(*shader, [&](Analysis&) { ++wrong; }) !=
                 analysis;
      }
      --running;
    });
  }
  uint32_t draws = 0;
  while (running || draws < 2 * kSettledDraws) {
    const uint32_t flags = draw(*shader, kept, 0b111);
    ++draws;
    if (flags != (draws >= kSettledDraws ? 0b111 : 0)) {
      ++wrong;
    }
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  REQUIRE(wrong == 0);
  REQUIRE(kept.analysis == analysis);
  REQUIRE(draw.analyzed == 1);
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
