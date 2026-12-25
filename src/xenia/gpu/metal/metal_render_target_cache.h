/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_RENDER_TARGET_CACHE_H_
#define XENIA_GPU_METAL_METAL_RENDER_TARGET_CACHE_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "xenia/gpu/edram_dump_shader.h"
#include "xenia/gpu/edram_transfer_shader.h"
#include "xenia/gpu/metal/metal_resolve_encoder.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/render_target_cache.h"
#include "xenia/gpu/trace_writer.h"
#include "xenia/gpu/xenos.h"
#include "xenia/memory.h"

#include "third_party/metal-cpp/Metal/Metal.hpp"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;
class MetalTransferEncoder;

class MetalRenderTargetCache final : public gpu::RenderTargetCache {
  friend class MetalPairedClearTest;
  friend class MetalResolveEncoder;
  friend class MetalTransferEncoder;

 public:
  static uint32_t MsaaSamplesToCount(xenos::MsaaSamples samples) {
    switch (samples) {
      case xenos::MsaaSamples::k1X:
        return 1;
      case xenos::MsaaSamples::k2X:
        return 2;
      case xenos::MsaaSamples::k4X:
        return 4;
      default:
        return 1;
    }
  }

  // The stencil attachment format that goes with a depth attachment format.
  // Guest depth targets are a Depth32Float texture with a separate Stencil8
  // one; a combined format is its own stencil attachment.
  static MTL::PixelFormat GetStencilAttachmentPixelFormat(
      MTL::PixelFormat depth_format) {
    switch (depth_format) {
      case MTL::PixelFormatDepth32Float_Stencil8:
      case MTL::PixelFormatDepth24Unorm_Stencil8:
      case MTL::PixelFormatX32_Stencil8:
        return depth_format;
      case MTL::PixelFormatDepth32Float:
        return MTL::PixelFormatStencil8;
      default:
        return MTL::PixelFormatInvalid;
    }
  }

  // Metal-specific render target - defined inside cache class to access
  // protected RenderTarget
  class MetalRenderTarget final : public RenderTarget {
   public:
    ~MetalRenderTarget() override;

    MTL::Texture* texture() const { return texture_; }
    MTL::Texture* transfer_texture() const {
      return transfer_texture_ ? transfer_texture_ : texture_;
    }
    // For a depth target, its separate Stencil8 texture.
    MTL::Texture* stencil_view() const { return stencil_view_; }
    void SetStencilView(MTL::Texture* view) { stencil_view_ = view; }
    // The texture to bind as the stencil attachment with texture(), if any.
    MTL::Texture* stencil_attachment_texture() const {
      if (!texture_) {
        return nullptr;
      }
      MTL::PixelFormat depth_format = texture_->pixelFormat();
      MTL::PixelFormat stencil_format =
          GetStencilAttachmentPixelFormat(depth_format);
      if (stencil_format == depth_format) {
        return texture_;
      }
      return stencil_format != MTL::PixelFormatInvalid ? stencil_view_
                                                       : nullptr;
    }
    MTL::Texture* spare_depth_texture() const { return spare_depth_texture_; }
    void SetSpareDepthTexture(MTL::Texture* texture,
                              MTL::Texture* stencil_texture) {
      assert_null(spare_depth_texture_);
      assert_null(spare_depth_stencil_view_);
      spare_depth_texture_ = texture;
      spare_depth_stencil_view_ = stencil_texture;
    }
    void SwapDepthBackings() {
      assert_not_null(texture_);
      assert_not_null(spare_depth_texture_);
      assert_null(transfer_texture_);
      std::swap(texture_, spare_depth_texture_);
      std::swap(stencil_view_, spare_depth_stencil_view_);
    }

    void SetTemporarySortIndex(uint32_t index) {
      temporary_sort_index_ = index;
    }
    uint32_t temporary_sort_index() const { return temporary_sort_index_; }

    void SetTexture(MTL::Texture* texture) {
      if (texture_ != texture) {
        if (stencil_view_) {
          stencil_view_->release();
          stencil_view_ = nullptr;
        }
        texture_ = texture;
      }
    }
    void SetTransferTexture(MTL::Texture* texture) {
      transfer_texture_ = texture;
    }
    bool needs_initial_clear() const { return needs_initial_clear_; }
    void SetNeedsInitialClear(bool needs_initial_clear) {
      needs_initial_clear_ = needs_initial_clear;
      if (!needs_initial_clear) {
        contents_undefined_ = false;
        clear_deferred_ = false;
        deferred_clear_rows_ = 0;
        clear_depth_ = 1.0f;
        clear_stencil_ = 0;
        clear_color_[0] = clear_color_[1] = clear_color_[2] = clear_color_[3] =
            0.0f;
        deferred_clear_dword_valid_ = false;
      }
    }
    // A takeover can make the next use clear the entire backing. Learn its
    // normal height with the store kept, before allowing a partial store to
    // be discarded. A wrong prediction only changes the cost of the clear.
    bool CanDiscardPartialStore(uint32_t height) {
      if (!reuse_height_) {
        measure_reuse_ = true;
        return false;
      }
      return reuse_height_ >= height && height * 2 >= texture_->height();
    }
    void NotePassHeight(uint32_t height) {
      if (measure_reuse_) {
        reuse_height_ = height ? height : UINT32_MAX;
        measure_reuse_ = false;
      }
    }
    // Nothing has written the whole backing since it was created, and Metal
    // doesn't promise zeros: the pass that performs the first clear has to
    // reach every row, not only the rows owned or drawn to. EDRAM tiles no
    // target owned before are taken without a transfer, and half floats left
    // as NaN survive any blending there.
    bool contents_undefined() const { return contents_undefined_; }
    void SetContentsUndefined() {
      needs_initial_clear_ = true;
      contents_undefined_ = true;
    }
    // A full resolve clear left for the next pass to perform as its clear load
    // action. Unlike a first-bind clear, the target owns EDRAM ranges, so
    // anything reading its backing first has to encode the clear.
    bool clear_deferred() const { return clear_deferred_; }
    void DeferDepthClear(float depth, uint32_t stencil) {
      needs_initial_clear_ = true;
      clear_deferred_ = true;
      deferred_clear_dword_valid_ = false;
      clear_depth_ = depth;
      clear_stencil_ = stencil;
    }
    void DeferColorClear(const float color[4]) {
      needs_initial_clear_ = true;
      clear_deferred_ = true;
      deferred_clear_dword_valid_ = false;
      for (uint32_t i = 0; i < 4; ++i) {
        clear_color_[i] = color[i];
      }
    }
    // The guest EDRAM dword the deferred color clear writes in every sample of
    // all the target holds, set after DeferColorClear when it's known.
    void SetDeferredClearDword(uint32_t value) {
      deferred_clear_dword_ = value;
      deferred_clear_dword_valid_ = true;
    }
    bool GetDeferredClearDword(uint32_t& value_out) const {
      if (!clear_deferred_ || !deferred_clear_dword_valid_) {
        return false;
      }
      value_out = deferred_clear_dword_;
      return true;
    }
    // The rows (guest pixels) a deferred clear has to cover: what the target
    // owned when the clear was deferred. UINT32_MAX for all of it.
    void NoteDeferredClearRows(uint32_t owned_rows) {
      deferred_clear_rows_ =
          std::max(deferred_clear_rows_, owned_rows ? owned_rows : UINT32_MAX);
    }
    uint32_t deferred_clear_rows() const { return deferred_clear_rows_; }
    // The values the clear load action writes.
    float clear_depth() const { return clear_depth_; }
    uint32_t clear_stencil() const { return clear_stencil_; }
    MTL::ClearColor clear_color() const {
      return MTL::ClearColor(clear_color_[0], clear_color_[1], clear_color_[2],
                             clear_color_[3]);
    }
    // Bit for bit, as the clear load action writes them.
    bool HasSameClearValues(const MetalRenderTarget& other) const {
      return clear_stencil_ == other.clear_stencil_ &&
             !std::memcmp(&clear_depth_, &other.clear_depth_,
                          sizeof(clear_depth_)) &&
             !std::memcmp(clear_color_, other.clear_color_,
                          sizeof(clear_color_));
    }
    // Changes whenever the backing's content may have changed: draws that may
    // write it, clears, transfers into it, backing swaps. Values come from one
    // cache-wide counter, so no two render targets ever share one.
    uint64_t content_generation() const { return content_generation_; }
    void SetContentGeneration(uint64_t generation) {
      content_generation_ = generation;
    }
    // The guest color components (RB_COLOR_MASK order, bit 0 red) that draws
    // have written since the last ownership transfer performed into this
    // target, which left content generation transfer_generation(). Anything
    // else that changes the backing makes it 0b1111.
    uint32_t components_written_since_transfer() const {
      return components_written_since_transfer_;
    }
    uint64_t transfer_generation() const { return transfer_generation_; }
    void StartComponentTracking() {
      transfer_generation_ = content_generation_;
      components_written_since_transfer_ = 0;
    }
    void NoteComponentsWritten(uint32_t components) {
      components_written_since_transfer_ |= components;
    }
    void ForgetComponentsWritten() {
      components_written_since_transfer_ = 0b1111;
    }

