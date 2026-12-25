/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_COMMAND_PROCESSOR_H_
#define XENIA_GPU_METAL_METAL_COMMAND_PROCESSOR_H_

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "xenia/base/platform.h"
#include "xenia/base/string_buffer.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/metal/deferred_resolve.h"
#include "xenia/gpu/metal/metal_argument_binder.h"
#include "xenia/gpu/metal/metal_buffer_hazards.h"
#include "xenia/gpu/metal/metal_encode_queue.h"
#include "xenia/gpu/metal/metal_pass_observer.h"
#include "xenia/gpu/metal/metal_primitive_processor.h"
#include "xenia/gpu/metal/metal_render_encoder_proxy.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/metal/metal_scene_upscale.h"
#include "xenia/gpu/metal/metal_shader.h"
#include "xenia/gpu/metal/metal_shared_memory.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/metal/metal_zpd_visibility_pool.h"
#include "xenia/gpu/spirv_shader_translator.h"
#include "xenia/ui/metal/metal_api.h"
#include "xenia/ui/metal/metal_provider.h"

namespace MTL {
class Heap;
class SharedEvent;
}  // namespace MTL

namespace xe {
namespace gpu {
namespace metal {

class MetalGraphicsSystem;
class MetalPipelineCache;

class MetalCommandProcessor : public CommandProcessor,
                              public StripMerge::Backend {
  friend class MetalRegisterWriteTest;
  friend class MetalPipelineCache;

 protected:
#define OVERRIDING_BASE_CMDPROCESSOR
#include "../pm4_command_processor_declare.h"
#undef OVERRIDING_BASE_CMDPROCESSOR

 public:
  explicit MetalCommandProcessor(MetalGraphicsSystem* graphics_system,
                                 kernel::KernelState* kernel_state);
  ~MetalCommandProcessor();

  void TracePlaybackWillWriteMemory(uint32_t base_ptr,
                                    uint32_t length) override;
  void TracePlaybackWroteMemory(uint32_t base_ptr, uint32_t length) override;
  bool TracePlaybackCanSkipUnchangedWrite(uint32_t base_ptr,
                                          uint32_t length) override;
  void RestoreEdramSnapshot(const void* snapshot, size_t size_bytes) override;
  void InitializeTrace() override;
  bool DumpEdramSnapshotToFile(const std::filesystem::path& path) override;
  void ClearCaches() override;
  void InvalidateGpuMemory() override;
  void ClearReadbackBuffers() override;

  ui::metal::MetalProvider& GetMetalProvider() const;

  // Get the Metal device and command queue
  MTL::Device* GetMetalDevice() const { return device_; }
  // Whether guest pixel shaders can read their host render targets in raster
  // order: Metal framebuffer fetch, through spirv2air.
  bool SupportsHostRenderTargetFeedback() const;
  MTL::CommandQueue* GetMetalCommandQueue() const { return command_queue_; }
#if XE_PLATFORM_IOS
  // GPU Lab's hooks (ui/ios/gpu_lab). Installs a watcher of the draw passes
  // (null removes it). Only while there is none does the command processor
  // skip every observer call.
  void SetPassObserver(MetalPassObserver* observer) {
    pass_observer_ = observer;
  }
  bool SetPassObserverIfNone(MetalPassObserver* observer) {
    if (pass_observer_) {
      return false;
    }
    pass_observer_ = observer;
    return true;
  }
  // What makes the watcher of a title's frame swaps, from any thread; none
  // (the default) makes none, and the swaps then cost a test each.
  using SwapObserverFactory = std::unique_ptr<MetalSwapObserver> (*)(
      MetalCommandProcessor& command_processor, uint32_t title_id);
  static void SetSwapObserverFactory(SwapObserverFactory factory) {
    swap_observer_factory_.store(factory, std::memory_order_relaxed);
  }
#endif
  // The caller may encode into it, so the draws recorded so far are encoded
  // first.
  MTL::CommandBuffer* GetCurrentCommandBuffer() const {
    DrainEncodeQueue();
    return current_command_buffer_;
  }
  // Returns once the encode thread has encoded every recorded draw call. Due
  // before anything but render_enc_ calls the render encoder or encodes into
  // the command buffer.
  void DrainEncodeQueue() const {
    if (encode_queue_) {
      encode_queue_->Drain();
    }
  }
  DeferredResolveWrites& resolve_writes() { return resolve_writes_; }
  bool MayDeferResolve(MTL::CommandBuffer* cmd) const {
    return cmd && cmd == current_command_buffer_ && ResolveReadWatchActive();
  }
  bool HasActiveRenderEncoder() const {
    return current_render_encoder_ != nullptr;
  }
  // Whether to label per-frame command buffers and encoders. Only GPU captures
  // and the validation layer show them, and each costs a string and a driver
  // call.
  bool debug_labels() const { return debug_labels_; }
  // Ends the encoders the command processor keeps open on the command buffer if
  // it's the current one, so the caller can encode its own work after them.
  void EndEncodersForCommandBuffer(MTL::CommandBuffer* command_buffer) {
    if (command_buffer && command_buffer == current_command_buffer_) {
      EndRenderEncoder();
    }
  }
  // A compute encoder that resolves and texture loads share on the current
  // command buffer, so the compute work between two render passes takes one
  // encoder rather than one per resolve or load. EndRenderEncoder ends it, and
  // so must anything else encoding into the command buffer. Returns nullptr
  // for any other command buffer. Shared memory isn't hazard tracked, so a
  // user reporting an access that conflicts with an earlier one in the
  // encoder (hazards->Access returning true) adds a memory barrier.
  MTL::ComputeCommandEncoder* BeginSharedComputeEncoder(
      MTL::CommandBuffer* command_buffer,
      MetalBufferHazards::Encoder** hazards_out, MetalWork work);
  // Encoders for work outside the draw passes, which GPU Lab may time.
  MTL::ComputeCommandEncoder* NewComputeEncoder(
      MTL::CommandBuffer* command_buffer, MetalWork work,
      bool concurrent = false);
  MTL::BlitCommandEncoder* NewBlitEncoder(MTL::CommandBuffer* command_buffer,
                                          MetalWork work);
  MTL::RenderCommandEncoder* NewRenderEncoder(
      MTL::CommandBuffer* command_buffer, MTL::RenderPassDescriptor* descriptor,
      MetalWork work);
  MTL::CounterSampleBuffer* SampleWork(MetalWork work, uint32_t count,
                                       uint32_t& first) {
#if XE_PLATFORM_IOS
    if (pass_observer_) {
      return pass_observer_->SampleWork(work, count, &first);
    }
#endif
    return nullptr;
  }
  // Also encodes the shader-done fences written since the last pass ended, so
  // they stay ahead of the encoder the caller creates next.
  void EndSharedComputeEncoder();
  void EndSharedComputeEncoder(MTL::CommandBuffer* command_buffer) {
    if (command_buffer && (command_buffer == shared_compute_command_buffer_ ||
                           (shader_done_fences_outside_pass_ &&
                            command_buffer == current_command_buffer_))) {
      EndSharedComputeEncoder();
    }
  }
  uint32_t current_draw_index() const { return current_draw_index_; }
  // The size of the guest's last frame buffer.
  uint32_t last_swap_width() const { return last_swap_width_; }
  uint32_t last_swap_height() const { return last_swap_height_; }
  // The draws issued in the current frame, and how many there were when the
  // open render pass began.
  uint32_t frame_draw_index() const { return frame_draw_index_; }
  uint32_t render_encoder_frame_draw_index() const {
    return render_encoder_frame_draw_index_;
  }
  uint64_t GetCurrentSubmission() const;
  uint64_t GetCompletedSubmission() const override;
  // The frame being recorded, or the next one between frames.
  uint64_t GetCurrentFrame() const { return frame_current_; }
  uint64_t GetCompletedFrame() const { return frame_completed_; }
  bool TryWriteShaderDoneFence(uint32_t address, uint32_t value);
  // What a command buffer was created for, to attribute the per-frame count.
  // Submission kinds name what ended the previous one, since that is what
  // forced a new submission to be started.
  enum class CommandBufferKind : uint32_t {
    kSubmissionOther,
    kSubmissionCopyToDrawSync,
    kSubmissionZpdQuery,
    kSubmissionUniformsRollover,
    kSubmissionPrimaryBufferEnd,
    kSubmissionWait,
    kTextureUploadBatch,
    kTextureUploadPrivate,
    kTextureOther,
    kRenderTargetResolve,
    kRenderTargetDump,
    kRenderTargetOther,
    kSubmissionPassLimit,
    kSubmissionAfterDrain,
    kTessellationPrep,
    kCount,
  };
  // What the CPU waited for the GPU for, to attribute the per-frame wait time.
  enum class GpuWaitReason : uint32_t {
    kMemexport,
    kZpdQuery,
    kShaderDoneFence,
    kTracePlayback,
    kUniforms,
    kResolve,
    kTextureUpload,
    kScaledResolveCopy,
    kSnapshot,
    kDump,
    kResolveBeforeGuestRead,
    kCount,
  };

  MTL::CommandBuffer* EnsureCommandBuffer();
  // Creates a command buffer with GPU time accounting attached. Every command
  // buffer the backend commits outside the submission one has to come from
  // here, or its work is missing from gpu_busy_us_per_frame.
  MTL::CommandBuffer* CreateAccountedCommandBuffer(CommandBufferKind kind);
  // Commits a command buffer of its own whose results the CPU needs right
  // away, and waits for it, counting the wait as reason.
  void CommitAndAwait(MTL::CommandBuffer* command_buffer, GpuWaitReason reason);
  // For one released without ever being committed - its completion handler
  // will never run, so the accounting has to be released by hand.
  void DiscardAccountedCommandBuffer(MTL::CommandBuffer* command_buffer,
                                     CommandBufferKind kind);
  void EndRenderEncoder();
  // Encodes transfers held behind clear quads into the open pass, or runs
  // them standalone if they don't belong to it.
  bool EncodeHeldDrawPassTransfers();
  // Lets a pass kept open for resolves only take the next draw after drawing
  // the resolve clears left to its end into it (IssueDraw).
  bool TakeDrawsAfterResolveClears();
  // Memory exports are guest-visible writes, which a skipped draw or the
  // placeholder loses, a draw with a stand-in wait reason would be changed for
  // good by one, and a counted draw in strict mode needs the guest's exact
  // kills and alpha test: such draws wait for their own shaders and pipeline.
  // The fast query modes already answer with a guess and correct it later, so
  // their counted draws don't wait; a report a stand-in counted keeps its
  // guess (NoteZPDDrawInexact).
  bool ExactShadersRequired(bool memexport_used) const;
  // For the render target cache's depth clear retarget: the open pass's
  // encoder and descriptor if these are its depth and stencil attachments,
  // otherwise null. After drawing, the cache passes what it changed on the
  // encoder to InvalidateRenderEncoderStateAfterDrawPassTransfers.
  MTL::RenderCommandEncoder* GetRenderEncoderForDepthClear(
      MTL::Texture* depth_texture, MTL::Texture* stencil_texture,
      MTL::RenderPassDescriptor** pass_descriptor_out);
  void NoteDepthClearInRenderEncoder();
  // A transfer into an open guest encoder runs with the encode queue drained.
  // Keep the guest state cache in sync for draws that follow the transfer.
  void SetTransferRasterizerState(MTL::RenderCommandEncoder* encoder);
  void SetTransferDepthStencilState(MTL::RenderCommandEncoder* encoder,
                                    MTL::DepthStencilState* state);
  // Tile resolves write through tile buffer slot 1 at offset zero.
  void SetTileResolveDestination(MTL::Buffer* buffer);
  // Whether an occlusion report or a VIZ query counts the samples of the draw
  // being issued.
  bool IsDrawCountedByQuery() const;
  // Whether a VIZ query alone does.
  bool IsDrawCountedByVIZQuery() const;
  // The samples a depth clear drawn in place of the guest's
  // (DepthClearRetarget) passes, for the occlusion report measuring it.
  // in_open_pass: drawn in the guest's open pass, where the open host query
  // segment counts them already.
  void CountDepthClearSamples(uint64_t samples, bool in_open_pass);
  // The guest's open render pass, for a resolve that encodes a tile dispatch
  // into it: its descriptor, the area its tiles cover,
  // and the shared memory hazard tracking of its encoder, null when the buffer
  // is tracked by Metal. Null when no pass is open.
  MTL::RenderCommandEncoder* GetOpenRenderPass(
      MTL::RenderPassDescriptor*& descriptor_out, uint32_t& width_out,
      uint32_t& height_out, MetalBufferHazards::Encoder*& hazards_out) {
    if (!current_render_encoder_ || !current_render_pass_descriptor_) {
      return nullptr;
    }
    DrainEncodeQueue();
    descriptor_out = current_render_pass_descriptor_;
    width_out = render_encoder_width_;
    height_out = render_encoder_height_;
    hazards_out = render_encoder_shared_memory_hazards_.is_active()
                      ? &render_encoder_shared_memory_hazards_
                      : nullptr;
    return current_render_encoder_;
  }
  // Whether the open pass may stay open after a tile resolve, and the guest
  // memory such resolves wrote while it is open, which no later command of the
  // pass may read or write.
  // takes_draws_after: whether the pass may still take draws after the
  // resolve, rather than only further resolves.
  bool CanKeepRenderPassAfterTileResolve(bool takes_draws_after) const;
  void NoteTileResolveWrite(uint32_t start, uint32_t length);
  bool TileResolveWritesOverlap(uint32_t start, uint32_t length) const;
  // Whether the open render pass, if any, writes the guest memory range: from
  // its draws, its tile resolves or the resolves left to its end.
  bool OpenRenderPassWritesMemory(uint32_t start, uint32_t length) const;
  // A texture load inside the open pass, by a vertex function with
  // rasterization off writing a new image that later draws of the pass
  // sample. The descriptor of the pass, or null if there's none or it may not
  // read the guest memory range: the pass itself writes it.
  MTL::RenderPassDescriptor* GetRenderPassForLoad(uint32_t source_start,
                                                  uint32_t source_length) const;
  // Encodes the load's draw, a point per thread of a row of the grid, an
  // instance per row, in order with the guest's draws, and makes its writes
  // visible to the draws after it.
  void EncodeLoadInRenderPass(MTL::RenderPipelineState* pipeline,
                              MTL::Buffer* constants, size_t constants_offset,
                              MTL::Buffer* dest, MTL::Buffer* source,
                              size_t source_offset, uint32_t source_start,
                              uint32_t source_length, uint32_t threads_x,
                              uint32_t threads_y);
  // A pass kept open after a tile resolve that would have ended it takes
  // further resolves only: a draw, or anything else that would use the pass,
  // ends it first.
  void SetRenderEncoderResolveOnly() {
    render_encoder_resolve_only_ = current_render_encoder_ != nullptr;
  }
  bool RenderEncoderResolveOnly() const {
    return current_render_encoder_ && render_encoder_resolve_only_;
  }
  // Whether the open pass has memoryless stand-ins in place of its depth
  // target (SetDepthStencilStandIn), so it must end before anything reads or
  // clears the target. If so, the pass is remembered as needing the target.
  bool EndsRenderPassForDepth() {
    if (!current_render_encoder_ || !current_render_pass_depth_stand_in_) {
      return false;
    }
    render_pass_needs_depth_ = true;
    return true;
  }
  // The imageblock member type every tile dispatch of the open pass declares,
  // which Metal requires to be the same: 0 before the first one.
  uint32_t GetRenderEncoderTileMemberClass() const {
    return render_encoder_tile_member_class_;
  }
  void SetRenderEncoderTileMemberClass(uint32_t member_class) {
    render_encoder_tile_member_class_ = member_class;
  }
  // A tile dispatch replaced the render pipeline the guest's draws bound.
  void InvalidateRenderEncoderPipeline() {
    // Tile buffers belong to a separate stage.
    msl_bound_pipeline_state_ = nullptr;
  }
  void ResetRenderEncoderResourceUsage();
  void UseRenderEncoderResource(MTL::Resource* resource,
                                MTL::ResourceUsage usage);
  // Also remembers the texture, for RenderEncoderUsesAnyTexture.
  void UseRenderEncoderResource(MTL::Texture* texture,
                                MTL::ResourceUsage usage);
  // Whether the open pass used a view of the same texture as any of these.
  bool RenderEncoderUsesAnyTexture(
      std::span<MTL::Texture* const> textures) const;
  enum class RenderEncoderStage : uint32_t {
    kVertex,
    kFragment,
    kCount,
  };
  // Binds a buffer to a stage of the current render encoder unless it's already
  // bound there at this offset.
  void SetRenderEncoderBuffer(RenderEncoderStage stage, MTL::Buffer* buffer,
                              NS::UInteger offset, NS::UInteger index);
  void EnsureCommandBufferAutoreleasePool();
  void DrainCommandBufferAutoreleasePool();
  // Sub-allocates from a command-buffer scoped pool, recycled once the GPU is
  // done with it.
  // mapping_out and gpu_address_out, if given, receive the slice's CPU
  // pointer and GPU address, taken once per page rather than from the buffer.
  bool AcquireSpirvArgumentBufferSlice(uint32_t bytes, uint32_t alignment,
                                       MTL::Buffer** buffer_out,
                                       NS::UInteger* offset_out,
                                       bool gpu_written = false,
                                       uint8_t** mapping_out = nullptr,
                                       uint64_t* gpu_address_out = nullptr);
  MTL::Buffer* null_buffer() const { return null_buffer_; }
  // Changes whenever the resources declared on the render encoder are
  // forgotten (a new encoder, or none), so equal values across draws mean that
  // everything declared at the first is still declared at the second.
  uint64_t render_encoder_resource_epoch() const {
    return render_encoder_resource_epoch_;
  }
  MTL::SamplerState* null_sampler() const { return null_sampler_; }

  // Get current render pass descriptor (for render target binding)
  MTL::RenderPassDescriptor* GetCurrentRenderPassDescriptor();

  // Force issue a swap to push render target to presenter (for trace dumps)
  void ForceIssueSwap();
  bool HasSeenSwap() const { return saw_swap_; }
  // Commits the open submission, then blocks until every submission completes.
  void AwaitAllQueueOperationsCompletion();
  bool SupportsExtendedEdram() const override { return true; }
  void SetExtendedEdram(bool extended) override;
  void SetSceneInfo(const std::optional<SceneInfo>& scene) override;
  void SetFrameEffects(const FrameEffects& effects) override;
  // While the guest is held waiting for a shader rebuild, the compile threads
  // may use every core; off returns to the configured count once the extra
  // threads finish what they hold. Any thread.
  void SetCompileThreadBoost(bool boost);
  // Whether a boost may raise the pool past the configured count. The app turns
  // it off while the device is hot, as every core compiling heats it further.
  // Any thread.
  void SetCompileThreadBoostAllowed(bool allowed);
  // Blocks until every command buffer has completed and run its handlers, then
  // returns the GPU time (GPUEndTime - GPUStartTime) summed over all of them.
  uint64_t AwaitCompletedGpuTimeNs(uint64_t* command_buffers);
  void SetSwapDestSwap(uint32_t dest_base, bool swap);
  bool ConsumeSwapDestSwap(uint32_t dest_base, bool* swap_out);

 protected:
  bool SetupContext() override;
  void ShutdownContext() override;
  std::string MakeTitleStateSuffix() const override;
  void InitializeShaderStorage(
      const std::filesystem::path& cache_root, uint32_t title_id, bool blocking,
      std::function<void()> completion_callback = nullptr) override;

  // Flush pending GPU work before entering wait state.
  // This ensures Metal command buffers are submitted and completed before
  // the autorelease pool is drained, preventing hangs from deferred
  // deallocation.
  void PrepareForWait() override;
  void OnGuestWaitBegin() override;
  void OnGuestWaitEnd() override;
  void AwaitGpuWritesBeforeGuestRead() override;
  void AwaitGpuWritesTo(uint32_t physical_address, uint32_t length) override;
  uint64_t GetHeldGpuWritesSubmission() override;
  void SubmitBeforeShortMemoryPoll() override { PrepareForWait(); }
  void PollCompletedSubmission() override;

  // ZPD occlusion query backend overrides. Metal has no query pool object:
  // visibility counting is a render encoder mode writing into an offset of the
  // pass descriptor's visibility result buffer, so the buffer must be attached
  // before the encoder is created and a segment can't outlive its encoder.
  void EnsureQueryResources() override;
  void ShutdownQueryResources() override;
  bool IsQueryPoolReady() const override;
  bool CanOpenQuery() const override;
  QueryOpenResult OpenQuery(bool can_close_submission) override;
  bool CloseQuery(ReportHandle report_handle, const VIZQueryHandle& viz,
                  uint64_t& out_submission) override;
  void PumpQueryResolves() override;
  bool AwaitQueryResolve(ReportHandle report_handle,
                         uint64_t wait_for_submission) override;

  // Use base class WriteRegister - don't override with empty implementation!
  // The base class stores values in register_file_->values[] which we need.
  void OnPrimaryBufferEnd() override;
  void OnGammaRamp256EntryTableValueWritten() override;
  void OnGammaRampPWLValueWritten() override;

  void IssueSwap(uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
                 uint32_t frontbuffer_height) override;

  Shader* LoadShader(xenos::ShaderType shader_type,
                     const uint32_t* host_address,
                     uint32_t dword_count) override;
  // Hides CommandProcessor::LoadShaderAtAddress for IM_LOAD.
  Shader* LoadShaderAtAddress(xenos::ShaderType shader_type,
                              uint32_t guest_address, uint32_t dword_count);

  bool IssueDraw(xenos::PrimitiveType primitive_type, uint32_t index_count,
                 IndexBufferInfo* index_buffer_info,
                 bool major_mode_explicit) override;
  // Guest draw path (spirv2air / MSC). Resources go through the argument
  // buffer MetalArgumentBinder builds instead of Metal slots.
  bool IssueDraw(
      Shader* vertex_shader, Shader* pixel_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      bool primitive_polygonal, bool memexport_used, bool pure_memexport_draw,
      uint32_t normalized_color_mask, bool same_state,
      const RegisterFile& regs);
  // What the work on a draw's render targets, shaders, viewport and
  // fixed-function state follows from. While it stays the same from one draw to
  // the next, that work was done by the draw before.
  struct DrawStateKey {
    uint64_t state_register_changes;
    uint64_t render_encoder_state_changes;
    uint64_t ownership_changes;
    uint64_t frame;
    const Shader* vertex_shader;
    // Null if the draw doesn't need it.
    const Shader* pixel_shader;
    // VGT_DRAW_INITIATOR without the index count. The draw packets write it
    // past WriteRegister, so state_register_changes doesn't count it.
    uint32_t draw_initiator;
    Shader::HostVertexShaderType host_vertex_shader_type;
    xenos::PrimitiveType host_primitive_type;
    PrimitiveProcessor::ProcessedIndexBufferType index_buffer_type;
    // Strip merge rewrites them past WriteRegister too.
    uint32_t window_scissor_tl;
    uint32_t window_scissor_br;
    StripMerge::DrawRole strip_merge_role;
    bool operator==(const DrawStateKey& other) const;
  };
  // The last draw, for the next one of the same state (DrawStateKey).
  struct LastDraw {
    // Whether the draw changed nothing the key is made of.
    bool valid = false;
    DrawStateKey state_key = {};
    uint32_t normalized_color_mask = 0;
    reg::RB_DEPTHCONTROL normalized_depth_control = {};
    // Null if it was not drawn, or by a placeholder.
    MetalShader::MetalTranslation* vertex_translation = nullptr;
    MetalShader::MetalTranslation* pixel_translation = nullptr;
  };
  LastDraw last_draw_;
  DrawStateKey GetDrawStateKey(const Shader* vertex_shader,
                               const Shader* pixel_shader,
                               const PrimitiveProcessor::ProcessingResult&
                                   primitive_processing_result) const;
  bool IssueCopy() override;

  // StripMerge::Backend.
  const char* StripMergeBegin(const StripMerge::Layout& layout) override;
  bool StripMergeSeedCarry(const StripMerge::Layout& layout,
                           uint32_t band) override;
  void StripMergeDropCarry() override;
  bool StripMergeMemoryUnfinished(uint32_t address, uint32_t length) override {
    return UnfinishedGpuWriteSubmission(address, length) != 0;
  }
  bool StripMergeSaveMemory(uint32_t address, uint32_t length) override;
  void StripMergeRestoreMemory() override;
  void StripMergeFinishResolves() override { EndRenderEncoder(); }
  void StripMergeEnd(uint32_t band, bool carry,
                     uint32_t band_tile_rows) override;
  // Issues the draw once, or in each band of the merged render targets when
  // it addresses the strip's band (strip_merge_replicate_draw_). After
  // ApplyViewportAndScissor.
  void DrawStripMergeBands(const std::function<void()>& draw);
  void WriteRegister(uint32_t index, uint32_t value) override;
  void OnRegistersReplaced() override {
    ++state_register_changes_;
    ++float_constant_writes_;
    ++fetch_constant_changes_;
    msl_float_constants_dirty_vertex_ = true;
    msl_float_constants_dirty_pixel_ = true;
    msl_bool_loop_constants_dirty_ = true;
    msl_fetch_constants_dirty_ = true;
  }
  void WriteRegistersFromMem(uint32_t start_index, uint32_t* base,
                             uint32_t num_registers) override;
  void WriteRegisterRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                                  uint32_t num_registers) override;

