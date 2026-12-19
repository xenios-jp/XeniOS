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
#include <cstring>

#include "xenia/base/assert.h"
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

MetalArgumentBinder::~MetalArgumentBinder() { ReleaseResourceIds(); }

template <typename T>
uint64_t MetalArgumentBinder::GetResourceId(T* object) {
  ResourceIdEntry& entry =
      resource_ids_[(uint64_t(uintptr_t(object)) * 0x9E3779B97F4A7C15ull) >>
                    (64 - kResourceIdEntryCountLog2)];
  if (entry.object != object) {
    if (entry.object) {
      entry.object->release();
    }
    object->retain();
    entry.object = object;
    entry.id = object->gpuResourceID()._impl;
  }
  return entry.id;
}

void MetalArgumentBinder::ReleaseResourceIds() {
  for (ResourceIdEntry& entry : resource_ids_) {
    if (entry.object) {
      entry.object->release();
      entry = {};
    }
  }
}

void MetalArgumentBinder::ResetUploadCaches() {
  ReleaseResourceIds();
  gather_cache_valid_ = false;
  for (auto& cache : constant_slices_) {
    cache.Reset();
  }
  for (auto& cache : stage_index_slices_) {
    cache.Reset();
  }
  descriptor_heap_slices_valid_ = false;
  cached_texture_heap_slice_ = {};
  cached_sampler_heap_slice_ = {};
  argument_buffer_slices_.Reset();
}

bool MetalArgumentBinder::Upload(const void* data, uint32_t size,
                                 Slice& slice_out) {
  uint32_t bytes = std::max(size, uint32_t(1));
  uint8_t* mapping;
  if (!command_processor_.AcquireSpirvArgumentBufferSlice(
          bytes, kSliceAlignment, &slice_out.buffer, &slice_out.offset,
          /*gpu_written=*/false, &mapping, &slice_out.gpu_address)) {
    return false;
  }
  if (data && size) {
    std::memcpy(mapping, data, size);
  } else {
    std::memset(mapping, 0, bytes);
  }
  return true;
}

bool MetalArgumentBinder::Upload(const ConstantBlock& block, Slice& slice_out) {
  if (!block.fill || !block.size) {
    return Upload(block.data, block.size, slice_out);
  }
  uint8_t* mapping;
  if (!command_processor_.AcquireSpirvArgumentBufferSlice(
          block.size, kSliceAlignment, &slice_out.buffer, &slice_out.offset,
          /*gpu_written=*/false, &mapping, &slice_out.gpu_address)) {
    return false;
  }
  block.fill(block.fill_context, mapping, block.size);
  return true;
}