    // Public constructor for creating render targets
    MetalRenderTarget(RenderTargetKey key) : RenderTarget(key) {}

   private:
    MTL::Texture* texture_ = nullptr;
    MTL::Texture* transfer_texture_ = nullptr;
    MTL::Texture* stencil_view_ = nullptr;
    MTL::Texture* spare_depth_texture_ = nullptr;
    MTL::Texture* spare_depth_stencil_view_ = nullptr;
    uint32_t temporary_sort_index_ = UINT32_MAX;
    uint64_t content_generation_ = 0;
    uint64_t transfer_generation_ = 0;
    uint32_t components_written_since_transfer_ = 0b1111;
    bool needs_initial_clear_ = true;
    bool contents_undefined_ = true;
    bool measure_reuse_ = false;
    uint32_t reuse_height_ = 0;
    bool clear_deferred_ = false;
    bool deferred_clear_dword_valid_ = false;
    uint32_t deferred_clear_dword_ = 0;
    uint32_t deferred_clear_rows_ = 0;
    float clear_depth_ = 1.0f;
    uint32_t clear_stencil_ = 0;
    float clear_color_[4] = {};
  };

 public:
  MetalRenderTargetCache(const RegisterFile& register_file,
                         const Memory& memory, TraceWriter* trace_writer,
                         uint32_t draw_resolution_scale_x,
                         uint32_t draw_resolution_scale_y,
                         MetalCommandProcessor& command_processor);
  ~MetalRenderTargetCache() override;

  bool Initialize();
  void Shutdown(bool from_destructor = false);

  // RenderTargetCache implementation
  Path GetPath() const override;

  // Fixed-point render targets (k_16_16 / k_16_16_16_16) are backed by *_SNORM
  // formats in the host render targets path, which are -1...1 rather than the
  // Xbox 360's -32...32 range. When this is true, resolve/copy must compensate
  // to match the guest packing expectations.
  bool IsFixedRG16TruncatedToMinus1To1() const {
    return !cvars::snorm16_render_target_full_range;
  }
  bool IsFixedRGBA16TruncatedToMinus1To1() const {
    return !cvars::snorm16_render_target_full_range;
  }

  // Whether 2x MSAA is supported on this device.
  bool msaa_2x_supported() const { return msaa_2x_supported_; }
  // Whether multisampled passes rasterize at the Xenos sample positions.
  bool xenos_sample_positions_used() const {
    return xenos_sample_positions_used_;
  }
  // Programs the Xenos sample positions for a pass whose attachments have
  // sample_count host samples. Every pass over a multisampled render target
  // uses them, so its depth is always read with the positions it was written
  // with.
  void SetRenderPassSamplePositions(MTL::RenderPassDescriptor* pass_descriptor,
                                    uint32_t sample_count) const;

  // Whether gamma render targets use UNORM16 storage (separate from sRGB).
  // When true, gamma correction is done in shaders rather than via sRGB format.
  bool gamma_render_target_as_unorm16() const {
    return gamma_render_target_as_unorm16_;
  }
  // Whether 8_8_8_8_GAMMA render targets are stored as the console's 8-bit
  // piecewise linear gamma, sharing 8_8_8_8's resources, with blending into
  // them done in the pixel shader (metal_gamma_fetch_blend).
  bool gamma_fetch_blend() const { return gamma_fetch_blend_; }
  // Whether 16_16 and 16_16_16_16 render targets are written with the
  // console's fixed point encode and blended in the pixel shader where
  // fixed-function blending isn't exact (metal_rt16_fetch_blend).
  bool fixed16_fetch_blend() const { return fixed16_fetch_blend_; }

  bool IsGammaFormatHostStorageSeparate() const override;

  void ClearCache() override;
  void InitializeResolveHistory(const std::filesystem::path& directory) {
    if (!IsDrawResolutionScaled()) {
      resolve_encoder_.InitializeResolveHistory(directory);
    }
  }
  void BeginFrame() override;

  bool Update(bool is_rasterization_done,
              reg::RB_DEPTHCONTROL normalized_depth_control,
              uint32_t normalized_color_mask, const Shader& vertex_shader,
              int32_t window_offset_tiles) override;