  // How a range of register writes can be applied in bulk: all ordinary
  // registers, or wholly one shader constant class, which is dirtied once. A
  // range touching registers with side effects, or mixing a constant class
  // with anything else, is written one register at a time.
  enum class RegisterRangeClass {
    kPerRegister,
    kOrdinary,
    kFloatConstants,
    kFetchConstants,
    kBoolLoopConstants,
  };
  static RegisterRangeClass ClassifyRegisterRange(uint32_t start_index,
                                                  uint32_t num_registers);
  void WriteRegisterRangeFromMem(RegisterRangeClass range_class,
                                 uint32_t start_index, uint32_t* base,
                                 uint32_t num_registers);

 private:
  // Command buffer management
  void BeginCommandBuffer();
  // next_kind attributes the submission this forces to be started.
  void EndCommandBuffer(
      CommandBufferKind next_kind = CommandBufferKind::kSubmissionOther);
  // Reset per-render-encoder cached bindings/state. Safe to call when no
  // render encoder is active.
  void ResetMslRenderEncoderStateCache();
  // Drops the cached bindings and states the render target cache's transfer
  // draws overwrote while sharing the guest's render encoder.
  void InvalidateRenderEncoderStateAfterDrawPassTransfers(
      MetalRenderTargetCache::DrawPassTransferEncoderMutationMask mutations,
      bool clears_only = false);
  // Blocks until the given submission's command buffer has completed. The
  // submission must already be committed.
  void AwaitSubmissionCompletion(uint64_t submission);
  // Adds a wait that started at wait_start_ns to the frame's wait time.
  void NoteGpuWait(GpuWaitReason reason, int64_t wait_start_ns);
  void LogFrameGpuWaits();
  void AddGpuTimeHandler(MTL::CommandBuffer* command_buffer,
                         CommandBufferKind kind);
  // Counts a command buffer that didn't complete, logging the first of each
  // kind.
  void LogCommandBufferFailure(MTL::CommandBuffer* command_buffer,
                               MTL::CommandBufferStatus status,
                               CommandBufferKind kind);
  void WaitForPendingCompletionHandlers();
  void ProcessCompletedSubmissions();
  void ScheduleSpirvArgumentBufferRelease(MTL::CommandBuffer* command_buffer);

