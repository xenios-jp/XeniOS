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
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/byte_order.h"
#include "xenia/base/cvar.h"
#include "xenia/base/threading.h"
#include "xenia/emulator.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_graphics_system.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/texture_util.h"
#include "xenia/gpu/ucode.h"
#include "xenia/memory.h"

DECLARE_bool(async_shader_compilation);

namespace xe {
namespace gpu {
namespace metal {
namespace test {

constexpr uint32_t kCubeSize = 64;
constexpr uint32_t kFaces = 6;
constexpr uint32_t kLevels = 3;
constexpr uint32_t kQuadrants = 4;

// The picture: a square for each quadrant of each level (across) and face
// (down).
constexpr uint32_t kSquareSize = 8;
constexpr uint32_t kColumns = kLevels * kQuadrants;
constexpr uint32_t kWidth = kColumns * kSquareSize;
constexpr uint32_t kHeight = kFaces * kSquareSize;
constexpr uint32_t kPitch = 160;

// Memory, from the start of one allocation.
constexpr uint32_t kCubeBase = 0;
constexpr uint32_t kCubeMips = 0x20000;
constexpr uint32_t kVertices = 0x40000;
constexpr uint32_t kCopyVertices = 0x4F000;
constexpr uint32_t kPackets = 0x50000;
constexpr uint32_t kPicture = 0x60000;
constexpr uint32_t kMemorySize = 0x80000;

// Below 128, for the signed cube to be positive.
static std::array<uint8_t, 4> Texel(uint32_t face, uint32_t level,
                                    uint32_t quadrant) {
  return {uint8_t(10 + 20 * face), uint8_t(20 + 40 * level),
          uint8_t(5 + 30 * quadrant), 127};
}

// Microcode, see ucode.h for the fields.
using Instruction = std::array<uint32_t, 3>;

static uint64_t Exec(uint32_t address, uint32_t count, uint32_t fetches,
                     bool end) {
  uint64_t control = address | (count << 12);
  for (uint32_t i = 0; i < count; ++i) {
    // Serialized, and a fetch or ALU.
    control |= uint64_t((((fetches >> i) & 1) | 0b10) << (i * 2)) << 16;
  }
  const auto opcode = end ? ucode::ControlFlowOpcode::kExecEnd
                          : ucode::ControlFlowOpcode::kExec;
  return control | (uint64_t(opcode) << 44);
}

static uint64_t Alloc(ucode::AllocType type) {
  return 1 | (uint64_t(type) << 41) |
         (uint64_t(ucode::ControlFlowOpcode::kAlloc) << 44);
}

// Four float components at a dword offset of vertex fetch constant 95.
static Instruction FetchVertex(uint32_t dest, uint32_t swizzle,
                               xenos::VertexFormat format, uint32_t offset) {
  return {uint32_t(ucode::FetchOpcode::kVertexFetch) | (dest << 12) |
              (1u << 19) | (31u << 20) | (2u << 25),
          swizzle | (1u << 13) | (uint32_t(format) << 16), 6 | (offset << 8)};
}

// The mip level from W.
static Instruction SetLod(uint32_t source) {
  return {
      uint32_t(ucode::FetchOpcode::kSetTextureLod) | (source << 5) | (3u << 26),
      0xFFF, uint32_t(xenos::FetchOpDimension::kCube) << 14};
}

// XYZ of the register as the coordinates into fetch constant 0, by the level
// set.
static Instruction FetchCube(uint32_t reg) {
  const uint32_t keep_filters = (3u << 12) | (3u << 14) | (3u << 16) |
                                (7u << 18) | (7u << 21) | (3u << 24) |
                                (3u << 26);
  return {uint32_t(ucode::FetchOpcode::kTextureFetch) | (reg << 5) |
              (reg << 12) | (0b100100u << 26),
          0b011010001000 | keep_filters | (1u << 29),
          uint32_t(xenos::FetchOpDimension::kCube) << 14};
}

static Instruction Export(ucode::ExportRegister dest, uint32_t source) {
  return {uint32_t(dest) | (1u << 15) | (0xFu << 16) |
              (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26),
          0,
          source | (source << 8) | (source << 16) |
              (uint32_t(ucode::AluVectorOpcode::kMax) << 24) | (0b111u << 29)};
}

static std::vector<uint32_t> Shader(
    std::vector<uint64_t> control_flow,
    const std::vector<Instruction>& instructions) {
  std::vector<uint32_t> words;
  for (size_t i = 0; i < control_flow.size(); i += 2) {
    const uint64_t a = control_flow[i], b = control_flow[i + 1];
    words.push_back(uint32_t(a));
    words.push_back(uint32_t(a >> 32) | (uint32_t(b) << 16));
    words.push_back(uint32_t(b >> 16));
  }
  for (const Instruction& instruction : instructions) {
    words.insert(words.end(), instruction.begin(), instruction.end());
  }
  return words;
}

// Of a rectangle of the picture and the cube coordinates and level of all of
// it.
static std::vector<uint32_t> VertexShader(bool fetches_cube) {
  constexpr uint32_t kSwizzleXY01 = 0 | (1 << 3) | (4 << 6) | (5 << 9);
  constexpr uint32_t kSwizzleXYZW = 0b011010001000;
  std::vector<Instruction> instructions = {
      FetchVertex(1, kSwizzleXY01, xenos::VertexFormat::k_32_32_FLOAT, 0),
      FetchVertex(2, kSwizzleXYZW, xenos::VertexFormat::k_32_32_32_32_FLOAT,
                  2)};
  if (fetches_cube) {
    instructions.push_back(SetLod(2));
    instructions.push_back(FetchCube(2));
  }
  const uint32_t fetch_count = uint32_t(instructions.size());
  instructions.push_back(Export(ucode::ExportRegister::kVSPosition, 1));
  instructions.push_back(Export(ucode::ExportRegister::kVSInterpolator0, 2));
  // Three instructions' worth of control flow.
  constexpr uint32_t kStart = 3;
  return Shader({Exec(kStart, fetch_count, 0b1111, false),
                 Alloc(ucode::AllocType::kVsPosition),
                 Exec(kStart + fetch_count, 1, 0, false),
                 Alloc(ucode::AllocType::kVsInterpolators),
                 Exec(kStart + fetch_count + 1, 1, 0, true), 0},
                instructions);
}

static std::vector<uint32_t> PixelShader(bool fetches_cube) {
  std::vector<Instruction> instructions;
  if (fetches_cube) {
    instructions = {SetLod(0), FetchCube(0)};
  }
  const uint32_t fetch_count = uint32_t(instructions.size());
  instructions.push_back(Export(ucode::ExportRegister::kPSColor0, 0));
  constexpr uint32_t kStart = 2;
  if (!fetches_cube) {
    return Shader(
        {Alloc(ucode::AllocType::kPsColors), Exec(kStart, 1, 0, true), 0, 0},
        instructions);
  }
  return Shader({Exec(kStart, fetch_count, 0b11, false),
                 Alloc(ucode::AllocType::kPsColors),
                 Exec(kStart + fetch_count, 1, 0, true), 0},
                instructions);
}

class Packets {
 public:
  void Register(uint32_t index, uint32_t value) {
    words_.push_back(index);
    words_.push_back(value);
  }
  template <typename T>
  void Register(const T& value) {
    Register(T::register_index, value.value);
  }
  void Shader(xenos::ShaderType type, const std::vector<uint32_t>& ucode) {
    Type3(xenos::PM4_IM_LOAD_IMMEDIATE, uint32_t(ucode.size()) + 2);
    words_.push_back(uint32_t(type));
    words_.push_back(uint32_t(ucode.size()));
    words_.insert(words_.end(), ucode.begin(), ucode.end());
  }
  void Draw(xenos::PrimitiveType type, uint32_t count) {
    reg::VGT_DRAW_INITIATOR initiator = {};
    initiator.prim_type = type;
    initiator.source_select = xenos::SourceSelect::kAutoIndex;
    initiator.num_indices = count;
    Type3(xenos::PM4_DRAW_INDX_2, 1);
    words_.push_back(initiator.value);
  }
  const std::vector<uint32_t>& words() const { return words_; }