  // Metal-specific methods
  // render_encoder_pending tells whether a render encoder is still to be
  // created from the result - load actions only take effect for one, and an
  // encoder already recording holds the attachments in tile memory instead.
  MTL::RenderPassDescriptor* GetRenderPassDescriptor(
      uint32_t expected_sample_count, bool render_encoder_pending);
  // Sets the render area of the draw pass about to be created from the
  // descriptor: the rows its render targets hold EDRAM data in, and at least
  // min_height (the first draw's scissor), in pixels at the draw resolution
  // scale. Render targets are as tall as the EDRAM, and a tile-based GPU loads,
  // clears and stores every tile of the render area. Leaves the whole
  // attachment when a target holds nothing, the area would be all of it, or
  // the descriptor isn't the cache's draw pass descriptor. vertex_bottom gives
  // GetDrawVertexBottom of the first draw, asked only when its scissor reaches
  // the bottom of the attachments.
  void SetRenderPassArea(MTL::RenderPassDescriptor* pass_descriptor,
                         uint32_t min_height,
                         const std::function<uint32_t()>& vertex_bottom) const;
  // Brings the load actions of the draw pass descriptor up to date with the
  // transfers queued for its head, which may rewrite all of its render area.
  void ApplyPendingDrawPassLoadActions();
  // A draw reaching bottom, below the restricted area of the open draw pass,
  // ends it: the same pass in later frames starts tall enough for it.
  void NoteRenderAreaOverflow(uint32_t bottom);
  // The rows the open draw pass would have had without growing, 0 if it didn't
  // grow. A draw or resolve in it notes the bottom it reaches, so passes that
  // no longer need the grown rows shrink back.
  uint32_t render_area_ungrown_height() const {
    return grown_render_area_ ? grown_render_area_->ungrown_height : 0;
  }
  void NoteRenderAreaReach(uint32_t bottom);
  // Below every row the current draw can touch, from its vertices run on the
  // CPU, for a draw without clipping of at most kMaxVertexBottomVertices
  // vertices, whose viewport bounds nothing. UINT32_MAX when not known for
  // certain. For the render area only: what the draw claims of the EDRAM
  // still comes from its scissor.
  static constexpr uint32_t kMaxVertexBottomVertices = 4;
  uint32_t GetDrawVertexBottom(const Shader& vertex_shader,
                               bool window_offset_in_edram);
  // Whether the encoder the command processor may create next is for the
  // last update's draw, which it is about to encode with its own shaders.
  void SetClearQuadPassBegin(bool begin) { clear_quad_pass_begin_ = begin; }
  // The targets the clear quad rule found the current draw to overwrite.
  uint32_t clear_quad_written_mask() const { return clear_quad_written_mask_; }
  // For an encoder about to be created for the draw from SetClearQuadPassBegin
  // when it is a clear quad overwriting every sample of the render area: sets
  // a DontCare load action instead of Load on the attachments it writes in
  // full (depth only with stencil). Returns them, for
  // RestoreClearQuadLoadActions right after creating the encoder.
  // A quad ending short of the render area's right side or bottom changes
  // nothing.
  // Whether the last Update left work out because the draw overwrites it.
  // Such a draw must be drawn with its own shaders: a stand-in that writes no
  // color, or a skipped draw, would leave the rectangle without the
  // transferred or loaded contents for good.
  // Around the encoding of transfers held behind a clear quad.
  bool BeginHeldTransferEncode();
  void EndHeldTransferEncode();
  bool update_relies_on_quad_draw() const {
    return update_relies_on_quad_draw_;
  }
  uint32_t SetClearQuadLoadActions(MTL::RenderPassDescriptor* pass_descriptor);
  void RestoreClearQuadLoadActions(uint32_t attachment_mask);
  // For an encoder about to be created for the draw from SetClearQuadPassBegin
  // when that draw tests neither depth nor stencil: attaches memoryless
  // textures of the same formats in place of the depth target's, so the pass
  // neither loads nor stores it. Returns whether it did; RestoreDepthStencil
  // puts the target back once the encoder exists. The pass then must end
  // before anything that needs the target (DepthStencilNeeded).
  bool SetDepthStencilStandIn(MTL::RenderPassDescriptor* pass_descriptor);
  void RestoreDepthStencil();
  // Whether the current draw tests depth or stencil, or depth transfers are
  // queued for the head of its pass.
  bool DepthStencilNeeded() const {
    return draw_tests_depth_stencil_ || (pending_draw_pass_transfer_mask_ & 1);
  }
  // The textures a render pass descriptor attaches. Descriptors here attach
  // only mip level 0, slice 0, to color slots below kMaxColorRenderTargets.
  struct RenderPassTextures {
    MTL::Texture* color[xenos::kMaxColorRenderTargets] = {};
    MTL::Texture* depth = nullptr;
    MTL::Texture* stencil = nullptr;
  };
  static RenderPassTextures ReadRenderPassTextures(
      MTL::RenderPassDescriptor* pass_descriptor);
  // For the descriptor GetRenderPassDescriptor built, the textures it attached
  // there, without asking Metal for each attachment back; any other descriptor
  // is read.
  RenderPassTextures GetRenderPassTextures(
      MTL::RenderPassDescriptor* pass_descriptor) const {
    if (pass_descriptor && pass_descriptor == cached_render_pass_descriptor_) {
      return cached_render_pass_textures_;
    }
    return ReadRenderPassTextures(pass_descriptor);
  }
  // Whether an existing encoder's descriptor still binds the textures needed
  // by the current guest render-target configuration.
  bool IsRenderPassDescriptorCompatible(
      MTL::RenderPassDescriptor* pass_descriptor,
      uint32_t expected_sample_count) const;
  // Marks first-use clears baked into this descriptor as executed. Call only
  // after a render encoder has been created successfully from the descriptor.
  void ConsumeRenderPassDescriptorClears(
      MTL::RenderPassDescriptor* pass_descriptor);
  // Sets the store actions the descriptor left undecided, right before the
  // command processor ends the encoder: DontCare for the attachments a
  // resolve is about to clear whole without reading, Store for the rest.
  void FinalizeRenderPassStoreActions(
      MTL::RenderCommandEncoder* encoder,
      MTL::RenderPassDescriptor* pass_descriptor, bool depth_stand_in);
  // Whether FinalizeRenderPassStoreActions will discard what the open pass
  // left in texture, where the descriptor leaves its store action undecided.
  bool IsStoreDead(MTL::Texture* texture) const;
  // Whether the descriptor's depth clear is a deferred resolve clear, whose
  // value has to stay as the descriptor has it.
  bool HasDeferredDepthClear(MTL::RenderPassDescriptor* pass_descriptor) const {
    return pass_descriptor &&
           pass_descriptor == cached_render_pass_descriptor_ &&
           current_depth_target_ && current_depth_target_->clear_deferred() &&
           pass_descriptor->depthAttachment() &&
           pass_descriptor->depthAttachment()->loadAction() ==
               MTL::LoadActionClear;
  }

  // Counts the descriptors GetRenderPassDescriptor has built: a new one may
  // reuse a released one's address.
  uint64_t render_pass_descriptor_builds() const {
    return render_pass_descriptor_builds_;
  }

  // Something other than the title's draws wrote it.
  void NoteContentChanged(MetalRenderTarget* render_target) {
    MarkContentChanged(render_target);
  }

  bool IsRenderPassDescriptorDirty() const {
    return render_pass_descriptor_dirty_;
  }

  // Get current render targets for capture
  MetalRenderTarget* GetColorRenderTarget(uint32_t index) const;
  // Get current render targets for pipeline attachment formats.
  MTL::Texture* GetColorTargetForDraw(uint32_t index) const;
  MTL::Texture* GetDepthTargetForDraw() const;
  // How many times smaller what it holds is than the guest's depth: 20e4 depth
  // is kept as 0 to 0.5.
  float GetDepthTargetForDrawScale() const;
  MTL::Texture* GetDummyColorTargetForDraw() const;

  // Look up a render target texture by key for debug/trace viewer use.
  MTL::Texture* GetRenderTargetTexture(RenderTargetKey key) const;

  // Restore EDRAM contents from snapshot (for trace playback), matching
  // D3D12RenderTargetCache::RestoreEdramSnapshot.
  void RestoreEdramSnapshot(const void* snapshot, size_t size_bytes);
  // Changes the EDRAM size (RenderTargetCache::SetEdramTileCount). All GPU work
  // has completed. False if the new buffer couldn't be made.
  bool SetExtendedEdram(bool extended);

  MTL::Buffer* GetEdramBuffer() const { return edram_buffer_; }

  // Resolve (copy) render targets to shared memory
  bool Resolve(Memory& memory, uint32_t& written_address,
               uint32_t& written_length,
               MTL::CommandBuffer* command_buffer = nullptr);

  // Resolve work left to the end of the guest's pass, which stays open for
  // further tile resolves only: the clear of a resolve whose copy ran in the
  // pass's tiles, or a whole depth resolve, which can't read the tiles.
  // EndRenderEncoder runs it once the pass has ended, before anything else is
  // encoded after the pass.
  bool HasPostPassResolves() const {
    return !post_pass_resolves_.empty() ||
           !post_pass_tile_resolve_copies_.empty();
  }
  // Whether a resolve left to the pass end writes guest memory in the range.
  bool PostPassResolvesWrite(uint32_t start, uint32_t length) const;
  // Runs it, in guest order.
  void FlushPostPassResolves(MTL::CommandBuffer* command_buffer);

  // Render encoder state the transfer draws overwrite when they are encoded
  // into the guest's own render pass.
  using DrawPassTransferEncoderMutationMask = uint32_t;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationNone = 0;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationPipeline = 1u << 0;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationDepthStencil = 1u << 1;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationStencilReference = 1u << 2;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationViewport = 1u << 3;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationScissor = 1u << 4;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationRasterizer = 1u << 5;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationVertexSlot0 = 1u << 6;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationVertexSlot1 = 1u << 7;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationFragmentSlot0 = 1u << 8;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationFragmentSlot1 = 1u << 9;
  static constexpr DrawPassTransferEncoderMutationMask
      kDrawPassTransferEncoderMutationFragmentTextures = 1u << 10;
  // Before the pass with the encoder and the descriptor ends: draws the clears
  // left to its end that only clear part of attachments of the pass, needing
  // no transfer, into it, rather than in passes of their own that load and
  // store the attachments again. The rest stays for FlushPostPassResolves.
  void PerformPostPassResolveClearsInPass(
      MTL::RenderCommandEncoder* encoder,
      MTL::RenderPassDescriptor* pass_descriptor,
      DrawPassTransferEncoderMutationMask* mutations = nullptr);
  // False if anything besides clears must still happen at the pass end
  // or a store already marked dead could drop a following draw.
  bool CanDrawAfterResolveClears() const;

