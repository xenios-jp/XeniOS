/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/memory.h"

namespace xe {
namespace gpu {
namespace test {

class QueryGraphicsSystem : public GraphicsSystem {
 public:
  explicit QueryGraphicsSystem(Memory* memory) { memory_ = memory; }
  std::string name() const override { return "test"; }

 protected:
  std::unique_ptr<CommandProcessor> CreateCommandProcessor() override {
    return nullptr;
  }
};

class QueryCommandProcessor : public CommandProcessor {
 public:
  using Handle = ReportHandle;

  explicit QueryCommandProcessor(GraphicsSystem* graphics_system)
      : CommandProcessor(graphics_system, nullptr) {
    zpd_mode_ = ZPDMode::kFast;
    zpd_current_report_.handle = zpd_next_report_handle_++;
  }

  void TracePlaybackWroteMemory(uint32_t, uint32_t) override {}
  void RestoreEdramSnapshot(const void*, size_t) override {}

  // A counter event after draws that are still being counted.
  Handle Event(uint32_t address) {
    const Handle handle = zpd_current_report_.handle;
    zpd_current_report_.pending_segments = 1;
    QueueZPDReport(address);
    return handle;
  }
  // Those draws passed this many samples.
  void Measured(Handle handle, uint64_t samples) {
    OnZPDQueryResolved(handle, XenosZPDReport::FromNativeQuery(samples), 1);
    PumpPendingRetire();
  }

 protected:
  bool SetupContext() override { return true; }
  void ShutdownContext() override {}
};

struct Queries {
  static constexpr uint32_t kSize = sizeof(xenos::xe_gpu_depth_sample_counts);
  static constexpr uint32_t kEnd = 0x00100000;
  static constexpr uint32_t kStart = kEnd + kSize;

  std::unique_ptr<Memory> memory = [] {
    auto new_memory = std::make_unique<Memory>();
    REQUIRE(new_memory->Initialize());
    return new_memory;
  }();
  QueryGraphicsSystem graphics_system{memory.get()};
  QueryCommandProcessor processor{&graphics_system};

  xenos::xe_gpu_depth_sample_counts* Report(uint32_t address) {
    return memory->TranslatePhysical<xenos::xe_gpu_depth_sample_counts*>(
        address);
  }
  uint32_t Samples(uint32_t address) {
    return Report(address)->ZPass_A + Report(address)->ZPass_B;
  }
  // What the guest gets for a query.
  uint32_t Result() { return Samples(kEnd) - Samples(kStart); }
  // The guest marks the end of a query as not written yet.
  void Arm() { std::memset(Report(kEnd), 0xED, kSize); }
  bool IsArmed() {
    xenos::xe_gpu_depth_sample_counts armed;
    std::memset(&armed, 0xED, kSize);
    return !std::memcmp(Report(kEnd), &armed, kSize);
  }
};

TEST_CASE("Fast occlusion queries", "[gpu]") {
  Queries queries;
  QueryCommandProcessor& processor = queries.processor;
  constexpr uint32_t kStart = Queries::kStart;
  constexpr uint32_t kEnd = Queries::kEnd;

  queries.Arm();
  const auto start = processor.Event(kStart);
  const auto end = processor.Event(kEnd);
  const uint32_t start_samples = queries.Samples(kStart);
  const uint32_t guess = queries.Result();
  CHECK(guess != 0);

  SECTION("The start of a query stays as the guest may have read it") {
    processor.Measured(start, 9000);
    CHECK(queries.Samples(kStart) == start_samples);
    CHECK(queries.Result() == guess);
    processor.Measured(end, 413);
    CHECK(queries.Samples(kStart) == start_samples);
    CHECK(queries.Result() == 413);
  }

  SECTION("Corrections of an earlier query don't move a later one") {
    constexpr uint32_t kNext = 4 * Queries::kSize;
    const auto next_start = processor.Event(kStart + kNext);
    const auto next_end = processor.Event(kEnd + kNext);
    const uint32_t next_samples = queries.Samples(kStart + kNext);
    processor.Measured(start, 9000);
    processor.Measured(end, 413);
    CHECK(queries.Samples(kStart + kNext) == next_samples);
    processor.Measured(next_start, 70);
    processor.Measured(next_end, 0);
    CHECK(queries.Result() == 413);
    CHECK(queries.Samples(kEnd + kNext) == queries.Samples(kStart + kNext));
  }

  SECTION("A query the guest has started again isn't finished by the last") {
    queries.Arm();
    processor.Measured(start, 9000);
    processor.Measured(end, 413);
    CHECK(queries.IsArmed());
    const auto start_again = processor.Event(kStart);
    CHECK(queries.IsArmed());
    const auto end_again = processor.Event(kEnd);
    processor.Measured(start_again, 9000);
    processor.Measured(end_again, 25);
    CHECK(queries.Result() == 25);
  }
}

TEST_CASE("Fast occlusion counter snapshots", "[gpu]") {
  // Each result is the difference of two neighbors, so all of them move.
  Queries queries;
  QueryCommandProcessor& processor = queries.processor;
  constexpr uint32_t kCount = 4;
  constexpr uint32_t kSamples[kCount] = {9000, 413, 0, 25};
  QueryCommandProcessor::Handle handles[kCount];
  auto address = [](uint32_t index) {
    return Queries::kEnd + index * Queries::kSize;
  };
  for (uint32_t i = 0; i < kCount; ++i) {
    handles[i] = processor.Event(address(i));
  }
  for (uint32_t i = 0; i < kCount; ++i) {
    processor.Measured(handles[i], kSamples[i]);
  }
  for (uint32_t i = 1; i < kCount; ++i) {
    CHECK(queries.Samples(address(i)) - queries.Samples(address(i - 1)) ==
          kSamples[i]);
  }
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
