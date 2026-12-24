/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <objc/runtime.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/metal_encode_queue.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

// Written by whichever thread encodes, which the queue never lets both do.
static std::vector<uint32_t> encoded;

static MTL::RenderCommandEncoder* NewFakeEncoder() {
  static Class fake_class = [] {
    Class c = objc_allocateClassPair(objc_getClass("NSObject"),
                                     "XeFakeRenderEncoder", 0);
    class_addMethod(
        c,
        sel_registerName("setStencilFrontReferenceValue:backReferenceValue:"),
        reinterpret_cast<IMP>(+[](id, SEL, uint32_t front, uint32_t) {
          encoded.push_back(front);
        }),
        "v@:II");
    objc_registerClassPair(c);
    return c;
  }();
  return reinterpret_cast<MTL::RenderCommandEncoder*>(
      class_createInstance(fake_class, 0));
}

// The whole order, over runs shorter and longer than what wakes the encode
// thread and than the ring, with it asleep, encoding or finished.
TEST_CASE("Encode queue keeps every packet in order", "[metal_encode_queue]") {
  MTL::RenderCommandEncoder* encoder = NewFakeEncoder();
  std::mt19937 random(248);
  uint64_t wrong = 0;
  for (uint32_t run = 0; run < 40; ++run) {
    encoded.clear();
    uint32_t recorded = 0;
    {
      MetalEncodeQueue queue;
      queue.SetEncoder(encoder);
      for (uint32_t pass = 0; pass < 60; ++pass) {
        static const uint32_t kLengths[] = {0,   1,   31,   32,    33,   63,
                                            64,  511, 512,  513,   1024, 1025,
                                            700, 5,   3000, 16384, 40000};
        const uint32_t length = kLengths[random() % 17];
        const uint32_t publish = 1 + random() % 40;
        for (uint32_t i = 0; i < length; ++i) {
          auto& packet = queue.Record(MetalEncodeQueue::Op::kStencilReferences);
          packet.u32[0] = recorded++;
          packet.u32[1] = 0;
          if (!(i % publish)) {
            queue.Publish();
          }
        }
        switch (random() % 4) {
          case 0:
            // Let the encode thread get through it and sleep.
            queue.Publish();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            break;
          case 1:
            // The next pass goes on without a drain.
            continue;
          default:
            break;
        }
        queue.Drain();
        // All of it, and the encoder is the command thread's now.
        wrong += encoded.size() != recorded;
      }
      // Sometimes with packets left for the destructor.
    }
    wrong += encoded.size() != recorded;
    for (uint32_t i = 0; i < encoded.size(); ++i) {
      wrong += encoded[i] != i;
    }
  }
  REQUIRE(wrong == 0);
  object_dispose(reinterpret_cast<id>(encoder));
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
