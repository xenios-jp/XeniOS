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
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "xenia/gpu/frame_effects.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/scene_info.h"

#include "third_party/metal-cpp/Metal/Metal.hpp"

namespace xe {
namespace gpu {
namespace metal {

// Runs the drawing steps a title's patch file adds to its frame (FrameEffects):
// follows the copies the title makes, and has the steps encoded before or after
// them. A title drawing several views, as with two players, makes the copies
// once for each, and each view has textures of its own.
class MetalFrameEffects {
 public:
  MetalFrameEffects(MTL::Device* device, FrameEffects effects,
                    const SceneInfo& scene);
  ~MetalFrameEffects();

  // Before a draw. Whether steps are due.
  bool OnDraw(const RegisterFile& regs) {
    if (!has_view_ || has_views_) {
      FindCamera(regs);
    }
    return OnSwapDue();
  }
  // Before a copy. Whether steps are due.
  bool OnCopy(const RegisterFile& regs);
  void OnSwap();

  // Whether the view's textures were made since the last clear. Steps can read
  // them before the first one writes them.
  bool NeedsClear() const { return views_[view_index_].needs_clear; }
  void ClearNewTextures(MTL::CommandBuffer* command_buffer);

  // Whether there's anything to do before the next draw step that's due, or at
  // all if there's none, with a compute encoder.
  bool HasKernelsDue() const;
  // Where that reads guest memory.
  template <typename Function>
  void ForEachGuestRange(Function function) const {
    for (const Source& source : sources_) {
      if (source.is_wanted) {
        function(source.address, source.pitch * source.height *
                                     (source.constants.kind == 4 ? 8 : 4));
      }
    }
  }
  // What "depth_target" holds times this is the depth as in the "depth"
  // picture.
  void SetDepthTargetScale(float scale) { depth_target_scale_ = scale; }
  // `colors`: the title's 4 color targets, then its depth target.
  void EncodeKernels(MTL::ComputeCommandEncoder* encoder,
                     MTL::Buffer* guest_memory, MTL::Texture* const* colors,
                     const RegisterFile& regs);
  bool HasDrawDue() const { return !due_.empty() && due_.front()->is_draw; }
  // In a pass with the title's color targets. Takes it off the list whether it
  // could be drawn or not.
  bool EncodeDraw(MTL::RenderCommandEncoder* encoder,
                  MTL::RenderPassDescriptor* pass, const RegisterFile& regs);

  // Whether the effects make an HDR picture, and whether they should: only
  // while the screen shows it, as it's of no use otherwise.
  bool MakesHdr() const { return hdr_texture_ >= 0; }
  void SetWantsHdr(bool wants) { wants_hdr_ = wants && hdr_texture_ >= 0; }
  // Before OnSwap: the HDR picture made in this frame, or nullptr. It stays as
  // it is until the steps of the next frame.
  MTL::Texture* TakeHdr();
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
    for (size_t i = 0; i < effects_.replaces.size(); ++i) {
      const FrameEffects::Replace& replace = effects_.replaces[i];
      if (replace.fetch != fetch ||
          std::ranges::find(replace.shaders, pixel_shader) ==
              replace.shaders.end()) {
        continue;
      }
      replace_seen_[i] = frame_;
      if (!replace.title.empty()) {
        replace_titles_[i] = NS::RetainPtr(title);
      }
      if (replace_frames_[i] == frame_ && replace_textures_[i]) {
        replaced = replace_textures_[i].get();
      }
    }
    return replaced;
  }

  // At the swap: whether steps after the last copy, with no draw after it, are
  // due now.
  bool OnSwapDue() {
    if (after_ >= 0) {
      AddDue(std::exchange(after_, -1), FrameEffects::Step::When::kAfter);
    }
    return !due_.empty();
  }

 private:
  struct Constants {
    // Columns, as Metal has them: camera * position.
    float camera[16];
    float inverse[16];
    float last_camera[16];
    // From the world to the view: x right, y up, z towards the camera.
    float view[16];
    float last_view[16];
    float eye[4];
    // x = (right * scale.x / distance + scale.z), and so for y: from -1 to 1.
    float scale[4];
    float size[2];
    // distance = distance[1] / (depth - distance[0]).
    float distance[2];
    uint32_t index;
    uint32_t has_last;
    float held_depth;
    float held_distance;
    // Of the textures of the step.
    float texture_size[2];
    float depth_target_scale;
    uint32_t padding;
    float constants[FrameEffects::kMaxConstants][4];
  };
  static_assert(sizeof(Constants) % 16 == 0);
  struct ReadConstants {
    uint32_t pitch;
    uint32_t endian;
    uint32_t kind;
    uint32_t swap;
  };
  // What's in guest memory of a picture.
  struct Source {
    uint32_t address = 0;
    uint32_t pitch = 0;
    uint32_t height = 0;
    ReadConstants constants = {};
    MTL::PixelFormat format = MTL::PixelFormatInvalid;
    // Copied, and not read into a texture yet.
    bool is_wanted = false;
  };
  struct Camera {
    float rows[16];
    float viewport[6];
    uint32_t width;
    uint32_t height;
  };
  // Of a part of the screen.
  struct View {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<NS::SharedPtr<MTL::Texture>> pictures;
    std::vector<NS::SharedPtr<MTL::Texture>> textures;
    Constants constants = {};
    uint32_t last_frame = 0;
    bool has_constants = false;
    bool needs_clear = false;
  };
  struct Library;

  void AddDue(int picture, FrameEffects::Step::When when);
  void FindCamera(const RegisterFile& regs);
  bool Matches(const RegisterFile& regs, size_t picture) const;
  bool SetUpView();
  bool SetUpConstants(View& view);
  void TakeConstants(View& view, const RegisterFile& regs);
  MTL::Texture* GetTexture(std::string_view name, MTL::Texture* const* colors);
  // After a step: notes the textures it wrote that draws read instead of the
  // title's.
  void NoteReplaced(const FrameEffects::Step& step);

  MTL::Device* device_;
  FrameEffects effects_;
  SceneInfo scene_;
  std::shared_ptr<Library> library_;

  // Which pictures the steps read.
  std::vector<bool> is_picture_read_;
  // By the steps that make the HDR picture.
  std::vector<bool> is_picture_read_for_hdr_;
  int hdr_texture_ = -1;
  NS::SharedPtr<MTL::Texture> ramp_;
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
  // The pictures whose steps have been done, by when they are.
  std::array<uint32_t, 3> done_ = {};
  std::vector<Source> sources_;
  std::vector<const FrameEffects::Step*> due_;

  std::array<View, 4> views_;
  // Of each FrameEffects::Replace: the frame in which its texture was written
  // (of the first view, when there's one), that texture, and the title's own.
  std::vector<uint32_t> replace_frames_;
  // The last frame with a draw that could read it.
  std::vector<uint32_t> replace_seen_;
  std::vector<NS::SharedPtr<MTL::Texture>> replace_textures_;
  std::vector<NS::SharedPtr<MTL::Texture>> replace_titles_;
  uint32_t replace_generation_ = 0;
  float depth_target_scale_ = 1.0f;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_FRAME_EFFECTS_H_
