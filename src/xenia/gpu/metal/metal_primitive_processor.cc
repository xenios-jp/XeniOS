/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_primitive_processor.h"

#include "xenia/base/logging.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/metal/metal_command_processor.h"

namespace xe {
namespace gpu {
namespace metal {

MetalPrimitiveProcessor::MetalPrimitiveProcessor(
    MetalCommandProcessor& command_processor, const RegisterFile& register_file,
    Memory& memory, TraceWriter& trace_writer, SharedMemory& shared_memory)
    : PrimitiveProcessor(register_file, memory, trace_writer, shared_memory),
      command_processor_(command_processor),
      frame_index_buffer_pool_(command_processor.GetMetalDevice(),
                               "Xenia Converted Index Buffer") {
  static_assert(kMinRequiredConvertedIndexBufferSize <=
                ui::GraphicsUploadBufferPool::kDefaultPageSize);
}

bool MetalPrimitiveProcessor::Initialize() {
  // Point sprites and rectangle lists must be expanded in the vertex shader
  // because Metal has no geometry shaders.  The SpirvShaderTranslator has
  // built-in support for kPointListAsTriangleStrip and
  // kRectangleListAsTriangleStrip host vertex shader types.
  if (!InitializeCommon(true,     // full_32bit_vertex_indices_supported
                        false,    // triangle_fans_supported (will convert)
                        false,    // line_loops_supported (will convert)
                        false,    // quad_lists_supported (will convert)
                        false,    // point_sprites_without_expansion
                        false,    // rectangle_lists_without_expansion
                        true)) {  // primitive_reset_always_enabled
    return false;
  }
  return true;
}

void MetalPrimitiveProcessor::BeginFrame() {
  SCOPE_profile_cpu_f("gpu");
  frame_index_buffer_pool_.Reclaim(command_processor_.GetCompletedFrame());
}

void MetalPrimitiveProcessor::EndFrame() {
  SCOPE_profile_cpu_f("gpu");
  ClearPerFrameCache();
  converted_index_buffers_.clear();
}

bool MetalPrimitiveProcessor::InitializeBuiltinIndexBuffer(
    size_t size_bytes, std::function<void(void*)> fill_callback) {
  builtin_index_buffer_ =
      NS::TransferPtr(command_processor_.GetMetalDevice()->newBuffer(
          size_bytes, MTL::ResourceStorageModeShared));
  if (!builtin_index_buffer_) {
    XELOGE("Failed to create Metal built-in index buffer");
    return false;
  }
  builtin_index_buffer_->setLabel(NS::String::string(
      "Xenia Built-in Index Buffer", NS::UTF8StringEncoding));
  fill_callback(builtin_index_buffer_->contents());
  return true;
}

void* MetalPrimitiveProcessor::RequestHostConvertedIndexBufferForCurrentFrame(
    xenos::IndexFormat format, uint32_t index_count, bool coalign_for_simd,
    uint32_t coalignment_original_address, size_t& backend_handle_out) {
  SCOPE_profile_cpu_f("gpu");
  size_t index_size = format == xenos::IndexFormat::kInt16 ? sizeof(uint16_t)
                                                           : sizeof(uint32_t);
  MTL::Buffer* buffer;
  size_t offset;
  uint8_t* mapping = frame_index_buffer_pool_.Request(
      command_processor_.GetCurrentFrame(),
      index_size * index_count +
          (coalign_for_simd ? XE_GPU_PRIMITIVE_PROCESSOR_SIMD_SIZE : 0),
      index_size, buffer, offset);
  if (!mapping) {
    return nullptr;
  }
  if (coalign_for_simd) {
    ptrdiff_t coalignment_offset =
        GetSimdCoalignmentOffset(mapping, coalignment_original_address);
    mapping += coalignment_offset;
    offset += coalignment_offset;
  }
  backend_handle_out = converted_index_buffers_.size();
  converted_index_buffers_.emplace_back(buffer, offset);
  return mapping;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
