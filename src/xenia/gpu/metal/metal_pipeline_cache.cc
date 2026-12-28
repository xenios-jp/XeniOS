/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_pipeline_cache.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "xenia/base/platform.h"

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"
#include "xenia/base/profiling.h"
#include "xenia/base/xxhash.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/metal/metal_compile_activity.h"
#include "xenia/gpu/metal/metal_graphics_system.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/metal/metal_shared_memory.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/xenos.h"

DECLARE_bool(precise_interpolation);

namespace xe {
namespace gpu {
namespace metal {

namespace {
MTL::BlendOperation ToMetalBlendOperation(xenos::BlendOp blend_op) {
  // 8 entries for safety since 3 bits from the guest are passed directly.
  static const MTL::BlendOperation kBlendOpMap[8] = {
      MTL::BlendOperationAdd,              // 0
      MTL::BlendOperationSubtract,         // 1
      MTL::BlendOperationMin,              // 2
      MTL::BlendOperationMax,              // 3
      MTL::BlendOperationReverseSubtract,  // 4
      MTL::BlendOperationAdd,              // 5
      MTL::BlendOperationAdd,              // 6
      MTL::BlendOperationAdd,              // 7
  };
  return kBlendOpMap[uint32_t(blend_op) & 0x7];
}

MTL::BlendFactor ToMetalBlendFactorRgb(xenos::BlendFactor blend_factor) {
  // 32 because of 0x1F mask, for safety (all unknown to zero).
  static const MTL::BlendFactor kBlendFactorMap[32] = {
      /*  0 */ MTL::BlendFactorZero,
      /*  1 */ MTL::BlendFactorOne,
      /*  2 */ MTL::BlendFactorZero,  // ?
      /*  3 */ MTL::BlendFactorZero,  // ?
      /*  4 */ MTL::BlendFactorSourceColor,
      /*  5 */ MTL::BlendFactorOneMinusSourceColor,
      /*  6 */ MTL::BlendFactorSourceAlpha,
      /*  7 */ MTL::BlendFactorOneMinusSourceAlpha,
      /*  8 */ MTL::BlendFactorDestinationColor,
      /*  9 */ MTL::BlendFactorOneMinusDestinationColor,
      /* 10 */ MTL::BlendFactorDestinationAlpha,
      /* 11 */ MTL::BlendFactorOneMinusDestinationAlpha,
      /* 12 */ MTL::BlendFactorBlendColor,  // CONSTANT_COLOR
      /* 13 */ MTL::BlendFactorOneMinusBlendColor,
      /* 14 */ MTL::BlendFactorBlendAlpha,  // CONSTANT_ALPHA
      /* 15 */ MTL::BlendFactorOneMinusBlendAlpha,
      /* 16 */ MTL::BlendFactorSourceAlphaSaturated,
  };
  return kBlendFactorMap[uint32_t(blend_factor) & 0x1F];
}

auto IsPipelineTask(uint64_t key) {
  return [key](const auto& task) {
    const auto* pipeline =
        std::get_if<MetalPipelineCache::PipelineCompileRequest>(&task);
    return pipeline && pipeline->pipeline_key == key;
  };
}

MTL::BlendFactor ToMetalBlendFactorAlpha(xenos::BlendFactor blend_factor) {
  // The alpha modes are 2 above the color ones, source, destination and
  // constant alike.
  const uint32_t factor = uint32_t(blend_factor);
  return ToMetalBlendFactorRgb(
      xenos::BlendFactor(factor >= 4 && factor < 16 ? factor | 2 : factor));
}

}  // namespace

// Float24 polygon offsets are absolute, not host floating-depth ULP counts.
bool MetalPipelineCache::NeedsExactFloatDepthBias(const RegisterFile& regs) {
  auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  // Limit this path to host-depth configurations with validated fragment
  // interpolation. MSAA needs per-sample depth, and tessellation has separate
  // pipeline assembly. Those paths retain their existing hardware bias.
  if (cvars::depth_float24_convert_in_pixel_shader ||
      regs.Get<reg::RB_SURFACE_INFO>().msaa_samples !=
          xenos::MsaaSamples::k1X ||
      (xenos::IsMajorModeExplicit(initiator.major_mode, initiator.prim_type) &&
       regs.Get<reg::VGT_OUTPUT_PATH_CNTL>().path_select ==
           xenos::VGTOutputPath::kTessellationEnable)) {
    return false;
  }

  if (!draw_util::IsPrimitivePolygonal(regs) ||
      !regs.Get<reg::RB_DEPTHCONTROL>().z_enable ||
      regs.Get<reg::RB_DEPTH_INFO>().depth_format !=
          xenos::DepthRenderTargetFormat::kD24FS8) {
    return false;
  }
  auto mode = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  return (mode.poly_offset_front_enable &&
          (regs.Get<float>(XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_SCALE) ||
           regs.Get<float>(XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET))) ||
         (mode.poly_offset_back_enable &&
          (regs.Get<float>(XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_SCALE) ||
           regs.Get<float>(XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_OFFSET)));
}

namespace {

// Whether fixed-function blending of a 16_16 or 16_16_16_16 target's snorm
// attachment, holding the EDRAM's fixed point values, gives the console's
// result: with factors ONE and ZERO only, every ADD and subtraction of the
// console's blender is the exact sum or difference, and MIN and MAX only
// compare the values themselves with both factors ONE (the host's MIN and MAX
// ignore the factors).
bool IsFixed16BlendExact(xenos::BlendFactor src, xenos::BlendFactor dest,
                         xenos::BlendOp op) {
  auto unit = [](xenos::BlendFactor factor) {
    return factor == xenos::BlendFactor::kZero ||
           factor == xenos::BlendFactor::kOne;
  };
  if (op == xenos::BlendOp::kMin || op == xenos::BlendOp::kMax) {
    return src == xenos::BlendFactor::kOne && dest == xenos::BlendFactor::kOne;
  }
  return unit(src) && unit(dest);
}

// Whether the pixel shader has to blend a color target itself, as
// fixed-function blending doesn't give the console's result. Two kinds:
// - 8_8_8_8_GAMMA. Alpha isn't gamma-encoded, so only blended color
//   needs the shader: not when the draw writes no color, or when color is the
//   source (1 * source +/- 0 * destination) or the destination (0 * source +
//   1 * destination, or 1 * destination - 0 * source), which blending the
//   encoded bytes reproduces.
// - 16_16 and 16_16_16_16 (IsFixed16Format),
//   unless IsFixed16BlendExact holds for each control a written channel uses.
//   16_16's green blends under the alpha control on the console but under the
//   colour control on the host, so the two must also match when green is
//   written.
bool NeedsShaderBlend(const RegisterFile& regs, uint32_t rt,
                      uint32_t normalized_color_mask) {
  uint32_t write_mask = (normalized_color_mask >> (rt * 4)) & 0xF;
  xenos::ColorRenderTargetFormat format =
      regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[rt])
          .color_format;
  auto blendcontrol = regs.Get<reg::RB_BLENDCONTROL>(
      reg::RB_BLENDCONTROL::rt_register_indices[rt]);
  if (MetalRenderTargetCache::IsFixed16Format(format)) {
    bool color_exact = IsFixed16BlendExact(blendcontrol.color_srcblend,
                                           blendcontrol.color_destblend,
                                           blendcontrol.color_comb_fcn);
    bool alpha_exact = IsFixed16BlendExact(blendcontrol.alpha_srcblend,
                                           blendcontrol.alpha_destblend,
                                           blendcontrol.alpha_comb_fcn);
    if (format == xenos::ColorRenderTargetFormat::k_16_16) {
      bool alpha_as_color =
          blendcontrol.alpha_srcblend == blendcontrol.color_srcblend &&
          blendcontrol.alpha_destblend == blendcontrol.color_destblend &&
          blendcontrol.alpha_comb_fcn == blendcontrol.color_comb_fcn;
      return ((write_mask & 0b0001) && !color_exact) ||
             ((write_mask & 0b0010) && !(alpha_exact && alpha_as_color));
    }
    return ((write_mask & 0b0111) && !color_exact) ||
           ((write_mask & 0b1000) && !alpha_exact);
  }
  if (!(write_mask & 0x7) ||
      format != xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA) {
    return false;
  }
  xenos::BlendFactor src = blendcontrol.color_srcblend;
  xenos::BlendFactor dest = blendcontrol.color_destblend;
  xenos::BlendOp op = blendcontrol.color_comb_fcn;
  return !(
      (src == xenos::BlendFactor::kOne && dest == xenos::BlendFactor::kZero &&
       (op == xenos::BlendOp::kAdd || op == xenos::BlendOp::kSubtract)) ||
      (src == xenos::BlendFactor::kZero && dest == xenos::BlendFactor::kOne &&
       (op == xenos::BlendOp::kAdd || op == xenos::BlendOp::kRevSubtract)));
}

}  // namespace

MetalPipelineCache::MetalPipelineCache(MetalCommandProcessor& command_processor)
    : command_processor_(command_processor) {}

MetalPipelineCache::~MetalPipelineCache() { Shutdown(); }

void MetalPipelineCache::FlushStorageIfNeeded() {
  if (shader_storage_flush_needed_ || pipeline_storage_flush_needed_) {
    storage_writer_.RequestFlush(shader_storage_flush_needed_,
                                 pipeline_storage_flush_needed_);
    shader_storage_flush_needed_ = false;
    pipeline_storage_flush_needed_ = false;
  }
}

void MetalPipelineCache::Shutdown() {
  creation_queue_.Shutdown();
  // The dropped requests count as finished, so the backlog reads empty.
  compile_activity.finished = compile_activity.queued.load();
  compile_activity.storage_loading = false;
  storage_writer_.ShutdownShaderStorage();
#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
  pipeline_archive_.reset();
#endif  // XE_PLATFORM_IOS
  shader_library_cache_.Close();
  exact_float_depth_bias_function_.reset();
  pipelines_.clear();
  last_pipeline_lookup_ = {};
  functions_.clear();
  ClearAddressShaderLoads();
  guest_shader_cache_.clear();
  memexport_format_profiles_.Clear();
  guest_spirv_shader_cache_.reset();
}

void MetalPipelineCache::InitializeAsyncCompilation() {
  creation_queue_.Initialize(
      "Metal Shaders",
      [this](const CompileTask& task, SpirvShaderTranslator* context) {
        return ExecuteCompileTask(task, context);
      },
      [this](const CompileTask& task, CompileResult result) {
        StoreCompileResult(task, result);
      },
      [this]() { return guest_spirv_shader_cache_->CreateWorkerTranslator(); },
      [this](bool busy) {
        command_processor_.graphics_system()->on_shader_compilation(busy);
      });
  creation_queue_.SetThreadCount(1);
  std::lock_guard<std::mutex> lock(thread_limit_mutex_);
  UpdateThreadLimitLocked();
}

bool MetalPipelineCache::TranslateToSpirv(
    MetalShader::MetalTranslation* translation,
    SpirvShaderTranslator& translator) {
  if (!translator.TranslateAnalyzedShader(*translation)) {
    XELOGE("Metal: failed to translate shader {:016X} mod {:016X} to SPIR-V",
           translation->shader().ucode_data_hash(),
           translation->modification());
    return false;
  }
  return true;
}

bool MetalPipelineCache::TranslateAndCompileHostShader(
    MetalShader::MetalTranslation* translation,
    SpirvShaderTranslator& translator) {
  // Match LoadLoopConstant even on a library cache hit, where there is no
  // SPIR-V to inspect. Only vertex export profiles use this path.
  if (translation->specialization() &&
      translation->shader().constant_register_map().loop_bitmap) {
    translation->SetDynamicLoopConstants(
        translator.CanUseStructuredControlFlow(translation->shader()));
  }
  auto& spirv_shader = static_cast<SpirvShader&>(translation->shader());
  const MetalShaderLibraryCache::Key key =
      MetalShaderLibraryCache::MakeKey(*translation);
  // The stored bindings, a count of textures, the textures and the samplers,
  // stand in for the translation, which is then only made for a set of fetch
  // state constants without a stored library.
  using TextureBinding = SpirvShader::TextureBinding;
  using SamplerBinding = SpirvShader::SamplerBinding;
  static_assert(sizeof(TextureBinding) == sizeof(uint32_t) &&
                sizeof(SamplerBinding) == sizeof(uint32_t));
  std::vector<uint8_t> stored;
  if (shader_library_cache_.Find(key, stored)) {
    const auto* words = reinterpret_cast<const uint32_t*>(stored.data());
    const auto* textures = reinterpret_cast<const TextureBinding*>(words + 1);
    const auto* samplers =
        reinterpret_cast<const SamplerBinding*>(textures + words[0]);
    const auto* end = reinterpret_cast<const SamplerBinding*>(
        words + stored.size() / sizeof(uint32_t));
    spirv_shader.PublishBindings({textures, textures + words[0]},
                                 {samplers, end});
  } else {
    if (!TranslateToSpirv(translation, translator)) {
      return false;
    }
    const auto& textures = spirv_shader.GetTextureBindingsAfterTranslation();
    const auto& samplers = spirv_shader.GetSamplerBindingsAfterTranslation();
    std::vector<uint32_t> words(1 + textures.size() + samplers.size());
    words[0] = uint32_t(textures.size());
    std::memcpy(words.data() + 1, textures.data(), textures.size() * 4);
    std::memcpy(words.data() + 1 + textures.size(), samplers.data(),
                samplers.size() * 4);
    shader_library_cache_.Store(key, words.data(), words.size() * 4);
  }
  // Without constants to compile in, a shader has one function, which doesn't
  // have to wait for a pipeline.
  return UsesFetchStateConstants(translation) || GetFunction(translation, {});
}

void MetalPipelineCache::EnqueueShaderCompilation(
    MetalShader::MetalTranslation* translation, uint32_t storage_load) {
  // Vertex shaders go first: the placeholder a pending pixel shader draws
  // through needs one, so the draw stops being dropped sooner.
  const CompilePriority priority =
      translation->shader().type() == xenos::ShaderType::kVertex
          ? kPriorityShaderVertex
          : kPriorityShaderPixel;
  std::lock_guard<std::mutex> lock(async_compile_mutex_);
  translation->set_compile_status(ShaderCompileStatus::kPending);
  compile_activity.queued.fetch_add(1, std::memory_order_relaxed);
  if (storage_load) {
    ++compile_activity.storage_requests;
  }
  creation_queue_.PushUnordered(ShaderCompileRequest{translation, storage_load},
                                priority);
}

MetalShader::MetalTranslation* MetalPipelineCache::GetOrCreateHostTranslation(
    SpirvShader& shader, uint64_t modification, bool allow_async,
    ShaderCompileStatus* compile_status_out,
    std::shared_ptr<const Shader::Specialization> specialization, bool queue) {
  auto* translation =
      static_cast<MetalShader::MetalTranslation*>(shader.GetOrCreateTranslation(
          modification, nullptr, std::move(specialization)));
  ShaderCompileStatus status = translation->compile_status();
  if (status == ShaderCompileStatus::kNotQueued && (queue || !allow_async)) {
    if (allow_async && cvars::async_shader_compilation) {
      EnqueueShaderCompilation(translation);
      status = ShaderCompileStatus::kPending;
    } else {
      status = TranslateAndCompileHostShader(
                   translation, guest_spirv_shader_cache_->translator())
                   ? ShaderCompileStatus::kReady
                   : ShaderCompileStatus::kFailed;
      translation->set_compile_status(status);
    }
  }
  if (status == ShaderCompileStatus::kPending && !allow_async) {
    // An earlier draw that could wait for this queued it. This caller can't.
    creation_queue_.Expedite(
        [translation](const CompileTask& task) {
          const auto* queued = std::get_if<ShaderCompileRequest>(&task);
          return queued && queued->translation == translation;
        },
        &guest_spirv_shader_cache_->translator());
    status = translation->compile_status();
  }
  *compile_status_out = status;
  return translation;
}

void MetalPipelineCache::NoteInexactDraw(
    InexactDraw kind, const MetalShader::MetalTranslation* vertex_translation,
    const MetalShader::MetalTranslation* pixel_translation) {
  command_processor_.NoteZPDDrawInexact();
  // At most once a second each.
  const int64_t now = GetSteadyTimeNs();
  int64_t& last_log_ns = inexact_draw_last_log_ns_[size_t(kind)];
  if (now - last_log_ns < 1000000000) {
    return;
  }
  last_log_ns = now;
  static constexpr const char* kText[] = {
      "skipping draw - vertex shader compile pending",
      "skipping draw - render pipeline compile pending",
      "drawing through the vertex-only placeholder while the pixel shader "
      "builds"};
  XELOGI("Metal: {} (VS {:016X} mod {:016X}, PS {:016X} mod {:016X})",
         kText[size_t(kind)], vertex_translation->shader().ucode_data_hash(),
         vertex_translation->modification(),
         pixel_translation ? pixel_translation->shader().ucode_data_hash() : 0,
         pixel_translation ? pixel_translation->modification() : 0);
}

MTL::Function* MetalPipelineCache::GetFunction(
    const MetalShader::MetalTranslation* translation,
    const std::vector<uint32_t>& states) {
  const MetalShaderLibraryCache::Key key =
      MetalShaderLibraryCache::MakeKey(*translation, &states);
  {
    std::lock_guard<std::mutex> lock(functions_mutex_);
    auto it = functions_.find(key);
    if (it != functions_.end()) {
      return it->second.get();
    }
  }
  std::vector<uint8_t> metallib;
  if (!shader_library_cache_.Find(key, metallib)) {
    // A shader made ready from the library cache is translated here, the
    // first time a constant set of it has no stored library.
    const Shader& shader = translation->shader();
    // Input attachment N is color attachment N.
    const uint32_t color_fetch_mask =
        shader.type() == xenos::ShaderType::kPixel &&
                SpirvShaderTranslator::Modification(translation->modification())
                    .pixel.host_render_target_feedback
            ? (UINT32_C(1) << xenos::kMaxColorRenderTargets) - 1
            : 0;
    if (!translation->is_translated()) {
      std::lock_guard<std::mutex> lock(translate_mutex_);
      if (!translation->is_translated()) {
        // Compile requests see the translation through const; it is the
        // shader's own.
        TranslateToSpirv(
            const_cast<MetalShader::MetalTranslation*>(translation),
            *guest_spirv_shader_cache_->CreateWorkerTranslator());
      }
    }
    if (!translation->is_valid()) {
      return nullptr;
    }
    if (!MetalShader::Compile(translation->translated_binary(), states,
                              color_fetch_mask, metallib)) {
      XELOGE("Metal: can't compile shader {:016X} mod {:016X}",
             shader.ucode_data_hash(), translation->modification());
      return nullptr;
    }
    shader_library_cache_.Store(key, metallib.data(), metallib.size());
  }
  NS::SharedPtr<MTL::Function> function = NewFunction(metallib);
  if (!function) {
    return nullptr;
  }
  // Another compile thread may have made it meanwhile.
  std::lock_guard<std::mutex> lock(functions_mutex_);
  return functions_.try_emplace(key, std::move(function)).first->second.get();
}

NS::SharedPtr<MTL::Function> MetalPipelineCache::NewFunction(
    const std::vector<uint8_t>& metallib) {
  auto library = NS::TransferPtr(CreateLibraryFromEmbeddedMetallib(
      command_processor_.device_, metallib.data(), metallib.size(), "shader"));
  if (!library) {
    return {};
  }
  return NS::TransferPtr(
      library->newFunction(NS::String::string("main", NS::UTF8StringEncoding)));
}

MTL::Function* MetalPipelineCache::GetPipelineFunction(
    const PipelineCompileRequest& request, bool pixel) {
  const MetalShader::MetalTranslation* translation =
      request.translations[pixel];
  const PipelineDescription& description = request.description;
  if (!translation) {
    return description.pixel_shader_modification
               ? GetExactFloatDepthBiasFunction()
               : nullptr;
  }
  if (!description.FetchStatesSpecialized(pixel)) {
    return GetFunction(translation, {});
  }
  std::vector<uint32_t> states(SpirvShaderTranslator::kFetchStateBindingCount *
                               4);
  auto set = [&states](uint32_t binding, const auto& words) {
    std::memcpy(&states[binding * 4], words, sizeof(words));
  };
  set(SpirvShaderTranslator::kFetchStateBoolConstantsBinding,
      description.bool_constants[pixel]);
  set(SpirvShaderTranslator::kFetchStateLoopConstantsBinding,
      description.loop_constants[pixel]);
  set(SpirvShaderTranslator::kFetchStateFiniteMultiplyBinding,
      description.finite_multiply_state[pixel]);
  set(SpirvShaderTranslator::kFetchStateTextureScaleBinding,
      description.texture_scale_bits[pixel]);
  set(SpirvShaderTranslator::kFetchStateTextureDecodeBinding,
      description.texture_decode_bits[pixel]);
  if (!pixel) {
    set(0, description.vertex_fetch_endians);
  }
  for (uint32_t i = 0; pixel && i < 4; ++i) {
    states[SpirvShaderTranslator::kFetchStateColorBlendBinding * 4 + i] =
        (description.shader_blend_mask & (1u << i))
            ? (description.blendcontrol[i] & kBlendControlMask) |
                  (description.color_formats[i] ==
                           uint32_t(MTL::PixelFormatRG16Snorm)
                       ? SpirvShaderTranslator::kColorBlendFixed16TwoChannels
                       : 0)
            : kBlendControlNoBlending;
  }
  return GetFunction(translation, states);
}

bool MetalPipelineCache::UsesFetchStateConstants(
    const MetalShader::MetalTranslation* translation) const {
  if (!translation) {
    return false;
  }
  const Shader& shader = translation->shader();
  const SpirvShaderTranslator::Modification modification(
      translation->modification());
  if (shader.type() == xenos::ShaderType::kPixel) {
    if (modification.pixel.host_render_target_feedback) {
      return true;
    }
  } else if (Shader::IsHostVertexShaderTypeDomain(
                 modification.vertex.host_vertex_shader_type)) {
    return false;
  } else if (!shader.vertex_bindings().empty() ||
             GetArithmetic(shader).draw_exact.flag_count) {
    return true;
  }
  const auto& constants = shader.constant_register_map();
  return GetArithmetic(shader).finite_multiply_inputs ||
         !shader.texture_bindings().empty() || constants.loop_bitmap ||
         std::any_of(std::begin(constants.bool_bitmap),
                     std::end(constants.bool_bitmap),
                     [](uint32_t bits) { return bits != 0; });
}

const MetalShader::Arithmetic& MetalPipelineCache::GetArithmetic(
    const Shader& shader) const {
  MetalShader::Arithmetic& arithmetic =
      static_cast<const MetalShader&>(shader).arithmetic();
  std::call_once(arithmetic.once, [&]() {
    SpirvShaderTranslator::FiniteMultiplyAnalysis finite_multiply;
    SpirvShaderTranslator::AnalyzeFiniteMultiplications(
        shader, finite_multiply,
        spirv_translator_features_.finite_multiply_one_sided,
        spirv_translator_features_.finite_multiply_control_flow_join);
    arithmetic.finite_multiply_inputs = finite_multiply.dynamic_inputs;
    std::memcpy(arithmetic.finite_multiply_constants,
                finite_multiply.direct_constants,
                sizeof(arithmetic.finite_multiply_constants));
    // The same conditions as in the translator.
    if (shader.type() == xenos::ShaderType::kVertex &&
        cvars::alu_round_toward_zero &&
        !spirv_translator_features_.rounding_mode_rtz_float32 &&
        cvars::alu_rtz_draw_exact) {
      SpirvShaderTranslator::AnalyzeDrawExactness(shader,
                                                  arithmetic.draw_exact);
    }
  });
  return arithmetic;
}

void MetalPipelineCache::UpdateDrawExactness(
    MetalShader& vertex_shader,
    const PrimitiveProcessor::ProcessingResult& primitive_processing_result) {
  draw_exact_shader_ = &vertex_shader;
  draw_exact_key_flags_ = 0;
  const SpirvShaderTranslator::DrawExactAnalysis& analysis =
      GetArithmetic(vertex_shader).draw_exact;
  // Once the shader has lost its last flag, only estimates can still vary.
  if (!analysis.flag_count ||
      (!analysis.estimate_count && vertex_shader.proven_draw_flags().empty())) {
    std::memset(draw_exact_estimates_, 0, sizeof(draw_exact_estimates_));
    return;
  }
  const RegisterFile& regs = *command_processor_.register_file_;
  // r0.x is the guest vertex index plus the base where the vertex shader runs
  // once for a guest vertex. Automatic indices are below the vertex count, and
  // only 16-bit ones from an index buffer are known to be small.
  double vertex_index_bound = -1.0;
  if (analysis.uses_vertex_index &&
      primitive_processing_result.host_vertex_shader_type ==
          Shader::HostVertexShaderType::kVertex) {
    auto vgt_draw_initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
    double base =
        std::abs(double(int32_t(regs.Get<reg::VGT_INDX_OFFSET>().indx_offset)));
    if (vgt_draw_initiator.source_select == xenos::SourceSelect::kAutoIndex) {
      vertex_index_bound =
          base +
          double(std::max(primitive_processing_result.guest_draw_vertex_count,
                          primitive_processing_result.host_draw_vertex_count));
    } else if (vgt_draw_initiator.source_select == xenos::SourceSelect::kDMA &&
               vgt_draw_initiator.index_size == xenos::IndexFormat::kInt16) {
      vertex_index_bound = base + 65535.0;
    }
  }
  const uint32_t flags = vertex_shader.proven_draw_flags().Evaluate(
      analysis, &regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X],
      vertex_index_bound, draw_exact_estimates_);
  // What this draw proves depends on the values of its constants. A pipeline
  // per set of flags would have draws wait for new pipelines whenever those
  // values change, so the pipelines are for the flags all the draws of the
  // shader have had, which only ever lose bits.
  draw_exact_key_flags_ = vertex_shader.proven_draw_flags().NoteDraw(flags);
}

namespace {
bool FiniteMultiplyTextureFormat(xenos::TextureFormat format) {
  // These packed normalized/small-integer formats remain finite through
  // bounded sign, gamma and exponent adjustments. Other formats are unknown.
  switch (format) {
    case xenos::TextureFormat::k_1_REVERSE:
    case xenos::TextureFormat::k_1:
    case xenos::TextureFormat::k_8:
    case xenos::TextureFormat::k_1_5_5_5:
    case xenos::TextureFormat::k_5_6_5:
    case xenos::TextureFormat::k_6_5_5:
    case xenos::TextureFormat::k_8_8_8_8:
    case xenos::TextureFormat::k_2_10_10_10:
    case xenos::TextureFormat::k_8_A:
    case xenos::TextureFormat::k_8_B:
    case xenos::TextureFormat::k_8_8:
    case xenos::TextureFormat::k_8_8_8_8_A:
    case xenos::TextureFormat::k_4_4_4_4:
    case xenos::TextureFormat::k_DXT1:
    case xenos::TextureFormat::k_DXT2_3:
    case xenos::TextureFormat::k_DXT4_5:
    case xenos::TextureFormat::k_16:
    case xenos::TextureFormat::k_16_16:
    case xenos::TextureFormat::k_16_16_16_16:
    case xenos::TextureFormat::k_DXN:
    case xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16:
    case xenos::TextureFormat::k_DXT1_AS_16_16_16_16:
    case xenos::TextureFormat::k_DXT2_3_AS_16_16_16_16:
    case xenos::TextureFormat::k_DXT4_5_AS_16_16_16_16:
    case xenos::TextureFormat::k_2_10_10_10_AS_16_16_16_16:
    case xenos::TextureFormat::k_DXT3A:
    case xenos::TextureFormat::k_DXT5A:
    case xenos::TextureFormat::k_CTX1:
    case xenos::TextureFormat::k_DXT3A_AS_1_1_1_1:
      return true;
    default:
      return false;
  }
}
}  // namespace

uint32_t MetalPipelineCache::GetNonFiniteTextures(
    const Shader& shader, const RegisterFile& regs) const {
  uint32_t textures =
      uint32_t((GetArithmetic(shader).finite_multiply_inputs &
                SpirvShaderTranslator::kFiniteMultiplyTextures) >>
               SpirvShaderTranslator::kFiniteMultiplyTextureShift);
  uint32_t non_finite = 0;
  uint32_t index;
  while (xe::bit_scan_forward(textures, &index)) {
    textures &= ~(UINT32_C(1) << index);
    const uint32_t* fetch =
        &regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + index * 6];
    if ((fetch[0] & 3) != uint32_t(xenos::FetchConstantType::kTexture) ||
        !FiniteMultiplyTextureFormat(xenos::TextureFormat(fetch[1] & 63))) {
      non_finite |= UINT32_C(1) << index;
    }
  }
  return non_finite;
}

