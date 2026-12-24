/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/cvar.h"
#include "xenia/base/memory.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/strip_merge.h"
#include "xenia/gpu/trace_writer.h"
#include "xenia/memory.h"

DECLARE_bool(strip_merge);

namespace xe {
namespace gpu {
namespace test {

// A shader known only by what it reads.
class TestShader : public Shader {
 public:
  TestShader(xenos::ShaderType type, uint64_t hash)
      : Shader(type, hash, nullptr, 0) {}
  TestShader& ReadFloat(uint32_t vector, bool with_effect = true) {
    constant_register_map_.float_bitmap[vector >> 6] |= uint64_t(1)
                                                        << (vector & 63);
    constant_register_map_.float_component_bitmap[vector >> 4] |=
        uint64_t(0xF) << ((vector & 15) * 4);
    float_constants_with_effect_[vector >> 6] |= uint64_t(with_effect)
                                                 << (vector & 63);
    ++constant_register_map_.float_count;
    return *this;
  }
};

// The strips of the first frame differ, as its first strip sees registers never
// set before. The second one finds the layout, the next two verify it, and the
// last of these leaves the carry.
constexpr uint32_t kFirstMerged = 5;

// Rows [top, bottom) of the frame that draw `id` covers in strip `strip`.
using Covered = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>;

// The guest and the parts of the PM4 processor and of the Metal backend around
// StripMerge, down to which rows each draw covers.
class Game : public StripMerge::Backend {
 public:
  enum : uint32_t {
    kVertexOffset = 1 << 16,  // PA_SU_SC_MODE_CNTL vtx_window_offset_enable.
  };

  struct Window {
    uint32_t left, top, right, bottom;
  };
  struct Draw {
    uint32_t id = 0;
    const Shader* vertex_shader = nullptr;
    const Shader* pixel_shader = nullptr;
    // In the whole frame if not set, cut to each strip.
    std::optional<Window> window;
    // A shared draw in every strip, or one of the strip's own at the band
    // (window offset 0).
    bool own = false;
    // Own, in the first strip alone.
    bool first_strip_only = false;
    bool no_output = false;
    // The backend finds that it draws nothing, and leaves it out.
    bool left_out = false;
    // Pixel constant 100 from this draw on: other than the strip's row in every
    // strip.
    bool other_row = false;
    bool memexport = false;
  };
  struct Scene {
    uint32_t strips = 3;
    uint32_t band_rows = 256;
    uint32_t frame_rows = 720;
    uint32_t width = 1280;
    std::vector<Draw> draws;
    // Queries around the draws of each strip.
    bool query = false;
    // Where each strip's query begins and ends.
    std::array<uint32_t, 3> query_slots = {0, 1, 2};
    std::array<uint32_t, 3> query_end_slots = {0, 1, 2};
    uint32_t dest_pitch = 1280;
    uint32_t dest_height = 720;
    // Pixel constant 200, other than the strip's row in every strip.
    bool odd_constant = false;
    // Changes a window in one strip only, so the strips don't add up.
    std::function<void(uint32_t strip, const Draw&, Window&)> change_window;
    // The resolve is in a packet every strip runs.
    bool shared_resolve_packet = false;
    // The first strip also resolves its band somewhere else.
    bool first_strip_resolve = false;
    // Resolves ahead of this draw as well as at the end.
    uint32_t resolve_before_id = 0;
    // Each strip sets a register of its own way for this draw.
    uint32_t odd_state_id = 0;
    // Draws the strips after the first leave out.
    uint32_t later_strips_skip_id = 0;
    // The first bin bit.
    uint32_t bin_shift = 0;
    // Tiles beside each other instead of below each other.
    bool side_by_side = false;
  };

  Game()
      : trace_writer_(nullptr),
        vertex_shader(xenos::ShaderType::kVertex, 1),
        pixel_shader(xenos::ShaderType::kPixel, 2),
        row_pixel_shader(xenos::ShaderType::kPixel, 3),
        odd_pixel_shader(xenos::ShaderType::kPixel, 4) {
    // There can only be one at a time.
    static const std::unique_ptr<Memory> memory = [] {
      auto new_memory = std::make_unique<Memory>();
      REQUIRE(new_memory->Initialize());
      return new_memory;
    }();
    memory_ = memory.get();
    std::memset(regs.values, 0, sizeof(regs.values));
    strip_merge = std::make_unique<StripMerge>(regs, memory_);
    strip_merge->SetBackend(this);
    vertex_shader.ReadFloat(0);
    row_pixel_shader.ReadFloat(100);
    odd_pixel_shader.ReadFloat(200);
    resolve_vertices_ =
        memory_->SystemHeapAlloc(6 * sizeof(float), 0x20, kSystemHeapPhysical);
    REQUIRE(resolve_vertices_);
  }
  ~Game() { memory_->SystemHeapFree(resolve_vertices_); }

  // Backend.
  const char* StripMergeBegin(const StripMerge::Layout& layout) override {
    ++begins;
    return refusal;
  }
  void StripMergeEnd(uint32_t band, bool carry,
                     uint32_t band_tile_rows) override {
    ++ends;
    last_end_band = band;
    last_end_carry = carry;
    last_end_band_tile_rows = band_tile_rows;
    if (!carry) {
      // The first band alone becomes the EDRAM: the later strips draw theirs.
      covered.erase(std::remove_if(covered.begin(), covered.end(),
                                   [&](const Covered& c) {
                                     return std::get<1>(c) != band;
                                   }),
                    covered.end());
    }
  }
  bool StripMergeSeedCarry(const StripMerge::Layout& layout,
                           uint32_t band) override {
    ++seeds;
    return can_seed;
  }
  void StripMergeDropCarry() override { ++carry_drops; }
  bool StripMergeMemoryUnfinished(uint32_t address, uint32_t length) override {
    return false;
  }