 private:
  void Type3(uint32_t opcode, uint32_t count) {
    words_.push_back((3u << 30) | ((count - 1) << 16) | (opcode << 8));
  }
  std::vector<uint32_t> words_;
};

// Draws the picture from the cube in memory and copies it to memory.
static std::vector<uint32_t> DrawPackets(uint32_t memory, bool in_vertex_shader,
                                         bool is_signed, uint32_t swizzle) {
  Packets packets;
  reg::RB_MODECONTROL mode = {};
  mode.edram_mode = xenos::EdramMode::kColorDepth;
  packets.Register(mode);
  reg::RB_SURFACE_INFO surface = {};
  surface.surface_pitch = kPitch;
  packets.Register(surface);
  packets.Register(XE_GPU_REG_RB_COLOR_INFO, 0);
  packets.Register(XE_GPU_REG_RB_COLOR_MASK, 0xF);
  packets.Register(XE_GPU_REG_RB_DEPTHCONTROL, 0);
  packets.Register(XE_GPU_REG_RB_BLENDCONTROL0, 0x00010001);
  reg::RB_COLORCONTROL color_control = {};
  color_control.alpha_func = xenos::CompareFunction::kAlways;
  packets.Register(color_control);
  reg::PA_CL_VTE_CNTL vte = {};
  vte.vtx_xy_fmt = 1;
  vte.vtx_z_fmt = 1;
  packets.Register(vte);
  reg::PA_CL_CLIP_CNTL clip = {};
  clip.clip_disable = 1;
  packets.Register(clip);
  packets.Register(XE_GPU_REG_PA_SU_SC_MODE_CNTL, 0);
  packets.Register(XE_GPU_REG_PA_SC_WINDOW_OFFSET, 0);
  packets.Register(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_TL, 0);
  packets.Register(XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR, (8192 << 16) | 8192);
  reg::PA_SC_WINDOW_SCISSOR_TL scissor_tl = {};
  scissor_tl.window_offset_disable = 1;
  packets.Register(scissor_tl);
  reg::PA_SC_WINDOW_SCISSOR_BR scissor_br = {};
  scissor_br.br_x = kPitch;
  scissor_br.br_y = kHeight;
  packets.Register(scissor_br);
  reg::SQ_PROGRAM_CNTL program = {};
  program.vs_num_reg = 2;
  program.vs_resource = 1;
  program.ps_resource = 1;
  program.ps_export_mode = 2;
  packets.Register(program);

  xenos::xe_gpu_texture_fetch_t cube = {};
  cube.type = xenos::FetchConstantType::kTexture;
  const auto sign =
      is_signed ? xenos::TextureSign::kSigned : xenos::TextureSign::kUnsigned;
  cube.sign_x = cube.sign_y = cube.sign_z = cube.sign_w = sign;
  cube.clamp_x = cube.clamp_y = cube.clamp_z = xenos::ClampMode::kClampToEdge;
  cube.pitch = kCubeSize >> 5;
  cube.format = xenos::TextureFormat::k_8_8_8_8;
  cube.base_address = (memory + kCubeBase) >> 12;
  cube.size_2d.width = cube.size_2d.height = kCubeSize - 1;
  cube.size_2d.stack_depth = kFaces - 1;
  cube.swizzle = swizzle;
  cube.mip_max_level = kLevels - 1;
  cube.dimension = xenos::DataDimension::kCube;
  cube.mip_address = (memory + kCubeMips) >> 12;
  const auto cube_words = std::bit_cast<std::array<uint32_t, 6>>(cube);
  for (uint32_t i = 0; i < 6; ++i) {
    packets.Register(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + i, cube_words[i]);
  }
  constexpr uint32_t kVertexCount = kFaces * kColumns * 6;
  xenos::xe_gpu_vertex_fetch_t vertices = {};
  vertices.type = xenos::FetchConstantType::kVertex;
  vertices.address = (memory + kVertices) >> 2;
  vertices.size = kVertexCount * 6;
  packets.Register(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 95 * 2,
                   vertices.dword_0);
  packets.Register(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 95 * 2 + 1,
                   vertices.dword_1);
  packets.Shader(xenos::ShaderType::kVertex, VertexShader(in_vertex_shader));
  packets.Shader(xenos::ShaderType::kPixel, PixelShader(!in_vertex_shader));
  packets.Draw(xenos::PrimitiveType::kTriangleList, kVertexCount);

  mode.edram_mode = xenos::EdramMode::kCopy;
  packets.Register(mode);
  reg::RB_COPY_CONTROL copy = {};
  copy.copy_command = xenos::CopyCommand::kConvert;
  packets.Register(copy);
  packets.Register(XE_GPU_REG_RB_COPY_DEST_BASE, memory + kPicture);
  reg::RB_COPY_DEST_PITCH copy_pitch = {};
  copy_pitch.copy_dest_pitch = kPitch;
  copy_pitch.copy_dest_height = kHeight;
  packets.Register(copy_pitch);
  reg::RB_COPY_DEST_INFO copy_info = {};
  copy_info.copy_dest_format = xenos::ColorFormat::k_8_8_8_8;
  packets.Register(copy_info);
  vertices.address = (memory + kCopyVertices) >> 2;
  vertices.size = 6;
  packets.Register(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0, vertices.dword_0);
  packets.Register(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + 1, vertices.dword_1);
  packets.Draw(xenos::PrimitiveType::kRectangleList, 3);
  return packets.words();
}

static void WriteCube(uint8_t* memory) {
  const texture_util::TextureGuestLayout layout =
      texture_util::GetGuestTextureLayout(
          xenos::DataDimension::kCube, kCubeSize >> 5, kCubeSize, kCubeSize,
          kFaces, false, xenos::TextureFormat::k_8_8_8_8, false, true,
          kLevels - 1);
  REQUIRE(layout.base.level_data_extent_bytes <= kCubeMips - kCubeBase);
  REQUIRE(layout.mips_total_extent_bytes <= kVertices - kCubeMips);
  for (uint32_t level = 0; level < kLevels; ++level) {
    const auto& level_layout = level ? layout.mips[level] : layout.base;
    uint8_t* const data =
        memory +
        (level ? kCubeMips + layout.mip_offsets_bytes[level] : kCubeBase);
    const uint32_t size = kCubeSize >> level;
    for (uint32_t face = 0; face < kFaces; ++face) {
      for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
          const auto texel =
              Texel(face, level, (y >= size / 2) * 2 + (x >= size / 2));
          std::memcpy(data + face * level_layout.array_slice_stride_bytes +
                          y * level_layout.row_pitch_bytes + x * 4,
                      texel.data(), 4);
        }
      }
    }
  }
}

static void WriteVertices(uint8_t* memory) {
  auto* const vertices = reinterpret_cast<float*>(memory + kVertices);
  size_t i = 0;
  for (uint32_t face = 0; face < kFaces; ++face) {
    for (uint32_t column = 0; column < kColumns; ++column) {
      const uint32_t quadrant = column % kQuadrants;
      for (const auto [x, y] :
           {std::pair(0, 0), {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}}) {
        for (const float value :
             {float((column + x) * kSquareSize),
              float((face + y) * kSquareSize),
              // From 1 to 2 across a face.
              1.25f + 0.5f * (quadrant & 1), 1.25f + 0.5f * (quadrant >> 1),
              float(face), float(column / kQuadrants)}) {
          vertices[i++] = value;
        }
      }
    }
  }
  constexpr float kCopyRectangle[] = {0, 0, kPitch, 0, kPitch, kHeight};
  std::memcpy(memory + kCopyVertices, kCopyRectangle, sizeof(kCopyRectangle));
}

TEST_CASE("Cube fetches read the face and mip level asked for",
          "[metal_cube_fetch]") {
  cvars::async_shader_compilation = false;
  Emulator emulator("", "", "", "");
  REQUIRE(emulator.Setup(
              nullptr, nullptr, false, nullptr,
              []() -> std::unique_ptr<GraphicsSystem> {
                return std::make_unique<MetalGraphicsSystem>();
              },
              nullptr) == X_STATUS_SUCCESS);
  REQUIRE(emulator.SetupSubsystems() == X_STATUS_SUCCESS);
  auto* const command_processor = static_cast<MetalCommandProcessor*>(
      emulator.graphics_system()->command_processor());
  const uint32_t address =
      emulator.memory()->GetPhysicalAddress(emulator.memory()->SystemHeapAlloc(
          kMemorySize, 0x1000, kSystemHeapPhysical));
  REQUIRE(address != UINT32_MAX);
  auto* const memory = emulator.memory()->TranslatePhysical<uint8_t*>(address);
  WriteCube(memory);
  WriteVertices(memory);

  constexpr uint32_t kSwizzleRGBA = 0b011010001000;
  constexpr uint32_t kSwizzleBGRA = 0b011000001010;
  for (const bool in_vertex_shader : {false, true}) {
    for (const bool is_signed : {false, true}) {
      for (const uint32_t swizzle : {kSwizzleRGBA, kSwizzleBGRA}) {
        CAPTURE(in_vertex_shader, is_signed, swizzle);
        const std::vector<uint32_t> packets =
            DrawPackets(address, in_vertex_shader, is_signed, swizzle);
        REQUIRE(packets.size() * 4 <= kPicture - kPackets);
        std::vector<uint8_t> picture(kMemorySize - kPicture);
        auto done = threading::Event::CreateAutoResetEvent(false);
        command_processor->CallInThread([&] {
          xe::copy_and_swap(reinterpret_cast<uint32_t*>(memory + kPackets),
                            packets.data(), packets.size());
          command_processor->ExecutePacket(address + kPackets,
                                           uint32_t(packets.size()));
          command_processor->AwaitAllQueueOperationsCompletion();
          std::memcpy(
              picture.data(),
              static_cast<const uint8_t*>(
                  command_processor->shared_memory()->GetBuffer()->contents()) +
                  address + kPicture,
              picture.size());
          done->Set();
        });
        REQUIRE(threading::Wait(done.get(), false, std::chrono::seconds(60)) ==
                threading::WaitResult::kSuccess);

        uint32_t wrong = 0;
        for (uint32_t face = 0; face < kFaces; ++face) {
          for (uint32_t column = 0; column < kColumns; ++column) {
            std::array<uint8_t, 4> expected =
                Texel(face, column / kQuadrants, column % kQuadrants);
            if (swizzle == kSwizzleBGRA) {
              std::swap(expected[0], expected[2]);
            }
            const uint32_t offset = uint32_t(texture_util::GetTiledOffset2D(
                int32_t(column * kSquareSize + kSquareSize / 2),
                int32_t(face * kSquareSize + kSquareSize / 2), kPitch, 2));
            for (uint32_t i = 0; i < 4; ++i) {
              const int value =
                  is_signed ? int(std::lround(expected[i] * 255.0 / 127.0))
                            : expected[i];
              wrong += std::abs(picture[offset + i] - value) > 1;
            }
          }
        }
        CHECK(wrong == 0);
      }
    }
  }
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
