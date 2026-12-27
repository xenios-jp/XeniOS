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
#include <set>
#include <span>
#include <string>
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
#include "xenia/gpu/metal/metal_pass_observer.h"
#include "xenia/gpu/metal/metal_primitive_processor.h"
#include "xenia/gpu/metal/metal_render_encoder_proxy.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/metal/metal_scene_upscale.h"
#include "xenia/gpu/metal/metal_shader.h"
#include "xenia/gpu/metal/metal_shared_memory.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/metal/metal_zpd_visibility_pool.h"
#include "xenia/gpu/spirv_shader_translator.h"
#include "xenia/ui/metal/metal_api.h"
#include "xenia/ui/metal/metal_provider.h"

namespace xe {
namespace gpu {
namespace metal {

class MetalGraphicsSystem;
class MetalPipelineCache;

class MetalCommandProcessor : public CommandProcessor,
                              public StripMerge::Backend {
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
  void InvalidateGpuMemory() override;

  ui::metal::MetalProvider& GetMetalProvider() const;

  MTL::Device* GetMetalDevice() const { return device_; }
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
  // Returns once the encode thread has encoded every recorded draw call. Due
  // before anything but render_enc_ calls the render encoder or encodes into
  // the command buffer.
  void DrainEncodeQueue() { render_enc_.queue().Drain(); }
  DeferredResolveWrites& resolve_writes() { return resolve_writes_; }
  // Whether a resolve recorded now is guarded by a read watch.
  bool ResolveReadWatchActive() const;
  bool HasActiveRenderEncoder() const {
    return current_render_encoder_ != nullptr;
  }
  // A compute encoder that resolves and texture loads share on the current
  // command buffer, so the compute work between two render passes takes one
  // encoder rather than one per resolve or load. Any other encoder on the
  // command buffer ends it. Shared memory isn't hazard tracked, so a user
  // reporting an access that conflicts with an earlier one in the encoder
  // (hazards->Access returning true) adds a memory barrier.
  MTL::ComputeCommandEncoder* BeginSharedComputeEncoder(
      MetalBufferHazards::Encoder** hazards_out, MetalWork work);
  // Encoders for work outside the draw passes, which GPU Lab may time. On the
  // current command buffer, they end the pass or the shared compute encoder.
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
  // What a command buffer was created for, reported if it fails.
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
  };