  static uint64_t StripBits(const Scene& scene, uint32_t strip) {
    return uint64_t(3) << (scene.bin_shift + strip * 2);
  }

  void Packet(uint32_t opcode, std::vector<uint32_t> payload,
              std::optional<uint64_t> mask = std::nullopt,
              const Draw* draw = nullptr) {
    const uint32_t header = (uint32_t(3) << 30) |
                            uint32_t(payload.size() - 1) << 16 | opcode << 8 |
                            uint32_t(mask.has_value());
    std::vector<uint32_t> guest(payload.size());
    xe::copy_and_swap(guest.data(), payload.data(), payload.size());
    RingBuffer::ReadRange range = {};
    range.first = reinterpret_cast<const uint8_t*>(guest.data());
    range.first_length = ring_size_t(guest.size() * 4);
    if (strip_merge->recording()) {
      strip_merge->OnPacketType3(header, opcode, mask.value_or(0), select_,
                                 range);
      ++recorded_packets;
    }
    if (mask && !(select_ & *mask)) {
      return;
    }
    switch (opcode) {
      case xenos::PM4_SET_CONSTANT: {
        const uint32_t type = payload[0] >> 16;
        const uint32_t base =
            (type == 4 ? 0x2000 : 0x4000 + type * 0x800) + (payload[0] & 0x7FF);
        for (size_t i = 1; i < payload.size(); ++i) {
          regs[uint32_t(base + i - 1)] = payload[i];
          guest_regs_[base + i - 1] = payload[i];
        }
      } break;
      case xenos::PM4_EVENT_WRITE_ZPD:
        counting_ = !counting_;
        break;
      case xenos::PM4_DRAW_INDX:
        regs[XE_GPU_REG_VGT_DRAW_INITIATOR] = payload[1];
        IssueDraw(*draw);
        break;
      case xenos::PM4_XE_SWAP:
        strip_merge->OnSwap();
        break;
      default:
        break;
    }
  }

  void Set(uint32_t reg, uint32_t value,
           std::optional<uint64_t> mask = std::nullopt) {
    uint32_t type = 4, base = 0x2000;
    if (reg >= 0x4000) {
      type = (reg - 0x4000) / 0x800;
      base = 0x4000 + type * 0x800;
    }
    Packet(xenos::PM4_SET_CONSTANT, {type << 16 | (reg - base), value}, mask);
  }
  static uint32_t FloatBits(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
  }

  void Select(uint64_t select) {
    select_ = select;
    strip_merge->OnBinSelect(select, tracing);
  }

  Window StripWindow(const Scene& scene, uint32_t strip, const Draw& draw) {
    const Window frame = {0, 0, scene.width, scene.frame_rows};
    Window window = draw.window.value_or(frame);
    window.bottom =
        std::min(window.bottom,
                 std::min((strip + 1) * scene.band_rows, scene.frame_rows));
    // Outside of the strip: nothing left of it.
    if (window.bottom <= strip * scene.band_rows) {
      window = {0, 0, 0, 0};
    }
    if (scene.change_window) {
      scene.change_window(strip, draw, window);
    }
    return window;
  }

  static uint32_t DestBase(const Scene& scene, uint32_t strip) {
    return 0x4000000 + strip * scene.band_rows * (scene.dest_pitch & ~31u) * 4;
  }

  void Resolve(const Scene& scene) {
    for (uint32_t j = 0; j < scene.strips; ++j) {
      const uint64_t mask = StripBits(scene, j);
      Set(XE_GPU_REG_PA_SC_WINDOW_OFFSET,
          (uint32_t(-int32_t(j * scene.band_rows)) & 0x7FFF) << 16, mask);
      Set(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL, 0, mask);
      Set(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR,
          scene.width | std::min((j + 1) * scene.band_rows, scene.frame_rows)
                            << 16,
          mask);
    }
    const uint32_t kCopyControl = uint32_t(1) << 20;
    Set(XE_GPU_REG_RB_MODECONTROL, uint32_t(xenos::EdramMode::kCopy));
    Set(XE_GPU_REG_RB_COPY_CONTROL, kCopyControl);
    Set(XE_GPU_REG_RB_COPY_DEST_INFO, uint32_t(xenos::ColorFormat::k_8_8_8_8)
                                          << 7);
    Set(XE_GPU_REG_RB_COPY_DEST_PITCH,
        scene.dest_pitch | scene.dest_height << 16);
    const float vertices[6] = {0.0f,
                               0.0f,
                               float(scene.width),
                               0.0f,
                               float(scene.width),
                               float(scene.frame_rows)};
    float* guest = memory_->TranslateVirtual<float*>(resolve_vertices_);
    for (uint32_t i = 0; i < 6; ++i) {
      guest[i] = xe::byte_swap(vertices[i]);
    }
    Set(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0,
        memory_->GetPhysicalAddress(resolve_vertices_) |
            uint32_t(xenos::FetchConstantType::kVertex));
    Set(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_1,
        6 << 2 | uint32_t(xenos::Endian::k8in32));
    for (uint32_t k = 0; k < scene.strips; ++k) {
      Set(XE_GPU_REG_RB_COPY_DEST_BASE, DestBase(scene, k),
          StripBits(scene, k));
    }
    const Draw resolve;
    if (scene.first_strip_resolve) {
      // The depth.
      Set(XE_GPU_REG_RB_COPY_CONTROL, kCopyControl | 4);
      DrawPacket(resolve, StripBits(scene, 0));
      Set(XE_GPU_REG_RB_COPY_CONTROL, kCopyControl);
    }
    if (scene.shared_resolve_packet) {
      DrawPacket(resolve, std::nullopt);
    } else {
      for (uint32_t k = 0; k < scene.strips; ++k) {
        DrawPacket(resolve, StripBits(scene, k));
      }
    }
    Set(XE_GPU_REG_RB_MODECONTROL, uint32_t(xenos::EdramMode::kColorDepth));
  }

