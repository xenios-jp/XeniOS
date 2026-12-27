/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#ifndef XENIA_GPU_METAL_METAL_FRAME_EFFECTS_H_
#define XENIA_GPU_METAL_METAL_FRAME_EFFECTS_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <simd/simd.h>

#include "xenia/gpu/frame_effects.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/scene_info.h"

#include "third_party/metal-cpp/Metal/Metal.hpp"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;

struct SceneViewport {
  float viewport[6];
  uint32_t width, height;

  bool Read(const RegisterFile& regs) {
    const auto transform = regs.Get<reg::PA_CL_VTE_CNTL>();
    if (!transform.vport_x_scale_ena || !transform.vport_y_scale_ena) {
      return false;
    }
    for (int i = 0; i < 6; ++i) {
      viewport[i] = regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE + i);
    }
    if (!transform.vport_z_scale_ena) {
      viewport[4] = 1.0f;
    }
    if (!transform.vport_z_offset_ena) {
      viewport[5] = 0.0f;
    }
    width = uint32_t(std::lround(std::abs(viewport[0]) * 2.0f));
    height = uint32_t(std::lround(std::abs(viewport[2]) * 2.0f));
    return true;
  }

  void Apply(double* m) const {
    // The corners of the picture at -1 and 1, and the depth as it's in memory.
    for (int i = 0; i < 4; ++i) {
      const double w = m[12 + i];
      m[i] = m[i] * viewport[0] * 2.0 / width +
             w * (viewport[1] * 2.0 / width - 1.0);
      m[4 + i] = -m[4 + i] * viewport[2] * 2.0 / height +
                 w * (1.0 - viewport[3] * 2.0 / height);
      m[8 + i] = m[8 + i] * viewport[4] + w * viewport[5];
    }
  }
};

// Runs the drawing steps a title's patch file adds to its frame (FrameEffects):
// follows the copies the title makes, and encodes the steps before or after
// them. A title drawing several views, as with two players, makes the copies
// once for each, and each view has textures of its own.
class MetalFrameEffects {
 public:
  MetalFrameEffects(MTL::Device* device, FrameEffects effects,
                    const SceneInfo& scene);

  // Before a draw. Whether steps are due.
  bool OnDraw(const RegisterFile& regs) {
    if (!has_view_ || has_views_) {
      FindCamera(regs);
    }
    return OnSwapDue();
  }
  // Before a copy. Whether steps are due.
  bool OnCopy(const RegisterFile& regs);
  // At the swap: whether steps after the last copy, with no draw after it, are
  // due now.
  bool OnSwapDue() {
    if (after_ >= 0) {
      const int picture = std::exchange(after_, -1);
      sources_[picture].is_wanted =
          std::ranges::any_of(steps_, [&](const Step& step) {
            return (!step.info->is_hdr || wants_hdr_) &&
                   Reads(step, size_t(picture));
          });
      AddDue(picture, FrameEffects::Step::When::kAfter);
    }
    return !due_.empty();
  }
  // Encodes the steps that are due.
  void Run(MetalCommandProcessor& command_processor);
  // Ends the frame. Returns the HDR picture made in it, or nullptr, which stays
  // as it is until the steps of the next frame. One is made there only if it's
  // wanted: it's of no use unless the screen shows it.
  MTL::Texture* OnSwap(bool wants_hdr = false);

  // Whether the effects make an HDR picture.
  bool MakesHdr() const { return hdr_slot_ != SIZE_MAX; }
  // The title's output ramp (its 128 PWL entries for each of r, g and b), for
  // steps that read "ramp": 1024 texels wide, from the front buffer's value to
  // what a normal screen gets.
  void SetRamp(const reg::DC_LUT_PWL_DATA* pwl);
  // Changes whenever what draws read instead may have.
  uint32_t replace_generation() const { return replace_generation_; }
  // For a draw's texture fetch: what the effects have it read instead
  // (FrameEffects::Replace), or nullptr. The title's own is kept for the steps
  // that read it.
  MTL::Texture* Replace(uint64_t pixel_shader, uint32_t fetch,
                        MTL::Texture* title) {
    MTL::Texture* replaced = nullptr;
    for (size_t i = 0; i < replaced_.size(); ++i) {
      const FrameEffects::Replace& replace = effects_.replaces[i];
      if (replace.fetch != fetch ||
          std::ranges::find(replace.shaders, pixel_shader) ==
              replace.shaders.end()) {
        continue;
      }
      replaced_[i].seen = frame_;
      if (!replace.title.empty()) {
        shared_[i] = NS::RetainPtr(title);
      }
      if (replaced_[i].written == frame_) {
        replaced = replaced_[i].texture.get();
      }
    }
    return replaced;
  }