  MTL::CommandBuffer* EnsureCommandBuffer();
  // Creates a command buffer with GPU time accounting attached. Every command
  // buffer the backend commits outside the submission one has to come from
  // here, or its work is missing from AwaitCompletedGpuTimeNs.
  // submission: of the one that is its command buffer.
  MTL::CommandBuffer* CreateAccountedCommandBuffer(CommandBufferKind kind,
                                                   uint64_t submission = 0);
  // Commits a command buffer of its own whose results the CPU needs right
  // away, and waits for it.
  void CommitAndAwait(MTL::CommandBuffer* command_buffer);
  // For one released without ever being committed - its completion handler
  // will never run, so the accounting has to be released by hand.
  void DiscardAccountedCommandBuffer(MTL::CommandBuffer* command_buffer);
  void EndRenderEncoder();
  // Draws what waits for the attachments of the open pass into it
  // (MetalRenderTargetCache::PreparePassHead), ahead of a draw or a resolve.
  void EncodePassHead(bool draw_as_translated);
  // Memory exports are guest-visible writes, which a skipped draw or the
  // placeholder loses, a draw with a stand-in wait reason would be changed for
  // good by one, and a counted draw in strict mode needs the guest's exact
  // kills and alpha test: such draws wait for their own shaders and pipeline.
  // The fast query modes already answer with a guess and correct it later, so
  // their counted draws don't wait; a report a stand-in counted keeps its
  // guess (NoteZPDDrawInexact).
  bool ExactShadersRequired(bool memexport_used) const;
  // Whether an occlusion report or a VIZ query counts the samples of the draw
  // being issued.
  bool IsDrawCountedByQuery() const;
  // Whether a VIZ query alone does.
  bool IsDrawCountedByVIZQuery() const;
  // The samples a depth clear done in place of the guest's
  // (DepthClearRetarget) passes, for the occlusion report measuring it.
  void CountDepthClearSamples(uint64_t samples);
  // The encoder of the guest's open pass, for a resolve that encodes a tile
  // dispatch into it, and its shared memory hazard tracking. Null when no pass
  // is open.
  MTL::RenderCommandEncoder* GetOpenRenderPass(
      MetalBufferHazards::Encoder*& hazards_out) {
    if (!current_render_encoder_) {
      return nullptr;
    }
    DrainEncodeQueue();
    hazards_out = &render_encoder_shared_memory_hazards_;
    return current_render_encoder_;
  }
  // Whether what is encoded into the open command buffer so far writes any of
  // the range in the shared memory.
  bool OpenCommandBufferWritesMemory(uint32_t start, uint32_t length) const;
  // Whether the open render pass, if any, writes the guest memory range: from
  // its draws, its tile resolves or the resolves left to its end.
  bool OpenRenderPassWritesMemory(uint32_t start, uint32_t length) const;
  // A texture load inside the open pass, by a vertex function with
  // rasterization off writing a new image that later draws of the pass
  // sample. The formats of the pass, or null if there's none or it may not
  // read the guest memory range: the pass itself writes it.
  const MetalRenderTargetCache::PassFormats* GetRenderPassFormatsForLoad(
      uint32_t source_start, uint32_t source_length) const;
  // Encodes the load's draw, a point per thread of a row of the grid, an
  // instance per row, in order with the guest's draws, and makes its writes
  // visible to the draws after it.
  void EncodeLoadInRenderPass(MTL::RenderPipelineState* pipeline,
                              MTL::Buffer* constants, size_t constants_offset,
                              MTL::Buffer* dest, MTL::Buffer* source,
                              size_t source_offset, uint32_t source_start,
                              uint32_t source_length, uint32_t threads_x,
                              uint32_t threads_y);
  // A tile dispatch replaced the render pipeline the guest's draws bound.
  void InvalidateRenderEncoderPipeline() {
    // Tile buffers belong to a separate stage.
    render_enc_.state().pipeline.reset();
  }
  // Only the stages that use it wait for what earlier passes write to it.
  // Returns whether the encoder had not used it before.
  bool UseRenderEncoderResource(MTL::Resource* resource,
                                MTL::ResourceUsage usage,
                                MTL::RenderStages stages);
  // Also remembers the texture, for RenderEncoderUsesAnyTexture.
  void UseRenderEncoderResource(MTL::Texture* texture, MTL::ResourceUsage usage,
                                MTL::RenderStages stages);
  // Whether the open pass used a view of the same texture as any of these.
  bool RenderEncoderUsesAnyTexture(
      std::span<MTL::Texture* const> textures) const;
  // The open pass's encoder, for the draw being issued.
  MetalRenderEncoderProxy& render_encoder() { return render_enc_; }
  void EnsureCommandBufferAutoreleasePool();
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
  // Changes whenever the resources declared on the render encoder are
  // forgotten (a new encoder, or none), so equal values across draws mean that
  // everything declared at the first is still declared at the second.
  uint64_t render_encoder_resource_epoch() const {
    return render_encoder_resource_epoch_;
  }
  uint64_t null_sampler_id() const { return null_sampler_.id(); }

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
  void OnGammaRamp256EntryTableValueWritten() override {
    gamma_ramp_up_to_date_ = false;
  }
  void OnGammaRampPWLValueWritten() override { gamma_ramp_up_to_date_ = false; }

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
    bool operator==(const DrawStateKey&) const = default;
  };
  // The last draw, for the next one of the same state (DrawStateKey).
  struct LastDraw {
    DrawStateKey state_key = {};
    uint32_t normalized_color_mask = 0;
    reg::RB_DEPTHCONTROL normalized_depth_control = {};
    MetalShader::MetalTranslation* vertex_translation = nullptr;
    MetalShader::MetalTranslation* pixel_translation = nullptr;
    // Whether the next draw may go by it.
    bool valid = false;
  };
  LastDraw last_draw_;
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
  void StripMergeFinishResolves() override;
  void StripMergeEnd(uint32_t band, bool carry) override;
  // Issues the draw once, or in each band of the merged render targets when
  // it addresses the strip's band (StripMerge::DrawPlan::band_count). After
  // ApplyViewportAndScissor.
  template <typename Draw>
  void DrawStripMergeBands(const Draw& draw);
  void WriteRegister(uint32_t index, uint32_t value) override;
  void OnRegistersReplaced() override {
    ++state_register_changes_;
    ++bool_loop_constant_changes_;
    ++fetch_constant_changes_;
    ++float_constant_changes_[0];
    ++float_constant_changes_[1];
  }
  void WriteRegistersFromMem(uint32_t start_index, uint32_t* base,
                             uint32_t num_registers) override;
  void WriteRegisterRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                                  uint32_t num_registers) override;

