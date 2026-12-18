/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_METAL_METAL_PRESENTER_H_
#define XENIA_UI_METAL_METAL_PRESENTER_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "xenia/ui/metal/metal_hdr_output.h"
#include "xenia/ui/metal/metal_provider.h"
#include "xenia/ui/presenter.h"
#include "xenia/ui/surface.h"

#ifdef __OBJC__
@class CAMetalLayer;
@protocol MTLCommandQueue;
@protocol MTLTexture;
#else
typedef struct objc_object CAMetalLayer;
typedef struct objc_object* id;
#endif

namespace xe {
namespace ui {
namespace metal {

class MetalProvider;

// Host ticks (mach_absolute_time) spent blocked in CAMetalLayer nextDrawable
// since launch, on whichever thread paints, for diagnostics.
inline std::atomic<uint64_t> drawable_wait_ticks{0};

class MetalGuestOutputRefreshContext final
    : public Presenter::GuestOutputRefreshContext {
 public:
  MetalGuestOutputRefreshContext(bool& is_8bpc_out_ref, id resource,
                                 uint32_t mailbox_index)
      : Presenter::GuestOutputRefreshContext(is_8bpc_out_ref),
        resource_(resource),
        mailbox_index_(mailbox_index) {}

  // The guest output Metal texture that the refresher should write to.
  // Initial state is undefined, refresher must write all pixels.
  id resource_uav_capable() const { return resource_; }
  void SetSubmissionId(uint64_t submission_id) {
    submission_id_ = submission_id;
  }
  uint64_t submission_id() const { return submission_id_; }
  uint32_t mailbox_index() const { return mailbox_index_; }

 private:
  id resource_;
  uint32_t mailbox_index_;
  uint64_t submission_id_ = 0;
};

class MetalUIDrawContext final : public UIDrawContext {
 public:
  MetalUIDrawContext(Presenter& presenter, uint32_t render_target_width,
                     uint32_t render_target_height,
                     id command_buffer,  // id<MTLCommandBuffer>
                     id render_encoder)  // id<MTLRenderCommandEncoder>
      : UIDrawContext(presenter, render_target_width, render_target_height),
        command_buffer_(command_buffer),
        render_encoder_(render_encoder) {}

  id command_buffer() const { return command_buffer_; }  // id<MTLCommandBuffer>
  id render_encoder() const {
    return render_encoder_;
  }  // id<MTLRenderCommandEncoder>

 private:
  id command_buffer_;  // id<MTLCommandBuffer>
  id render_encoder_;  // id<MTLRenderCommandEncoder>
};

class MetalPresenter : public Presenter {
 public:
  MetalPresenter(MetalProvider* provider,
                 HostGpuLossCallback host_gpu_loss_callback);
  ~MetalPresenter() override;

  bool Initialize();
  void Shutdown();

  Surface::TypeFlags GetSupportedSurfaceTypes() const override;
  bool CaptureGuestOutput(RawImage& image_out) override;

  double GetScreenHighestRefreshRate() override;

  // Turned on by the user's setting or by the running game's patch.
  static bool IsMetalFXOn();
  // Whether the device has MetalFX.
  bool SupportsMetalFX() const;
  // Anti-aliasing of the guest output by NVIDIA FXAA 3.11, after the gamma
  // ramp as on the other backends.
  enum class Fxaa { kOff, kNormal, kExtreme };

  // HDR output (MetalHdrOutput), which the running game's patch asks for by
  // making an HDR picture: whether it does, and whether the screen shows one
  // now, so the picture is made only then.
  void SetHdrWanted(bool wanted) {
    hdr_wanted_.store(wanted, std::memory_order_relaxed);
  }
  bool IsHdrOn() const { return hdr_ && hdr_->is_on(); }
  // In a refresh: the HDR picture of this output, or nullptr for none.
  void SetGuestOutputHdr(MetalGuestOutputRefreshContext& context,
                         MTL::Texture* gain);