bool MetalArgumentBinder::GatherStage(const SpirvShader* shader,
                                      StageRange& range, uint32_t fetch_mask,
                                      bool append) {
  if (append) {
    range.texture_start = uint32_t(texture_heap_entries_.size());
    range.sampler_start = uint32_t(sampler_heap_entries_.size());
    range.texture_count =
        shader ? uint32_t(shader->GetTextureBindingsAfterTranslation().size())
               : 0;
    range.sampler_count =
        shader ? uint32_t(shader->GetSamplerBindingsAfterTranslation().size())
               : 0;
    texture_heap_entries_.resize(range.texture_start + range.texture_count);
    resident_textures_.resize(range.texture_start + range.texture_count);
    sampler_heap_entries_.resize(range.sampler_start + range.sampler_count);
  }
  if (!shader) {
    return true;
  }

  MetalTextureCache* texture_cache = command_processor_.texture_cache();
  uint32_t index = range.texture_start;
  for (const SpirvShader::TextureBinding& binding :
       shader->GetTextureBindingsAfterTranslation()) {
    const uint32_t entry_index = index++;
    if (!(fetch_mask & (UINT32_C(1) << binding.fetch_constant))) {
      continue;
    }
    MTL::Texture* texture = texture_cache->GetTextureForBinding(
        binding.fetch_constant, binding.dimension, binding.is_signed != 0,
        /*cube_as_array=*/true);
    // What a patch's effects have the title read instead.
    MetalFrameEffects* const effects = command_processor_.frame_effects();
    if (effects && shader->type() == xenos::ShaderType::kPixel &&
        binding.dimension == xenos::FetchOpDimension::kCube) {
      if (MTL::Texture* const replaced = effects->Replace(
              shader->ucode_data_hash(), binding.fetch_constant, [&] {
                return texture_cache->GetTextureForBinding(
                    binding.fetch_constant, binding.dimension,
                    binding.is_signed != 0, /*cube_as_array=*/false);
              })) {
        texture = replaced;
      }
    }
    if (!texture) {
      switch (binding.dimension) {
        case xenos::FetchOpDimension::k3DOrStacked:
          texture = texture_cache->GetNullTexture3D();
          break;
        case xenos::FetchOpDimension::kCube:
          texture = texture_cache->GetNullTextureCube(/*as_array=*/true);
          break;
        default:
          texture = texture_cache->GetNullTexture2D();
          break;
      }
    }
    if (!texture) {
      XELOGE("MetalArgumentBinder: no texture for fetch constant {}",
             uint32_t(binding.fetch_constant));
      return false;
    }
    if (texture != resident_textures_[entry_index]) {
      texture_heap_entries_[entry_index].texture_view_id =
          GetResourceId(texture);
      resident_textures_[entry_index] = texture;
      resident_textures_changed_ = true;
    }
  }

  index = range.sampler_start;
  for (const SpirvShader::SamplerBinding& binding :
       shader->GetSamplerBindingsAfterTranslation()) {
    const uint32_t entry_index = index++;
    if (!(fetch_mask & (UINT32_C(1) << binding.fetch_constant))) {
      continue;
    }
    MTL::SamplerState* sampler = texture_cache->GetOrCreateSampler(
        texture_cache->GetSamplerParameters(binding));
    if (!sampler) {
      sampler = command_processor_.null_sampler();
    }
    if (!sampler) {
      XELOGE("MetalArgumentBinder: no sampler for fetch constant {}",
             uint32_t(binding.fetch_constant));
      return false;
    }
    sampler_heap_entries_[entry_index].gpu_va = GetResourceId(sampler);
  }
  return true;
}

uint32_t MetalArgumentBinder::UpdateGatheredFetchConstants() {
  MetalTextureCache* texture_cache = command_processor_.texture_cache();
  const uint32_t* fetch_words = texture_cache->texture_fetch_constant_words();
  uint32_t changed_mask = 0;
  uint32_t fetch_mask = gather_cache_fetch_mask_;
  uint32_t fetch_index;
  while (xe::bit_scan_forward(fetch_mask, &fetch_index)) {
    fetch_mask = xe::clear_lowest_bit(fetch_mask);
    uint32_t* gathered_words =
        gather_cache_fetch_words_.data() + fetch_index * 6;
    uint64_t generation = texture_cache->binding_generation(fetch_index);
    if (std::memcmp(fetch_words + fetch_index * 6, gathered_words,
                    6 * sizeof(uint32_t)) ||
        gather_cache_binding_generations_[fetch_index] != generation) {
      std::memcpy(gathered_words, fetch_words + fetch_index * 6,
                  6 * sizeof(uint32_t));
      gather_cache_binding_generations_[fetch_index] = generation;
      changed_mask |= UINT32_C(1) << fetch_index;
    }
  }
  return changed_mask;
}

