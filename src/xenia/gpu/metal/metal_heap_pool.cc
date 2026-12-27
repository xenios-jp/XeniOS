/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_heap_pool.h"

#include <algorithm>

#include "xenia/base/logging.h"
#include "xenia/base/math.h"

namespace xe {
namespace gpu {
namespace metal {

MetalHeapPool::MetalHeapPool(MTL::Device* device)
    : device_(device),
      // A quarter of what the device recommends.
      max_heap_bytes_(
          std::clamp<uint64_t>(device->recommendedMaxWorkingSetSize() / 4,
                               256ull << 20, 1ull << 30)) {}

MTL::Texture* MetalHeapPool::CreateTexture(MTL::TextureDescriptor* descriptor) {
  MTL::SizeAndAlign size_align = device_->heapTextureSizeAndAlign(descriptor);
  if (!size_align.size || !size_align.align) {
    return nullptr;
  }
  for (const NS::SharedPtr<MTL::Heap>& heap : heaps_) {
    if (heap->maxAvailableSize(size_align.align) >= size_align.size) {
      return heap->newTexture(descriptor);
    }
  }

  constexpr size_t kMinHeapSize = 32 << 20;
  size_t heap_size =
      xe::next_pow2(std::max(size_t(size_align.size), kMinHeapSize));
  if (total_heap_bytes_ + heap_size > max_heap_bytes_) {
    return nullptr;
  }
  auto heap_descriptor = NS::TransferPtr(MTL::HeapDescriptor::alloc()->init());
  heap_descriptor->setStorageMode(MTL::StorageModePrivate);
  heap_descriptor->setHazardTrackingMode(MTL::HazardTrackingModeTracked);
  heap_descriptor->setSize(heap_size);
  auto heap = NS::TransferPtr(device_->newHeap(heap_descriptor.get()));
  if (!heap) {
    XELOGE("MetalHeapPool: failed to create heap ({} bytes)", heap_size);
    return nullptr;
  }
  heap->setLabel(
      NS::String::string("Xenia Texture Heap", NS::UTF8StringEncoding));
  total_heap_bytes_ += heap_size;
  heaps_.push_back(std::move(heap));
  return heaps_.back()->newTexture(descriptor);
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
