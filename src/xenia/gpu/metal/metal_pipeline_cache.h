/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_PIPELINE_CACHE_H_
#define XENIA_GPU_METAL_METAL_PIPELINE_CACHE_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "xenia/base/mutex.h"
#include "xenia/base/platform.h"
#include "xenia/gpu/guest_spirv_shader_cache.h"
#include "xenia/gpu/memexport_format_profile.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_pipeline_archive.h"
#include "xenia/gpu/metal/metal_shader.h"
#include "xenia/gpu/metal/metal_shader_library_cache.h"
#include "xenia/gpu/pipeline_creation_queue.h"
#include "xenia/gpu/primitive_processor.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/shader_storage.h"
#include "xenia/gpu/shared_memory.h"
#include "xenia/gpu/spirv_shader_translator.h"
#include "xenia/ui/metal/metal_api.h"

namespace xe {
namespace gpu {
namespace metal {

// Owns Metal guest shader translation, SPIR-V -> AIR compilation, fetch-state
// baking/specialization, finite-multiply & draw-exactness analysis, pipeline
// state caching, on-disk shader/pipeline storage & archive persistence, and
// background shader/pipeline compilation threads.
class MetalPipelineCache : private GuestSpirvShaderCache::Host {
 public:
  using ShaderCompileStatus = MetalShader::CompileStatus;

  using PipelineCompileStatus = ShaderCompileStatus;

  // What a queued pipeline request builds. Each kind reads a different subset
  // of the request, but all of them are captured on the draw thread.
  // Explicit values preserve on-disk .metal.xpso compatibility (1 was the
  // removed MSL tessellation kind, 2 was the removed MSC mesh tessellation
  // kind).
  enum class PipelineKind : uint32_t {
    kRender = 0,
    kPatchTessellation = 3,
  };

  // In PipelineDescription::texture_decode_bits.
  static constexpr uint32_t kDecodeLevelIndependent = UINT32_C(1) << 14;

  // Everything that distinguishes one pipeline, in a form that survives to
  // disk. Its hash is the cache key, so replay lands where a draw looks.
  // Update kVersion if anything here changes!
  XEPACKEDSTRUCT(PipelineDescription, {
    uint64_t vertex_shader_hash;
    uint64_t vertex_shader_modification;
    // 0 with no pixel shader - the depth-only and placeholder pipelines.
    uint64_t pixel_shader_hash;
    uint64_t pixel_shader_modification;

    uint32_t color_formats[4];  // MTL::PixelFormat
    uint32_t depth_format;
    uint32_t stencil_format;
    uint32_t blendcontrol[4];  // RB_BLENDCONTROL, zeroed for unwritten targets
    uint32_t normalized_color_mask;
    uint32_t sample_count;
    // Each pair of arrays holds vertex then pixel state, in disk order.
    // Potentially non-finite sampled textures and fixed float constants.
    uint32_t finite_multiply_state[2][2];
    // Only constants the shader reads contribute to its pipeline identity.
    // Texture arithmetic other than the fetch constant decoding and system
    // flags stay dynamic.
    uint32_t vertex_fetch_endians
        [SpirvShaderTranslator::kVertexFetchEndianBindingCount * 4];
    uint32_t bool_constants[2][256 / 32];
    uint32_t loop_constants[2][32];
    // TextureCache::GetIntegerScaleBits of the fetch constants the shader
    // samples, selecting the fetch conversions it needs.
    uint32_t texture_scale_bits[2][32];
    // The swizzled signs (bits 0:7), the exponent bias (bits 8:13) and
    // TextureCache::FetchDecode::level_independent (bit 14) of the fetch
    // constants the shader samples. Bit 14 clear is right for every texture, so
    // descriptions stored before it existed stay valid.
    uint32_t texture_decode_bits[2][32];

    PipelineKind kind : 2;                          // 2
    xenos::TessellationMode tessellation_mode : 2;  // 4
    Shader::HostVertexShaderType host_vertex_shader_type
        : Shader::kHostVertexShaderTypeBitCount;  // 8
    uint32_t vertex_fetch_states_specialized : 1;
    uint32_t fragment_fetch_states_specialized : 1;
    uint32_t finite_multiply_enabled : 1;
    // 8_8_8_8_GAMMA, 16_16 and 16_16_16_16 color targets the pixel shader
    // blends itself, with fixed-function blending off.
    uint32_t shader_blend_mask : 4;
    // Set when a stage has finite multiply requirements: they come from the
    // one-sided analysis.
    uint32_t finite_multiply_one_sided : 1;
    uint32_t padding : 16;  // 32

    // Increment when the layout or its meaning changes.
    static constexpr uint32_t kVersion = 0x20261110;

    bool FetchStatesSpecialized(bool pixel) const {
      return pixel ? fragment_fetch_states_specialized
                   : vertex_fetch_states_specialized;
    }

    // Copied whole, padding included, because the hash covers every byte.
    PipelineDescription() { Reset(); }
    PipelineDescription(const PipelineDescription& other) {
      std::memcpy(this, &other, sizeof(*this));
    }
    PipelineDescription& operator=(const PipelineDescription& other) {
      std::memcpy(this, &other, sizeof(*this));
      return *this;
    }
    void Reset() { std::memset(this, 0, sizeof(*this)); }
    uint64_t GetHash() const { return XXH3_64bits(this, sizeof(*this)); }
    bool operator==(const PipelineDescription& other) const {
      return std::memcmp(this, &other, sizeof(*this)) == 0;
    }
  });

