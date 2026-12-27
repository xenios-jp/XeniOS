/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_zpd_visibility_pool.h"

#include "xenia/base/logging.h"

namespace xe {
namespace gpu {
namespace metal {

std::unique_ptr<MetalZPDVisibilityPool> MetalZPDVisibilityPool::Create(
    MTL::Device* device, uint32_t capacity) {
  auto pool =
      std::unique_ptr<MetalZPDVisibilityPool>(new MetalZPDVisibilityPool);
  auto create_buffer = [&](const char* label) {
    auto buffer = NS::TransferPtr(device->newBuffer(
        capacity * sizeof(uint64_t), MTL::ResourceStorageModeShared));
    if (buffer) {
      buffer->setLabel(NS::String::string(label, NS::UTF8StringEncoding));
    }
    return buffer;
  };
  pool->visibility_buffer_ = create_buffer("XeniaZPDVisibility");
  pool->results_buffer_ = pool->visibility_buffer_;
  // The accumulate result type exists from macOS and iOS 26, and is only used
  // on Apple7 and newer. With the reset result type, a new render encoder
  // resets the results: they are kept in a buffer of their own, so later passes
  // cannot erase segments that have not been read back yet.
  bool accumulates = false;
  if (__builtin_available(macOS 26.0, iOS 26.0, *)) {
    accumulates = device->supportsFamily(MTL::GPUFamilyApple7);
  }
  if (!accumulates) {
    pool->results_buffer_ = create_buffer("XeniaZPDReadback");
  }
  if (!pool->visibility_buffer_ || !pool->results_buffer_) {
    XELOGW(
        "MetalZPDVisibilityPool: Failed to allocate the ZPD visibility "
        "buffers, falling back to fake sample counts.");
    return nullptr;
  }
  for (uint32_t i = capacity; i > 0; --i) {
    pool->free_indices_.push_back(i - 1);
  }
  return pool;
}

uint32_t MetalZPDVisibilityPool::Acquire() {
  const uint32_t index = free_indices_.back();
  free_indices_.pop_back();
  results()[index] = 0;
  if (!uses_accumulation()) {
    render_pass_indices_.push_back(index);
  }
  return index;
}

void MetalZPDVisibilityPool::EndRenderPass(MTL::BlitCommandEncoder* blit) {
  if (!blit) {
    XELOGE("MetalZPDVisibilityPool: Failed to preserve visibility results");
  }
  for (uint32_t index : render_pass_indices_) {
    if (blit) {
      blit->copyFromBuffer(visibility_buffer_.get(), GetOffset(index),
                           results_buffer_.get(), GetOffset(index),
                           sizeof(uint64_t));
    } else {
      // A result that was lost isn't known to be zero. Count one visible
      // sample, the same floor an abandoned report gets, so culling doesn't
      // flash occluded.
      results()[index] = 1;
    }
  }
  if (blit) {
    blit->endEncoding();
  }
  render_pass_indices_.clear();
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