bool MetalPipelineCache::HasNonFiniteConstants(const Shader& shader,
                                               const RegisterFile& regs) const {
  const auto& arithmetic = GetArithmetic(shader);
  if (!(arithmetic.finite_multiply_inputs &
        SpirvShaderTranslator::kFiniteMultiplyFloatConstants)) {
    return false;
  }
  const uint32_t* values =
      &regs.values[shader.type() == xenos::ShaderType::kPixel
                       ? XE_GPU_REG_SHADER_CONSTANT_256_X
                       : XE_GPU_REG_SHADER_CONSTANT_000_X];
  // All four components of a constant at once, with no early exit: the result
  // is the same either way, and most draws have no non-finite constant.
  uint32_t non_finite[4] = {};
  uint32_t index;
  for (uint32_t word = 0; word < 4; ++word) {
    uint64_t used = arithmetic.finite_multiply_constants[word];
    while (xe::bit_scan_forward(used, &index)) {
      used &= used - 1;
      const uint32_t* constant = &values[(word * 64 + index) * 4];
      for (uint32_t i = 0; i < 4; ++i) {
        non_finite[i] |=
            (constant[i] & 0x7F800000u) == 0x7F800000u ? UINT32_MAX : 0;
      }
    }
  }
  return (non_finite[0] | non_finite[1] | non_finite[2] | non_finite[3]) != 0;
}

