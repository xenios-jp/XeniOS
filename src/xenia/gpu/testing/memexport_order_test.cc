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
#include <initializer_list>
#include <random>
#include <utility>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/string_buffer.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/spirv_shader.h"
#include "xenia/gpu/ucode.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace test {

// How a part of a point gets the index of its first element from the vertex
// index: times a scale, that plus an offset once or twice, or times another
// scale.
enum class Index { kScaled, kAdded, kAddedTwice, kOther };

// Elements a point fetches from a buffer and exports to the stream of the same
// number.
struct Part {
  uint32_t buffer;
  uint32_t element_bytes;
  uint32_t elements;
  uint32_t fetch_word;
  Index index;
};

// The registers and constants of the shader below.
constexpr uint32_t kDataRegister = 1;
constexpr uint32_t kScaledRegister = 20;
constexpr uint32_t kChangedRegister = 24;
constexpr uint32_t kFirstStreamConstant = 10;
constexpr uint32_t kIndexConstant = 40;    // Offset, other scale, scale.
constexpr uint32_t kAddressConstant = 41;  // 1, 0.

// A vertex shader that fetches all parts, calculates their indices and exports
// one part after the other. With mini, a part is fetched as its first word, and
// its last one by a vfetch_mini.
static std::vector<uint32_t> Assemble(const std::vector<Part>& parts,
                                      const std::vector<uint32_t>& stride_words,
                                      bool mini) {
  std::vector<uint32_t> instructions;
  // Instruction counts of the execs, with an alloc before each but the first.
  std::vector<std::vector<bool>> clauses(1);
  auto add = [&](bool is_fetch, uint32_t a, uint32_t b, uint32_t c) {
    clauses.back().push_back(is_fetch);
    instructions.insert(instructions.end(), {a, b, c});
  };
  auto swizzle = [](std::initializer_list<uint32_t> components) {
    uint32_t bits = 0, i = 0;
    for (uint32_t component : components) {
      bits |= ((component - i) & 3) << (i * 2);
      ++i;
    }
    return bits;
  };
  auto fetch = [&](uint32_t result, uint32_t buffer, xenos::VertexFormat format,
                   uint32_t stride, uint32_t word, bool is_mini) {
    add(true,
        uint32_t(ucode::FetchOpcode::kVertexFetch) | (result << 12) |
            (1u << 19) | ((buffer / 3) << 20) | ((buffer % 3) << 25),
        0b011010001000 | (1u << 13) | (uint32_t(format) << 16) |
            (uint32_t(is_mini) << 30),
        stride | (word << 8));
  };
  // result.y = constant.component op source.source_component
  auto scalar = [&](ucode::AluScalarOpcode opcode, uint32_t result,
                    uint32_t component, uint32_t source,
                    uint32_t source_component) {
    add(false, (uint32_t(opcode) << 26) | (0b0010 << 20) | (result << 8),
        (((component + 1) & 3) << 6) | source | source_component,
        (0b11u << 30) | (uint32_t(ucode::AluVectorOpcode::kMax) << 24) |
            kIndexConstant);
  };
  auto export_vector = [&](uint32_t result, uint32_t swizzles,
                           uint32_t sources) {
    add(false,
        (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26) | (0xF << 16) |
            (1 << 15) | result,
        swizzles, sources);
  };

  uint32_t data = kDataRegister;
  for (const Part& part : parts) {
    const auto format =
        part.element_bytes == 16  ? xenos::VertexFormat::k_32_32_32_32_FLOAT
        : part.element_bytes == 8 ? xenos::VertexFormat::k_32_32_FLOAT
                                  : xenos::VertexFormat::k_32_FLOAT;
    const uint32_t words = part.element_bytes / 4;
    for (uint32_t i = 0; i < part.elements; ++i) {
      fetch(data++, part.buffer,
            mini ? xenos::VertexFormat::k_32_FLOAT : format,
            stride_words[part.buffer], part.fetch_word + i * words, false);
      if (mini) {
        fetch(kDataRegister + 10, part.buffer, xenos::VertexFormat::k_32_FLOAT,
              0, words - 1, true);
      }
    }
  }
  scalar(ucode::AluScalarOpcode::kMulsc0, kScaledRegister, 2, 0, 0);
  for (const Part& part : parts) {
    if (part.index == Index::kOther) {
      scalar(ucode::AluScalarOpcode::kMulsc0, kChangedRegister, 1, 0, 0);
    } else if (part.index != Index::kScaled) {
      scalar(ucode::AluScalarOpcode::kAddsc0, kChangedRegister, 0,
             kScaledRegister, 1);
      if (part.index == Index::kAddedTwice) {
        scalar(ucode::AluScalarOpcode::kAddsc0, kChangedRegister, 0,
               kChangedRegister, 1);
      }
    }
  }
  data = kDataRegister;
  for (const Part& part : parts) {
    clauses.emplace_back();
    // eA = index.yyyy * (0, 1, 0, 0) + stream
    export_vector(
        32, (swizzle({1, 1, 1, 1}) << 16) | (swizzle({1, 0, 1, 1}) << 8),
        (1u << 31) | (uint32_t(ucode::AluVectorOpcode::kMad) << 24) |
            ((part.index == Index::kScaled ? kScaledRegister : kChangedRegister)
             << 16) |
            (kAddressConstant << 8) | (kFirstStreamConstant + part.buffer));
    for (uint32_t i = 0; i < part.elements; ++i, ++data) {
      export_vector(33 + i, 0,
                    (0b111u << 29) |
                        (uint32_t(ucode::AluVectorOpcode::kMax) << 24) |
                        (data << 16) | (data << 8));
    }
  }

  // At most six instructions in an exec.
  uint32_t control_flow_count = 0;
  for (const std::vector<bool>& clause : clauses) {
    control_flow_count += (uint32_t(clause.size()) + 5) / 6 + 1;
  }
  uint32_t address = control_flow_count / 2;
  std::vector<uint64_t> control_flow;
  for (const std::vector<bool>& clause : clauses) {
    if (!control_flow.empty()) {
      control_flow.push_back(
          1 | (uint64_t(ucode::AllocType::kMemory) << 41) |
          (uint64_t(ucode::ControlFlowOpcode::kAlloc) << 44));
    }
    for (size_t i = 0; i < clause.size(); i += 6) {
      const uint32_t count = uint32_t(std::min(clause.size() - i, size_t(6)));
      uint64_t exec = address | (count << 12);
      for (uint32_t j = 0; j < count; ++j) {
        // Serialized, and a fetch or ALU.
        exec |= uint64_t(0b10 | uint32_t(clause[i + j])) << (16 + j * 2);
      }
      address += count;
      const bool end = &clause == &clauses.back() && i + 6 >= clause.size();
      control_flow.push_back(exec |
                             (uint64_t(end ? ucode::ControlFlowOpcode::kExecEnd
                                           : ucode::ControlFlowOpcode::kExec)
                              << 44));
    }
  }
  control_flow.resize((control_flow.size() + 1) / 2 * 2);
  std::vector<uint32_t> words;
  for (size_t i = 0; i < control_flow.size(); i += 2) {
    const uint64_t a = control_flow[i], b = control_flow[i + 1];
    words.push_back(uint32_t(a));
    words.push_back(uint32_t(a >> 32) | (uint32_t(b) << 16));
    words.push_back(uint32_t(b >> 16));
  }
  words.insert(words.end(), instructions.begin(), instructions.end());
  return words;
}