  // Whether a range of register writes can be applied in bulk: all ordinary
  // registers, or wholly one shader constant class, which is dirtied once. A
  // range touching registers with side effects, or mixing a constant class
  // with anything else, is written one register at a time.
  static bool IsRegisterRangeUniform(uint32_t start_index,
                                     uint32_t num_registers);
  void WriteRegisterRangeFromMem(uint32_t start_index, uint32_t* base,
                                 uint32_t num_registers);
  void NoteRegistersChanged(uint32_t start_index, uint32_t num_registers);

 private:
  // Command buffer management
  // Begins the guest's pass for the current draw, once nothing else can keep it
  // from being drawn (MetalRenderTargetCache::BeginPass).
  bool BeginRenderPass(uint64_t draw_key, bool draw_as_translated);
  // Ahead of a new encoder on the command buffer.
  void EndEncodersOn(MTL::CommandBuffer* command_buffer);
  // next_kind attributes the submission this forces to be started.
  void EndCommandBuffer(
      CommandBufferKind next_kind = CommandBufferKind::kSubmissionOther);
  // Reset per-render-encoder cached bindings/state. Safe to call when no
  // render encoder is active.
  void ResetMslRenderEncoderStateCache();
  // Blocks until the given submission's command buffer has completed, after
  // committing it if it's the open one.
  void AwaitSubmissionCompletion(uint64_t submission);
  // Of every accounted command buffer, on a thread of Metal's.
  void OnCommandBufferCompleted(MTL::CommandBuffer* command_buffer,
                                CommandBufferKind kind);
  void OnSubmissionCompleted(MTL::CommandBuffer* command_buffer,
                             uint64_t submission);
  // Counts a command buffer that didn't complete, logging the first of each
  // kind.
  void LogCommandBufferFailure(MTL::CommandBuffer* command_buffer,
                               MTL::CommandBufferStatus status,
                               CommandBufferKind kind);
  void WaitForPendingCompletionHandlers();
  void ProcessCompletedSubmissions();

  // Fixed-function depth/stencil state (mirrors Vulkan/D3D12 dynamic state).
  void ApplyDepthStencilState(bool primitive_polygonal,
                              reg::RB_DEPTHCONTROL normalized_depth_control);
  void ApplyRasterizerState(bool primitive_polygonal);