  // Fixed-function depth/stencil state (mirrors Vulkan/D3D12 dynamic state).
  void ApplyDepthStencilState(bool primitive_polygonal,
                              reg::RB_DEPTHCONTROL normalized_depth_control);
  void ApplyRasterizerState(bool primitive_polygonal);

  // Draw setup shared by both guest shader paths.

  // Makes the vertex fetch and memexport ranges the draw touches resident in
  // shared memory.
  bool RequestDrawSharedMemoryRanges(const Shader& vertex_shader,
                                     const RegisterFile& regs);
  // With the shared memory ordered by range, encodes the waits the draw needs
  // for its vertex buffers, guest index buffer and memexport ranges. Call with
  // the render encoder open, right before the draw.
  void OrderDrawSharedMemoryAccesses(
      const Shader* pixel_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      MTL::Buffer* index_buffer, uint64_t index_buffer_offset,
      uint64_t index_buffer_size, const RegisterFile& regs);
  void ComputeDrawViewportInfo(const RegisterFile& regs,
                               const Shader* pixel_shader,
                               reg::RB_DEPTHCONTROL normalized_depth_control,
                               draw_util::ViewportInfo& viewport_info_out);
  // The bottom of the current draw's scissor in pixels at the draw resolution
  // scale, 0 for a draw that rasterizes nothing.
  uint32_t GetDrawScissorBottom() const;
  // MetalRenderTargetCache::GetDrawVertexBottom of the current draw, worked
  // out once, UINT32_MAX for a draw drawn into strip bands.
  uint32_t GetDrawVertexBottom();
  void ApplyViewportAndScissor(const RegisterFile& regs,
                               const draw_util::ViewportInfo& viewport_info);
  // Splits the command buffer when the draw samples memory a pending resolve
  // wrote, then requests the textures the draw uses. Returns false when the
  // draw has to be skipped.
  bool CanDeferEmptyDrawEncoder();
  bool PrepareDrawTextures(uint32_t used_texture_mask,
                           const RegisterFile& regs);
  // Moves the version of each guest constant block whose registers or
  // used-constant layout changed since the last draw.
  void UpdateGuestConstantCaches(const Shader* vertex_shader,
                                 const Shader* pixel_shader,
                                 const RegisterFile& regs);
  // Writes size bytes of a stage's packed float constants: the constants the
  // shader uses, in register order, from the guest registers, zero padded.
  static void PackFloatConstants(const Shader* shader, const RegisterFile& regs,
                                 uint32_t regs_base, uint8_t* out,
                                 uint32_t size);
  // MetalArgumentBinder::ConstantBlock::fill for the float constant blocks:
  // context is one of float_constant_packing_.
  static void FillFloatConstants(const void* context, uint8_t* out,
                                 uint32_t size);
  struct FloatConstantPacking {
    MetalCommandProcessor* command_processor;
    // 0 vertex, 1 pixel.
    uint32_t stage;
  };
  FloatConstantPacking float_constant_packing_[2] = {{this, 0}, {this, 1}};
  // The shaders of the last UpdateGuestConstantCaches. While a stage's
  // constant version is unchanged, its packing is a function of the shader's
  // used-constant map, which is then unchanged too, and of registers in that
  // map, which are then unwritten.
  const Shader* float_constant_shaders_[2] = {};
  // Whether a stage's version was packed into msl_cached_float_constants_*
  // rather than left to FillFloatConstants (the vertex stage while the camera
  // is jittered, since the jitter is applied after packing).
  bool float_constants_in_cache_[2] = {};
  // What to feed the draw call: the host primitive type, and either an index
  // buffer or a plain vertex range.
  struct DrawIndexBuffer {
    MTL::PrimitiveType primitive_type = MTL::PrimitiveTypeTriangle;
    uint32_t index_count = 0;
    bool indexed = false;
    MTL::IndexType index_type = MTL::IndexTypeUInt16;
    MTL::Buffer* buffer = nullptr;
    uint64_t offset = 0;
  };
  bool ResolveDrawIndexBuffer(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      Shader::HostVertexShaderType host_vertex_shader_type, bool tessellated,
      DrawIndexBuffer& index_buffer_out);