// A draw of points with such a shader.
class Points {
 public:
  Points(std::vector<Part> parts, const std::vector<uint32_t>& stride_words,
         float scale, float offset = 0.0f, float other_scale = 0.0f,
         bool mini = false)
      : parts_(std::move(parts)),
        ucode_(Assemble(parts_, stride_words, mini)),
        shader_(xenos::ShaderType::kVertex, 0, ucode_.data(), ucode_.size(),
                std::endian::native) {
    StringBuffer buffer;
    shader_.AnalyzeUcode(buffer);
    const float constants[8] = {offset, other_scale, scale, 0.0f,
                                1.0f,   0.0f,        0.0f,  0.0f};
    std::memcpy(
        &regs_.values[XE_GPU_REG_SHADER_CONSTANT_000_X + kIndexConstant * 4],
        constants, sizeof(constants));
  }

  void SetBuffer(uint32_t index, uint32_t source, uint32_t destination,
                 uint32_t elements = 0x100000) {
    const uint32_t element_bytes =
        std::find_if(parts_.begin(), parts_.end(), [&](const Part& part) {
          return part.buffer == index;
        })->element_bytes;
    xenos::xe_gpu_memexport_stream_t stream = {};
    stream.base_address = destination >> 2;
    stream.const_0x1 = 1;
    stream.const_0x4b000000 = 0x4B000000;
    stream.format = element_bytes == 16
                        ? xenos::ColorFormat::k_32_32_32_32_FLOAT
                    : element_bytes == 8 ? xenos::ColorFormat::k_32_32_FLOAT
                                         : xenos::ColorFormat::k_32_FLOAT;
    stream.const_0x4b0 = 0x4B0;
    stream.index_count = elements;
    stream.const_0x96 = 0x96;
    std::memcpy(&regs_.values[XE_GPU_REG_SHADER_CONSTANT_000_X +
                              (kFirstStreamConstant + index) * 4],
                &stream, sizeof(stream));
    xenos::xe_gpu_vertex_fetch_t fetch = {};
    fetch.type = xenos::FetchConstantType::kVertex;
    fetch.address = source >> 2;
    fetch.size = elements * element_bytes / 4;
    std::memcpy(
        &regs_.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + index * 2],
        &fetch, sizeof(fetch));
  }

  const Shader& shader() const { return shader_; }

  std::vector<draw_util::MemExportRange> Exports(
      uint32_t first, uint32_t last, bool* narrowed_out = nullptr) const {
    const draw_util::VertexIndexRange indices{first, last};
    std::vector<draw_util::MemExportRange> whole, ranges;
    const bool narrowed =
        draw_util::AddMemExportRanges(regs_, shader_, whole, &indices, &ranges);
    if (narrowed_out) {
      *narrowed_out = narrowed;
    }
    return ranges;
  }

  // UINT32_MAX if the whole draw is unordered.
  uint32_t UnorderedCount(uint32_t first, uint32_t count) const {
    const uint32_t unordered = draw_util::GetMemExportUnorderedVertexCount(
        regs_, shader_, Exports(first, first + count - 1), first);
    return unordered < count ? unordered : UINT32_MAX;
  }

 private:
  std::vector<Part> parts_;
  std::vector<uint32_t> ucode_;
  RegisterFile regs_;
  SpirvShader shader_;
};