void MetalPipelineCache::SetGeneralFiniteMultiplyState(
    PipelineCompileRequest& request) const {
  for (bool pixel : {false, true}) {
    if (!request.description.FetchStatesSpecialized(pixel)) {
      continue;
    }
    const uint64_t required =
        GetArithmetic(request.translations[pixel]->shader())
            .finite_multiply_inputs;
    auto& state = request.description.finite_multiply_state[pixel];
    state[0] |=
        uint32_t((required & SpirvShaderTranslator::kFiniteMultiplyTextures) >>
                 SpirvShaderTranslator::kFiniteMultiplyTextureShift);
    // Nothing proven for the draw either (DrawExactAnalysis flags).
    state[1] &= 1;
    if (required & SpirvShaderTranslator::kFiniteMultiplyFloatConstants) {
      state[1] = 1;
    }
  }
}

MTL::RenderPipelineState* MetalPipelineCache::FindBuiltPipelineState(
    uint64_t key) {
  std::lock_guard<std::mutex> lock(async_compile_mutex_);
  auto it = pipelines_.find(key);
  return it != pipelines_.end() ? it->second.pipeline.get() : nullptr;
}

NS::SharedPtr<MTL::RenderPipelineState> MetalPipelineCache::CreatePipelineState(
    const PipelineCompileRequest& request) {
  MTL::Function* vertex_function = GetPipelineFunction(request, false);
  MTL::Function* fragment_function = GetPipelineFunction(request, true);
  const bool has_fragment =
      request.translations[1] || request.description.pixel_shader_modification;
  if (!vertex_function || (has_fragment && !fragment_function)) {
    return {};
  }

  auto desc = NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
  desc->setVertexFunction(vertex_function);
  desc->setFragmentFunction(fragment_function);
  for (uint32_t i = 0; i < 4; ++i) {
    auto* color_attachment = desc->colorAttachments()->object(i);
    const auto color_format =
        MTL::PixelFormat(request.description.color_formats[i]);
    const uint32_t write_mask =
        color_format != MTL::PixelFormatInvalid
            ? (request.description.normalized_color_mask >> (i * 4)) & 0xF
            : 0;
    color_attachment->setPixelFormat(color_format);
    // Red is the lowest bit of the guest's masks and the highest of Metal's.
    color_attachment->setWriteMask(
        MTL::ColorWriteMask(__builtin_bitreverse8(uint8_t(write_mask)) >> 4));

    reg::RB_BLENDCONTROL blendcontrol;
    blendcontrol.value = request.description.blendcontrol[i];
    const bool blending_enabled =
        write_mask &&
        (blendcontrol.value & kBlendControlMask) != kBlendControlNoBlending &&
        // The pixel shader blends it.
        !(request.description.shader_blend_mask & (1u << i));
    color_attachment->setBlendingEnabled(blending_enabled);
    if (blending_enabled) {
      color_attachment->setSourceRGBBlendFactor(
          ToMetalBlendFactorRgb(blendcontrol.color_srcblend));
      color_attachment->setDestinationRGBBlendFactor(
          ToMetalBlendFactorRgb(blendcontrol.color_destblend));
      color_attachment->setRgbBlendOperation(
          ToMetalBlendOperation(blendcontrol.color_comb_fcn));
      color_attachment->setSourceAlphaBlendFactor(
          ToMetalBlendFactorAlpha(blendcontrol.alpha_srcblend));
      color_attachment->setDestinationAlphaBlendFactor(
          ToMetalBlendFactorAlpha(blendcontrol.alpha_destblend));
      color_attachment->setAlphaBlendOperation(
          ToMetalBlendOperation(blendcontrol.alpha_comb_fcn));
    }
  }
  desc->setDepthAttachmentPixelFormat(
      MTL::PixelFormat(request.description.depth_format));
  desc->setStencilAttachmentPixelFormat(
      MTL::PixelFormat(request.description.stencil_format));
  desc->setSampleCount(request.description.sample_count);
  // Xenos alpha-to-mask is emitted by the shader as its sample mask, so the
  // native alpha-to-coverage stays off.
  desc->setAlphaToCoverageEnabled(false);

  if (request.description.kind == PipelineKind::kPatchTessellation) {
    desc->setMaxTessellationFactor(
        MetalCommandProcessor::kMaxTessellationFactor);
    desc->setTessellationFactorStepFunction(
        request.description.tessellation_mode ==
                xenos::TessellationMode::kAdaptive
            ? MTL::TessellationFactorStepFunctionPerPatch
            : MTL::TessellationFactorStepFunctionConstant);
    desc->setTessellationPartitionMode(
        request.description.tessellation_mode ==
                xenos::TessellationMode::kDiscrete
            ? MTL::TessellationPartitionModeInteger
            : MTL::TessellationPartitionModeFractionalEven);
    desc->setTessellationControlPointIndexType(
        MTL::TessellationControlPointIndexTypeNone);
    // Guest domain shaders are clockwise in the Direct3D and Vulkan tessellator
    // domain (v downwards). Metal's has v upwards, so the same winding is
    // counterclockwise in its terms. The opposite one inverts the facing, and
    // guest face culling removes the surface.
    desc->setTessellationOutputWindingOrder(MTL::WindingCounterClockwise);
  }

  NS::Error* error = nullptr;
#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
  auto pipeline = pipeline_archive_->NewRenderPipelineState(
      command_processor_.device_, desc.get(), &error);
#else
  auto pipeline = NS::TransferPtr(
      command_processor_.device_->newRenderPipelineState(desc.get(), &error));
#endif  // XE_PLATFORM_IOS

  if (!pipeline) {
    XELOGE(
        "Metal: failed to create a pipeline (VS {:016X} mod {:016X}, PS "
        "{:016X} mod {:016X}): {}",
        request.description.vertex_shader_hash,
        request.description.vertex_shader_modification,
        request.description.pixel_shader_hash,
        request.description.pixel_shader_modification,
        error ? error->localizedDescription()->utf8String() : "unknown");
  }
  return pipeline;
}