  // What to feed the draw call: the host primitive type, and either an index
  // buffer or a plain vertex range.
  struct DrawIndexBuffer {
    MTL::PrimitiveType primitive_type = MTL::PrimitiveTypeTriangle;
    uint32_t index_count = 0;
    MTL::IndexType index_type = MTL::IndexTypeUInt16;
    MTL::Buffer* buffer = nullptr;
    uint64_t offset = 0;
  };
  struct MemoryRange {
    uint32_t start;
    uint32_t end;
  };
  // What the draw being issued does to the shared memory: of a pure memexport
  // draw what its vertex indices reach, where that's known, of any other all
  // its fetch constants and streams reach.
  struct DrawMemory {
    // What the reads were gathered from.
    const Shader* vertex_shader = nullptr;
    const Shader* pixel_shader = nullptr;
    uint64_t fetch_constant_changes = 0;
    // The vertex fetches of the vertex shader, then those of the pixel shader.
    std::vector<MemoryRange> reads;
    size_t vertex_read_count = 0;
    std::vector<draw_util::MemExportRange> exports;
    // Whether coherency requests await the exports' output.
    bool exports_awaited = false;
    // Nothing but exports of a vertex shader that reads no guest indices.
    bool pure_memexport = false;
    // How many of the draw's vertices in a row can run in any order, below its
    // vertex count when a pure memexport draw writes over its own source.
    uint32_t unordered_vertices = UINT32_MAX;
  };
  DrawMemory draw_memory_;
  // What draws of the open pass did that later ones may have to come after,
  // besides what the hazard tracker has.
  struct PassMemory {
    // So a later one may use a barrier instead of ending the pass.
    bool only_pure_memexports = true;
    // Not every earlier read of the pass is done in the vertex stage.
    bool pixel_stage_fetches = false;
    // Those in draw_memory_ are among what the hazard tracker has, and of a
    // draw without exports: the next draw may read the same.
    bool has_draw_reads = false;
  };
  PassMemory pass_memory_;
  // Fills draw_memory_. False if a vertex buffer is invalid.
  bool GatherDrawMemory(const Shader& vertex_shader, const Shader* pixel_shader,
                        uint32_t index_count, bool pure_memexport);
  // Ends the pass or encodes a barrier if the draw has to come after something
  // in it.
  void OrderDrawInPass(const IndexBufferInfo* index_buffer_info);
  // Makes it resident in the shared memory.
  bool RequestDrawMemory();
  // Encodes the waits for other encoders, and remembers the draw for the ones
  // after it. Call right before the draw.
  void NoteDrawInPass(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result);
  void ComputeDrawViewportInfo(const RegisterFile& regs,
                               const Shader* pixel_shader,
                               reg::RB_DEPTHCONTROL normalized_depth_control,
                               draw_util::ViewportInfo& viewport_info_out);
  // The bottom of the current draw's scissor, 0 for a draw that rasterizes
  // nothing.
  uint32_t GetDrawScissorBottom() const;
  // MetalRenderTargetCache::GetDrawVertexBottom of the current draw, worked
  // out once, UINT32_MAX for a draw drawn into strip bands.
  uint32_t GetDrawVertexBottom();
  void ApplyViewportAndScissor(const draw_util::ViewportInfo& viewport_info);
  // Counts changes of the float constants the draw's shaders use from here
  // on (float_constant_changes_).
  void TrackFloatConstants(const Shader* shader);
  bool ResolveDrawIndexBuffer(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      DrawIndexBuffer& index_buffer_out);

  static constexpr size_t kBoolLoopConstantsSize = (8 + 32) * sizeof(uint32_t);
  static constexpr size_t kFetchConstantsSize =
      xenos::kTextureFetchConstantCount * 6 * sizeof(uint32_t);

  // Memory a submission writes for its commands, used again once the submission
  // completes.
  struct SubmissionPage {
    NS::SharedPtr<MTL::Buffer> buffer;
    // buffer->contents() and buffer->gpuAddress().
    uint8_t* contents;
    uint64_t gpu_address;
    size_t bytes;
    size_t used = 0;
    uint64_t submission = 0;
  };

  // Writes a system constant if its bits differ, counting it in
  // system_constants_version_.
  template <typename T>
  void SetSystemConstant(T& constant, const T& value);
  // The first ones may differ between draws of the same state (their indices,
  // textures and proven estimates), the last ones follow from the registers
  // counted by state_register_changes_.
  void UpdateDrawSystemConstants(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      uint32_t used_texture_mask);
  void UpdateTextureSystemConstants(uint32_t used_texture_mask);
  void UpdateStateSystemConstants(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      bool primitive_polygonal, const draw_util::ViewportInfo& viewport_info);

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
  bool PrepareNativeTessellationDraw(
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      const DrawIndexBuffer& draw_index_buffer, const RegisterFile& regs,
      NativeTessellationDraw& tess_out);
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