  void DrawPacket(const Draw& draw, std::optional<uint64_t> mask) {
    // A rectangle list of 3 automatically made indices.
    Packet(xenos::PM4_DRAW_INDX,
           {0, 3 << 16 | uint32_t(xenos::SourceSelect::kAutoIndex) << 6 |
                   uint32_t(xenos::PrimitiveType::kRectangleList)},
           mask, &draw);
  }

  // The command buffer, once per strip.
  void Tiling(const Scene& scene) {
    for (uint32_t k = 0; k < scene.strips; ++k) {
      Select(StripBits(scene, k) | (k ? 0 : StripMerge::kFirstTileBit));
      strip_ = k;
      Set(XE_GPU_REG_RB_SURFACE_INFO,
          scene.width | uint32_t(xenos::MsaaSamples::k2X) << 16);
      Set(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR, 8192 | 8192 << 16);
      Set(XE_GPU_REG_PA_SU_SC_MODE_CNTL, kVertexOffset);
      Set(XE_GPU_REG_PA_SU_VTX_CNTL, 1);
      Set(XE_GPU_REG_RB_MODECONTROL, uint32_t(xenos::EdramMode::kColorDepth));
      for (uint32_t j = 0; j < scene.strips; ++j) {
        const uint64_t mask = StripBits(scene, j);
        Set(XE_GPU_REG_RB_SAMPLE_COUNT_ADDR,
            0x1000 + scene.query_slots[j] * 0x20, mask);
        // As D3D does ahead of the draws and again at the resolve.
        Set(XE_GPU_REG_RB_COPY_DEST_BASE, DestBase(scene, j), mask);
        Set(XE_GPU_REG_SHADER_CONSTANT_000_X + 4 * (256 + 100),
            FloatBits(float(j * scene.band_rows)), mask);
        if (scene.odd_constant) {
          Set(XE_GPU_REG_SHADER_CONSTANT_000_X + 4 * (256 + 200),
              FloatBits(j ? 0.25f : 7.5f), mask);
        }
      }
      if (scene.query) {
        Packet(xenos::PM4_EVENT_WRITE_ZPD, {0});
      }
      for (const Draw& draw : scene.draws) {
        if (k && draw.id == scene.later_strips_skip_id) {
          continue;
        }
        if (draw.id == scene.resolve_before_id) {
          Resolve(scene);
        }
        // The window of a draw is set for every strip ahead of it.
        for (uint32_t j = 0; j < scene.strips; ++j) {
          const uint64_t mask = StripBits(scene, j);
          // The whole of whatever surface, unlike the strips' windows.
          Window window = {0, 0, 8192, 8192};
          uint32_t offset = 0;
          if (!draw.own) {
            window = StripWindow(scene, j, draw);
            offset = scene.side_by_side
                         ? uint32_t(-int32_t(j * 320)) & 0x7FFF
                         : (uint32_t(-int32_t(j * scene.band_rows)) & 0x7FFF)
                               << 16;
          }
          Set(XE_GPU_REG_PA_SC_WINDOW_OFFSET, offset, mask);
          Set(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL,
              window.left | window.top << 16, mask);
          Set(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR,
              window.right | window.bottom << 16, mask);
        }
        Set(XE_GPU_REG_RB_COLOR_MASK, draw.no_output ? 0 : 0xF);
        for (uint32_t j = 0; j < scene.strips; ++j) {
          Set(XE_GPU_REG_PA_SU_LINE_CNTL, draw.id == scene.odd_state_id ? j : 0,
              StripBits(scene, j));
        }
        for (uint32_t j = 0; draw.other_row && j < scene.strips; ++j) {
          Set(XE_GPU_REG_SHADER_CONSTANT_000_X + 4 * (256 + 100),
              FloatBits(j ? 0.25f : 7.5f), StripBits(scene, j));
        }
        if (draw.own) {
          for (uint32_t j = 0; j < (draw.first_strip_only ? 1 : scene.strips);
               ++j) {
            DrawPacket(draw, StripBits(scene, j));
          }
        } else {
          DrawPacket(draw, std::nullopt);
        }
      }
      if (scene.query) {
        for (uint32_t j = 0; j < scene.strips; ++j) {
          Set(XE_GPU_REG_RB_SAMPLE_COUNT_ADDR,
              0x1000 + scene.query_end_slots[j] * 0x20, StripBits(scene, j));
        }
        Packet(xenos::PM4_EVENT_WRITE_ZPD, {0});
      }
      Resolve(scene);
    }
    Select(~uint64_t(0));
  }

  void Swap() { Packet(xenos::PM4_XE_SWAP, {0, 0, 0}); }

  // Whether the frame merged from start to end. What it covered and counted is
  // in covered and counted.
  bool Frame(const Scene& scene) {
    covered.clear();
    counted.clear();
    resolved_rows.clear();
    resolve_window_bottoms.clear();
    draw_index_ = 0;
    merged_draws = 0;
    skipped_draws = 0;
    recorded_packets = 0;
    counting_ = false;
    const uint32_t ends_before = ends;
    Tiling(scene);
    const bool merged = ends != ends_before && last_end_carry;
    Swap();
    std::sort(covered.begin(), covered.end());
    std::sort(counted.begin(), counted.end());
    return merged;
  }
  // The frame number (from 1) of the first merged one, 0 if none.
  uint32_t FramesUntilMerged(const Scene& scene, uint32_t limit = 2000) {
    for (uint32_t i = 1; i <= limit; ++i) {
      if (Frame(scene)) {
        return i;
      }
    }
    return 0;
  }

