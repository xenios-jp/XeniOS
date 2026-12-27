/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_ARGUMENT_BINDER_H_
#define XENIA_GPU_METAL_METAL_ARGUMENT_BINDER_H_

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "xenia/gpu/spirv_shader.h"
#include "xenia/ui/metal/metal_api.h"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;

// Binds one draw's resources for the spirv2air guest path.
// Shaders take every root parameter from a top-level argument buffer at
// buffer(2) and reach textures and samplers by indexing the descriptor heaps
// at buffer(0) and buffer(1), here the same one, so nothing lands in a Metal
// texture or sampler slot.
class MetalArgumentBinder {
 public:
  // Buffer bind points of spirv2air's default graphics layout.
  static constexpr uint32_t kDescriptorHeapBufferIndex = 0;
  static constexpr uint32_t kSamplerHeapBufferIndex = 1;
  static constexpr uint32_t kArgumentBufferIndex = 2;

  // Top-level argument buffer slots (each an 8-byte GPU virtual address at
  // byte offset index * 8), matching spirv2air/docs/bindings.md. Nothing
  // is read from byte 40.
  enum ArgumentSlot : uint32_t {
    kSystemConstants = 0,       // byte 0  (CBV b0, space1)
    kFloatConstantsVertex = 1,  // byte 8  (CBV b1, space1)
    kFloatConstantsPixel = 2,   // byte 16 (CBV b2, space1)
    kBoolLoopConstants = 3,     // byte 24 (CBV b3, space1)
    kFetchConstants = 4,        // byte 32 (CBV b4, space1)
    kConstantCount = 5,
    kSharedMemorySrv = 6,       // byte 48 (SRV t0, space0)
    kSharedMemoryUav = 7,       // byte 56 (UAV u0, space0)
    kTextureIndicesVertex = 8,  // byte 64 (SRV t2, space0)
    kTextureIndicesPixel = 9,   // byte 72 (SRV t3, space0)
    kArgumentCount = 10,
  };

  // 24-byte descriptor heap record of spirv2air, with a sampler's ID in gpu_va.
  struct DescriptorEntry {
    uint64_t gpu_va = 0;
    uint64_t texture_view_id = 0;
    uint64_t metadata = 0;
  };
  static_assert(sizeof(DescriptorEntry) == 24,
                "DescriptorEntry must match spirv2air's 24-byte record");

  // One constant buffer's contents, copied into a transient slice whose GPU
  // address goes into the argument buffer.
  struct ConstantBlock {
    const void* data = nullptr;
    uint32_t size = 0;
    uint64_t revision = 0;
    // With float constants, the shader that uses some of them: data is the
    // first register of its stage, and size the size of those it uses.
    const SpirvShader* packed_for = nullptr;
  };
  // The guest constant buffers, by their argument slots.
  using Constants = std::array<ConstantBlock, kConstantCount>;

  // Writes the float constants the shader of a block uses, in register order.
  static void PackFloatConstants(const ConstantBlock& block, uint8_t* out);

  explicit MetalArgumentBinder(MetalCommandProcessor& command_processor);

  // Writes this draw's descriptor heap and top-level argument buffer, binds
  // them to the stages the pipeline runs and makes everything they reference
  // resident. encoder_unchanged is whether the encoder is still as the last
  // Bind left it.
  bool Bind(const SpirvShader* vertex_shader, const SpirvShader* pixel_shader,
            const Constants& constants, bool memexport_used,
            bool encoder_unchanged);

  // Drops every reused upload slice. Call before the transient argument pages
  // they live in can be recycled.
  void ResetUploadCaches();

 private:
  static constexpr uint32_t kStagePixel = 1;
  static constexpr uint32_t kStageCount = 2;
  // Slices are bound as buffer offsets and read back as constant buffer
  // addresses, so 256 covers both alignment requirements on every Mac.
  static constexpr uint32_t kSliceAlignment = 256;

  struct Slice {
    MTL::Buffer* buffer = nullptr;
    NS::UInteger offset = 0;
    // buffer->gpuAddress() + offset, taken once when the slice is written.
    uint64_t gpu_address = 0;
  };

  // The last upload of immutable data, reused while the key is the same. Equal
  // keys must imply identical uploaded bytes.
  template <typename Key>
  struct CachedSlice {
    Key key{};
    // Without a buffer, nothing is uploaded.
    Slice slice;
    // Upload is bool(Slice& out). Without a buffer in the result, it failed.
    template <typename Upload>
    const Slice& GetOrUpload(const Key& new_key, Upload&& upload) {
      if ((!slice.buffer || !(key == new_key)) && upload(slice)) {
        key = new_key;
      }
      return slice;
    }
  };