  // Current command buffer and encoder
  MTL::CommandBuffer* current_command_buffer_ = nullptr;
  MTL::RenderCommandEncoder* current_render_encoder_ = nullptr;
  // The guest's draws call current_render_encoder_ through it.
  MetalRenderEncoderProxy render_enc_;
  MetalBufferHazards::Encoder render_encoder_shared_memory_hazards_;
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

  friend class MetalFrameEffects;
  friend class MetalSceneUpscale;
  MetalSceneUpscale scene_upscale_{*this};
  bool fxaa_skip_logged_ = false;
  // What the packed vertex constants have now.
  MetalSceneUpscale::DrawJitter packed_jitter_;
  std::optional<ScopedAutoreleasePool> command_buffer_autorelease_pool_;
  // Whether the descriptor the current encoder was created from carried the
  // visibility result buffer, so a ZPD segment may be opened on it.
  bool render_encoder_has_zpd_visibility_ = false;
  // Open on the current command buffer.
  MTL::ComputeCommandEncoder* shared_compute_encoder_ = nullptr;
  MetalBufferHazards::Encoder shared_compute_hazards_;
  bool debug_labels_ = false;

  // Tracks resources marked via useResource for the current render encoder
  // to avoid redundant driver calls across draws within the same encoder.
  // Every draw looks up each resource it reaches, so this is an open-addressed
  // table whose entries from earlier encoders are dropped by bumping the epoch.
  class EncoderResourceUsage {
   public:
    // The usage and stages already declared for the resource on this encoder,
    // which the caller updates, or a new entry with none if it is not there
    // yet.
    uint32_t& FindOrInsert(MTL::Resource* resource) {
      if ((size_ + 1) * 2 > entries_.size()) {
        Grow();
      }
      Entry* entry = Find(resource);
      if (entry->epoch != epoch_) {
        entry->resource = resource;
        entry->usage = 0;
        entry->epoch = epoch_;
        ++size_;
      }
      return entry->usage;
    }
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
  NS::SharedPtr<MTL::ComputePipelineState> tess_prep_pipeline_;
  // The dispatches for the draws of the open command buffer, committed ahead of
  // it.
  NS::SharedPtr<MTL::CommandBuffer> tess_prep_command_buffer_;
  NS::SharedPtr<MTL::ComputeCommandEncoder> tess_prep_encoder_;
  MetalBufferHazards::Encoder tess_prep_hazards_;
  static constexpr uint32_t kMaxTessellationFactor = 64;
  SpirvShaderTranslator::SystemConstants spirv_system_constants_ = {};
  // What the texture constants in it were made from.
  uint32_t texture_constants_mask_ = 0;
  uint64_t texture_constants_fetch_changes_ = 0;
  uint64_t texture_constants_binding_updates_ = 0;

  // By the RB_DEPTHCONTROL and the stencil masks of a draw.
  std::map<std::array<uint32_t, 2>, NS::SharedPtr<MTL::DepthStencilState>>
      depth_stencil_state_cache_;

  // Texture cache for guest texture uploads
  std::unique_ptr<MetalTextureCache> texture_cache_;

  // Render target cache for framebuffer management
  std::unique_ptr<MetalRenderTargetCache> render_target_cache_;

  // For unbound slots.
  Bindless<MTL::SamplerState> null_sampler_;

  // Those the CPU writes, then those the tessellation prep dispatches write:
  // Metal tracks a whole buffer, so a write in a constants page would order the
  // dispatch against every pass that reads any constants in it.
  std::array<std::vector<SubmissionPage>, 2> submission_pages_;