constexpr uint32_t kSource = 0x240000;
constexpr uint32_t kElement = 8;

// Points of five elements of 8 bytes that move the first two and the last two
// by distance bytes, spacing elements from one point to the next.
constexpr uint32_t kPointBytes = 5 * kElement;
class Move : public Points {
 public:
  explicit Move(int32_t distance, uint32_t spacing = 5,
                Index second = Index::kAdded, uint32_t elements = 0x100000)
      : Points(
            {{0, kElement, 2, 0, Index::kScaled}, {0, kElement, 2, 6, second}},
            {spacing * 2}, float(spacing), 3.0f, 7.0f) {
    SetBuffer(0, kSource, kSource + distance, elements);
  }
};

TEST_CASE("Exports at an offset added to the scaled vertex index",
          "[memexport]") {
  const Move points(-0x8000);
  REQUIRE(points.shader().vertex_fetches_vertex_indexed());
  REQUIRE(points.shader().vertex_indexed_memexports().size() == 2);
  for (const auto& [first, last] :
       {std::pair(0u, 0u), std::pair(5u, 5u), std::pair(3u, 130u)}) {
    const auto ranges = points.Exports(first, last);
    REQUIRE(ranges.size() == 1);
    CHECK(ranges[0].base_address_dwords << 2 ==
          kSource - 0x8000 + first * kPointBytes);
    CHECK(ranges[0].size_bytes == (last - first + 1) * kPointBytes);
    CHECK(ranges[0].vertex_stride_bytes == kPointBytes);
    CHECK(ranges[0].vertex_size_bytes == kPointBytes);
  }
  // Not at a sum of two, the whole stream then.
  const Move twice(-0x8000, 5, Index::kAddedTwice);
  REQUIRE(twice.shader().vertex_fetches_vertex_indexed());
  CHECK(twice.shader().vertex_indexed_memexports().empty());
  REQUIRE(twice.Exports(0, 0).size() == 1);
  CHECK(twice.Exports(0, 0)[0].size_bytes == 0x100000 * kElement);
}