  // Upscaling by the guest's renderer, from the pictures before too (cvar
  // patch_metalfx): whether it's wanted, and the size of the
  // guest's picture on the screen, or 0.
  bool WantsEnlarged() const;
  void GetUpscaleSize(uint32_t& width, uint32_t& height) const;
  // The size of the guest's picture on the screen, from any thread.
  void GetDrawnSize(uint32_t& width, uint32_t& height) const {
    const uint64_t size =
        guest_output_drawn_size_.load(std::memory_order_relaxed);
    width = uint32_t(size >> 32);
    height = uint32_t(size);
  }

  bool CopyTextureToGuestOutput(MTL::Texture* source_texture, id dest_texture,
                                uint32_t source_width, uint32_t source_height,
                                bool force_swap_rb, bool use_pwl_gamma_ramp,
                                uint32_t color_space, Fxaa fxaa,
                                uint64_t* submission_out = nullptr);

  bool UpdateGammaRamp(const void* table_data, size_t table_bytes,
                       const void* pwl_data, size_t pwl_bytes);

 protected:
  PaintResult PaintAndPresentImpl(bool execute_ui_drawers) override;

  SurfacePaintConnectResult ConnectOrReconnectPaintingToSurfaceFromUIThread(
      Surface& new_surface, uint32_t new_surface_width,
      uint32_t new_surface_height, bool was_paintable,
      bool& is_vsync_implicit_out) override;
  void DisconnectPaintingFromSurfaceFromUIThreadImpl() override;
  bool RefreshGuestOutputImpl(
      uint32_t mailbox_index, uint32_t frontbuffer_width,
      uint32_t frontbuffer_height,
      std::function<bool(GuestOutputRefreshContext& context)> refresher,
      bool& is_8bpc_out_ref) override;

 private:
  struct GuestOutputPaintConstants {
    float rect_offset[2];
    float rect_size[2];
    int32_t output_offset[2];
    float output_size_inv[2];
  };
  struct GuestOutputPaintConstantsFragment {
    int32_t output_offset[2];
    float output_size_inv[2];
  };
  // What draws the guest output to a drawable, for any picture of it.
  struct GuestOutputDraw {
    GuestOutputPaintConstants constants = {};
    GuestOutputPaintConstantsFragment fragment_constants = {};
    bool dither = false;
    uint32_t output_width = 0;
    uint32_t output_height = 0;
    // Where the picture is in the drawable, in its pixels.
    int32_t output_x = 0;
    int32_t output_y = 0;
  };

  bool LayOutGuestOutput(
      const GuestOutputProperties& guest_output_properties,
      const GuestOutputPaintConfig& guest_output_paint_config,
      uint32_t drawable_width, uint32_t drawable_height,
      uint32_t drawable_format, GuestOutputDraw& draw);
  // With the drawable's format, and the HDR picture if it has one.
  void EncodeGuestOutputDraw(id render_encoder_id, const GuestOutputDraw& draw,
                             id picture, uint32_t drawable_width,
                             uint32_t drawable_height, uint32_t drawable_format,
                             id hdr_gain = nullptr) const;
  static MetalHdrOutput::Draw GetHdrDraw(const GuestOutputDraw& draw);
  // Glass over the picture, made from it: rectangles in drawable pixels with
  // their corner radius, opacity and how much they darken it.
  struct GlassPiece {
    float rect[4];
    float params[4];
  };
  bool EnsureTouchGlassPipeline(uint32_t pixel_format);
  // The glass under the touch controls (metal_touch_glass.h).
  void EncodeTouchGlass(id render_encoder_id, const GuestOutputDraw& draw,
                        id picture, uint32_t drawable_width,
                        uint32_t drawable_height, uint32_t drawable_format);
#if !XE_PLATFORM_IOS
  // The frame rate overlay (Presenter::LayOutFrameRateOverlay). On iOS the
  // app draws its own counter (ui/ios).
  bool EnsureFrameRateOverlayPipeline(uint32_t pixel_format);
#endif

