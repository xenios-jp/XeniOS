/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <random>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/draw_coverage.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

using xenos::PrimitiveType;

constexpr uint8_t kDepthStencil =
    edram_model::kPlaneDepth | edram_model::kPlaneStencil;

struct Vertex {
  float x, y, z = 0.0f, w = 1.0f;
};

// A draw in pixels of one color target and depth, 640x360.
struct Draw {
  std::unique_ptr<RegisterFile> regs = std::make_unique<RegisterFile>();
  DrawCoverageState state{*regs};
  DrawExtentEstimator::LastVertexPositions positions;

  template <typename T>
  void Set(T value, uint32_t index = T::register_index) {
    (*regs)[index] = value.value;
  }
  template <typename T, typename Change>
  void Edit(Change change) {
    T value = regs->Get<T>();
    change(value);
    Set(value);
  }

  Draw() {
    std::fill(std::begin(regs->values), std::end(regs->values), 0);
    Edit<reg::PA_CL_CLIP_CNTL>([](auto& r) { r.clip_disable = 1; });
    Edit<reg::PA_CL_VTE_CNTL>([](auto& r) { r.vtx_xy_fmt = r.vtx_z_fmt = 1; });
    Edit<reg::RB_SURFACE_INFO>([](auto& r) { r.surface_pitch = 640; });
    SetScissor(640, 360);
    (*regs)[XE_GPU_REG_PA_SC_AA_MASK] = 0xFFFF;
    for (uint32_t index : reg::RB_BLENDCONTROL::rt_register_indices) {
      reg::RB_BLENDCONTROL blend = {};
      blend.color_srcblend = blend.alpha_srcblend = xenos::BlendFactor::kOne;
      Set(blend, index);
    }
    Edit<reg::RB_STENCILREFMASK>([](auto& r) {
      r.stencilref = 0x5A;
      r.stencilwritemask = 0xFF;
    });
    state.color_write_mask = 0xF;
    state.bound_targets = 0b11;
    state.single_sample_targets = 0b11;
    state.has_pixel_shader = true;
    SetVertices(PrimitiveType::kRectangleList, {{0, 0}, {640, 0}, {0, 360}});
  }

  void SetScissor(uint32_t width, uint32_t height) {
    reg::PA_SC_WINDOW_SCISSOR_BR window = {};
    window.br_x = width;
    window.br_y = height;
    Set(window);
    reg::PA_SC_SCREEN_SCISSOR_BR screen = {};
    screen.br_x = 8192;
    screen.br_y = 8192;
    Set(screen);
  }
  void SetVertices(PrimitiveType type, std::initializer_list<Vertex> vertices) {
    Edit<reg::VGT_DRAW_INITIATOR>([&](auto& r) { r.prim_type = type; });
    positions.valid = true;
    positions.count = 0;
    for (const Vertex& vertex : vertices) {
      positions.x[positions.count] = vertex.x;
      positions.y[positions.count] = vertex.y;
      positions.z[positions.count] = vertex.z;
      positions.w[positions.count++] = vertex.w;
    }
  }
  void MakeDepthClear(float z) {
    state.color_write_mask = 0;
    state.has_pixel_shader = false;
    state.depth_is_d24s8 = true;
    auto& dc = state.depth_control;
    dc.z_enable = dc.z_write_enable = dc.stencil_enable = 1;
    dc.zfunc = dc.stencilfunc = xenos::CompareFunction::kAlways;
    dc.stencilzpass = xenos::StencilOp::kReplace;
    std::fill(std::begin(positions.z), std::end(positions.z), z);
  }

  uint32_t targets() const { return GetOverwrittenTargets(state); }
  std::optional<DrawCoverage> coverage() const {
    return GetDrawCoverage(state, targets(), positions);
  }
  bool Covers(uint32_t left, uint32_t top, uint32_t right,
              uint32_t bottom) const {
    const auto covered = coverage();
    return covered && covered->left == left && covered->top == top &&
           covered->right == right && covered->bottom == bottom;
  }
};

TEST_CASE("Draw coverage of render targets", "[draw_coverage]") {
  Draw draw;
  REQUIRE(draw.targets() == 0b10);
  auto& state = draw.state;

  SECTION("Partly written") {
    state.color_write_mask = 0x7;
    CHECK(!draw.targets());
  }
  SECTION("One of two partly written") {
    state.color_write_mask = 0x3F;
    state.bound_targets = 0b111;
    CHECK(!draw.targets());
    state.color_write_mask = 0xFF;
    CHECK(draw.targets() == 0b110);
  }
  SECTION("Not bound") {
    state.bound_targets = 0b1;
    CHECK(!draw.targets());
  }
  SECTION("Blended") {
    reg::RB_BLENDCONTROL blend = {};
    blend.color_srcblend = blend.alpha_srcblend = xenos::BlendFactor::kOne;
    blend.color_destblend = xenos::BlendFactor::kOne;
    draw.Set(blend, reg::RB_BLENDCONTROL::rt_register_indices[0]);
    CHECK(!draw.targets());
  }
  SECTION("Killed pixels") {
    state.pixel_shader_kills = true;
    CHECK(!draw.targets());
  }
  SECTION("Culled") {
    draw.Edit<reg::PA_SU_SC_MODE_CNTL>([](auto& r) { r.cull_back = 1; });
    CHECK(!draw.targets());
  }
  SECTION("Samples masked") {
    (*draw.regs)[XE_GPU_REG_PA_SC_AA_MASK] = 0xFFF7;
    CHECK(!draw.targets());
  }
  SECTION("Alpha tested") {
    draw.Edit<reg::RB_COLORCONTROL>([](auto& r) {
      r.alpha_test_enable = 1;
      r.alpha_func = xenos::CompareFunction::kGreater;
    });
    CHECK(!draw.targets());
  }
  SECTION("Depth tested") {
    state.depth_control.z_enable = 1;
    state.depth_control.zfunc = xenos::CompareFunction::kLess;
    CHECK(!draw.targets());
    state.bound_targets = 0b10;
    CHECK(draw.targets() == 0b10);
  }
  SECTION("Color and depth") {
    draw.MakeDepthClear(0.0f);
    state.color_write_mask = 0xF;
    state.has_pixel_shader = true;
    CHECK(draw.targets() == 0b11);
    REQUIRE(draw.coverage());
    CHECK(!draw.coverage()->constant_planes);
  }
  SECTION("Depth or stencil alone") {
    using namespace edram_model;
    draw.MakeDepthClear(1.0f);
    auto check = [&](uint8_t planes, uint32_t bits) {
      CHECK(draw.targets() == uint32_t(planes != 0));
      const auto coverage = draw.coverage();
      REQUIRE(bool(coverage) == (planes != 0));
      if (coverage) {
        CHECK(coverage->depth_planes == planes);
        CHECK(coverage->constant_planes == planes);
        CHECK(coverage->depth_stencil == bits);
      }
    };
    check(kDepthStencil, 0xFFFFFF5A);
    auto& dc = state.depth_control;
    dc.stencilzpass = xenos::StencilOp::kZero;
    check(kDepthStencil, 0xFFFFFF00);
    dc.stencilzpass = xenos::StencilOp::kInvert;
    check(kPlaneDepth, 0xFFFFFF00);
    dc.stencilzpass = xenos::StencilOp::kReplace;
    dc.z_write_enable = 0;
    check(kPlaneStencil, 0x5A);
    // Another value from the back.
    dc.backface_enable = 1;
    dc.stencilfunc_bf = xenos::CompareFunction::kAlways;
    dc.stencilzpass_bf = xenos::StencilOp::kZero;
    check(0, 0);
    dc.backface_enable = 0;
    draw.Edit<reg::RB_STENCILREFMASK>(
        [](auto& r) { r.stencilwritemask = 0x7F; });
    check(0, 0);
    dc.z_write_enable = 1;
    check(kPlaneDepth, 0xFFFFFF00);
  }
}

TEST_CASE("Draw coverage of pixels", "[draw_coverage]") {
  Draw draw;
  CHECK(draw.Covers(0, 0, 640, 360));

  SECTION("Cut by the scissor") {
    draw.SetScissor(320, 100);
    CHECK(draw.Covers(0, 0, 320, 100));
    CHECK(draw.coverage()->touched_right == 320.0f);
    CHECK(draw.coverage()->touched_bottom == 100.0f);
  }
  SECTION("Two triangles") {
    draw.SetVertices(PrimitiveType::kTriangleStrip,
                     {{0, 0}, {640, 0}, {0, 360}, {640, 360}});
    CHECK(draw.Covers(0, 0, 640, 360));
    draw.SetVertices(PrimitiveType::kTriangleStrip,
                     {{0, 0}, {640, 0}, {640, 360}, {0, 360}});
    CHECK(!draw.coverage());
    draw.SetVertices(PrimitiveType::kQuadList,
                     {{0, 0}, {640, 0}, {640, 360}, {0, 360}});
    CHECK(draw.Covers(0, 0, 640, 360));
  }
  SECTION("Clipped or divided") {
    for (float w : {0.0f, -1.0f, 2.0f, std::nanf("")}) {
      CAPTURE(w);
      draw.positions.w[1] = w;
      CHECK(!draw.coverage());
    }
  }
  SECTION("Not a rectangle") {
    draw.SetVertices(PrimitiveType::kRectangleList,
                     {{0, 0}, {640, 1}, {0, 360}});
    CHECK(!draw.coverage());
  }
  SECTION("One triangle over the scissor") {
    draw.SetVertices(PrimitiveType::kTriangleList,
                     {{0, 0}, {1280, 0}, {0, 720}});
    CHECK(draw.Covers(0, 0, 640, 360));
    draw.SetVertices(PrimitiveType::kTriangleList,
                     {{0, 0}, {1270, 0}, {0, 720}});
    CHECK(!draw.coverage());
  }
  SECTION("Offset by half a pixel") {
    draw.state.half_pixel_offset = true;
    CHECK(draw.Covers(0, 0, 640, 360));
    draw.state.single_sample_targets = 0;
    CHECK(draw.Covers(1, 1, 640, 360));
  }
  SECTION("Through the viewport") {
    draw.Set(reg::PA_CL_CLIP_CNTL{});
    draw.Edit<reg::PA_CL_VTE_CNTL>([](auto& r) {
      r.vport_x_scale_ena = r.vport_x_offset_ena = 1;
      r.vport_y_scale_ena = r.vport_y_offset_ena = 1;
    });
    auto set = [&](uint32_t index, float value) {
      (*draw.regs)[index] = xe::memory::Reinterpret<uint32_t>(value);
    };
    set(XE_GPU_REG_PA_CL_VPORT_XSCALE, 320.0f);
    set(XE_GPU_REG_PA_CL_VPORT_XOFFSET, 320.0f);
    set(XE_GPU_REG_PA_CL_VPORT_YSCALE, -180.0f);
    set(XE_GPU_REG_PA_CL_VPORT_YOFFSET, 180.0f);
    draw.SetVertices(PrimitiveType::kRectangleList,
                     {{-1, 1}, {1, 1}, {-1, -1}});
    CHECK(draw.Covers(0, 0, 640, 360));
    draw.positions.w[1] = 2.0f;
    CHECK(!draw.coverage());
    draw.positions.w[1] = 1.0f;
    draw.positions.z[1] = 0.5f;
    CHECK(!draw.coverage());
  }
  SECTION("In every band") {
    draw.state.strip_merged_targets = 0b10;
    draw.state.band_count = 3;
    draw.state.band_rows = 256;
    CHECK(draw.Covers(0, 0, 640, 768));
    draw.state.band_rows = 400;
    CHECK(!draw.coverage());
  }
}

TEST_CASE("Draw coverage constant depth", "[draw_coverage]") {
  Draw draw;
  auto check = [&](float z, bool d24s8, bool constant, uint32_t bits) {
    CAPTURE(z, d24s8);
    draw.MakeDepthClear(z);
    draw.state.depth_is_d24s8 = d24s8;
    const auto coverage = draw.coverage();
    REQUIRE(coverage);
    CHECK(coverage->depth_planes == kDepthStencil);
    CHECK(coverage->constant_planes ==
          (constant ? kDepthStencil : edram_model::kPlaneStencil));
    if (constant) {
      CHECK(coverage->depth_stencil == bits);
      // The guest's 0 to 2 is 0 to 1 on the host.
      CHECK(coverage->host_depth == std::max(z, 0.0f) * (d24s8 ? 1.0f : 0.5f));
    }
  };
  check(0.0f, true, true, 0x5A);
  check(-1.0f, true, true, 0x5A);
  check(1.0f, true, true, 0xFFFFFF5A);
  check(1.0f, false, true, (xenos::Float32To20e4(1.0f, true) << 8) | 0x5A);
  check(0.5f, true, true, 0x8000005A);
  check(0.5f, false, false, 0);
}

TEST_CASE("Draw coverage with polygon offset", "[draw_coverage]") {
  Draw draw;
  auto is_constant = [&](PrimitiveType type) {
    CAPTURE(uint32_t(type));
    if (type == PrimitiveType::kRectangleList) {
      draw.SetVertices(type, {{0, 0}, {640, 0}, {0, 360}});
    } else if (type == PrimitiveType::kTriangleStrip) {
      draw.SetVertices(type, {{0, 0}, {640, 0}, {0, 360}, {640, 360}});
    } else {
      draw.SetVertices(type, {{0, 0}, {640, 0}, {640, 360}, {0, 360}});
    }
    draw.MakeDepthClear(0.5f);
    const auto coverage = draw.coverage();
    REQUIRE(coverage);
    return (coverage->constant_planes & edram_model::kPlaneDepth) != 0;
  };
  constexpr PrimitiveType kPolygonal[] = {PrimitiveType::kTriangleStrip,
                                          PrimitiveType::kTriangleFan,
                                          PrimitiveType::kQuadList};
  auto set_offset = [&](uint32_t index, float value) {
    (*draw.regs)[index] = xe::memory::Reinterpret<uint32_t>(value);
  };

  SECTION("Of rectangles") {
    draw.Edit<reg::PA_SU_SC_MODE_CNTL>(
        [](auto& r) { r.poly_offset_para_enable = 1; });
    CHECK(is_constant(PrimitiveType::kRectangleList));
    set_offset(XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET, 0.25f);
    CHECK(!is_constant(PrimitiveType::kRectangleList));
    for (PrimitiveType type : kPolygonal) {
      CHECK(is_constant(type));
    }
  }
  SECTION("Of front faces") {
    draw.Edit<reg::PA_SU_SC_MODE_CNTL>(
        [](auto& r) { r.poly_offset_front_enable = 1; });
    set_offset(XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET, 0.25f);
    CHECK(is_constant(PrimitiveType::kRectangleList));
    for (PrimitiveType type : kPolygonal) {
      CHECK(!is_constant(type));
    }
  }
  SECTION("Of back faces, by the slope") {
    draw.Edit<reg::PA_SU_SC_MODE_CNTL>(
        [](auto& r) { r.poly_offset_back_enable = 1; });
    set_offset(XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_SCALE, 1.0f);
    for (PrimitiveType type : kPolygonal) {
      CHECK(!is_constant(type));
    }
  }
}

// Finds every pixel that is whole inside of the rectangle and the scissor, and
// none with a sample outside of them.
TEST_CASE("Draw coverage finds the right pixels", "[draw_coverage]") {
  std::mt19937 random(1);
  auto number = [&](uint32_t count) { return uint32_t(random() % count); };
  for (uint32_t i = 0; i < 20000; ++i) {
    Draw draw;
    const bool is_4x = number(2);
    draw.state.single_sample_targets = is_4x ? 0 : 0b11;
    draw.state.half_pixel_offset = number(2);
    const float offset = draw.state.half_pixel_offset ? 0.5f : 0.0f;
    const uint32_t scissor_right = 1 + number(24);
    const uint32_t scissor_bottom = 1 + number(24);
    draw.SetScissor(scissor_right, scissor_bottom);
    auto edge = [&] { return float(int32_t(number(32 * 16)) - 64) / 16.0f; };
    const float left = edge(), top = edge();
    const float right = left + 0.0625f + edge() + 4.0f;
    const float bottom = top + 0.0625f + edge() + 4.0f;
    draw.SetVertices(PrimitiveType::kRectangleList,
                     {{left, top}, {right, top}, {left, bottom}});
    const auto coverage = draw.coverage();
    // Whether all of a pixel between two distances from its left and top edges
    // is drawn.
    auto is_drawn = [&](uint32_t x, uint32_t y, float first, float last) {
      return x < scissor_right && y < scissor_bottom &&
             x + first >= left + offset && x + last <= right + offset &&
             y + first >= top + offset && y + last <= bottom + offset;
    };
    // A sample on the right or bottom edge isn't drawn.
    constexpr float kPastSample = 1.0f / 64.0f;
    bool all_right = true;
    for (uint32_t y = 0; y < 26; ++y) {
      for (uint32_t x = 0; x < 26; ++x) {
        const bool samples = is_4x
                                 ? is_drawn(x, y, 0.125f, 0.875f + kPastSample)
                                 : is_drawn(x, y, 0.5f, 0.5f + kPastSample);
        const bool whole = is_4x ? is_drawn(x, y, 0.0f, 1.0f) : samples;
        const bool found = coverage && x >= coverage->left &&
                           x < coverage->right && y >= coverage->top &&
                           y < coverage->bottom;
        all_right &= found ? samples : !whole;
      }
    }
    CAPTURE(is_4x, offset, left, top, right, bottom);
    REQUIRE(all_right);
  }
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