  // Covers what the scene drawn unmerged does.
  void RequireCovered(const Scene& scene) {
    const std::vector<Covered> got = covered, got_counted = counted;
    cvars::strip_merge = false;
    Frame(scene);
    cvars::strip_merge = true;
    REQUIRE(got == covered);
    REQUIRE(got_counted == counted);
  }

  void IssueDraw(const Draw& draw) {
    if (strip_merge->session_open() && !strip_merge->BeforeDraw(counting_)) {
      ++skipped_draws;
      return;
    }
    if (regs.Get<reg::RB_MODECONTROL>().edram_mode == xenos::EdramMode::kCopy) {
      uint32_t bottom = 0, clear_bottom = 0;
      if (fail_at_resolve && strip_merge->merging()) {
        strip_merge->Fail("something ahead of the resolve");
      }
      if (strip_merge->recording()) {
        bottom = strip_merge->NoteResolve(trace_writer_, clear_bottom);
      }
      if (bottom) {
        // Every strip's rows, to be cut back to the first strip's.
        REQUIRE(draw_util::GetResolveInfo(
            regs, *memory_, trace_writer_, 1, 1, xenos::kEdramTileCount, false,
            false, all_strips_resolve, bottom, clear_bottom));
        const uint32_t window_br = regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
        regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] =
            guest_regs_[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
        REQUIRE(draw_util::GetResolveInfo(regs, *memory_, trace_writer_, 1, 1,
                                          xenos::kEdramTileCount, false, false,
                                          first_strip_resolve));
        regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] = window_br;
      }
      resolved_rows.push_back(bottom);
      resolve_window_bottoms.push_back(
          regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] >> 16);
      return;
    }
    if (draw.left_out) {
      return;
    }
    const uint32_t index = draw_index_++;
    bool replicate = false, first_band_only = false;
    const bool fail_here = strip_merge->merging() && index == fail_at;
    if (strip_merge->recording()) {
      StripMerge::DrawInfo info;
      info.vertex_shader = draw.vertex_shader;
      info.pixel_shader = draw.pixel_shader;
      info.banded = strip_merge->IsSurfaceBanded();
      info.frame_space = strip_merge->IsFrameSpace();
      info.memexport = draw.memexport || (fail_here && !fail_in_update);
      strip_merge->CheckDraw(info);
      if (strip_merge->merging() && !strip_merge->failed()) {
        first_band_only = strip_merge->first_strip_only_draw();
        replicate = info.banded && (!info.frame_space || first_band_only);
      }
      strip_merge->TakeBackFailedDraw();
      if (fail_here && fail_in_update) {
        strip_merge->Fail("the update failed");
        replicate = false;
        strip_merge->TakeBackFailedDraw();
      }
    }
    merged_draws += strip_merge->merging() && !strip_merge->failed();
    const bool count =
        counting_ && !(count_checked && strip_merge->DrawCountedInFirstStrip());
    auto cover = [&](uint32_t strip, uint32_t top, uint32_t bottom) {
      if (top >= bottom) {
        return;
      }
      covered.emplace_back(draw.id, strip, top, bottom);
      if (count) {
        counted.emplace_back(draw.id, strip, top, bottom);
      }
    };
    const uint32_t tl = regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL];
    const uint32_t br = regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
    if ((tl & 0x3FFF) >= (br & 0x3FFF)) {
      return;
    }
    const uint32_t top = tl >> 16 & 0x3FFF, bottom = br >> 16 & 0x3FFF;
    if (draw.own) {
      for (uint32_t k = 0; k < (replicate && !first_band_only
                                    ? strip_merge->layout().strip_count
                                    : 1);
           ++k) {
        cover(strip_ + k, top, std::min(bottom, band_rows_));
      }
      return;
    }
    // In frame rows: cut into the bands it's drawn in.
    const uint32_t band_rows = band_rows_;
    for (uint32_t k = 0; k < StripMerge::kMaxStrips; ++k) {
      if (!strip_merge->merging() && k != strip_) {
        continue;
      }
      cover(k, std::max(top, k * band_rows),
            std::min(bottom, (k + 1) * band_rows));
    }
  }