bool MetalArgumentBinder::Bind(MTL::RenderCommandEncoder* encoder,
                               const SpirvShader* vertex_shader,
                               const SpirvShader* pixel_shader,
                               const Constants& constants, bool memexport_used,
                               uint32_t vertex_buffer_mask,
                               uint32_t pixel_buffer_mask) {
  SCOPE_profile_cpu_i("gpu", "MetalArgumentBinder::Bind");
  if (!encoder) {
    return false;
  }
  MetalTextureCache* texture_cache = command_processor_.texture_cache();
  MetalSharedMemory* shared_memory = command_processor_.shared_memory();
  MTL::Buffer* shared_memory_buffer =
      shared_memory ? shared_memory->GetBuffer() : nullptr;
  MTL::Buffer* runtime_data_buffer = command_processor_.null_buffer();
  if (!texture_cache || !shared_memory_buffer || !runtime_data_buffer) {
    return false;
  }

  const SpirvShader* stage_shaders[kStageCount] = {};
  stage_shaders[kStageVertex] = vertex_shader;
  stage_shaders[kStagePixel] = pixel_shader;
  StageRange stage_ranges[kStageCount];
  const GatherKey gather_key = {
      vertex_shader,
      pixel_shader,
      texture_cache->binding_state_generation(),
  };
  // Textures the effects have the title read instead change without the
  // generation.
  MetalFrameEffects* const effects = command_processor_.frame_effects();
  const uint32_t replaced = effects ? effects->replace_generation() : 0;
  if (gather_cache_valid_ && gather_key == gather_cache_key_ &&
      replaced == gather_cache_replaced_) {
    std::copy(gather_cache_ranges_.begin(), gather_cache_ranges_.end(),
              stage_ranges);
    // Only the bindings of the fetch constants whose words or texture binding
    // changed since the gather are gathered again.
    const uint32_t changed_mask = UpdateGatheredFetchConstants();
    for (uint32_t stage = 0; changed_mask && stage < kStageCount; ++stage) {
      if (!GatherStage(stage_shaders[stage], stage_ranges[stage], changed_mask,
                       /*append=*/false)) {
        gather_cache_valid_ = false;
        return false;
      }
    }
  } else {
    gather_cache_valid_ = false;
    texture_heap_entries_.clear();
    sampler_heap_entries_.clear();
    resident_textures_.clear();
    resident_textures_changed_ = true;
    for (uint32_t stage = 0; stage < kStageCount; ++stage) {
      if (!GatherStage(stage_shaders[stage], stage_ranges[stage], UINT32_MAX,
                       /*append=*/true)) {
        return false;
      }
    }
    gather_cache_key_ = gather_key;
    gather_cache_replaced_ = replaced;
    std::copy(stage_ranges, stage_ranges + kStageCount,
              gather_cache_ranges_.begin());
    uint32_t fetch_mask = 0;
    for (const SpirvShader* shader : stage_shaders) {
      if (!shader) {
        continue;
      }
      for (const SpirvShader::TextureBinding& binding :
           shader->GetTextureBindingsAfterTranslation()) {
        fetch_mask |= UINT32_C(1) << binding.fetch_constant;
      }
      for (const SpirvShader::SamplerBinding& binding :
           shader->GetSamplerBindingsAfterTranslation()) {
        fetch_mask |= UINT32_C(1) << binding.fetch_constant;
      }
    }
    gather_cache_fetch_mask_ = fetch_mask;
    UpdateGatheredFetchConstants();
    gather_cache_valid_ = true;
  }

  Slice texture_heap, sampler_heap;
  auto entries_equal = [](const std::vector<DescriptorEntry>& a,
                          const std::vector<DescriptorEntry>& b) {
    return a.size() == b.size() &&
           (a.empty() || std::memcmp(a.data(), b.data(),
                                     a.size() * sizeof(DescriptorEntry)) == 0);
  };
  if (descriptor_heap_slices_valid_ &&
      entries_equal(texture_heap_entries_, cached_texture_heap_entries_) &&
      entries_equal(sampler_heap_entries_, cached_sampler_heap_entries_)) {
    texture_heap = cached_texture_heap_slice_;
    sampler_heap = cached_sampler_heap_slice_;
  } else {
    if (!Upload(
            texture_heap_entries_.data(),
            uint32_t(texture_heap_entries_.size() * sizeof(DescriptorEntry)),
            texture_heap) ||
        !Upload(
            sampler_heap_entries_.data(),
            uint32_t(sampler_heap_entries_.size() * sizeof(DescriptorEntry)),
            sampler_heap)) {
      XELOGE("MetalArgumentBinder: failed to allocate the descriptor heaps");
      return false;
    }
    cached_texture_heap_entries_ = texture_heap_entries_;
    cached_sampler_heap_entries_ = sampler_heap_entries_;
    cached_texture_heap_slice_ = texture_heap;
    cached_sampler_heap_slice_ = sampler_heap;
    descriptor_heap_slices_valid_ = true;
  }

  // The layout the Mesa bindless lowering reads: one two-uint32 entry per
  // SPIR-V binding, textures then samplers, holding the heap index in the first
  // uint32 for a texture and in the second for a sampler.
  Slice stage_index_buffers[kStageCount];
  for (uint32_t stage = 0; stage < kStageCount; ++stage) {
    const StageRange& range = stage_ranges[stage];
    size_t entry_count =
        std::max(size_t(range.texture_count + range.sampler_count), size_t(1));
    const uint32_t byte_count = uint32_t(entry_count * 2 * sizeof(uint32_t));
    const StageIndexKey key = {range.texture_start, range.texture_count,
                               range.sampler_start, range.sampler_count};
    auto upload_indices = [&](Slice& out) {
      stage_indices_.assign(entry_count * 2, 0);
      for (uint32_t i = 0; i < range.texture_count; ++i) {
        stage_indices_[size_t(i) * 2] = range.texture_start + i;
      }
      for (uint32_t j = 0; j < range.sampler_count; ++j) {
        stage_indices_[(size_t(range.texture_count) + j) * 2 + 1] =
            range.sampler_start + j;
      }
      return Upload(stage_indices_.data(), byte_count, out);
    };
    if (!stage_index_slices_[stage].GetOrUpload(key, upload_indices,
                                                stage_index_buffers[stage])) {
      XELOGE("MetalArgumentBinder: failed to allocate a texture index buffer");
      return false;
    }
  }

  const struct {
    ArgumentSlot slot;
    const ConstantBlock& block;
  } constant_bindings[kConstantCount] = {
      {ArgumentSlot::kSystemConstants, constants.system},
      {ArgumentSlot::kFloatConstantsVertex, constants.float_vertex},
      {ArgumentSlot::kFloatConstantsPixel, constants.float_pixel},
      {ArgumentSlot::kBoolLoopConstants, constants.bool_loop},
      {ArgumentSlot::kFetchConstants, constants.fetch},
  };
  Slice constant_slices[kConstantCount];
  for (size_t i = 0; i < kConstantCount; ++i) {
    const ConstantBlock& block = constant_bindings[i].block;
    auto upload = [&](Slice& out) { return Upload(block, out); };
    if (!constant_slices_[i].GetOrUpload({block.size, block.revision}, upload,
                                         constant_slices[i])) {
      XELOGE("MetalArgumentBinder: failed to allocate a constant buffer");
      return false;
    }
  }

  Slice argument_buffer;
  auto slice_address = [](const Slice& slice) -> uint64_t {
    return slice.gpu_address;
  };
  ArgumentBufferKey argument_key{};
  auto set_argument = [&](ArgumentSlot slot, uint64_t address) {
    argument_key[size_t(slot)] = address;
  };
  for (size_t i = 0; i < kConstantCount; ++i) {
    set_argument(constant_bindings[i].slot, slice_address(constant_slices[i]));
  }
  if (runtime_data_buffer != runtime_data_buffer_) {
    runtime_data_buffer_ = runtime_data_buffer;
    runtime_data_address_ = uint64_t(runtime_data_buffer->gpuAddress());
  }
  if (shared_memory_buffer != shared_memory_buffer_) {
    shared_memory_buffer_ = shared_memory_buffer;
    shared_memory_address_ = uint64_t(shared_memory_buffer->gpuAddress());
  }
  set_argument(ArgumentSlot::kRuntimeData, runtime_data_address_);
  uint64_t shared_memory_address = shared_memory_address_;
  set_argument(ArgumentSlot::kSharedMemorySrv, shared_memory_address);
  set_argument(ArgumentSlot::kSharedMemoryUav, shared_memory_address);
  set_argument(ArgumentSlot::kTextureIndicesVertex,
               slice_address(stage_index_buffers[kStageVertex]));
  set_argument(ArgumentSlot::kTextureIndicesPixel,
               slice_address(stage_index_buffers[kStagePixel]));
  // The lowered shader indexes the heaps directly and never dereferences these
  // tables, but their slots still have to be valid for MSC fallback shaders.
  uint64_t texture_heap_address = slice_address(texture_heap);
  uint64_t sampler_heap_address = slice_address(sampler_heap);
  set_argument(ArgumentSlot::kTextureRangeVertex, texture_heap_address);
  set_argument(ArgumentSlot::kTextureRangePixel, texture_heap_address);
  set_argument(ArgumentSlot::kSamplerRangeVertex, sampler_heap_address);
  set_argument(ArgumentSlot::kSamplerRangePixel, sampler_heap_address);
  auto upload_argument_buffer = [&](Slice& out) {
    return Upload(argument_key.data(), uint32_t(sizeof(argument_key)), out);
  };
  if (!argument_buffer_slices_.GetOrUpload(argument_key, upload_argument_buffer,
                                           argument_buffer)) {
    XELOGE("MetalArgumentBinder: failed to allocate the argument buffer");
    return false;
  }
  using Stage = MetalCommandProcessor::RenderEncoderStage;
  auto bind = [&](Stage stage, const Slice& slice, uint32_t bind_point) {
    command_processor_.SetRenderEncoderBuffer(stage, slice.buffer, slice.offset,
                                              NS::UInteger(bind_point));
  };
  auto bind_all_stages = [&](const Slice& slice, uint32_t bind_point) {
    // Only to a stage whose function can read the bind point.
    if ((vertex_buffer_mask >> bind_point) & 1) {
      bind(Stage::kVertex, slice, bind_point);
    }
    if ((pixel_buffer_mask >> bind_point) & 1) {
      bind(Stage::kFragment, slice, bind_point);
    }
  };
  bind_all_stages(texture_heap, kDescriptorHeapBufferIndex);
  bind_all_stages(sampler_heap, kSamplerHeapBufferIndex);
  bind_all_stages(argument_buffer, kArgumentBufferIndex);
  // Binding covers only the three buffers above; everything the shaders reach
  // through a GPU address has to be made resident explicitly.
  // Declarations only accumulate until the encoder's epoch changes, so if this
  // draw's set equals the one the last draw declared in the same epoch, every
  // call below would find its resource already declared with its usage.
  ResidentBuffers buffers = {
      texture_heap.buffer,           sampler_heap.buffer,
      argument_buffer.buffer,        constant_slices[0].buffer,
      constant_slices[1].buffer,     constant_slices[2].buffer,
      constant_slices[3].buffer,     constant_slices[4].buffer,
      stage_index_buffers[0].buffer, stage_index_buffers[1].buffer,
      runtime_data_buffer,           shared_memory_buffer,
  };
  static_assert(kConstantCount == 5 && kStageCount == 2);
  const uint64_t epoch = command_processor_.render_encoder_resource_epoch();
  if (declared_valid_ && declared_epoch_ == epoch &&
      !resident_textures_changed_ &&
      declared_shared_memory_write_ == memexport_used &&
      declared_buffers_ == buffers) {
    return true;
  }
  for (size_t i = 0; i + 1 < kResidentBufferCount; ++i) {
    // Most slices share a page: skip a repeat of the previous buffer.
    if (i && buffers[i] == buffers[i - 1]) {
      continue;
    }
    command_processor_.UseRenderEncoderResource(buffers[i],
                                                MTL::ResourceUsageRead);
  }
  MTL::ResourceUsage shared_memory_usage = MTL::ResourceUsageRead;
  if (memexport_used) {
    shared_memory_usage |= MTL::ResourceUsageWrite;
  }
  command_processor_.UseRenderEncoderResource(shared_memory_buffer,
                                              shared_memory_usage);
  for (MTL::Texture* texture : resident_textures_) {
    command_processor_.UseRenderEncoderResource(texture,
                                                MTL::ResourceUsageRead);
  }
  // With no encoder nothing was declared, and the next encoder starts a new
  // epoch.
  declared_valid_ = true;
  declared_epoch_ = epoch;
  declared_buffers_ = buffers;
  declared_shared_memory_write_ = memexport_used;
  resident_textures_changed_ = false;
  return true;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
