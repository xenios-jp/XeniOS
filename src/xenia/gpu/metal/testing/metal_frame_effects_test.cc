/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>
#include <utility>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/metal_frame_effects.h"
#include "xenia/gpu/registers.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

// Each copy of the depth begins a view, with the step after the copy before it
// due. There's room for four.
TEST_CASE("Frame effects run no steps in a fifth view",
          "[metal_frame_effects]") {
  const auto device = NS::TransferPtr(MTL::CreateSystemDefaultDevice());
  REQUIRE(device);

  FrameEffects effects;
  effects.pictures.push_back({"depth", FrameEffects::Picture::kDepth});
  FrameEffects::Step step;
  step.picture = "depth";
  step.function = "nothing";
  effects.steps.push_back(step);
  effects.source = "kernel void nothing() {}";
  SceneInfo scene;
  scene.camera.constant = 0;
  scene.near_plane = 0.125f;
  MetalFrameEffects frame_effects(device.get(), std::move(effects), scene);

  const auto regs = std::make_unique<RegisterFile>();
  auto depth_control = regs->Get<reg::RB_DEPTHCONTROL>();
  depth_control.z_enable = 1;
  regs->values[reg::RB_DEPTHCONTROL::register_index] = depth_control.value;
  auto transform = regs->Get<reg::PA_CL_VTE_CNTL>();
  transform.vport_x_scale_ena = 1;
  transform.vport_y_scale_ena = 1;
  regs->values[reg::PA_CL_VTE_CNTL::register_index] = transform.value;
  const float viewport[] = {320.0f, 320.0f, -240.0f, 240.0f};
  std::memcpy(&regs->values[XE_GPU_REG_PA_CL_VPORT_XSCALE], viewport,
              sizeof(viewport));
  // Rows. The depth is the near plane over the distance.
  const float camera[] = {1.0f, 0.0f, 0.0f, 0.0f,    //
                          0.0f, 1.0f, 0.0f, 0.0f,    //
                          0.0f, 0.0f, 0.0f, 0.125f,  //
                          0.0f, 0.0f, 1.0f, 0.0f};
  std::memcpy(&regs->values[XE_GPU_REG_SHADER_CONSTANT_000_X], camera,
              sizeof(camera));
  auto copy_control = regs->Get<reg::RB_COPY_CONTROL>();
  copy_control.copy_src_select = FrameEffects::Picture::kDepth;
  regs->values[reg::RB_COPY_CONTROL::register_index] = copy_control.value;
  auto pitch = regs->Get<reg::RB_COPY_DEST_PITCH>();
  pitch.copy_dest_pitch = 640;
  pitch.copy_dest_height = 480;
  regs->values[reg::RB_COPY_DEST_PITCH::register_index] = pitch.value;
  const auto copy_view = [&](uint32_t view) {
    regs->values[XE_GPU_REG_RB_COPY_DEST_BASE] = 0x100000 * (view + 1);
    return frame_effects.OnCopy(*regs);
  };

  // The steps are compiled on another thread.
  bool is_ready = false;
  for (int i = 0; i < 3000 && !is_ready; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    frame_effects.OnSwap();
    frame_effects.OnDraw(*regs);
    copy_view(0);
    is_ready = copy_view(1);
  }
  REQUIRE(is_ready);

  frame_effects.OnSwap();
  CHECK_FALSE(frame_effects.OnDraw(*regs));
  CHECK_FALSE(copy_view(0));
  CHECK(copy_view(1));
  CHECK(copy_view(2));
  CHECK(copy_view(3));
  CHECK_FALSE(copy_view(4));
  CHECK_FALSE(frame_effects.OnDraw(*regs));
  CHECK_FALSE(copy_view(5));
  CHECK_FALSE(frame_effects.OnSwapDue());
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
