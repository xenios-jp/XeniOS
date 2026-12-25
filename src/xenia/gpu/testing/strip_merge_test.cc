/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "third_party/glslang/SPIRV/GLSL.std.450.h"

#include "xenia/base/cvar.h"
#include "xenia/base/memory.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/render_target_cache.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/spirv_shader.h"
#include "xenia/gpu/spirv_shader_translator.h"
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
      : Shader(type, hash, nullptr, 0) {
    is_ucode_analyzed_ = true;
  }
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
  TestShader& FetchVertices(uint32_t fetch_constant) {
    VertexBinding binding = {};
    binding.fetch_constant = fetch_constant;
    vertex_bindings_.push_back(binding);
    return *this;
  }
  TestShader& Sample(uint32_t fetch_constant) {
    TextureBinding binding = {};
    binding.fetch_constant = fetch_constant;
    texture_bindings_.push_back(binding);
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
    // Where the strips resolve to.
    kPicture = 0x4000000,
    kPictureRowBytes = 1280 * 4,
    kPictureFetchConstant = 1,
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
    // An own one whose window every strip sets in the same packet.
    bool shared_window = false;
    // Own, each strip's vertices at another place, which a packet every strip
    // runs sets (physical, 6 dwords each).
    std::array<uint32_t, 3> vertices = {};
    bool no_output = false;
    // The backend finds that it draws nothing, and leaves it out.
    bool left_out = false;
    // Pixel constant 100 from this draw on: other than the strip's row in every
    // strip.
    bool other_row = false;
    bool memexport = false;
    // Samples the picture the strips resolve to.
    bool samples_picture = false;
    // Where the texture is from this draw on, if not 0.
    uint32_t texture_address = 0;
    // Clears depth in the rows of the window through a 4x view of the strips'
    // depth: rows of the frame if placed, moved by the strips' window offsets,
    // else of the strip's band.
    bool depth_clear = false;
    bool placed = false;
    // Cut by the strips' windows, which only a placed one is.
    bool cut = false;
    // The window offset moves its window alone, not its vertices.
    bool scissor_only = false;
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
    // Every strip resolves another surface to where its own registers say, in a
    // packet they share, right after its draws.
    bool other_surface_resolve = false;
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
    // Off the start of the picture's first page.
    uint32_t dest_offset = 0;
    // The resolve at the end goes this far past the picture.
    uint32_t end_dest_offset = 0;
  };

  Game()
      : trace_writer_(nullptr),
        vertex_shader(xenos::ShaderType::kVertex, 1),
        pixel_shader(xenos::ShaderType::kPixel, 2),
        row_pixel_shader(xenos::ShaderType::kPixel, 3),
        odd_pixel_shader(xenos::ShaderType::kPixel, 4),
        sampling_pixel_shader(xenos::ShaderType::kPixel, 5) {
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
    sampling_pixel_shader.Sample(kPictureFetchConstant);
    resolve_vertices_ =
        memory_->SystemHeapAlloc(6 * sizeof(float), 0x20, kSystemHeapPhysical);
    REQUIRE(resolve_vertices_);
  }
  ~Game() {
    memory_->SystemHeapFree(resolve_vertices_);
    for (uint32_t address : vertices_) {
      memory_->SystemHeapFree(address);
    }
  }

  // Backend.
  const char* StripMergeBegin(const StripMerge::Layout& layout) override {
    ++begins;
    begin_carry_age = frame_number - carry_frame;
    saves.clear();
    return refusal;
  }
  void StripMergeEnd(uint32_t band, bool carry,
                     uint32_t band_tile_rows) override {
    ++ends;
    last_end_band = band;
    last_end_carry = carry;
    carry_frame = carry ? frame_number : 0;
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
    carry_frame = can_seed ? frame_number : 0;
    return can_seed;
  }
  void StripMergeDropCarry() override { ++carry_drops; }
  bool StripMergeMemoryUnfinished(uint32_t address, uint32_t length) override {
    return false;
  }

  bool StripMergeSaveMemory(uint32_t address, uint32_t length) override {
    REQUIRE(!((address - kPicture) % kPictureRowBytes));
    const uint32_t row = (address - kPicture) / kPictureRowBytes;
    // Nothing of the first strip's rows, nor past the picture's last tiles.
    REQUIRE(row >= band_rows_);
    REQUIRE((address - kPicture + length) <=
            uint32_t(picture.size()) * kPictureRowBytes);
    const uint32_t rows = (length + kPictureRowBytes - 1) / kPictureRowBytes;
    saves.emplace_back(row,
                       std::vector<uint32_t>(picture.begin() + row,
                                             picture.begin() + row + rows));
    return can_save;
  }
  void StripMergeRestoreMemory() override {
    ++restores;
    for (const auto& [row, rows] : saves) {
      std::copy(rows.begin(), rows.end(), picture.begin() + row);
    }
    saves.clear();
  }
  void StripMergeFinishResolves() override {
    if (fail_at_finish) {
      strip_merge->Fail("a resolve left to the end of the pass");
    }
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
    return kPicture + scene.dest_offset +
           strip * scene.band_rows * (scene.dest_pitch & ~31u) * 4;
  }

  // For sampling_pixel_shader.
  void SetPictureTexture(uint32_t address = kPicture) {
    const uint32_t fetch =
        XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 6 * kPictureFetchConstant;
    Set(fetch, uint32_t(xenos::FetchConstantType::kTexture) |
                   (1280 >> 5) << 22 | uint32_t(1) << 31);
    Set(fetch + 1, uint32_t(xenos::TextureFormat::k_8_8_8_8) | address);
    Set(fetch + 2, (1280 - 1) | (720 - 1) << 13);
    Set(fetch + 5, uint32_t(xenos::DataDimension::k2DOrStacked) << 9);
  }

  void Resolve(const Scene& scene, uint32_t past_picture = 0) {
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
    Set(XE_GPU_REG_RB_COLOR_INFO, resolve_edram_base);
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
      Set(XE_GPU_REG_RB_COPY_DEST_BASE, DestBase(scene, k) + past_picture,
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
          const std::optional<uint64_t> mask =
              draw.shared_window ? std::nullopt
                                 : std::optional(StripBits(scene, j));
          // The whole of whatever surface, unlike the strips' windows.
          Window window = {0, 0, 8192, 8192};
          uint32_t offset = 0;
          if (draw.depth_clear ? draw.placed : !draw.own) {
            if (!draw.depth_clear) {
              window = StripWindow(scene, j, draw);
            } else if (draw.cut) {
              window = StripWindow(scene, j, Draw());
            }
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
        if (draw.depth_clear && !draw.own && !draw.placed) {
          // As D3D does for draws the strips don't move.
          Set(XE_GPU_REG_PA_SC_WINDOW_OFFSET, 0);
        }
        Set(XE_GPU_REG_RB_COLOR_MASK, draw.no_output ? 0 : 0xF);
        if (draw.texture_address) {
          SetPictureTexture(draw.texture_address);
        }
        for (uint32_t j = 0; j < scene.strips; ++j) {
          Set(XE_GPU_REG_PA_SU_LINE_CNTL, draw.id == scene.odd_state_id ? j : 0,
              StripBits(scene, j));
        }
        for (uint32_t j = 0; draw.other_row && j < scene.strips; ++j) {
          Set(XE_GPU_REG_SHADER_CONSTANT_000_X + 4 * (256 + 100),
              FloatBits(j ? 0.25f : 7.5f), StripBits(scene, j));
        }
        if (draw.depth_clear) {
          Set(XE_GPU_REG_RB_SURFACE_INFO,
              scene.width / 2 | uint32_t(xenos::MsaaSamples::k4X) << 16);
          Set(XE_GPU_REG_PA_SU_SC_MODE_CNTL,
              draw.scissor_only ? 0 : kVertexOffset);
        }
        if (draw.own) {
          for (uint32_t j = 0; j < (draw.first_strip_only ? 1 : scene.strips);
               ++j) {
            if (draw.vertices[j]) {
              Set(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0,
                  draw.vertices[j] |
                      uint32_t(xenos::FetchConstantType::kVertex));
              Set(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_1,
                  6 << 2 | uint32_t(xenos::Endian::k8in32));
            }
            DrawPacket(draw, StripBits(scene, j));
          }
        } else {
          DrawPacket(draw, std::nullopt);
        }
        if (draw.depth_clear) {
          Set(XE_GPU_REG_RB_SURFACE_INFO,
              scene.width | uint32_t(xenos::MsaaSamples::k2X) << 16);
          Set(XE_GPU_REG_PA_SU_SC_MODE_CNTL, kVertexOffset);
        }
      }
      if (scene.query) {
        for (uint32_t j = 0; j < scene.strips; ++j) {
          Set(XE_GPU_REG_RB_SAMPLE_COUNT_ADDR,
              0x1000 + scene.query_end_slots[j] * 0x20, StripBits(scene, j));
        }
        Packet(xenos::PM4_EVENT_WRITE_ZPD, {0});
      }
      if (scene.other_surface_resolve) {
        Set(XE_GPU_REG_RB_SURFACE_INFO,
            scene.width / 2 | uint32_t(xenos::MsaaSamples::k1X) << 16);
        Set(XE_GPU_REG_RB_MODECONTROL, uint32_t(xenos::EdramMode::kCopy));
        DrawPacket(Draw(), std::nullopt);
        Set(XE_GPU_REG_RB_MODECONTROL, uint32_t(xenos::EdramMode::kColorDepth));
        Set(XE_GPU_REG_RB_SURFACE_INFO,
            scene.width | uint32_t(xenos::MsaaSamples::k2X) << 16);
      }
      Resolve(scene, scene.end_dest_offset);
    }
    Select(~uint64_t(0));
  }

  void Swap() { Packet(xenos::PM4_XE_SWAP, {0, 0, 0}); }

  // Forgets what the pass before covered and counted.
  void BeginPass() {
    covered.clear();
    counted.clear();
    resolved_rows.clear();
    resolve_window_bottoms.clear();
    sampled.clear();
    every_strips_draws.clear();
    draw_index_ = 0;
    merged_draws = 0;
    band_draws = 0;
    skipped_draws = 0;
    recorded_packets = 0;
    counting_ = false;
  }
  // Whether the frame merged from start to end. What it covered and counted is
  // in covered and counted.
  bool Frame(const Scene& scene) {
    ++frame_number;
    BeginPass();
    const uint32_t ends_before = ends;
    Tiling(scene);
    const bool merged = ends != ends_before && last_end_carry;
    Swap();
    std::sort(covered.begin(), covered.end());
    std::sort(counted.begin(), counted.end());
    return merged;
  }
  // A frame of several tiling passes, any of which may be missing: which ones
  // merged, and how many packets of each were recorded.
  struct Passes {
    bool merged[8] = {};
    uint32_t packets[8] = {};
  };
  Passes PassFrame(const std::vector<const Scene*>& scenes) {
    Passes result;
    REQUIRE(scenes.size() <= xe::countof(result.merged));
    ++frame_number;
    uint32_t pass = 0;
    for (const Scene* scene : scenes) {
      if (scene) {
        BeginPass();
        if (before_pass) {
          before_pass(pass);
        }
        const uint32_t ends_before = ends;
        Tiling(*scene);
        result.merged[pass] = ends != ends_before && last_end_carry;
        result.packets[pass] = recorded_packets;
      }
      ++pass;
    }
    Swap();
    return result;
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

  // The later strips sampled what they do unmerged (the first one sampled while
  // merging).
  void RequireLaterStripsSampled(const Scene& scene) {
    auto later_strips = [&] {
      auto all = sampled;
      std::erase_if(all, [](const auto& s) { return !std::get<1>(s); });
      return all;
    };
    const auto got = later_strips();
    REQUIRE(!got.empty());
    cvars::strip_merge = false;
    Frame(scene);
    cvars::strip_merge = true;
    REQUIRE(got == later_strips());
  }

  void IssueDraw(const Draw& draw) {
    if (strip_merge->session_open() &&
        !strip_merge->BeforeDraw(counting_, draw.vertex_shader)) {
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
      const uint32_t own_bottom = std::min((strip_ + 1) * band_rows_, 720u);
      for (uint32_t row = strip_ * band_rows_;
           row < std::max(bottom, own_bottom) && row < picture.size(); ++row) {
        picture[row] = frame_number;
      }
      resolve_window_bottoms.push_back(
          regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] >> 16);
      return;
    }
    if (draw.left_out) {
      return;
    }
    // Only a merged draw is placed where the strip's band is.
    band_draws += strip_merge->NeedsStripBands();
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
      if (!draw.own && !draw.depth_clear) {
        // 2x at 80x8 pixels a tile.
        const uint32_t rows =
            regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] >> 16 & 0x3FFF;
        strip_merge->NoteDrawTiles(
            edram_base,
            std::min({rows - std::min(rows, strip_ * band_rows_), band_rows_,
                      draw_rows}) /
                8 * (1280 / 80),
            info.banded);
      }
      if (strip_merge->merging() && !strip_merge->failed()) {
        first_band_only = strip_merge->first_strip_only_draw();
        replicate = info.banded && (!info.frame_space || first_band_only);
      }
      strip_merge->TakeBackFailedDraw();
      if (strip_merge->merging() && info.banded &&
          !strip_merge->CheckBandFitsEdram(edram_base)) {
        replicate = false;
        strip_merge->TakeBackFailedDraw();
      }
      if (fail_here && fail_in_update) {
        strip_merge->Fail("the update failed");
        replicate = false;
        strip_merge->TakeBackFailedDraw();
      }
    }
    uint32_t clear_bands = 1;
    if (draw.depth_clear && strip_merge->merging() && !strip_merge->failed()) {
      // RenderTargetCache::GetDepthClearRetarget, else a 4x render target takes
      // the tiles, and the next draw takes them back into every band. It can't
      // if they were the strips' before (CheckStripMergeTransfers) or the clear
      // is at one place in the frame (NoteStripMergePlacedDraw).
      if ((strip_merge->current_packet_own() && !strip_merge->IsFrameSpace()) ||
          (!index && !strip_merge->IsPlacedInFrame())) {
        clear_bands = strip_merge->first_strip_only_draw()
                          ? 1
                          : strip_merge->layout().strip_count;
      } else {
        strip_merge->Fail(
            "a draw over the strip's rows through another surface");
        strip_merge->TakeBackFailedDraw();
      }
    }
    merged_draws += strip_merge->merging() && !strip_merge->failed();
    if (strip_merge->merging()) {
      StripMerge::DrawInfo info;
      info.vertex_shader = draw.vertex_shader;
      info.pixel_shader = draw.pixel_shader;
      info.banded = draws_banded && strip_merge->IsSurfaceBanded();
      info.frame_space = strip_merge->IsFrameSpace();
      if (strip_merge->IsEveryStripsOwnDraw(info, counting_)) {
        every_strips_draws.push_back(draw.id);
      }
    }
    if (draw.samples_picture &&
        !(strip_merge->merging() && !strip_merge->failed())) {
      // How old what each strip sees in its rows is, in frames.
      for (uint32_t row = strip_ * band_rows_;
           row < std::min((strip_ + 1) * band_rows_, 720u); row += 8) {
        sampled.emplace_back(draw.id, strip_, row, frame_number - picture[row]);
      }
    }
    if (fail_here) {
      restores_before_failed_draw = restores;
    }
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
    if (draw.depth_clear) {
      const int32_t offset =
          regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset;
      auto band_row = [&](uint32_t row) {
        return uint32_t(
            std::clamp(int32_t(row) + offset, 0, int32_t(band_rows_)));
      };
      for (uint32_t k = 0; k < clear_bands; ++k) {
        cover(strip_ + k, band_row(draw.window->top),
              band_row(draw.window->bottom));
      }
      return;
    }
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

  // Physical memory for a draw's vertices, and other ones in it.
  uint32_t NewVertices() {
    const uint32_t address =
        memory_->SystemHeapAlloc(6 * sizeof(float), 0x20, kSystemHeapPhysical);
    vertices_.push_back(address);
    const uint32_t physical = memory_->GetPhysicalAddress(address);
    SetVertices(physical, 100.0f);
    return physical;
  }
  void SetVertices(uint32_t physical, float bottom) {
    float* guest = memory_->TranslatePhysical<float*>(physical);
    const float positions[] = {0.0f, 0.0f, 640.0f, 0.0f, 640.0f, bottom};
    for (size_t i = 0; i < std::size(positions); ++i) {
      guest[i] = xe::byte_swap(positions[i]);
    }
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
  std::vector<uint32_t> vertices_;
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
  TestShader vertex_shader, pixel_shader, row_pixel_shader, odd_pixel_shader,
      sampling_pixel_shader;

  // Of the last frame.
  std::vector<Covered> covered, counted;
  std::vector<uint32_t> resolved_rows, resolve_window_bottoms;
  std::vector<uint32_t> every_strips_draws;
  // If not, every_strips_draws takes the draws for ones on another surface.
  bool draws_banded = true;
  // The merged first strip's last resolve, and as the strip's own.
  draw_util::ResolveInfo all_strips_resolve, first_strip_resolve;
  // Draw, strip, row and the age of the picture sampled there.
  std::vector<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>> sampled;
  uint32_t merged_draws = 0, band_draws = 0, skipped_draws = 0;
  uint32_t recorded_packets = 0;
  // Of all frames.
  uint32_t begins = 0, ends = 0, seeds = 0, carry_drops = 0;
  uint32_t last_end_band = 0, last_end_band_tile_rows = 0;
  bool last_end_carry = false;
  // The frame that left the carry, and how many frames before the last merge.
  uint32_t carry_frame = 0, begin_carry_age = 0;

  // The frame that wrote each row of the picture, and the copies made of it.
  std::vector<uint32_t> picture = std::vector<uint32_t>(736);
  std::vector<std::pair<uint32_t, std::vector<uint32_t>>> saves;
  uint32_t frame_number = 0, restores = 0, restores_before_failed_draw = 0;

  // The tile the render target begins at.
  uint32_t edram_base = 0;
  uint32_t resolve_edram_base = 0;
  // The rows of a strip its draws are known to reach.
  uint32_t draw_rows = UINT32_MAX;
  const char* refusal = nullptr;
  bool can_save = true;
  bool can_seed = true;
  // Ahead of a pass of a PassFrame, to change the ones here for it.
  std::function<void(uint32_t pass)> before_pass;
  bool tracing = false;
  // Draw of the merged first strip to fail at.
  uint32_t fail_at = UINT32_MAX;
  bool fail_in_update = false;
  bool fail_at_resolve = false;
  bool fail_at_finish = false;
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
  // The later strips' draws are placed as unmerged ones, to round alike.
  REQUIRE(game.band_draws == 4);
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

TEST_CASE("strip_merge_failure_after_a_merged_resolve", "[strip_merge]") {
  // The merged first strip has resolved every strip's rows when the merge
  // fails. The later strips, run normally, begin by drawing the picture before
  // back (434307D2), so they have to find it.
  enum FailAt { kDraw, kUpdate, kResolve, kFinish, kSave, kCount };
  for (uint32_t fail = 0; fail < kCount; ++fail) {
    CAPTURE(fail);
    Game game;
    Game::Scene scene = game.BasicScene();
    // Twice to the same memory: what counts is the picture before the first.
    scene.resolve_before_id = 4;
    scene.draws[1].pixel_shader = &game.sampling_pixel_shader;
    scene.draws[1].samples_picture = true;
    game.SetPictureTexture();
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    // The rows of the later strips, once.
    REQUIRE(game.saves.size() == 1);
    REQUIRE(game.saves[0].first == 256);
    REQUIRE(game.saves[0].second.size() == 736 - 256);
    REQUIRE(game.restores == 0);
    game.fail_at = fail == kDraw || fail == kUpdate ? 3 : UINT32_MAX;
    game.fail_in_update = fail == kUpdate;
    game.fail_at_finish = fail == kFinish;
    game.can_save = fail != kSave;
    if (fail == kResolve) {
      // The last draw's resolve, not the one before it.
      scene.change_window = [&](uint32_t, const Game::Draw& draw,
                                Game::Window&) {
        game.fail_at_resolve = draw.id == 4;
      };
    }
    REQUIRE(!game.Frame(scene));
    REQUIRE(game.restores == (fail == kSave ? 0 : 1));
    if (fail == kDraw || fail == kUpdate) {
      // Before the draw that failed, which may write memory.
      REQUIRE(game.restores_before_failed_draw == 1);
    }
    game.can_save = true;
    game.RequireLaterStripsSampled(scene);
  }
}

TEST_CASE("strip_merge_saves_only_what_is_read", "[strip_merge]") {
  // The picture isn't sampled, or only between two resolves to it: what the
  // first of them overwrites is of no use to any strip.
  for (bool samples : {false, true}) {
    CAPTURE(samples);
    Game game;
    Game::Scene scene = game.BasicScene();
    if (samples) {
      game.SetPictureTexture();
      scene.resolve_before_id = 3;
      scene.draws[3].pixel_shader = &game.sampling_pixel_shader;
      scene.draws[3].samples_picture = true;
    }
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    REQUIRE(game.saves.empty());
    game.fail_at_finish = true;
    REQUIRE(!game.Frame(scene));
    REQUIRE(game.restores == 0);
    if (samples) {
      game.RequireLaterStripsSampled(scene);
    }
  }
}

TEST_CASE("strip_merge_reads_taking_turns", "[strip_merge]") {
  // Draws take turns with textures in one fetch constant. Whether the picture
  // is among them has to be noted anew in every frame, whatever was noted
  // there before.
  constexpr uint32_t kPicture = Game::kPicture;
  // One noted at the same place as the picture, and one that isn't.
  for (uint32_t other : {kPicture ^ 0x808000, kPicture + 0x1000000}) {
    CAPTURE(other);
    Game game;
    Game::Scene scene = game.BasicScene();
    auto read = [&](uint32_t first, uint32_t second, uint32_t third) {
      const uint32_t addresses[] = {first, second, third};
      for (uint32_t i = 0; i < 3; ++i) {
        scene.draws[1 + i].pixel_shader = &game.sampling_pixel_shader;
        scene.draws[1 + i].texture_address = addresses[i];
      }
    };
    read(other, other, other);
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    REQUIRE(game.saves.empty());
    for (uint32_t i = 0; i < 3; ++i) {
      CAPTURE(i);
      read(kPicture, other, kPicture);
      REQUIRE(game.Frame(scene));
      REQUIRE(game.saves.size() == 1);
      read(other, kPicture, other);
      REQUIRE(game.Frame(scene));
      REQUIRE(game.saves.size() == 1);
      read(other, other, other);
      REQUIRE(game.Frame(scene));
      REQUIRE(game.saves.empty());
    }
  }
}

TEST_CASE("strip_merge_failure_as_reading_begins", "[strip_merge]") {
  // The first frame drawing the picture before back, after merging without,
  // fails once its strips are resolved.
  for (uint32_t frames : {0, 1, 10}) {
    CAPTURE(frames);
    Game game;
    Game::Scene scene = game.BasicScene();
    game.SetPictureTexture();
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    scene.draws[1].pixel_shader = &game.sampling_pixel_shader;
    scene.draws[1].samples_picture = true;
    for (uint32_t i = 0; i < frames; ++i) {
      REQUIRE(game.Frame(scene));
      REQUIRE(game.saves.size() == 1);
    }
    game.fail_at_finish = true;
    REQUIRE(!game.Frame(scene));
    REQUIRE(game.restores == 1);
    game.RequireLaterStripsSampled(scene);
  }
}

TEST_CASE("strip_merge_reads_off_a_page", "[strip_merge]") {
  // The later strips' rows begin inside of a page, so they can't be saved apart
  // from the first strip's. No obstacle if the strips read them only once
  // they're resolved; before that, merging gives up after a few frames.
  for (uint32_t reads : {0, 3, 1}) {
    CAPTURE(reads);
    Game game;
    Game::Scene scene = game.BasicScene();
    scene.dest_offset = 0x800;
    scene.resolve_before_id = 3;
    scene.end_dest_offset = 0x800000;
    game.SetPictureTexture();
    if (reads) {
      scene.draws[reads].pixel_shader = &game.sampling_pixel_shader;
    }
    REQUIRE(game.FramesUntilMerged(scene, 1000) ==
            (reads == 1 ? 0 : kFirstMerged));
    REQUIRE(game.saves.empty());
    if (reads == 1) {
      REQUIRE(game.begins == 4);
      continue;
    }
    for (uint32_t i = 0; i < 100; ++i) {
      REQUIRE(game.Frame(scene));
    }
  }
}

TEST_CASE("strip_merge_past_the_edram", "[strip_merge]") {
  // A strip has 512 tiles. The frame ends in the last one or with it.
  for (auto [base, frame_rows] :
       {std::pair(2048 - 512, 720), std::pair(2048 - 512 + 16, 720),
        std::pair(2048 - 512, 768), std::pair(2048 - 512 + 16, 768)}) {
    CAPTURE(base, frame_rows);
    Game game;
    game.edram_base = base;
    Game::Scene scene = game.BasicScene();
    scene.frame_rows = frame_rows;
    scene.dest_height = frame_rows;
    const bool fits = base + 512 <= 2048;
    REQUIRE(game.FramesUntilMerged(scene, 1000) == (fits ? kFirstMerged : 0));
    REQUIRE(game.begins == (fits ? 1 : 0));
  }
}

TEST_CASE("strip_merge_band_past_the_edram", "[strip_merge]") {
  // The draws aren't known to reach the end, a strip's 512 tiles do. No merge
  // begins, only to fail.
  for (uint32_t base : {2048 - 512, 2048 - 512 + 16}) {
    const uint32_t frames = base + 512 <= 2048 ? kFirstMerged : 0;
    CAPTURE(base);
    Game draws;
    draws.draw_rows = 64;
    draws.edram_base = base;
    REQUIRE(draws.FramesUntilMerged(draws.BasicScene(), 1000) == frames);
    REQUIRE(draws.begins == (frames ? 1 : 0));
    // Only the resolve is there.
    Game resolve;
    resolve.resolve_edram_base = base;
    REQUIRE(resolve.FramesUntilMerged(resolve.BasicScene(), 1000) == frames);
    REQUIRE(resolve.begins == (frames ? 1 : 0));
  }
  // A strip larger than the EDRAM, whose draws are held to less.
  Game large;
  Game::Scene large_scene = large.BasicScene();
  large_scene.strips = 2;
  large_scene.band_rows = 1056;
  large_scene.frame_rows = large_scene.dest_height = 2 * 1056;
  large.draw_rows = 1016;
  REQUIRE(large.FramesUntilMerged(large_scene, 1000) == 0);
  REQUIRE(large.begins == 0);
  // A merged pass whose render target moves there.
  Game moved;
  const Game::Scene scene = moved.BasicScene();
  REQUIRE(moved.FramesUntilMerged(scene) == kFirstMerged);
  moved.edram_base = 2048 - 512;
  REQUIRE(moved.Frame(scene));
  moved.edram_base += 16;
  REQUIRE(!moved.Frame(scene));
  REQUIRE(moved.merged_draws == 0);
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

TEST_CASE("strip_merge_two_passes", "[strip_merge]") {
  // Two tiling passes in a frame. Only one can have the carry: the larger one,
  // whichever comes first.
  Game game;
  const Game::Scene large = game.BasicScene();
  Game::Scene small = game.BasicScene();
  small.draws.pop_back();
  const uint32_t large_pass = GENERATE(0u, 1u);
  const uint32_t small_pass = 1 - large_pass;
  auto frame = [&](bool with_large = true, bool with_small = true) {
    const Game::Scene* scenes[2];
    scenes[large_pass] = with_large ? &large : nullptr;
    scenes[small_pass] = with_small ? &small : nullptr;
    return game.PassFrame({scenes[0], scenes[1]});
  };
  auto until_large_merges = [&](uint32_t limit) {
    for (uint32_t i = 1; i <= limit; ++i) {
      const Game::Passes passes = frame();
      REQUIRE(!passes.merged[small_pass]);
      if (passes.merged[large_pass]) {
        return i;
      }
    }
    return uint32_t(0);
  };
  REQUIRE(until_large_merges(kFirstMerged));

  SECTION("the other one isn't recorded") {
    uint32_t merges = 0;
    for (uint32_t i = 0; i < 700; ++i) {
      const Game::Passes passes = frame();
      merges += passes.merged[large_pass];
      REQUIRE(passes.packets[large_pass]);
      REQUIRE(!passes.merged[small_pass]);
      REQUIRE(!passes.packets[small_pass]);
    }
    // All but one learning session in 301.
    REQUIRE(merges >= 697);
  }
  SECTION("a failure doesn't give the place away") {
    for (uint32_t i = 0; i < 3; ++i) {
      game.fail_at = 1;
      REQUIRE(!frame().merged[large_pass]);
      game.fail_at = UINT32_MAX;
      // The pause is 120, 240 and 480 sessions.
      REQUIRE(until_large_merges((60 << i) + kFirstMerged));
      REQUIRE(!frame().packets[small_pass]);
    }
  }
  SECTION("a frame that can't merge in between") {
    // At the session that learns again.
    for (uint32_t i = 0; i < 299; ++i) {
      REQUIRE(frame().merged[large_pass]);
    }
    Game::Scene odd = large;
    odd.odd_state_id = 2;
    const Game::Scene* scenes[2];
    scenes[large_pass] = &odd;
    scenes[small_pass] = &small;
    REQUIRE(!game.PassFrame({scenes[0], scenes[1]}).merged[large_pass]);
    REQUIRE(until_large_merges(kFirstMerged));
    REQUIRE(!frame().packets[small_pass]);
  }
  SECTION("the large one is gone") {
    // If it came first, the other one gets its number, has the same layout and
    // goes on merging. If it came second, its place is kept for a while, and
    // the other one learns again before it merges, whatever it knew.
    uint32_t recorded = 0, frames = 0;
    Game::Passes passes;
    do {
      REQUIRE(++frames <= (large_pass ? 30 + kFirstMerged : 1));
      passes = frame(false);
      recorded += passes.packets[small_pass] && !passes.merged[small_pass];
    } while (!passes.merged[small_pass]);
    REQUIRE(recorded >= (large_pass ? 2u : 0u));
    for (uint32_t i = 0; i < 10; ++i) {
      REQUIRE(frame(false).merged[small_pass]);
    }
  }
  SECTION("a frame without one of them") {
    // The other pass may have the number of the one that is missing.
    frame(false);
    REQUIRE(until_large_merges(70));
    REQUIRE(!frame().packets[small_pass]);
    frame(true, false);
    REQUIRE(until_large_merges(70));
    REQUIRE(!frame().packets[small_pass]);
  }
  SECTION("the merging one becomes the smaller one") {
    // It goes on until it learns again, then the other one takes over. Neither
    // merges onto bands from before the last frame.
    Game::Scene shrunk = small;
    shrunk.draws.pop_back();
    const Game::Scene* scenes[2];
    scenes[large_pass] = &shrunk;
    scenes[small_pass] = &small;
    uint32_t merges[2] = {};
    for (uint32_t i = 0; i < 1000; ++i) {
      const Game::Passes passes = game.PassFrame({scenes[0], scenes[1]});
      for (uint32_t pass = 0; pass < 2; ++pass) {
        merges[pass] += passes.merged[pass];
        REQUIRE((!passes.merged[pass] || game.begin_carry_age == 1));
      }
    }
    REQUIRE(merges[large_pass] >= 290);
    REQUIRE(merges[large_pass] <= 300);
    REQUIRE(merges[small_pass] >= 690);
  }
  SECTION("the large one fails in a later strip") {
    // Each of its merges leaves a wrong frame and a pause, 120 sessions and
    // then 240. There is no third one: the small one goes first.
    Game::Scene failing = large;
    failing.change_window = [&](uint32_t, const Game::Draw&, Game::Window&) {
      if (game.strip_merge->merging()) {
        failing.later_strips_skip_id = 3;
      }
    };
    game.before_pass = [&](uint32_t) { failing.later_strips_skip_id = 0; };
    const Game::Scene* scenes[2];
    scenes[large_pass] = &failing;
    scenes[small_pass] = &small;
    uint32_t merges[2] = {};
    for (uint32_t i = 0; i < 60 + 120 + 3 * kFirstMerged + 100; ++i) {
      const Game::Passes passes = game.PassFrame({scenes[0], scenes[1]});
      merges[0] += passes.merged[0];
      merges[1] += passes.merged[1];
    }
    REQUIRE(merges[large_pass] == 2);
    REQUIRE(merges[small_pass] >= 100);
  }
  SECTION("the large one doesn't hold") {
    // After two failures in a row the small one merges instead. The large one
    // gets another try now and then, which costs the small one a few frames.
    enum { kFirstStrip, kRefused, kNoSeed };
    const int failure = GENERATE(kFirstStrip, kRefused, kNoSeed);
    CAPTURE(large_pass, failure);
    bool holds = false;
    uint32_t tries = 0;
    game.before_pass = [&](uint32_t pass) {
      const bool fails = pass == large_pass && !holds;
      game.fail_at = fails && failure == kFirstStrip ? 1 : UINT32_MAX;
      game.refusal = fails && failure == kRefused ? "no" : nullptr;
      game.can_seed = !(fails && failure == kNoSeed);
    };
    if (failure == kNoSeed) {
      // Merging, it needs none until it learns again.
      for (uint32_t i = 0; i < 300; ++i) {
        frame();
      }
    }
    uint32_t frames = 0;
    while (!frame().merged[small_pass]) {
      // Only the first failure pauses merging, for 120 sessions.
      REQUIRE(++frames <= 60 + 3 * kFirstMerged);
    }
    uint32_t merges = 0;
    bool tried = false;
    for (uint32_t i = 0; i < 3000; ++i) {
      const Game::Passes passes = frame();
      REQUIRE(!passes.merged[large_pass]);
      merges += passes.merged[small_pass];
      tries += passes.packets[large_pass] && !tried;
      tried = passes.packets[large_pass] != 0;
    }
    // After the small one learned again 1, 3 and 7 times, 300 merges apart.
    REQUIRE(tries == 3);
    REQUIRE(merges >= 3000 - 9 - 3 * kFirstMerged);
    // Once it holds, it takes over at the next try and keeps merging.
    holds = true;
    REQUIRE([&] {
      for (uint32_t i = 0; i < 8 * 310; ++i) {
        if (frame().merged[large_pass]) {
          return true;
        }
      }
      return false;
    }());
    for (uint32_t i = 0; i < 100; ++i) {
      REQUIRE(frame().merged[large_pass]);
    }
  }
}

TEST_CASE("strip_merge_equal_passes", "[strip_merge]") {
  // Neither saves more than the other, recorded or not: the carry stays where
  // it is. A draw only the first strip does saves nothing.
  Game game;
  Game::Scene scene = game.BasicScene();
  Game::Draw clear = scene.draws[0];
  clear.id = 9;
  clear.first_strip_only = true;
  scene.draws.insert(scene.draws.begin() + 1, clear);
  uint32_t merges[2] = {};
  for (uint32_t i = 0; i < 1000; ++i) {
    const Game::Passes passes = game.PassFrame({&scene, &scene});
    merges[0] += passes.merged[0];
    merges[1] += passes.merged[1];
  }
  REQUIRE(std::min(merges[0], merges[1]) == 0);
  // All but one learning session in 301.
  REQUIRE(std::max(merges[0], merges[1]) >= 1000 - kFirstMerged - 3);
}

TEST_CASE("strip_merge_more_passes_than_slots", "[strip_merge]") {
  // The fourth and later tiling passes of a frame share a slot. One of them
  // merges, whether the others there come before or after it.
  Game game;
  const Game::Scene large = game.BasicScene();
  Game::Scene small = game.BasicScene();
  small.draws.pop_back();
  std::vector<const Game::Scene*> scenes(3, &small);
  scenes.resize(GENERATE(5u, 6u), &large);
  uint32_t merging = 0, merges = 0;
  for (uint32_t i = 0; i < 700; ++i) {
    const Game::Passes passes = game.PassFrame(scenes);
    if (i < kFirstMerged) {
      continue;
    }
    if (i == kFirstMerged) {
      merging = uint32_t(
          std::find(std::begin(passes.merged), std::end(passes.merged), true) -
          std::begin(passes.merged));
      // The one with the third session there, the first that can leave the
      // carry.
      REQUIRE(merging == (scenes.size() == 5 ? 3 : 5));
    }
    merges += passes.merged[merging];
    for (uint32_t pass = 0; pass < scenes.size(); ++pass) {
      REQUIRE((passes.packets[pass] != 0) == (pass == merging));
    }
  }
  // All but one learning session in 301.
  REQUIRE(merges >= 700 - kFirstMerged - 3);
}

TEST_CASE("strip_merge_every_strips_own_draw", "[strip_merge]") {
  Game game;
  game.draws_banded = false;
  Game::Scene scene = game.BasicScene();
  SECTION("the same in every strip") {
    scene.draws[0].shared_window = true;
    REQUIRE(game.FramesUntilMerged(scene));
    REQUIRE(game.every_strips_draws == std::vector<uint32_t>{1});
  }
  SECTION("in windows the strips set themselves") {
    REQUIRE(game.FramesUntilMerged(scene));
    REQUIRE(game.every_strips_draws.empty());
  }
  SECTION("the first strip's alone") {
    scene.draws[0].shared_window = true;
    scene.draws[0].first_strip_only = true;
    REQUIRE(game.FramesUntilMerged(scene));
    REQUIRE(game.every_strips_draws.empty());
  }
  SECTION("on the strips' surface") {
    game.draws_banded = true;
    scene.draws[0].shared_window = true;
    REQUIRE(game.FramesUntilMerged(scene));
    REQUIRE(game.every_strips_draws.empty());
  }
  SECTION("with a texture in the pixel shader") {
    game.SetPictureTexture();
    scene.draws[0].shared_window = true;
    scene.draws[0].pixel_shader = &game.sampling_pixel_shader;
    REQUIRE(game.FramesUntilMerged(scene));
    REQUIRE(game.every_strips_draws.empty());
  }
  SECTION("with a texture in the vertex shader") {
    game.SetPictureTexture();
    TestShader sampling_vertex_shader(xenos::ShaderType::kVertex, 6);
    sampling_vertex_shader.Sample(Game::kPictureFetchConstant);
    scene.draws[0].shared_window = true;
    scene.draws[0].vertex_shader = &sampling_vertex_shader;
    REQUIRE(game.FramesUntilMerged(scene));
    REQUIRE(game.every_strips_draws.empty());
  }
  SECTION("counted by an occlusion query") {
    scene.query = true;
    scene.draws[0].shared_window = true;
    REQUIRE(game.FramesUntilMerged(scene));
    REQUIRE(game.every_strips_draws.empty());
  }
}

// The parts of the render target cache that need no backend.
class TestRenderTargetCache : public RenderTargetCache {
 public:
  using RenderTargetCache::GetTouchedRectangle;
  using RenderTargetCache::RenderTargetKey;
  using RenderTargetCache::StripMergeClear;
  using RenderTargetCache::TakeStripMergeClear;
  using RenderTargetCache::Transfer;
  class TestRenderTarget : public RenderTarget {
   public:
    TestRenderTarget(RenderTargetKey key) : RenderTarget(key) {}
  };
};

TEST_CASE("strip_merge_take_clear", "[strip_merge]") {
  // 454108E6: 1200x320 with 2x MSAA is cleared to column 1120 through a 4x
  // surface, 14 of 15 tiles.
  using Cache = TestRenderTargetCache;
  Cache::RenderTargetKey key;
  key.base_tiles = 736;
  key.pitch_tiles_at_32bpp = 15;
  key.msaa_samples = xenos::MsaaSamples::k4X;
  key.is_depth = 1;
  Cache::TestRenderTarget source(key);
  key.msaa_samples = xenos::MsaaSamples::k2X;
  key.strip_merged = 1;
  Cache::TestRenderTarget dest(key), other(key);
  // The clear of a quad with this right edge, cut to the scissor.
  auto set_quad = [](Cache::StripMergeClear& clear, float right,
                     uint32_t scissor_right = 8192) {
    draw_util::Scissor scissor = {};
    scissor.extent[0] = scissor_right;
    scissor.extent[1] = 8192;
    clear.covered = {0, 0, std::min(uint32_t(right), scissor_right), 320};
    clear.touched =
        Cache::GetTouchedRectangle(0.0f, 0.0f, right, 320.0f, scissor);
  };
  Cache::StripMergeClear clear;
  set_quad(clear, 560.0f);
  clear.taken_from = &dest;
  clear.taken = {{736, 1336}};
  Cache::Transfer transfer(736, 1336, &source, nullptr);
  transfer.band_first = 1;
  transfer.band_count = 1;
  std::vector<Cache::Transfer> out;
  auto take = [&] {
    out.clear();
    return Cache::TakeStripMergeClear(clear, source.key(), &dest,
                                      xenos::kEdramTileCount, transfer, out);
  };

  SECTION("the tiles it covers, the others stay") {
    REQUIRE(take());
    REQUIRE(out.size() == 40);
    for (uint32_t row = 0; row < 40; ++row) {
      REQUIRE(out[row].start_tiles == 736 + row * 15);
      REQUIRE(out[row].end_tiles == 736 + row * 15 + 14);
      REQUIRE(out[row].source == &source);
      REQUIRE(out[row].band_first == 1);
      REQUIRE(out[row].band_count == 1);
    }
  }
  SECTION("all of it") {
    set_quad(clear, 600.0f);
    clear.taken_from = nullptr;
    clear.taken.clear();
    REQUIRE(take());
    REQUIRE(out.size() == 1);
    REQUIRE(out[0].start_tiles == 736);
    REQUIRE(out[0].end_tiles == 1336);
  }
  SECTION("a tile it covers in part") {
    set_quad(clear, 559.0f);
    REQUIRE(!take());
    for (const Cache::Transfer::Rectangle& part :
         {Cache::Transfer::Rectangle{1, 0, 559, 320},
          Cache::Transfer::Rectangle{0, 0, 560, 319},
          Cache::Transfer::Rectangle{0, 1, 560, 319}}) {
      clear.covered = clear.touched = part;
      REQUIRE(!take());
    }
  }
  SECTION("with an edge inside a pixel at a tile's edge") {
    // Some samples of the next tile's first column are the clear's.
    set_quad(clear, 560.5f);
    REQUIRE(clear.covered.width_pixels == 560);
    REQUIRE(clear.touched.width_pixels == 561);
    REQUIRE(!take());
    // Unless the scissor leaves them out.
    set_quad(clear, 560.5f, 560);
    REQUIRE(clear.touched.width_pixels == 560);
    REQUIRE(take());
    REQUIRE(out.size() == 40);
  }
  SECTION("with a left edge inside a pixel at a tile's edge") {
    draw_util::Scissor scissor = {};
    scissor.offset[0] = 0;
    scissor.extent[0] = scissor.extent[1] = 8192;
    clear.covered = {40, 0, 560, 320};
    clear.touched =
        Cache::GetTouchedRectangle(39.5f, 0.0f, 600.0f, 320.0f, scissor);
    REQUIRE(clear.touched.x_pixels == 39);
    REQUIRE(!take());
    clear.touched =
        Cache::GetTouchedRectangle(40.0f, 0.0f, 600.0f, 320.0f, scissor);
    REQUIRE(take());
    scissor.offset[0] = 40;
    clear.touched =
        Cache::GetTouchedRectangle(39.5f, 0.0f, 600.0f, 320.0f, scissor);
    REQUIRE(clear.touched.x_pixels == 40);
    REQUIRE(take());
  }
  SECTION("a tile left alone from elsewhere") {
    clear.taken_from = &other;
    REQUIRE(!take());
    clear.taken_from = nullptr;
    REQUIRE(!take());
    clear.taken_from = &dest;
    clear.taken = {{736, 1335}};
    REQUIRE(!take());
    clear.taken = {{736, 1000}, {1000, 1336}};
    REQUIRE(take());
  }
  SECTION("with host depth, or into the first band as well") {
    transfer.host_depth_source = &source;
    REQUIRE(!take());
    transfer.host_depth_source = nullptr;
    transfer.band_first = 0;
    transfer.band_count = 2;
    REQUIRE(!take());
    transfer.band_first = 1;
    transfer.band_count = 0;
    REQUIRE(!take());
  }
  SECTION("around the end of the EDRAM") {
    key.base_tiles = 1948;
    key.msaa_samples = xenos::MsaaSamples::k4X;
    key.strip_merged = 0;
    Cache::TestRenderTarget wrapped(key);
    transfer = Cache::Transfer(0, 500, &wrapped, nullptr);
    transfer.band_first = 1;
    transfer.band_count = 1;
    clear.taken = {{0, 500}, {1948, 2048}};
    out.clear();
    REQUIRE(Cache::TakeStripMergeClear(clear, wrapped.key(), &dest,
                                       xenos::kEdramTileCount, transfer, out));
    // Tile 100 of it is column 10 of the row 6.
    REQUIRE(out.front().start_tiles == 0);
    REQUIRE(out.front().end_tiles == 4);
    REQUIRE(out[1].start_tiles == 5);
    REQUIRE(out[1].end_tiles == 19);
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

// What follows is of pixel constant 200, whose values don't fit, and of shaders
// indexing the constants, from microcode.
using Alu = std::array<uint32_t, 3>;

// mul r0, c[first + a0].xxxx, r0, or with aL.
Alu ReadIndexed(uint32_t first, bool with_a0 = true) {
  return {(0xF << 16) | (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26),
          (0x6C << 16) | (uint32_t(1) << 31) | (uint32_t(with_a0) << 29),
          (first << 16) | (uint32_t(ucode::AluVectorOpcode::kMul) << 24) |
              (uint32_t(3) << 29)};
}

// a0 from r1 or c200, without another result.
Alu SetA0(ucode::AluScalarOpcode opcode, bool from_c200 = false) {
  return {uint32_t(opcode) << 26, 0,
          (from_c200 ? 200 : 1) |
              (uint32_t(ucode::AluVectorOpcode::kMax) << 24) |
              (uint32_t(from_c200 ? 6 : 7) << 29)};
}
Alu MaxA(bool predicated = false) {
  return {uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26,
          uint32_t(predicated) << 28,
          (1 << 16) | (uint32_t(ucode::AluVectorOpcode::kMaxA) << 24) |
              (uint32_t(7) << 29)};
}

// `branch` runs if the predicate is set.
std::unique_ptr<SpirvShader> ShaderFromUcode(
    const std::vector<Alu>& instructions, const std::vector<Alu>& branch = {},
    xenos::ShaderType type = xenos::ShaderType::kPixel) {
  const uint32_t branch_exec =
      uint32_t(1 + instructions.size()) | uint32_t(branch.size()) << 12;
  const uint32_t branch_opcode =
      uint32_t(branch.empty() ? ucode::ControlFlowOpcode::kExecEnd
                              : ucode::ControlFlowOpcode::kCondExecPredEnd)
          << 12 |
      1 << 10;
  std::vector<Alu> ucode = {
      {1 | uint32_t(instructions.size()) << 12,
       uint32_t(ucode::ControlFlowOpcode::kExec) << 12 | branch_exec << 16,
       branch_exec >> 16 | branch_opcode << 16}};
  ucode.insert(ucode.end(), instructions.begin(), instructions.end());
  ucode.insert(ucode.end(), branch.begin(), branch.end());
  auto shader = std::make_unique<SpirvShader>(
      type, 7, ucode[0].data(), ucode.size() * 3, std::endian::native);
  StringBuffer disassembly;
  shader->AnalyzeUcode(disassembly);
  UNSCOPED_INFO(disassembly.to_string());
  return shader;
}

TEST_CASE("strip_merge_indexed_constants", "[strip_merge]") {
  using ucode::AluScalarOpcode;
  auto merges = [](const std::vector<Alu>& instructions,
                   const std::vector<Alu>& branch = {}) {
    const auto shader = ShaderFromUcode(instructions, branch);
    REQUIRE(shader->constant_register_map().float_dynamic_addressing);
    Game game;
    Game::Scene scene = game.BasicScene();
    scene.odd_constant = true;
    scene.draws[1].pixel_shader = shader.get();
    if (game.FramesUntilMerged(scene, 100) != kFirstMerged) {
      return false;
    }
    // One reading it by index in a merged session fails the first strip.
    const auto reading_shader = ShaderFromUcode({ReadIndexed(200)});
    scene.draws[2].pixel_shader = reading_shader.get();
    CHECK(!game.Frame(scene));
    CHECK(game.last_end_band == 0);
    return true;
  };
  const Alu maxas = SetA0(AluScalarOpcode::kMaxAs);
  const Alu maxasf = SetA0(AluScalarOpcode::kMaxAsf);
  // a0 is at least 0.
  CHECK(merges({ReadIndexed(201)}));
  CHECK(merges({maxas, ReadIndexed(201)}));
  CHECK(merges({maxasf, ReadIndexed(201)}));
  CHECK(merges({maxas, ReadIndexed(217), maxasf, ReadIndexed(201)}));
  CHECK(!merges({maxas, ReadIndexed(200)}));
  CHECK(!merges({maxas, ReadIndexed(199), ReadIndexed(210)}));
  CHECK(!merges({maxas, ReadIndexed(210), ReadIndexed(199)}));
  // As a scalar operation's operand: adds r0, c[first + a0].
  auto read_scalar = [](uint32_t first) {
    return Alu{(0xF << 20) | (uint32_t(AluScalarOpcode::kAdds) << 26),
               (uint32_t(1) << 31) | (uint32_t(1) << 29),
               first | (uint32_t(ucode::AluVectorOpcode::kMax) << 24) |
                   (uint32_t(6) << 29)};
  };
  CHECK(merges({maxas, read_scalar(201)}));
  CHECK(!merges({maxas, read_scalar(200)}));
  // Setting a0 from it reads it.
  CHECK(!merges({SetA0(AluScalarOpcode::kMaxAs, true), ReadIndexed(201)}));
  CHECK(!merges({SetA0(AluScalarOpcode::kMaxAsf, true), ReadIndexed(201)}));
  // a0 may be negative wherever maxa is.
  CHECK(!merges({MaxA(), ReadIndexed(201)}));
  CHECK(!merges({maxas, ReadIndexed(201), MaxA()}));
  CHECK(!merges({maxas, MaxA(true), ReadIndexed(201)}));
  CHECK(!merges({maxas, ReadIndexed(201)}, {MaxA()}));
  // So may aL.
  CHECK(!merges({maxas, ReadIndexed(201, false)}));
  CHECK(!merges({maxas, ReadIndexed(210), ReadIndexed(201, false)}));
  // maxa alone indexes nothing.
  CHECK(!ShaderFromUcode({MaxA()})->MayReadFloatConstant(200));
  // Nor does a draw indexing above it see that it isn't the row anymore.
  {
    const auto shader = ShaderFromUcode({maxas, ReadIndexed(201)});
    Game game;
    Game::Scene scene = game.BasicScene();
    scene.draws[1].pixel_shader = &game.row_pixel_shader;
    scene.draws[2].pixel_shader = shader.get();
    scene.draws[2].other_row = true;
    CHECK(game.FramesUntilMerged(scene, 100) == kFirstMerged);
  }
  // ShaderInterpreter's a0 may be negative after maxas.
  for (const auto type :
       {xenos::ShaderType::kPixel, xenos::ShaderType::kVertex}) {
    const auto shader = ShaderFromUcode({maxas, ReadIndexed(201)}, {}, type);
    CHECK(shader->MayReadFloatConstant(201));
    CHECK(shader->MayReadFloatConstant(200) ==
          (type == xenos::ShaderType::kVertex));
  }
}

// MayReadFloatConstant goes by it.
TEST_CASE("strip_merge_a0_not_negative", "[strip_merge]") {
  for (const auto opcode :
       {ucode::AluScalarOpcode::kMaxAs, ucode::AluScalarOpcode::kMaxAsf}) {
    CAPTURE(uint32_t(opcode));
    const auto shader = ShaderFromUcode({SetA0(opcode), ReadIndexed(201)});
    SpirvShaderTranslator translator(SpirvShaderTranslator::Features(true),
                                     true, false, false, false, 1, 1);
    Shader::Translation* translation = shader->GetOrCreateTranslation(
        translator.GetDefaultPixelShaderModification(
            shader->GetDynamicAddressableRegisterCount(64)));
    REQUIRE(translator.TranslateAnalyzedShader(*translation));
    const std::vector<uint8_t>& binary = translation->translated_binary();
    std::vector<uint32_t> spirv(binary.size() / sizeof(uint32_t));
    std::memcpy(spirv.data(), binary.data(), binary.size());
    // Results by id.
    std::vector<const uint32_t*> results(spirv[3]);
    uint32_t a0 = 0;
    uint32_t a0_value = 0;
    for (size_t i = 5; i < spirv.size(); i += spirv[i] >> 16) {
      const uint32_t* instruction = &spirv[i];
      switch (spv::Op(instruction[0] & 0xFFFF)) {
        case spv::Op::OpName:
          if (!std::strcmp(reinterpret_cast<const char*>(&instruction[2]),
                           "xe_var_address_register")) {
            a0 = instruction[1];
          }
          break;
        case spv::Op::OpConstant:
        case spv::Op::OpExtInst:
        case spv::Op::OpConvertFToS:
          results[instruction[2]] = instruction;
          break;
        case spv::Op::OpVariable:
          if (instruction[2] == a0) {
            // Its value before the first maxas.
            REQUIRE((instruction[0] >> 16) == 5);
            REQUIRE(results[instruction[4]]);
            CHECK(results[instruction[4]][3] == 0);
          }
          break;
        case spv::Op::OpStore:
          if (instruction[1] == a0) {
            CHECK(!a0_value);
            a0_value = instruction[2];
          }
          break;
        default:
          break;
      }
    }
    // int(clamp(x, 0.0, 255.0)).
    const uint32_t* convert = results[a0_value];
    REQUIRE(convert);
    REQUIRE(spv::Op(convert[0] & 0xFFFF) == spv::Op::OpConvertFToS);
    const uint32_t* clamp = results[convert[3]];
    REQUIRE(clamp);
    REQUIRE(spv::Op(clamp[0] & 0xFFFF) == spv::Op::OpExtInst);
    CHECK(clamp[4] == GLSLstd450NClamp);
    REQUIRE(results[clamp[6]]);
    CHECK(results[clamp[6]][3] == 0);
  }
}

TEST_CASE("strip_merge_own_constants_of_another_scene", "[strip_merge]") {
  // One that merged, one that never did, and one after the other.
  for (const auto& [merged, unmerged] :
       {std::pair(true, false), std::pair(false, true),
        std::pair(true, true)}) {
    CAPTURE(merged, unmerged);
    Game game;
    Game::Scene scene = game.BasicScene();
    scene.odd_constant = true;
    if (merged) {
      REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    }
    if (unmerged) {
      scene.odd_state_id = 3;
      game.Frame(scene);
      REQUIRE(game.FramesUntilMerged(scene, 200) == 0);
    }
    // The next scene has it too, but the same in every strip, so any draw may
    // read it.
    Game::Scene next = game.BasicScene();
    next.draws[0].pixel_shader = &game.odd_pixel_shader;
    CHECK(game.FramesUntilMerged(next, 600));
    game.RequireCovered(next);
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

TEST_CASE("strip_merge_depth_clears", "[strip_merge]") {
  // Through a 4x view of the strips' depth, written into the bands directly.
  struct Case {
    bool own, first_strip_only, placed, cut;
    uint32_t top, bottom;
    bool merges;
    bool scissor_only = false;
  };
  const Case cases[] = {
      // As D3D clears: each strip its own band.
      {true, false, false, false, 0, 256, true},
      {true, false, false, false, 0, 100, true},
      {true, true, false, false, 0, 256, true},
      {true, true, true, false, 0, 100, true},
      // Rows of the frame, in the first strip, in a later one and over an edge.
      {false, false, true, false, 0, 100, false},
      {false, false, true, false, 300, 400, false},
      {false, false, true, false, 200, 300, false},
      {false, false, true, true, 0, 100, false},
      // The same by the strips' own packets, their vertices the same.
      {true, false, true, false, 0, 100, false},
      {true, false, true, false, 300, 400, false},
      {true, false, true, true, 0, 100, false},
      {true, false, true, true, 300, 400, false},
      // And where the window offset moves only the window.
      {true, false, true, false, 0, 100, false, true},
      {true, false, true, false, 300, 400, false, true},
      {false, false, true, false, 0, 100, false, true},
      // The same rows of every band, but in one packet. Its surface takes the
      // tiles from the strips' unless it's the first draw.
      {false, false, false, false, 0, 100, false},
  };
  TestShader clear_shader(xenos::ShaderType::kVertex, 6);
  clear_shader.FetchVertices(0);
  for (uint32_t i = 0; i < 2 * std::size(cases); ++i) {
    const Case& c = cases[i / 2];
    const bool first = i & 1;
    INFO("first draw " << first << " own " << c.own << " first strip only "
                       << c.first_strip_only << " placed " << c.placed
                       << " cut " << c.cut << " scissor only " << c.scissor_only
                       << " rows " << c.top << "-" << c.bottom);
    Game game;
    Game::Scene scene = game.BasicScene();
    Game::Draw clear;
    clear.id = 5;
    clear.vertex_shader = &clear_shader;
    clear.own = c.own;
    clear.first_strip_only = c.first_strip_only;
    clear.depth_clear = true;
    clear.placed = c.placed;
    clear.cut = c.cut;
    clear.scissor_only = c.scissor_only;
    clear.window = Game::Window{0, c.top, 1280, c.bottom};
    scene.draws.insert(scene.draws.begin() + (first ? 0 : 2), clear);
    cvars::strip_merge = false;
    game.Frame(scene);
    cvars::strip_merge = true;
    const std::vector<Covered> expected = game.covered;
    uint32_t merged = 0;
    for (uint32_t j = 0; j < 40; ++j) {
      merged += game.Frame(scene);
      REQUIRE(game.covered == expected);
    }
    REQUIRE(bool(merged) ==
            (c.merges || (first && !c.own && !c.placed && !c.cut)));
  }
  // Placed in the frame only once the strips are merged: the first strip
  // doesn't show it, the comparison at the end of that frame does.
  Game game;
  Game::Scene scene = game.BasicScene();
  Game::Draw clear;
  clear.id = 5;
  clear.vertex_shader = &clear_shader;
  clear.own = true;
  clear.depth_clear = true;
  clear.window = Game::Window{0, 0, 1280, 100};
  scene.draws.insert(scene.draws.begin() + 2, clear);
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  scene.draws[2].placed = true;
  cvars::strip_merge = false;
  game.Frame(scene);
  cvars::strip_merge = true;
  const std::vector<Covered> expected = game.covered;
  game.Frame(scene);
  for (uint32_t i = 0; i < 40; ++i) {
    REQUIRE_FALSE(game.Frame(scene));
    REQUIRE(game.covered == expected);
  }
}

TEST_CASE("strip_merge_own_vertices", "[strip_merge]") {
  // Each strip clears its band with vertices of its own, all the same.
  TestShader clear_shader(xenos::ShaderType::kVertex, 6);
  clear_shader.FetchVertices(0);
  for (bool first_strip_draw : {false, true}) {
    CAPTURE(first_strip_draw);
    Game game;
    Game::Scene scene = game.BasicScene();
    Game::Draw clear;
    clear.id = 5;
    clear.vertex_shader = &clear_shader;
    clear.own = true;
    clear.depth_clear = true;
    clear.window = Game::Window{0, 0, 1280, 100};
    for (uint32_t& vertices : clear.vertices) {
      vertices = game.NewVertices();
    }
    scene.draws.insert(scene.draws.begin() + 2, clear);
    if (first_strip_draw) {
      // The later strips' own draws are other ones of the first strip's then.
      Game::Draw first = scene.draws[0];
      first.id = 6;
      first.first_strip_only = true;
      scene.draws.insert(scene.draws.begin() + 1, first);
    }
    REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
    for (uint32_t i = 0; i < 20; ++i) {
      REQUIRE(game.Frame(scene));
    }
    // Other ones in every strip.
    for (uint32_t vertices : clear.vertices) {
      game.SetVertices(vertices, 40.0f);
    }
    for (uint32_t i = 0; i < 20; ++i) {
      REQUIRE(game.Frame(scene));
    }
    // Now one strip's alone: seen in the first frame with them, and not merged
    // again until they are the same.
    game.SetVertices(clear.vertices[2], 60.0f);
    game.Frame(scene);
    for (uint32_t i = 0; i < 400; ++i) {
      REQUIRE_FALSE(game.Frame(scene));
    }
    game.SetVertices(clear.vertices[2], 40.0f);
    REQUIRE(game.FramesUntilMerged(scene) != 0);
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

TEST_CASE("strip_merge_resolve_of_another_surface", "[strip_merge]") {
  // The draw before it sees the same registers, but doesn't read where to.
  Game game;
  Game::Scene scene = game.BasicScene();
  scene.resolve_before_id = 4;
  REQUIRE(game.FramesUntilMerged(scene) == kFirstMerged);
  // Whether or not it reads the strips' only constants, as a resolve counts as
  // doing.
  for (bool reads : {false, true}) {
    CAPTURE(reads);
    Game other;
    scene.other_surface_resolve = true;
    scene.draws[3].pixel_shader =
        reads ? &other.row_pixel_shader : &other.pixel_shader;
    CHECK(other.FramesUntilMerged(scene, 100) == 0);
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