  // The guest's registers are what the guest wrote.
  bool RegistersRestored() const {
    return regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL] ==
               guest_regs_.at(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL) &&
           regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] ==
               guest_regs_.at(XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR);
  }

  // Three draws in the frame, one reading the strip's row, between a clear at
  // the band and one at the end.
  Scene BasicScene() {
    Scene scene;
    band_rows_ = scene.band_rows;
    Draw clear;
    clear.id = 1;
    clear.vertex_shader = &vertex_shader;
    clear.own = true;
    Draw first;
    first.id = 2;
    first.vertex_shader = &vertex_shader;
    first.pixel_shader = &pixel_shader;
    Draw second = first;
    second.id = 3;
    second.pixel_shader = &row_pixel_shader;
    Draw third = first;
    third.id = 4;
    scene.draws = {clear, first, second, third};
    return scene;
  }

 private:
  Memory* memory_ = nullptr;
  TraceWriter trace_writer_;
  uint32_t resolve_vertices_ = 0;
  uint64_t select_ = 0;
  uint32_t strip_ = 0;
  uint32_t band_rows_ = 256;
  uint32_t draw_index_ = 0;
  bool counting_ = false;
  std::vector<uint32_t> guest_regs_ =
      std::vector<uint32_t>(RegisterFile::kRegisterCount);

 public:
  RegisterFile regs;
  std::unique_ptr<StripMerge> strip_merge;
  TestShader vertex_shader, pixel_shader, row_pixel_shader, odd_pixel_shader;

  // Of the last frame.
  std::vector<Covered> covered, counted;
  std::vector<uint32_t> resolved_rows, resolve_window_bottoms;
  // The merged first strip's last resolve, and as the strip's own.
  draw_util::ResolveInfo all_strips_resolve, first_strip_resolve;
  uint32_t merged_draws = 0, skipped_draws = 0, recorded_packets = 0;
  // Of all frames.
  uint32_t begins = 0, ends = 0, seeds = 0, carry_drops = 0;
  uint32_t last_end_band = 0, last_end_band_tile_rows = 0;
  bool last_end_carry = false;

  const char* refusal = nullptr;
  bool can_seed = true;
  bool tracing = false;
  // Draw of the merged first strip to fail at.
  uint32_t fail_at = UINT32_MAX;
  bool fail_in_update = false;
  bool fail_at_resolve = false;
  // Asks DrawCountedInFirstStrip, as the backend has to.
  bool count_checked = true;
};

TEST_CASE("strip_merge_basic", "[strip_merge]") {
  Game game;
  const Game::Scene scene = game.BasicScene();
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  // The first strip's draws, in place of three times as many.
  REQUIRE(game.merged_draws == 4);
  REQUIRE(game.skipped_draws == 2 * 5);
  // Once, to the frame's bottom.
  REQUIRE(game.resolved_rows == std::vector<uint32_t>{720});
  REQUIRE(game.last_end_band == 2);
  // The last strip has 208 of its 256 rows, tiles of 8 rows with 2x MSAA.
  REQUIRE(game.last_end_band_tile_rows == 26);
  REQUIRE(game.RegistersRestored());
  game.RequireCovered(scene);
}

TEST_CASE("strip_merge_off_and_tracing", "[strip_merge]") {
  Game game;
  const Game::Scene scene = game.BasicScene();
  cvars::strip_merge = false;
  REQUIRE(game.FramesUntilMerged(scene, 20) == 0);
  REQUIRE(game.recorded_packets == 0);
  cvars::strip_merge = true;
  game.tracing = true;
  REQUIRE(game.FramesUntilMerged(scene, 20) == 0);
  REQUIRE(game.recorded_packets == 0);
  game.tracing = false;
  // One less, as the registers have been set by now.
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged - 1);
  // Switched off, and a trace begun, while merging.
  cvars::strip_merge = false;
  REQUIRE(!game.Frame(scene));
  cvars::strip_merge = true;
  game.tracing = true;
  REQUIRE(!game.Frame(scene));
  game.tracing = false;
  REQUIRE(game.Frame(scene));
}

TEST_CASE("strip_merge_ended_in_the_middle", "[strip_merge]") {
  // The guest stops anywhere in a merged session: after a strip, or partway
  // through the first one. The backend is told, and it goes on afterwards.
  Game game;
  const Game::Scene scene = game.BasicScene();
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  Game::Scene cut = scene;
  cut.strips = 2;
  const uint32_t ends = game.ends;
  game.Frame(cut);
  REQUIRE(game.ends == ends + 1);
  REQUIRE(!game.strip_merge->session_open());
  REQUIRE(game.RegistersRestored());
  // Drew bands for a third strip that never came: noticed, and paused.
  REQUIRE(!game.Frame(scene));
  REQUIRE(game.FramesUntilMerged(scene) != 0);
  // A swap right after a draw of the first strip.
  game.Select(Game::StripBits(scene, 0) | StripMerge::kFirstTileBit);
  game.Set(XE_GPU_REG_RB_COLOR_MASK, 0xF);
  game.DrawPacket(scene.draws[1], std::nullopt);
  game.Swap();
  REQUIRE(!game.strip_merge->session_open());
  REQUIRE(!game.strip_merge->merging());
  REQUIRE(game.RegistersRestored());
  // The same in a session that isn't recorded.
  game.Select(Game::StripBits(scene, 0) | StripMerge::kFirstTileBit);
  REQUIRE(game.strip_merge->session_open());
  REQUIRE(!game.strip_merge->recording());
  game.DrawPacket(scene.draws[1], std::nullopt);
  game.Swap();
  REQUIRE(!game.strip_merge->session_open());
}

TEST_CASE("strip_merge_first_strip_failure", "[strip_merge]") {
  // At every draw, seen by the draw checks or only when the render targets are
  // set up, with a query counting and without: nothing is lost or drawn twice,
  // and nothing is counted twice.
  for (uint32_t variant = 0; variant < 4; ++variant) {
    const bool in_update = (variant & 1) != 0;
    for (uint32_t draw = 0; draw < 4; ++draw) {
      CAPTURE(variant, draw);
      Game game;
      Game::Scene scene = game.BasicScene();
      scene.resolve_before_id = (variant & 2) ? 3 : 0;
      scene.query = true;
      REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
      game.RequireCovered(scene);
      REQUIRE(game.counted.size() == 4 * 3);
      REQUIRE(game.Frame(scene));
      game.fail_at = draw;
      game.fail_in_update = in_update;
      REQUIRE(!game.Frame(scene));
      REQUIRE(game.last_end_band == 0);
      REQUIRE(!game.last_end_carry);
      // What the failed first strip counted for the later strips stays counted
      // though it's drawn again.
      game.RequireCovered(scene);
      // Not asking counts those draws again.
      if (draw) {
        game.fail_at = UINT32_MAX;
        REQUIRE(game.FramesUntilMerged(scene) != 0);
        game.fail_at = draw;
        game.count_checked = false;
        REQUIRE(!game.Frame(scene));
        REQUIRE(game.counted.size() == 4 * 3 + draw * 2);
      }
    }
  }
}