  static_assert(sizeof(PipelineDescription) == 964);

  XEPACKEDSTRUCT(PipelineStoredDescription, {
    uint64_t description_hash;
    PipelineDescription description;
  });

  // Lanes of the compile queue, the highest taken first.
  enum CompilePriority : size_t {
    kPriorityStoredDepthOnly,
    kPriorityStored,
    kPriorityShaderPixel,
    kPriorityShaderVertex,
    kPriorityDrawDepthOnly,
    kPriorityDraw,
    kPriorityCount,
  };

  struct PipelineCompileRequest {
    PipelineDescription description;
    // description.GetHash(), the key into pipelines_.
    uint64_t pipeline_key = 0;
    // Vertex and pixel, the latter null without a guest pixel shader.
    std::array<const MetalShader::MetalTranslation*, 2> translations{};
  };

  explicit MetalPipelineCache(MetalCommandProcessor& command_processor);
  ~MetalPipelineCache();

  // Lifecycle & storage.
  bool InitializeShaderTranslation();
  void InitializeAsyncCompilation();
  void Shutdown();
  void InitializeShaderStorage(const std::filesystem::path& cache_root,
                               uint32_t title_id, bool blocking);
  void FlushStorageIfNeeded();
#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
  void MaybeSavePipelineArchive();
  // Before shutting down. What was added since the last save is compiled again
  // next time.
  void CancelPipelineArchiveSave() { pipeline_archive_->CancelSave(); }
#endif  // XE_PLATFORM_IOS
  void ClearAddressShaderLoads();

  // Compile-thread boost & waiting.
  void SetCompileThreadBoost(bool boost);
  void SetCompileThreadBoostAllowed(bool allowed);
  void AwaitPendingPipeline();

  // Guest shader loading.
  SpirvShader* LoadShader(xenos::ShaderType shader_type,
                          const uint32_t* host_address, uint32_t dword_count);
  Shader* LoadShaderAtAddress(xenos::ShaderType shader_type,
                              uint32_t guest_address, uint32_t dword_count);
  SpirvShader* LoadShader(xenos::ShaderType shader_type,
                          const uint32_t* host_address, uint32_t dword_count,
                          uint64_t hash);

