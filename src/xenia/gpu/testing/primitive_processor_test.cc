/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/memory.h"
#include "xenia/gpu/primitive_processor.h"

namespace xe {
namespace gpu {
namespace test {

class PrimitiveProcessorTest : public PrimitiveProcessor {
 public:
  using PrimitiveProcessor::Get16BitResetIndexUsage;
  using PrimitiveProcessor::IsResetUsed;
};

// Longer than two of the blocks looked at at once, from every alignment within
// a vector, with the reset index right outside both ends.
constexpr uint32_t kMaxCount = 300;
constexpr uint32_t kMaxOffset = 16;

static void CheckUsage(const uint16_t* source, uint32_t count, uint16_t reset,
                       bool& failed) {
  bool expected_reset = false, expected_ffff = false;
  for (uint32_t i = 0; i < count; ++i) {
    expected_reset |= source[i] == reset;
    expected_ffff |= source[i] == UINT16_MAX && reset != UINT16_MAX;
  }
  bool is_reset, is_ffff;
  PrimitiveProcessorTest::Get16BitResetIndexUsage(source, count, reset,
                                                  is_reset, is_ffff);
  failed |= PrimitiveProcessorTest::IsResetUsed(source, count, reset) !=
                expected_reset ||
            is_reset != expected_reset || is_ffff != expected_ffff;
}

TEST_CASE("16-bit reset index at every place", "[primitive_processor]") {
  for (uint16_t reset : {uint16_t(0xFFFF), uint16_t(0x1234), uint16_t(0)}) {
    const uint16_t other = 0x5678;
    alignas(64) uint16_t buffer[1 + kMaxOffset + kMaxCount + 1];
    for (uint32_t offset = 0; offset < kMaxOffset; ++offset) {
      for (uint32_t count = 0; count <= kMaxCount; ++count) {
        bool failed = false;
        std::fill(std::begin(buffer), std::end(buffer), reset);
        uint16_t* source = buffer + 1 + offset;
        std::fill(source, source + count, other);
        CheckUsage(source, count, reset, failed);
        for (uint32_t i = 0; i < count; ++i) {
          source[i] = reset;
          CheckUsage(source, count, reset, failed);
          // A real index 0xFFFF next to it, and alone.
          source[count - 1 - i] = UINT16_MAX;
          CheckUsage(source, count, reset, failed);
          source[i] = other;
          CheckUsage(source, count, reset, failed);
          source[count - 1 - i] = other;
        }
        INFO("reset " << reset << " offset " << offset << " count " << count);
        REQUIRE_FALSE(failed);
      }
    }
  }
}

static bool IsUsed32(const uint32_t* source, uint32_t count, uint32_t reset,
                     uint32_t mask) {
  for (uint32_t i = 0; i < count; ++i) {
    if ((source[i] & mask) == reset) {
      return true;
    }
  }
  return false;
}

TEST_CASE("Reset index at every place in every endianness",
          "[primitive_processor]") {
  for (xenos::Endian endian : {xenos::Endian::kNone, xenos::Endian::k8in16,
                               xenos::Endian::k8in32, xenos::Endian::k16in32}) {
    INFO("endian " << uint32_t(endian));
    bool failed = false;
    // 16-bit, as the register values are passed for guest indices.
    for (uint32_t value : {0xFFFFu, 0x1234u}) {
      const uint16_t reset = uint16_t(xenos::GpuSwap(uint16_t(value), endian));
      const uint16_t other = uint16_t(reset ^ 0x0100);
      std::vector<uint16_t> buffer(kMaxOffset + kMaxCount + 2, reset);
      for (uint32_t offset = 0; offset < kMaxOffset; ++offset) {
        for (uint32_t count = 0; count <= kMaxCount; ++count) {
          std::fill(buffer.begin(), buffer.end(), reset);
          uint16_t* source = buffer.data() + 1 + offset;
          std::fill(source, source + count, other);
          CheckUsage(source, count, reset, failed);
          for (uint32_t i = 0; i < count; ++i) {
            source[i] = reset;
            CheckUsage(source, count, reset, failed);
            source[i] = other;
          }
        }
      }
    }
    // 32-bit, where the upper 8 bits of the index are ignored.
    const uint32_t mask = xenos::GpuSwap(xenos::kVertexIndexMask, endian);
    for (uint32_t value : {0xFFFFFFu, 0x123456u}) {
      const uint32_t reset = xenos::GpuSwap(value, endian);
      const uint32_t other = xenos::GpuSwap(value ^ 0x000100u, endian);
      std::vector<uint32_t> buffer(kMaxOffset + kMaxCount + 2);
      for (uint32_t offset = 0; offset < kMaxOffset; ++offset) {
        for (uint32_t count = 0; count <= kMaxCount; ++count) {
          std::fill(buffer.begin(), buffer.end(), reset);
          uint32_t* source = buffer.data() + 1 + offset;
          std::fill(source, source + count, other);
          failed |=
              PrimitiveProcessorTest::IsResetUsed(source, count, reset, mask);
          for (uint32_t i = 0; i < count; ++i) {
            source[i] = reset | (i & 1 ? ~mask : 0);
            failed |= !PrimitiveProcessorTest::IsResetUsed(source, count, reset,
                                                           mask);
            source[i] = other;
          }
        }
      }
    }
    REQUIRE_FALSE(failed);
  }
}

TEST_CASE("16-bit reset index in random indices", "[primitive_processor]") {
  std::mt19937 random(248);
  std::vector<uint16_t> indices(70000);
  bool failed = false;
  uint32_t used = 0;
  for (uint32_t i = 0; i < 20000; ++i) {
    const uint32_t offset = random() % 16;
    const uint32_t count = i % 64 ? random() % 600 : random() % 65536;
    // From rarely to often equal.
    const uint32_t range = UINT32_C(1) << (random() % 17);
    for (uint32_t j = 0; j < count; ++j) {
      indices[offset + j] = uint16_t(UINT16_MAX - random() % range);
    }
    const uint16_t reset =
        random() % 2 ? UINT16_MAX : uint16_t(UINT16_MAX - random() % 65536);
    CheckUsage(indices.data() + offset, count, reset, failed);
    used += std::find(indices.data() + offset, indices.data() + offset + count,
                      reset) != indices.data() + offset + count;
  }
  REQUIRE_FALSE(failed);
  // Both answers were common.
  REQUIRE(used > 2000);
  REQUIRE(used < 18000);
}

TEST_CASE("16-bit reset index search stays in the buffer",
          "[primitive_processor]") {
  const size_t page = xe::memory::page_size();
  auto* memory = static_cast<uint8_t*>(xe::memory::AllocFixed(
      nullptr, page * 3, xe::memory::AllocationType::kReserveCommit,
      xe::memory::PageAccess::kReadWrite));
  REQUIRE(memory);
  REQUIRE(xe::memory::Protect(memory, page, xe::memory::PageAccess::kNoAccess));
  REQUIRE(xe::memory::Protect(memory + page * 2, page,
                              xe::memory::PageAccess::kNoAccess));
  auto* first = reinterpret_cast<uint16_t*>(memory + page);
  auto* end = reinterpret_cast<uint16_t*>(memory + page * 2);
  bool failed = false;
  for (uint32_t count = 0; count <= kMaxCount; ++count) {
    CheckUsage(first, count, 1, failed);
    CheckUsage(end - count, count, 1, failed);
    CheckUsage(first, count, UINT16_MAX, failed);
    CheckUsage(end - count, count, UINT16_MAX, failed);
    auto* first_32 = reinterpret_cast<uint32_t*>(first);
    auto* end_32 = reinterpret_cast<uint32_t*>(end);
    for (const uint32_t* source : {first_32, end_32 - count}) {
      failed |=
          PrimitiveProcessorTest::IsResetUsed(source, count, 1, UINT32_MAX) !=
          IsUsed32(source, count, 1, UINT32_MAX);
    }
  }
  REQUIRE_FALSE(failed);
  xe::memory::DeallocFixed(memory, page * 3,
                           xe::memory::DeallocationType::kRelease);
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