  // Counts the changes of spirv_system_constants_, so they are uploaded once.
  uint64_t system_constants_version_ = 1;
  // Count what the guest writes, by what reads it, so that what was made of
  // registers for one draw can be kept for the next: changed values of the
  // registers other than the float and fetch constants and the per-draw ones,
  // of the bool and loop constants among them, and of the fetch constants.
  uint64_t state_register_changes_ = 0;
  uint64_t bool_loop_constant_changes_ = 0;
  uint64_t fetch_constant_changes_ = 0;
  // Of the float constants the last vertex [0] and pixel [1] shader drawn with
  // use, and of which constants those are.
  std::array<uint64_t, 2> float_constant_changes_ = {};
  // ConstantRegisterMap::float_bitmap of the vertex shader, then of the pixel
  // shader.
  uint64_t float_constant_map_[8] = {};
  // The packed vertex constants with the camera jittered, and the
  // float_constant_changes_ they were made at.
  std::array<uint8_t, 256 * 4 * sizeof(float)> jittered_float_constants_{};
  uint64_t jittered_float_constant_changes_ = UINT64_MAX;
  // Counts the render encoders begun and whatever else than a draw changed the
  // state of the current one.
  uint64_t render_encoder_state_changes_ = 0;

  // The submission all the submissions up to which have finished, in whatever
  // order their completion handlers ran. Written under completion_mutex_.
  //
  // A submission that finished with an error counts as finished: no wait can
  // produce its output anymore, and the GPU no longer uses its resources. So
  // once every earlier submission is done too, its pooled buffers are
  // recycled, guest signals held behind it are released, and an access that
  // waited for its resolve or export output goes ahead and sees what guest
  // memory held before (as after kResolveFaultWaitBound). The failure is
  // logged by LogCommandBufferFailure.
  std::atomic<uint64_t> completed_command_buffers_{0};
  // Finished submissions past completed_command_buffers_ + 1, under
  // completion_mutex_.
  std::set<uint64_t> completed_out_of_order_;
  bool DownloadEdramSnapshot();
  bool CanKeepPassForTraceRestore(uint32_t start, uint32_t length) const;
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
  // the CPU is doing.
  std::atomic<uint64_t> completed_gpu_time_ns_{0};
  // How many those are.
  std::atomic<uint64_t> gpu_time_command_buffers_{0};
  CommandBufferKind next_submission_kind_ = CommandBufferKind::kSubmissionOther;
  // The guest wait in progress: its start, and GpuTiming::wait_ticks then.
  uint64_t guest_wait_start_ = 0;
  uint64_t guest_wait_gpu_wait_start_ = 0;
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
  // The fences the current command buffer writes, as address and value, for the
  // CPU to write if the GPU doesn't.
  std::vector<std::pair<uint32_t, uint32_t>> command_buffer_fences_;
  // Those of the submissions that haven't completed, oldest first.
  using SubmittedFences =
      std::pair<uint64_t, std::vector<std::pair<uint32_t, uint32_t>>>;
  // The guest waits for them for good if the command buffer is lost with a GPU
  // hang or timeout, of any app's.
  void CompleteFences(uint64_t submission, bool succeeded);
  std::mutex submitted_fences_mutex_;
  std::deque<SubmittedFences> submitted_fences_;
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
  // query segment gets one slot of the visibility buffer.
  struct MetalZPDResolve {
    uint64_t submission;
    uint32_t index;
    uint32_t scale_area;
    ReportHandle report_handle;
    VIZQueryHandle viz;
  };
  std::unique_ptr<MetalZPDVisibilityPool> zpd_visibility_pool_;
  std::optional<uint32_t> zpd_active_query_;
  std::deque<MetalZPDResolve> zpd_resolves_in_flight_;

  uint32_t frame_draw_index_ = 0;
  uint32_t render_encoder_frame_draw_index_ = 0;
  // Resolve or memexport output written by the open submission.
  bool copy_resolve_writes_pending_ = false;
  // The last submission a resolve wrote guest RAM in.
  uint64_t resolve_last_submission_ = 0;

  // Host viewport of the previous draw, reused while the inputs it was derived
  // from stay the same.
  draw_util::GetViewportInfoArgs previous_viewport_info_args_{};
  draw_util::ViewportInfo previous_viewport_info_{};