  // Per-draw modification, translation, exactness, and pipeline lookup.
  SpirvShaderTranslator::Modification GetCurrentSpirvVertexShaderModification(
      const Shader& shader,
      Shader::HostVertexShaderType host_vertex_shader_type,
      uint32_t interpolator_mask, bool ps_param_gen_used) const;
  // color_targets_written_out is color_targets_used without reading them back.
  SpirvShaderTranslator::Modification GetCurrentSpirvPixelShaderModification(
      const Shader& shader, uint32_t interpolator_mask, uint32_t param_gen_pos,
      reg::RB_DEPTHCONTROL normalized_depth_control,
      uint32_t normalized_color_mask,
      uint32_t& color_targets_written_out) const;
  void UpdateDrawExactness(
      MetalShader& vertex_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result);
  // With queue false, one that isn't ready and may be waited for later is left
  // as it is, with its status.
  MetalShader::MetalTranslation* GetOrCreateHostTranslation(
      SpirvShader& shader, uint64_t modification, bool allow_async,
      ShaderCompileStatus* compile_status_out,
      std::shared_ptr<const Shader::Specialization> specialization = {},
      bool queue = true);
  MTL::RenderPipelineState* GetOrCreatePipelineState(
      const MetalShader::MetalTranslation* vertex_translation,
      const MetalShader::MetalTranslation* pixel_translation,
      const RegisterFile& regs, PipelineCompileStatus* compile_status_out);
  // Has the pipeline the draw needs in a pass with these attachments built, in
  // the background if pipelines are. False until it is.
  bool BuildPipelineForPass(
      const MetalShader::MetalTranslation* vertex_translation,
      const MetalShader::MetalTranslation* pixel_translation,
      const RegisterFile& regs,
      const MetalRenderTargetCache::RenderPassTextures& textures);

  enum class InexactDraw {
    kSkippedForShader,
    kSkippedForPipeline,
    kPlaceholder
  };
  // Every draw skipped or drawn with the placeholder comes through here.
  void NoteInexactDraw(InexactDraw kind,
                       const MetalShader::MetalTranslation* vertex_translation,
                       const MetalShader::MetalTranslation* pixel_translation);

  // Capabilities & accessors shared with MetalCommandProcessor.
  const SpirvShaderTranslator::Features& spirv_translator_features() const {
    return spirv_translator_features_;
  }
  const float* draw_exact_estimates() const { return draw_exact_estimates_; }
  static constexpr size_t kDrawExactEstimatesSize =
      sizeof(float) * SpirvShaderTranslator::DrawExactAnalysis::kMaxEstimates;
  memexport_format_profile::ProfilePool& memexport_format_profiles() {
    return memexport_format_profiles_;
  }

  // Shared static helpers used by both MetalCommandProcessor and
  // MetalPipelineCache.
  static constexpr uint32_t kBlendControlMask = 0x1FFF1FFF;
  static constexpr uint32_t kBlendControlNoBlending = 0x00010001;
  static bool NeedsExactFloatDepthBias(const RegisterFile& regs);

 private:
  static constexpr uint32_t kPipelineStorageAPIMagicMetal = 'MTLP';
  // A sum, so a bump of either version invalidates: both only ever move up.
  static constexpr uint32_t kPipelineStorageVersion =
      PipelineDescription::kVersion +
      SpirvShaderTranslator::Modification::kVersion;
  struct ShaderCompileRequest {
    MetalShader::MetalTranslation* translation = nullptr;
    // The storage load whose progress it counts toward
    // (CompileActivity::storage_generation), 0 for none.
    uint32_t storage_load = 0;
  };

  using CompileTask =
      std::variant<ShaderCompileRequest, PipelineCompileRequest>;

  struct CompileResult {
    NS::SharedPtr<MTL::RenderPipelineState> pipeline;
    bool shader_compiled = false;
  };

  // The shader last loaded from an address, with a size and as a type.
  struct AddressShaderLoad {
    SpirvShader* shader = nullptr;
    // Reloads in a row that found the same shader.
    uint32_t same_reloads = 0;
    SharedMemory::WatchHandle watch = nullptr;
    // While watched and not written to.
    std::atomic<bool> valid{false};
  };

