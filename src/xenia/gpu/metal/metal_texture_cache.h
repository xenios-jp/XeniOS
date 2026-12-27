/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_TEXTURE_CACHE_H_
#define XENIA_GPU_METAL_METAL_TEXTURE_CACHE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xenia/gpu/register_file.h"
#include "xenia/gpu/spirv_shader.h"
#include "xenia/gpu/texture_cache.h"
#include "xenia/gpu/texture_info.h"
#include "xenia/gpu/xenos.h"
#include "xenia/memory.h"

#include "third_party/metal-cpp/Metal/Metal.hpp"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;
class MetalSharedMemory;
class MetalHeapPool;

// An object shaders find in an argument buffer by its resource ID. That is
// asked for once, as draws gather thousands of them in a frame.
template <typename T>
class Bindless : public NS::SharedPtr<T> {
 public:
  Bindless() = default;
  Bindless(NS::SharedPtr<T> object)
      : NS::SharedPtr<T>(std::move(object)),
        id_(*this ? (*this)->gpuResourceID()._impl : 0) {}
  uint64_t id() const { return id_; }

 private:
  uint64_t id_ = 0;
};

// The texture whose image a view (or a view of a view) shares.
MTL::Texture* GetRootTexture(MTL::Texture* texture);

class MetalTextureCache : public TextureCache {
  class MetalTexture;

 public:
  MetalTextureCache(MetalCommandProcessor* command_processor,
                    const RegisterFile& register_file,
                    MetalSharedMemory& shared_memory);
  ~MetalTextureCache();

  bool Initialize();
  // Loads, into the current command buffer before a render pass opens there,
  // the outdated textures whose load ended the same pass in an earlier frame.
  // Their data was written earlier in the command buffer (a resolve) and is
  // read there now, as it would be inside the pass, which no load then ends.
  void LoadPassSplittingTexturesBeforePass();
  // Commits the loads recorded to run ahead of the current command buffer in
  // a command buffer of their own. The command processor calls it right
  // before committing the current command buffer.
  void CommitLoadsAhead();
  // Encodes the loads deferred during the current texture request.
  void FlushDeferredLoads();
  void ClearCache() override;
  uint64_t GetCompletedSubmission() const override;
  void BeginFrame() override;
  void CompletedSubmissionUpdated(uint64_t completed_submission_index) override;

  // Whether written(start, length) holds for the guest memory of any texture
  // bound for used_texture_mask by the latest RequestTextures.
  bool ActiveTexturesOverlap(
      uint32_t used_texture_mask,
      const std::function<bool(uint32_t start, uint32_t length)>& written)
      const;
  // Loads the 2D views of the 3D textures the shaders sample as 1D or 2D. Call
  // while the draw requests its textures: binding would otherwise load them
  // with the draw's render pass open, in a command buffer committed ahead of
  // the submission and its earlier resolves.
  void Load3DAs2DViews(const SpirvShader& vertex_shader,
                       const SpirvShader* pixel_shader);
  const Bindless<MTL::Texture>& GetTextureForBinding(
      uint32_t fetch_constant, xenos::FetchOpDimension dimension,
      bool is_signed);

  // A 2D texture with its current contents, or nullptr.
  MetalTexture* RequestTexture(const xenos::xe_gpu_texture_fetch_t& fetch);
  MTL::Texture* RequestSwapTexture(uint32_t& width_out, uint32_t& height_out,
                                   xenos::TextureFormat& format_out);

  union SamplerParameters {
    uint32_t value;
    struct {
      // MTL::SamplerAddressMode.
      uint32_t address_x : 3;
      uint32_t address_y : 3;
      uint32_t address_z : 3;
      xenos::BorderColor border_color : 2;
      uint32_t mag_linear : 1;
      uint32_t min_linear : 1;
      uint32_t mip_linear : 1;
      xenos::AnisoFilter aniso_filter : 3;
      uint32_t mip_min_level : 4;
      uint32_t mip_base_map : 1;
      // Force the border color alpha to 1.0 (only meaningful with a border
      // clamp mode).
      uint32_t force_bc_w_to_max : 1;
    };

    SamplerParameters() : value(0) { static_assert_size(*this, sizeof(value)); }
  };

  SamplerParameters GetSamplerParameters(
      const SpirvShader::SamplerBinding& binding) const;
  // The null sampler's if it can't be created.
  uint64_t GetSamplerId(SamplerParameters parameters);

