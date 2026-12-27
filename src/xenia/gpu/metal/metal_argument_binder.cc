/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_argument_binder.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_shared_memory.h"
#include "xenia/gpu/metal/metal_texture_cache.h"

namespace xe {
namespace gpu {
namespace metal {

MetalArgumentBinder::MetalArgumentBinder(
    MetalCommandProcessor& command_processor)
    : command_processor_(command_processor) {}

void MetalArgumentBinder::ResetUploadCaches() {
  gather_key_ = {};
  constant_slices_.fill({});
  heap_slice_.slice = {};
  binding_indices_ = {};
  argument_buffer_slice_.slice = {};
}

bool MetalArgumentBinder::Upload(const ConstantBlock& block, Slice& slice_out,
                                 uint32_t alignment) {
  uint8_t* mapping;
  if (!command_processor_.AcquireSpirvArgumentBufferSlice(
          std::max(block.size, uint32_t(1)), alignment, &slice_out.buffer,
          &slice_out.offset, /*gpu_written=*/false, &mapping,
          &slice_out.gpu_address)) {
    return false;
  }
  if (!block.size) {
    *mapping = 0;
  } else if (block.packed_for) {
    PackFloatConstants(block, mapping);
  } else {
    std::memcpy(mapping, block.data, block.size);
  }
  return true;
}

void MetalArgumentBinder::PackFloatConstants(const ConstantBlock& block,
                                             uint8_t* out) {
  const auto* const registers = static_cast<const uint8_t*>(block.data);
  const auto& bitmap = block.packed_for->constant_register_map().float_bitmap;
  for (uint32_t i = 0; i < std::size(bitmap); ++i) {
    uint64_t bits = bitmap[i];
    uint32_t first;
    while (xe::bit_scan_forward(bits, &first)) {
      // A run of used constants is contiguous in the registers and in the
      // packed constants alike.
      const uint32_t run = uint32_t(std::countr_one(bits >> first));
      bits = first + run < 64 ? bits & (~uint64_t(0) << (first + run)) : 0;
      std::memcpy(out, registers + (i * 64 + first) * 16, run * 16);
      out += run * 16;
    }
  }
}

void MetalArgumentBinder::LayOutStages(
    const SpirvShader* const (&shaders)[kStageCount]) {
  heap_.clear();
  resident_textures_.clear();
  resident_textures_changed_ = true;
  gathered_fetch_mask_ = 0;
  for (uint32_t stage = 0; stage < kStageCount; ++stage) {
    stage_heap_starts_[stage] = uint32_t(heap_.size());
    if (!shaders[stage]) {
      continue;
    }
    auto add = [this](const auto& bindings) {
      for (const auto& binding : bindings) {
        gathered_fetch_mask_ |= UINT32_C(1) << binding.fetch_constant;
      }
      heap_.resize(heap_.size() + bindings.size());
    };
    add(shaders[stage]->GetTextureBindingsAfterTranslation());
    add(shaders[stage]->GetSamplerBindingsAfterTranslation());
  }
  resident_textures_.resize(heap_.size());
}

void MetalArgumentBinder::GatherStage(const SpirvShader& shader, uint32_t index,
                                      uint32_t fetch_mask) {
  MetalTextureCache* texture_cache = command_processor_.texture_cache();
  for (const SpirvShader::TextureBinding& binding :
       shader.GetTextureBindingsAfterTranslation()) {
    const uint32_t entry_index = index++;
    if (!(fetch_mask & (UINT32_C(1) << binding.fetch_constant))) {
      continue;
    }
    const Bindless<MTL::Texture>& bound = texture_cache->GetTextureForBinding(
        binding.fetch_constant, binding.dimension, binding.is_signed != 0);
    MTL::Texture* texture = bound.get();
    uint64_t id = bound.id();
    // What a patch's effects have the title read instead.
    MetalFrameEffects* const effects = command_processor_.frame_effects();
    if (effects && shader.type() == xenos::ShaderType::kPixel &&
        binding.dimension == xenos::FetchOpDimension::kCube) {
      if (MTL::Texture* const replaced = effects->Replace(
              shader.ucode_data_hash(), binding.fetch_constant, texture)) {
        texture = replaced;
        id = replaced->gpuResourceID()._impl;
      }
    }
    heap_[entry_index].texture_view_id = id;
    if (texture != resident_textures_[entry_index]) {
      resident_textures_[entry_index] = texture;
      resident_textures_changed_ = true;
    }
  }

  for (const SpirvShader::SamplerBinding& binding :
       shader.GetSamplerBindingsAfterTranslation()) {
    const uint32_t entry_index = index++;
    if (!(fetch_mask & (UINT32_C(1) << binding.fetch_constant))) {
      continue;
    }
    heap_[entry_index].gpu_va = texture_cache->GetSamplerId(
        texture_cache->GetSamplerParameters(binding));
  }
}

uint32_t MetalArgumentBinder::UpdateGatheredFetchConstants() {
  MetalTextureCache* texture_cache = command_processor_.texture_cache();
  const uint32_t* fetch_words = texture_cache->texture_fetch_constant_words();
  uint32_t changed_mask = 0;
  uint32_t fetch_mask = gathered_fetch_mask_;
  uint32_t fetch_index;
  while (xe::bit_scan_forward(fetch_mask, &fetch_index)) {
    fetch_mask = xe::clear_lowest_bit(fetch_mask);
    uint32_t* gathered_words = gathered_fetch_words_.data() + fetch_index * 6;
    uint64_t generation = texture_cache->binding_generation(fetch_index);
    if (std::memcmp(fetch_words + fetch_index * 6, gathered_words,
                    6 * sizeof(uint32_t)) ||
        gathered_binding_generations_[fetch_index] != generation) {
      std::memcpy(gathered_words, fetch_words + fetch_index * 6,
                  6 * sizeof(uint32_t));
      gathered_binding_generations_[fetch_index] = generation;
      changed_mask |= UINT32_C(1) << fetch_index;
    }
  }
  return changed_mask;
}

bool MetalArgumentBinder::Bind(const SpirvShader* vertex_shader,
                               const SpirvShader* pixel_shader,
                               const Constants& constants, bool memexport_used,
                               bool encoder_unchanged) {
  SCOPE_profile_cpu_i("gpu", "MetalArgumentBinder::Bind");
  const SpirvShader* const shaders[kStageCount] = {vertex_shader, pixel_shader};
  MetalFrameEffects* const effects = command_processor_.frame_effects();
  const GatherKey gather_key = {
      vertex_shader,
      pixel_shader,
      command_processor_.texture_cache()->binding_state_generation(),
      effects ? effects->replace_generation() : 0,
  };
  Bound bound = {gather_key,
                 {},
                 command_processor_.texture_cache()->binding_update_count(),
                 memexport_used};
  for (uint32_t i = 0; i < kConstantCount; ++i) {
    bound.constant_revisions[i] = constants[i].revision;
  }
  if (encoder_unchanged && bound == bound_) {
    return true;
  }
  bound_ = {};

  const bool layout_changed =
      gather_key != gather_key_ || !heap_slice_.slice.buffer;
  if (layout_changed) {
    LayOutStages(shaders);
    if (heap_.size() > kMaxHeapEntries) {
      XELOGE("MetalArgumentBinder: {} textures and samplers in a draw",
             heap_.size());
      gather_key_ = {};
      return false;
    }
    gather_key_ = gather_key;
  }
  uint32_t fetch_mask = UpdateGatheredFetchConstants();
  if (layout_changed) {
    fetch_mask = UINT32_MAX;
  }

  // Uploads the values that are their own key.
  auto upload_values = [this](const auto& values,
                              uint32_t alignment = kSliceAlignment) {
    return [this, &values, alignment](Slice& out) {
      return Upload(
          {values.data(), uint32_t(values.size() * sizeof(values[0]))}, out,
          alignment);
    };
  };
  // Without a gather the heap still contains exactly the uploaded bytes.
  if (fetch_mask) {
    for (uint32_t stage = 0; stage < kStageCount; ++stage) {
      if (shaders[stage]) {
        GatherStage(*shaders[stage], stage_heap_starts_[stage], fetch_mask);
      }
    }
    heap_slice_.GetOrUpload(heap_,
                            upload_values(heap_, sizeof(DescriptorEntry)));
  }
  Slice heap = heap_slice_.slice;
  const uint32_t heap_start =
      uint32_t(heap.offset / sizeof(DescriptorEntry)) % kMaxHeapEntries;
  heap.offset -= heap_start * sizeof(DescriptorEntry);
  if (!binding_indices_.buffer) {
    std::array<BindingIndices, kMaxHeapEntries * 2> indices;
    for (uint32_t i = 0; i < indices.size(); ++i) {
      indices[i] = {i, i};
    }
    upload_values(indices)(binding_indices_);
  }

  ArgumentBuffer arguments{};
  ResidentBuffers buffers = {heap.buffer, binding_indices_.buffer};
  size_t buffer_count = 2;
  auto reference = [&](uint32_t slot, const Slice& slice) {
    arguments[slot] = slice.gpu_address;
    buffers[buffer_count++] = slice.buffer;
  };
  for (uint32_t i = 0; i < kConstantCount; ++i) {
    const ConstantBlock& block = constants[i];
    reference(i, constant_slices_[i].GetOrUpload(
                     {block.size, block.revision},
                     [&](Slice& out) { return Upload(block, out); }));
  }
  for (uint32_t stage = 0; stage < kStageCount; ++stage) {
    arguments[kTextureIndicesVertex + stage] =
        binding_indices_.gpu_address +
        (heap_start + stage_heap_starts_[stage]) * sizeof(BindingIndices);
  }
  const MetalSharedMemory& shared_memory = *command_processor_.shared_memory();
  arguments[kSharedMemorySrv] = shared_memory.gpu_address();
  arguments[kSharedMemoryUav] = shared_memory.gpu_address();
  const Slice& argument_buffer =
      argument_buffer_slice_.GetOrUpload(arguments, upload_values(arguments));
  buffers[buffer_count] = argument_buffer.buffer;
  if (std::find(buffers.cbegin(), buffers.cend(), nullptr) != buffers.cend()) {
    XELOGE("MetalArgumentBinder: failed to allocate a draw's buffers");
    return false;
  }

  MetalRenderEncoderProxy& render_encoder = command_processor_.render_encoder();
  for (uint32_t stage = 0; stage < kStageCount; ++stage) {
    auto bind = [&](const Slice& slice, uint32_t bind_point) {
      if (stage == kStagePixel) {
        render_encoder.setFragmentBuffer(slice.buffer, slice.offset,
                                         bind_point);
      } else {
        render_encoder.setVertexBuffer(slice.buffer, slice.offset, bind_point);
      }
    };
    // spirv2air declares a heap only in a function that has textures or
    // samplers.
    if (shaders[stage] &&
        !shaders[stage]->GetTextureBindingsAfterTranslation().empty()) {
      bind(heap, kDescriptorHeapBufferIndex);
    }
    if (shaders[stage] &&
        !shaders[stage]->GetSamplerBindingsAfterTranslation().empty()) {
      bind(heap, kSamplerHeapBufferIndex);
    }
    // Bound to the fragment stage without a pixel shader too: without it
    // Metal's validation reports draws whose fragment function declares it and
    // finds none bound (12 in a BF4 frame), so something has been relying on
    // the binding these draws leave behind.
    // TODO(xenios-jp): find those draws and have them bind it, then drop this.
    bind(argument_buffer, kArgumentBufferIndex);
  }

  // Binding covers only the buffers above; everything the shaders reach
  // through a GPU address has to be made resident explicitly.
  // Declarations only accumulate until the encoder's epoch changes, so if this
  // draw's set equals the one the last draw declared in the same epoch, every
  // call below would find its resource already declared with its usage.
  constexpr MTL::RenderStages kBothStages =
      MTL::RenderStageVertex | MTL::RenderStageFragment;
  const uint64_t epoch = command_processor_.render_encoder_resource_epoch();
  if (declared_epoch_ == epoch && !resident_textures_changed_ &&
      declared_shared_memory_write_ == memexport_used &&
      declared_buffers_ == buffers) {
    bound_ = bound;
    return true;
  }
  for (size_t i = 0; i < buffers.size(); ++i) {
    // Most slices share a page: skip a repeat of the previous buffer.
    if (!i || buffers[i] != buffers[i - 1]) {
      command_processor_.UseRenderEncoderResource(
          buffers[i], MTL::ResourceUsageRead, kBothStages);
    }
  }
  command_processor_.UseRenderEncoderResource(
      shared_memory.GetBuffer(),
      memexport_used ? MTL::ResourceUsageRead | MTL::ResourceUsageWrite
                     : MTL::ResourceUsageRead,
      kBothStages);
  for (size_t i = 0; i < resident_textures_.size(); ++i) {
    command_processor_.UseRenderEncoderResource(
        resident_textures_[i], MTL::ResourceUsageRead,
        i < stage_heap_starts_[1] ? MTL::RenderStageVertex
                                  : MTL::RenderStageFragment);
  }
  declared_epoch_ = epoch;
  declared_buffers_ = buffers;
  declared_shared_memory_write_ = memexport_used;
  resident_textures_changed_ = false;
  bound_ = bound;
  return true;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
