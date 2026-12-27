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
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xenia/gpu/edram_transfer_shader.h"
#include "xenia/gpu/metal/draw_coverage.h"
#include "xenia/gpu/metal/edram_model.h"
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

  // Pieces of a render target that hold the same, as one draw of the transfer
  // encoder.
  struct PieceDraw {
    // In pixels, matching TransferRectInstance in the transfer library's MSL.
    struct Rectangle {
      float origin_x;
      float origin_y;
      float size_x;
      float size_y;
    };
    MTL::RenderPipelineState* pipeline = nullptr;
    MTL::DepthStencilState* depth_stencil_state = nullptr;
    // Two for each of two descriptor sets of the shader.
    std::array<MTL::Texture*, 4> textures = {};
    std::array<uint32_t, 4> constants = {};
    uint32_t constant_count = 0;
    uint32_t stencil_reference = 0;
    // Not 0 for one draw per sample, with its index after the constants.
    uint32_t sample_draw_count = 0;
    std::vector<Rectangle> rectangles;
  };

  // Metal-specific render target - defined inside cache class to access
  // protected RenderTarget
  class MetalRenderTarget final : public RenderTarget {
   public:
    // What its textures hold, and the clears and copies waiting for them.
    struct Content final : edram_model::Target {
      Content(MetalRenderTarget* render_target,
              const edram_model::Layout& layout, uint8_t planes)
          : Target(layout, planes), render_target(render_target) {}
      MetalRenderTarget* const render_target;
    };

    // The second is the stencil of depth, and of color a view of its bits if
    // the format doesn't keep all of them in a copy, otherwise null.
    MetalRenderTarget(RenderTargetKey key, uint32_t height,
                      NS::SharedPtr<MTL::Texture> texture,
                      NS::SharedPtr<MTL::Texture> bits_or_stencil)
        : RenderTarget(key, height),
          texture_(std::move(texture)),
          bits_or_stencil_(std::move(bits_or_stencil)) {}

    Content& content() { return *content_; }
    const Content& content() const { return *content_; }
    // Nothing is in the textures, as they are new or were another key's.
    void ResetContent();
    // Into taller textures that have the rows of the old ones.
    void Grow(uint32_t height, NS::SharedPtr<MTL::Texture> texture,
              NS::SharedPtr<MTL::Texture> bits_or_stencil);

    MTL::Texture* texture() const { return texture_.get(); }
    MTL::Texture* transfer_texture() const {
      return !key().is_depth && bits_or_stencil_ ? bits_or_stencil_.get()
                                                 : texture_.get();
    }
    // Null for color.
    MTL::Texture* stencil_texture() const {
      return key().is_depth ? bits_or_stencil_.get() : nullptr;
    }
    MTL::Texture* spare_depth_texture() const {
      return spare_depth_texture_.get();
    }
    void SetSpareDepth(NS::SharedPtr<MTL::Texture> texture,
                       NS::SharedPtr<MTL::Texture> stencil) {
      spare_depth_texture_ = std::move(texture);
      spare_stencil_texture_ = std::move(stencil);
    }
    void SwapDepthBackings() {
      std::swap(texture_, spare_depth_texture_);
      std::swap(bits_or_stencil_, spare_stencil_texture_);
    }

    // The rows with all it owns, with the host depth and without (GetOwned),
    // after so many changes of the owners.
    uint64_t owned_changes = UINT64_MAX;
    edram_model::Rect owned[2];

    // The last clear in it that every strip draws, and content().write() then.
    std::optional<StripMergeClear> strip_merge_clear;
    uint64_t strip_merge_clear_write = 0;

   private:
    std::unique_ptr<Content> content_;
    NS::SharedPtr<MTL::Texture> texture_;
    NS::SharedPtr<MTL::Texture> bits_or_stencil_;
    NS::SharedPtr<MTL::Texture> spare_depth_texture_;
    NS::SharedPtr<MTL::Texture> spare_stencil_texture_;
  };

  MetalRenderTargetCache(const RegisterFile& register_file,
                         const Memory& memory, TraceWriter* trace_writer,
                         MetalCommandProcessor& command_processor);
  ~MetalRenderTargetCache() override;

  bool Initialize();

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

  // Programs the Xenos sample positions for a pass whose attachments have
  // sample_count host samples. Every pass over a multisampled render target
  // uses them, so its depth is always read with the positions it was written
  // with.
  static void SetRenderPassSamplePositions(
      MTL::RenderPassDescriptor* pass_descriptor, uint32_t sample_count);

  // Whether render targets of the format hold the console's fixed point encode,
  // written and, where fixed-function blending isn't exact, blended in the
  // pixel shader.
  static bool IsFixed16Format(xenos::ColorRenderTargetFormat format) {
    return cvars::snorm16_render_target_full_range &&
           (format == xenos::ColorRenderTargetFormat::k_16_16 ||
            format == xenos::ColorRenderTargetFormat::k_16_16_16_16);
  }

  // 8_8_8_8_GAMMA is stored as the console's 8-bit piecewise linear gamma,
  // sharing 8_8_8_8's resources, and blended in the pixel shader.
  bool IsGammaFormatHostStorageSeparate() const override { return false; }

  void ClearCache() override;

  bool Update(bool is_rasterization_done,
              reg::RB_DEPTHCONTROL normalized_depth_control,
              uint32_t normalized_color_mask, const Shader& vertex_shader,
              int32_t window_offset_tiles) override;

  // What the command processor knows of the draw besides the registers, for
  // the pixels it overwrites (draw_coverage.h). For the next Update only.
  struct DrawInfo {
    // A quad that is rasterized, without memory export and tessellation.
    bool may_be_quad = false;
    bool has_pixel_shader = false;
    bool pixel_shader_kills = false;
    // The window offset is in the EDRAM bases rather than the viewport and
    // scissor.
    bool window_offset_in_edram = false;
  };
  void SetDrawInfo(const DrawInfo& draw) { draw_info_ = draw; }

  // The pass of the guest's draws. For each draw, in this order: Update,
  // NeedsNewPass (ending the open one if so), then, once nothing else can keep
  // the draw from being drawn, BeginPass if none is open, EncodePassHead, the
  // draw itself and NoteDrawWrites. EndPass comes right before the encoder
  // ends.

  // A quad that only clears depth, stencil or both to a constant is a clear
  // waiting in the render target after Update, counted for the occlusion report
  // measuring it, and nothing is left to draw.
  bool is_draw_left_out() const { return is_draw_left_out_; }
  // Whether the updated draw can't go into the open pass: other textures are
  // attached, it reaches below the render area, or something waiting for an
  // attachment, or for what is in one, can't be drawn into it. The bottoms are
  // those of BeginPass.
  bool NeedsNewPass(uint32_t scissor_bottom,
                    const std::function<uint32_t()>& vertex_bottom);
  // With no pass open, before the pipeline of the draw is chosen: also binds
  // the render targets that a later draw of such a pass added the last times,
  // ending it.
  void BindLearnedTargets(uint64_t draw_key);
  // Unbinds those no draw has used yet. The open pass has to end then. False if
  // there are none.
  bool UnbindUnusedTargets();
  // Makes what has to be made before the pass, in passes of its own, and
  // describes the pass, which begins with the draw. The render area reaches
  // down to the draw's scissor, or to vertex_bottom (GetDrawVertexBottom),
  // asked only when the scissor is open. draw_key names the shaders. A draw
  // that isn't drawn with them, with a placeholder, doesn't overwrite anything
  // for sure. Null if the pass can't begin.
  MTL::RenderPassDescriptor* BeginPass(
      uint32_t scissor_bottom, const std::function<uint32_t()>& vertex_bottom,
      uint64_t draw_key, bool draw_as_translated);
  // Whether anything has to be drawn ahead of the draw: all that waits for the
  // attachments, but for what the draw overwrites. If so, EncodePassHead has to
  // follow, which changes the state of the encoder.
  bool PreparePassHead(bool draw_as_translated);
  void EncodePassHead(MTL::RenderCommandEncoder* encoder);
  // The draw, of so many guest indices, was encoded. same_as_last is whether it
  // follows another in the same pass and state, so that it writes what that one
  // did.
  void NoteDrawWrites(uint32_t index_count, bool same_as_last);
  // Chooses what the pass stores, and returns it: a bit for each target, the
  // depth first.
  uint32_t EndPass(MTL::RenderCommandEncoder* encoder);
  // The encoder couldn't be created.
  void AbandonPass();

  // A draw or resolve in the open pass reaches down to this row.
  void NoteRenderAreaReach(uint32_t bottom) {
    pass_.needed_rows = std::max(pass_.needed_rows, bottom);
  }
  // Below every row the current draw can touch, from its vertices run on the
  // CPU, for a draw without clipping of at most kMaxVertexBottomVertices
  // vertices, whose viewport bounds nothing. UINT32_MAX when not known for
  // certain. For the render area only: what the draw claims of the EDRAM
  // still comes from its scissor.
  static constexpr uint32_t kMaxVertexBottomVertices = 4;
  uint32_t GetDrawVertexBottom(const Shader& vertex_shader,
                               bool window_offset_in_edram);

  // The textures of a pass, attached with mip level 0, slice 0.
  struct RenderPassTextures {
    MTL::Texture* color[xenos::kMaxColorRenderTargets] = {};
    MTL::Texture* depth = nullptr;
    MTL::Texture* stencil = nullptr;
    // Of a pass without any of them, otherwise 0.
    uint32_t empty_sample_count = 0;
  };
  // The attachment formats every pipeline used in a pass must match.
  struct PassFormats {
    std::array<MTL::PixelFormat, xenos::kMaxColorRenderTargets> color = {};
    MTL::PixelFormat depth = MTL::PixelFormatInvalid;
    MTL::PixelFormat stencil = MTL::PixelFormatInvalid;
    uint32_t sample_count = 1;
    PassFormats() = default;
    explicit PassFormats(const RenderPassTextures& textures);
    auto operator<=>(const PassFormats&) const = default;
  };
  // Of the guest's pass, from BeginPass to EndPass.
  MTL::RenderPassDescriptor* pass_descriptor() const {
    return pass_.descriptor.get();
  }
  const RenderPassTextures& pass_textures() const { return pass_.textures; }
  // Of a pass beginning with the draw of the last Update.
  RenderPassTextures GetCurrentTextures() const;
  const PassFormats& pass_formats() const { return pass_.formats; }
  // The size of the render area.
  uint32_t pass_width() const { return pass_.width; }
  uint32_t pass_height() const { return pass_.height; }
  // The guest memory resolves of the pass write, in it or at its end. Another
  // tile may run the dispatch of a tile resolve after any later draw of the
  // pass, so nothing else in the pass may access it.
  const std::vector<draw_util::MemExportRange>& pass_resolve_writes() const {
    return pass_.resolve_writes;
  }
  bool PassResolvesWrite(uint32_t start, uint32_t length) const;
  // Whether a resolve left the pass open for further resolves only, as it is
  // long enough or something is left to its end: a draw, or anything else that
  // would use the pass, ends it first.
  bool pass_takes_only_resolves() const { return pass_.takes_only_resolves; }
  // What passes like this one will have attached, once the pipelines of all of
  // their draws are built for it. Null if there's nothing to build them for.
  const RenderPassTextures* GetTexturesToLearn() const {
    return textures_to_learn_ ? &*textures_to_learn_ : nullptr;
  }
  // The pipeline of a draw isn't built for them yet.
  void KeepLearning() { is_pipeline_missing_ = true; }

  // Before anything but the guest's draws reads the render target, or writes
  // it: puts into its textures all that waits for them, in passes of their own,
  // ending the open one if there is anything. Null for the open command buffer.
  // The copies other render targets still have to make of it too.
  void MakeContent(MetalRenderTarget& render_target,
                   MTL::CommandBuffer* command_buffer = nullptr);
  void MakeAllContents(MTL::CommandBuffer* command_buffer = nullptr);
  // Before all of it is overwritten or removed: only makes the copies of it.
  void DropContent(MetalRenderTarget& render_target);
  // Those of the last update.
  void MakeCurrentContents();
  // Something other than the title's draws wrote it, after MakeContent.
  void NoteContentChanged(MetalRenderTarget& render_target);

  // Get current render targets for capture
  MetalRenderTarget* GetColorRenderTarget(uint32_t index) const {
    return GetCurrentTarget(1 + index);
  }
  MetalRenderTarget* GetDepthRenderTarget() const {
    return GetCurrentTarget(0);
  }
  // Of the render targets the draw itself uses.
  uint32_t draw_color_write_mask() const { return draw_color_write_mask_; }
  // Not if it is only bound for what later draws of the pass may need, as it is
  // given up again if there is no pipeline for that yet.
  bool IsDepthTargetUsed() const {
    return GetCurrentTarget(0) && !(unused_targets_ & 1);
  }

  // Restore EDRAM contents from snapshot (for trace playback), matching
  // D3D12RenderTargetCache::RestoreEdramSnapshot.
  void RestoreEdramSnapshot(const void* snapshot, size_t size_bytes);
  // Changes the EDRAM size (RenderTargetCache::SetEdramTileCount). All GPU work
  // has completed.
  void SetExtendedEdram(bool extended);

  // Resolve (copy) render targets to shared memory
  bool Resolve(Memory& memory, uint32_t& written_address,
               uint32_t& written_length);

  // Resolves that can't read the tiles of the guest's pass, and the copies of
  // what tile resolves wrote, are left to its end. EndRenderEncoder runs them,
  // in guest order, before anything else is encoded after the pass.
  bool HasPostPassResolves() const {
    return !post_pass_resolves_.empty() ||
           resolve_encoder_.HasUnfinishedTileResolves();
  }
  void FlushPostPassResolves();

  // Whether the last Update changed nothing, so that another one for the same
  // state wouldn't either.
  bool IsLastUpdateRepeatable() const { return is_last_update_repeatable_; }

 protected:
  // Virtual methods from RenderTargetCache
  uint32_t GetMaxRenderTargetWidth() const override;
  uint32_t GetMaxRenderTargetHeight() const override;

  RenderTarget* CreateRenderTarget(RenderTargetKey key,
                                   uint32_t height) override;
  RenderTarget* GrowRenderTarget(
      RenderTarget* source, uint32_t height,
      const std::vector<Transfer>& transfers) override;
  bool CanReuseRenderTarget(const RenderTarget& render_target) const override;
  void RenderTargetReused(RenderTarget& render_target,
                          RenderTargetKey old_key) override;
  void RenderTargetRemoved(RenderTarget& render_target) override;

  bool IsHostDepthEncodingDifferent(
      xenos::DepthRenderTargetFormat format) const override;

  void PerformStripMergeTransfers(
      RenderTarget* dest, const std::vector<Transfer>& transfers) override;

  bool PerformDepthClearRetarget(const DepthClearRetarget& retarget) override;

 private:
  friend class MetalResolveEncoder;
  friend class MetalTransferEncoder;

  using Content = MetalRenderTarget::Content;
  static MetalRenderTarget& GetRenderTarget(edram_model::Target& target) {
    return *static_cast<Content&>(target).render_target;
  }

  // Bound by the last Update or BindLearnedTargets, 0 for depth, 1 + i for
  // color i.
  MetalRenderTarget* GetCurrentTarget(uint32_t index) const {
    return static_cast<MetalRenderTarget*>(
        last_update_accumulated_render_targets()[index]);
  }
  static uint8_t GetPlanes(const MetalRenderTarget& render_target) {
    return render_target.key().is_depth
               ? edram_model::kPlaneDepth | edram_model::kPlaneStencil
               : edram_model::kPlaneColor;
  }
  // The rows it owns tiles in or may be asked for the host depth of, all of
  // them while the owners have changed and what they took isn't told. Or not
  // those with the host depth alone.
  edram_model::Rect GetOwned(MetalRenderTarget& render_target,
                             bool bits_only = false);
  // Tells the content of dest what it takes.
  void TakeTiles(MetalRenderTarget& dest,
                 const std::vector<Transfer>& transfers,
                 bool sources_are_taken_again = false);
  // The guest's clears, waiting.
  void SetClear(MetalRenderTarget& render_target, const edram_model::Rect& rect,
                uint8_t planes, const edram_model::Value& value);
  // Owned pixels nothing is known to be in, as no render target had the tiles
  // before, get zeros, and depth 1. Half floats left as NaN would survive any
  // blending there.
  void SetInitialValues(MetalRenderTarget& render_target,
                        const edram_model::Rect& area);
  void SetUndefinedToInitial(MetalRenderTarget& render_target,
                             const edram_model::Rect& area);
  // Whether anything waits in the area.
  static bool IsWaiting(const MetalRenderTarget& render_target,
                        const edram_model::Rect& area);
  // Whether all that waits in the area can be drawn through the guest's view.
  bool CanDrawInGuestPass(const MetalRenderTarget& render_target,
                          const edram_model::Rect& area,
                          uint32_t color_index) const;
  static bool CanClearAtLoad(const MetalRenderTarget& render_target);
  // MakeContent, leaving pixels nothing is known to be in as they are.
  void MakeWaiting(MetalRenderTarget& render_target,
                   MTL::CommandBuffer* command_buffer);
  // Keeps the depth from before the pass that pieces drawn in it read in the
  // spare texture.
  void KeepOwnDepth(edram_model::PassPlan::Attachment& attachment,
                    MTL::CommandBuffer* command_buffer);
  static void AttachTextures(MTL::RenderPassDescriptor* descriptor,
                             const RenderPassTextures& textures,
                             MTL::StoreAction store_action);
  // Sets the load action of the attachment.
  void SetLoadActions(MTL::RenderPassDescriptor* descriptor,
                      const edram_model::PassPlan::Attachment& attachment,
                      uint32_t color_index);

  void UpdateDrawCoverage(reg::RB_DEPTHCONTROL normalized_depth_control,
                          const Shader& vertex_shader);
  // Of the pass to begin, in guest pixels.
  uint32_t GetPassRows(uint32_t full_rows, uint32_t scissor_bottom,
                       const std::function<uint32_t()>& vertex_bottom);
  // Fills the plan's attachments anew.
  void SetPassAttachments();
  // Plans the pass with what the draw overwrites left out. As PassPlan::Plan.
  edram_model::Target* PlanPass(bool draw_as_translated);
  // Whether what waits for the attachments can't be drawn into the open pass.
  bool IsPassBlocked();
  void GetPassHeadDraws();
  MTL::Texture* GetDepthStandIn(MTL::Texture* like);
  // What a render target with the draw's pitch would cover, in guest pixels.
  edram_model::Rect GetAreaWithoutTargets() const;

  // Draws what waits in the sources, if anything, into the open pass. False if
  // it can't take that.
  bool DrawWaitingInPass(std::span<MetalRenderTarget* const> sources);

  MetalCommandProcessor& command_processor_;
  TraceWriter* trace_writer_;

  // Metal device reference
  MTL::Device* device_ = nullptr;

  // While a snapshot of the EDRAM is read back.
  NS::SharedPtr<MTL::Buffer> edram_snapshot_;

  // Direct and open-pass tile resolve encoder + pipelines.
  MetalResolveEncoder resolve_encoder_;

  // Ownership transfer, resolve clear, host-depth store, and EDRAM dump
  // encoder + pipelines.
  std::unique_ptr<MetalTransferEncoder> transfer_encoder_;

  // Of a pass in the last frame with it.
  struct PassHistory {
    // Planes of the depth target the last pass used, and those the last two
    // did, or both if nothing is known of it.
    uint8_t last_used_depth_planes = 0;
    uint8_t used_depth_planes =
        edram_model::kPlaneDepth | edram_model::kPlaneStencil;
    // Needed by later draws, in guest pixels, and the most of the last two
    // passes.
    uint32_t last_rows = 0;
    uint32_t rows = 0;
    // The keys of the render targets a draw added, ending it, or empty. They
    // are bound from the start once enough passes in a row ended for the same
    // ones, and the pipelines are built for them.
    std::array<RenderTargetKey, 1 + xenos::kMaxColorRenderTargets>
        grown_targets;
    bool is_learned = false;
    // Repeats so far, and those needed: twice as many each time no draw of the
    // pass came to use one, which only cost what it held.
    uint32_t repeats = 0;
    uint32_t needed_repeats = 1;
  };
  // Those that begin with the same render targets and shaders, in the order
  // they have in a frame.
  struct PassHistories {
    std::vector<PassHistory> passes;
    uint64_t frame = 0;
    // Begun in this frame.
    size_t pass_count = 0;
  };

  // The guest's pass. It is planned until its head is encoded, and then open.
  struct Pass {
    NS::SharedPtr<MTL::RenderPassDescriptor> descriptor;
    // As in GetCurrentTarget. The depth target is null here if stand-ins are
    // attached for both planes, while the textures are the render target's.
    std::array<MetalRenderTarget*, 1 + xenos::kMaxColorRenderTargets> targets =
        {};
    RenderPassTextures textures;
    PassFormats formats;
    uint32_t width = 1;
    uint32_t height = 1;
    edram_model::PassPlan plan;
    // Drawn at the head of the pass, or ahead of a later draw.
    std::array<std::vector<PieceDraw>, 1 + xenos::kMaxColorRenderTargets> head;
    // Memoryless textures are attached in place of these planes of the depth
    // target: the last such passes had no draw using them, and a draw that does
    // needs another pass.
    uint8_t stand_in_planes = 0;
    uint8_t used_depth_planes = 0;
    // Bits of those attached by BindLearnedTargets, and of those of them no
    // draw has used.
    uint32_t learned_targets = 0;
    uint32_t unused_targets = 0;
    // It ends for a draw that adds render targets to its own.
    bool has_grown = false;
    PassHistory* history = nullptr;
    // What it would have without the history, and what the draws after the
    // first one needed.
    uint32_t first_rows = 0;
    uint32_t needed_rows = 0;
    // What resolves left to its end read.
    std::vector<MetalRenderTarget*> reads_after;
    std::vector<draw_util::MemExportRange> resolve_writes;
    bool takes_only_resolves = false;
    // Guest indices drawn.
    uint64_t index_count = 0;
    // The imageblock member type every tile dispatch of the pass declares, 0
    // before the first one.
    uint32_t tile_member_class = 0;
    // The last destination bound for them is the shared memory.
    bool tile_resolves_write_guest_memory = false;
  } pass_;
  std::unordered_map<uint64_t, PassHistories> pass_histories_;
  // With one for the next pass at pass_count. Not while a pass is open.
  PassHistories& GetPassHistories(uint64_t draw_key);
  void NotePassGrowth();
  // Bits of the bound ones that only BindLearnedTargets has bound so far.
  uint32_t unused_targets_ = 0;
  // The next pass takes up where one ended that didn't have the rows or the
  // render targets of a later draw. It isn't counted with the others, whose
  // order would be another one once that is learned.
  bool continues_pass_ = false;
  std::optional<RenderPassTextures> textures_to_learn_;
  bool is_pipeline_missing_ = false;
  // The owners have changed, and not all that was taken is told.
  bool is_taking_ = false;

  DrawInfo draw_info_;
  // What the draw of the last Update may write, for NoteDrawWrites.
  bool draw_may_write_depth_ = false;
  bool draw_may_write_stencil_ = false;
  uint32_t draw_color_write_mask_ = 0;
  uint8_t draw_depth_planes_ = 0;
  // What it overwrites, and of which render targets (GetOverwrittenTargets).
  std::optional<DrawCoverage> draw_coverage_;
  uint32_t draw_overwritten_targets_ = 0;
  // Without the depth target if only its depth or stencil is.
  uint32_t GetWhollyOverwrittenTargets() const;
  bool is_last_update_repeatable_ = false;
  bool is_draw_left_out_ = false;
  // Whether the draw of the last Update is such a clear.
  bool IsDepthClear() const;
  // Memoryless stand-ins for depth and stencil textures, by format, size and
  // sample count.
  std::vector<NS::SharedPtr<MTL::Texture>> depth_stencil_stand_ins_;
  const StripMergeClear* FindStripMergeClear(
      const RenderTarget& render_target) const override;
  // Once they are drawn or wait in their render targets.
  void NoteStripMergeClears();

  void ReleaseTransientTextures();
  // Before the render targets are destroyed, in any order.
  void GiveUpAllContents();

  // With the stencil in a texture of its own, neither it nor the depth needs
  // PixelFormatView for shaders to read it.
  static constexpr MTL::PixelFormat kDepthFormat = MTL::PixelFormatDepth32Float;
  static constexpr MTL::PixelFormat kStencilFormat = MTL::PixelFormatStencil8;
  // The second is as for MetalRenderTarget. False if there is no room.
  bool CreateTextures(RenderTargetKey key, uint32_t height,
                      NS::SharedPtr<MTL::Texture>& texture_out,
                      NS::SharedPtr<MTL::Texture>& bits_or_stencil_out) const;
  NS::SharedPtr<MTL::Texture> CreateTexture(
      uint32_t width, uint32_t height, uint32_t sample_count,
      MTL::PixelFormat format, MTL::TextureUsage usage,
      MTL::StorageMode storage_mode = MTL::StorageModePrivate) const;

  struct ColorFormats {
    MTL::PixelFormat resource;
    // Of the view ownership transfers use to keep the bits, if they need one.
    MTL::PixelFormat uint_view = MTL::PixelFormatInvalid;
  };
  static ColorFormats GetColorFormats(xenos::ColorRenderTargetFormat format);

  // Around encoding the copy: finds the textures it writes along with guest
  // memory, and tells everything that it wrote them.
  void BeginResolveCopy(MetalResolveEncoder::Copy& copy);
  void EndResolveCopy(const MetalResolveEncoder::Copy& copy);
  bool TryResolveInTiles(MetalResolveEncoder::Copy& copy);
  // With no pass open. strip_merge_bottom is strip_merge_resolve_bottom when
  // the resolve took its tiles. False if the copy couldn't be encoded. The copy
  // is only the first strip's afterwards if the merge failed.
  bool CopyFromTextures(MetalResolveEncoder::Copy& copy,
                        uint32_t strip_merge_bottom);
  // The resolve's clear, after its copy: it waits in the render targets.
  void TellResolveClear(const draw_util::ResolveInfo& resolve_info);
  // A resolve that reads the textures once the pass has ended.
  struct PostPassResolve {
    MetalResolveEncoder::Copy copy;
    uint32_t strip_merge_bottom;
  };
  std::vector<PostPassResolve> post_pass_resolves_;
  void NotePassResolveWrite(const draw_util::ResolveInfo& resolve_info);

 public:
  struct PassStats {
    uint64_t draw_passes = 0;
    uint64_t tile_resolves = 0;
    uint64_t tile_resolves_kept_pass = 0;
    uint64_t direct_resolves = 0;
    uint64_t depth_resolves_deferred = 0;
    // How often copies from other render targets had a pass of their own, or
    // were drawn in the guest's.
    uint64_t standalone_transfers = 0;
    uint64_t in_pass_transfers = 0;
  };
  const PassStats& pass_stats() const { return pass_stats_; }

 private:
  PassStats pass_stats_;

  bool BeginEdramSnapshotReadback() override;
  const void* MapEdramSnapshotReadback() override;
  void EndEdramSnapshotReadback() override;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_RENDER_TARGET_CACHE_H_