  // Constants shared between the guest shader paths.
  static constexpr size_t kStageCount = 2;  // Vertex + pixel.
  static constexpr size_t kNullBufferSize = 4096;
  static constexpr size_t kCbvSizeBytes = 4096;
  static constexpr size_t kBoolLoopConstantsSize = (8 + 32) * sizeof(uint32_t);
  static constexpr size_t kFetchConstantsSize =
      xenos::kTextureFetchConstantCount * 6 * sizeof(uint32_t);

  struct SpirvArgumentBufferPage {
    MTL::Buffer* buffer = nullptr;
    // buffer->contents() and buffer->gpuAddress(), fixed for its lifetime.
    uint8_t* contents = nullptr;
    uint64_t gpu_address = 0;
    size_t bytes = 0;
    size_t offset = 0;
    bool gpu_written = false;

    ~SpirvArgumentBufferPage();
  };

  // Write the system constants that changed and return whether any did. The
  // first ones are those that may differ between draws of the same state (their
  // indices, textures and proven estimates), the last ones follow from the
  // registers counted by state_register_changes_.
  bool UpdateDrawSystemConstants(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      uint32_t used_texture_mask);
  bool UpdateTextureSystemConstants(uint32_t used_texture_mask);
  bool UpdateStateSystemConstants(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      bool primitive_polygonal, const draw_util::ViewportInfo& viewport_info,
      uint32_t normalized_color_mask);

  // Per-draw buffers prepared for native Metal drawPatches + spirv2air
  // TessellationEvaluation (buffer(6) control points and half-float factors).
  struct NativeTessellationDraw {
    uint32_t patch_count = 0;
    uint32_t cp_per_patch = 0;
    MTL::Buffer* cp_buffer = nullptr;
    NS::UInteger cp_offset = 0;
    MTL::Buffer* factor_buffer = nullptr;
    NS::UInteger factor_offset = 0;
  };
  struct TessPrepConstants {
    uint32_t count = 0;
    uint32_t mode_flags = 0;
    uint32_t index_offset = 0;
    uint32_t min_index = 0;
    uint32_t max_index = 0;
    uint32_t src_byte_offset = 0;
    float factor_min = 1.0f;
    float factor_max = 1.0f;
  };
  struct TessPrepDispatch {
    TessPrepConstants constants;
    MTL::Buffer* cp_buffer = nullptr;
    NS::UInteger cp_offset = 0;
    MTL::Buffer* src_buffer = nullptr;
    NS::UInteger src_offset = 0;
    MTL::Buffer* factor_buffer = nullptr;
    NS::UInteger factor_offset = 0;
    bool reads_shared_memory = false;
    uint32_t shared_memory_start = 0;
    uint32_t shared_memory_length = 0;
  };
  bool EnsureTessellationPrepPipeline();
  bool PrepareNativeTessellationDraw(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      const DrawIndexBuffer& draw_index_buffer, const RegisterFile& regs,
      NativeTessellationDraw& tess_out);
  void EncodeTessPrepDispatch(MTL::ComputeCommandEncoder* encoder,
                              const TessPrepDispatch& dispatch);
  void CommitTessPrepAhead();

  // Metal device and command queue (from provider)
  MTL::Device* device_ = nullptr;
  MTL::CommandQueue* command_queue_ = nullptr;
#if XE_PLATFORM_IOS
  void UpdateSwapObserver();
  MetalPassObserver* pass_observer_ = nullptr;
  static inline std::atomic<SwapObserverFactory> swap_observer_factory_{
      nullptr};
  std::unique_ptr<MetalSwapObserver> swap_observer_;
  uint32_t swap_observer_title_id_ = 0;
#endif
  MTL::SharedEvent* wait_shared_event_ = nullptr;
  uint64_t wait_shared_event_value_ = 0;

  // Render targets
  MTL::Texture* render_target_texture_ = nullptr;
  MTL::Texture* depth_stencil_texture_ = nullptr;
  MTL::RenderPassDescriptor* render_pass_descriptor_ = nullptr;
  uint32_t render_target_width_ = 1280;
  uint32_t render_target_height_ = 720;