MetalPipelineCache::CompileResult MetalPipelineCache::ExecuteCompileTask(
    const CompileTask& task, SpirvShaderTranslator* context) {
  ScopedAutoreleasePool autorelease_pool;
  CompileResult result;
  if (const auto* pipeline = std::get_if<PipelineCompileRequest>(&task)) {
    result.pipeline = CreatePipelineState(*pipeline);
  } else {
    result.shader_compiled = TranslateAndCompileHostShader(
        std::get<ShaderCompileRequest>(task).translation, *context);
  }
  return result;
}

void MetalPipelineCache::StoreCompileResult(const CompileTask& task,
                                            const CompileResult& result) {
  std::lock_guard<std::mutex> lock(async_compile_mutex_);
  uint32_t storage_load;
  if (const auto* request = std::get_if<PipelineCompileRequest>(&task)) {
    PipelineEntry& entry = pipelines_[request->pipeline_key];
    entry.pipeline = result.pipeline;
    entry.status = entry.pipeline ? PipelineCompileStatus::kReady
                                  : PipelineCompileStatus::kFailed;
    storage_load = entry.storage_load;
  } else {
    const auto& shader = std::get<ShaderCompileRequest>(task);
    shader.translation->set_compile_status(result.shader_compiled
                                               ? ShaderCompileStatus::kReady
                                               : ShaderCompileStatus::kFailed);
    storage_load = shader.storage_load;
  }
  // Not one left over from an earlier load.
  if (storage_load && storage_load == compile_activity.storage_generation) {
    ++compile_activity.storage_requests_done;
    FinishStorageLoadIfDoneLocked();
  }
  compile_activity.finished.fetch_add(1, std::memory_order_relaxed);
}

std::unique_ptr<SpirvShaderTranslator> MetalPipelineCache::CreateTranslator()
    const {
  return std::make_unique<SpirvShaderTranslator>(
      spirv_translator_features_,
      true,   // native_2x_msaa_with_att
      false,  // native_2x_msaa_no_att
      false,  // edram_fragment_shader_interlock (host RT path)
      cvars::precise_interpolation, 1, 1);
}

bool MetalPipelineCache::depth_float24_round() const {
  return ::cvars::depth_float24_round;
}

bool MetalPipelineCache::depth_float24_convert_in_pixel_shader() const {
  return ::cvars::depth_float24_convert_in_pixel_shader;
}