  static void AddressShaderLoadWatchCallback(
      const global_unique_lock_type& global_lock, void* context, void* data,
      uint64_t argument, bool invalidated_by_gpu);

  void EnqueueShaderCompilation(MetalShader::MetalTranslation* translation,
                                uint32_t storage_load = 0);
  static bool TranslateToSpirv(MetalShader::MetalTranslation* translation,
                               SpirvShaderTranslator& translator);
  bool TranslateAndCompileHostShader(MetalShader::MetalTranslation* translation,
                                     SpirvShaderTranslator& translator);
  // GuestSpirvShaderCache::Host overrides.
  std::unique_ptr<SpirvShaderTranslator> CreateTranslator() const override;
  bool depth_float24_round() const override;
  bool depth_float24_convert_in_pixel_shader() const override;
  bool allow_early_depth_stencil_hint() const override { return true; }

  void UpdateThreadLimitLocked();
  void AwaitStorageCompiles();
  void FinishStorageLoadIfDoneLocked();

  NS::SharedPtr<MTL::RenderPipelineState> CreatePipelineState(
      const PipelineCompileRequest& request);
  bool UsesFetchStateConstants(
      const MetalShader::MetalTranslation* translation) const;
  const MetalShader::Arithmetic& GetArithmetic(const Shader& shader) const;
  void SetGeneralFiniteMultiplyState(PipelineCompileRequest& request) const;
  MTL::RenderPipelineState* FindBuiltPipelineState(uint64_t key);
  uint32_t GetNonFiniteTextures(const Shader& shader,
                                const RegisterFile& regs) const;
  bool HasNonFiniteConstants(const Shader& shader,
                             const RegisterFile& regs) const;
  MTL::Function* GetFunction(const MetalShader::MetalTranslation* translation,
                             const std::vector<uint32_t>& states);
  NS::SharedPtr<MTL::Function> NewFunction(
      const std::vector<uint8_t>& metallib);
  MTL::Function* GetPipelineFunction(const PipelineCompileRequest& request,
                                     bool pixel);
  MTL::Function* GetExactFloatDepthBiasFunction();
  CompileResult ExecuteCompileTask(const CompileTask& task,
                                   SpirvShaderTranslator* context);
  void StoreCompileResult(const CompileTask& task, const CompileResult& result);
  // Of the open pass, or of the one the bound render targets would begin.
  MetalRenderTargetCache::PassFormats GetPassFormats() const;
  void PopulatePipelineCompileRequest(
      const RegisterFile& regs, MetalRenderTargetCache::PassFormats formats,
      PipelineCompileRequest& request);
  enum class PipelineUse { kDraw, kBackground, kStorage };
  MTL::RenderPipelineState* AcquirePipelineState(
      const PipelineCompileRequest& request, PipelineUse use,
      PipelineCompileStatus* compile_status_out);
  void TranslateShadersForStorage(
      const std::set<std::pair<uint64_t, uint64_t>>& translations_needed,
      size_t stored_count);
  const char* QueueStoredPipeline(const PipelineStoredDescription& stored,
                                  Shader*& vertex_shader_out);

  MetalCommandProcessor& command_processor_;

  std::unique_ptr<GuestSpirvShaderCache> guest_spirv_shader_cache_;
  SpirvShaderTranslator::Features spirv_translator_features_{false};
  std::unordered_map<uint64_t, std::unique_ptr<SpirvShader>>
      guest_shader_cache_;
  std::unordered_map<uint64_t, std::unique_ptr<AddressShaderLoad>>
      address_shader_loads_;
  std::array<std::pair<uint64_t, AddressShaderLoad*>, 2>
      last_address_shader_loads_{};