  // Metal's blit encoder copyFromTexture:toTexture requires identical pixel
  // formats. The swap surface may be 10-bit or BGRA while the guest output is
  // RGBA8 for PNG capture, so a shader conversion path is required.
  bool EnsureCopyTextureConvertPipelines();
  bool EnsureApplyGammaPipelines();
  // What FXAA needs, for a picture of this size.
  bool EnsureFxaa(uint32_t width, uint32_t height);
  bool EnsureGuestOutputPaintResources(uint32_t pixel_format);

  MetalProvider* provider_;
  MTL::Device* device_ = nullptr;

  CAMetalLayer* metal_layer_ = nullptr;
  id command_queue_ = nullptr;  // id<MTLCommandQueue>
  id shared_event_ = nullptr;   // id<MTLSharedEvent>

  // Compute pipeline state used to convert/copy from swap formats to the
  // RGBA8 guest output texture.
  id copy_texture_convert_pipeline_2d_ =
      nullptr;  // id<MTLComputePipelineState>
  id copy_texture_convert_pipeline_2d_array_ =
      nullptr;                               // id<MTLComputePipelineState>
  id apply_gamma_table_pipeline_ = nullptr;  // id<MTLComputePipelineState>
  id apply_gamma_pwl_pipeline_ = nullptr;    // id<MTLComputePipelineState>
  // For FXAA, which reads the luma from the alpha. Made when it's first used.
  id apply_gamma_table_fxaa_luma_pipeline_ =
      nullptr;  // id<MTLComputePipelineState>
  id apply_gamma_pwl_fxaa_luma_pipeline_ =
      nullptr;                          // id<MTLComputePipelineState>
  id fxaa_pipeline_ = nullptr;          // id<MTLComputePipelineState>
  id fxaa_extreme_pipeline_ = nullptr;  // id<MTLComputePipelineState>
  id fxaa_sampler_ = nullptr;           // id<MTLSamplerState>
  id fxaa_source_texture_ = nullptr;    // id<MTLTexture>
  id gamma_output_texture_ = nullptr;   // id<MTLTexture>
  uint32_t gamma_output_width_ = 0;
  uint32_t gamma_output_height_ = 0;
  id gamma_ramp_buffer_ = nullptr;               // id<MTLBuffer>
  id gamma_ramp_table_texture_ = nullptr;        // id<MTLTexture>
  id gamma_ramp_pwl_texture_ = nullptr;          // id<MTLTexture>
  id guest_output_pipeline_bilinear_ = nullptr;  // id<MTLRenderPipelineState>
  id guest_output_pipeline_bilinear_dither_ =
      nullptr;                         // id<MTLRenderPipelineState>
  id guest_output_sampler_ = nullptr;  // id<MTLSamplerState>
  uint32_t guest_output_pipeline_format_ = 0;
#if !XE_PLATFORM_IOS
  id frame_rate_overlay_pipeline_ = nullptr;  // id<MTLRenderPipelineState>
  uint32_t frame_rate_overlay_pipeline_format_ = 0;
#endif
  id touch_glass_pipeline_ = nullptr;  // id<MTLRenderPipelineState>
  uint32_t touch_glass_pipeline_format_ = 0;

  std::unique_ptr<MetalHdrOutput> hdr_;
  std::atomic<bool> hdr_wanted_{false};

  struct Enlarger;
  std::unique_ptr<Enlarger> enlarger_;

  float surface_scale_ = 1.0f;
  // The screen's pixels in a point, where the view is sized in points.
  float surface_backing_scale_ = 1.0f;
  uint32_t surface_width_in_points_ = 0;
  uint32_t surface_height_in_points_ = 0;

  // Guest output textures for PNG capture (mailbox system)
  std::array<id, kGuestOutputMailboxSize> guest_output_textures_;
  std::atomic<uint32_t> last_guest_output_mailbox_index_{UINT32_MAX};
  std::array<uint64_t, kGuestOutputMailboxSize> guest_output_submissions_{};
  // Width and height, in the upper and lower half.
  std::atomic<uint64_t> guest_output_drawn_size_{0};
  uint64_t guest_output_waited_submission_ = 0;
  std::atomic<uint64_t> guest_output_submission_counter_{0};
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_PRESENTER_H_