bool MetalPipelineCache::InitializeShaderTranslation() {
  // Enable all features as a baseline, then disable what Metal doesn't need.
  SpirvShaderTranslator::Features& spirv_features = spirv_translator_features_;
  spirv_features = SpirvShaderTranslator::Features(true);
  spirv_features.structured_vertex_control_flow = true;
  spirv_features.fetch_state_function_constants = true;
  // 8_8_8_8_GAMMA as 8-bit gamma, and 16_16 and 16_16_16_16 as the EDRAM's
  // fixed point, blended in the shader.
  spirv_features.host_render_target_feedback = true;
  // The AIR float division is correctly rounded (verified for the epsilon over
  // every texture size), so the host division gives the shader's bits.
  spirv_features.texture_coord_epsilon_constants = true;
  spirv_features.predecoded_texture_fetch_lod_gradient = true;
  spirv_features.optimize_finite_multiplication = true;
  spirv_features.finite_multiply_one_sided = true;
  spirv_features.finite_multiply_control_flow_join = true;
  spirv_features.fused_float32_fma = true;
  // Not using fragment shader interlock — we use host render targets.
  spirv_features.fragment_shader_sample_interlock = false;
  // A live primitive-specific input prevents adjacent primitives from sharing
  // fragment helper values on affected Apple drivers. Keep regular varying
  // interpolation; the extra barycentrics only anchor helper execution.
  spirv_features.primitive_fragment_helpers =
      command_processor_.device_->supportsShaderBarycentricCoordinates();
  spirv_features.fragment_shader_barycentric = false;
  // The host's centroid depends on hidden surface removal within the render
  // pass, so it's computed from the rasterized coverage.
  spirv_features.centroid_from_raster_coverage =
      command_processor_.device_->supportsShaderBarycentricCoordinates();
  spirv_features.xenos_sample_positions = true;
  spirv_features.fragment_subgroup_any = true;
  // Metal fast-math doesn't guarantee IEEE NaN/Inf preservation.
  spirv_features.signed_zero_inf_nan_preserve_float32 = false;
  // Metal fast-math flushes denorms.
  spirv_features.denorm_flush_to_zero_float32 = true;
  // RTE rounding not guaranteed by Metal.
  spirv_features.rounding_mode_rte_float32 = false;

  guest_spirv_shader_cache_ = std::make_unique<GuestSpirvShaderCache>(
      static_cast<GuestSpirvShaderCache::Host&>(*this),
      *command_processor_.register_file_,
      *command_processor_.render_target_cache_);
  if (!guest_spirv_shader_cache_->Initialize()) {
    guest_spirv_shader_cache_.reset();
    return false;
  }

  return true;
}

void MetalPipelineCache::TranslateShadersForStorage(
    const std::set<std::pair<uint64_t, uint64_t>>& translations_needed,
    size_t stored_count) {
  // Known before the shaders are compiled, which can be most of the load, so
  // the progress and the forecast start now.
  compile_activity.storage_total = stored_count;
  compile_activity.storage_requests = stored_count;
  // Queue every modification the stored pipelines reference.
  bool queued = false;
  for (const auto& [ucode_hash, modification] : translations_needed) {
    auto it = guest_shader_cache_.find(ucode_hash);
    if (it == guest_shader_cache_.end()) {
      continue;
    }
    // Translation needs the ucode analyzed, which the storage load did only for
    // the shaders it read this time.
    if (!it->second->is_ucode_analyzed()) {
      it->second->AnalyzeUcode(command_processor_.ucode_disasm_buffer_);
    }
    ShaderCompileStatus status = ShaderCompileStatus::kReady;
    auto* translation = GetOrCreateHostTranslation(
        *it->second, modification, /*allow_async=*/true, &status, {},
        /*queue=*/false);
    if (status == ShaderCompileStatus::kNotQueued) {
      EnqueueShaderCompilation(translation,
                               compile_activity.storage_generation);
    }
    queued |= status == ShaderCompileStatus::kNotQueued ||
              status == ShaderCompileStatus::kPending;
  }
  if (queued) {
    // A pipeline can't be queued without its compiled functions, so the shader
    // half is finished here even when the caller asked for non-blocking init.
    AwaitStorageCompiles();
  }
}

const char* MetalPipelineCache::QueueStoredPipeline(
    const PipelineStoredDescription& stored, Shader*& vertex_shader_out) {
  const PipelineDescription& description = stored.description;
  if (!description.finite_multiply_enabled) {
    return "belonging to another finite-multiply configuration";
  }
  // Reject stored descriptions from removed tessellation paths (1 = MSL, 2 =
  // MSC mesh).
  if (PipelineKind(description.kind) != PipelineKind::kRender &&
      PipelineKind(description.kind) != PipelineKind::kPatchTessellation) {
    return "belonging to a removed tessellation path";
  }
  PipelineCompileRequest request;
  // The description is the key, so a rebuilt pipeline lands exactly where the
  // draw that stored it will look for it.
  request.description = description;
  for (bool pixel : {false, true}) {
    if (pixel && !description.pixel_shader_hash) {
      break;
    }
    auto it = guest_shader_cache_.find(pixel ? description.pixel_shader_hash
                                             : description.vertex_shader_hash);
    if (it == guest_shader_cache_.end()) {
      return pixel ? "PS not found" : "VS not found";
    }
    if (!pixel) {
      vertex_shader_out = it->second.get();
      if (uint32_t draw_exact_flags =
              description.finite_multiply_state[0][1] >> 1) {
        // What the draws of the vertex shader had proven when this was stored:
        // settled already, and still only used where a draw proves as much.
        static_cast<MetalShader&>(*it->second)
            .proven_draw_flags()
            .NoteStored(draw_exact_flags);
      }
    }
    ShaderCompileStatus status;
    request.translations[pixel] = GetOrCreateHostTranslation(
        *it->second,
        pixel ? description.pixel_shader_modification
              : description.vertex_shader_modification,
        /*allow_async=*/false, &status);
    if (status != ShaderCompileStatus::kReady) {
      return pixel ? "PS not buildable" : "VS not buildable";
    }
    if (description.FetchStatesSpecialized(pixel) !=
        UsesFetchStateConstants(request.translations[pixel])) {
      return "belonging to another specialization configuration";
    }
  }

  request.pipeline_key = request.description.GetHash();

  PipelineCompileStatus pipeline_status;
  AcquirePipelineState(request, PipelineUse::kStorage, &pipeline_status);
  return pipeline_status == PipelineCompileStatus::kFailed ? "pipeline failed"
                                                           : nullptr;
}

void MetalPipelineCache::InitializeShaderStorage(
    const std::filesystem::path& cache_root, uint32_t title_id, bool blocking) {
  storage_writer_.ShutdownShaderStorage();
  // The next draw's shaders have to be stored.
  last_pipeline_lookup_ = {};

  // One file for both guest shader paths: they share a SpirvShaderTranslator
  // config, so a description means the same thing to either, and only the
  // tessellation kinds are path-specific.
  ShaderStorageWriter<PipelineStoredDescription>::PipelineStorageConfig config;
  config.file_suffix = ".metal.xpso";
  config.api_magic = kPipelineStorageAPIMagicMetal;
  config.version = kPipelineStorageVersion;

  const std::filesystem::path title_local_root =
      GetShaderStorageLocalRoot(cache_root) / "metal" /
      fmt::format("{:08X}", title_id);
#if !XE_PLATFORM_IOS || XE_PLATFORM_MACCATALYST
  if (title_id && !cache_root.empty()) {
    // The archive earlier versions kept, which nothing reads now.
    std::error_code ec;
    std::filesystem::remove_all(title_local_root / "pipelines", ec);
    std::filesystem::remove(title_local_root / "pipelines.lock", ec);
  }
#endif  // XE_PLATFORM_IOS
  // What the stored shaders and pipelines were built into last time, so they
  // load instead of being built again. The libraries are discarded when the
  // translation code, its compilers or the translation settings change, and
  // kept across builds that leave those alone. Rebuilding them is our own
  // translation work only; the archive below keeps the GPU binaries.
  const NS::String* device_name = command_processor_.device_->name();
  const std::string device = fmt::format(
      "spirv2air device={}", device_name ? device_name->utf8String() : "");
  shader_library_cache_.Open(title_local_root / "shader_libraries.bin", device);
#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
  // The archive outlives builds and settings: Metal finds a pipeline in it
  // only for the same descriptor and functions, the functions by the hash of
  // their bitcode (spirv2air writes it), so a changed translation misses and
  // compiles, which Apple documents as safe. Lookups also need the same GPU
  // and OS build, which Open adds. Discarding it on every app update made
  // the first session after each one rebuild every pipeline.
  pipeline_archive_->Open(command_processor_.device_,
                          title_local_root / "pipelines", "archive1 " + device);
  archive_saved_ticks_ = xe::Clock::QueryHostTickCount();
#endif  // XE_PLATFORM_IOS

  // How long the last complete rebuild took, to forecast this one before the
  // compile threads have measured anything. A record from another pipeline
  // version says little about this one. xrebuild2 times the whole load, the
  // stored shaders included; xrebuild1 timed only the pipelines after them.
  const std::filesystem::path stats_path =
      title_local_root / "rebuild_stats.txt";
  uint64_t seed_us_per_stored = 0;
  {
    std::ifstream stats_file(stats_path);
    std::string tag;
    uint64_t stats_version = 0, stats_stored = 0, stats_us = 0;
    if (stats_file >> tag >> stats_version >> stats_stored >> stats_us &&
        tag == "xrebuild2" && stats_version == config.version && stats_stored) {
      seed_us_per_stored = stats_us / stats_stored;
    }
  }
  {
    std::lock_guard<std::mutex> lock(thread_limit_mutex_);
    storage_boosted_ = boost_held_;
  }
  {
    std::lock_guard<std::mutex> lock(async_compile_mutex_);
    storage_load_start_ticks_ = xe::Clock::QueryHostTickCount();
    storage_stats_path_ = stats_path;
    compile_activity.storage_requests = 0;
    compile_activity.storage_requests_done = 0;
    compile_activity.storage_empty = false;
    compile_activity.storage_total = 0;
    compile_activity.storage_seed_us_per_stored = seed_us_per_stored;
    compile_activity.storage_loading = true;
    ++compile_activity.storage_generation;
  }

  std::vector<PipelineStoredDescription> stored_descriptions;
  if (!storage_writer_.InitializeShaderStorage(
          cache_root, title_id, config,
          [this](xenos::ShaderType type, const uint32_t* ucode_dwords,
                 uint32_t ucode_dword_count, uint64_t ucode_data_hash) {
            return LoadShader(type, ucode_dwords, ucode_dword_count,
                              ucode_data_hash);
          },
          // The descriptions are read by the time the shaders are asked for.
          [this,
           &stored_descriptions](const std::set<std::pair<uint64_t, uint64_t>>
                                     & translations_needed) {
            TranslateShadersForStorage(translations_needed,
                                       stored_descriptions.size());
          },
          stored_descriptions)) {
    XELOGW("Metal: persistent shader storage is disabled");
    compile_activity.storage_loading = false;
    return;
  }

  storage_pipelines_unqueued_ = stored_descriptions.size();
  ReplayStoredPipelines(stored_descriptions,
                        [this](const auto& stored, Shader*& vertex) {
                          return QueueStoredPipeline(stored, vertex);
                        });
  compile_activity.storage_empty = stored_descriptions.empty();
  {
    // Every stored pipeline the compile threads will build is queued now. They
    // may all be done already (or every stored entry was rejected), with no
    // later finish to notice it.
    std::lock_guard<std::mutex> lock(async_compile_mutex_);
    compile_activity.storage_requests -= storage_pipelines_unqueued_;
    FinishStorageLoadIfDoneLocked();
  }
  if (blocking || !cvars::async_shader_compilation) {
    // Finish rather than leaving the compile threads to race the guest's first
    // draws. Every core compiling would forecast the next rebuild short.
    storage_boosted_ = true;
    AwaitStorageCompiles();
    compile_activity.storage_loading = false;
  }
}