TEST_CASE("Points moving memory over their own source", "[memexport]") {
  struct Case {
    uint32_t spacing;
    int32_t distance;
    uint32_t unordered;
  };
  // Points of 40 bytes disturb each other at less than 40 bytes.
  for (const Case& c : std::initializer_list<Case>{
           {5, 4000, 100},
           {5, 4008, 100},
           {5, 3992, 99},
           {5, 8, 1},
           {5, 0x100000, UINT32_MAX},
           // With gaps as long, they can miss each other.
           {10, 4000, 50},
           {10, 4036, 50},
           {10, 4040, UINT32_MAX},
           {10, 4044, 51}}) {
    CAPTURE(c.spacing, c.distance);
    CHECK(Move(c.distance, c.spacing).UnorderedCount(0, 4096) == c.unordered);
    CHECK(Move(-c.distance, c.spacing).UnorderedCount(0, 4096) == c.unordered);
  }
  // Each point over itself only.
  CHECK(Move(0).UnorderedCount(0, 4096) == UINT32_MAX);
}

TEST_CASE("Points moving memory elsewhere export to the whole stream",
          "[memexport]") {
  constexpr uint32_t kPoints = 1000;
  constexpr int32_t kSize = kPoints * kPointBytes;
  struct Case {
    int32_t distance;
    Index index;
    bool narrowed;
  };
  for (const Case& c : std::initializer_list<Case>{
           {kSize, Index::kAdded, false},
           {-kSize, Index::kAdded, false},
           {kSize - int32_t(kElement), Index::kAdded, true},
           {int32_t(kElement) - kSize, Index::kAdded, true},
           {4000, Index::kAdded, true},
           {-4000, Index::kAdded, true},
           // Without an added offset, always.
           {kSize, Index::kScaled, true},
           {-kSize, Index::kScaled, true}}) {
    CAPTURE(c.distance);
    const Move points(c.distance, 5, c.index, kPoints * 5);
    bool narrowed;
    const auto ranges = points.Exports(10, 20, &narrowed);
    CHECK(narrowed == c.narrowed);
    REQUIRE(ranges.size() == 1);
    CHECK(ranges[0].base_address_dwords << 2 ==
          kSource + c.distance + (c.narrowed ? 10 * kPointBytes : 0));
    CHECK(ranges[0].vertex_stride_bytes == (c.narrowed ? kPointBytes : 0));
    if (!c.narrowed) {
      CHECK(ranges[0].size_bytes == uint32_t(kSize));
    }
  }
  // Fetches beyond the end of their buffer don't count.
  CHECK(Move(kSize, 5, Index::kAdded, kPoints * 5)
            .UnorderedCount(0, 2 * kPoints) == UINT32_MAX);
}

TEST_CASE("Points moving memory to two streams", "[memexport]") {
  constexpr uint32_t kPoints = 1000;
  Points points(
      {{0, kElement, 2, 0, Index::kScaled}, {1, kElement, 2, 6, Index::kAdded}},
      {10, 10}, 5.0f, 3.0f);
  REQUIRE(points.shader().vertex_fetches_vertex_indexed());
  REQUIRE(points.shader().vertex_indexed_memexports().size() == 2);
  points.SetBuffer(0, kSource, 0x340000, kPoints * 5);
  points.SetBuffer(1, 0x440000, 0x540000, kPoints * 5);
  bool narrowed;
  auto ranges = points.Exports(0, kPoints - 1, &narrowed);
  CHECK(!narrowed);
  REQUIRE(ranges.size() == 2);
  CHECK(ranges[0].size_bytes == kPoints * kPointBytes);
  CHECK(ranges[1].size_bytes == kPoints * kPointBytes);
  // The second one over the source of the first, its exports 24 bytes after
  // the start of a point.
  points.SetBuffer(1, 0x440000, kSource - 4024, kPoints * 5);
  ranges = points.Exports(0, kPoints - 1, &narrowed);
  CHECK(narrowed);
  REQUIRE(ranges.size() == 2);
  CHECK(ranges[0].vertex_stride_bytes == 0);
  CHECK(ranges[0].size_bytes == kPoints * kPointBytes);
  CHECK(ranges[1].vertex_stride_bytes == kPointBytes);
  CHECK(points.UnorderedCount(0, kPoints) == 100);
}

TEST_CASE("Points whose exports advance differently", "[memexport]") {
  const Move points(-4000, 5, Index::kOther);
  REQUIRE(points.shader().vertex_indexed_memexports().size() == 2);
  const auto ranges = points.Exports(0, 999);
  REQUIRE(ranges.size() == 1);
  CHECK(ranges[0].size_bytes == (999 * 7 + 2) * kElement);
  CHECK(ranges[0].vertex_stride_bytes == 0);
  CHECK(points.UnorderedCount(0, 1000) == UINT32_MAX);
}

