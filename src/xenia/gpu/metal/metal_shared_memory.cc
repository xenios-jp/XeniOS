/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_shared_memory.h"

#include "xenia/base/logging.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/metal/metal_command_processor.h"

namespace xe {
namespace gpu {
namespace metal {

MetalSharedMemory::MetalSharedMemory(MetalCommandProcessor& command_processor,
                                     Memory& memory, TraceWriter& trace_writer)
    : SharedMemory(memory),
      command_processor_(command_processor),
      trace_writer_(trace_writer),
      hazards_(command_processor.GetMetalDevice(), kBufferSize,
               command_processor.resolve_writes()) {}

void MetalSharedMemory::OnGuestMemoryRead(uint32_t start,
                                          uint32_t length) const {
  command_processor_.resolve_writes().Read(start, length);
}

bool MetalSharedMemory::Initialize() {
  InitializeCommon();

  buffer_ = NS::TransferPtr(command_processor_.GetMetalDevice()->newBuffer(
      memory().TranslatePhysical(0), kBufferSize,
      MTL::ResourceStorageModeShared | MTL::ResourceHazardTrackingModeUntracked,
      nullptr));
  if (!buffer_) {
    XELOGE("Metal shared memory: no buffer could be made of guest memory");
    return false;
  }
  gpu_address_ = buffer_->gpuAddress();
  buffer_is_guest_memory_ = true;
  return true;
}

bool MetalSharedMemory::UploadRanges(
    const std::pair<uint32_t, uint32_t>* upload_page_ranges,
    uint32_t num_upload_ranges) {
  SCOPE_profile_cpu_f("gpu");
  for (uint32_t i = 0; i < num_upload_ranges; ++i) {
    uint32_t start = upload_page_ranges[i].first << page_size_log2();
    uint32_t length = upload_page_ranges[i].second << page_size_log2();
    trace_writer_.WriteMemoryRead(start, length);
    MakeRangeValid(start, length, false);
  }
  return true;
}

void MetalSharedMemory::InitializeTraceDownloads() {
  PrepareForTraceDownload();
  for (const auto& [start, length] : trace_download_ranges()) {
    trace_writer_.WriteMemoryRead(start, length);
  }
  ReleaseTraceDownloadRanges();
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