 private:
  struct Constants {
    // From the world to the view: x right, y up, z towards the camera.
    simd_float4x4 view;
    simd_float4 eye;
    // x = (right * scale.x / distance + scale.z), and so for y: from -1 to 1.
    simd_float4 scale;
    simd_float2 size;
    // distance = distance[1] / (depth - distance[0]).
    simd_float2 distance;
    uint32_t index;
    float held_depth;
    float held_distance;
    float depth_target_scale;
    // Of the first texture the step writes.
    simd_float2 texture_size;
    simd_float4 constants[FrameEffects::kMaxConstants];
  };
  // Where the title copied a picture to, in guest memory.
  struct Source {
    uint32_t address = 0;
    uint32_t pitch = 0;
    uint32_t height = 0;
    xenos::TextureFormat format = xenos::TextureFormat::k_8_8_8_8;
    xenos::Endian endianness = xenos::Endian::kNone;
    bool is_swapped = false;
    // Copied, and not into a texture of the view's yet.
    bool is_wanted = false;
  };
  struct Camera : SceneViewport {
    double rows[16];
  };
  // Of a part of the screen.
  struct View {
    uint32_t width = 0;
    uint32_t height = 0;
    // The pictures, then the textures of the effects.
    std::vector<NS::SharedPtr<MTL::Texture>> textures;
    Constants constants = {};
    bool has_constants = false;
    // Steps can read the textures before the first one writes them.
    bool needs_clear = false;
  };
  struct Step {
    const FrameEffects::Step* info;
    int picture;
    // What it reads, then what it writes (GetTexture).
    std::vector<size_t> slots;

    bool Writes(size_t slot) const {
      return std::find(slots.begin() + info->reads.size(), slots.end(), slot) !=
             slots.end();
    }
  };
  // For each FrameEffects::Replace.
  struct Replaced {
    // Its texture, if it's a cube.
    size_t slot = SIZE_MAX;
    // The last frames with a draw that could read it, and with a step that
    // wrote it.
    uint32_t seen = 0;
    uint32_t written = 0;
    NS::SharedPtr<MTL::Texture> texture;
  };
  struct Library;

  void AddDue(int picture, FrameEffects::Step::When when);
  void FindCamera(const RegisterFile& regs);
  bool Matches(const RegisterFile& regs, size_t picture) const;
  bool Reads(const Step& step, size_t picture) const {
    const auto end = step.slots.begin() + step.info->reads.size();
    return std::find(step.slots.begin(), end, picture) != end;
  }
  bool SetUpView();
  NS::SharedPtr<MTL::Texture> NewTexture(const std::string& name,
                                         MTL::PixelFormat format,
                                         uint32_t width, uint32_t height,
                                         bool is_cube = false) const;
  // `targets`: the title's 4 color targets, then its depth target.
  MTL::Texture* GetTexture(size_t slot, MTL::Texture* const* targets) const;
  void CopyPicture(MetalCommandProcessor& command_processor, size_t index);
  void EncodeKernels(MetalCommandProcessor& command_processor);
  void EncodeDraw(MetalCommandProcessor& command_processor, const Step& step);

  MTL::Device* device_;
  FrameEffects effects_;
  SceneInfo scene_;
  std::shared_ptr<Library> library_;
  std::vector<Step> steps_;
  size_t hdr_slot_ = SIZE_MAX;
  bool uses_ramp_ = false;
  std::array<uint32_t, 128 * 3> ramp_data_ = {};
  bool wants_hdr_ = false;
  bool has_hdr_ = false;

  uint32_t frame_ = 2;
  // Whether the last frame had more than one view. Their cameras differ.
  bool has_views_ = false;

  // This frame.
  uint32_t view_index_ = 0;
  bool has_view_ = false;
  bool has_camera_ = false;
  Camera camera_ = {};
  // The last picture copied, and it again until the next draw or other copy.
  int current_ = -1;
  int after_ = -1;
  std::vector<Source> sources_;
  std::vector<const Step*> due_;

  std::array<View, 4> views_;
  // The title's own texture of each FrameEffects::Replace, then the ramp.
  std::vector<NS::SharedPtr<MTL::Texture>> shared_;
  std::vector<Replaced> replaced_;
  uint32_t replace_generation_ = 0;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_FRAME_EFFECTS_H_