TEST_CASE("strip_merge_failure_at_a_resolve", "[strip_merge]") {
  Game game;
  const Game::Scene scene = game.BasicScene();
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  game.fail_at_resolve = true;
  REQUIRE(!game.Frame(scene));
  // Each strip its own rows, in its own window.
  REQUIRE(game.resolved_rows == std::vector<uint32_t>{0, 0, 0});
  REQUIRE(game.resolve_window_bottoms == std::vector<uint32_t>{256, 512, 720});
  game.RequireCovered(scene);
}

TEST_CASE("strip_merge_resolve_cut_to_the_first_strip", "[strip_merge]") {
  // What the first strip resolves once a merged resolve can't be done.
  Game game;
  Game::Scene scene = game.BasicScene();
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  draw_util::ResolveInfo cut = game.all_strips_resolve;
  const draw_util::ResolveInfo& own = game.first_strip_resolve;
  REQUIRE(cut.height_div_8 * 8 == 720);
  REQUIRE(own.height_div_8 * 8 == 256);
  REQUIRE(cut.copy_dest_extent_length > own.copy_dest_extent_length);
  cut.LimitToFirstStrip(256);
  REQUIRE(cut.height_div_8 == own.height_div_8);
  REQUIRE(cut.copy_dest_base == own.copy_dest_base);
  REQUIRE(cut.copy_dest_extent_start == own.copy_dest_extent_start);
  REQUIRE(cut.copy_dest_extent_length == own.copy_dest_extent_length);
  REQUIRE(cut.strip_merge_clear_bottom == 0);
}

TEST_CASE("strip_merge_pauses", "[strip_merge]") {
  Game game;
  const Game::Scene scene = game.BasicScene();
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  // Failures of the first strip: 120 sessions, twice as many each time.
  for (uint32_t pause : {120, 240, 480, 960, 1920, 1920}) {
    CAPTURE(pause);
    game.fail_at = 1;
    REQUIRE(!game.Frame(scene));
    game.fail_at = UINT32_MAX;
    // Unrecorded but for the last ones, which learn.
    REQUIRE(!game.Frame(scene));
    REQUIRE(game.recorded_packets == 0);
    REQUIRE(game.FramesUntilMerged(scene, 3000) + 1 == pause + 1);
  }
  // After 300 merged sessions, the strips are looked at again.
  for (uint32_t i = 0; i < 400 && game.Frame(scene); ++i) {
  }
  REQUIRE(game.begins == 300);
  REQUIRE(game.Frame(scene));
  // Having gone well, the next pause is short again.
  game.fail_at = 1;
  REQUIRE(!game.Frame(scene));
  game.fail_at = UINT32_MAX;
  REQUIRE(game.FramesUntilMerged(scene) == 121);
}

TEST_CASE("strip_merge_later_strip_failure", "[strip_merge]") {
  Game game;
  const Game::Scene scene = game.BasicScene();
  Game::Scene shorter = scene;
  shorter.later_strips_skip_id = 3;
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  for (uint32_t pause : {120, 240, 480, 960, 1920, 3840, 7680, 7680}) {
    CAPTURE(pause);
    // The first strip draws what the later ones don't: too late to recover.
    REQUIRE(game.Frame(shorter));
    REQUIRE(game.FramesUntilMerged(scene, 10000) == pause + 1);
  }
}

TEST_CASE("strip_merge_never_mergeable", "[strip_merge]") {
  // Sessions that fail to learn go unrecorded, for longer each time.
  Game game;
  Game::Scene scene = game.BasicScene();
  scene.side_by_side = true;
  std::vector<uint32_t> unrecorded_runs;
  uint32_t run = 0, recorded = 0;
  for (uint32_t i = 0; i < 1200; ++i) {
    REQUIRE(!game.Frame(scene));
    game.RequireCovered(scene);
    game.Frame(scene);
    if (game.recorded_packets) {
      ++recorded;
      if (run) {
        unrecorded_runs.push_back(run);
      }
      run = 0;
    } else {
      ++run;
    }
  }
  REQUIRE(game.begins == 0);
  REQUIRE(unrecorded_runs.size() >= 5);
  REQUIRE(std::is_sorted(unrecorded_runs.begin(), unrecorded_runs.end()));
  REQUIRE(unrecorded_runs.back() == 256);
  REQUIRE(recorded < 20);
}

TEST_CASE("strip_merge_layout_let_go", "[strip_merge]") {
  Game game;
  const Game::Scene scene = game.BasicScene();
  Game::Scene other = scene;
  other.strips = 2;
  other.frame_rows = 512;
  other.dest_height = 512;
  other.bin_shift = 1;
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  const uint32_t drops = game.carry_drops;
  // Another scene can't merge while the layout of the last one is kept, but
  // for 30 swaps only.
  const uint32_t frames = game.FramesUntilMerged(other);
  REQUIRE(frames > 30);
  REQUIRE(frames <= 34);
  REQUIRE(game.carry_drops > drops);
  game.RequireCovered(other);
  // Shown in turns, neither gets the other's bands.
  for (uint32_t i = 0; i < 100; ++i) {
    game.Frame(scene);
    game.RequireCovered(scene);
    game.Frame(other);
    game.RequireCovered(other);
  }
}