  bool HasPendingDrawPassTransfers() const {
    return pending_draw_pass_transfer_mask_ != 0;
  }
  // Whether the last Update found its render targets already bound and left no
  // transfers queued or held, so that another one for the same state would do
  // nothing.
  bool IsLastUpdateRepeatable() const {
    return !update_targets_changed_ && !HasPendingDrawPassTransfers() &&
           quad_hold_slot_ == UINT32_MAX;
  }
  // How many rows from the top the queued draw pass transfers reach.
  uint32_t GetPendingDrawPassTransferRows() const {
    return *std::max_element(pending_draw_pass_transfer_rows_.begin(),
                             pending_draw_pass_transfer_rows_.end());
  }
  // The vertices of a quad the clear quad rule may take: three corners of a
  // rectangle list, four of a triangle strip, fan or quad list, six of a
  // triangle list. 0 for other primitive types.
  static uint32_t ClearQuadVertexCount(xenos::PrimitiveType type) {
    using xenos::PrimitiveType;
    return type == PrimitiveType::kRectangleList  ? 3
           : type == PrimitiveType::kTriangleList ? 6
           : type == PrimitiveType::kTriangleStrip ||
                   type == PrimitiveType::kTriangleFan ||
                   type == PrimitiveType::kQuadList
               ? 4
               : 0;
  }
  // What the command processor knows about the draw being updated that the
  // clear quad rule needs: whether it is a rasterized quad with no memexport
  // or tessellation, and its pixel shader.
  struct ClearQuadDraw {
    bool candidate = false;
    bool has_pixel_shader = false;
    bool pixel_shader_kills = false;
    // No render pass is open for the draw to join, so it begins one.
    bool pass_begin = false;
    // It begins one, or may: the open pass resolved to memory in its tiles, and
    // a draw sampling that has to come after the pass.
    bool may_begin_pass = false;
    // A strip-merged draw addressing the strip's band, drawn into each of
    // band_count bands of band_rows rows, clamped to the band
    // (MetalCommandProcessor::DrawStripMergeBands); 0 otherwise.
    uint32_t band_count = 0;
    uint32_t band_rows = 0;
    // The window offset is in the EDRAM bases rather than the viewport and
    // scissor.
    bool window_offset_in_edram = false;
    // Every strip draws the same into a surface other than the strips'
    // (StripMergeClear), counted by no query.
    bool strip_merge_every_strip = false;
  };
  // For the next Update only.
  void SetClearQuadDraw(const ClearQuadDraw& draw) { clear_quad_draw_ = draw; }
  // After Update: a clear quad that only writes a constant depth and stencil
  // to the whole depth target, and would begin a pass of its own, becomes a
  // deferred clear of the target instead, performed by the next pass that
  // binds it as its clear load action, or by PerformDeferredClears before
  // anything else reads it. True if the draw is left out.
  bool DeferClearQuadDepth(bool counted_by_query);
  // Clear quads drawn ahead of the transfers queued for their pass, so the
  // transfers leave out every quad of a split clear. Called where the pass
  // would encode the queue: true holds it back for the quad about to be drawn.
  bool HoldDrawPassTransfersForQuad();
  // Whether held transfers belong to the open encoder and have to be encoded
  // into it before it ends.
  bool DrawPassTransfersHeldInPass() const {
    return quad_hold_slot_ != UINT32_MAX && quad_hold_in_encoder_;
  }
  // Ends the hold, cutting out what the drawn quads covered. Returns whether
  // the queue has to be encoded into the open encoder.
  bool ReleaseHeldDrawPassTransfers();
  // Whether a draw may prepare its uploads before ending a changed pass with
  // these transfers queued for the next one: nothing queued, only transfers
  // into depth, or only color-to-color transfers. Depth-to-color and mixed
  // queues keep the eager pass boundary.
  bool PendingDrawPassTransfersPrepareable() const;
  // Whether the queue can be encoded into a pass with this descriptor, checked
  // before the encoder exists so a rejected queue can still be run standalone.
  bool PreflightPendingDrawPassTransfers(
      MTL::RenderPassDescriptor* pass_descriptor);
  // Encodes the queued transfers as draws at the head of the guest's pass.
  // Failure leaves the queue intact for FlushPendingDrawPassTransfers;
  // mutations_out describes what was already encoded either way.
  bool EncodePendingDrawPassTransfers(
      MTL::RenderCommandEncoder* encoder,
      MTL::RenderPassDescriptor* pass_descriptor,
      DrawPassTransferEncoderMutationMask* mutations_out);
  // Runs the queued transfers in standalone passes instead. Every path that
  // abandons the queue has to come through here - ownership is already marked
  // transferred, so dropping it corrupts the destination.
  bool FlushPendingDrawPassTransfers();
  // Accounts for an encoded draw possibly having written its attachments;
  // called after the draw so the pass-head transfers it followed are already
  // recorded.
  void NoteDrawWrites();

 protected:
  // Virtual methods from RenderTargetCache
  uint32_t GetMaxRenderTargetWidth() const override;
  uint32_t GetMaxRenderTargetHeight() const override;

  RenderTarget* CreateRenderTarget(RenderTargetKey key) override;
  bool CanReuseRenderTarget(const RenderTarget& render_target) const override;
  void RenderTargetReused(RenderTarget& render_target,
                          RenderTargetKey old_key) override;
  void RenderTargetRemoved(RenderTarget& render_target) override;

  bool IsHostDepthEncodingDifferent(
      xenos::DepthRenderTargetFormat format) const override;

  bool PerformStripMergeTransfers(
      RenderTarget* dest, const std::vector<Transfer>& transfers) override;

  bool PerformDepthClearRetarget(const DepthClearRetarget& retarget) override;

 private:
  // Sets the render area of a pass on the render targets with the keys, as
  // SetRenderPassArea does for the draw pass.
  void RestrictRenderArea(MTL::RenderPassDescriptor* pass_descriptor,
                          const RenderTargetKey* keys, uint32_t key_count,
                          uint32_t min_height) const;
  // Sets the render area of a pass to its top rows, or to all of its
  // attachments if they are no taller.
  void RestrictRenderAreaToRows(MTL::RenderPassDescriptor* pass_descriptor,
                                uint32_t height) const;
  // The rows from the top of the render target with the key, unscaled, that
  // the rectangles of the transfers into it reach, without the cutout.
  uint32_t GetTransfersBottom(
      const std::vector<Transfer>& transfers, RenderTargetKey key,
      const Transfer::Rectangle* cutout = nullptr) const;
  void RecordRenderTargetViewCreated();

  MetalCommandProcessor& command_processor_;
  TraceWriter* trace_writer_;

  std::atomic<uint64_t> render_target_views_created_{0};

  // Heights later draws needed in draw passes whose area SetRenderPassArea
  // restricted, by the pass's targets and the height of its first draw.
  struct GrownRenderArea {
    uint32_t height = 0;
    // The rows of the last pass that grew to it before growing.
    uint32_t ungrown_height = 0;
    // The lowest row the passes reached in the last frame with them.
    uint32_t frame_reach = 0;
    uint64_t frame = 0;
    bool shrunk = false;
  };
  mutable std::unordered_map<uint64_t, GrownRenderArea>
      render_area_grown_heights_;
  static void NoteGrownRenderAreaReach(GrownRenderArea& area, uint64_t frame,
                                       uint32_t reach);
  // The key of the open draw pass's restricted area, 0 when its area isn't
  // restricted.
  mutable uint64_t restricted_render_area_key_ = 0;
  // The grown area of the open draw pass, nullptr if it didn't grow.
  mutable GrownRenderArea* grown_render_area_ = nullptr;

  // Metal device reference
  MTL::Device* device_ = nullptr;
  bool gamma_render_target_as_srgb_ = false;
  bool gamma_render_target_as_unorm16_ = false;
  bool gamma_fetch_blend_ = false;
  bool fixed16_fetch_blend_ = false;

  // EDRAM buffer (10MB embedded DRAM)
  MTL::Buffer* edram_buffer_ = nullptr;
  MTL::Buffer* edram_snapshot_download_buffer_ = nullptr;

  // Direct, open-pass tile, and EDRAM resolve encoder + pipelines.
  MetalResolveEncoder resolve_encoder_;

  // Ownership transfer, resolve clear, host-depth store, and EDRAM dump
  // encoder + pipelines.
  std::unique_ptr<MetalTransferEncoder> transfer_encoder_;