  // Current command buffer and encoder
  MTL::CommandBuffer* current_command_buffer_ = nullptr;
  MTL::RenderCommandEncoder* current_render_encoder_ = nullptr;
  // The guest's draws call current_render_encoder_ through render_enc_, which
  // with metal_encode_thread records the calls for the encode thread.
  std::unique_ptr<MetalEncodeQueue> encode_queue_;
  MetalRenderEncoderProxy render_enc_;
  MetalBufferHazards::Encoder render_encoder_shared_memory_hazards_;
  // Vertex fetch ranges requested for the current draw, as [start, length].
  std::vector<std::pair<uint32_t, uint32_t>> draw_shared_memory_reads_;
  // Retained for the lifetime of current_render_encoder_. The render target
  // cache may rebuild and release its cached descriptor between draws.
  MTL::RenderPassDescriptor* current_render_pass_descriptor_ = nullptr;
  // Whether current_render_pass_descriptor_ has depth and stencil textures.
  // A descriptor's attachments are set only while it is built.
  bool current_render_pass_has_depth_ = false;
  bool current_render_pass_has_stencil_ = false;
  // Set while BeginCommandBuffer begins a pass again for a clear quad whose
  // first pass was dropped; that pass loads every attachment.
  bool clear_quad_pass_retry_ = false;
  // Whether the current render encoder's pass attaches memoryless stand-ins
  // for the depth target (SetDepthStencilStandIn).
  bool current_render_pass_depth_stand_in_ = false;
  // Whether passes, by their attachments and the shaders of the draw that
  // began them, needed the depth target when last drawn; a pass that didn't
  // may begin with stand-ins for it.
  std::unordered_map<uint64_t, bool> render_pass_depth_history_;
  // Of the draw beginning a pass, and of the current pass.
  uint64_t draw_pass_history_key_ = 0;
  uint64_t render_pass_history_key_ = 0;
  bool render_pass_needs_depth_ = false;
  // The clear depth and visibility buffer BeginCommandBuffer last set on a
  // pass descriptor; nothing else sets them on the descriptors it uses after
  // they're built, so an equal value needs no call.
  MTL::RenderPassDescriptor* pass_settings_descriptor_ = nullptr;
  uint64_t pass_settings_descriptor_builds_ = 0;
  bool pass_settings_clear_depth_valid_ = false;
  double pass_settings_clear_depth_ = 0.0;
  bool pass_settings_visibility_valid_ = false;
  MTL::Buffer* pass_settings_visibility_buffer_ = nullptr;
  // The attachment formats every pipeline of the current encoder must match,
  // read from current_render_pass_descriptor_ when the encoder is created.
  struct RenderPassPipelineFormats {
    MTL::PixelFormat color[4];
    MTL::PixelFormat depth;
    MTL::PixelFormat stencil;
    uint32_t sample_count;
  };
  RenderPassPipelineFormats current_render_pass_pipeline_formats_ = {};
  // The dimensions of the encoded pass, refreshed when creating its encoder.
  uint32_t render_encoder_width_ = 1;
  uint32_t render_encoder_height_ = 1;
  // The draw being issued is replicated into every strip-merged band, or
  // into the first band alone (StripMerge::first_strip_only_draw).
  bool strip_merge_replicate_draw_ = false;
  bool strip_merge_first_band_only_ = false;
  // StripMergeSaveMemory: the copies of the merged session, the first
  // strip_merge_save_count_ of them. The buffers are kept for the next one.
  struct StripMergeSave {
    NS::SharedPtr<MTL::Buffer> buffer;
    uint32_t address, length;
    // The last one with a copy to or from the buffer in the submission itself.
    uint64_t submission;
  };
  std::vector<StripMergeSave> strip_merge_saves_;
  size_t strip_merge_save_count_ = 0;

  friend class MetalSceneUpscale;
  MetalSceneUpscale scene_upscale_{*this};
  bool fxaa_skip_logged_ = false;
  // What the packed vertex constants have now.
  MetalSceneUpscale::DrawJitter packed_jitter_;
  // Whether the open pass covers less than its attachments (SetRenderPassArea).
  bool render_encoder_area_restricted_ = false;
  NS::AutoreleasePool* command_buffer_autorelease_pool_ = nullptr;
  // Whether the descriptor the current encoder was created from carried the
  // visibility result buffer, so a ZPD segment may be opened on it.
  bool render_encoder_has_zpd_visibility_ = false;
  // The command buffer shared_compute_encoder_ is open on, or nullptr.
  MTL::CommandBuffer* shared_compute_command_buffer_ = nullptr;
  MTL::ComputeCommandEncoder* shared_compute_encoder_ = nullptr;
  MetalBufferHazards::Encoder shared_compute_hazards_;
  bool debug_labels_ = false;

  // Tracks resources marked via useResource for the current render encoder
  // to avoid redundant driver calls across draws within the same encoder.
  // Every draw looks up each resource it reaches, so this is an open-addressed
  // table whose entries from earlier encoders are dropped by bumping the epoch.
  class EncoderResourceUsage {
   public:
    // The usage already declared for the resource on this encoder, which the
    // caller updates, or a new entry with no usage if it is not there yet.
    uint32_t& FindOrInsert(MTL::Resource* resource, bool& inserted) {
      if ((size_ + 1) * 2 > entries_.size()) {
        Grow();
      }
      Entry* entry = Find(resource);
      inserted = entry->epoch != epoch_;
      if (inserted) {
        entry->resource = resource;
        entry->usage = 0;
        entry->epoch = epoch_;
        ++size_;
      }
      return entry->usage;
    }
    // Whether the resource is already declared on this encoder.
    bool Contains(MTL::Resource* resource) {
      return Find(resource)->epoch == epoch_;
    }
    bool empty() const { return !size_; }
    void clear() {
      size_ = 0;
      if (++epoch_ == 0) {
        std::fill(entries_.begin(), entries_.end(), Entry());
        epoch_ = 1;
      }
    }

   private:
    struct Entry {
      MTL::Resource* resource = nullptr;
      uint32_t usage = 0;
      // 0 is never current.
      uint32_t epoch = 0;
    };
    Entry* Find(MTL::Resource* resource) {
      const size_t mask = entries_.size() - 1;
      size_t index = size_t((uint64_t(uintptr_t(resource)) *
                             UINT64_C(0x9E3779B97F4A7C15)) >>
                            32) &
                     mask;
      while (entries_[index].epoch == epoch_ &&
             entries_[index].resource != resource) {
        index = (index + 1) & mask;
      }
      return &entries_[index];
    }
    void Grow() {
      std::vector<Entry> old_entries(entries_.size() * 2);
      old_entries.swap(entries_);
      const uint32_t old_epoch = epoch_;
      epoch_ = 1;
      for (const Entry& old_entry : old_entries) {
        if (old_entry.epoch == old_epoch) {
          Entry* entry = Find(old_entry.resource);
          *entry = old_entry;
          entry->epoch = epoch_;
        }
      }
    }
    std::vector<Entry> entries_ = std::vector<Entry>(64);
    size_t size_ = 0;
    uint32_t epoch_ = 1;
  };
  EncoderResourceUsage render_encoder_resource_usage_;
  // Bumped whenever render_encoder_resource_usage_ is emptied.
  uint64_t render_encoder_resource_epoch_ = 0;
  // The textures among them.
  std::vector<MTL::Texture*> render_encoder_textures_;
  // Their root textures, filled in by RenderEncoderUsesAnyTexture.
  mutable std::vector<MTL::Texture*> render_encoder_texture_roots_;

  // Shared memory for Xbox 360 memory access
  DeferredResolveWrites resolve_writes_;
  std::unique_ptr<MetalSharedMemory> shared_memory_;
  std::unique_ptr<MetalPrimitiveProcessor> primitive_processor_;
  bool frame_open_ = false;
  uint64_t frame_current_ = 1;
  uint64_t frame_completed_ = 0;
  struct ClosedFrame {
    uint64_t frame;
    uint64_t last_submission;
  };
  // Closed frames not known to be completed yet, oldest first.
  std::deque<ClosedFrame> closed_frames_;

  bool saw_swap_ = false;
  uint32_t last_swap_ptr_ = 0;
  uint32_t last_swap_width_ = 0;
  uint32_t last_swap_height_ = 0;
  std::unordered_map<uint32_t, bool> swap_dest_swaps_by_base_;

 public:
  MetalSharedMemory* shared_memory() const { return shared_memory_.get(); }
  MetalRenderTargetCache* render_target_cache() const {
    return render_target_cache_.get();
  }
  MetalTextureCache* texture_cache() const { return texture_cache_.get(); }
  MetalFrameEffects* frame_effects() const {
    return scene_upscale_.frame_effects();
  }
  bool primitive_fragment_helpers_enabled() const;

 private:
  // Shader ucode disassembly buffer (used by AnalyzeUcode).
  StringBuffer ucode_disasm_buffer_;

  // Shader translation, pipeline compilation, and on-disk shader/pipeline
  // cache + archive.
  std::unique_ptr<MetalPipelineCache> pipeline_cache_;
  MetalArgumentBinder argument_binder_;
  MTL::ComputePipelineState* tess_prep_pipeline_ = nullptr;
  std::vector<TessPrepDispatch> tess_prep_ahead_;
  uint32_t max_tessellation_factor_ = 64;
  // Includes user clip planes and tessellation constants.
  SpirvShaderTranslator::SystemConstants spirv_system_constants_ = {};
  // What the texture constants in it were made from.
  uint32_t texture_constants_mask_ = 0;
  uint64_t texture_constants_fetch_changes_ = 0;
  uint64_t texture_constants_binding_updates_ = 0;

  struct DepthStencilStateKey {
    uint32_t depth_control;
    uint32_t stencil_ref_mask_front;
    uint32_t stencil_ref_mask_back;
    uint32_t polygonal_and_backface;
    bool operator==(const DepthStencilStateKey& other) const {
      return depth_control == other.depth_control &&
             stencil_ref_mask_front == other.stencil_ref_mask_front &&
             stencil_ref_mask_back == other.stencil_ref_mask_back &&
             polygonal_and_backface == other.polygonal_and_backface;
    }
    struct Hasher {
      size_t operator()(const DepthStencilStateKey& key) const {
        size_t h = size_t(key.depth_control);
        h ^= size_t(key.stencil_ref_mask_front) << 1;
        h ^= size_t(key.stencil_ref_mask_back) << 2;
        h ^= size_t(key.polygonal_and_backface) << 3;
        return h;
      }
    };
  };

