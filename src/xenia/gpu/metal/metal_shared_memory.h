/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_SHARED_MEMORY_H_
#define XENIA_GPU_METAL_METAL_SHARED_MEMORY_H_

// The GPU's buffer is the guest's physical memory itself, nothing is copied.

#include "xenia/gpu/metal/metal_buffer_hazards.h"
#include "xenia/gpu/shared_memory.h"
#include "xenia/gpu/trace_writer.h"
#include "xenia/ui/metal/metal_api.h"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;
class MetalSharedMemory : public SharedMemory {
 public:
  MetalSharedMemory(MetalCommandProcessor& command_processor, Memory& memory,
                    TraceWriter& trace_writer);
  bool Initialize();

  MTL::Buffer* GetBuffer() const { return buffer_.get(); }
  uint64_t gpu_address() const { return gpu_address_; }
  // Every encoder accessing the untracked buffer reports its ranges here.
  MetalBufferHazards& hazards() { return hazards_; }
  const uint8_t* GetXboxRamBase() const {
    return static_cast<const uint8_t*>(memory().TranslatePhysical(0));
  }

  bool UploadRanges(const std::pair<uint32_t, uint32_t>* upload_page_ranges,
                    uint32_t num_upload_ranges) override;

  // Writes what the GPU has written to the trace. Nothing is submitted - the
  // caller must await the GPU.
  void InitializeTraceDownloads();

 private:
  void OnGuestMemoryRead(uint32_t start, uint32_t length) const override;
  bool IsTraceOpen() const override { return trace_writer_.is_open(); }

  MetalCommandProcessor& command_processor_;
  TraceWriter& trace_writer_;
  NS::SharedPtr<MTL::Buffer> buffer_;
  uint64_t gpu_address_ = 0;
  MetalBufferHazards hazards_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif
