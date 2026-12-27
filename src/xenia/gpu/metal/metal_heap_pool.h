/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_HEAP_POOL_H_
#define XENIA_GPU_METAL_METAL_HEAP_POOL_H_

#include <cstddef>
#include <vector>

#include "third_party/metal-cpp/Metal/Metal.hpp"

namespace xe {
namespace gpu {
namespace metal {

class MetalHeapPool {
 public:
  explicit MetalHeapPool(MTL::Device* device);

  // Of the private storage mode. Null if the pool may not grow further.
  MTL::Texture* CreateTexture(MTL::TextureDescriptor* descriptor);

 private:
  MTL::Device* device_;
  size_t max_heap_bytes_;
  size_t total_heap_bytes_ = 0;
  std::vector<NS::SharedPtr<MTL::Heap>> heaps_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_HEAP_POOL_H_