  std::unordered_map<DepthStencilStateKey, MTL::DepthStencilState*,
                     DepthStencilStateKey::Hasher>
      depth_stencil_state_cache_;

  // Texture cache for guest texture uploads
  std::unique_ptr<MetalTextureCache> texture_cache_;

  // Render target cache for framebuffer management
  std::unique_ptr<MetalRenderTargetCache> render_target_cache_;

  // Null resources for unbound slots.
  MTL::Buffer* null_buffer_ = nullptr;
  MTL::Texture* null_texture_ = nullptr;
  MTL::SamplerState* null_sampler_ = nullptr;

  std::vector<std::shared_ptr<SpirvArgumentBufferPage>> spirv_argbuf_pool_;
  std::vector<std::shared_ptr<SpirvArgumentBufferPage>>
      command_buffer_spirv_argbuf_pages_;
  // Pages the tessellation prep dispatches write, apart from the constants:
  // Metal tracks a whole buffer, so a write in a constants page would order the
  // dispatch against every pass that reads any constants in it.
  std::vector<std::shared_ptr<SpirvArgumentBufferPage>> tess_prep_page_pool_;
  std::vector<std::shared_ptr<SpirvArgumentBufferPage>>
      command_buffer_tess_prep_pages_;
  std::unordered_map<MTL::CommandBuffer*,
                     std::vector<std::shared_ptr<SpirvArgumentBufferPage>>>
      pending_spirv_argbuf_releases_;
  std::mutex spirv_argbuf_mutex_;

  // System constants versioning for constant upload dedupe.
  uint64_t msl_system_constants_version_ = 1;
  // Packed vertex/pixel floats, bool/loop, and fetch upload revisions.
  std::array<uint64_t, 4> guest_constant_versions_{};
  // D3D12-style SPIRV constant cache state.
  std::array<uint64_t, 4> msl_current_float_constant_map_vertex_{};
  std::array<uint64_t, 4> msl_current_float_constant_map_pixel_{};
  // Counts the writes that may change what MetalPipelineCache picks for a draw,
  // which reuses its last lookup while no count moves: changed values of the
  // registers other than the float and fetch constants and the per-draw ones,
  // writes of float constants, whatever the value, and changed values of fetch
  // constants (vertex buffer addresses change from draw to draw, so the lookup
  // compares the parts of them it reads).
  uint64_t state_register_changes_ = 0;
  uint64_t float_constant_writes_ = 0;
  uint64_t fetch_constant_changes_ = 0;
  bool msl_float_constants_dirty_vertex_ = true;
  bool msl_float_constants_dirty_pixel_ = true;
  bool msl_bool_loop_constants_dirty_ = true;
  bool msl_fetch_constants_dirty_ = true;
  // Only while float_constants_in_cache_[0].
  std::array<uint8_t, kCbvSizeBytes> msl_cached_float_constants_vertex_{};
  // Counts the render encoders begun and whatever else than a draw changed the
  // state of the current one.
  uint64_t render_encoder_state_changes_ = 0;
  MTL::RenderPipelineState* msl_bound_pipeline_state_ = nullptr;
  bool msl_viewport_valid_ = false;
  MTL::Viewport msl_viewport_ = {};
  bool msl_scissor_valid_ = false;
  MTL::ScissorRect msl_scissor_ = {};
  bool msl_rasterizer_state_valid_ = false;
  MTL::CullMode msl_cull_mode_ = MTL::CullModeNone;
  MTL::Winding msl_winding_ = MTL::WindingClockwise;
  MTL::TriangleFillMode msl_fill_mode_ = MTL::TriangleFillModeFill;
  float msl_depth_bias_constant_ = 0.0f;
  float msl_depth_bias_slope_ = 0.0f;
  MTL::DepthClipMode msl_depth_clip_mode_ = MTL::DepthClipModeClip;
  MTL::DepthStencilState* msl_depth_stencil_state_ = nullptr;
  MTL::Buffer* tile_resolve_destination_ = nullptr;
  bool msl_stencil_reference_valid_ = false;
  uint32_t msl_stencil_reference_ = 0;
  // The buffers SetRenderEncoderBuffer bound to the low indices of each stage
  // of the current render encoder, where the Metal Shader Converter binding
  // model puts its descriptor heaps and argument buffers.
  struct RenderEncoderBuffer {
    MTL::Buffer* buffer = nullptr;
    NS::UInteger offset = 0;
    bool valid = false;
  };
  static constexpr size_t kRenderEncoderTrackedBufferCount = 4;
  std::array<std::array<RenderEncoderBuffer, kRenderEncoderTrackedBufferCount>,
             size_t(RenderEncoderStage::kCount)>
      render_encoder_buffers_{};

