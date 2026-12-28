/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_SHADER_H_
#define XENIA_GPU_METAL_METAL_SHADER_H_

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "xenia/gpu/spirv_shader.h"
#include "xenia/gpu/spirv_shader_translator.h"
#include "xenia/ui/metal/metal_api.h"

namespace xe {
namespace gpu {
namespace metal {

// The DrawExactAnalysis flags every draw of a vertex shader has had. Only for
// the thread that draws.
class ProvenDrawFlags {
 public:
  // Draws in a row that must agree before their flags key pipelines.
  static constexpr uint32_t kSettledDraws = 32;

  uint32_t Evaluate(const SpirvShaderTranslator::DrawExactAnalysis& analysis,
                    const uint32_t* constants, double index_bound,
                    float* estimates);

  // The flags pipelines are keyed by after a draw that proved |draw_flags|.
  // They only ever lose bits.
  uint32_t NoteDraw(uint32_t draw_flags) {
    if (flags_ & ~draw_flags) {
      flags_ &= draw_flags;
      settled_draws_ = 0;
    } else if (settled_draws_ < kSettledDraws) {
      ++settled_draws_;
    }
    return settled_draws_ >= kSettledDraws ? flags_ : 0;
  }

  // What the draws of the shader had proven when a pipeline of it was stored:
  // settled already.
  void NoteStored(uint32_t stored_flags) {
    flags_ &= stored_flags;
    settled_draws_ = kSettledDraws;
  }

  bool empty() const { return !flags_; }

 private:
  struct Input {
    uint32_t index;
    uint32_t bits;
  };
  std::vector<Input> inputs_;
  double proven_bound_ = -2.0;
  uint32_t flags_ = UINT32_MAX;
  uint32_t settled_draws_ = 0;
};

// Metal guest shader compiled directly from SPIR-V to Apple AIR by spirv2air.
// Resources follow the bindless top-level argument buffer and descriptor heap
// layout in spirv2air/docs/bindings.md (bound by MetalArgumentBinder).
class MetalShader : public SpirvShader {
 public:
  using SpirvShader::SpirvShader;

  enum class CompileStatus : uint8_t {
    kNotQueued,
    kPending,
    kReady,
    kFailed,
  };

  // Compiles SPIR-V to a Metal library with one function, named "main", with
  // the uint4 values |states| of the fetch state constants compiled in, that
  // may read the color attachments in |color_fetch_mask|.
  static bool Compile(const std::vector<uint8_t>& spirv,
                      const std::vector<uint32_t>& states,
                      uint32_t color_fetch_mask,
                      std::vector<uint8_t>& metallib_out);

  class MetalTranslation : public SpirvTranslation {
   public:
    MetalTranslation(MetalShader& shader, uint64_t modification)
        : SpirvTranslation(shader, modification) {}

    void SetDynamicLoopConstants(bool dynamic) {
      dynamic_loop_constants_ = dynamic;
    }
    bool dynamic_loop_constants() const { return dynamic_loop_constants_; }
    // Set by the thread that translates it.
    CompileStatus compile_status() const {
      return compile_status_.load(std::memory_order_acquire);
    }
    void set_compile_status(CompileStatus status) {
      compile_status_.store(status, std::memory_order_release);
    }

   private:
    std::atomic<CompileStatus> compile_status_{CompileStatus::kNotQueued};
    bool dynamic_loop_constants_ = false;
  };

  // What MetalPipelineCache::GetArithmetic works out for the first thread that
  // asks.
  struct Arithmetic {
    std::once_flag once;
    SpirvShaderTranslator::DrawExactAnalysis draw_exact;
    // SpirvShaderTranslator::FiniteMultiplyAnalysis::dynamic_inputs and
    // direct_constants.
    uint64_t finite_multiply_inputs = 0;
    uint64_t finite_multiply_constants[4] = {};
  };
  Arithmetic& arithmetic() const { return arithmetic_; }
  ProvenDrawFlags& proven_draw_flags() { return proven_draw_flags_; }

 protected:
  Translation* CreateTranslationInstance(uint64_t modification) override;

 private:
  mutable Arithmetic arithmetic_;
  ProvenDrawFlags proven_draw_flags_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_SHADER_H_