void MetalPipelineCache::FinishStorageLoadIfDoneLocked() {
  if (!compile_activity.storage_loading ||
      compile_activity.storage_requests_done !=
          compile_activity.storage_requests) {
    return;
  }
  if (compile_activity.storage_total && !storage_boosted_) {
    const uint64_t elapsed_us =
        (xe::Clock::QueryHostTickCount() - storage_load_start_ticks_) *
        1000000 / xe::Clock::QueryHostTickFrequency();
    std::ofstream(storage_stats_path_, std::ios::trunc)
        << "xrebuild2 " << kPipelineStorageVersion << ' '
        << compile_activity.storage_total << ' ' << elapsed_us << '\n';
  }
  compile_activity.storage_loading = false;
}

void MetalPipelineCache::UpdateThreadLimitLocked() {
  const uint32_t cores = std::thread::hardware_concurrency();
  // Whatever is waiting for the compile threads leaves the CPU to them.
  const size_t limit = (boost_held_ || awaiting_storage_) && boost_allowed_
                           ? cores
                           : std::max(cores * 3 / 4, 1u);
  creation_queue_.SetActiveThreadLimit(limit);
  XELOGI("Metal: {} shader/pipeline compile thread(s)", limit);
}

void MetalPipelineCache::SetCompileThreadBoost(bool boost) {
  std::lock_guard<std::mutex> lock(thread_limit_mutex_);
  if (boost_held_ != boost) {
    boost_held_ = boost;
    if (boost) {
      storage_boosted_ = true;
    }
    // Without a pool yet, it applies when the pool starts.
    UpdateThreadLimitLocked();
  }
}

void MetalPipelineCache::SetCompileThreadBoostAllowed(bool allowed) {
  std::lock_guard<std::mutex> lock(thread_limit_mutex_);
  if (boost_allowed_ != allowed) {
    boost_allowed_ = allowed;
    UpdateThreadLimitLocked();
  }
}

void MetalPipelineCache::AwaitStorageCompiles() {
  auto set_awaiting = [this](bool awaiting) {
    std::lock_guard<std::mutex> lock(thread_limit_mutex_);
    awaiting_storage_ = awaiting;
    UpdateThreadLimitLocked();
  };
  set_awaiting(true);
  std::function<void()> no_callback;
  creation_queue_.FinishWarmUp(true, &guest_spirv_shader_cache_->translator(),
                               no_callback);
  set_awaiting(false);
}

void MetalPipelineCache::AwaitPendingPipeline() {
  creation_queue_.Expedite(IsPipelineTask(last_pending_pipeline_key_),
                           &guest_spirv_shader_cache_->translator());
}

SpirvShader* MetalPipelineCache::LoadShader(xenos::ShaderType shader_type,
                                            const uint32_t* host_address,
                                            uint32_t dword_count) {
  return LoadShader(shader_type, host_address, dword_count,
                    XXH3_64bits(host_address, dword_count * sizeof(uint32_t)));
}

Shader* MetalPipelineCache::LoadShaderAtAddress(xenos::ShaderType shader_type,
                                                uint32_t guest_address,
                                                uint32_t dword_count) {
  command_processor_.AwaitGpuWritesTo(guest_address,
                                      dword_count * sizeof(uint32_t));
  const uint32_t* host_address =
      command_processor_.memory_->TranslatePhysical<const uint32_t*>(
          guest_address);
  const uint32_t stage = uint32_t(shader_type);
  if (stage > 1 || !dword_count || !command_processor_.shared_memory_ ||
      guest_address >= SharedMemory::kBufferSize ||
      dword_count > (SharedMemory::kBufferSize - guest_address) >> 2) {
    return LoadShader(shader_type, host_address, dword_count);
  }
  const uint32_t length = dword_count * sizeof(uint32_t);
  const uint64_t key =
      guest_address | uint64_t(dword_count) << 32 | uint64_t(stage) << 63;
  auto& last = last_address_shader_loads_[stage];
  if (!last.second || last.first != key) {
    std::unique_ptr<AddressShaderLoad>& slot = address_shader_loads_[key];
    if (!slot) {
      slot = std::make_unique<AddressShaderLoad>();
    }
    last = {key, slot.get()};
  }
  AddressShaderLoad* const entry = last.second;
  // A watch clears valid before the write it reports goes through, and the
  // guest writes ucode before submitting the packets that load it.
  if (entry->valid.load(std::memory_order_acquire)) {
    return entry->shader;
  }
  // One in a page that is often written for other reasons isn't watched.
  constexpr uint32_t kMaxSameReloads = 8;
  if (entry->same_reloads >= kMaxSameReloads) {
    return LoadShader(shader_type, host_address, dword_count);
  }
  // As for textures: make the range valid (protected) first, then read it,
  // then watch it only if no write came in between.
  const bool requested =
      command_processor_.shared_memory_->RequestRange(guest_address, length);
  SpirvShader* const shader =
      LoadShader(shader_type, host_address, dword_count);
  entry->same_reloads = shader == entry->shader ? entry->same_reloads + 1 : 0;
  entry->shader = shader;
  if (requested && entry->same_reloads < kMaxSameReloads) {
    auto global_lock = xe::global_critical_region::Acquire();
    if (command_processor_.shared_memory_->IsRangeValid(guest_address,
                                                        length)) {
      entry->watch = command_processor_.shared_memory_->WatchMemoryRange(
          guest_address, length, AddressShaderLoadWatchCallback, this, entry,
          0);
      entry->valid.store(entry->watch != nullptr, std::memory_order_relaxed);
    }
  }
  return shader;
}

void MetalPipelineCache::AddressShaderLoadWatchCallback(
    const global_unique_lock_type& global_lock, void* context, void* data,
    uint64_t argument, bool invalidated_by_gpu) {
  auto* entry = static_cast<AddressShaderLoad*>(data);
  // The watch is cancelled after this callback.
  entry->watch = nullptr;
  entry->valid.store(false, std::memory_order_release);
}

void MetalPipelineCache::ClearAddressShaderLoads() {
  if (command_processor_.shared_memory_) {
    auto global_lock = xe::global_critical_region::Acquire();
    for (auto& [address, entry] : address_shader_loads_) {
      if (entry->watch) {
        command_processor_.shared_memory_->UnwatchMemoryRange(entry->watch);
        entry->watch = nullptr;
      }
    }
  }
  address_shader_loads_.clear();
  last_address_shader_loads_ = {};
}

SpirvShader* MetalPipelineCache::LoadShader(xenos::ShaderType shader_type,
                                            const uint32_t* host_address,
                                            uint32_t dword_count,
                                            uint64_t hash) {
  auto it = guest_shader_cache_.find(hash);
  if (it != guest_shader_cache_.end()) {
    return it->second.get();
  }
  auto shader = std::make_unique<MetalShader>(shader_type, hash, host_address,
                                              dword_count);
  SpirvShader* result = shader.get();
  guest_shader_cache_[hash] = std::move(shader);
  return result;
}

#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
void MetalPipelineCache::MaybeSavePipelineArchive() {
  // Once nothing is compiling, the stored pipelines included, so the compile
  // threads don't wait for the save to add theirs.
  if (compile_activity.storage_loading ||
      compile_activity.queued != compile_activity.finished ||
      MetalPipelineArchive::saving() || !pipeline_archive_->has_unsaved()) {
    return;
  }
  const uint64_t now = xe::Clock::QueryHostTickCount();
  if (now - archive_saved_ticks_ <
      kPipelineArchiveSaveSeconds * xe::Clock::QueryHostTickFrequency()) {
    return;
  }
  archive_saved_ticks_ = now;
  pipeline_archive_->Save();
}
#endif  // XE_PLATFORM_IOS

SpirvShaderTranslator::Modification
MetalPipelineCache::GetCurrentSpirvVertexShaderModification(
    const Shader& shader, Shader::HostVertexShaderType host_vertex_shader_type,
    uint32_t interpolator_mask, bool ps_param_gen_used) const {
  return SpirvShaderTranslator::Modification(
      guest_spirv_shader_cache_->GetVertexShaderModification(
          shader, host_vertex_shader_type, interpolator_mask,
          ps_param_gen_used));
}

