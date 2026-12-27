/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_PRIMITIVE_PROCESSOR_H_
#define XENIA_GPU_METAL_METAL_PRIMITIVE_PROCESSOR_H_

#include <utility>
#include <vector>

#include "third_party/metal-cpp/Metal/Metal.hpp"

#include "xenia/gpu/primitive_processor.h"
#include "xenia/ui/metal/metal_upload_buffer_pool.h"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;

class MetalPrimitiveProcessor : public PrimitiveProcessor {
 public:
  MetalPrimitiveProcessor(MetalCommandProcessor& command_processor,
                          const RegisterFile& register_file, Memory& memory,
                          TraceWriter& trace_writer,
                          SharedMemory& shared_memory);

  bool Initialize();

  void BeginFrame();
  void EndFrame();

  MTL::Buffer* GetBuiltinIndexBuffer() const {
    return builtin_index_buffer_.get();
  }
  MTL::Buffer* GetConvertedIndexBuffer(size_t handle,
                                       uint64_t& offset_bytes_out) const {
    offset_bytes_out = converted_index_buffers_[handle].second;
    return converted_index_buffers_[handle].first;
  }

 protected:
  bool InitializeBuiltinIndexBuffer(
      size_t size_bytes, std::function<void(void*)> fill_callback) override;

  void* RequestHostConvertedIndexBufferForCurrentFrame(
      xenos::IndexFormat format, uint32_t index_count, bool coalign_for_simd,
      uint32_t coalignment_original_address,
      size_t& backend_handle_out) override;

 private:
  MetalCommandProcessor& command_processor_;

  // With the offsets in bytes.
  std::vector<std::pair<MTL::Buffer*, uint64_t>> converted_index_buffers_;

  // Built-in index buffer for primitive type conversion
  NS::SharedPtr<MTL::Buffer> builtin_index_buffer_;

  // Pages are tagged with frame indices.
  ui::metal::MetalUploadBufferPool frame_index_buffer_pool_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_PRIMITIVE_PROCESSOR_H_