  struct ConstantKey {
    uint32_t size = 0;
    // Bumped by the command processor whenever the contents change.
    uint64_t revision = 0;
    bool operator==(const ConstantKey&) const = default;
  };
  std::array<CachedSlice<ConstantKey>, kConstantCount> constant_slices_;
  struct DescriptorHeap : std::vector<DescriptorEntry> {
    bool operator==(const DescriptorHeap& other) const {
      return size() == other.size() &&
             !std::memcmp(data(), other.data(),
                          size() * sizeof(DescriptorEntry));
    }
  };
  CachedSlice<DescriptorHeap> heap_slice_;
  using ArgumentBuffer = std::array<uint64_t, kArgumentCount>;
  CachedSlice<ArgumentBuffer> argument_buffer_slice_;

  // Shaders look up the heap indices of a SPIR-V binding, textures' first, then
  // samplers', in a table of their stage. Both stages' bindings follow each
  // other in the heap in that order, so entry N of the one table is N, and a
  // stage's begins at the stage's first descriptor. That is counted from a
  // multiple of kMaxHeapEntries in the upload page, which the heap is bound at,
  // so most new heaps need no new binding.
  struct BindingIndices {
    uint32_t texture;
    uint32_t sampler;
  };
  static constexpr uint32_t kMaxHeapEntries = 1024;
  // Written once per submission, next to what else a draw binds, so passes have
  // no buffer more to declare.
  Slice binding_indices_;
  std::array<uint32_t, kStageCount> stage_heap_starts_{};

  // What the descriptors were gathered for.
  struct GatherKey {
    const SpirvShader* vertex_shader = nullptr;
    const SpirvShader* pixel_shader = nullptr;
    uint64_t binding_state_generation = 0;
    // Textures the effects have the title read instead change without the
    // binding state.
    uint32_t replace_generation = 0;
    bool operator==(const GatherKey&) const = default;
  };
  GatherKey gather_key_;
  // The fetch constants the gathered stages' textures and samplers use, and
  // their words at the gather, which the descriptors (the samplers in
  // particular) are a function of.
  uint32_t gathered_fetch_mask_ = 0;
  std::array<uint32_t, xenos::kTextureFetchConstantCount * 6>
      gathered_fetch_words_{};
  // The generations of their texture bindings at the gather.
  std::array<uint64_t, xenos::kTextureFetchConstantCount>
      gathered_binding_generations_{};

  // Copies the block into a fresh transient slice, of a zero byte when it's
  // empty so the slot still points at readable memory.
  bool Upload(const ConstantBlock& block, Slice& slice_out,
              uint32_t alignment = kSliceAlignment);
  // Lays out the heap for the stages' bindings.
  void LayOutStages(const SpirvShader* const (&shaders)[kStageCount]);
  // Gathers the textures and samplers of a stage's bindings of the fetch
  // constants in fetch_mask into its heap entries, which start at index.
  void GatherStage(const SpirvShader& shader, uint32_t index,
                   uint32_t fetch_mask);
  // Takes the gathered fetch constants' current words and binding generations,
  // returning the mask of those that changed.
  uint32_t UpdateGatheredFetchConstants();

  MetalCommandProcessor& command_processor_;

  // All that what Bind leaves on the encoder is made of, as of the last one,
  // with no vertex shader if it failed.
  struct Bound {
    GatherKey gather_key;
    std::array<uint64_t, kConstantCount> constant_revisions{};
    uint64_t binding_update_count = 0;
    bool memexport_used = false;
    bool operator==(const Bound&) const = default;
  };
  Bound bound_;

  // The buffers the last Bind declared on the render encoder, with the
  // encoder's resource epoch then. Declaring the same set again, with the same
  // textures, is a no-op, so it's skipped.
  using ResidentBuffers = std::array<MTL::Buffer*, 3 + kConstantCount>;
  ResidentBuffers declared_buffers_{};
  uint64_t declared_epoch_ = 0;
  bool declared_shared_memory_write_ = false;
  // Set whenever resident_textures_ changes.
  bool resident_textures_changed_ = true;

  // The gathered stages' descriptors and the textures they reference, kept
  // with the gather cache and patched in place for the bindings that change.
  DescriptorHeap heap_;
  std::vector<MTL::Texture*> resident_textures_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_ARGUMENT_BINDER_H_