  // Fixed-function dynamic state cached per render encoder.
  float ff_blend_factor_[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  bool ff_blend_factor_valid_ = false;

  // The submission all the submissions up to which have finished, in whatever
  // order their completion handlers ran. Written under completion_mutex_.
  //
  // A submission that finished with an error counts as finished: no wait can
  // produce its output anymore, and the GPU no longer uses its resources. So
  // once every earlier submission is done too, its pooled buffers are
  // recycled, guest signals held behind it are released, and an access that
  // waited for its resolve or export output goes ahead and sees what guest
  // memory held before (as after kResolveFaultWaitBound). The failure is
  // logged by LogCommandBufferFailure and counted in failed_submissions_.
  std::atomic<uint64_t> completed_command_buffers_{0};
  // Finished submissions past completed_command_buffers_ + 1, under
  // completion_mutex_.
  std::vector<uint64_t> completed_out_of_order_;
  std::atomic<uint64_t> failed_submissions_{0};
  bool CanKeepPassForTraceRestore(uint32_t start, uint32_t length) const;
  // Guest fence values still queued for the end of the pass, which have no
  // hazard records yet.
  bool PendingFenceWritesOverlap(uint32_t start, uint32_t length) const;
  // Scratch for TracePlaybackWillWriteMemory.
  std::vector<MTL::CommandBuffer*> trace_restore_buffers_;
  std::atomic<uint32_t> pending_completion_handlers_{0};
  // Command buffers that finished with anything but Completed, and the kinds
  // already logged (bits 0-31: error codes, 32-63: other statuses), so each
  // kind is logged once and the rest only counted.
  std::atomic<uint64_t> failed_command_buffers_{0};
  std::atomic<uint64_t> logged_command_buffer_failures_{0};
  // Summed GPU busy time of the completed command buffers, from Metal's own
  // timestamps rather than the wall clock, so it isn't confounded by whatever
  // the CPU is doing. Published as a rolling per-frame mean by IssueSwap.
  std::atomic<uint64_t> completed_gpu_time_ns_{0};
  uint64_t gpu_time_window_start_ns_ = 0;
  uint32_t gpu_time_window_frames_ = 0;
  // Completed command buffers, published per frame beside the busy time - a
  // sum of per-command-buffer intervals is not readable without it.
  std::atomic<uint64_t> gpu_time_command_buffers_{0};
  uint64_t gpu_time_command_buffers_window_start_ = 0;
  // Created command buffers by kind, to attribute that per-frame count.
  static constexpr size_t kCommandBufferKindCount =
      size_t(CommandBufferKind::kCount);
  uint64_t command_buffer_kind_counts_[kCommandBufferKindCount] = {};
  uint64_t command_buffer_kind_window_start_[kCommandBufferKindCount] = {};
  CommandBufferKind next_submission_kind_ = CommandBufferKind::kSubmissionOther;
  // Time the CPU spent waiting for the GPU in the frame being recorded, and the
  // command buffers created in it, logged by IssueSwap with
  // metal_log_frame_gpu_waits.
  static constexpr size_t kGpuWaitReasonCount = size_t(GpuWaitReason::kCount);
  uint64_t frame_gpu_wait_ns_[kGpuWaitReasonCount] = {};
  uint32_t frame_gpu_wait_counts_[kGpuWaitReasonCount] = {};
  uint64_t command_buffer_kind_frame_start_[kCommandBufferKindCount] = {};
  int64_t frame_log_start_ns_ = 0;
  // The guest wait in progress: its start, and GpuTiming::wait_ticks then.
  uint64_t guest_wait_start_ = 0;
  uint64_t guest_wait_gpu_wait_start_ = 0;
  // Each render encoder is a tile store plus an attachment reload on a TBDR
  // GPU, so the count per frame is comparable against Vulkan's render passes.
  uint64_t render_passes_total_ = 0;
  uint64_t render_passes_window_start_ = 0;
  uint64_t submission_current_ = 0;
  uint64_t submission_completed_processed_ = 0;
  // A draw ends the command buffer once it holds this many render passes.
  // Apple's driver can pause a long command buffer partway through until the
  // GPU drains what it has already sent, leaving the GPU idle for about a
  // millisecond, so a frame split into a few command buffers keeps it busy.
  // On an iPad, splits at 32 and 48 passes still paused in the frames
  // measured, and 40 paused in none of them.
  static constexpr uint32_t kMaxRenderPassesPerCommandBuffer = 40;
  // Render passes ended in the current command buffer.
  uint32_t command_buffer_render_passes_ = 0;
  // The end of a primary buffer found a render pass open and left the commit
  // to the end of that pass, which a draw beginning another pass performs.
  // Any commit clears it.
  bool primary_end_commit_at_pass_end_ = false;
  // The draws of the frame that began render passes a guest sync point came
  // in, this frame and the last. A sync point submits the resolves recorded
  // so far, ending the open pass, so with any recorded before such a pass
  // begins, they are submitted then instead.
  std::vector<uint32_t> guest_sync_pass_draws_;
  std::vector<uint32_t> guest_sync_pass_draws_last_frame_;
  // The command processor waited, so the GPU may have run out of work: the
  // first render pass end afterwards that finds it with everything submitted
  // done commits what has been encoded since. A commit for anything but a
  // wait clears it.
  bool commit_after_drain_armed_ = false;
  uint64_t shader_done_fence_last_submission_ = 0;
  // The fences the current command buffer writes, as address and value, for the
  // CPU to write if the GPU doesn't.
  std::vector<std::pair<uint32_t, uint32_t>> command_buffer_fences_;
  // Those of the command buffers that haven't completed, oldest first.
  using SubmittedFences =
      std::pair<uint64_t, std::vector<std::pair<uint32_t, uint32_t>>>;
  void OnFencesCompleted(uint64_t id, bool succeeded);
  std::mutex submitted_fences_mutex_;
  std::deque<SubmittedFences> submitted_fences_;
  uint64_t last_submitted_fences_ = 0;
  // Between render passes, at a draw about to begin a new one: performs the
  // commits left to a pass end.
  void CommitBetweenRenderPasses();
  // Whether resolves the guest synced on at this draw last frame are pending.
  bool IsGuestSyncSubmissionDue() const;
  // Signaled by the submission completion handler so waits for a specific
  // submission don't have to poll.
  std::mutex completion_mutex_;
  std::condition_variable completion_cond_;

  // ZPD visibility query state. Metal has no query pool object; each physical
  // query segment gets one fresh 8-byte offset in the visibility buffer.
  struct MetalZPDResolve {
    uint64_t submission = 0;
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;
    uint32_t scale_area = 1;
    ReportHandle report_handle = kInvalidReportHandle;
    VIZQueryHandle viz;
  };
  struct MetalZPDActiveQuery {
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;
    size_t offset = 0;

    bool is_open() const { return index != UINT32_MAX; }
    void Reset() { *this = {}; }
  };
  std::unique_ptr<MetalZPDVisibilityPool> zpd_visibility_pool_;
  MetalZPDActiveQuery zpd_active_query_;
  std::deque<MetalZPDResolve> zpd_resolves_in_flight_;

  // Draw counter for ring-buffer descriptor heap allocation
  // Each draw uses a different region of the descriptor heap to avoid
  // overwriting previous draws' descriptors before GPU execution
  uint32_t current_draw_index_ = 0;
  uint32_t frame_draw_index_ = 0;
  uint32_t render_encoder_frame_draw_index_ = 0;
  // Resolve or memexport output written by the open submission.
  bool copy_resolve_writes_pending_ = false;
  // The last submission a resolve wrote guest RAM in, with zero-copy.
  uint64_t resolve_last_submission_ = 0;

  // Host viewport of the previous draw, reused while the inputs it was derived
  // from stay the same.
  draw_util::GetViewportInfoArgs previous_viewport_info_args_{};
  draw_util::ViewportInfo previous_viewport_info_{};

  // Memexport tracking for shared memory invalidation.
  std::vector<draw_util::MemExportRange> memexport_ranges_;
  // Whether coherency requests await memexport_ranges_' output.
  bool memexport_ranges_awaited_ = false;
  // Export output lands in guest RAM through the shared buffer, so nothing is
  // ever staged for readback.
  void FlushMemexportStagingReadback() {}
  void AwaitMemexportSubmission(uint64_t submission);
  // With zero-copy, export output is in guest RAM as soon as its submission
  // completes, so a fence can be held back until then instead of waiting.
  bool CanHoldSignalsForMemexport() const {
    return shared_memory_->is_zero_copy();
  }
  void EndSubmissionForMemexport() {
    EndCommandBuffer(CommandBufferKind::kSubmissionWait);
  }
  // Memexports not yet separated from later GPU consumers by a pass boundary.
  std::vector<draw_util::MemExportRange> render_encoder_memexport_ranges_;
  // Guest memory written by tile resolves kept in the open pass: another tile
  // may run its dispatch after any later draw of the pass, so a draw reading or
  // exporting there ends the pass first.
  std::vector<draw_util::MemExportRange> render_encoder_tile_resolve_ranges_;
  // Guest indices drawn in the open pass, for the tile resolve pass budget.
  uint64_t render_encoder_index_count_ = 0;
  uint32_t render_encoder_tile_member_class_ = 0;
  // The open pass takes further resolves only (SetRenderEncoderResolveOnly).
  bool render_encoder_resolve_only_ = false;
  // The current draw's window offset put into the EDRAM bases
  // (RenderTargetCache::GetWindowOffsetTiles), 0 if it's in the viewport and
  // scissor.
  int32_t draw_window_offset_tiles_ = 0;
  // The current draw's vertex shader and GetDrawVertexBottom, if known yet.
  const Shader* draw_vertex_shader_ = nullptr;
  std::optional<uint32_t> draw_vertex_bottom_;
  // Why the current draw may not use an async stand-in
  // (RenderTargetCache::GetPipelineStandInWaitReason), or null.
  const char* draw_stand_in_wait_reason_ = nullptr;
  // The current draw writes depth or stencil where its pixel shader decides,
  // so nothing may stand in for it, and it is skipped rather than awaited
  // while its pipeline builds (metal_stand_in_skip_depth_stencil_draws).
  bool draw_skip_until_ready_ = false;
  // Runs the resolve work left to the end of the pass that has just ended.
  void FlushPostPassResolves();
  // Whether every draw in the current render encoder was a pure vertex
  // memexport draw, so a later one in the chain may use a barrier instead of
  // ending the pass.
  bool render_encoder_memexport_draws_are_pure_ = true;
  // memexport_ranges_, narrowed for a pure memexport draw to what its vertex
  // indices can reach.
  std::vector<draw_util::MemExportRange> memexport_ordering_ranges_;
  // How many of the draw's vertices in a row can run in any order, below its
  // vertex count when a pure memexport draw writes over its own source.
  uint32_t memexport_unordered_vertices_ = UINT32_MAX;
  // What the pure memexport draws of the current render encoder can fetch,
  // narrowed like their exports (start, end). Their whole fetch ranges go to
  // the hazard tracker as coarse reads.
  std::vector<std::pair<uint32_t, uint32_t>> render_encoder_narrowed_reads_;
  // The narrowed fetches of the draw being issued, if draw_reads_narrowed_.
  std::vector<std::pair<uint32_t, uint32_t>> draw_narrowed_reads_;
  bool draw_reads_narrowed_ = false;
  // Whether a pixel shader of the current render encoder fetches vertices, so
  // not every earlier read of the pass is done in the vertex stage.
  bool render_encoder_pixel_stage_fetches_ = false;
  // Fills memexport_ranges_ and memexport_ordering_ranges_, both empty before,
  // and what depends on them. With the vertex indices of a pure memexport draw,
  // the latter are narrowed to them.
  void GatherMemexportRanges(const Shader& vertex_shader,
                             const Shader* pixel_shader,
                             const draw_util::VertexIndexRange* vertex_indices);
  // Whether the draw's exports overlap what earlier draws of the pass read.
  bool DrawExportsOverlapPassReads() const;
  // Whether the draw's shared memory reads or exports overlap writes not yet
  // ordered before it.
  bool DrawOverlapsPendingWrites(
      const std::vector<draw_util::MemExportRange>& pending_writes,
      const Shader& vertex_shader, const Shader* pixel_shader,
      const IndexBufferInfo* index_buffer_info,
      const draw_util::VertexIndexRange* vertex_indices) const;
  // Shader-done fence writes made while a render pass was open, encoded in
  // order when it ends, and those made with no pass open
  // (shader_done_fences_outside_pass_), encoded in one copy before the next
  // encoder on the command buffer or its commit
  // (EndSharedComputeEncoder, which every encoder site calls first, directly or
  // through EndRenderEncoder or BeginSharedComputeEncoder), so they keep their
  // place in the GPU's order.
  std::vector<draw_util::MemExportRange> pending_shader_done_fence_ranges_;
  std::vector<uint32_t> pending_shader_done_fence_values_;
  bool shader_done_fences_outside_pass_ = false;
  void EncodeDeferredShaderDoneFences();
  // Page tracking so a fence the guest reads can await export output. The
  // fragment's host/device routing half is unused - Metal has one buffer.
#include "../command_processor_memexport.inc"
  void NoteMemexportRangesWritten();

  // Resolve read watch (command_processor_resolve_readwatch.inc), with
  // zero-copy only. A zero-copy resolve writes guest RAM itself, so a CPU
  // access of its output only has to wait for its submission to complete;
  // nothing is copied.
  bool EndResolveSubmission();
  uint64_t GetResolveSubmittedThrough() const {
    return resolve_submitted_through_.load(std::memory_order_acquire);
  }
  // Waits, from the faulting thread and bounded, for the submission of the
  // resolve owning the ranges. Called under resolve_read_mutex_.
  bool FaultCopyResolveToGuestRam(
      const std::vector<std::pair<uint32_t, uint32_t>>& ranges);
  // Export output is in guest RAM already (one buffer), so nothing is staged
  // or copied for it.
  bool EnsureMemexportRangeInDeviceBuffer(uint32_t base, uint32_t size) {
    return false;
  }
  void DropStagedMemexportOutput(uint32_t address, uint32_t length) {}
  // The state of the watched owner of a page, from any thread: 0 none, 1 not
  // submitted, 2 submitted, 3 complete. note_read: a read, which asks for the
  // submission of an owner not submitted yet.
  int ResolveOwnerStateAt(uint32_t physical_address, bool note_read);
  // Read-ahead submits on demand: set by a read
  // fault that found its resolve not submitted, taken by the command processor
  // thread at its next draw or resolve.
  std::atomic<bool> resolve_submit_wanted_{false};
  void SubmitWantedResolve();
  // Adaptive early submit, where the fence and lazy read submit rules leave a
  // watched resolve in the open command buffer until the next guest sync
  // point. A CPU access of the output waits for the whole command buffer the
  // resolve is in, and for the GPU to have been given it, so for a
  // destination whose accesses wait the resolve is submitted as soon as it is
  // recorded, and while such a destination is in use, at shader-done fences
  // where the GPU would otherwise run dry. Only when command buffers are
  // committed changes, never what they hold or their order.
  //
  // A destination holds a credit of early submits. An access that waited for
  // a lazy submission buys one per kAdaptiveSubmitCostNs it waited; one that
  // arrived before the submission buys kAdaptiveUnsubmittedCredit. An early
  // submit whose access would have waited for a lazy one (it waited anyway,
  // or came before the guest sync point that would have submitted, or before
  // that point plus the command buffer's GPU time) tops the credit up to
  // kAdaptiveUsedCredit; any other costs one, and at zero the destination is
  // lazy again. The test is the same in both states, so a destination cannot
  // flip on its own early submits.
  struct AdaptiveDestination {
    // The submission ended early for its last resolve, until judged.
    uint64_t early_submission = 0;
    uint32_t credit = 0;
  };
  static constexpr uint64_t kAdaptiveMinWaitNs = 200 * 1000;
  static constexpr uint64_t kAdaptiveSubmitCostNs = 500 * 1000;
  static constexpr uint32_t kAdaptiveMaxCredit = 64;
  static constexpr uint32_t kAdaptiveUsedCredit = 16;
  static constexpr uint32_t kAdaptiveUnsubmittedCredit = 8;
  static constexpr size_t kMaxAdaptiveDestinations = 1024;
  // By resolve key, early destinations only. Under resolve_read_mutex_.
  std::unordered_map<uint64_t, AdaptiveDestination> adaptive_destinations_;
  // Under resolve_read_mutex_.
  void AdaptivePromote(uint64_t resolve_key, uint32_t credit);
  // Under resolve_read_mutex_, from the access that waits for (or finds
  // complete) the submission of the owner's resolve. waited_ns: 0 when it
  // found it complete.
  void AdaptiveNoteAccess(uint64_t resolve_key, uint64_t owner_submission,
                          bool waited, uint64_t waited_ns);
  // Command processor thread, once a watched resolve is recorded: whether to
  // submit it now.
  bool AdaptiveResolveSubmitsEarly(uint64_t resolve_key);
  // By submission & (kAdaptiveRingSize - 1), each valid while its id matches:
  // when the first guest sync point after an early submit was parsed, and the
  // GPU time of a completed command buffer. Written by the command processor
  // thread and completion handlers, read by faulting threads.
  static constexpr size_t kAdaptiveRingSize = 64;
  std::atomic<uint64_t> adaptive_sync_submission_[kAdaptiveRingSize] = {};
  std::atomic<uint64_t> adaptive_sync_ns_[kAdaptiveRingSize] = {};
  std::atomic<uint64_t> adaptive_gpu_submission_[kAdaptiveRingSize] = {};
  std::atomic<uint64_t> adaptive_gpu_ns_[kAdaptiveRingSize] = {};
  // Early submissions no guest sync point has followed yet. Command processor
  // thread, as is the rest.
  std::vector<uint64_t> adaptive_awaiting_sync_;
  void OnResolveGuestSync() override;
  // The resolve frame an early destination was last resolved in.
  uint32_t adaptive_early_frame_ = UINT32_MAX;
  // Fence submits: a saturating counter of whether the GPU had finished
  // everything submitted before the command buffer a fence was in by the time
  // that command buffer would have been submitted anyway (so an early submit
  // gave it work sooner). Counted the same whether or not the submit is made.
  static constexpr uint32_t kAdaptiveFenceScoreMax = 15;
  static constexpr uint32_t kAdaptiveFenceScoreSubmit = 8;
  uint32_t adaptive_fence_score_ = kAdaptiveFenceScoreSubmit;
  struct AdaptiveFenceTest {
    // Judged when this submission ends.
    uint64_t submission;
    // The last submission before the command buffer the fence was in.
    uint64_t prior_submission;
    bool submitted;
  };
  std::vector<AdaptiveFenceTest> adaptive_fence_tests_;
  void SubmitResolvesAtGpuFence() override;
  void AdaptiveJudgeFenceTests();
  // GPU output under the read watch that may not have completed: guest
  // signals aren't held behind it, and the command processor thread's own
  // accesses of guest memory aren't watched, so those wait for it
  // (AwaitGpuWritesTo). The last submission holding such output and the pages
  // it may be in, cleared once that submission has completed. Command
  // processor thread only.
  uint64_t watched_gpu_writes_last_submission_ = 0;
  uint32_t watched_gpu_writes_page_min_ = UINT32_MAX;
  uint32_t watched_gpu_writes_page_max_ = 0;
  void NoteWatchedGpuWrite(uint32_t address, uint32_t length);
  // The latest submission not yet complete that wrote watched output into the
  // range, or 0.
  uint64_t UnfinishedGpuWriteSubmission(uint32_t address, uint32_t length);
  // Awaited export output under the resolve read watch: the ranges export
  // draws of the open command buffer wrote, which FlushMemexportWatchRanges
  // makes owners of their pages and arms before the command buffer is
  // committed, or before the owners are looked up. Command processor thread
  // only.
  std::vector<std::pair<uint32_t, uint32_t>> memexport_watch_pending_;
  void FlushMemexportWatchRanges();
  // Guest pages (4 KB) holding watched export output, for attributing faults
  // (any thread). Stale bits only miscount.
  std::array<std::atomic<uint64_t>, (SharedMemory::kBufferSize >> 12) / 64>
      memexport_watch_page_bits_{};
  bool memexport_watch_any_pages_ = false;
  bool IsMemexportWatchPage(uint32_t physical_address) const {
    uint32_t page = (physical_address & 0x1FFFFFFF) >> 12;
    return (memexport_watch_page_bits_[page >> 6].load(
                std::memory_order_relaxed) >>
            (page & 63)) &
           1;
  }
  // Faults on those pages and the waits they made this frame. Past either
  // bound in a frame, export output is awaited as without the watch for
  // kMemexportWatchHoldoffFrames. Chosen, not measured.
  std::atomic<uint32_t> memexport_watch_frame_faults_{0};
  std::atomic<uint32_t> memexport_watch_frame_waits_{0};
  static constexpr uint32_t kMemexportWatchMaxFrameFaults = 512;
  static constexpr uint32_t kMemexportWatchMaxFrameWaits = 16;
  static constexpr uint32_t kMemexportWatchHoldoffFrames = 600;
  uint32_t memexport_watch_holdoff_frames_ = 0;
  void EndMemexportWatchFrame();
  // Whether a resolve recorded now is guarded by a read watch.
  bool ResolveReadWatchActive() const;
  // The last submission handed to the GPU, for other threads.
  std::atomic<uint64_t> resolve_submitted_through_{0};
  // The last submission with zero-copy resolve output that no read watch
  // guards, so guest signals are held behind it as before.
  uint64_t resolve_unwatched_last_submission_ = 0;
  // A fault waits this long at most for a submission to complete; then the
  // access goes ahead with what guest RAM holds.
  static constexpr auto kResolveFaultWaitBound = std::chrono::milliseconds(250);
  // Bound hits after which no further resolve is watched and guest signals are
  // held behind resolve output again, for the rest of the run.
  static constexpr uint32_t kResolveFaultMaxBoundHits = 3;
  std::atomic<uint32_t> resolve_fault_bound_hits_{0};
  std::atomic<bool> resolve_read_watch_disabled_{false};
#include "../command_processor_resolve_readwatch.inc"
  // Routes a read-watch access to MarkResolvePagesRead,
  // PrepareResolvePagesForWrite or, after waiting like a write, to
  // DiscardResolvePages.
  static void ResolveReadCallbackThunk(void* context, uint32_t physical_address,
                                       uint32_t length,
                                       Memory::PhysicalAccess access);

  bool gamma_ramp_256_entry_table_up_to_date_ = false;
  bool gamma_ramp_pwl_up_to_date_ = false;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_COMMAND_PROCESSOR_H_