  memexport_format_profile::ProfilePool memexport_format_profiles_;
  const Shader* draw_exact_shader_ = nullptr;
  uint32_t draw_exact_key_flags_ = 0;
  float draw_exact_estimates_
      [SpirvShaderTranslator::DrawExactAnalysis::kMaxEstimates] = {};

  std::mutex functions_mutex_;
  // For draws without a pixel shader that need the exact depth bias.
  NS::SharedPtr<MTL::Function> exact_float_depth_bias_function_;
  // By the translation and the fetch state constants compiled in, as in
  // shader_library_cache_.
  std::unordered_map<MetalShaderLibraryCache::Key, NS::SharedPtr<MTL::Function>,
                     MetalShaderLibraryCache::KeyHash>
      functions_;
  std::mutex translate_mutex_;

  PipelineCreationQueue<CompileTask, CompileResult, SpirvShaderTranslator,
                        kPriorityCount>
      creation_queue_;
  std::mutex async_compile_mutex_;
  // How many threads compile. Not under async_compile_mutex_, which they take
  // to finish while they are stopped.
  std::mutex thread_limit_mutex_;
  bool boost_held_ = false;
  bool boost_allowed_ = true;
  bool awaiting_storage_ = false;
  // More threads than usual took part in the storage load, so its time says
  // nothing.
  std::atomic<bool> storage_boosted_{false};
  uint64_t last_pending_pipeline_key_ = 0;

  std::array<int64_t, 3> inexact_draw_last_log_ns_{};

  // The storage load, whose progress is in compile_activity. Under
  // async_compile_mutex_.
  uint64_t storage_load_start_ticks_ = 0;
  std::filesystem::path storage_stats_path_;
  // Stored pipelines counted in storage_requests but not queued.
  uint64_t storage_pipelines_unqueued_ = 0;

  ShaderStorageWriter<PipelineStoredDescription> storage_writer_;
  MetalShaderLibraryCache shader_library_cache_;
#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
  // Shared with a save, which closing the game doesn't wait for.
  std::shared_ptr<MetalPipelineArchive> pipeline_archive_ =
      std::make_shared<MetalPipelineArchive>();
  uint64_t archive_saved_ticks_ = 0;
  static constexpr uint64_t kPipelineArchiveSaveSeconds = 20;
#endif  // XE_PLATFORM_IOS
  bool shader_storage_flush_needed_ = false;
  bool pipeline_storage_flush_needed_ = false;

  // Every pipeline asked for, by the hash of its description. Entries are only
  // added until shutdown.
  struct PipelineEntry {
    NS::SharedPtr<MTL::RenderPipelineState> pipeline;
    PipelineCompileStatus status = PipelineCompileStatus::kNotQueued;
    CompilePriority priority = kPriorityStoredDepthOnly;
    // As in ShaderCompileRequest.
    uint32_t storage_load = 0;
  };
  std::unordered_map<uint64_t, PipelineEntry> pipelines_;

  // The last GetOrCreatePipelineState that found a built pipeline through the
  // plain lookup, with an open pass, and what it was made of. Command thread
  // only.
  struct LastPipelineLookup {
    PipelineCompileRequest request;
    // MetalCommandProcessor's counts when it was looked up.
    uint64_t state_register_changes;
    uint64_t fetch_constant_changes;
    std::array<uint64_t, 2> float_constant_changes;
    uint32_t draw_exact_key_flags;
    MetalRenderTargetCache::PassFormats formats;
    MTL::RenderPipelineState* pipeline;
  };
  LastPipelineLookup last_pipeline_lookup_ = {};
  // Writes the parts of the description made of fetch and float constants and
  // of what the draw has proven, and returns whether any changed. The fetch
  // constants and the float constants of a stage may be left out if none
  // changed.
  bool UpdateDescriptionConstants(const RegisterFile& regs,
                                  PipelineCompileRequest& request,
                                  bool fetch_constants = true,
                                  std::array<bool, 2> float_constants = {
                                      true, true}) const;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_PIPELINE_CACHE_H_