  using TransferColorAttachmentFormats =
      std::array<MTL::PixelFormat, xenos::kMaxColorRenderTargets>;

  struct TransferAttachmentFormats {
    TransferColorAttachmentFormats color_attachment_formats = {};
    MTL::PixelFormat depth_attachment_format = MTL::PixelFormatInvalid;
    MTL::PixelFormat stencil_attachment_format = MTL::PixelFormatInvalid;
  };

  // For PerformDepthClearRetarget: nothing tested, depth written or not,
  // stencil replaced under a write mask or not. Keyed by depth write (bit 9),
  // stencil write (bit 8) and the mask.
  std::unordered_map<uint32_t, MTL::DepthStencilState*> retarget_clear_states_;
  bool msaa_2x_supported_ = true;
  bool xenos_sample_positions_used_ = false;

  // Current render targets - updated by base class Update() call

  MetalRenderTarget* current_color_targets_[4] = {};
  MetalRenderTarget* current_depth_target_ = nullptr;

  // Ownership transfers deferred to the head of the guest's own render pass,
  // indexed like the base class's accumulated targets (0 depth, 1..4 color).
  std::array<std::vector<Transfer>, 1 + xenos::kMaxColorRenderTargets>
      pending_draw_pass_transfers_;
  // The last ownership transfer that wrote each EDRAM tile, performed or
  // elided, with the content generations of both ends at that time. A
  // transfer straight back that finds both unchanged is elided: the
  // destination's backing still holds exactly what it would rebuild.
  struct TileTransferRecord {
    RenderTargetKey dest;
    RenderTargetKey source;
    uint64_t source_generation = 0;
    uint64_t dest_generation = 0;
  };
  std::vector<TileTransferRecord> tile_transfer_records_ =
      std::vector<TileTransferRecord>(edram_tile_count());
  uint64_t next_content_generation_ = 1;
  // What the draw of the last Update may write, for NoteDrawWrites.
  bool draw_may_write_depth_ = false;
  bool draw_may_write_stencil_ = false;
  uint32_t draw_color_write_mask_ = 0;
  void MarkContentChanged(MetalRenderTarget* render_target) {
    render_target->SetContentGeneration(next_content_generation_++);
    render_target->ForgetComponentsWritten();
  }
  // A draw that may write only `components` of a color render target.
  void MarkContentChangedByDraw(MetalRenderTarget* render_target,
                                uint32_t components) {
    render_target->SetContentGeneration(next_content_generation_++);
    render_target->NoteComponentsWritten(components);
  }
  // Records that the transfer (or elided transfer) into dest from source was
  // the last one to write these tiles.
  void RecordTileTransfer(uint32_t start_tiles, uint32_t end_tiles,
                          const MetalRenderTarget* dest,
                          const MetalRenderTarget* source);
  // Drops the transfers of the last update whose result the destination's
  // backing already holds.
  void ElideRedundantTransfers();
  // Turns the depth transfers of the last update that would only rebuild the
  // depth the destination already holds into stencil-only transfers: their
  // 8_8_8_8 source was transferred from the destination, which is unchanged
  // since, and draws have written only its stencil byte (red) since.
  void KeepDepthOfStencilRoundTrips();

