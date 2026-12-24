/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/math.h"
#include "xenia/gpu/spirv_shader_translator.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace test {

using DrawExactAnalysis = SpirvShaderTranslator::DrawExactAnalysis;
using Node = DrawExactAnalysis::Node;
using Op = DrawExactAnalysis::Op;
using Estimates = std::array<float, DrawExactAnalysis::kMaxEstimates>;
// SpirvShaderTranslator::ScalarEstimateOp.
enum : uint16_t { kRcp, kRsq, kSqrt, kExp, kLog };

constexpr float kInfinity = std::numeric_limits<float>::infinity();
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
// Its square has 25 bits.
constexpr float kRounded = 4097.0f / 4096.0f;

// Operands are numbers of earlier nodes, the first being 1.
static Node Plain(Op op, uint16_t a = 0, uint16_t b = 0) {
  Node node;
  node.op = op;
  node.a = a;
  node.b = b;
  return node;
}
// Evaluate numbers the flags in the order of the nodes.
static Node Flagged(Op op, uint16_t a, uint16_t b = 0) {
  Node node = Plain(op, a, b);
  node.flag = 0;
  return node;
}
static Node Constant(uint16_t index) {
  return Plain(Op::kConstant, index >> 2, index & 3);
}
static Node Add(uint16_t a, uint16_t b) { return Flagged(Op::kAdd, a, b); }
static Node Multiply(uint16_t a, uint16_t b) {
  return Flagged(Op::kMultiply, a, b);
}
static Node Fraction(uint16_t a) { return Flagged(Op::kFraction, a); }
static Node Estimate(uint16_t function, uint16_t a) {
  return Flagged(Op::kEstimate, a, function);
}

static uint32_t Evaluate(const std::vector<Node>& nodes,
                         const std::vector<float>& constants,
                         double vertex_index_bound, Estimates& estimates) {
  DrawExactAnalysis analysis;
  // Node 0 is the unknown one.
  analysis.nodes.resize(1);
  for (Node node : nodes) {
    if (node.flag != DrawExactAnalysis::kNoFlag) {
      node.flag = uint8_t(analysis.flag_count++);
      if (node.op == Op::kEstimate) {
        node.estimate = uint8_t(analysis.estimate_count++);
      }
    }
    analysis.nodes.push_back(node);
  }
  std::array<uint32_t, 256 * 4> constant_bits = {};
  std::memcpy(constant_bits.data(), constants.data(),
              constants.size() * sizeof(float));
  constant_bits.back() = xe::memory::Reinterpret<uint32_t>(64.0f);
  estimates.fill(kNaN);
  return SpirvShaderTranslator::EvaluateDrawExactness(
      analysis, constant_bits.data(), vertex_index_bound, estimates.data());
}

TEST_CASE("Draw exactness of a sum or a product", "[draw_exactness]") {
  static const struct {
    Op op;
    float a, b;
    bool exact;
  } kCases[] = {
      // Exact if 24 bits hold the magnitudes together, rounded up.
      {Op::kAdd, 1.0f, 16777214.0f, true},
      {Op::kAdd, 1.0f, 16777215.0f, false},
      {Op::kAdd, -1.0f, 16777216.0f, false},
      {Op::kMultiply, 4095.0f, 4095.0f, true},
      {Op::kMultiply, 4097.0f, 4097.0f, false},
      {Op::kMultiply, 4095.0f / 4096.0f, 4095.0f / 4096.0f, true},
      {Op::kMultiply, kRounded, kRounded, false},
      // Bits below 2^-100 and magnitudes above 2^100 aren't followed.
      {Op::kMultiply, 0x1p-100f, 1.0f, true},
      {Op::kMultiply, 0x1p-101f, 2.0f, false},
      {Op::kMultiply, 0x1p-50f, 0x1p-50f, true},
      {Op::kMultiply, 0x1p-50f, 0x1p-51f, false},
      {Op::kMultiply, 0x1p99f, 1.0f, true},
      {Op::kMultiply, 0x1p100f, 1.0f, false},
      {Op::kMultiply, 0x1p100f, 0.5f, true},
      {Op::kMultiply, 0x1p101f, 0.25f, false},
      // A zero is, unless the other isn't finite or may be flushed.
      {Op::kAdd, 0.0f, -0.0f, true},
      {Op::kMultiply, -0.0f, 3.0f, true},
      {Op::kMultiply, 0.0f, 0x1p-149f, false},
      {Op::kMultiply, 0.0f, kInfinity, false},
      {Op::kMultiply, 0.0f, kNaN, false},
      {Op::kAdd, 1.0f, kNaN, false},
  };
  for (const auto& test : kCases) {
    INFO((test.op == Op::kAdd ? "add " : "multiply ")
         << test.a << " " << test.b);
    const std::vector<Node> nodes = {Constant(0), Constant(1),
                                     Flagged(test.op, 1, 2)};
    Estimates estimates;
    CHECK(Evaluate(nodes, {test.a, test.b}, -1.0, estimates) ==
          uint32_t(test.exact));
    CHECK(Evaluate(nodes, {test.b, test.a}, -1.0, estimates) ==
          uint32_t(test.exact));
  }
}

