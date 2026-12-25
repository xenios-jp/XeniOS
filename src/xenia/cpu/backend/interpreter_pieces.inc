/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Compiles one part of the pieces. Each interpreter_pieces_*.cc sets
// XE_PIECE_PART and includes this, so that a build can compile them in
// parallel.

#include <atomic>

#include "xenia/base/clock.h"
#include "xenia/cpu/backend/interpreter_pieces.h"
#include "xenia/cpu/backend/interpreter_streams.h"
#include "xenia/cpu/ppc/ppc_estimates.h"

namespace xe::cpu::backend::pieces {
// Results have to match the console's bit for bit.
#pragma clang fp contract(off)
#include "xenia/cpu/backend/interpreter_definitions.inc"
#include "xenia/cpu/backend/interpreter_vector_definitions.inc"

#ifdef XE_PIECE_PART
using enum PPCOpcode;
// Short names for interpreter_piece_list.inc.
constexpr uint32_t kTrue = kIfSet | kIgnoreCounter;
constexpr uint32_t kFalse = kIgnoreCounter;
enum CrBit : uint32_t { kLt, kGt, kEq, kSo };
constexpr uint32_t Cr(uint32_t distance, CrBit bit) {
  return distance << kCrDistance | bit << kCrBit;
}

template <>
std::span<const Known> Part<XE_PIECE_PART>() {
  static constexpr Known kPieces[] = {
#define P(...)                                                        \
  {&Sequence<__VA_ARGS__>::run, Sequence<__VA_ARGS__>::kInstructions, \
   Sequence<__VA_ARGS__>::kCount},
#include "xenia/cpu/backend/interpreter_piece_list.inc"
#undef P
  };
  static_assert(XE_PIECE_PART == kParts - 1 ||
                std::size(kPieces) == kPiecesPerPart);
  return kPieces;
}
#endif  // XE_PIECE_PART
}  // namespace xe::cpu::backend::pieces