  ClearQuadDraw clear_quad_draw_;
  // The attachments (bit 0 depth and stencil, bits 1 and up color) whose every
  // sample in `clear_quad_rectangle_` (in render target pixels) the last
  // update's draw overwrites, and their textures.
  uint32_t clear_quad_written_mask_ = 0;
  Transfer::Rectangle clear_quad_rectangle_ = {};
  // All pixels it may write any sample of.
  Transfer::Rectangle clear_quad_touched_rectangle_ = {};
  std::array<MTL::Texture*, 1 + xenos::kMaxColorRenderTargets>
      clear_quad_textures_ = {};
  bool clear_quad_pass_begin_ = false;
  bool draw_tests_depth_stencil_ = false;
  // Memoryless stand-ins for depth and stencil textures, by format, size and
  // sample count.
  std::vector<MTL::Texture*> depth_stencil_stand_ins_;
  MTL::StoreAction depth_stand_in_saved_store_ = MTL::StoreActionStore;
  MTL::StoreAction stencil_stand_in_saved_store_ = MTL::StoreActionStore;
  // Whether the Update in progress changed the render targets.
  bool update_targets_changed_ = false;
  // Whether the last Update took the draw for a quad that overwrites its
  // rectangle: transfers were cut around it, or a load may be skipped for it.
  bool update_relies_on_quad_draw_ = false;
  // The blend-reading color render targets of the update that began the
  // quad hold.
  RenderTargetKey quad_hold_blend_reading_rts_[xenos::kMaxColorRenderTargets];
  uint32_t clear_quad_saved_area_width_ = 0;
  uint32_t clear_quad_saved_area_height_ = 0;
  // A render target every sample of `rectangle` (in its pixels) of which has
  // held the guest EDRAM dword `value` since content generation `generation`.
  struct ConstantContent {
    MetalRenderTarget* render_target;
    uint32_t value;
    uint64_t generation;
    Transfer::Rectangle rectangle;
  };
  // Set by a constant depth clear quad's update, kept once the quad is drawn.
  struct PendingConstant {
    MetalRenderTarget* render_target = nullptr;
    uint32_t value = 0;
    Transfer::Rectangle rectangle = {};
    // The host depth the quad writes, and whether the quad writes nothing
    // else and begins a pass of its own, so a clear load action can stand in
    // for it (DeferClearQuadDepth).
    float host_depth = 0.0f;
    bool deferrable = false;
  };
  PendingConstant pending_constant_;
  // Per attachment (bit 0 depth and stencil, bits 1 and up color): the
  // rectangle of the update's transfers into it that a draw or a clear writes
  // instead, for them to leave out.
  using AttachmentRectangles =
      std::array<Transfer::Rectangle, 1 + xenos::kMaxColorRenderTargets>;
  uint32_t update_cutout_mask_ = 0;
  AttachmentRectangles update_cutouts_ = {};
  // The attachments whose cutout is a clear quad's, which the pass draws first
  // over the transfers. A constant's cutout is filled by the destination's
  // deferred clear instead, which may have been performed in a pass of its own.
  uint32_t update_cutout_quad_mask_ = 0;
  // The attachment whose cutout is a clear quad's, which the queued transfers
  // wait for. The quad's transfers are then the only ones of the update.
  uint32_t update_cutout_quad_slot_ = UINT32_MAX;
  // The same for the transfers queued for the draw's pass.
  uint32_t pending_draw_pass_cutout_mask_ = 0;
  AttachmentRectangles pending_draw_pass_cutouts_ = {};
  // The cutout of each of `mask`'s attachments for
  // PerformTransfersAndResolveClears, null for the others.
  static std::array<const Transfer::Rectangle*,
                    1 + xenos::kMaxColorRenderTargets>
  GetTransferCutouts(uint32_t mask, const AttachmentRectangles& rectangles) {
    std::array<const Transfer::Rectangle*, 1 + xenos::kMaxColorRenderTargets>
        cutouts = {};
    for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
      if (mask & (uint32_t(1) << i)) {
        cutouts[i] = &rectangles[i];
      }
    }
    return cutouts;
  }
  // Transfers held back behind clear quads: the slot they write, the quad of
  // the draw being encoded, the union (a rectangle) of the quads drawn, and the
  // registers that bind the targets, which a continuing quad keeps.
  uint32_t quad_hold_slot_ = UINT32_MAX;
  bool quad_hold_in_encoder_ = false;
  bool quad_hold_candidate_valid_ = false;
  Transfer::Rectangle quad_hold_candidate_ = {};
  bool quad_hold_drawn_valid_ = false;
  Transfer::Rectangle quad_hold_drawn_ = {};
  std::array<uint32_t, 9> quad_hold_state_ = {};
  // The update rebinds the targets for a quad whose own transfers read the
  // held destination: what they leave out of it is dead in it too.
  bool quad_hold_chain_update_ = false;
  bool quad_hold_chain_valid_ = false;
  Transfer::Rectangle quad_hold_chain_ = {};
  // Set by the release when quads were drawn: they wrote the destination
  // before the transfers in the GPU's order but after them in the content
  // bookkeeping, so the transfers' record must not look like its newest write.
  MetalRenderTarget* released_quad_dest_ = nullptr;
  bool released_quad_constant_valid_ = false;
  uint32_t released_quad_constant_value_ = 0;
  Transfer::Rectangle released_quad_constant_rectangle_ = {};
  void NoteReleasedQuadWrites();
  std::array<uint32_t, 9> GetQuadHoldState(
      bool is_rasterization_done, reg::RB_DEPTHCONTROL normalized_depth_control,
      uint32_t normalized_color_mask) const;
  void ResetQuadHold();
  std::vector<ConstantContent> constant_contents_;
  const ConstantContent* FindConstantContent(const RenderTarget* rt) const;
  void SetConstantContent(MetalRenderTarget* rt, uint32_t value,
                          const Transfer::Rectangle& rectangle);
  void ForgetConstantContent(const RenderTarget* rt);
  // Strip merge: the clears of the merged first strip that every strip draws,
  // until their render target changes. They are noted when drawn.
  struct StripMergeClearContent {
    const MetalRenderTarget* render_target;
    uint64_t generation;
    StripMergeClear clear;
  };
  std::vector<StripMergeClearContent> strip_merge_clears_;
  std::vector<StripMergeClearContent> pending_strip_merge_clears_;
  const StripMergeClear* FindStripMergeClear(
      const RenderTarget* render_target) const override;
  void ForgetStripMergeClears(const RenderTarget* rt);
  // The current update's, from its clear quad and transfers.
  void PrepareStripMergeClears(RenderTarget* const* render_targets);
  // A clear quad overwrites every sample it covers: the transfers into its
  // render target leave its rectangle out, waiting in the pass for the quads
  // that continue the clear. A constant depth and stencil quad also records
  // its value for ReplaceConstantSourceTransfers. A quad through the viewport
  // or into several targets drops the transfers it covers whole and leaves
  // its rectangle out of the rest.
  void ApplyClearQuadRule(RenderTarget* const* render_targets,
                          reg::RB_DEPTHCONTROL normalized_depth_control,
                          const Shader& vertex_shader);
  // Transfers out of constant render targets become deferred clears of the
  // destination when that gives the same bits, for every color attachment on
  // its own. Into a strip-merged one, depth too, the transfers filling its
  // bands (ReplaceConstantBandTransfers).
  void ReplaceConstantSourceTransfers(RenderTarget* const* render_targets);
  void ReplaceConstantSourceTransfers(uint32_t slot, MetalRenderTarget* dest);
  // Into a strip-merged destination, the transfers that fill whole bands of it
  // from a constant render target that isn't strip-merged, when the others
  // overwrite the rest of its bands whole. Returns whether it replaced them.
  bool ReplaceConstantBandTransfers(uint32_t slot, MetalRenderTarget* dest);
  // Transfers that would only copy a deferred clear between render targets of
  // the same format, pitch and sample count at other bases (a strip drawn at
  // the other half of the EDRAM) become the same deferred clear of the
  // destination, when they fill all it holds. The sources' clears stay
  // deferred.
  void ReplaceDeferredClearSourceTransfers(RenderTarget* const* render_targets);
  // Color formats whose transfer of a constant guest dword a clear can stand
  // in for.
  bool IsConstantClearColorFormat(RenderTargetKey key) const;
  // Whether the transfer into a render target with dest_key writes one guest
  // dword, returned, in every sample it writes: its source's clear to it is
  // still deferred, and covers every row the transfer may read. A clear of
  // the transfer's rectangles can then write it without the source's clear
  // being performed.
  bool GetDeferredClearTransferDword(const Transfer& transfer,
                                     RenderTargetKey dest_key,
                                     uint32_t& value_out) const;
  // Whether the source's deferred clear covers every row the transfer may read
  // of it.
  bool IsTransferReadInDeferredClear(const Transfer& transfer) const;
  // The rows of the render target with the key that the transfers fill, if
  // they are contiguous whole rows of it.
  bool GetTransfersRowsRectangle(const std::vector<Transfer>& transfers,
                                 RenderTargetKey key, bool is_64bpp,
                                 Transfer::Rectangle& rows_out) const;
  // Accounts for dest being written by these transfers (or a clear).
  void RecordPerformedTransfers(MetalRenderTarget* dest,
                                const std::vector<Transfer>& transfers,
                                bool start_component_tracking);
  std::array<RenderTarget*, 1 + xenos::kMaxColorRenderTargets>
      pending_draw_pass_render_targets_ = {};
  // The rows each target's queued transfers reach, scaled, down to the rows it
  // owns: their rectangles cover whole tiles, and rows below aren't read.
  std::array<uint32_t, 1 + xenos::kMaxColorRenderTargets>
      pending_draw_pass_transfer_rows_ = {};
  uint32_t pending_draw_pass_transfer_mask_ = 0;
  // The rows from the top each target's queued transfers rewrite across its
  // whole width, scaled.
  std::array<uint32_t, 1 + xenos::kMaxColorRenderTargets>
      pending_draw_pass_overwritten_rows_ = {};
  // Reused by GetPendingDrawPassTransfersOverwrittenRows.
  mutable std::vector<Transfer::Rectangle> overwritten_rows_rectangles_;
  mutable std::vector<uint32_t> overwritten_rows_edges_;
  mutable std::vector<std::pair<uint32_t, uint32_t>> overwritten_rows_spans_;
  uint32_t pending_draw_pass_full_overwrite_mask_ = 0;
  // The depth destination of the pending transfers already rotated to its
  // spare backing (RotateHostDepthForDrawPass): its host depth is read from
  // the previous backing, now spare_depth_texture().
  MetalRenderTarget* pending_draw_pass_rotated_depth_ = nullptr;
  // Subset of the above that the current render pass descriptor was built with
  // a DontCare load action for.
  uint32_t pending_draw_pass_load_dontcare_mask_ = 0;
  // Stencil-only depth round trip (KeepDepthOfStencilRoundTrips): all-or-none
  // for slot 0 of the current update / pending draw-pass transfer batch.
  bool update_depth_keep_dest_depth_ = false;
  bool pending_draw_pass_depth_keep_dest_depth_ = false;

  // Track the last REAL (non-dummy) render targets for capture
  MetalRenderTarget* last_real_color_targets_[4] = {};
  MetalRenderTarget* last_real_depth_target_ = nullptr;

  // Track all created render targets so we can find them
  std::unordered_map<uint32_t, MetalRenderTarget*> render_target_map_;

  // Render pass descriptor cache
  MTL::RenderPassDescriptor* cached_render_pass_descriptor_ = nullptr;
  bool render_pass_descriptor_dirty_ = true;
  uint32_t cached_render_pass_descriptor_sample_count_ = 0;
  RenderPassTextures cached_render_pass_textures_;
  // The cached descriptor attaches depth and stencil stand-ins instead of
  // those in cached_render_pass_textures_, until RestoreDepthStencil.
  bool cached_render_pass_depth_stand_in_ = false;
  uint64_t render_pass_descriptor_builds_ = 0;
  // First-use clears are not consumed until an encoder has actually been
  // created from the cached descriptor. Index 0 is depth, 1 + i are colors.
  std::array<MetalRenderTarget*, 1 + xenos::kMaxColorRenderTargets>
      cached_render_pass_descriptor_pending_clears_ = {};
  // Whether an encoder has already been created for the current render target
  // set. A later one reopens attachments that encoder wrote, so their contents
  // have to be loaded back rather than discarded.
  bool render_pass_encoder_created_since_targets_changed_ = false;

  // Dummy render target for when no render targets are bound
  struct DummyColorTargetEntry {
    std::unique_ptr<MetalRenderTarget> target;
    uint64_t last_used_frame = 0;
    uint64_t last_cleared_frame = 0;
  };
  mutable std::unordered_map<uint64_t, DummyColorTargetEntry>
      dummy_color_targets_;
  mutable MetalRenderTarget* dummy_color_target_ = nullptr;
  uint64_t frame_id_ = 0;

  // Track which render targets have been cleared this frame
  std::unordered_set<uint32_t> cleared_render_targets_this_frame_;

  // Debug helper to log a small region of the current color RT0.
  // Helper methods
  MTL::Texture* CreateColorTexture(uint32_t width, uint32_t height,
                                   xenos::ColorRenderTargetFormat format,
                                   uint32_t samples,
                                   bool transient_render_target_only = false);
  MTL::Texture* CreateDummyColorTexture(uint32_t width, uint32_t height,
                                        uint32_t samples);
  // Creates the Depth32Float texture and, in stencil_out, its Stencil8
  // companion. They are separate so neither needs PixelFormatView, which
  // keeps Metal's lossless compression on for them (Apple5+).
  MTL::Texture* CreateDepthTexture(uint32_t width, uint32_t height,
                                   xenos::DepthRenderTargetFormat format,
                                   uint32_t samples,
                                   MTL::Texture** stencil_out);
  MTL::Texture* GetStencilTextureView(MetalRenderTarget* render_target);

  MTL::PixelFormat GetColorResourcePixelFormat(
      xenos::ColorRenderTargetFormat format) const;
  MTL::PixelFormat GetColorOwnershipTransferPixelFormat(
      xenos::ColorRenderTargetFormat format, bool* is_integer_out) const;
  MTL::PixelFormat GetDepthPixelFormat(
      xenos::DepthRenderTargetFormat format) const;

  // EDRAM compute shader setup
  bool CreateEdramBuffer();
  bool InitializeEdramComputeShaders();
  void ShutdownEdramComputeShaders();

  // Ownership transfer support - copies data between render targets when
  // EDRAM regions are aliased between different RT configurations.
  // This mirrors D3D12/Vulkan's PerformTransfersAndResolveClears.
  // With active_render_encoder the transfers are encoded as draws into that
  // encoder's pass rather than into standalone passes of their own, which rules
  // out resolve clears, host depth stores and the blit fast path.
  enum class PairedClearResult { kNotApplicable, kEncoded, kFailed };
  PairedClearResult TryPerformPairedResolveClear(
      uint32_t render_target_count, RenderTarget* const* render_targets,
      const std::vector<Transfer>* transfers, const uint64_t* clear_values,
      const Transfer::Rectangle& rectangle, MTL::CommandBuffer* cmd);
  // Encodes the clears deferred to the next pass's load actions, for anything
  // about to read the backings or write them outside a whole-attachment pass:
  // with only, of those render targets alone, the others staying deferred.
  // There must be no render encoder open on cmd.
  void PerformDeferredClears(MTL::CommandBuffer* cmd = nullptr,
                             const std::vector<RenderTarget*>* only = nullptr);
  // Before a resolve ends the guest's pass: the attachments of that pass the
  // resolve clears whole and doesn't read, for FinalizeRenderPassStoreActions.
  // With copied_in_tiles_out, the copy has already read the attachments in
  // the pass's tiles, so what it reads needn't be stored; those of the planned
  // attachments that it reads go there.
  void PlanResolveStoreActions(
      const draw_util::ResolveInfo& resolve_info,
      std::vector<MetalRenderTarget*>* copied_in_tiles_out = nullptr);
  std::vector<MetalRenderTarget*> dead_store_render_targets_;
  // Those of them bound at another base than the clear of a resolve in the
  // pass, which takes all their tiles; kept until the pass ends.
  std::vector<MetalRenderTarget*> taken_over_render_targets_;

  // Planner phase helpers for Update() (Hub 1).
  bool PrepareUpdateQuadHoldAndTransfers(
      bool is_rasterization_done, reg::RB_DEPTHCONTROL normalized_depth_control,
      uint32_t normalized_color_mask);
  bool SyncCurrentTargetsFromBaseUpdate(
      RenderTarget* const* accumulated_targets);
  bool OptimizeUpdateTransfers(RenderTarget* const* accumulated_targets,
                               reg::RB_DEPTHCONTROL normalized_depth_control,
                               const Shader& vertex_shader,
                               bool targets_changed);
  bool QueueOrPerformUpdateTransfers(
      RenderTarget* const* accumulated_targets, bool is_rasterization_done,
      reg::RB_DEPTHCONTROL normalized_depth_control,
      uint32_t normalized_color_mask);

  // Planner phase helpers for ResolveWithInfo() (Hub 2).
  bool TryResolveDirectly(
      const draw_util::ResolveInfo& resolve_info,
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& copy_constants,
      uint32_t dump_base, uint32_t dump_row_length_used, uint32_t dump_rows,
      uint32_t dump_pitch, uint32_t resolve_width, uint32_t resolve_height,
      uint32_t group_count_x, uint32_t group_count_y, bool is_depth,
      bool draw_resolution_scaled, bool dest_rows_alias,
      MTL::CommandBuffer* command_buffer, bool& tile_pass_open,
      bool transfers_flushed, bool& clear_left_to_pass_end,
      MetalTextureCache::ResolveTextureRefreshTarget& refresh_target);
  bool EncodeEdramComputeResolve(
      const draw_util::ResolveInfo& resolve_info,
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& copy_constants,
      uint32_t resolve_height, uint32_t group_count_x, uint32_t group_count_y,
      bool draw_resolution_scaled, bool dest_rows_alias,
      MTL::CommandBuffer* command_buffer);

  // Planner phase helpers for PerformDepthClearRetarget() (Hub 3).
  MTL::DepthStencilState* GetOrCreateRetargetClearState(
      bool write_depth, bool write_stencil, uint8_t stencil_write_mask);

  // Resolve's body, from what GetResolveInfo gave (resolve_info_valid if it
  // succeeded), so a resolve left to the pass end can run it later.
  bool ResolveWithInfo(draw_util::ResolveInfo resolve_info,
                       bool resolve_info_valid, uint32_t& written_address,
                       uint32_t& written_length,
                       MTL::CommandBuffer* command_buffer);
  // The resolve's clear, after its copy.
  bool PerformResolveClear(const draw_util::ResolveInfo& resolve_info,
                           MTL::CommandBuffer* command_buffer);
  // The resolve's clear as draws into the open pass, if it only clears part of
  // attachments of the pass, needs no transfer, and the store plan doesn't
  // drop them. False if not done.
  // The encoder state it changes is added to the mutations.
  bool PerformResolveClearInPass(
      const draw_util::ResolveInfo& resolve_info,
      MTL::RenderCommandEncoder* encoder,
      MTL::RenderPassDescriptor* pass_descriptor,
      DrawPassTransferEncoderMutationMask* mutations = nullptr);
  struct PostPassResolve {
    draw_util::ResolveInfo resolve_info;
    // The whole resolve, rather than only its clear.
    bool copy = false;
    // The EDRAM tiles the clear writes, depth then color, from a start that
    // may be past the tile count (the range wraps).
    uint32_t clear_start_tiles[2] = {};
    uint32_t clear_length_tiles[2] = {};
    // The guest memory the copy writes.
    uint32_t dest_start = 0;
    uint32_t dest_length = 0;
    // The render targets the copy reads, whose stores have to stay.
    std::vector<MetalRenderTarget*> read_targets;
    // The strip merge resolve bottom it was queued with: a resolve of every
    // strip of a merged session reads the strip-merged render target's bands
    // (GetStripMergedResolveRectangle) when it runs too.
    uint32_t strip_merge_resolve_bottom = 0;
  };
  std::vector<PostPassResolve> post_pass_resolves_;
  bool flushing_post_pass_resolves_ = false;
  std::vector<PostPassTileResolveCopy> post_pass_tile_resolve_copies_;
  // Retained, free scratch textures.
  std::vector<MTL::Texture*> refresh_scratch_pool_;
  MTL::Texture* AcquireRefreshScratch(MTL::Texture* like);
  void ReleaseRefreshScratch(MTL::Texture* scratch);
  void EncodePostPassTileResolveCopies(
      MTL::CommandBuffer* command_buffer,
      std::span<PostPassTileResolveCopy> copies);
  void ClearPostPassTileResolveCopies();
  // Whether resolve work may be left to the end of the open pass at all.
  bool CanLeaveResolveToPassEnd() const;
  // The EDRAM tiles the resolve's clear writes, as
  // GetHostRenderTargetsResolveClearPlan plans them. False if it clears but
  // that can't be planned.
  bool GetResolveClearTileRanges(const draw_util::ResolveInfo& resolve_info,
                                 uint32_t start_tiles_out[2],
                                 uint32_t length_tiles_out[2]) const;
  // Why the resolve can't run in the open pass ahead of the work left to its
  // end, or null: it reads tiles that work clears, or writes guest memory that
  // work's copies write.
  const char* GetPostPassResolveConflict(
      const draw_util::ResolveInfo& resolve_info) const;
  // Leaves the clear of a resolve whose copy ran in the open pass to the pass
  // end, adding what it makes dead to the pass's store plan.
  bool LeaveResolveClearToPassEnd(const draw_util::ResolveInfo& resolve_info,
                                  bool keep_source);
  // Leaves the whole depth resolve to the pass end.
  bool LeaveDepthResolveToPassEnd(const draw_util::ResolveInfo& resolve_info,
                                  uint32_t dump_base,
                                  uint32_t dump_row_length_used,
                                  uint32_t dump_rows, uint32_t dump_pitch);
  // Drops the render targets the resolve reads from the store plan.
  void KeepStoresOfResolveReads(const draw_util::ResolveInfo& resolve_info);
  bool AnyDeferredClear(const RenderTarget* render_target) const {
    return render_target && static_cast<const MetalRenderTarget*>(render_target)
                                ->clear_deferred();
  }
  // Keys of the render targets that may have a deferred clear.
  std::vector<RenderTargetKey> deferred_clear_targets_;

  bool PerformTransfersAndResolveClears(
      uint32_t render_target_count, RenderTarget* const* render_targets,
      const std::vector<Transfer>* render_target_transfers,
      // Per render target, the rectangle its transfers leave out (null for
      // none), instead of the resolve clear rectangle, which then is only the
      // clear's.
      const Transfer::Rectangle* const* transfer_cutouts = nullptr,
      const uint64_t* render_target_resolve_clear_values = nullptr,
      const Transfer::Rectangle* resolve_clear_rectangle = nullptr,
      MTL::CommandBuffer* command_buffer = nullptr,
      MTL::RenderCommandEncoder* active_render_encoder = nullptr,
      MTL::RenderPassDescriptor* active_render_pass_descriptor = nullptr,
      DrawPassTransferEncoderMutationMask* mutations_out = nullptr,
      bool depth_keep_dest_depth = false);

  // Whether the depth destination's self-sourced host depth can be preserved
  // by rotating its backings (render the transfer into a spare backing that
  // then becomes active) instead of copying it into the snapshot buffer. The
  // transfers must be unscaled draws with native stencil output covering every
  // tile the destination owns, and nothing else in this update, including
  // transfers already queued for the draw pass, may read the destination.
  bool CanRotateHostDepth(uint32_t render_target_count,
                          RenderTarget* const* render_targets,
                          const std::vector<Transfer>* transfers,
                          bool resolve_clear) const;
  // Ensures the transfer pipelines and a matching spare depth backing exist
  // for the rotation; false keeps the snapshot path.
  bool AcquireSpareDepthBacking(MetalRenderTarget* dest,
                                const std::vector<Transfer>& transfers);

  bool CanQueueDrawPassTransfers(uint32_t render_target_index,
                                 RenderTarget* const* render_targets,
                                 const std::vector<Transfer>& transfers,
                                 bool dest_rotated = false) const;
  // Rotates a depth destination that is a host depth source of its own
  // transfers to its spare backing now, so the transfers can be drawn in the
  // guest's pass reading the previous backing. False if anything prevents it,
  // with nothing changed.
  bool RotateHostDepthForDrawPass(
      RenderTarget* const* render_targets,
      const std::vector<Transfer>* render_target_transfers);
  // The rows from the top, scaled, that the transfers write across the whole
  // width of the target, leaving out the cutout if not null.
  uint32_t GetPendingDrawPassTransfersOverwrittenRows(
      RenderTarget* render_target, const std::vector<Transfer>& transfers,
      const Transfer::Rectangle* cutout, bool keep_dest_depth) const;
  // The render area of a pass, within its attachments, and the attachments'
  // largest extent.
  struct RenderAreaExtents {
    uint32_t area_width = 0;
    uint32_t area_height = 0;
    uint32_t attachments_width = 0;
    uint32_t attachments_height = 0;
  };
  static RenderAreaExtents GetRenderAreaExtents(
      MTL::RenderPassDescriptor* pass_descriptor);
  // Whether the pass may leave the attachment of the target unloaded when its
  // first work writes the whole width of the render area and the rows, scaled,
  // from its top.
  bool CanSkipLoadOfWrittenRows(const RenderAreaExtents& extents,
                                const MetalRenderTarget* target,
                                uint32_t written_rows) const;
  bool PreflightPendingDrawPassTransfers(
      const TransferAttachmentFormats& attachment_formats);
  void ClearPendingDrawPassTransfers();
  // Which attachments of the queued transfers rewrite their destination in
  // full, and so have nothing worth loading into tile memory.
  uint32_t GetPendingDrawPassLoadDontCareMask();
  // Bit 0 is the depth/stencil attachment, bits 1 and up the color ones.
  void SetCachedRenderPassLoadActions(uint32_t attachment_mask,
                                      MTL::LoadAction load_action);

  // Returns the dump pipeline for a key, compiling it on the first use, or null
  // if it could not be built. A failed key is cached as null so it is not
  // retried every resolve.
  MTL::ComputePipelineState* GetOrCreateDumpPipeline(EdramDumpShaderKey key);

  // The last Resolve left the guest's pass open after a tile resolve.
  bool last_resolve_kept_pass_ = false;

 public:
  struct PassStats {
    uint64_t draw_passes = 0;
    uint64_t load_action_clear = 0;
    uint64_t load_action_dontcare = 0;
    uint64_t load_action_load = 0;
    uint64_t store_action_dontcare = 0;
    uint64_t store_action_store = 0;
    uint64_t tile_resolves = 0;
    uint64_t tile_resolves_kept_pass = 0;
    uint64_t direct_resolves = 0;
    uint64_t edram_resolves = 0;
    uint64_t depth_resolves_deferred = 0;
    uint64_t transfers_elided = 0;
    uint64_t stencil_round_trips_kept_depth = 0;
    uint64_t in_pass_transfer_flushes = 0;
    uint64_t standalone_transfer_flushes = 0;
    uint64_t deferred_resolve_clears = 0;
    // Transfers into the bands of strip-merged render targets from a constant
    // render target replaced by a clear.
    uint64_t strip_merge_constant_band_clears = 0;
    // Draw passes whose render area stops at the first draw's rows.
    uint64_t render_area_draws_only = 0;
    // Of those, the passes whose first draw's rows came from its vertices.
    uint64_t render_area_vertex_rows = 0;
    // Attachments not stored because the resolve that clears them whole read
    // them only in the pass's tiles.
    uint64_t tile_copy_dead_stores = 0;
    // Resolve clears left to the pass end drawn into the pass rather than in
    // passes of their own.
    uint64_t in_pass_resolve_clears = 0;
    // Transfers drawn as clears to their sources' deferred clear values.
    uint64_t deferred_clear_transfers = 0;
    // Keyed by static literal reason strings from TileResolveInOpenPass /
    // GetPostPassResolveConflict / ResolveWithInfo.
    std::unordered_map<std::string_view, uint64_t> tile_resolve_rejections;
  };
  const PassStats& pass_stats() const { return pass_stats_; }
  void LogPassStats() const;

  bool last_resolve_kept_pass() const { return last_resolve_kept_pass_; }

 private:
  mutable PassStats pass_stats_;
  // Writes contents of host render targets within rectangles from
  // ResolveInfo::GetCopyEdramTileSpan to edram_buffer_.
  void DumpRenderTargets(uint32_t dump_base, uint32_t dump_row_length_used,
                         uint32_t dump_rows, uint32_t dump_pitch,
                         MTL::CommandBuffer* command_buffer = nullptr);

  void DumpAllRenderTargetsToEdram() override;
  bool BeginEdramSnapshotReadback() override;
  const void* MapEdramSnapshotReadback() override;
  void EndEdramSnapshotReadback() override;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_RENDER_TARGET_CACHE_H_