SpirvShaderTranslator::Modification
MetalPipelineCache::GetCurrentSpirvPixelShaderModification(
    const Shader& shader, uint32_t interpolator_mask, uint32_t param_gen_pos,
    reg::RB_DEPTHCONTROL normalized_depth_control,
    uint32_t normalized_color_mask, uint32_t& color_targets_written_out) const {
  const auto& regs = *command_processor_.register_file_;
  const bool apply_polygon_offset_in_shader =
      NeedsExactFloatDepthBias(regs) && !shader.writes_depth();

  SpirvShaderTranslator::Modification modification(
      guest_spirv_shader_cache_->GetPixelShaderModification(
          shader, interpolator_mask, param_gen_pos, normalized_depth_control,
          normalized_color_mask, apply_polygon_offset_in_shader));
  // Without a depth target, the pipeline has no depth format, like the pass,
  // and the shader no depth output.
  if (shader.writes_depth() &&
      !command_processor_.render_target_cache_->IsDepthTargetUsed()) {
    modification.pixel.depth_stencil_mode =
        SpirvShaderTranslator::Modification::DepthStencilMode::kNoDepthTarget;
  }

  // A gamma or 16-bit fixed point target is encoded by the shader, and if it
  // blends, blended there with the factors applied before MIN and MAX —
  // suppress the fixed-function MIN/MAX premultiply workaround on RT0.
  xenos::ColorRenderTargetFormat rt0_format =
      regs.Get<reg::RB_COLOR_INFO>().color_format;
  if (rt0_format == xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA ||
      MetalRenderTargetCache::IsFixed16Format(rt0_format)) {
    modification.pixel.rt0_blend_rgb_factor_for_premult =
        xenos::BlendFactor::kOne;
    modification.pixel.rt0_blend_a_factor_for_premult =
        xenos::BlendFactor::kOne;
  }

  // Only shaders writing a bound 16_16 or 16_16_16_16 target carry the
  // console's fixed point encode, so the others compile as without it.
  // Only draws blending into a gamma or 16-bit fixed point target read their
  // targets back: a pixel shader that reads a target can't have its fragments
  // removed as hidden. The shader reads back only the targets it blends, which
  // color_targets_used then holds. Metal rejects a pipeline reading an
  // attachment the pass doesn't have, so those must be bound. A target that
  // fixed-function blending writes must not be declared for reading either:
  // with RT0 read and RT1 blended at 4x MSAA, some samples of RT1 lost their
  // blend or were blended over zero, varying run to run.
  uint32_t rts = modification.pixel.color_targets_used;
  color_targets_written_out = rts;
  uint32_t shader_blended_rts = 0;
  uint32_t rt;
  while (xe::bit_scan_forward(rts, &rt)) {
    rts &= ~(UINT32_C(1) << rt);
    if (MetalRenderTargetCache::IsFixed16Format(
            regs.Get<reg::RB_COLOR_INFO>(
                    reg::RB_COLOR_INFO::rt_register_indices[rt])
                .color_format)) {
      modification.pixel.host_render_target_fixed16 = 1;
    }
    if (NeedsShaderBlend(regs, rt, normalized_color_mask)) {
      shader_blended_rts |= UINT32_C(1) << rt;
    }
  }
  if (shader_blended_rts) {
    modification.pixel.host_render_target_feedback = 1;
    modification.pixel.color_targets_used = shader_blended_rts;
  }

  return modification;
}

MetalRenderTargetCache::PassFormats MetalPipelineCache::GetPassFormats() const {
  const MetalRenderTargetCache& cache =
      *command_processor_.render_target_cache_;
  return cache.pass_descriptor()
             ? cache.pass_formats()
             : MetalRenderTargetCache::PassFormats(cache.GetCurrentTextures());
}

void MetalPipelineCache::PopulatePipelineCompileRequest(
    const RegisterFile& regs, MetalRenderTargetCache::PassFormats formats,
    PipelineCompileRequest& request) {
  const auto [vertex_translation, pixel_translation] = request.translations;

  // Record the guest ucode alongside the pipeline that uses it, so the next run
  // has something to rebuild from.
  if (storage_writer_.is_active()) {
    for (const MetalShader::MetalTranslation* translation :
         request.translations) {
      if (!translation) {
        continue;
      }
      Shader& shader = translation->shader();
      if (shader.try_set_ucode_storage_index(storage_writer_.storage_index())) {
        storage_writer_.QueueShaderWrite(&shader);
        shader_storage_flush_needed_ = true;
      }
    }
  }

  PipelineDescription& description = request.description;
  description.vertex_shader_hash =
      vertex_translation->shader().ucode_data_hash();
  description.vertex_shader_modification = vertex_translation->modification();
  const SpirvShaderTranslator::Modification vertex_mod(
      vertex_translation->modification());
  if (Shader::IsHostVertexShaderTypeDomain(
          vertex_mod.vertex.host_vertex_shader_type)) {
    description.kind = PipelineKind::kPatchTessellation;
    description.tessellation_mode = vertex_mod.vertex.tessellation_mode;
    description.host_vertex_shader_type =
        vertex_mod.vertex.host_vertex_shader_type;
  }
  if (pixel_translation) {
    description.pixel_shader_hash =
        pixel_translation->shader().ucode_data_hash();
    description.pixel_shader_modification = pixel_translation->modification();
  }
  description.sample_count = formats.sample_count;
  description.depth_format = uint32_t(formats.depth);
  description.stencil_format = uint32_t(formats.stencil);
  if (pixel_translation) {
    description.normalized_color_mask =
        command_processor_.render_target_cache_->draw_color_write_mask();
  }
  const SpirvShaderTranslator::Modification pixel_mod(
      description.pixel_shader_modification);
  for (uint32_t i = 0; i < 4; ++i) {
    description.color_formats[i] = uint32_t(formats.color[i]);
    // Unwritten targets share one key regardless of the blend registers.
    if (formats.color[i] == MTL::PixelFormatInvalid ||
        !(description.normalized_color_mask & (0xFu << (i * 4)))) {
      continue;
    }
    description.blendcontrol[i] =
        regs.Get<reg::RB_BLENDCONTROL>(
                reg::RB_BLENDCONTROL::rt_register_indices[i])
            .value;
    if (pixel_mod.pixel.host_render_target_feedback) {
      description.shader_blend_mask |=
          pixel_mod.pixel.color_targets_used & (1u << i);
    }
  }
  description.vertex_fetch_states_specialized =
      UsesFetchStateConstants(vertex_translation);
  description.fragment_fetch_states_specialized =
      UsesFetchStateConstants(pixel_translation);
  description.finite_multiply_enabled = true;
  for (bool is_pixel : {false, true}) {
    if (!description.FetchStatesSpecialized(is_pixel)) {
      continue;
    }
    const MetalShader::MetalTranslation* translation =
        request.translations[is_pixel];
    if (GetArithmetic(translation->shader()).finite_multiply_inputs) {
      description.finite_multiply_one_sided = true;
    }
    const auto& constants = translation->shader().constant_register_map();
    for (uint32_t i = 0; i < std::size(constants.bool_bitmap); ++i) {
      description.bool_constants[is_pixel][i] =
          regs.values[XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031 + i] &
          constants.bool_bitmap[i];
    }
    // With dynamic loop constants, the loop buffer supplies these words, and
    // their values must not split the pipeline key.
    uint32_t loops =
        translation->dynamic_loop_constants() ? 0 : constants.loop_bitmap;
    uint32_t i;
    while (xe::bit_scan_forward(loops, &i)) {
      loops &= ~(UINT32_C(1) << i);
      description.loop_constants[is_pixel][i] =
          regs.values[XE_GPU_REG_SHADER_CONSTANT_LOOP_00 + i];
    }
  }
  UpdateDescriptionConstants(regs, request);
  if (!pixel_translation && NeedsExactFloatDepthBias(regs)) {
    SpirvShaderTranslator::Modification depth_modification;
    depth_modification.pixel.depth_stencil_mode =
        SpirvShaderTranslator::Modification::DepthStencilMode::kPolygonOffset;
    description.pixel_shader_modification = depth_modification.value;
  }
}

bool MetalPipelineCache::UpdateDescriptionConstants(
    const RegisterFile& regs, PipelineCompileRequest& request,
    bool fetch_constants, std::array<bool, 2> float_constants) const {
  PipelineDescription& description = request.description;
  bool changed = false;
  auto set = [&changed](uint32_t& to, uint32_t value) {
    changed |= to != value;
    to = value;
  };
  for (bool pixel : {false, true}) {
    if (!description.FetchStatesSpecialized(pixel)) {
      continue;
    }
    const Shader& shader = request.translations[pixel]->shader();
    auto& to = description.finite_multiply_state[pixel];
    if (fetch_constants) {
      for (const Shader::TextureBinding& binding : shader.texture_bindings()) {
        const TextureCache::FetchDecode& decode =
            command_processor_.texture_cache_->GetFetchDecode(
                binding.fetch_constant);
        set(description.texture_scale_bits[pixel][binding.fetch_constant],
            decode.integer_scale_bits);
        set(description.texture_decode_bits[pixel][binding.fetch_constant],
            decode.swizzled_signs |
                (uint32_t(decode.fetch.exp_adjust) & 0x3F) << 8 |
                (decode.level_independent ? kDecodeLevelIndependent : 0));
      }
      set(to[0], GetNonFiniteTextures(shader, regs));
    }
    // Bit 0 is whether a float constant is not finite, the rest are the
    // DrawExactAnalysis flags.
    set(to[1], (float_constants[pixel] ? HasNonFiniteConstants(shader, regs)
                                       : to[1] & 1) |
                   (!pixel && draw_exact_shader_ == &shader
                        ? draw_exact_key_flags_ << 1
                        : 0));
  }
  if (fetch_constants && description.vertex_fetch_states_specialized) {
    uint32_t
        endians[SpirvShaderTranslator::kVertexFetchEndianBindingCount * 4] = {};
    static_assert(sizeof(endians) == sizeof(description.vertex_fetch_endians));
    for (const Shader::VertexBinding& binding :
         request.translations[0]->shader().vertex_bindings()) {
      const uint32_t i = binding.fetch_constant;
      endians[i >> 4] |=
          (regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 2 * i + 1] & 3)
          << (2 * (i & 15));
    }
    for (size_t i = 0; i < std::size(endians); ++i) {
      set(description.vertex_fetch_endians[i], endians[i]);
    }
  }
  return changed;
}