TEST_CASE("strip_merge_queries", "[strip_merge]") {
  Game game;
  Game::Scene scene = game.BasicScene();
  scene.query = true;
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  game.RequireCovered(scene);
  REQUIRE(!game.counted.empty());
  // A slot of several strips: the game would get the last one's count alone.
  // All strips', two later ones', and one the first strip ends its query in.
  using Slots = std::array<uint32_t, 3>;
  for (const auto& [begin, end] : {std::pair(Slots{0, 0, 0}, Slots{0, 0, 0}),
                                   std::pair(Slots{0, 1, 1}, Slots{0, 1, 1}),
                                   std::pair(Slots{0, 1, 2}, Slots{1, 0, 3})}) {
    CAPTURE(begin, end);
    Game shared_slot;
    scene.query_slots = begin;
    scene.query_end_slots = end;
    CHECK(shared_slot.FramesUntilMerged(scene, 100) == 0);
  }
  // Without a query, the slot doesn't matter.
  Game no_query;
  scene.query = false;
  REQUIRE(no_query.FramesUntilMerged(scene) == kFirstMerged);
}

TEST_CASE("strip_merge_own_constants", "[strip_merge]") {
  // The strips' values of a constant nothing reads needn't fit.
  Game game;
  Game::Scene scene = game.BasicScene();
  scene.odd_constant = true;
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  // Read in a merged session, it does matter: the first strip fails.
  Game::Scene reading = scene;
  reading.draws[1].pixel_shader = &game.odd_pixel_shader;
  REQUIRE(!game.Frame(reading));
  REQUIRE(game.last_end_band == 0);
  game.RequireCovered(reading);
  REQUIRE(game.FramesUntilMerged(reading, 600) == 0);
  // From the start, by the first draw in the strips' windows or by one that
  // sees the same values as a draw before it that doesn't read the constant.
  for (uint32_t i : {1, 3}) {
    CAPTURE(i);
    Game from_start;
    reading = from_start.BasicScene();
    reading.odd_constant = true;
    reading.draws[i].pixel_shader = &from_start.odd_pixel_shader;
    CHECK(from_start.FramesUntilMerged(reading, 100) == 0);
    CHECK(from_start.begins == 0);
  }
  // A draw that draws nothing reads none, whatever the strips set before it.
  Game left_out;
  scene = left_out.BasicScene();
  scene.draws[1].pixel_shader = &left_out.row_pixel_shader;
  scene.draws[2].pixel_shader = &left_out.pixel_shader;
  scene.draws[2].other_row = true;
  scene.draws[3].left_out = true;
  CHECK(left_out.FramesUntilMerged(scene) == kFirstMerged);
}

TEST_CASE("strip_merge_own_constants_named_only", "[strip_merge]") {
  // A draw that draws nothing and an operation without a result don't read the
  // constant. A draw that does in a merged session fails the first strip.
  for (const bool no_output : {false, true}) {
    CAPTURE(no_output);
    Game game;
    TestShader naming_pixel_shader(xenos::ShaderType::kPixel, 7);
    naming_pixel_shader.ReadFloat(200, false);
    Game::Scene scene = game.BasicScene();
    scene.odd_constant = true;
    scene.draws[1].no_output = no_output;
    scene.draws[1].pixel_shader =
        no_output ? &game.odd_pixel_shader : &naming_pixel_shader;
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    scene.draws[2].pixel_shader = &game.odd_pixel_shader;
    CHECK(!game.Frame(scene));
    CHECK(game.last_end_band == 0);
  }
}

// What NoteOwnFloatReads goes by.
TEST_CASE("strip_merge_shader_constant_components", "[strip_merge]") {
  for (const bool indexed : {false, true}) {
    // mul r0, c5.xxxx, r0 or mul r0, c[5 + a0].xxxx, r0.
    const uint32_t ucode[] = {
        // exece of one instruction at 1.
        1 | (1 << 12),
        0x2000,
        0,
        (0xF << 16) | (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26),
        (0x6C << 16) | (indexed ? (uint32_t(1) << 31) | (1 << 29) : 0),
        (5 << 16) | (uint32_t(ucode::AluVectorOpcode::kMul) << 24) |
            (uint32_t(3) << 29),
    };
    Shader shader(xenos::ShaderType::kPixel, 1, ucode, xe::countof(ucode),
                  std::endian::native);
    StringBuffer disassembly;
    shader.AnalyzeUcode(disassembly);
    const Shader::ConstantRegisterMap& map = shader.constant_register_map();
    REQUIRE(map.float_dynamic_addressing == indexed);
    CHECK(map.float_count == (indexed ? 256 : 1));
    for (uint32_t i = 0; i < 256 * 4; ++i) {
      const bool read = (map.float_component_bitmap[i >> 6] >> (i & 63)) & 1;
      CHECK(read == (indexed || i == 5 * 4));
    }
  }
}