TEST_CASE("Points exporting before the stream", "[memexport]") {
  // The second part two points before the first.
  Points points(
      {{0, kElement, 2, 0, Index::kScaled}, {0, kElement, 2, 6, Index::kAdded}},
      {10}, 5.0f, -10.0f);
  points.SetBuffer(0, kSource, kSource - 4000);
  // The range starts with the stream, not with what point 0 would export.
  CHECK(points.Exports(0, 999)[0].vertex_stride_bytes == 0);
  CHECK(points.UnorderedCount(0, 1000) == UINT32_MAX);
  CHECK(points.Exports(2, 999)[0].vertex_stride_bytes == kPointBytes);
  CHECK(points.Exports(2, 999)[0].vertex_size_bytes == 12 * kElement);
  CHECK(points.UnorderedCount(2, 1000) == 100);
}

TEST_CASE("Points updating several buffers in place", "[memexport]") {
  // Every buffer is read as wide as its own elements, not as the widest ones,
  // and a vfetch_mini reads the buffer of the full fetch before it.
  constexpr uint32_t kPoints = 8192;
  for (const std::vector<uint32_t>& sizes : std::vector<std::vector<uint32_t>>{
           {16, 8}, {16, 8, 4}, {16, 4}, {8, 4}, {16, 16}, {8, 8, 8}}) {
    for (uint32_t variant = 0; variant < 4; ++variant) {
      const bool mini = variant & 1, reversed = variant & 2;
      CAPTURE(sizes, mini, reversed);
      std::vector<Part> parts;
      std::vector<uint32_t> stride_words;
      for (uint32_t i = 0; i < sizes.size(); ++i) {
        parts.push_back({i, sizes[i], 1, 0, Index::kScaled});
        stride_words.push_back(sizes[i] / 4);
      }
      if (reversed) {
        std::reverse(parts.begin(), parts.end());
      }
      Points points(parts, stride_words, 1.0f, 0.0f, 0.0f, mini);
      REQUIRE(points.shader().vertex_fetch_strides().size() == sizes.size());
      // One buffer moved by 100 of its elements limits the points.
      for (uint32_t moved = 0; moved <= sizes.size(); ++moved) {
        for (int32_t distance : {100, -100}) {
          for (uint32_t i = 0; i < sizes.size(); ++i) {
            const uint32_t buffer = kSource + i * 0x100000;
            points.SetBuffer(
                i, buffer,
                buffer + (i == moved ? distance * int32_t(sizes[i]) : 0),
                kPoints * 2);
          }
          CHECK(points.UnorderedCount(7, kPoints) ==
                (moved < sizes.size() ? 100 : UINT32_MAX));
        }
      }
    }
  }
}

TEST_CASE("Unordered points at random distances", "[memexport]") {
  std::mt19937 random(20261225);
  constexpr uint32_t kPoints = 96;
  uint32_t limited = 0;
  for (uint32_t i = 0; i < 2000; ++i) {
    const uint32_t spacing = 4 + random() % 4;
    const uint32_t offset = 2 + random() % (spacing - 3);
    const int32_t distance = int32_t(random() % 0x3000) / 4 * 4 - 0x1800;
    const uint32_t first = random() % 50;
    Points points({{0, kElement, 2, 0, Index::kScaled},
                   {0, kElement, 2, 4, Index::kAdded}},
                  {spacing * 2}, float(spacing), float(offset));
    points.SetBuffer(0, kSource, kSource + distance);
    // Points a and b disturb each other if one exports what the other fetches.
    uint32_t expected = UINT32_MAX;
    for (uint32_t a = first; a < first + kPoints; ++a) {
      const uint32_t start = kSource + distance + a * spacing * kElement;
      const uint32_t end = start + (offset + 2) * kElement;
      for (uint32_t b = first; b < first + kPoints; ++b) {
        const uint32_t fetch = kSource + b * spacing * kElement;
        if (a != b && start < fetch + 4 * kElement && fetch < end) {
          expected = std::min(expected, a > b ? a - b : b - a);
        }
      }
    }
    CAPTURE(spacing, offset, distance, first);
    CHECK(points.UnorderedCount(first, kPoints) == expected);
    limited += expected != UINT32_MAX;
  }
  // Both answers were tested.
  CHECK(limited > 500);
  CHECK(limited < 1950);
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