MTL::Function* MetalPipelineCache::GetExactFloatDepthBiasFunction() {
  std::lock_guard<std::mutex> lock(functions_mutex_);
  if (exact_float_depth_bias_function_) {
    return exact_float_depth_bias_function_.get();
  }
  auto translator = guest_spirv_shader_cache_->CreateWorkerTranslator();
  std::vector<uint8_t> metallib;
  if (MetalShader::Compile(translator->CreateDepthOnlyFragmentShader(
                               SpirvShaderTranslator::Modification::
                                   DepthStencilMode::kPolygonOffset),
                           {}, 0, metallib)) {
    exact_float_depth_bias_function_ = NewFunction(metallib);
  }
  return exact_float_depth_bias_function_.get();
}

MTL::RenderPipelineState* MetalPipelineCache::GetOrCreatePipelineState(
    const MetalShader::MetalTranslation* vertex_translation,
    const MetalShader::MetalTranslation* pixel_translation,
    const RegisterFile& regs, PipelineCompileStatus* compile_status_out) {
  *compile_status_out = PipelineCompileStatus::kReady;
  const auto& cp = command_processor_;
  auto& last = last_pipeline_lookup_;
  const bool reuse =
      last.pipeline && cp.render_target_cache_->pass_descriptor() &&
      vertex_translation == last.request.translations[0] &&
      pixel_translation == last.request.translations[1] &&
      cp.state_register_changes_ == last.state_register_changes &&
      cp.render_target_cache_->pass_formats() == last.formats;
  if (reuse) {
    // Keep the updated description even if a constant changes the key.
    const auto floats = cp.float_constant_changes_;
    const bool changed =
        (cp.fetch_constant_changes_ != last.fetch_constant_changes ||
         floats != last.float_constant_changes ||
         draw_exact_key_flags_ != last.draw_exact_key_flags) &&
        UpdateDescriptionConstants(
            regs, last.request,
            cp.fetch_constant_changes_ != last.fetch_constant_changes,
            {floats[0] != last.float_constant_changes[0],
             floats[1] != last.float_constant_changes[1]});
    last.fetch_constant_changes = cp.fetch_constant_changes_;
    last.float_constant_changes = floats;
    last.draw_exact_key_flags = draw_exact_key_flags_;
    if (!changed) {
      return last.pipeline;
    }
    last.pipeline = nullptr;
  }

  PipelineCompileRequest request =
      reuse ? last.request : PipelineCompileRequest{};
  if (!reuse) {
    request.translations = {vertex_translation, pixel_translation};
    PopulatePipelineCompileRequest(regs, GetPassFormats(), request);
  }
  request.pipeline_key = request.description.GetHash();
  if (MTL::RenderPipelineState* built =
          FindBuiltPipelineState(request.pipeline_key)) {
    if (cp.render_target_cache_->pass_descriptor()) {
      last = {request,
              cp.state_register_changes_,
              cp.fetch_constant_changes_,
              cp.float_constant_changes_,
              draw_exact_key_flags_,
              cp.render_target_cache_->pass_formats(),
              built};
    }
    return built;
  }

  if (request.description.finite_multiply_state[0][1] & ~UINT32_C(1)) {
    // A pipeline for what the draws of the vertex shader have proven. It's
    // never waited for: built behind the draws, and until it's there the draw
    // goes on as if nothing were proven, which is always right.
    if (MTL::RenderPipelineState* proven =
            AcquirePipelineState(request, PipelineUse::kBackground, nullptr)) {
      return proven;
    }
    request.description.finite_multiply_state[0][1] &= 1;
    request.pipeline_key = request.description.GetHash();
    if (MTL::RenderPipelineState* built =
            FindBuiltPipelineState(request.pipeline_key)) {
      return built;
    }
  }
  if (pixel_translation) {
    // The pipeline for this draw's finite multiply state and textures isn't
    // built. If one that expects less of them is (a set finite multiply bit
    // only takes a proof away and no texture has to be level independent, so
    // it's right for every draw), draw with it and build the exact one behind
    // the draws instead of waiting or using the placeholder.
    PipelineCompileRequest general_request = request;
    for (auto& bits : general_request.description.texture_decode_bits) {
      for (uint32_t& texture_bits : bits) {
        texture_bits &= ~kDecodeLevelIndependent;
      }
    }
    for (bool any_multiply : {false, true}) {
      if (any_multiply) {
        SetGeneralFiniteMultiplyState(general_request);
      }
      if (MTL::RenderPipelineState* general =
              FindBuiltPipelineState(general_request.description.GetHash())) {
        AcquirePipelineState(request, PipelineUse::kBackground, nullptr);
        return general;
      }
    }
  }
  // A pipeline with no pixel shader is quick to link and is what a placeholder
  // draw waits on, so it is built here rather than queued.
  return AcquirePipelineState(request, PipelineUse::kDraw, compile_status_out);
}

bool MetalPipelineCache::BuildPipelineForPass(
    const MetalShader::MetalTranslation* vertex_translation,
    const MetalShader::MetalTranslation* pixel_translation,
    const RegisterFile& regs,
    const MetalRenderTargetCache::RenderPassTextures& textures) {
  PipelineCompileRequest request;
  request.translations = {vertex_translation, pixel_translation};
  PopulatePipelineCompileRequest(
      regs, MetalRenderTargetCache::PassFormats(textures), request);
  // The one for what the draws have proven is never waited for.
  request.description.finite_multiply_state[0][1] &= 1;
  request.pipeline_key = request.description.GetHash();
  return AcquirePipelineState(request, PipelineUse::kBackground, nullptr);
}

MTL::RenderPipelineState* MetalPipelineCache::AcquirePipelineState(
    const PipelineCompileRequest& request, PipelineUse use,
    PipelineCompileStatus* compile_status_out) {
  SCOPE_profile_cpu_f("gpu");
  const bool draw = use == PipelineUse::kDraw;
  const bool allow_async =
      use == PipelineUse::kStorage ||
      (cvars::async_shader_compilation && (!draw || request.translations[1]));
  const CompilePriority priority =
      request.translations[1]
          ? (draw ? kPriorityDraw : kPriorityStored)
          : (draw ? kPriorityDrawDepthOnly : kPriorityStoredDepthOnly);
  const uint64_t key = request.pipeline_key;
  std::unique_lock<std::mutex> lock(async_compile_mutex_);
  PipelineEntry& entry = pipelines_[key];
  if (entry.status == PipelineCompileStatus::kNotQueued) {
    if (use != PipelineUse::kStorage && storage_writer_.is_active() &&
        // This synthetic fragment has no guest microcode to reconstruct at
        // cache warm-up. Keep its PSO in memory and rebuild it on demand.
        (request.description.pixel_shader_hash ||
         !request.description.pixel_shader_modification) &&
        // A memexport format profile slot is a bounded, session-scoped pool
        // index. Persisting it would let the next launch replay this
        // modification with no guard that the slot still denotes the same
        // format words, and translations are never evicted once created. Guest
        // microcode is still stored, so these pipelines rebuild normally.
        !SpirvShaderTranslator::Modification(
             request.description.vertex_shader_modification)
             .vertex.memexport_format_specialized) {
      // Recorded before creation, so one that fails on this driver is still
      // described for another. Replay would re-record what it just read.
      PipelineStoredDescription stored;
      stored.description = request.description;
      stored.description_hash = key;
      storage_writer_.QueuePipelineWrite(stored);
      pipeline_storage_flush_needed_ = true;
    }
    entry.status = PipelineCompileStatus::kPending;
    entry.priority = priority;
    if (allow_async) {
      compile_activity.queued.fetch_add(1, std::memory_order_relaxed);
      creation_queue_.PushUnordered(request, priority);
    } else {
      lock.unlock();
      NS::SharedPtr<MTL::RenderPipelineState> pipeline =
          CreatePipelineState(request);
      lock.lock();
      entry.status = pipeline ? PipelineCompileStatus::kReady
                              : PipelineCompileStatus::kFailed;
      entry.pipeline = std::move(pipeline);
    }
  } else if (entry.status == PipelineCompileStatus::kPending) {
    if (!allow_async) {
      // Most likely queued by the storage load, behind the rest of the rebuild.
      lock.unlock();
      creation_queue_.Expedite(IsPipelineTask(key),
                               &guest_spirv_shader_cache_->translator());
      lock.lock();
    } else if (entry.priority < priority) {
      entry.priority = priority;
      creation_queue_.Promote(IsPipelineTask(key), priority);
    }
  }
  if (entry.status == PipelineCompileStatus::kPending) {
    if (draw) {
      last_pending_pipeline_key_ = key;
    } else if (use == PipelineUse::kStorage &&
               entry.storage_load != compile_activity.storage_generation) {
      entry.storage_load = compile_activity.storage_generation;
      --storage_pipelines_unqueued_;
    }
  }
  if (compile_status_out) {
    *compile_status_out = entry.status;
  }
  return entry.pipeline.get();
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
