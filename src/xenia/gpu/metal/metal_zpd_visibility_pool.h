/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_ZPD_VISIBILITY_POOL_H_
#define XENIA_GPU_METAL_METAL_ZPD_VISIBILITY_POOL_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "xenia/ui/metal/metal_api.h"

namespace xe {
namespace gpu {
namespace metal {

// Small virtual query pool over one Metal visibility result buffer. Each
// acquired slot maps to one 8-byte visibility-buffer offset and one physical
// ZPD query segment, never to a guest ZPD address.
class MetalZPDVisibilityPool {
 public:
  // Null if the buffers can't be allocated.
  static std::unique_ptr<MetalZPDVisibilityPool> Create(MTL::Device* device,
                                                        uint32_t capacity);

  static size_t GetOffset(uint32_t index) { return index * sizeof(uint64_t); }
  MTL::Buffer* visibility_buffer() const { return visibility_buffer_.get(); }
  bool uses_accumulation() const {
    return results_buffer_.get() == visibility_buffer_.get();
  }

  // Call after ending every render pass that acquired slots. Without
  // accumulation, preserve its results before the next pass resets them.
  bool HasRenderPassResults() const { return !render_pass_indices_.empty(); }
  // Copies this render pass's results with BLIT (null when none could be
  // made), and ends BLIT.
  void EndRenderPass(MTL::BlitCommandEncoder* blit);

  bool has_free_indices() const { return !free_indices_.empty(); }
  // Only with free indices.
  uint32_t Acquire();
  void Release(uint32_t index) { free_indices_.push_back(index); }

  // The sample count of the slot. The command buffer containing its work must
  // have completed.
  uint64_t Read(uint32_t index) const { return results()[index]; }

 private:
  MetalZPDVisibilityPool() = default;
  uint64_t* results() const {
    return static_cast<uint64_t*>(results_buffer_->contents());
  }

  NS::SharedPtr<MTL::Buffer> visibility_buffer_;
  // What the CPU reads: the visibility buffer itself with accumulation.
  NS::SharedPtr<MTL::Buffer> results_buffer_;
  std::vector<uint32_t> free_indices_;
  std::vector<uint32_t> render_pass_indices_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_ZPD_VISIBILITY_POOL_H_