  // TextureCache virtual method overrides
  void RequestTextures(uint32_t used_texture_mask) override;
  // Changes when what the descriptor gather of a draw's textures and samplers
  // reads, other than the fetch constant words and the bindings themselves,
  // may have changed.
  uint64_t binding_state_generation() const {
    return binding_state_generation_;
  }
  // Changes when any binding changes.
  uint64_t binding_update_count() const { return binding_update_count_; }
  // Changes when the binding of a fetch constant changes.
  uint64_t binding_generation(uint32_t fetch_constant) const {
    return binding_generations_[fetch_constant];
  }
  // The six words of each of the 32 texture fetch constants, as the registers
  // hold them.
  const uint32_t* texture_fetch_constant_words() const {
    return &register_file().values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0];
  }

  // Narrow producer interface for an existing, exact texture-cache image
  // whose loader copies raw texels or converts packed 24-bit depth. The backend
  // may write the same logical texels there while it performs the required
  // guest-memory resolve. Partial rectangles require current retained texels
  // or, of an outdated texture, that the rectangles refreshed with nothing else
  // written between them add up to all of it.
  // Publication rechecks intervening invalidations after
  // the resolve marks the range GPU-written. It requires valid shared-memory
  // pages and installs the ordinary watch immediately under the same lock,
  // so later writes take the normal invalidation path.
  struct ResolveTextureRefreshTarget {
    enum class Transform : uint8_t { kNone, kDepthUnorm24, kDepthFloat24 };
    struct Alias {
      NS::SharedPtr<MTL::Texture> write_texture;
      void* cache_texture = nullptr;
      // Where the resolve rectangle starts in the texture, in whole 32x32
      // tiles, as texels.
      uint32_t offset_x = 0;
      uint32_t offset_y = 0;
      bool partial = false;
      // The texture is outdated beyond what the rectangle rewrites: it becomes
      // current only once such rectangles cover it (MetalTexture's
      // resolve_refresh_cover_).
      bool accumulate = false;
      uint64_t invalidation_count = 0;
    };
    static constexpr uint32_t kMaxAliases = 3;
    // The resolve rectangle.
    uint32_t width = 0;
    uint32_t height = 0;
    Transform transform = Transform::kNone;
    // The first destination supplies the shared shape and conversion. Keep
    // every view alive through encoding and publication even if RequestRange
    // evicts its cache wrapper.
    std::array<Alias, kMaxAliases + 1> destinations{};
    uint32_t count = 0;
    // The last raw_count destinations of a depth refresh are other
    // interpretations whose loaders copy the resolved dwords unchanged. They
    // take the packed depth and stencil texels as raw dwords through R32Uint
    // views rather than the converted depth.
    uint32_t raw_count = 0;
    // Textures whose image is a destination's: the resolve writes them through
    // that destination, and publishes them with it.
    std::array<Alias, kMaxAliases + 1> shared{};
    uint32_t shared_count = 0;

    std::span<const Alias> textures() const {
      return {destinations.data(), count};
    }
    std::span<const Alias> shared_textures() const {
      return {shared.data(), shared_count};
    }

    // The destinations, then the textures sharing their images.
    template <typename Function>
    void ForEachTexture(Function function) const {
      for (const Alias& texture : textures()) {
        function(texture);
      }
      for (const Alias& texture : shared_textures()) {
        function(texture);
      }
    }

    bool HasPartial() const {
      bool partial = false;
      ForEachTexture([&](const Alias& texture) { partial |= texture.partial; });
      return partial;
    }

    explicit operator bool() const { return count != 0; }
  };
  // Other interpretations may join only with matching write format, size,
  // conversion and offset; unmatched textures retain the normal reload. A
  // depth refresh also takes raw 32bpb interpretations of matching size and
  // offset, after the depth ones. The rectangle starts at offset_x, offset_y
  // from base_address.
  void PrepareDirectResolveTextureRefresh(
      xenos::ColorFormat dest_format, uint32_t address, uint32_t length,
      uint32_t base_address, uint32_t offset_x, uint32_t offset_y,
      uint32_t width, uint32_t height, uint32_t pitch, xenos::Endian endianness,
      bool depth, ResolveTextureRefreshTarget& target_out);
  void PublishDirectResolveTextureRefresh(
      const ResolveTextureRefreshTarget& target);

  struct TextureImage {
    Bindless<MTL::Texture> texture;
    // Integer reinterpretation of the image for the resolve refresh write.
    NS::SharedPtr<MTL::Texture> write_view;
    std::unordered_map<uint64_t, Bindless<MTL::Texture>> views;
    explicit operator bool() const { return bool(texture); }
  };
  // Another image of the shape, format, swizzle and usage of the texture whose
  // refresh write view is write_view, or an empty one. A tile resolve whose
  // pass samples the texture writes this in its place, and the texture takes it
  // as its image when the pass ends, instead of having it copied in - for
  // resolves that write every texel.
  TextureImage AcquireResolveRefreshStorage(MTL::Texture* write_view);
  // Exchanges the image of the texture whose refresh write view is
  // write_view, if it still exists, with storage, which then holds the
  // texture's former image.
  void SwapResolveRefreshStorage(MTL::Texture* write_view,
                                 TextureImage& storage);
  // Back for reuse. The image may still be in use by commands encoded so far.
  void ReleaseResolveRefreshStorage(TextureImage storage);

  bool IsSignedVersionSeparateForFormat(TextureKey key) const override {
    return GetHostFormats(key).signed_separate.format !=
           MTL::PixelFormatInvalid;
  }
  uint32_t GetHostFormatSwizzle(TextureKey key) const override {
    return GetHostFormats(key).swizzle;
  }
  uint32_t GetMaxHostTextureWidthHeight(
      xenos::DataDimension dimension) const override;
  uint32_t GetMaxHostTextureDepthOrArraySize(
      xenos::DataDimension dimension) const override;
  std::unique_ptr<Texture> CreateTexture(TextureKey key) override;
  bool LoadTextureDataFromResidentMemoryImpl(Texture& texture, bool load_base,
                                             bool load_mips) override;

 private:
  // The GPU commands of texture loads, recorded so the loads of a whole
  // texture request (a draw's textures) share one compute encoder and one blit
  // encoder rather than taking two each.
  struct LoadDispatch {
    MTL::ComputePipelineState* pipeline;
    MTL::Buffer* constants;
    size_t constants_offset;
    // Null when the pipeline writes dest_texture instead.
    MTL::Buffer* dest;
    size_t dest_offset;
    MTL::Texture* dest_texture;
    MTL::Buffer* source;
    size_t source_offset;
    MTL::Size threadgroups;
    MTL::Size threads_per_group;
  };
  struct LoadCopy {
    MTL::Buffer* source;
    size_t source_offset;
    size_t source_bytes_per_row;
    size_t source_bytes_per_image;
    MTL::Size size;
    MTL::Texture* dest_texture;
    uint32_t dest_slice;
    uint32_t dest_level;
  };
  struct LoadCommands {
    std::vector<LoadDispatch> dispatches;
    // Shared memory ranges (start, length) the dispatches read.
    std::vector<std::pair<uint32_t, uint32_t>> shared_memory_reads;
    std::vector<LoadCopy> copies;
    // Kept until encoded.
    std::vector<NS::SharedPtr<MTL::Texture>> textures;
    bool empty() const { return dispatches.empty() && copies.empty(); }
    void Append(LoadCommands&& commands) {
      auto append = [](auto& to, auto& from) {
        to.insert(to.end(), std::make_move_iterator(from.begin()),
                  std::make_move_iterator(from.end()));
      };
      append(dispatches, commands.dispatches);
      append(shared_memory_reads, commands.shared_memory_reads);
      append(copies, commands.copies);
      append(textures, commands.textures);
    }
  };
  // A shared buffer for the loads of the current submission.
  MTL::Buffer* AcquireUploadBuffer(size_t size);
  // Encodes the dispatches in one compute encoder, then the copies in one blit
  // encoder, and clears commands. Into the current command buffer, or one ahead
  // of it.
  void EncodeLoadCommands(LoadCommands& commands,
                          MTL::CommandBuffer* ahead = nullptr);
  // Loads into the current command buffer.
  LoadCommands deferred_loads_;
  // Loads that need nothing from the current command buffer, for
  // CommitLoadsAhead. Recording them there would end the render pass.
  LoadCommands loads_ahead_;

  struct HostFormat {
    MTL::PixelFormat format = MTL::PixelFormatInvalid;
    LoadShaderIndex load_shader = kLoadShaderIndexUnknown;
  };
  struct HostFormats {
    HostFormat host;
    // Mapping of Xenos swizzle components to Metal format components.
    uint32_t swizzle = xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA;
    // Format of a view for signed fetches, if they can use the same image.
    MTL::PixelFormat signed_view = MTL::PixelFormatInvalid;
    // For signed fetches from an image of their own, if they need one.
    HostFormat signed_separate;
    // For a block-compressed host format, where the device doesn't have it or
    // the size isn't in whole blocks.
    HostFormat decompressed;
    // Whether a tiled 2D base level may be loaded straight into the texture
    // through its resolve refresh write view, rather than through a scratch
    // buffer and a blit. The words a raw loader writes are the texels then.
    bool direct_load = false;
  };
  static const std::array<HostFormats, 64> kHostFormats;
  static const HostFormats& GetHostFormats(TextureKey key) {
    return kHostFormats[uint32_t(key.format)];
  }
  bool IsDecompressionNeededForKey(TextureKey key) const;
  const HostFormat& GetHostFormatForKey(TextureKey key) const;
  LoadShaderIndex GetLoadShaderIndexForKey(TextureKey key) const {
    return GetHostFormatForKey(key).load_shader;
  }
  MTL::PixelFormat GetPixelFormatForKey(TextureKey key) const {
    return GetHostFormatForKey(key).format;
  }

  // Initialize GPU texture_load_* pipelines for Metal.
  bool InitializeLoadPipelines();

  // Metal compute pipelines for texture_load_* shaders, indexed by
  // TextureCache::LoadShaderIndex.
  NS::SharedPtr<MTL::ComputePipelineState> load_pipelines_[kLoadShaderCount];
  NS::SharedPtr<MTL::ComputePipelineState> load_direct_raw32_pipeline_;
  NS::SharedPtr<MTL::ComputePipelineState> load_direct_raw64_pipeline_;

  // Metal-specific Texture implementation

  class MetalTexture : public Texture {
   public:
    MetalTexture(MetalTextureCache& texture_cache, const TextureKey& key,
                 NS::SharedPtr<MTL::Texture> metal_texture,
                 bool track_usage = true);
    ~MetalTexture() override;

    MTL::Texture* metal_texture() const { return image_.texture.get(); }
    const Bindless<MTL::Texture>* GetOrCreateView(
        uint32_t host_swizzle, xenos::FetchOpDimension dimension,
        bool is_signed);
    const Bindless<MTL::Texture>* GetOrCreate3DAs2DView(
        uint32_t host_swizzle, xenos::FetchOpDimension dimension,
        bool is_signed);
    MTL::Texture* GetOrCreateResolveWriteView();

   private:
    friend class MetalTextureCache;
    MetalTextureCache& texture_cache_;
    TextureImage image_;
    // Of every image the texture has: asked for on every view lookup.
    const MTL::PixelFormat metal_pixel_format_;
    const MTL::TextureType metal_texture_type_;
    std::unique_ptr<MetalTexture> texture_3d_as_2d_;
    // Whether the wrapper has had the guest data loaded at least once.
    bool texture_3d_as_2d_loaded_ = false;
    // While the texture is outdated: the rectangle of it that direct resolves
    // have rewritten, in guest memory and in the image alike, with nothing
    // else written to its memory since the first of them. The watch tells of
    // the first write after the last of them, which is the next such resolve
    // itself if the rectangle is to grow. All under the global lock.
    struct ResolveRefreshCover {
      uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
      SharedMemory::WatchHandle watch = nullptr;
      // The shared memory fire sequence of the write the watch saw.
      uint64_t fired_sequence = 0;
      bool active = false;
    };
    ResolveRefreshCover resolve_refresh_cover_;
    static void ResolveRefreshCoverWatchCallback(
        const global_unique_lock_type& global_lock, void* context, void* data,
        uint64_t argument, bool invalidated_by_gpu);
    void DropResolveRefreshCover(const global_unique_lock_type& global_lock);
    // The last submission whose command buffer accesses the texture.
    uint64_t used_submission_ = 0;
    // Loaded by LoadPassSplittingTexturesBeforePass, under
    // loaded_before_pass_draw_index_, and not bound since.
    bool loaded_before_pass_unused_ = false;
    uint32_t loaded_before_pass_draw_index_ = 0;
    // A load before a pass was repeated in it, for data the pass itself wrote.
    bool pass_writes_repeat_load_ = false;
  };

  // Vertex functions of the loaders that copy blocks, for loads inside a
  // render pass, and their pipelines for the attachments of the passes.
  NS::SharedPtr<MTL::Function> load_vertex_functions_[kLoadShaderCount];
  struct RenderPassLoadPipeline;
  std::vector<RenderPassLoadPipeline> render_pass_load_pipelines_;
  // Null without an open pass, or if it writes what the load reads.
  MTL::RenderPipelineState* GetRenderPassLoadPipeline(
      LoadShaderIndex load_shader, uint32_t source_start,
      uint32_t source_length);
  // A load that would end the open pass instead writes a new linear image of
  // the texture from a vertex function of the pass, which the draws after it
  // sample while those before keep the former image. For a whole single-level
  // 2D texture its draws don't write. False if it can't, with nothing done.
  bool LoadInRenderPass(MetalTexture& texture, LoadShaderIndex load_shader,
                        const LoadDispatch& dispatch, uint32_t row_pitch_bytes,
                        uint32_t size_bytes, uint32_t source_start,
                        uint32_t source_length);
  // A texture may end several passes of a frame, as one written again between
  // them does: up to 13 in the trace corpus. Bounded, as passes that move from
  // frame to frame leave entries behind.
  static constexpr ptrdiff_t kMaxPassesSplitByTexture = 16;
  void SetPassSplittingTexture(MetalTexture* texture, uint32_t draw_index);
  void ErasePassSplittingTexture(MetalTexture* texture, uint32_t draw_index);
  // Textures whose load ended an open render pass, for
  // LoadPassSplittingTexturesBeforePass, by the draw of the frame that began
  // the pass: the same pass in a later frame begins at the same draw, unlike
  // passes later in the frame, which fewer pass ends shift. The latest last.
  std::vector<std::pair<uint32_t, MetalTexture*>> pass_splitting_textures_;
  std::vector<MetalTexture*> pass_splitting_candidates_;
  bool loading_pass_splitting_textures_ = false;

 private:
  // Private, from the heap pool if it has room.
  NS::SharedPtr<MTL::Texture> CreateCacheTexture(
      MTL::TextureType type, uint32_t width, uint32_t height,
      uint32_t depth_or_array_size, MTL::PixelFormat format,
      uint32_t mip_levels, MTL::TextureUsage usage);
  NS::SharedPtr<MTL::Texture> CreateNullTexture(MTL::TextureType type);

  MetalCommandProcessor* command_processor_;
  // The binding state generation changes only here: when a view, sampler or
  // 3D-as-2D wrapper the gather may return is created or its data becomes
  // outdated, a texture's image is replaced, or textures are loaded before a
  // pass.
  void OnGatherInputsChanged() {
    if (++binding_state_generation_ == 0) {
      binding_state_generation_ = 1;
    }
  }
  void UpdateTextureBindingsImpl(uint32_t fetch_constant_mask) override;
  uint64_t binding_state_generation_ = 1;
  // Each binding's generation is the update count when it last changed.
  uint64_t binding_update_count_ = 0;
  std::array<uint64_t, xenos::kTextureFetchConstantCount>
      binding_generations_{};
  // The anisotropic_override setting, read once per frame.
  int32_t anisotropic_override_ = -1;

  // Sampled where a binding is invalid.
  Bindless<MTL::Texture> null_texture_2d_;
  Bindless<MTL::Texture> null_texture_3d_;
  Bindless<MTL::Texture> null_texture_cube_;

  std::unordered_map<uint32_t, Bindless<MTL::SamplerState>> sampler_cache_;

  struct UploadBuffer {
    NS::SharedPtr<MTL::Buffer> buffer;
    size_t size;
    // The last one using it.
    uint64_t submission = 0;
  };
  std::vector<UploadBuffer> upload_buffers_;
  uint64_t upload_buffers_size_ = 0;
  // Loads are for the next draw, which opens a render pass after them.
  bool requesting_textures_ = false;
  // The textures with an IsResolveRefreshKey key, oldest first.
  std::vector<MetalTexture*> resolve_refresh_textures_;
  // Reusable resolve images.
  std::vector<TextureImage> resolve_refresh_storage_pool_;
  // Former images of textures, by the last submission that may use them.
  std::vector<std::pair<uint64_t, TextureImage>> retired_images_;
  void RetireImage(TextureImage image);
  // Whether a texture with this key is created writable and inventoried as a
  // resolve refresh destination: an enabled format in the exact tiled 2D
  // single-level shape a 1x resolve can write.
  bool IsResolveRefreshKey(const TextureKey& key) const;
  // A resolve refresh texture whose image a new texture of this key can take
  // as its own through a view: the same memory and shape, and a loader that
  // copies the same raw texels.
  MetalTexture* FindResolveAliasImageOwner(const TextureKey& key);
  // Points the textures other than except that view old_root at a view of
  // new_root instead, as their image moved.
  void MoveResolveAliasViews(MTL::Texture* old_root, MTL::Texture* new_root,
                             const MetalTexture* except);

  std::unique_ptr<MetalHeapPool> texture_heap_pool_;
  bool supports_bc_texture_compression_ = false;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_TEXTURE_CACHE_H_