TEST_CASE("strip_merge_windows", "[strip_merge]") {
  // Draws in windows of their own, cut by the strips: in one, two or all of
  // them, and in none.
  for (const Game::Window& window :
       std::initializer_list<Game::Window>{{0, 0, 1280, 720},
                                           {64, 0, 640, 720},
                                           {0, 300, 1280, 400},
                                           {10, 200, 20, 600},
                                           {0, 512, 1280, 720},
                                           {0, 600, 100, 720},
                                           {0, 0, 100, 100},
                                           {100, 0, 100, 720}}) {
    CAPTURE(window.left, window.top, window.right, window.bottom);
    Game game;
    Game::Scene scene = game.BasicScene();
    scene.query = true;
    scene.draws[2].window = window;
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    game.RequireCovered(scene);
    REQUIRE(game.RegistersRestored());
  }
  // Windows that aren't cut from one: another column in the second strip.
  Game game;
  Game::Scene scene = game.BasicScene();
  scene.draws[2].window = Game::Window{64, 0, 640, 720};
  const Game::Scene good = scene;
  scene.change_window = [](uint32_t strip, const Game::Draw& draw,
                           Game::Window& window) {
    if (strip == 1 && draw.id == 3) {
      window.left += 32;
    }
  };
  REQUIRE(game.FramesUntilMerged(scene, 100) == 0);
  // Coming up while merging, seen at the draw.
  for (uint32_t id : {2, 3}) {
    CAPTURE(id);
    scene.change_window = [id](uint32_t strip, const Game::Draw& draw,
                               Game::Window& window) {
      if (strip == 1 && draw.id == id) {
        window.left += 32;
      }
    };
    Game later;
    REQUIRE(later.FramesUntilMerged(good) == kFirstMerged);
    REQUIRE(!later.Frame(scene));
    REQUIRE(later.last_end_band == 0);
    later.RequireCovered(scene);
  }
}

TEST_CASE("strip_merge_no_output_draws", "[strip_merge]") {
  // Without color, depth or a query, the windows of a draw don't matter.
  Game game;
  Game::Scene scene = game.BasicScene();
  scene.draws[1].no_output = true;
  scene.draws[1].window = Game::Window{64, 0, 640, 720};
  scene.change_window = [](uint32_t strip, const Game::Draw& draw,
                           Game::Window& window) {
    if (strip == 1 && draw.id == 2) {
      window.left += 32;
    }
  };
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  // Counted by one, they do.
  Game query;
  scene.query = true;
  REQUIRE(query.FramesUntilMerged(scene, 100) == 0);
  // Nor does its state.
  scene.change_window = nullptr;
  scene.query = false;
  scene.odd_state_id = 2;
  Game state;
  REQUIRE(state.FramesUntilMerged(scene) == kFirstMerged);
  scene.query = true;
  Game query_state;
  REQUIRE(query_state.FramesUntilMerged(scene, 100) == 0);
}

TEST_CASE("strip_merge_first_strip_only", "[strip_merge]") {
  // D3D's clear of the first tile, and a resolve in the first strip alone.
  for (bool draw : {false, true}) {
    for (bool resolve : {false, true}) {
      CAPTURE(draw, resolve);
      Game game;
      Game::Scene scene = game.BasicScene();
      scene.first_strip_resolve = resolve;
      if (draw) {
        Game::Draw clear = scene.draws[0];
        clear.id = 9;
        clear.first_strip_only = true;
        clear.pixel_shader = &game.pixel_shader;
        scene.draws.insert(scene.draws.begin() + 1, clear);
      }
      REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
      REQUIRE(game.resolved_rows == (resolve ? std::vector<uint32_t>{256, 720}
                                             : std::vector<uint32_t>{720}));
      game.RequireCovered(scene);
      // More shared draws than in the verified frames don't move it.
      Game::Scene longer = scene;
      Game::Draw more = scene.draws.back();
      more.id = 10;
      longer.draws.insert(longer.draws.begin(), more);
      REQUIRE(game.Frame(longer));
      game.RequireCovered(longer);
      REQUIRE(game.Frame(longer));
    }
  }
}

TEST_CASE("strip_merge_resolves", "[strip_merge]") {
  // In a packet every strip runs, placed by the strip's own registers.
  Game shared;
  Game::Scene scene = shared.BasicScene();
  scene.shared_resolve_packet = true;
  REQUIRE(shared.FramesUntilMerged(scene) == kFirstMerged);
  REQUIRE(shared.resolved_rows == std::vector<uint32_t>{720});
  shared.RequireCovered(scene);
  // To a texture of another size while merging.
  for (bool pitch : {false, true}) {
    CAPTURE(pitch);
    Game game;
    scene = game.BasicScene();
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    if (pitch) {
      scene.dest_pitch = 1312;
    } else {
      scene.dest_height = 736;
    }
    REQUIRE(!game.Frame(scene));
    REQUIRE(game.last_end_band == 0);
    // Resolved strip by strip.
    REQUIRE(game.resolved_rows == std::vector<uint32_t>{0, 0, 0});
    game.RequireCovered(scene);
  }
}

TEST_CASE("strip_merge_refused", "[strip_merge]") {
  // By the backend, which then isn't told of an end.
  Game game;
  const Game::Scene scene = game.BasicScene();
  game.refusal = "no";
  REQUIRE(game.FramesUntilMerged(scene, 400) == 0);
  REQUIRE(game.begins > 0);
  REQUIRE(game.ends == 0);
  game.RequireCovered(scene);
  // Without a carry the later bands would start wrong: never merged.
  Game no_carry;
  no_carry.can_seed = false;
  REQUIRE(no_carry.FramesUntilMerged(no_carry.BasicScene(), 100) == 0);
  REQUIRE(no_carry.seeds > 0);
  REQUIRE(no_carry.begins == 0);
}

TEST_CASE("strip_merge_draw_role", "[strip_merge]") {
  // Any part of it makes it another role.
  const StripMerge::DrawRole role;
  REQUIRE(role == StripMerge::DrawRole());
  StripMerge::DrawRole other[8];
  other[0].session = 1;
  other[1].strip_index = 1;
  other[2].mode = 1;
  other[3].session_open = true;
  other[4].recording = true;
  other[5].failed = true;
  other[6].frame_space = true;
  other[7].first_strip_draw = true;
  for (const StripMerge::DrawRole& changed : other) {
    REQUIRE(role != changed);
  }
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