TEST_CASE("Draw exactness through several operations", "[draw_exactness]") {
  static const struct {
    const char* name;
    std::vector<Node> nodes;
    std::vector<float> constants;
    // The first flag is the lowest bit.
    uint32_t flags;
    Estimates estimates;
  } kCases[] = {
      {"estimates of a constant",
       {Constant(0), Estimate(kRcp, 1), Estimate(kRsq, 1), Estimate(kSqrt, 1),
        Estimate(kExp, 1)},
       {64.0f},
       0b1111,
       {xenos::Rcp(64.0f), xenos::Rsq(64.0f), xenos::Sqrt(64.0f),
        xenos::Exp(64.0f)}},
      {"the last constant, 64",
       {Constant(1023), Estimate(kLog, 1)},
       {},
       0b1,
       {xenos::Log(64.0f)}},
      {"a sum and a product of constants are constants",
       {Constant(0), Constant(1), Add(1, 2), Estimate(kRsq, 3), Multiply(1, 2),
        Estimate(kRsq, 5)},
       {60.0f, 4.0f},
       0b1111,
       {xenos::Rsq(64.0f), xenos::Rsq(240.0f)}},
      {"a sum or a product with an integer isn't a constant",
       {Constant(0), Plain(Op::kInteger, 1), Add(1, 2), Estimate(kExp, 3),
        Add(2, 1), Estimate(kExp, 5), Multiply(1, 2), Estimate(kExp, 7),
        Multiply(2, 1), Estimate(kExp, 9)},
       {3.0f},
       0b01010101,
       {}},
      {"a product with zero is +0",
       {Constant(0), Plain(Op::kZero), Multiply(1, 2), Estimate(kRcp, 3),
        Plain(Op::kNegate, 3), Estimate(kRcp, 5), Plain(Op::kAbsolute, 5),
        Estimate(kRcp, 7)},
       {-1.0f},
       0b1111,
       {kInfinity, -kInfinity, kInfinity}},
      {"a sum of zero has no known sign",
       {Constant(0), Constant(1), Add(1, 2), Estimate(kRcp, 3), Add(3, 3),
        Estimate(kRcp, 5), Constant(2), Multiply(7, 7), Multiply(3, 8)},
       {4.0f, -4.0f, kRounded},
       0b100101,
       {}},
      {"an estimate of zero or infinity isn't followed",
       {Constant(0), Estimate(kExp, 1), Estimate(kExp, 2), Plain(Op::kZero),
        Estimate(kRcp, 4), Estimate(kRcp, 5)},
       {-256.0f},
       0b0101,
       {0.0f, 0.0f, kInfinity}},
      {"an estimate is followed",
       {Constant(0), Estimate(kExp, 1), Estimate(kLog, 2), Add(2, 2)},
       {2.0f},
       0b111,
       {xenos::Exp(2.0f), xenos::Log(xenos::Exp(2.0f))}},
      {"a rounded product is finite, but not known",
       {Constant(0), Multiply(1, 1), Plain(Op::kFloor, 2), Plain(Op::kOne),
        Add(3, 4), Estimate(kExp, 3)},
       {kRounded},
       0b010,
       {}},
      {"a rounded sum may be larger than the sum",
       {Constant(0), Constant(1), Add(1, 2), Plain(Op::kFloor, 3),
        Plain(Op::kZero), Add(4, 5)},
       {8388607.5f, 8388607.0f},
       0b00,
       {}},
      {"integers of 23 and 24 bits",
       {Plain(Op::kInteger, 23), Plain(Op::kInteger, 24), Plain(Op::kOne),
        Add(1, 3), Add(2, 3), Estimate(kExp, 1)},
       {},
       0b001,
       {}},
      {"floor and truncate",
       {Constant(0), Plain(Op::kFloor, 1), Estimate(kExp, 2),
        Plain(Op::kTruncate, 1), Estimate(kExp, 4), Constant(1),
        Plain(Op::kFloor, 6), Estimate(kExp, 7), Plain(Op::kOne),
        Plain(Op::kFloor, 9), Estimate(kExp, 10)},
       {-1.5f, 0.5f},
       0b1011,
       {xenos::Exp(-2.0f), xenos::Exp(-1.0f), 0.0f, xenos::Exp(1.0f)}},
      {"a floor may be farther from zero",
       {Constant(0), Constant(1), Constant(2), Plain(Op::kFloor, 1), Add(4, 2),
        Add(4, 3)},
       {-8388607.5f, 8388608.0f, 8388607.0f},
       0b10,
       {}},
      // At most 1 with a zero added: 25 bits for the second, 24 for the third.
      {"fractions of 2^-25, 2^-24, 2^-23 and 3",
       {Constant(0), Constant(1), Constant(2), Constant(3), Fraction(1),
        Fraction(2), Fraction(3), Fraction(4), Plain(Op::kZero), Add(6, 9),
        Add(7, 9), Plain(Op::kFloor, 5), Plain(Op::kOne), Add(12, 13),
        Multiply(8, 5)},
       {0x1p-25f, 0x1p-24f, 0x1p-23f, 3.0f},
       0b11101110,
       {}},
      // The magnitude of the one, the bits of the other, and one is rounded.
      {"minimum or maximum",
       {Constant(0), Constant(1), Constant(2), Constant(3), Plain(Op::kZero),
        Plain(Op::kMinMax, 1, 2), Add(6, 5), Plain(Op::kMinMax, 2, 1),
        Add(8, 5), Plain(Op::kMinMax, 2, 3), Add(10, 5), Multiply(4, 4),
        Plain(Op::kMinMax, 3, 12), Add(13, 5), Multiply(13, 5),
        Plain(Op::kMinMax, 3, 3), Estimate(kExp, 16)},
       {8388608.0f, 0.5f, 4.0f, kRounded},
       0b0100100,
       {}},
      {"unknown nodes",
       {Plain(Op::kUnknown), Plain(Op::kZero), Multiply(1, 2), Multiply(0, 2)},
       {},
       0b00,
       {}},
      {"nothing is known of what isn't finite",
       {Constant(0), Constant(1), Plain(Op::kZero), Plain(Op::kFloor, 1),
        Multiply(4, 3), Fraction(1), Multiply(6, 3), Plain(Op::kMinMax, 1, 2),
        Multiply(8, 3), Plain(Op::kMinMax, 2, 1), Multiply(10, 3)},
       {kInfinity, 1.0f},
       0b00000,
       {}},
      {"no flags", {Plain(Op::kOne), Plain(Op::kEstimate, 1, kExp)}, {}, 0, {}},
      {"nodes without a flag",
       {Plain(Op::kOne), Plain(Op::kAdd, 1, 1), Plain(Op::kFraction, 1),
        Plain(Op::kEstimate, 1, kExp), Multiply(1, 1)},
       {},
       0b1,
       {}},
  };
  for (const auto& test : kCases) {
    INFO(test.name);
    Estimates estimates;
    CHECK(Evaluate(test.nodes, test.constants, -1.0, estimates) == test.flags);
    CHECK(!std::memcmp(estimates.data(), test.estimates.data(),
                       sizeof(estimates)));
  }
}