  // Export output lands in guest RAM through the shared buffer, so nothing is
  // ever staged for readback.
  void FlushMemexportStagingReadback() {}
  void AwaitMemexportSubmission(uint64_t submission) {
    AwaitSubmissionCompletion(submission);
  }
  // Export output is in guest RAM as soon as its submission completes, so a
  // fence can be held back until then instead of waiting.
  bool CanHoldSignalsForMemexport() const { return true; }
  void EndSubmissionForMemexport() {
    EndCommandBuffer(CommandBufferKind::kSubmissionWait);
  }
  // The current draw's window offset put into the EDRAM bases
  // (RenderTargetCache::GetWindowOffsetTiles), 0 if it's in the viewport and
  // scissor.
  int32_t draw_window_offset_tiles_ = 0;
  // Empty for a draw that rasterizes nothing (memexport only): it still runs
  // the vertex shader, but must not touch the attachments or count samples.
  draw_util::Scissor draw_scissor_ = {};
  // The current draw's vertex shader and GetDrawVertexBottom, if known yet.
  const Shader* draw_vertex_shader_ = nullptr;
  std::optional<uint32_t> draw_vertex_bottom_;
  // Why the current draw may not use an async stand-in
  // (RenderTargetCache::GetPipelineStandInWaitReason), or null.
  const char* draw_stand_in_wait_reason_ = nullptr;
  // The current draw writes depth or stencil where its pixel shader decides,
  // so nothing may stand in for it, and it is skipped rather than awaited
  // while its pipeline builds.
  bool draw_skip_until_ready_ = false;
  // Shader-done fence writes made while a render pass was open, encoded in
  // order when it ends, and those made with no pass open
  // (shader_done_fences_outside_pass_), encoded in one copy before the next
  // encoder on the command buffer or its commit (EndSharedComputeEncoder), so
  // they keep their place in the GPU's order. The last ones of
  // command_buffer_fences_.
  size_t pending_fence_count_ = 0;
  // What they lie within.
  MemoryRange pending_fence_bounds_ = {};
  bool HasPendingFence(uint32_t start, uint32_t length) const;
  bool shader_done_fences_outside_pass_ = false;
  void EncodeDeferredShaderDoneFences();
  // Page tracking so a fence the guest reads can await export output. The
  // fragment's host/device routing half is unused - Metal has one buffer.
#include "../command_processor_memexport.inc"
  void NoteMemexportRangesWritten();

  // Resolve read watch (command_processor_resolve_readwatch.inc). A resolve
  // writes guest RAM itself, so a CPU access of its output only has to wait for
  // its submission to complete; nothing is copied.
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
  // For a read of watched output, from any thread. If its resolve isn't
  // submitted yet, the read goes ahead with what guest RAM holds, and the
  // command processor thread submits the resolve at its next draw
  // (SubmitWantedResolve).
  void WantResolveSubmitted(uint32_t physical_address);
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
  };
  std::vector<AdaptiveFenceTest> adaptive_fence_tests_;
  void SubmitResolvesAtGpuFence() override;
  void AdaptiveJudgeFenceTests();
  // GPU output under the read watch that may not have completed: guest
  // signals aren't held behind it, and the command processor thread's own
  // accesses of guest memory aren't watched, so those wait for it
  // (AwaitGpuWritesTo). The last submission holding such output, and bounds of
  // all of it that may not have completed. Command processor thread only.
  uint64_t watched_gpu_writes_last_submission_ = 0;
  MemoryRange watched_gpu_writes_bounds_ = {};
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
  // Whether a guest page (4 KB) holds watched export output, for attributing
  // faults, from any thread.
  bool IsMemexportWatchPage(uint32_t physical_address) const {
    return (resolve_page_owners_[(physical_address & 0x1FFFFFFF) >> 12].load(
                std::memory_order_relaxed) &
            kExportOwnerBit) != 0;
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
  // The last submission handed to the GPU, for other threads.
  std::atomic<uint64_t> resolve_submitted_through_{0};
  // The last submission with resolve output that no read watch guards, so
  // guest signals are held behind it as before.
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

  bool gamma_ramp_up_to_date_ = false;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_COMMAND_PROCESSOR_H_
