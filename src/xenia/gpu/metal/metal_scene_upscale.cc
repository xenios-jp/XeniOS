/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_scene_upscale.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_graphics_system.h"
#include "xenia/ui/metal/metal_presenter.h"

DECLARE_bool(metal_presenter_metalfx_jitter);

namespace xe {
namespace gpu {
namespace metal {

void MetalSceneUpscale::SetSceneInfo(const std::optional<SceneInfo>& scene) {
  scene_ = scene;
  // Followed from the next swap on, if it's wanted.
  SetTemporal(false);
}

void MetalSceneUpscale::SetTemporal(bool on) {
  info_ = on ? scene_ : std::nullopt;
  ResetTracking();
  enlarged_picture_ = nullptr;
  picture_surface_ = nullptr;
  has_scene_ = false;
  upscale_size_ = {};
  upscale_size_frames_ = 0;
  jitter_index_ = 0;
  if (on) {
    upscaler_ = std::make_unique<ui::metal::MetalSceneUpscaler>(
        command_processor_.device_);
  } else {
    upscaler_.reset();
    scene_depth_.reset();
  }
}

void MetalSceneUpscale::DropFrameEffects() {
  frame_effects_.reset();
  // HDR is wanted again by the swap only if new effects make it.
  if (auto* presenter = static_cast<ui::metal::MetalPresenter*>(
          command_processor_.graphics_system_
              ? command_processor_.graphics_system_->presenter()
              : nullptr)) {
    presenter->SetHdrWanted(false);
  }
}

void MetalSceneUpscale::SetFrameEffects(const FrameEffects& effects) {
  DropFrameEffects();
  if (effects.empty() || !scene_) {
    return;
  }
  frame_effects_ = std::make_unique<MetalFrameEffects>(
      command_processor_.device_, effects, *scene_);
}

void MetalSceneUpscale::RunFrameEffects() {
  if (command_processor_.render_target_cache_->draw_resolution_scale_x() != 1 ||
      command_processor_.render_target_cache_->draw_resolution_scale_y() != 1) {
    frame_effects_.reset();
    return;
  }
  for (;;) {
    if (frame_effects_->HasKernelsDue()) {
      // Their targets as the last draw left them, and the depth after them.
      MTL::Texture* colors[5] = {};
      for (uint32_t i = 0; i < 4; ++i) {
        if (auto* const target =
                command_processor_.render_target_cache_->GetColorRenderTarget(
                    i)) {
          colors[i] = target->texture();
        }
      }
      colors[4] =
          command_processor_.render_target_cache_->GetDepthTargetForDraw();
      if (colors[4] && colors[4]->textureType() != MTL::TextureType2D) {
        colors[4] = nullptr;
      }
      command_processor_.EndRenderEncoder();
      MTL::CommandBuffer* const command_buffer =
          command_processor_.EnsureCommandBuffer();
      if (!command_buffer) {
        return;
      }
      MTL::ComputeCommandEncoder* const encoder =
          command_buffer->computeCommandEncoder();
      encoder->setLabel(NS::String::string("Effects", NS::UTF8StringEncoding));
      MetalBufferHazards::Encoder hazards;
      if (command_processor_.shared_memory_->hazards()) {
        hazards.Begin(*command_processor_.shared_memory_->hazards(),
                      command_buffer, encoder);
        frame_effects_->ForEachGuestRange(
            [&](uint32_t address, uint32_t length) {
              hazards.Access(address, length, false);
            });
      }
      frame_effects_->SetDepthTargetScale(
          command_processor_.render_target_cache_
              ->GetDepthTargetForDrawScale());
      frame_effects_->EncodeKernels(
          encoder, command_processor_.shared_memory_->GetBuffer(), colors,
          *command_processor_.register_file_);
      if (hazards.is_active()) {
        hazards.End();
      }
      encoder->endEncoding();
    }
    if (!frame_effects_->HasDrawDue()) {
      return;
    }
    // In the title's own pass if it's still open, so the GPU doesn't have to
    // store and load the targets for it.
    const reg::RB_COLOR_INFO color_info =
        command_processor_.register_file_->Get<reg::RB_COLOR_INFO>();
    MetalRenderTargetCache::MetalRenderTarget* targets[4];
    for (uint32_t i = 0; i < 4; ++i) {
      targets[i] =
          command_processor_.render_target_cache_->GetColorRenderTarget(i);
    }
    const bool has_targets =
        targets[0] && targets[0]->texture() &&
        targets[0]->key().base_tiles == color_info.color_base &&
        !targets[0]->needs_initial_clear();
    bool drawn = false;
    if (has_targets && command_processor_.current_render_encoder_ &&
        !command_processor_.RenderEncoderResolveOnly() &&
        command_processor_.current_render_pass_descriptor_->colorAttachments()
                ->object(0)
                ->texture() == targets[0]->texture()) {
      // The encode thread may still be encoding the title's draws into it.
      command_processor_.DrainEncodeQueue();
      drawn = frame_effects_->EncodeDraw(
          command_processor_.current_render_encoder_,
          command_processor_.current_render_pass_descriptor_,
          *command_processor_.register_file_);
      command_processor_.ResetMslRenderEncoderStateCache();
    } else if (has_targets) {
      command_processor_.EndRenderEncoder();
      MTL::CommandBuffer* const command_buffer =
          command_processor_.EnsureCommandBuffer();
      if (!command_buffer) {
        return;
      }
      MTL::RenderPassDescriptor* const pass =
          MTL::RenderPassDescriptor::renderPassDescriptor();
      for (uint32_t i = 0; i < 4; ++i) {
        if (!targets[i] || !targets[i]->texture() ||
            targets[i]->needs_initial_clear()) {
          continue;
        }
        auto* const attachment = pass->colorAttachments()->object(i);
        attachment->setTexture(targets[i]->texture());
        attachment->setLoadAction(MTL::LoadActionLoad);
        attachment->setStoreAction(MTL::StoreActionStore);
      }
      MTL::RenderCommandEncoder* const encoder =
          command_buffer->renderCommandEncoder(pass);
      encoder->setLabel(NS::String::string("Effects", NS::UTF8StringEncoding));
      drawn = frame_effects_->EncodeDraw(encoder, pass,
                                         *command_processor_.register_file_);
      encoder->endEncoding();
    } else {
      frame_effects_->EncodeDraw(nullptr, nullptr,
                                 *command_processor_.register_file_);
    }
    if (drawn) {
      for (MetalRenderTargetCache::MetalRenderTarget* const target : targets) {
        if (target) {
          command_processor_.render_target_cache_->NoteContentChanged(target);
        }
      }
    }
  }
}

void MetalSceneUpscale::TakeScene() {
  MTL::Texture* const surface = picture_surface_;
  if (!surface || !FindDepth() || surface->sampleCount() != 1 ||
      surface->width() < width_ || surface->height() < height_ ||
      command_processor_.render_target_cache_->draw_resolution_scale_x() != 1 ||
      command_processor_.render_target_cache_->draw_resolution_scale_y() != 1) {
    return;
  }
  command_processor_.EndRenderEncoder();
  MTL::CommandBuffer* const command_buffer =
      command_processor_.EnsureCommandBuffer();
  if (!command_buffer) {
    return;
  }
  MTL::ComputeCommandEncoder* const encoder =
      command_buffer->computeCommandEncoder();
  encoder->setLabel(
      NS::String::string("Scene for upscaling", NS::UTF8StringEncoding));
  MetalBufferHazards::Encoder hazards;
  const bool is_kept = depth_is_gone_;
  if (command_processor_.shared_memory_->hazards() && !is_kept) {
    hazards.Begin(*command_processor_.shared_memory_->hazards(), command_buffer,
                  encoder);
    hazards.Access(depth_address_, depth_length(), false);
  }
  has_scene_ = upscaler_->TakeScene(
      encoder, surface, width_, height_, packed_float_, surface_.scale,
      {is_kept ? scene_depth_.get()
               : command_processor_.shared_memory_->GetBuffer(),
       is_kept ? 0 : depth_address_, depth_pitch_, depth_is_float_,
       uint32_t(depth_endian_), depth_width_, depth_picture_height_,
       !near_is_one_},
      GetView());
  if (hazards.is_active()) {
    hazards.End();
  }
  encoder->endEncoding();
}

void MetalSceneUpscale::KeepSceneDepth() {
  const uint32_t length = depth_length();
  if (!scene_depth_ || scene_depth_->length() < length) {
    scene_depth_ = NS::TransferPtr(command_processor_.device_->newBuffer(
        length, MTL::ResourceStorageModePrivate));
  }
  command_processor_.EndRenderEncoder();
  MTL::CommandBuffer* const command_buffer =
      command_processor_.EnsureCommandBuffer();
  if (!scene_depth_ || !command_buffer) {
    return;
  }
  MTL::BlitCommandEncoder* const encoder = command_buffer->blitCommandEncoder();
  encoder->setLabel(
      NS::String::string("Depth for upscaling", NS::UTF8StringEncoding));
  MetalBufferHazards::Encoder hazards;
  if (command_processor_.shared_memory_->hazards()) {
    hazards.Begin(*command_processor_.shared_memory_->hazards(), command_buffer,
                  encoder);
    hazards.Access(depth_address_, length, false);
  }
  encoder->copyFromBuffer(command_processor_.shared_memory_->GetBuffer(),
                          depth_address_, scene_depth_.get(), 0, length);
  if (hazards.is_active()) {
    hazards.End();
  }
  encoder->endEncoding();
  tracker_.OnDepthKept();
}

void MetalSceneUpscale::FinishScene() {
  const bool pending = world_drawn_ || !scene_taken_;
  world_drawn_ = false;
  scene_taken_ = true;
  if (pending) {
    // No 2D was drawn over the world.
    TakeScene();
  }
  if (!picture_surface_) {
    return;
  }
  command_processor_.EndRenderEncoder();
  if (MTL::CommandBuffer* const command_buffer =
          command_processor_.EnsureCommandBuffer()) {
    const auto* const presenter = static_cast<const ui::metal::MetalPresenter*>(
        command_processor_.graphics_system_->presenter());
    UpscaleSize size = {width_, height_};
    if (presenter) {
      presenter->GetUpscaleSize(size.output_width, size.output_height);
    }
    if (size != upscale_size_) {
      upscale_size_ = size;
      upscale_size_frames_ = 0;
    } else {
      ++upscale_size_frames_;
    }
    const bool upscale = upscale_size_frames_ >= kUpscaleSettleFrames;
    upscaler_->FinishScene(command_buffer, picture_surface_,
                           upscale ? size.output_width : 0,
                           upscale ? size.output_height : 0);
    enlarged_picture_ = upscaler_->enlarged();
  }
}

void MetalSceneUpscale::JitterNextFrame(bool enlarged) {
  if (!enlarged || !cvars::metal_presenter_metalfx_jitter) {
    jitter_[0] = jitter_[1] = 0.0f;
    return;
  }
  // As many places as it takes to have about 8 in each pixel on the screen.
  const float scale =
      float(upscale_size_.output_width) * upscale_size_.output_height /
      std::max(float(upscale_size_.width) * upscale_size_.height, 1.0f);
  const uint32_t count = std::clamp(uint32_t(8.0f * scale + 0.5f), 8u, 72u);
  jitter_index_ = jitter_index_ % count + 1;
  const auto halton = [](uint32_t index, uint32_t base) {
    float result = 0.0f, part = 1.0f;
    for (; index; index /= base) {
      part /= base;
      result += part * (index % base);
    }
    return result;
  };
  jitter_[0] = halton(jitter_index_, 2) - 0.5f;
  jitter_[1] = halton(jitter_index_, 3) - 0.5f;
}

void MetalSceneUpscale::JitterPackedCamera(const Shader& vertex_shader,
                                           const RegisterFile& regs,
                                           float* packed, size_t packed_size,
                                           const DrawJitter& jitter) const {
  const SceneInfo& info = *info_;
  const float by[2] = {jitter.x, jitter.y};
  for (uint32_t left = jitter.cameras; left; left &= left - 1) {
    const uint32_t which = uint32_t(std::countr_zero(left));
    const uint32_t constant =
        which ? info.more_cameras[which - 1] : info.camera.constant;
    const float* const in = &reinterpret_cast<const float*>(
        regs.values)[XE_GPU_REG_SHADER_CONSTANT_000_X + constant * 4];
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t index =
          vertex_shader.constant_register_map().GetPackedFloatConstantIndex(
              constant + i);
      if (index == UINT32_MAX || (index + 1) * 16 > packed_size) {
        continue;
      }
      if (info.camera.columns) {
        for (uint32_t j = 0; j < 2; ++j) {
          packed[index * 4 + j] = in[i * 4 + j] + by[j] * in[i * 4 + 3];
        }
      } else if (i < 2) {
        for (uint32_t j = 0; j < 4; ++j) {
          packed[index * 4 + j] = in[i * 4 + j] + by[i] * in[12 + j];
        }
      }
    }
  }
}

void MetalSceneUpscale::FollowDraw(const RegisterFile& regs,
                                   xenos::PrimitiveType primitive_type,
                                   uint32_t index_count,
                                   Shader* vertex_shader) {
  if (frame_effects_ && frame_effects_->OnDraw(regs)) {
    RunFrameEffects();
  }
  if (!info_) {
    return;
  }
  const Shader::ConstantRegisterMap* scene_constants = nullptr;
  if (vertex_shader && active_) {
    if (!vertex_shader->is_ucode_analyzed()) {
      vertex_shader->AnalyzeUcode(command_processor_.ucode_disasm_buffer_);
    }
    scene_constants = &vertex_shader->constant_register_map();
  }
  if (TrackDraw(regs, primitive_type, index_count, scene_constants)) {
    TakeScene();
  }
}

void MetalSceneUpscale::FollowTargets(const RegisterFile& regs,
                                      uint32_t normalized_color_mask) {
  MetalRenderTargetCache& render_targets =
      *command_processor_.render_target_cache_;
  if (tracker_.is_far_world_draw()) {
    far_depth_ = render_targets.GetDepthTargetForDraw();
    far_depth_is_float_ = regs.Get<reg::RB_DEPTH_INFO>().depth_format ==
                          xenos::DepthRenderTargetFormat::kD24FS8;
  }
  if (normalized_color_mask && tracker_.IsPictureSurface(regs)) {
    if (const auto* const target = render_targets.GetColorRenderTarget(0)) {
      picture_surface_ = target->texture();
    }
    if (tracker_.is_world_draw() && render_targets.GetDepthTargetForDraw()) {
      picture_depth_ = render_targets.GetDepthTargetForDraw();
      picture_depth_is_float_ = regs.Get<reg::RB_DEPTH_INFO>().depth_format ==
                                xenos::DepthRenderTargetFormat::kD24FS8;
    }
  }
}

void MetalSceneUpscale::OnCopy(const RegisterFile& regs) {
  if (frame_effects_ && frame_effects_->OnCopy(regs)) {
    RunFrameEffects();
  }
  if (!info_) {
    return;
  }
  switch (TrackCopy(regs)) {
    case AtCopy::kNothing:
      break;
    case AtCopy::kTakeScene:
      TakeScene();
      break;
    case AtCopy::kKeepDepth:
      KeepSceneDepth();
      break;
    case AtCopy::kFinished:
      FinishScene();
      break;
  }
}

void MetalSceneUpscale::BeforeSwap() {
  if (frame_effects_) {
    frame_effects_->SetRamp(command_processor_.gamma_ramp_pwl_rgb());
  }
  if (frame_effects_ && frame_effects_->OnSwapDue()) {
    RunFrameEffects();
  }
}

MetalSceneUpscale::Swapped MetalSceneUpscale::OnSwap(
    uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
    uint32_t frontbuffer_height, ui::metal::MetalPresenter* presenter) {
  Swapped swapped;
  swapped.enlarged = std::exchange(enlarged_picture_, nullptr);
  if (frame_effects_) {
    swapped.hdr_gain = frame_effects_->TakeHdr();
    // For the next frame: made only while the screen shows it.
    frame_effects_->SetWantsHdr(presenter && presenter->IsHdrOn());
    frame_effects_->OnSwap();
  }
  if (presenter) {
    presenter->SetHdrWanted(frame_effects_ && frame_effects_->MakesHdr());
  }
  const bool temporal = scene_ && presenter && presenter->WantsEnlarged();
  if (temporal != info_.has_value()) {
    SetTemporal(temporal);
    swapped.enlarged = nullptr;
  }
  if (info_) {
    TrackSwap(frontbuffer_ptr, frontbuffer_width, frontbuffer_height);
    if (!was_finished_last_) {
      // Made from a picture that wasn't finished, or not at all.
      swapped.enlarged = nullptr;
      if (has_scene_) {
        upscaler_->Forget();
      }
    }
    JitterNextFrame(swapped.enlarged != nullptr);
    has_scene_ = false;
    picture_surface_ = nullptr;
  }
  return swapped;
}

void MetalSceneUpscale::Forget() {
  if (upscaler_) {
    upscaler_->Forget();
  }
  upscale_size_frames_ = 0;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