TEST_CASE("Draw exactness of the longest shader", "[draw_exactness]") {
  std::vector<Node> nodes = {Constant(0)};
  auto last = [&] { return uint16_t(nodes.size()); };
  while (last() <
         DrawExactAnalysis::kMaxNodes - 1 - DrawExactAnalysis::kMaxFlags) {
    nodes.push_back(Plain(Op::kAbsolute, last()));
  }
  while (last() < DrawExactAnalysis::kMaxNodes - 1) {
    nodes.push_back(Add(last(), 1));
  }
  Estimates estimates;
  CHECK(Evaluate(nodes, {1.0f}, -1.0, estimates) == 0x7FFFFFFF);
}

TEST_CASE("Draw exactness of the vertex index", "[draw_exactness]") {
  static const struct {
    double bound;
    // Of the fraction of the index, and of the index + 1.
    uint32_t flags;
  } kCases[] = {{-1.0, 0b00},       {0.0, 0b11},        {16777214.0, 0b11},
                {16777215.0, 0b01}, {16777216.0, 0b01}, {16777217.0, 0b00}};
  for (const auto& test : kCases) {
    INFO(test.bound);
    Estimates estimates;
    CHECK(Evaluate({Plain(Op::kVertexIndex), Plain(Op::kOne), Fraction(1),
                    Add(1, 2)},
                   {}, test.bound, estimates) == test.flags);
  }
}

// Every pair of exponents, with the mantissas around the limit of 24 bits.
TEST_CASE("Draw exactness holds in the arithmetic", "[draw_exactness]") {
  static const uint32_t kMantissas[] = {0,        0x400000, 0x400001, 0x000001,
                                        0x000002, 0x7FFFFF, 0x7FFFFE, 0x555555};
  uint32_t exact = 0, rounded = 0;
  for (Op op : {Op::kAdd, Op::kMultiply}) {
    DrawExactAnalysis analysis;
    analysis.nodes = {Node(), Constant(0), Constant(1), Flagged(op, 1, 2)};
    analysis.flag_count = 1;
    for (uint32_t i = 0; i < 256 * 256 * 64; ++i) {
      const uint32_t bits[] = {((i >> 14) << 23) | kMantissas[i & 7],
                               ((i & 1) << 31) | (((i >> 6) & 0xFF) << 23) |
                                   kMantissas[(i >> 3) & 7]};
      Estimates estimates;
      if (!SpirvShaderTranslator::EvaluateDrawExactness(analysis, bits, -1.0,
                                                        estimates.data())) {
        continue;
      }
      ++exact;
      const float a = xe::memory::Reinterpret<float>(bits[0]);
      const float b = xe::memory::Reinterpret<float>(bits[1]);
      const float result = op == Op::kAdd ? a + b : a * b;
      // A product of two floats is exact in double.
      rounded += op == Op::kAdd
                     ? double(result) - a != b || double(result) - b != a
                     : double(result) != double(a) * double(b);
    }
  }
  CHECK(rounded == 0);
  CHECK(exact > 100000);
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
