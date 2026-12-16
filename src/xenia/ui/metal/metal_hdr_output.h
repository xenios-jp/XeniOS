/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_METAL_METAL_HDR_OUTPUT_H_
#define XENIA_UI_METAL_METAL_HDR_OUTPUT_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include "third_party/metal-cpp/Metal/Metal.hpp"

#ifdef __OBJC__
@class CAMetalLayer;
#else
typedef struct objc_object CAMetalLayer;
typedef struct objc_object* id;
#endif

namespace xe {
namespace ui {
namespace metal {

// Shows a title's picture brighter than white where its patch makes an HDR
// picture for it and the screen can (EDR). Nothing of it is made or changed
// otherwise: the layer stays as it was, in 8 bits.
//
// The HDR picture (MetalFrameEffects::TakeHdr) is RGBA16Float, of the guest's
// finished picture, and says for each pixel how the screen shows it:
// - rgb: log2 of the gain, light = (finished + kOffset) * gain - kOffset, in
//   linear light where 1 is white, up to kReference times white.
// - a: the finished picture's luma as a normal screen gets it (sRGB-coded),
//   which fits the gain to a picture of another size: enlarged by MetalFX.
// The gain is 1 where the finished picture is as it should be, such as for
// the 2D over the world, so those stay exactly as on a normal screen.
// What's above white is fitted to what the screen has, as it changes.
class MetalHdrOutput {
 public:
  static constexpr float kOffset = 1.0f / 64.0f;
  static constexpr float kReference = 8.0f;
  static constexpr uint32_t kSlots = 3;

  explicit MetalHdrOutput(MTL::Device* device);
  ~MetalHdrOutput();

  // The view (NSView or UIView) whose screen the layer is on.
  void SetView(id view);

  // Paint thread, before a drawable is taken. Whether to show HDR now. It
  // switches the layer, which takes effect with its next drawable.
  bool Update(CAMetalLayer* layer, bool wanted);
  // With painting stopped, as the layer is connected, disconnected or the
  // presenter goes: puts it back to the 8-bit format, the colorspace and no
  // EDR if this or an earlier presenter (of the title before) left it for HDR.
  void Reset(CAMetalLayer* layer);
  // For the frame painted.
  bool is_on() const { return is_on_.load(std::memory_order_relaxed); }
  // Of the layer now, eased.
  float headroom() const { return headroom_; }

  // In a refresh of the guest output: keeps a copy of the HDR picture for this
  // mailbox slot, or that there's none.
  void TakeGain(uint32_t slot, MTL::CommandQueue* queue, MTL::Texture* gain);
  // The copy for the slot, retained, or nullptr.
  std::shared_ptr<void> GetGain(uint32_t slot);

  // Draws the guest's picture into an RGBA16Float target: as
  // guest_output_bilinear, in linear light, with the gain.
  struct Draw {
    float rect_offset[2];
    float rect_size[2];
    int32_t output_offset[2];
    float output_size_inv[2];
  };
  bool EncodeDraw(id render_encoder, const Draw& draw, id picture, id gain);

 private:
  void Poll();
  bool EnsurePipeline();
  void SetLayer(CAMetalLayer* layer, bool hdr);

  MTL::Device* device_;
  id view_ = nullptr;
  // From the main thread.
  std::atomic<float> potential_{1.0f};
  std::atomic<float> current_{1.0f};
  std::atomic<bool> is_polling_{false};
  // On the main thread only.
  float logged_current_ = 0.0f;
  double last_poll_ = 0.0;
  double last_update_ = 0.0;

  std::mutex pipeline_mutex_;
  id pipeline_ = nullptr;  // id<MTLRenderPipelineState>
  id sampler_ = nullptr;   // id<MTLSamplerState>
  std::atomic<bool> is_pipeline_ready_{false};
  bool is_pipeline_started_ = false;

  CAMetalLayer* hdr_layer_ = nullptr;
  std::atomic<bool> is_on_{false};
  float headroom_ = 1.0f;

  std::mutex gains_mutex_;
  std::array<std::shared_ptr<void>, kSlots> gains_;
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_HDR_OUTPUT_H_
