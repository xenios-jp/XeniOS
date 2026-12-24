/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <objc/message.h>
#include <objc/runtime.h>

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/deferred_resolve.h"
#include "xenia/gpu/metal/metal_buffer_hazards.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

constexpr uint32_t kBufferSize = 2048;
using Bytes = std::bitset<kBufferSize>;

// Takes the fence calls of a blit encoder.
struct FenceLog {
  std::vector<void*> waited;
  void* updated = nullptr;
};
static FenceLog fence_log;

static id NewFakeEncoder() {
  static Class fake_class = [] {
    Class c = objc_allocateClassPair(objc_getClass("NSObject"),
                                     "XeFakeBlitEncoder", 0);
    class_addMethod(c, sel_registerName("waitForFence:"),
                    reinterpret_cast<IMP>(+[](id, SEL, id fence) {
                      fence_log.waited.push_back(fence);
                    }),
                    "v@:@");
    class_addMethod(c, sel_registerName("updateFence:"),
                    reinterpret_cast<IMP>(
                        +[](id, SEL, id fence) { fence_log.updated = fence; }),
                    "v@:@");
    objc_registerClassPair(c);
    return c;
  }();
  return class_createInstance(fake_class, 0);
}

struct Ended {
  void* fence;
  Bytes reads, writes;
};

static Bytes ToBytes(uint32_t start, uint32_t length) {
  Bytes bytes;
  for (uint64_t i = start; i < uint64_t(start) + length && i < kBufferSize;
       ++i) {
    bytes.set(size_t(i));
  }
  return bytes;
}

// Against a list of the bytes each encoder accessed.
TEST_CASE("Hazards of random ranges", "[metal_buffer_hazards]") {
  MTL::Device* device = MTL::CreateSystemDefaultDevice();
  if (!device) {
    return;
  }
  MTL::CommandQueue* queue = device->newCommandQueue();
  auto* encoder_object =
      reinterpret_cast<MTL::BlitCommandEncoder*>(NewFakeEncoder());
  std::mt19937 random(248);
  uint64_t wrong = 0, conflicts = 0, accesses = 0, waits = 0;
  for (uint32_t run = 0; run < 300; ++run) {
    // The queue only has so many command buffers at a time.
    NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
    MTL::CommandBuffer* command_buffer = queue->commandBuffer();
    DeferredResolveWrites resolve_writes;
    MetalBufferHazards hazards(device, kBufferSize, resolve_writes);
    std::vector<Ended> ended;
    // Short runs of adjacent ranges, few big ones or many small ones.
    const uint32_t max_length = UINT32_C(1) << (random() % 10);
    for (uint32_t e = 0; e < 8; ++e) {
      MetalBufferHazards::Encoder encoder;
      encoder.Begin(hazards, command_buffer, encoder_object);
      fence_log = FenceLog();
      Bytes reads, coarse_reads, writes;
      std::vector<void*> expected_waits;
      uint32_t next = 0;
      const uint32_t access_count = random() % 80;
      // How often the ranges are asked for before the end, from never on.
      const uint32_t question_rate = random() % 4;
      for (uint32_t i = 0; i < access_count; ++i) {
        uint32_t start = random() % 3 ? random() % kBufferSize : next;
        uint32_t length = random() % (max_length + 1);
        if (!(random() % 50)) {
          start = kBufferSize - random() % 4;
          length = random() % 2 ? UINT32_MAX - start : 8;
        }
        next = start + std::min(length, kBufferSize);
        const Bytes bytes = ToBytes(start, length);
        // Mostly reads, as draws do.
        const uint32_t kind = random() % 8;
        const bool write = kind == 0;
        const bool coarse = kind == 1;
        // Only a write looks at the reads, so mostly many are added first.
        const bool expected = (writes & bytes).any() ||
                              (write && ((reads | coarse_reads) & bytes).any());
        wrong += encoder.Access(start, length, write, coarse) != expected;
        conflicts += expected;
        ++accesses;
        (write ? writes : coarse ? coarse_reads : reads) |= bytes;
        for (const Ended& other : ended) {
          if ((((write ? other.reads | other.writes : other.writes) & bytes)
                   .any()) &&
              std::find(expected_waits.begin(), expected_waits.end(),
                        other.fence) == expected_waits.end()) {
            expected_waits.push_back(other.fence);
          }
        }
        for (uint32_t q = 0; q < question_rate && !(random() % 3); ++q) {
          const uint32_t q_start = random() % (kBufferSize + 4);
          const uint32_t q_length = random() % 40;
          const Bytes q_bytes = ToBytes(q_start, q_length);
          wrong += encoder.HasAccess(q_start, q_length) !=
                   ((reads | coarse_reads | writes) & q_bytes).any();
          wrong += encoder.HasReadAccess(q_start, q_length) !=
                   (reads & q_bytes).any();
          wrong += encoder.HasWriteAccess(q_start, q_length) !=
                   (writes & q_bytes).any();
        }
      }
      encoder.End();
      std::sort(fence_log.waited.begin(), fence_log.waited.end());
      std::sort(expected_waits.begin(), expected_waits.end());
      wrong += fence_log.waited != expected_waits;
      waits += expected_waits.size();
      const bool any = (reads | coarse_reads | writes).any();
      wrong += (fence_log.updated != nullptr) != any;
      if (any) {
        ended.push_back(Ended{fence_log.updated, reads | coarse_reads, writes});
      }
      // The records left for the encoders after it.
      for (uint32_t q = 0; q < 50; ++q) {
        const uint32_t start = random() % (kBufferSize + 4);
        const uint32_t length = random() % 6;
        const Bytes bytes = ToBytes(start, length);
        bool any_read = false, any_write = false;
        for (const Ended& other : ended) {
          any_read |= (other.reads & bytes).any();
          any_write |= (other.writes & bytes).any();
        }
        std::vector<MTL::CommandBuffer*> pending;
        wrong += hazards.HasPendingWrite(start, length) != any_write;
        wrong += hazards.HasUncommittedWrite(start, length) != any_write;
        // Not submitted.
        wrong += hazards.TryCollectPendingAccesses(start, length, pending) ==
                 (any_read || any_write);
      }
    }
    pool->release();
  }
  REQUIRE(wrong == 0);
  REQUIRE(conflicts > 1000);
  REQUIRE(accesses - conflicts > 1000);
  REQUIRE(waits > 1000);
  object_dispose(reinterpret_cast<id>(encoder_object));
  queue->release();
  device->release();
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
