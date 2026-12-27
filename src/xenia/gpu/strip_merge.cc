/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/strip_merge.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "xenia/base/bit_range.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"
#include "xenia/base/xxhash.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/texture_info.h"
#include "xenia/memory.h"

// TODO(xenios-jp): sessions that fail verification (Learning, strip_merge.h)
// run unmerged. Not handled: side-by-side tiles, visibility queries, and a
// carry that is exact only while consecutive frames are equal.
DEFINE_bool(strip_merge, true,
            "Draw a frame that the game renders in horizontal strips "
            "(predicated tiling) in one go, once every strip was seen to draw "
            "the same. This is faster. Turn it off if strips of the picture "
            "are wrong or flicker. Metal only.",
            "GPU");
DEFINE_bool(strip_merge_log, false,
            "Log what strip_merge makes of each frame rendered in strips.",
            "GPU.Debug");

namespace xe {
namespace gpu {

namespace {

uint32_t PayloadDwordCount(const RingBuffer::ReadRange& payload) {
  return uint32_t((payload.first_length + payload.second_length) /
                  sizeof(uint32_t));
}

uint32_t PayloadDword(const RingBuffer::ReadRange& payload, uint32_t index) {
  size_t offset = size_t(index) * sizeof(uint32_t);
  const uint8_t* source =
      offset < payload.first_length
          ? payload.first + offset
          : payload.second + (offset - payload.first_length);
  uint32_t value;
  std::memcpy(&value, source, sizeof(value));
  return xe::byte_swap(value);
}

uint64_t HashPayload(const RingBuffer::ReadRange& payload, uint64_t seed) {
  uint64_t hash =
      XXH3_64bits_withSeed(payload.first, payload.first_length, seed);
  if (payload.second_length) {
    hash = XXH3_64bits_withSeed(payload.second, payload.second_length, hash);
  }
  return hash;
}

enum class PacketPolicy {
  // No rendering state: handshakes, events, memory writes, indirect buffers,
  // the bin select and mask (patched by the guest between strips).
  kIgnore,
  // Rendering state or a draw: hashed (shared) or recorded (strip-own).
  kRecord,
  // Results that would differ per strip: the session can't be merged.
  kViolation,
};

PacketPolicy GetPacketPolicy(uint32_t opcode) {
  switch (opcode) {
    case xenos::PM4_SET_CONSTANT:
    case xenos::PM4_SET_CONSTANT2:
    case xenos::PM4_SET_SHADER_CONSTANTS:
    case xenos::PM4_LOAD_ALU_CONSTANT:
    case xenos::PM4_LOAD_CONSTANT_CONTEXT:
    case xenos::PM4_IM_LOAD:
    case xenos::PM4_IM_LOAD_IMMEDIATE:
    case xenos::PM4_REG_RMW:
    case xenos::PM4_CONTEXT_UPDATE:
    case xenos::PM4_INVALIDATE_STATE:
    case xenos::PM4_DRAW_INDX:
    case xenos::PM4_DRAW_INDX_2:
    case xenos::PM4_EVENT_WRITE_ZPD:
      return PacketPolicy::kRecord;
    case xenos::PM4_VIZ_QUERY:
      // With visibility tests disabled this only sets the event initiator.
      // Still compare the packet across strips. Keep rejecting conditional
      // draws and queries that actually count samples.
      return cvars::occlusion_query_viz ? PacketPolicy::kViolation
                                        : PacketPolicy::kRecord;
    case xenos::PM4_DRAW_INDX_BIN:
    case xenos::PM4_DRAW_INDX_2_BIN:
      return PacketPolicy::kViolation;
    default:
      return PacketPolicy::kIgnore;
  }
}

// Whether values[k] == values[0] + k * slope for every k, with the slope from
// the first two.
bool IsLinear(const int32_t* values, uint32_t count, int32_t& slope_out) {
  slope_out = values[1] - values[0];
  for (uint32_t k = 2; k < count; ++k) {
    if (values[k] != values[0] + int32_t(k) * slope_out) {
      return false;
    }
  }
  return true;
}

int32_t WindowOffsetX(uint32_t value) { return int32_t(value << 17) >> 17; }
int32_t WindowOffsetY(uint32_t value) { return int32_t(value << 1) >> 17; }

bool IsFloatConstant(uint32_t reg) {
  return reg >= XE_GPU_REG_SHADER_CONSTANT_000_X &&
         reg < XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0;
}

// The first register of a SET_CONSTANT or LOAD_ALU_CONSTANT constant type.
bool ConstantTypeBase(uint32_t type, uint32_t index, uint32_t& base_out) {
  switch (type) {
    case 0:  // ALU
      base_out = XE_GPU_REG_SHADER_CONSTANT_000_X + index;
      return true;
    case 1:  // Fetch
      base_out = XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + index;
      return true;
    case 2:  // Bool
      base_out = XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031 + index;
      return true;
    case 3:  // Loop
      base_out = XE_GPU_REG_SHADER_CONSTANT_LOOP_00 + index;
      return true;
    case 4:  // Registers
      base_out = 0x2000 + index;
      return true;
    default:
      return false;
  }
}

}  // namespace

uint32_t StripMerge::RegisterWrites::value(uint32_t index) const {
  return memory ? xe::load_and_swap<uint32_t>(memory + index)
                : PayloadDword(*payload, payload_first + index);
}

const StripMerge::OwnLatest* StripMerge::Strip::FindOwn(uint32_t reg) const {
  const auto own = std::lower_bound(
      own_shadow.cbegin(), own_shadow.cend(), reg,
      [](const OwnLatest& latest, uint32_t reg) { return latest.reg < reg; });
  return own != own_shadow.cend() && own->reg == reg ? &*own : nullptr;
}

void StripMerge::Strip::Clear() {
  bits = 0;
  records.clear();
  own_resolves.clear();
  steps.clear();
  own_values.clear();
  own_draw_vertices.clear();
  own_shadow.clear();
  std::fill(std::begin(floats_written), std::end(floats_written), 0);
  query_addresses.clear();
  draws = 0;
  recovered_resolves = 0;
  own_draws = 0;
}

void StripMerge::OnBinSelect(uint64_t bin_select, bool tracing) {
  if (session_open_) {
    if (bin_select == current_select_) {
      return;
    }
    uint64_t strip_bits = bin_select & kStripBitsMask;
    if (!((bin_select ^ current_select_) & (kStripBitsMask | kFirstTileBit))) {
      // The same strip, other bits above the strips selected. Packets
      // predicated on those bits are compared between the strips where they
      // run (CompareStrip).
      current_select_ = bin_select;
      return;
    }
    if (!(bin_select & kFirstTileBit) && strip_bits &&
        !(strip_bits & strip_bits_union_)) {
      if (strip_count_ < kMaxStrips) {
        EndStrip();
        BeginStrip(bin_select);
        return;
      }
      Fail("more strips than can be merged");
    }
    EndSession();
  }
  if (!cvars::strip_merge || !backend_ || tracing) {
    return;
  }
  uint64_t strip_bits = bin_select & kStripBitsMask;
  if ((bin_select & kFirstTileBit) && strip_bits &&
      strip_bits != kStripBitsMask) {
    BeginSession(bin_select);
  }
}

void StripMerge::BeginSession(uint64_t bin_select) {
  ++sessions_;
  session_open_ = true;
  recording_ = true;
  dormant_ = false;
  mode_ = Mode::kLearn;
  strip_index_ = 0;
  strip_count_ = 0;
  strip_bits_union_ = 0;
  failed_ = false;
  merged_resolves_ = 0;
  merged_draws_ = 0;
  failure_reason_.clear();
  failure_strip_ = 0;
  frame_space_ = false;
  window_extended_ = false;
  std::fill(std::begin(strip_windows_set_), std::end(strip_windows_set_), 0);
  merge_planned_ = false;
  banded_bases_.clear();
  slot_ = frame_sessions_;
  if (frame_sessions_ + 1 < kSessionSlots) {
    ++frame_sessions_;
  }
  session_order_ = frame_session_order_++;
  SessionSlot& slot = slots_[slot_];
  // Another session of the frame has the carry (425307D5): this one can't
  // merge, whatever it learns, until that one lets go of it.
  const bool blocked = carry_session_order_ != kNoCarry &&
                       carry_session_order_ != session_order_ &&
                       unused_swaps_ < kLayoutUnusedSwaps;
  // Past the last slot, that may be the one the two share: it's the other's.
  leaves_slot_ =
      blocked && slot_ == std::min(carry_session_order_, kSessionSlots - 1);
  if (slot.dormant_sessions || blocked ||
      cooldown_sessions_ >= kCooldownRecordedSessions) {
    // Its last learning sessions all failed, it is blocked, or merging is
    // paused for longer than it takes to learn: only where it ends is tracked
    // (and whether it draws), no packet is recorded.
    if (!leaves_slot_ &&
        (blocked || cooldown_sessions_ >= kCooldownRecordedSessions)) {
      // The sessions in a row it had verified end here.
      slot.verified_sessions = 0;
    }
    recording_ = false;
    dormant_ = true;
    BeginStrip(bin_select);
    return;
  }
  if (unused_swaps_ >= kLayoutUnusedSwaps) {
    // The passes the layout was for are gone (another scene), it no longer
    // keeps those of other strips from merging.
    if (carry_session_order_ != kNoCarry) {
      backend_->StripMergeDropCarry();
      carry_session_order_ = kNoCarry;
    }
    layout_ = Layout();
    // Nor do their constants count, or those of passes that never merged. The
    // sessions until the next time note those of the passes there are now.
    own_float_constants_.clear();
    unused_swaps_ = 0;
  }
  candidate_ = slot.candidate;
  merged_since_learning_ = slot.merged_since_learning;
  previous_strip_bits_union_ = slot.previous_strip_bits_union;
  uint64_t strip_bits = bin_select & kStripBitsMask;
  // What merging needs but the verified sessions and the carry.
  bool mergeable = candidate_.IsValid() &&
                   candidate_.strip_bits[0] == strip_bits &&
                   (!layout_.IsValid() || layout_ == candidate_) &&
                   (carry_session_order_ == kNoCarry ||
                    carry_session_order_ == session_order_);
  bool may_merge = mergeable && !cooldown_sessions_ &&
                   slot.verified_sessions >= kLearnSessions;
  if (may_merge && merged_since_learning_ >= kRelearnInterval) {
    // Verify the game still draws the strips the same way.
    may_merge = false;
    merged_since_learning_ = 0;
    // The sessions since the last failure went well: shorter pauses again.
    if (later_strip_failures_) {
      --later_strip_failures_;
    }
    first_strip_failures_ = 0;
    // Those whose merges failed come closer to another try.
    for (SessionSlot& other : slots_) {
      other.sits_out -= other.sits_out != 0;
    }
  }
  // The later bands start from the carry: without one (the first merged
  // session, or after a recovery) they would start with what the first strip
  // starts with, which isn't what the strip before leaves.
  if (may_merge && carry_session_order_ != session_order_) {
    may_merge = false;
  }
  // An unmerged session after which this pass may merge leaves the carry, and
  // so keeps the other passes from merging: not while a larger one still may.
  const bool gives_way = !may_merge && HasLargerCandidate();
  if (gives_way && carry_session_order_ == session_order_) {
    // Nor does it keep the one it left before, which would only get older.
    backend_->StripMergeDropCarry();
    carry_session_order_ = kNoCarry;
  }
  seed_planned_ = !may_merge && mergeable && cooldown_sessions_ <= 1 &&
                  slot.verified_sessions + 1 >= kLearnSessions && !gives_way;
  seeding_ = false;
  // Merging begins at the first strip's first draw (BeforeDraw).
  merge_planned_ = may_merge;
  std::fill(std::begin(read_pages_), std::end(read_pages_), 0);
  std::fill(std::begin(read_fetches_), std::end(read_fetches_),
            xenos::xe_gpu_texture_fetch_t());
  BeginStrip(bin_select);
}

bool StripMerge::HasLargerCandidate() const {
  const SessionSlot& slot = slots_[slot_];
  const uint32_t later_draws = slot.sits_out ? 0 : slot.later_draws;
  return std::any_of(
      std::cbegin(slots_), std::cend(slots_), [&](const SessionSlot& other) {
        return other.later_draws > later_draws && !other.sits_out &&
               other.candidate.IsValid() && !other.dormant_sessions &&
               swaps_ - other.last_swap < kLayoutUnusedSwaps;
      });
}

void StripMerge::NoteFailedMerge() {
  SessionSlot& slot = slots_[slot_];
  if (++slot.failed_merges >= kFailedMerges) {
    slot.sits_out = uint32_t(1) << std::min(slot.failed_merges - kFailedMerges,
                                            kMaxSitsOutShift);
  }
}

bool StripMerge::IsSessionEmpty() const {
  return std::none_of(strips_, strips_ + strip_count_,
                      [](const Strip& strip) { return strip.draws != 0; });
}

void StripMerge::BeginStrip(uint64_t bin_select) {
  Strip& strip = strips_[strip_count_];
  strip.Clear();
  strip.bits = bin_select & kStripBitsMask;
  strip_index_ = strip_count_++;
  strip_bits_union_ |= strip.bits;
  current_select_ = bin_select;
  current_packet_own_ = false;
  resolve_own_ = false;
}

void StripMerge::EndStrip() {
  current_packet_own_ = false;
  resolve_own_ = false;
  first_strip_draw_ = false;
  // A first strip without draws: the session runs unmerged.
  merge_planned_ = false;
  if (seed_planned_ && mode_ == Mode::kLearn) {
    // What the strip leaves is what the next one starts with: the carry of
    // the session after this one.
    if (strip_index_ == 0) {
      seeding_ = !failed_ && strips_[0].draws != 0;
    }
    if (seeding_ && strip_index_ + 1 < candidate_.strip_count) {
      seeding_ =
          !failed_ && backend_->StripMergeSeedCarry(candidate_, strip_index_);
      if (!seeding_) {
        carry_session_order_ = kNoCarry;
        if (!failed_) {
          XELOGW(
              "Strip merge: what strip {} leaves can't be kept for the next "
              "frame, not merging",
              strip_index_);
          NoteFailedMerge();
        }
      }
    }
  }
  if (strip_index_ != 0) {
    return;
  }
  RestoreWindowScissor();
  if (mode_ == Mode::kMerged) {
    backend_->StripMergeFinishResolves();
  }
  UndoFailedResolves();
  // The merge held to the first strip's end, or nothing is left to undo.
  overwritten_memory_.clear();
  if (mode_ == Mode::kMerged && failed_) {
    // The later strips run normally from the first strip's band, which is what
    // the first strip leaves in EDRAM.
    backend_->StripMergeEnd(0, false, 0);
    carry_session_order_ = kNoCarry;
    mode_ = Mode::kRecovered;
  }
}

void StripMerge::OnSwap() {
  // An unrecorded session's swap packet went past the PM4 hooks.
  if (session_open_ && !recording_) {
    EndSession();
  }
  frame_sessions_ = 0;
  frame_session_order_ = 0;
  ++swaps_;
  if (unused_swaps_ < kLayoutUnusedSwaps) {
    ++unused_swaps_;
  }
}

void StripMerge::EndSession() {
  if (!session_open_) {
    return;
  }
  const char* outcome = dormant_ ? "dormant" : EndRecordedSession();
  if (cvars::strip_merge_log) {
    XELOGI(
        "Strip merge: session {} {} strips {} band {} draws {} records {} "
        "saved {}{}",
        sessions_, outcome, strip_count_, layout().band_rows, strips_[0].draws,
        strips_[0].records.size(), mode_ == Mode::kLearn ? 0 : saved_bytes_,
        failure_reason_.empty()
            ? std::string()
            : fmt::format(": {} (strip {})", failure_reason_, failure_strip_));
  }
  if (cooldown_sessions_) {
    --cooldown_sessions_;
  }
  if (mode_ == Mode::kLearn && IsSessionEmpty()) {
    // It doesn't take the slot.
    frame_sessions_ = slot_;
    frame_session_order_ = session_order_;
  } else if (!leaves_slot_) {
    SessionSlot& slot = slots_[slot_];
    if (strip_count_ >= 2) {
      slot.previous_strip_bits_union = strip_bits_union_;
    }
    if (dormant_ && slot.dormant_sessions) {
      --slot.dormant_sessions;
    }
    // Not the first strip's draws: some may be its alone, which only a verified
    // session leaves out.
    slot.later_draws = 0;
    for (uint32_t k = 1; k < strip_count_; ++k) {
      slot.later_draws += strips_[k].draws;
    }
    slot.last_swap = swaps_;
  }
  session_open_ = false;
  recording_ = false;
  dormant_ = false;
  mode_ = Mode::kLearn;
  current_select_ = 0;
  current_packet_own_ = false;
  resolve_own_ = false;
}

const char* StripMerge::EndRecordedSession() {
  EndStrip();
  Layout derived;
  // The first strip's draws the later strips don't do: found while learning,
  // the verified ones when merged.
  std::vector<uint32_t> first_strip_draws;
  if (mode_ == Mode::kMerged) {
    first_strip_draws = layout_.first_strip_draws;
  }
  bool verified = !failed_ && CheckMasks() &&
                  DropFirstStripDraws(first_strip_draws) &&
                  DeriveLayout(derived, mode_ == Mode::kLearn);
  if (verified) {
    derived.first_strip_draws = first_strip_draws;
  }
  for (uint32_t k = 1; verified && k < strip_count_; ++k) {
    verified = CompareStrip(k, derived);
  }
  const bool empty = mode_ == Mode::kLearn && IsSessionEmpty();
  // Verified: the strips fit the layout the draws were checked against.
  const bool matched = verified && derived == candidate_;
  const bool draws_checked = candidate_.IsValid();
  SessionSlot& slot = slots_[slot_];
  const char* outcome;
  if (empty) {
    // Nothing to learn from, and nothing that could differ.
    outcome = "empty";
  } else if (mode_ == Mode::kMerged) {
    // Below the frame, the last band's rows are what the strip before left. A
    // strip more than the layout has (which fails below) has no band.
    backend_->StripMergeEnd(
        std::min(strip_count_, layout_.strip_count) - 1, true,
        layout_.last_band_clipped()
            ? layout_.last_band_rows() / layout_.tile_height()
            : 0);
    carry_session_order_ = session_order_;
    unused_swaps_ = 0;
    if (!verified || derived != layout_) {
      if (!failed_) {
        failed_ = true;
        failure_reason_ = "the strips differ from the verified layout";
        failure_strip_ = strip_count_ - 1;
      }
      XELOGW(
          "Strip merge: {} (strip {}) in a merged session, the frame may be "
          "wrong; merging paused",
          failure_reason_, failure_strip_);
      cooldown_sessions_ = (kCooldownSessions << later_strip_failures_) + 1;
      later_strip_failures_ =
          std::min(later_strip_failures_ + 1, kMaxLaterStripCooldownShift);
      slot.verified_sessions = 0;
      NoteFailedMerge();
      outcome = "merged, failed";
    } else {
      slot.failed_merges = 0;
      slot.sits_out = 0;
      outcome = "merged";
    }
  } else if (mode_ == Mode::kRecovered) {
    NoteFailedMerge();
    // The frame is right. No pause if it sits out and another pass can merge.
    const bool pause = !slot.sits_out || !HasLargerCandidate();
    XELOGD("Strip merge: {} in the merged first strip, recovered{}",
           failure_reason_, pause ? "; merging paused" : "");
    if (pause) {
      cooldown_sessions_ = (kCooldownSessions << first_strip_failures_) + 1;
      first_strip_failures_ =
          std::min(first_strip_failures_ + 1, kMaxFirstStripCooldownShift);
    }
    slot.verified_sessions = 0;
    outcome = "recovered";
  } else {
    if (matched) {
      ++slot.verified_sessions;
      outcome = "verified";
    } else {
      slot.verified_sessions = 0;
      outcome = verified ? "candidate" : "not mergeable";
    }
    candidate_ = verified ? derived : Layout();
  }
  if (seed_planned_ && mode_ == Mode::kLearn && !empty) {
    // The carry is this session's if it leaves the pass mergeable.
    if (seeding_ && matched) {
      carry_session_order_ = session_order_;
      unused_swaps_ = 0;
    } else if (carry_session_order_ == kNoCarry ||
               carry_session_order_ == session_order_) {
      backend_->StripMergeDropCarry();
      carry_session_order_ = kNoCarry;
    }
  }
  seed_planned_ = false;
  seeding_ = false;
  if (empty) {
    return outcome;
  }
  slot.candidate = candidate_;
  slot.merged_since_learning = merged_since_learning_;
  // Dormancy: a pass that never merges costs the recording and hashing of every
  // packet and draw in every session.
  if (mode_ == Mode::kMerged ? !failed_ : mode_ == Mode::kLearn && matched) {
    slot.failed_sessions = 0;
    slot.dormant_length = 0;
  } else if (!(mode_ == Mode::kLearn && verified && !draws_checked) &&
             ++slot.failed_sessions >= kDormantAfterSessions) {
    slot.dormant_length =
        std::min(slot.dormant_length ? slot.dormant_length * 2 : uint32_t(16),
                 kDormantMaxSessions);
    slot.dormant_sessions = slot.dormant_length;
    // One more failing relearn after it doubles the run.
    slot.failed_sessions = kDormantAfterSessions - 1;
    XELOGI(
        "Strip merge: tiling session {} of the frame failed {} times in a row "
        "({}), {} sessions unrecorded",
        session_order_, kDormantAfterSessions,
        failure_reason_.empty() ? "another layout each time"
                                : failure_reason_.c_str(),
        slot.dormant_sessions);
  }
  return outcome;
}

bool StripMerge::DeriveLayout(Layout& layout_out, bool check_resolves) {
  if (strip_count_ < 2) {
    return Fail("a single strip");
  }
  unread_own_constants_.clear();
  Strip& first = strips_[0];
  int32_t band_rows = 0;
  // Draw by draw, by what each sees of its strip's own writes: their order may
  // differ, as D3D sets every strip's destination before each one's resolve
  // (575207D7).
  const size_t draw_count = first.steps.size();
  for (uint32_t k = 1; k < strip_count_; ++k) {
    const Strip& strip = strips_[k];
    if (strip.steps.size() != draw_count) {
      // D3D can draw into the first tile alone (425307D5 clears it), which
      // merging would draw into every band.
      return Fail(strip.steps.size() < draw_count &&
                          draw_count - strip.steps.size() ==
                              first.own_draws - strip.own_draws
                      ? "a strip-own draw only the first strip does"
                      : "strips with different draw counts",
                  k);
    }
    if (!std::equal(
            strip.steps.cbegin(), strip.steps.cend(), first.steps.cbegin(),
            [](const Step& a, const Step& b) { return a.kind == b.kind; })) {
      return Fail("strip-own draws differ between strips", k);
    }
  }
  for (uint32_t k = 1; k < strip_count_; ++k) {
    const Strip& strip = strips_[k];
    // Every strip counts its samples into its own slot (5553083B), the merged
    // first strip all of them into its: the same once the game adds them up.
    const std::vector<uint32_t>& slots = strip.query_addresses;
    bool query_slots = slots.size() == first.query_addresses.size();
    for (uint32_t j = 0; query_slots && j < k; ++j) {
      const std::vector<uint32_t>& others = strips_[j].query_addresses;
      query_slots =
          std::find_first_of(slots.cbegin(), slots.cend(), others.cbegin(),
                             others.cend()) == slots.cend();
    }
    if (!query_slots) {
      return Fail("an occlusion query without a slot per strip", k);
    }
  }
  if (!draw_count) {
    return Fail("no strip window");
  }
  // The last step whose own values were compared.
  const Step* checked = nullptr;
  size_t checked_index = 0;
  for (size_t d = 0; d < draw_count; ++d) {
    Step& step = first.steps[d];
    if (step.kind & kDrawKindNoOutput) {
      continue;
    }
    // Which values matter depends on the kind of the draw and the constants it
    // reads.
    bool same = checked && step.kind == checked->kind &&
                step.vertex_shader == checked->vertex_shader &&
                step.pixel_shader == checked->pixel_shader;
    for (uint32_t k = 0; same && k < strip_count_; ++k) {
      const std::vector<Step>& steps = strips_[k].steps;
      same = steps[d].own_begin == steps[checked_index].own_begin &&
             steps[d].own_end == steps[checked_index].own_end;
    }
    if (same) {
      step.window_bits |= checked->window_bits &
                          (kDrawWindowOffsetDiffers | kDrawWindowDiffers);
      continue;
    }
    checked = &step;
    checked_index = d;
    const OwnValue* own[kMaxStrips];
    const uint32_t own_count = step.own_end - step.own_begin;
    for (uint32_t k = 0; k < strip_count_; ++k) {
      const Step& other = strips_[k].steps[d];
      own[k] = strips_[k].own_values.data() + other.own_begin;
      if (!std::equal(own[0], own[0] + own_count, own[k],
                      own[k] + (other.own_end - other.own_begin),
                      [](const OwnValue& a, const OwnValue& b) {
                        return a.reg == b.reg;
                      })) {
        return Fail(
            "a draw sees strip-own values of other registers between strips",
            k);
      }
    }
    for (uint32_t i = 0; i < own_count; ++i) {
      const uint32_t reg = own[0][i].reg;
      uint32_t values[kMaxStrips];
      bool differ = false;
      for (uint32_t k = 0; k < strip_count_; ++k) {
        values[k] = own[k][i].value;
        differ |= values[k] != values[0];
      }
      if (!differ) {
        continue;
      }
      if (reg == XE_GPU_REG_PA_SC_WINDOW_OFFSET) {
        step.window_bits |= kDrawWindowOffsetDiffers | kDrawWindowDiffers;
      } else if (reg == XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL ||
                 reg == XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR) {
        step.window_bits |= kDrawWindowDiffers;
      } else if (IsFloatConstant(reg) && !step.ReadsFloat(reg) &&
                 first.FindOwn(reg)->read) {
        // One that no draw reads is noted (Layout::unread_own_constants).
        continue;
      }
      if (!CheckOwnValues(reg, values, step.kind, band_rows)) {
        return false;
      }
    }
  }
  // The frame's window is the largest that the strips' windows make together
  // at a draw: a pass may also draw into smaller surfaces at the strip
  // surface's tiles, or scissor its draws in the strips.
  auto get_windows = [&](size_t d, WindowScissor* windows_out) {
    bool differ = false;
    for (uint32_t k = 0; k < strip_count_; ++k) {
      windows_out[k] = strips_[k].steps[d].window;
      differ |= windows_out[k] != windows_out[0];
    }
    return differ;
  };
  WindowScissor windows[kMaxStrips];
  uint32_t window_br_first = 0;
  uint32_t frame_rows = 0;
  uint32_t frame_area = 0;
  for (size_t d = 0; d < draw_count; ++d) {
    if ((first.steps[d].kind & kDrawKindNoOutput) || !get_windows(d, windows) ||
        !AreStripWindows(windows, strip_count_)) {
      continue;
    }
    uint32_t rows = windows[strip_count_ - 1].br >> 16;
    uint32_t area = rows * (windows[0].br & 0x3FFF);
    if (area > frame_area) {
      frame_area = area;
      window_br_first = windows[0].br;
      frame_rows = rows;
    }
  }
  if (!frame_area) {
    return Fail("no strip window");
  }
  if (band_rows && uint32_t(band_rows) != window_br_first >> 16) {
    return Fail("the window scissor isn't the strip's rows");
  }
  band_rows = int32_t(window_br_first >> 16);
  // Merged, a draw goes once into the frame (IsFrameSpace) or into every band
  // as the first strip draws it, which is right only if the strips' windows
  // differ for exactly the former, moving vertices and scissor alike.
  for (size_t d = 0; d < draw_count; ++d) {
    const Step& step = first.steps[d];
    const uint8_t kind = step.kind;
    if (kind & kDrawKindNoOutput) {
      continue;
    }
    // The window the draw has merged, and whether it had it.
    WindowScissor merged_window;
    bool windows_differ = get_windows(d, windows);
    if (!windows_differ) {
      merged_window = windows[0];
    } else if (AreStripWindows(windows, strip_count_) &&
               windows[0].br == window_br_first &&
               windows[strip_count_ - 1].br >> 16 == frame_rows) {
      merged_window = {windows[0].tl,
                       (window_br_first & 0x3FFF) | (frame_rows << 16)};
    } else if (kind) {
      // Only draws in every strip are merged in what their windows make.
      return Fail("the window scissor isn't the strip's rows");
    } else if (!CombineWindows(windows, strip_count_, uint32_t(band_rows),
                               merged_window)) {
      return Fail("a draw's windows in the strips aren't one of the frame's");
    }
    if (kind & kDrawKindResolve) {
      continue;
    }
    if (candidate_.IsValid() && step.merged_window != merged_window) {
      return Fail("a draw merged in another window than the strips'");
    }
    const uint8_t window = step.window_bits;
    if (!(window & kDrawWindowBanded)) {
      // On another surface, it's every strip's draw only if the window offset
      // moves neither its vertices nor its window (see GetDepthClearRetarget).
      if ((kind & kDrawKindOwn) && !windows_differ &&
          (window & kDrawWindowOffsetDiffers) &&
          ((window & kDrawWindowVertexOffset) ||
           !(window & kDrawWindowScissorOffsetDisabled))) {
        return Fail(
            "a strip-own draw on another surface the window offset moves");
      }
      continue;
    }
    if (!windows_differ && windows[0].IsEmpty()) {
      // Draws nothing in any strip, wherever it's drawn.
      continue;
    }
    // Sessions without a layout to check against don't know the frame's
    // window yet.
    if (candidate_.IsValid() &&
        step.frame_space != bool(window & kDrawWindowDiffers)) {
      if (cvars::strip_merge_log) {
        XELOGI(
            "Strip merge: draw {} {} the first strip's window, the strips' "
            "windows {}",
            d, step.frame_space ? "has" : "doesn't have",
            (window & kDrawWindowDiffers) ? "differ" : "are the same");
      }
      return Fail(
          step.frame_space
              ? "a draw in the first strip's window that every strip draws "
                "alike"
              : "a draw outside the first strip's window that the strips' "
                "windows move");
    }
    if ((window & kDrawWindowOffsetDiffers) &&
        (!(window & kDrawWindowVertexOffset) ||
         (window & kDrawWindowScissorOffsetDisabled))) {
      return Fail("a frame-space draw the strip's window offset doesn't move");
    }
  }
  // The last strip's window: its band, or clipped to the frame.
  if (frame_rows <= (strip_count_ - 1) * uint32_t(band_rows) ||
      frame_rows > strip_count_ * uint32_t(band_rows)) {
    return Fail("the last strip's window isn't in its band");
  }
  // Merged sessions skip the later strips' resolves: the surface and what is
  // resolved are the verified ones.
  layout_out = check_resolves ? Layout() : layout_;
  layout_out.strip_count = strip_count_;
  layout_out.band_rows = uint32_t(band_rows);
  layout_out.frame_rows = frame_rows;
  layout_out.window_br_first = window_br_first;
  for (uint32_t k = 0; k < strip_count_; ++k) {
    layout_out.strip_bits[k] = strips_[k].bits;
  }
  if (!check_resolves) {
    return true;
  }
  std::sort(unread_own_constants_.begin(), unread_own_constants_.end());
  layout_out.unread_own_constants = unread_own_constants_;
  if (first.own_resolves.empty()) {
    return Fail("no strip-own resolve");
  }
  size_t shared_resolves = size_t(std::count_if(
      first.own_resolves.cbegin(), first.own_resolves.cend(),
      [](const ResolveRecord& resolve) { return !resolve.first_strip_only; }));
  for (uint32_t k = 1; k < strip_count_; ++k) {
    if (strips_[k].own_resolves.size() != shared_resolves) {
      return Fail("strip-own resolves differ between strips", k);
    }
  }
  // The destination rows of the strips must follow each other, which also
  // needs whole 32-row texture tiles per strip.
  if (band_rows % 32) {
    return Fail("strips not a multiple of 32 rows");
  }
  // Among the later strips' resolves, that of the first strip's.
  size_t other_index = 0;
  for (size_t j = 0; j < first.own_resolves.size(); ++j) {
    const ResolveRecord& record = first.own_resolves[j];
    const draw_util::ResolveInfo& resolve = record.info;
    const draw_util::ResolveEdramInfo& edram_info = record.edram_info();
    const uint32_t strips = record.first_strip_only ? 1 : strip_count_;
    const size_t other_j = other_index;
    other_index += !record.first_strip_only;
    auto get_resolve = [&](uint32_t k) -> const ResolveRecord& {
      return k ? strips_[k].own_resolves[other_j] : record;
    };
    if (j == 0) {
      layout_out.pitch_tiles_at_32bpp = edram_info.pitch_tiles;
      layout_out.msaa_samples = edram_info.msaa_samples;
    }
    // Draws may stay short of it (CheckBandFitsEdram), the resolve reads it.
    if (edram_info.base_tiles +
            edram_info.pitch_tiles *
                (uint32_t(band_rows) / layout_out.tile_height()) >
        edram_tile_count_) {
      return Fail("a strip-own resolve running past the EDRAM");
    }
    // Else the height matters to nothing: D3D gives the rows left below the
    // strip (Halo 3, 434307D2) or the texture's (575207D7).
    if (resolve.copy_dest_info.copy_dest_array) {
      return Fail("a strip-own resolve to a 3D texture");
    }
    // D3D clears the next tile's EDRAM with each tile's resolve, in all strips
    // (545407F2) or all but the last (425307D5): the first strips_clearing ones
    // have to clear alike, the others not at all.
    const uint32_t clear_bits =
        resolve.rb_copy_control.value & kResolveClearBits;
    uint32_t strips_clearing = 0;
    for (uint32_t k = 0; k < strips; ++k) {
      const draw_util::ResolveInfo& other = get_resolve(k).info;
      const uint32_t bits = other.rb_copy_control.value & kResolveClearBits;
      if (bits && bits == clear_bits && strips_clearing == k) {
        if ((resolve.IsClearingColor() &&
             (other.rb_color_clear != resolve.rb_color_clear ||
              other.rb_color_clear_lo != resolve.rb_color_clear_lo)) ||
            (resolve.IsClearingDepth() &&
             other.rb_depth_clear != resolve.rb_depth_clear)) {
          return Fail("strip-own resolves that clear with other values", k);
        }
        ++strips_clearing;
      } else if (bits) {
        return Fail(
            "strip-own resolves that clear in other strips than the first "
            "few",
            k);
      }
    }
    draw_util::ResolveCopyDestCoordinateInfo dest =
        resolve.copy_dest_coordinate_info;
    if (edram_info.format_is_64bpp ||
        resolve.coordinate_info.edram_offset_y_div_8 || dest.offset_y_div_8 ||
        resolve.height_div_8 * 8 != uint32_t(band_rows) ||
        edram_info.pitch_tiles != layout_out.pitch_tiles_at_32bpp ||
        edram_info.msaa_samples != layout_out.msaa_samples) {
      return Fail("a strip-own resolve that isn't the strip's rows");
    }
    const uint32_t stride =
        uint32_t(band_rows) * (dest.pitch_aligned_div_32 << 5) *
        (FormatInfo::Get(
             xenos::TextureFormat(resolve.copy_dest_info.copy_dest_format))
             ->bits_per_pixel >>
         3);
    const uint32_t height = dest.height_aligned_div_32 << 5;
    for (uint32_t k = 1; k < strips; ++k) {
      const ResolveRecord& other_record = get_resolve(k);
      const draw_util::ResolveInfo& other = other_record.info;
      dest = other.copy_dest_coordinate_info;
      const uint32_t other_height = dest.height_aligned_div_32 << 5;
      // Compared but for the height, which may shrink by a strip in each.
      dest.height_aligned_div_32 =
          resolve.copy_dest_coordinate_info.height_aligned_div_32;
      // Every strip but the last resolves its whole band; the last one may
      // stop short of its band's bottom, where its window or the frame ends.
      bool rows_match = k + 1 < strip_count_
                            ? other.height_div_8 == resolve.height_div_8
                            : other.height_div_8 &&
                                  other.height_div_8 <= resolve.height_div_8;
      if (other_record.edram_info().packed != edram_info.packed ||
          other.coordinate_info.packed != resolve.coordinate_info.packed ||
          !rows_match ||
          other.copy_dest_info.value != resolve.copy_dest_info.value ||
          dest.packed != resolve.copy_dest_coordinate_info.packed ||
          ((other.rb_copy_control.value ^ resolve.rb_copy_control.value) &
           ~kResolveClearBits) ||
          other.copy_dest_base != resolve.copy_dest_base + k * stride ||
          (other_height != height &&
           other_height + k * uint32_t(band_rows) != height)) {
        return Fail("strip-own resolve destinations don't follow each other",
                    k);
      }
    }
    uint32_t resolve_bottom = (strips - 1) * uint32_t(band_rows) +
                              get_resolve(strips - 1).info.height_div_8 * 8;
    layout_out.resolves.push_back({resolve_bottom,
                                   strips_clearing == strip_count_
                                       ? resolve_bottom
                                       : strips_clearing * uint32_t(band_rows),
                                   record.copy_dest_pitch});
  }
  if (!layout_out.band_tile_rows() ||
      uint32_t(band_rows) % layout_out.tile_height()) {
    return Fail("strips not a whole number of EDRAM tile rows");
  }
  if (layout_out.last_band_clipped()) {
    // What the last strip's band has below the frame is the strip before's, by
    // EDRAM tile rows, which the last strip mustn't read or clear.
    if (layout_out.last_band_rows() % layout_out.tile_height()) {
      return Fail(
          "the last strip's rows not a whole number of EDRAM tile rows");
    }
    for (const Layout::OwnResolve& resolve : layout_out.resolves) {
      if (std::max(resolve.bottom, resolve.clear_bottom) > frame_rows) {
        return Fail("a strip-own resolve of the last strip past the frame");
      }
    }
  }
  return true;
}

bool StripMerge::CheckOwnValues(uint32_t reg, const uint32_t* values,
                                uint8_t kind, int32_t& band_rows) {
  const bool resolve = (kind & kDrawKindResolve) != 0;
  // Merged, it runs once, with the first strip's registers.
  const bool shared_resolve = resolve && !(kind & kDrawKindOwn);
  const bool constant = IsFloatConstant(reg);
  switch (reg) {
    case XE_GPU_REG_RB_SAMPLE_COUNT_ADDR:
      // Read by the query events, and compared at them (DeriveLayout).
      return true;
    case XE_GPU_REG_RB_HIZCONTROL:
      // Draws read the enable bit (HashDrawState). 4D5307D5 sets other hi-Z
      // bases per tile.
      if (resolve ||
          std::all_of(values, values + strip_count_, [values](uint32_t value) {
            return !((value ^ values[0]) & kHiZEnableBit);
          })) {
        return true;
      }
      break;
    case XE_GPU_REG_RB_COPY_DEST_BASE:
      // The strips' own resolves are compared with it in DeriveLayout.
      if (shared_resolve) {
        return Fail("a resolve in every strip has a strip-own destination");
      }
      return true;
    case XE_GPU_REG_PA_SC_WINDOW_OFFSET:
    case XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL:
    case XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR:
      if (shared_resolve) {
        return Fail("a resolve in every strip sees the strip's own window");
      }
      if (reg != XE_GPU_REG_PA_SC_WINDOW_OFFSET) {
        // The windows are checked as a whole, wherever they were written
        // (DeriveLayout).
        return true;
      }
      break;
    default:
      if (constant && resolve) {
        // Resolves run no shaders.
        return true;
      }
      break;
  }
  if (!constant && reg != XE_GPU_REG_PA_SC_WINDOW_OFFSET) {
    if (cvars::strip_merge_log) {
      XELOGI(
          "Strip merge: strip-own register {:04X} varies ({:08X}, {:08X}) "
          "at a {}",
          reg, values[0], values[1], resolve ? "resolve" : "draw");
    }
    return Fail("a strip-own write to a register merging can't vary");
  }
  // Moved by the strip's rows of the frame: the window offset, and a constant
  // that is the strip's frame row or its negation, so that the frame's pixels
  // the merged first strip draws get the value of every strip's.
  int32_t rows[kMaxStrips];
  bool moved = true;
  for (uint32_t k = 0; k < strip_count_; ++k) {
    if (constant) {
      float value;
      std::memcpy(&value, &values[k], sizeof(value));
      rows[k] = int32_t(value);
      moved &= float(rows[k]) == value;
      continue;
    }
    rows[k] = -WindowOffsetY(values[k]);
    if (WindowOffsetX(values[k]) != WindowOffsetX(values[0])) {
      // 4E4D07DC tiles 1280x720 as four 320-pixel columns, 4E4D07D1 as two of
      // 640.
      return Fail("tiles side by side (the window offset x varies)");
    }
  }
  int32_t slope;
  moved &= !rows[0] && IsLinear(rows, strip_count_, slope);
  if (moved) {
    slope = constant ? std::abs(slope) : slope;
    if (slope > 0 && (!band_rows || band_rows == slope)) {
      band_rows = slope;
      return true;
    }
  }
  if (!constant) {
    return Fail("the window offset isn't the strip's frame row");
  }
  // Whatever else it is, it doesn't matter if no draw reads it: D3D restores
  // the constants its own draws changed in each strip.
  for (uint32_t k = 0; k < strip_count_; ++k) {
    const OwnLatest* own = strips_[k].FindOwn(reg);
    if (own && own->read) {
      return Fail("a strip-own constant isn't the strip's frame row");
    }
  }
  if (std::find(unread_own_constants_.cbegin(), unread_own_constants_.cend(),
                reg) == unread_own_constants_.cend()) {
    unread_own_constants_.push_back(reg);
  }
  return true;
}

bool StripMerge::AreStripWindows(const WindowScissor* windows, uint32_t count) {
  // The columns and the window offset disable bit of TL.
  constexpr uint32_t kSameBits = 0x80003FFF;
  const uint32_t band_rows = windows[0].br >> 16;
  for (uint32_t k = 0; k < count; ++k) {
    const uint32_t band_top = k * band_rows;
    const uint32_t bottom = windows[k].br >> 16;
    if (((windows[k].tl ^ windows[0].tl) & kSameBits) ||
        ((windows[k].br ^ windows[0].br) & kSameBits) ||
        ((windows[k].tl >> 16) & 0x3FFF) > band_top) {
      return false;
    }
    if (k + 1 < count ? bottom != band_top + band_rows : bottom <= band_top) {
      return false;
    }
  }
  return true;
}

bool StripMerge::CombineWindows(const WindowScissor* windows, uint32_t count,
                                uint32_t band_rows, WindowScissor& window_out) {
  uint32_t left = 0, right = 0, top = 0, bottom = 0;
  // Strips the draw is outside of come only before and after those it's in.
  bool ended = false;
  for (uint32_t k = 0; k < count; ++k) {
    const uint32_t band_top = k * band_rows;
    const uint32_t strip_left = windows[k].tl & 0x3FFF;
    const uint32_t strip_right = windows[k].br & 0x3FFF;
    const uint32_t window_top = (windows[k].tl >> 16) & 0x3FFF;
    const uint32_t strip_bottom = (windows[k].br >> 16) & 0x3FFF;
    // D3D can leave the window's top above the strip's band, where the strip
    // has no rows.
    const uint32_t strip_top = std::max(window_top, band_top);
    if (strip_left >= strip_right || strip_top >= strip_bottom) {
      ended |= bottom != 0;
      continue;
    }
    if ((windows[k].tl >> 31) ||
        (k + 1 < count && strip_bottom > band_top + band_rows)) {
      return false;
    }
    if (!bottom) {
      left = strip_left;
      right = strip_right;
      top = strip_top;
    } else if (ended || strip_left != left || strip_right != right ||
               window_top > band_top || bottom != band_top) {
      return false;
    }
    bottom = strip_bottom;
  }
  window_out = {left | (top << 16), right | (bottom << 16)};
  return true;
}

void StripMerge::NoteStripWindows(const RegisterWrites& writes, uint64_t mask) {
  constexpr uint32_t kRegisters[] = {XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL,
                                     XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR};
  for (uint32_t i = 0; i < 2; ++i) {
    if (kRegisters[i] < writes.base ||
        kRegisters[i] - writes.base >= writes.count) {
      continue;
    }
    const uint32_t value = writes.value(kRegisters[i] - writes.base);
    for (uint32_t k = 0; k < candidate_.strip_count; ++k) {
      if (candidate_.strip_bits[k] & mask) {
        (i ? strip_windows_[k].br : strip_windows_[k].tl) = value;
        strip_windows_set_[k] |= uint8_t(1 << i);
      }
    }
  }
}

bool StripMerge::DropFirstStripDraws(std::vector<uint32_t>& own_draws) {
  Strip& first = strips_[0];
  const std::vector<Step>& second = strips_[1].steps;
  const bool learning = mode_ == Mode::kLearn;
  if (learning ? strip_count_ < 2 || first.steps.size() <= second.size()
               : own_draws.empty()) {
    return true;
  }
  // Among all the strip's draws.
  std::vector<uint32_t> draws;
  uint32_t own_draw = 0;
  size_t next = 0;
  for (size_t i = 0; i < first.steps.size(); ++i) {
    const Step& step = first.steps[i];
    const bool own = (step.kind & kDrawKindOwn) != 0;
    bool dropped;
    if (learning) {
      // One that isn't the second strip's next one must be the first strip's
      // own.
      dropped = next >= second.size() || step.kind != second[next].kind ||
                step.state != second[next].state;
      next += !dropped;
      if (dropped && !own) {
        // They differ: CompareStrip or DeriveLayout fails with the reason.
        own_draws.clear();
        return true;
      }
    } else {
      dropped = own && draws.size() < own_draws.size() &&
                own_draw == own_draws[draws.size()];
    }
    if (dropped) {
      draws.push_back(uint32_t(i));
      if (learning) {
        own_draws.push_back(own_draw);
      }
    }
    own_draw += own;
  }
  if (learning && next != second.size()) {
    own_draws.clear();
    return true;
  }
  if (draws.size() != own_draws.size()) {
    return Fail("strip-own draws differ between strips", 0);
  }
  for (size_t i = draws.size(); i--;) {
    first.steps.erase(first.steps.begin() + draws[i]);
  }
  first.own_draw_vertices.erase(
      std::remove_if(
          first.own_draw_vertices.begin(), first.own_draw_vertices.end(),
          [&draws](const Strip::OwnDrawVertices& v) {
            return std::binary_search(draws.cbegin(), draws.cend(), v.draw);
          }),
      first.own_draw_vertices.end());
  for (ResolveRecord& resolve : first.own_resolves) {
    resolve.first_strip_only =
        std::binary_search(draws.cbegin(), draws.cend(), resolve.draw);
  }
  first.draws -= std::min(first.draws, uint32_t(draws.size()));
  first.own_draws -= uint32_t(draws.size());
  return true;
}

bool StripMerge::CheckMasks() {
  // With a mask naming some strips, the game culled an object per strip
  // (4D530AA4). One naming part of a strip's bits runs in that strip alone
  // (4D5307D5).
  for (uint32_t k = 0; k < strip_count_; ++k) {
    for (const Record& record : strips_[k].records) {
      uint64_t mask = record.mask & strip_bits_union_;
      if (!mask || mask == strip_bits_union_) {
        continue;
      }
      bool one_strip = false;
      for (uint32_t i = 0; i < strip_count_ && !one_strip; ++i) {
        one_strip = !(mask & ~strips_[i].bits);
      }
      if (!one_strip) {
        return Fail(
            "bin masks naming some strips but not all (objects culled per "
            "strip)",
            k);
      }
    }
  }
  return true;
}

bool StripMerge::MatchClippedQuad(const Strip::OwnDrawVertices& first,
                                  const Strip::OwnDrawVertices& last,
                                  const Layout& layout) const {
  // The vertex shaders of the quad D3D clears a tile with, in its earlier and
  // its later versions. A vertex is 7 dwords: x, y, z, then the 4 components of
  // the color.
  constexpr uint64_t kD3DTilingClearVertexShaders[] = {0x0A6D1DD7767FDF27,
                                                       0x1E6883FCCDE1F688};
  constexpr uint32_t kStride = 7, kRow = 1;
  auto is_clear_shader = [&](uint64_t hash) {
    return std::find(std::begin(kD3DTilingClearVertexShaders),
                     std::end(kD3DTilingClearVertexShaders),
                     hash) != std::end(kD3DTilingClearVertexShaders);
  };
  if (!layout.IsValid() || !layout.last_band_clipped() ||
      first.vertex_shader_hash != last.vertex_shader_hash ||
      !is_clear_shader(first.vertex_shader_hash) || !first.rows_are_band_rows ||
      !last.rows_are_band_rows || first.words.empty() ||
      first.words.size() != last.words.size() || first.words.size() % kStride) {
    return false;
  }
  // From the band's top to its bottom, or the frame's: no sample is on an edge.
  // D3D may clear through another MSAA view of the surface (555308AE), whose
  // rows are the surface's in the ratio of their tile heights.
  if (first.tile_height != last.tile_height || first.row_top != last.row_top ||
      (layout.band_rows * first.tile_height) % layout.tile_height() ||
      (layout.last_band_rows() * first.tile_height) % layout.tile_height()) {
    return false;
  }
  const float top = first.row_top;
  const float first_bottom =
      float(layout.band_rows * first.tile_height / layout.tile_height()) + top;
  const float last_bottom = float(layout.last_band_rows() * first.tile_height /
                                  layout.tile_height()) +
                            top;
  bool bottom_seen = false;
  for (size_t i = 0; i < first.words.size(); ++i) {
    uint32_t a = first.words[i], b = last.words[i];
    uint32_t offset = uint32_t(i % kStride);
    if (offset == kRow) {
      float fa, fb;
      std::memcpy(&fa, &a, sizeof(float));
      std::memcpy(&fb, &b, sizeof(float));
      if (fa == top && fb == top) {
        continue;
      }
      if (fa == first_bottom && fb == last_bottom) {
        bottom_seen = true;
        continue;
      }
      return false;
    }
    // x as in the first strip; depth and color the same at every vertex,
    // so they don't depend on where the quad ends.
    if (a != b || (offset > kRow && a != first.words[offset])) {
      return false;
    }
  }
  return bottom_seen;
}

bool StripMerge::CompareStrip(uint32_t index, const Layout& layout) {
  const Strip& first = strips_[0];
  const Strip& strip = strips_[index];
  // The next shared packet of a strip from i on. By CheckMasks, a mask names
  // all strips, one or none, when the bits above the strips' (4D530919) decide.
  // False if another strip's ran before it.
  auto find_shared = [&](uint32_t of, size_t& i) {
    const Strip& strip = strips_[of];
    for (; i < strip.records.size(); ++i) {
      const Record& record = strip.records[i];
      const uint64_t mask = record.mask & strip_bits_union_;
      if (mask == strip_bits_union_ ||
          (!mask && record.executed && (record.mask & ~kFirstTileBit))) {
        return true;
      }
      if (mask && !(mask & strip.bits) && record.executed) {
        return Fail("a bin mask covering some strips but not all", of);
      }
    }
    return true;
  };
  for (size_t i = 0, j = 0;; ++i, ++j) {
    if (!find_shared(0, i) || !find_shared(index, j)) {
      return false;
    }
    const bool first_end = i >= first.records.size();
    if (first_end != (j >= strip.records.size())) {
      return Fail("strips with different shared packet counts", index);
    }
    if (first_end) {
      break;
    }
    if (first.records[i].hash != strip.records[j].hash ||
        first.records[i].opcode != strip.records[j].opcode) {
      if (cvars::strip_merge_log) {
        XELOGI("Strip merge: strip {} shared packet {} (opcode {:02X}) differs",
               index, j, strip.records[j].opcode);
      }
      return Fail("shared rendering state differs between strips", index);
    }
  }
  if (first.own_draw_vertices.size() != strip.own_draw_vertices.size()) {
    if (cvars::strip_merge_log) {
      XELOGI(
          "Strip merge: strip {} has {} strip-own draws with vertices, the "
          "first {}",
          index, strip.own_draw_vertices.size(),
          first.own_draw_vertices.size());
    }
    return Fail("a strip-own draw's vertices differ between strips", index);
  }
  for (size_t i = 0; i < first.own_draw_vertices.size(); ++i) {
    const Strip::OwnDrawVertices& a = first.own_draw_vertices[i];
    const Strip::OwnDrawVertices& b = strip.own_draw_vertices[i];
    if (a.hash == b.hash) {
      continue;
    }
    // D3D clips the last tile's clear quad to the frame (545407F2). The first
    // strip's is the same above it.
    if (index + 1 == strip_count_ && MatchClippedQuad(a, b, layout)) {
      continue;
    }
    if (cvars::strip_merge_log) {
      std::string words;
      for (size_t w = 0; w < a.words.size() && w < b.words.size(); ++w) {
        float fa, fb;
        std::memcpy(&fa, &a.words[w], sizeof(float));
        std::memcpy(&fb, &b.words[w], sizeof(float));
        words += fmt::format(" {}/{}", fa, fb);
      }
      XELOGI(
          "Strip merge: strip {} own draw {} (vertex shader {:016X}, rows "
          "are band rows {}/{}, {}/{} dwords) differs from the first "
          "strip's:{}",
          index, b.draw, b.vertex_shader_hash, a.rows_are_band_rows,
          b.rows_are_band_rows, a.words.size(), b.words.size(), words);
    }
    return Fail("a strip-own draw's vertices differ between strips", index);
  }
  // Merged, the states are all 0: the later strips skip their draws. What they
  // see of the strips' own registers is compared all the same.
  for (size_t d = 0; d < first.steps.size(); ++d) {
    const bool same_state = first.steps[d].state == strip.steps[d].state;
    if (same_state && first.steps[d].own_state == strip.steps[d].own_state) {
      continue;
    }
    if (cvars::strip_merge_log) {
      XELOGI("Strip merge: strip {} draw {} sees different {}state", index, d,
             same_state ? "own " : "");
    }
    return Fail(same_state
                    ? "a draw sees different strip-own state between strips"
                    : "a draw sees different inherited state between strips",
                index);
  }
  return true;
}

void StripMerge::OnPacketType3(uint32_t header, uint32_t opcode,
                               uint64_t bin_mask, uint64_t bin_select,
                               const RingBuffer::ReadRange& payload) {
  current_packet_own_ = false;
  resolve_own_ = false;
  RestoreWindowScissor();
  bool predicated = (header & 1) != 0;
  if (opcode == xenos::PM4_XE_SWAP) {
    if (!predicated) {
      EndSession();
    }
    return;
  }
  PacketPolicy policy = GetPacketPolicy(opcode);
  if (policy == PacketPolicy::kIgnore) {
    return;
  }
  bool executed = !predicated || (bin_select & bin_mask) != 0;
  if (policy == PacketPolicy::kViolation) {
    if (executed) {
      Fail(opcode == xenos::PM4_VIZ_QUERY ? "a visibility query"
                                          : "a bin draw");
    }
    return;
  }
  Strip& strip = strips_[strip_index_];
  strip.records.push_back({predicated ? bin_mask : ~uint64_t(0),
                           HashPayload(payload, header), opcode, executed});
  // SET_CONSTANT, SET_CONSTANT2 and SET_SHADER_CONSTANTS from the packet,
  // LOAD_ALU_CONSTANT from memory. For the windows the later strips' packets
  // too, which this strip doesn't execute.
  const bool notes_windows = !strip_index_ && candidate_.IsValid() &&
                             opcode != xenos::PM4_LOAD_ALU_CONSTANT;
  RegisterWrites writes;
  const bool writes_registers =
      (executed || notes_windows) && GetRegisterWrites(opcode, payload, writes);
  if (writes_registers && notes_windows) {
    NoteStripWindows(writes, predicated ? bin_mask : ~uint64_t(0));
  }
  if (!executed) {
    return;
  }
  if (writes_registers) {
    NoteFloatWrites(writes.base, writes.count);
  }
  // With visibility tests disabled, every draw is drawn.
  if (cvars::occlusion_query_viz && opcode == xenos::PM4_DRAW_INDX &&
      PayloadDwordCount(payload) &&
      (PayloadDword(payload, 0) & (uint32_t(1) << 8))) {
    Fail("a draw conditional on a visibility query");
  }
  if (opcode == xenos::PM4_EVENT_WRITE_ZPD) {
    strip.query_addresses.push_back(
        register_file_.values[XE_GPU_REG_RB_SAMPLE_COUNT_ADDR]);
  }
  // Masks naming another strip are shared. A tile's mask can have more bits
  // than its select (434307D2), so which bits are other strips' is known from
  // the pass's previous session only; before it, all others are taken for them.
  uint64_t other_strips = previous_strip_bits_union_
                              ? previous_strip_bits_union_ | strip_bits_union_
                              : kStripBitsMask;
  if (!predicated || !(bin_mask & strip.bits) ||
      (bin_mask & ~(strip.bits | kFirstTileBit) & other_strips)) {
    // Shared, or executed for the first tile only.
    if (writes_registers) {
      MarkOwnStale(writes.base, writes.count);
    }
    return;
  }
  current_packet_own_ = true;
  if (writes_registers) {
    // Compared by what the draws see of them, not in order (BeforeDraw).
    RecordOwnWrites(writes);
    return;
  }
  if (opcode != xenos::PM4_DRAW_INDX && opcode != xenos::PM4_DRAW_INDX_2) {
    Fail("a strip-own packet other than a register write or a draw");
  }
}

bool StripMerge::GetRegisterWrites(uint32_t opcode,
                                   const RingBuffer::ReadRange& payload,
                                   RegisterWrites& writes_out) const {
  writes_out = RegisterWrites();
  const bool load = opcode == xenos::PM4_LOAD_ALU_CONSTANT;
  // Else a register index.
  const bool typed = load || opcode == xenos::PM4_SET_CONSTANT;
  const uint32_t dwords = PayloadDwordCount(payload);
  if ((!typed && opcode != xenos::PM4_SET_CONSTANT2 &&
       opcode != xenos::PM4_SET_SHADER_CONSTANTS) ||
      dwords < (load ? 3 : 2) || (load && !memory_)) {
    return false;
  }
  const uint32_t target = PayloadDword(payload, load ? 1 : 0);
  writes_out.base = target & 0xFFFF;
  if (typed && !ConstantTypeBase((target >> 16) & 0xFF, target & 0x7FF,
                                 writes_out.base)) {
    return false;
  }
  if (!load) {
    writes_out.count = dwords - 1;
    writes_out.payload = &payload;
    writes_out.payload_first = 1;
    return true;
  }
  writes_out.count = PayloadDword(payload, 2) & 0xFFF;
  const uint32_t address = PayloadDword(payload, 0) & 0x3FFFFFFF;
  if (backend_ && backend_->StripMergeMemoryUnfinished(
                      address, writes_out.count * sizeof(uint32_t))) {
    // The session fails whichever caller asked (this is const for them).
    return const_cast<StripMerge*>(this)->Fail(
        "constants in memory the GPU has yet to write");
  }
  writes_out.memory = memory_->TranslatePhysical<const uint32_t*>(address);
  return writes_out.memory != nullptr;
}

void StripMerge::NoteFloatWrites(uint32_t base, uint32_t count) {
  constexpr uint32_t kFirst = XE_GPU_REG_SHADER_CONSTANT_000_X;
  constexpr uint32_t kEnd = kFirst + 512 * 4;
  const uint32_t begin = std::max(base, kFirst);
  const uint32_t end = std::min(base + count, kEnd);
  if (begin >= end) {
    return;
  }
  const uint32_t first_vector = (begin - kFirst) >> 2;
  xe::bit_range::SetRange(strips_[strip_index_].floats_written, first_vector,
                          ((end - 1 - kFirst) >> 2) - first_vector + 1);
}

void StripMerge::MarkOwnStale(uint32_t base, uint32_t count) {
  std::vector<OwnLatest>& own_shadow = strips_[strip_index_].own_shadow;
  for (auto it = std::lower_bound(
           own_shadow.begin(), own_shadow.end(), base,
           [](const OwnLatest& own, uint32_t reg) { return own.reg < reg; });
       it != own_shadow.end() && it->reg - base < count; ++it) {
    it->stale = true;
  }
}

void StripMerge::HashDrawOwnState(Strip& strip) {
  // Which of the strip's own registers still hold its values, what the others
  // hold, and those HashDrawState leaves out. The own values themselves are
  // compared in DeriveLayout.
  constexpr uint32_t kExcluded[] = {
      XE_GPU_REG_PA_SC_WINDOW_OFFSET, XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL,
      XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR, XE_GPU_REG_RB_COPY_DEST_BASE};
  std::vector<uint32_t>& data = draw_own_scratch_;
  data.clear();
  Step& step = strip.steps.back();
  data.push_back(step.kind);
  const auto new_begin = uint32_t(strip.own_values.size());
  for (const OwnLatest& own : strip.own_shadow) {
    uint32_t value = register_file_[own.reg];
    bool overwritten = own.stale || value != own.value;
    if (!overwritten) {
      strip.own_values.push_back({own.reg, value});
    }
    data.push_back(own.reg);
    data.push_back(uint32_t(overwritten));
    data.push_back(overwritten ? value : 0);
  }
  for (uint32_t reg : kExcluded) {
    // Compared in DeriveLayout (own_resolves), wherever it was written: in
    // 434307D2 every strip runs the writes of all.
    if (reg == XE_GPU_REG_RB_COPY_DEST_BASE &&
        step.kind == (kDrawKindOwn | kDrawKindResolve)) {
      continue;
    }
    if (!strip.FindOwn(reg)) {
      data.push_back(register_file_[reg]);
    }
  }
  step.own_state = XXH3_64bits(data.data(), data.size() * sizeof(uint32_t));
  // The step before's range, if this one sees the same.
  const auto values = strip.own_values.cbegin();
  if (std::equal(values + step.own_begin, values + step.own_end,
                 values + new_begin, strip.own_values.cend())) {
    strip.own_values.resize(new_begin);
  } else {
    step.own_begin = new_begin;
    step.own_end = uint32_t(strip.own_values.size());
  }
}

void StripMerge::RecordOwnWrites(const RegisterWrites& writes) {
  Strip& strip = strips_[strip_index_];
  for (uint32_t i = 0; i < writes.count; ++i) {
    uint32_t reg = writes.base + i;
    const bool is_float = IsFloatConstant(reg);
    if (reg >= XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 &&
        reg <= XE_GPU_REG_SHADER_CONSTANT_LOOP_31) {
      Fail("strip-own fetch, bool or loop constants");
      return;
    }
    if (!is_float && (reg < 0x2000 || reg >= 0x2800)) {
      Fail("a strip-own write outside the rendering registers");
      return;
    }
    uint32_t value = writes.value(i);
    auto it = std::lower_bound(
        strip.own_shadow.begin(), strip.own_shadow.end(), reg,
        [](const OwnLatest& own, uint32_t reg) { return own.reg < reg; });
    if (it != strip.own_shadow.end() && it->reg == reg) {
      it->value = value;
      it->stale = false;
      continue;
    }
    strip.own_shadow.insert(it, {reg, value});
    if (is_float) {
      uint32_t vector_index = (reg - XE_GPU_REG_SHADER_CONSTANT_000_X) >> 2;
      if (std::find(own_float_constants_.cbegin(), own_float_constants_.cend(),
                    vector_index) == own_float_constants_.cend()) {
        own_float_constants_.push_back(vector_index);
      }
    }
  }
}

void StripMerge::OnPacketType01(uint32_t header,
                                const RingBuffer::ReadRange& payload) {
  RestoreWindowScissor();
  if (!(header >> 30)) {
    RegisterWrites writes;
    writes.base = header & 0x7FFF;
    if (writes.base < 0x2000) {
      // CP, scratch and handshake registers aren't rendering state.
      return;
    }
    writes.count =
        (header & (uint32_t(1) << 15)) ? 1 : ((header >> 16) & 0x3FFF) + 1;
    writes.payload = &payload;
    MarkOwnStale(writes.base, writes.count);
    NoteFloatWrites(writes.base, writes.count);
    if (!strip_index_ && candidate_.IsValid()) {
      NoteStripWindows(writes, ~uint64_t(0));
    }
  }
  strips_[strip_index_].records.push_back(
      {~uint64_t(0), HashPayload(payload, header), UINT32_MAX, true});
}

bool StripMerge::BeforeDraw(bool counted_by_query,
                            const Shader* vertex_shader) {
  Strip& strip = strips_[strip_index_];
  ++strip.draws;
  first_strip_draw_ = false;
  draw_counted_ = false;
  if (!recording_) {
    return true;
  }
  if (failed_ && mode_ == Mode::kLearn) {
    // Nothing more to learn from it: the rest runs unrecorded (it has drawn,
    // it takes its slot).
    recording_ = false;
    merge_planned_ = false;
    return true;
  }
  if (merge_planned_) {
    merge_planned_ = false;
    if (!failed_ && strip_index_ == 0) {
      const char* refusal = backend_->StripMergeBegin(candidate_);
      if (!refusal) {
        mode_ = Mode::kMerged;
        layout_ = candidate_;
        overwritten_memory_.clear();
        saved_bytes_ = 0;
        ++merged_since_learning_;
      } else {
        // Learning would keep verifying a layout the backend never merges.
        Fail(refusal);
        NoteFailedMerge();
      }
    }
  }
  auto is_resolve = [this] {
    return register_file_.Get<reg::RB_MODECONTROL>().edram_mode ==
           xenos::EdramMode::kCopy;
  };
  if (mode_ == Mode::kRecovered) {
    if (is_resolve()) {
      ++strip.recovered_resolves;
    }
    return true;
  }
  // What the draw sees of the strips' own registers, compared in every
  // session (merged ones too: the later strips' skipped draws still see their
  // registers). The window scissor is extended below, after this.
  uint8_t kind = current_packet_own_ ? kDrawKindOwn : 0;
  if (is_resolve()) {
    // A shared packet resolves a strip's own rows if the strip's own
    // registers place them.
    resolve_own_ = current_packet_own_ ||
                   (IsStripSurface(strip) && SeesOwnPlacement(strip));
    kind = resolve_own_ ? kDrawKindOwn | kDrawKindResolve : kDrawKindResolve;
  } else if (strip.query_addresses.empty() &&
             !register_file_.values[XE_GPU_REG_RB_COLOR_MASK]) {
    auto depth_control = register_file_.Get<reg::RB_DEPTHCONTROL>();
    if (!depth_control.stencil_enable && !depth_control.z_enable) {
      kind |= kDrawKindNoOutput;
    }
  }
  uint32_t own_begin = 0, own_end = 0;
  if (!strip.steps.empty()) {
    own_begin = strip.steps.back().own_begin;
    own_end = strip.steps.back().own_end;
  }
  Step& step = strip.steps.emplace_back();
  step.kind = kind;
  step.own_begin = own_begin;
  step.own_end = own_end;
  strip.own_draws += (kind & kDrawKindOwn) ? 1 : 0;
  if (!(kind & kDrawKindNoOutput)) {
    HashDrawOwnState(strip);
  }
  uint32_t& window_tl =
      register_file_.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL];
  uint32_t& window_br =
      register_file_.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
  const WindowScissor own_window = {window_tl, window_br};
  step.window = own_window;
  // The window the first strip draws it in, merged.
  WindowScissor window = own_window;
  frame_space_ = false;
  if (!strip_index_ && candidate_.IsValid()) {
    if (own_window.br == candidate_.window_br_first) {
      frame_space_ = true;
      window.br = candidate_.window_br_frame();
    }
    // What the later strips' windows will be at the draw, for one in every
    // strip: the last ones the packets up to here set for them.
    if ((!kind || (kind == kDrawKindNoOutput && IsSurfaceBanded())) &&
        std::all_of(strip_windows_set_ + 1,
                    strip_windows_set_ + candidate_.strip_count,
                    [](uint8_t set) { return set == 3; })) {
      strip_windows_[0] = own_window;
      window = own_window;
      frame_space_ = std::any_of(
          strip_windows_ + 1, strip_windows_ + candidate_.strip_count,
          [&](const WindowScissor& other) { return other != own_window; });
      if (frame_space_ &&
          !CombineWindows(strip_windows_, candidate_.strip_count,
                          candidate_.band_rows, window)) {
        // Nothing to see of a draw without output, unless a query counts it.
        if (counted_by_query || !kind) {
          Fail("a draw's windows in the strips aren't one of the frame's");
        }
        frame_space_ = false;
      }
    }
    step.frame_space = frame_space_;
    step.merged_window = window;
  }
  if (mode_ != Mode::kMerged) {
    // That of a draw is hashed with its shaders (CheckDraw), and stays 0 if it
    // isn't drawn.
    if (kind & kDrawKindResolve) {
      step.state = HashResolveState();
    }
    return true;
  }
  if (strip_index_) {
    // The merged first strip drew and resolved this strip's rows: its own
    // draws' vertices have to be this strip's too.
    if ((kind & kDrawKindOwn) && !failed_ && IsNotedInFirstStrip(strip)) {
      NoteOwnDrawVertices(vertex_shader && vertex_shader->is_ucode_analyzed()
                              ? vertex_shader
                              : nullptr);
    }
    return false;
  }
  if ((kind & kDrawKindOwn) &&
      std::binary_search(layout_.first_strip_draws.cbegin(),
                         layout_.first_strip_draws.cend(),
                         strip.own_draws - 1)) {
    // Into the first band alone, in the first strip's window.
    first_strip_draw_ = !(kind & kDrawKindResolve);
    frame_space_ = false;
    return true;
  }
  if (failed_) {
    return true;
  }
  draw_counted_ = !(kind & kDrawKindResolve);
  merged_draws_ += draw_counted_;
  if (window != own_window) {
    // Extended for this draw only: the next packet restores it.
    window_saved_ = own_window;
    window_extended_ = true;
    window_tl = window.tl;
    window_br = window.br;
  }
  return true;
}

bool StripMerge::IsStripSurface(const Strip& strip) const {
  if (layout().IsValid()) {
    return IsSurfaceBanded();
  }
  if (strip.own_resolves.empty()) {
    return true;
  }
  // The strips' surface is that of their first own resolve (DeriveLayout).
  const auto& edram_info = strip.own_resolves.front().edram_info();
  auto rb_surface_info = register_file_.Get<reg::RB_SURFACE_INFO>();
  return edram_info.pitch_tiles == SurfacePitchTiles(rb_surface_info) &&
         edram_info.msaa_samples == rb_surface_info.msaa_samples;
}

bool StripMerge::SeesOwnPlacement(const Strip& strip) const {
  for (uint32_t reg :
       {XE_GPU_REG_RB_COPY_DEST_BASE, XE_GPU_REG_PA_SC_WINDOW_OFFSET}) {
    const OwnLatest* own = strip.FindOwn(reg);
    if (own && !own->stale && register_file_.values[reg] == own->value) {
      return true;
    }
  }
  return false;
}

void StripMerge::UndoFailedResolves() {
  if (!HasFailedResolves()) {
    return;
  }
  overwritten_memory_.clear();
  backend_->StripMergeRestoreMemory();
}

bool StripMerge::SaveMemory(uint32_t start, uint32_t end, bool read,
                            size_t first_overwritten) {
  // Overwritten before: the copy made then, if it had been read, is the one.
  for (size_t i = first_overwritten; i < overwritten_memory_.size(); ++i) {
    const std::pair<uint32_t, uint32_t> before = overwritten_memory_[i];
    if (start < before.second && before.first < end) {
      return SaveMemory(start, std::max(start, before.first), read, i + 1) &&
             SaveMemory(std::min(end, before.second), end, read, i + 1);
    }
  }
  if (start >= end) {
    return true;
  }
  if (read) {
    if (!backend_->StripMergeSaveMemory(start, end - start)) {
      return false;
    }
    saved_bytes_ += end - start;
  }
  overwritten_memory_.emplace_back(start, end);
  return true;
}

bool StripMerge::SaveLaterStripRows(TraceWriter& trace_writer,
                                    uint32_t resolve_bottom) {
  draw_util::ResolveInfo info;
  if (!draw_util::GetResolveInfo(register_file_, *memory_, trace_writer, 1, 1,
                                 edram_tile_count_, false, false, info,
                                 resolve_bottom)) {
    return false;
  }
  const uint32_t start =
      info.copy_dest_base + info.GetCopyDestRowsLength(layout_.band_rows);
  // Copies are in units of 4 bytes.
  const uint32_t end = xe::align(
      info.copy_dest_extent_start + info.copy_dest_extent_length, uint32_t(4));
  if (start >= end) {
    return true;
  }
  const bool read = HasReadMemory(start, end - start);
  // Rows that don't start with a page have some of the first strip's in it.
  return !(read && (start & ((1 << kReadPageBits) - 1))) &&
         SaveMemory(start, end, read) && !failed_;
}

void StripMerge::TakeBackFailedDraw() {
  UndoFailedResolves();
  if (!failed_ || !draw_counted_) {
    return;
  }
  draw_counted_ = false;
  --merged_draws_;
  RestoreWindowScissor();
}

bool StripMerge::DrawCountedInFirstStrip() const {
  if (!session_open_ || mode_ != Mode::kRecovered || !strip_index_) {
    return false;
  }
  const Strip& strip = strips_[strip_index_];
  return strip.draws - strip.recovered_resolves <= merged_draws_;
}

void StripMerge::RestoreWindowScissor() {
  if (!window_extended_) {
    return;
  }
  window_extended_ = false;
  register_file_.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL] = window_saved_.tl;
  register_file_.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] = window_saved_.br;
}

uint64_t StripMerge::HashDrawState(const DrawInfo& draw) {
  // The rendering context registers and the shader constants.
  constexpr uint32_t kContextFirst = 0x2000, kContextCount = 0x400;
  constexpr uint32_t kConstantsFirst = XE_GPU_REG_SHADER_CONSTANT_000_X;
  constexpr uint32_t kConstantsCount =
      XE_GPU_REG_SHADER_CONSTANT_LOOP_31 + 1 - kConstantsFirst;
  draw_state_scratch_.resize(kContextCount + kConstantsCount);
  uint32_t* const constants = draw_state_scratch_.data() + kContextCount;
  std::memcpy(draw_state_scratch_.data(), register_file_.values + kContextFirst,
              kContextCount * sizeof(uint32_t));
  std::memcpy(constants, register_file_.values + kConstantsFirst,
              kConstantsCount * sizeof(uint32_t));
  auto state = [&](uint32_t reg) -> uint32_t& {
    return reg < kConstantsFirst ? draw_state_scratch_[reg - kContextFirst]
                                 : constants[reg - kConstantsFirst];
  };

  // The bits draws read of registers that differ between strips. All of the
  // others count, so that one forgotten here only costs a merge.
  static constexpr struct {
    uint32_t reg, read;
  } kPartlyRead[] = {
      // Compared by HashDrawOwnState.
      {XE_GPU_REG_PA_SC_WINDOW_OFFSET, 0},
      {XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL, 0},
      {XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR, 0},
      {XE_GPU_REG_RB_COPY_DEST_BASE, 0},
      // For events.
      {XE_GPU_REG_VGT_EVENT_INITIATOR, 0},
      {XE_GPU_REG_RB_SAMPLE_COUNT_ADDR, 0},
      // For resolves: the height, which shrinks by a strip in each (Halo 3),
      // and what they clear, as the resolve before left it (545407F2).
      {XE_GPU_REG_RB_COPY_DEST_PITCH, 0x3FFF},
      {XE_GPU_REG_RB_COPY_CONTROL, ~kResolveClearBits},
      // Only visibility survey draws read hi-Z control (425307D5 turns hi-Z off
      // before the last resolve, 4D53082D's later strips don't write it).
      {XE_GPU_REG_RB_HIZCONTROL, kHiZEnableBit},
  };
  for (const auto& row : kPartlyRead) {
    state(row.reg) &= row.read;
  }
  const auto mode = register_file_.Get<reg::PA_SU_SC_MODE_CNTL>();
  if (!mode.poly_offset_front_enable && !mode.poly_offset_para_enable) {
    state(XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_SCALE) = 0;
    state(XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET) = 0;
  }
  if (!mode.poly_offset_back_enable) {
    state(XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_SCALE) = 0;
    state(XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_OFFSET) = 0;
  }
  // The index buffer of an indexed draw before this one (Halo 3).
  if (register_file_.Get<reg::VGT_DRAW_INITIATOR>().source_select !=
      xenos::SourceSelect::kDMA) {
    state(XE_GPU_REG_VGT_DMA_BASE) = 0;
    state(XE_GPU_REG_VGT_DMA_SIZE) = 0;
  }
  const Strip& strip = strips_[strip_index_];
  for (const OwnLatest& own : strip.own_shadow) {
    if (own.reg >= kConstantsFirst) {
      state(own.reg) = 0;
    }
  }

  // Of the constants, what the shaders read: the others hold what an earlier
  // strip or frame left (545407F2).
  uint64_t floats[8] = {}, indexed_written[4] = {};
  uint64_t fetches[2] = {}, vertex_fetches[2] = {}, loops = 0;
  uint32_t bools[8] = {};
  for (const Shader* shader : {draw.vertex_shader, draw.pixel_shader}) {
    if (!shader) {
      continue;
    }
    const Shader::ConstantRegisterMap& map = shader->constant_register_map();
    const bool is_pixel_shader = shader == draw.pixel_shader;
    for (uint32_t i = 0; i < 4; ++i) {
      uint64_t& read = floats[is_pixel_shader * 4 + i];
      read = shader->float_constants_with_effect()[i];
      if (map.float_dynamic_addressing && is_pixel_shader) {
        read = ~uint64_t(0);
      } else if (map.float_dynamic_addressing) {
        // Any of them, but only those the strip has set mean anything. Which
        // ones counts too: set to zero isn't left alone (the bones of
        // 555307D4 and 5553083B).
        indexed_written[i] = strip.floats_written[i] & ~read;
        read |= strip.floats_written[i];
      }
    }
    // In vertex fetch constants, three to a texture's.
    for (uint32_t i = 0; i < 96; ++i) {
      vertex_fetches[i >> 6] |=
          uint64_t((map.vertex_fetch_bitmap[i >> 5] >> (i & 31)) & 1)
          << (i & 63);
    }
    for (const Shader::VertexBinding& binding : shader->vertex_bindings()) {
      vertex_fetches[binding.fetch_constant >> 6] |=
          uint64_t(1) << (binding.fetch_constant & 63);
    }
    for (const Shader::TextureBinding& binding : shader->texture_bindings()) {
      for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t fetch = binding.fetch_constant * 3 + i;
        fetches[fetch >> 6] |= uint64_t(1) << (fetch & 63);
      }
    }
    for (uint32_t i = 0; i < 8; ++i) {
      bools[i] |= map.bool_bitmap[i];
    }
    loops |= map.loop_bitmap;
  }
  // Leaves out the constants without a bit in `read`.
  auto keep = [&](uint32_t reg, uint32_t size, uint32_t count,
                  const uint64_t* read) {
    uint32_t* const values = &state(reg);
    for (uint32_t i = 0; i < count; ++i) {
      if (!((read[i >> 6] >> (i & 63)) & 1)) {
        std::memset(values + i * size, 0, size * sizeof(uint32_t));
      }
    }
  };
  for (uint32_t i = 0; i < 2; ++i) {
    fetches[i] |= vertex_fetches[i];
  }
  keep(XE_GPU_REG_SHADER_CONSTANT_000_X, 4, 512, floats);
  keep(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0, 2, 96, fetches);
  keep(XE_GPU_REG_SHADER_CONSTANT_LOOP_00, 1, 32, &loops);
  for (uint32_t i = 0; i < 8; ++i) {
    state(XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031 + i) &= bools[i];
  }
  // Each strip's own draw may have its own copy of the same vertices, which
  // CheckDraw compares (Halo 3's clears).
  for (uint32_t i = 0; current_packet_own_ && i < 96; ++i) {
    uint32_t& fetch = state(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + i * 2);
    if (((vertex_fetches[i >> 6] >> (i & 63)) & 1) &&
        (fetch & 3) == uint32_t(xenos::FetchConstantType::kVertex)) {
      fetch = uint32_t(xenos::FetchConstantType::kVertex);
    }
  }
  return XXH3_64bits_withSeed(
      indexed_written, sizeof(indexed_written),
      XXH3_64bits(draw_state_scratch_.data(),
                  draw_state_scratch_.size() * sizeof(uint32_t)));
}

uint64_t StripMerge::HashResolveState() const {
  // What draw_util::GetResolveInfo reads. Constants and the interpolator
  // control differ in the first strip (545407F2). How own resolves clear is
  // compared in DeriveLayout.
  const uint32_t* const values = register_file_.values;
  constexpr uint32_t kAll = UINT32_MAX;
  const uint32_t shared = resolve_own_ ? 0 : kAll;
  const uint32_t clears =
      (values[XE_GPU_REG_RB_COPY_CONTROL] & kResolveClearBits) ? shared : 0;
  const struct {
    uint32_t reg, read;
  } registers[] = {
      {XE_GPU_REG_RB_MODECONTROL, kAll},
      {XE_GPU_REG_RB_COPY_CONTROL, shared | ~kResolveClearBits},
      // Without the height (HashDrawState).
      {XE_GPU_REG_RB_COPY_DEST_PITCH, 0x3FFF},
      {XE_GPU_REG_RB_COPY_DEST_INFO, kAll},
      {XE_GPU_REG_RB_COPY_FUNC, kAll},
      {XE_GPU_REG_RB_COPY_REF, kAll},
      {XE_GPU_REG_RB_COPY_MASK, kAll},
      {XE_GPU_REG_RB_COPY_SURFACE_SLICE, kAll},
      {XE_GPU_REG_RB_SURFACE_INFO, kAll},
      {XE_GPU_REG_RB_COLOR_INFO, kAll},
      {XE_GPU_REG_RB_COLOR1_INFO, kAll},
      {XE_GPU_REG_RB_COLOR2_INFO, kAll},
      {XE_GPU_REG_RB_COLOR3_INFO, kAll},
      {XE_GPU_REG_RB_DEPTH_INFO, kAll},
      {XE_GPU_REG_PA_SU_SC_MODE_CNTL, kAll},
      {XE_GPU_REG_PA_SU_VTX_CNTL, kAll},
      {XE_GPU_REG_RB_COLOR_CLEAR, clears},
      {XE_GPU_REG_RB_COLOR_CLEAR_LO, clears},
      {XE_GPU_REG_RB_DEPTH_CLEAR, clears},
      {XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0, shared},
      {XE_GPU_REG_SHADER_CONSTANT_FETCH_00_1, kAll},
  };
  uint32_t data[std::size(registers)];
  const Strip& strip = strips_[strip_index_];
  for (size_t i = 0; i < std::size(registers); ++i) {
    const uint32_t reg = registers[i].reg;
    // The strip's own ones are compared by HashDrawOwnState.
    data[i] = strip.FindOwn(reg) ? 0 : values[reg] & registers[i].read;
  }
  return XXH3_64bits(data, sizeof(data));
}

uint32_t StripMerge::SurfacePitchTiles(reg::RB_SURFACE_INFO surface_info) {
  return ((surface_info.surface_pitch
           << uint32_t(surface_info.msaa_samples >= xenos::MsaaSamples::k4X)) +
          (xenos::kEdramTileWidthSamples - 1)) /
         xenos::kEdramTileWidthSamples;
}

bool StripMerge::IsBanded(uint32_t pitch_tiles_at_32bpp,
                          xenos::MsaaSamples msaa_samples) const {
  const Layout& checked = layout();
  return checked.IsValid() && checked.pitch_tiles_at_32bpp &&
         pitch_tiles_at_32bpp == checked.pitch_tiles_at_32bpp &&
         msaa_samples == checked.msaa_samples;
}

bool StripMerge::IsSurfaceBanded() const {
  auto rb_surface_info = register_file_.Get<reg::RB_SURFACE_INFO>();
  return IsBanded(SurfacePitchTiles(rb_surface_info),
                  rb_surface_info.msaa_samples);
}

bool StripMerge::IsPlacedInFrame() const {
  if (frame_space_) {
    return true;
  }
  if (current_packet_own_) {
    // DeriveLayout compares where the strips' own ones are.
    return false;
  }
  if (!register_file_.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable &&
      register_file_.Get<reg::PA_SC_WINDOW_SCISSOR_TL>()
          .window_offset_disable) {
    return false;
  }
  const OwnLatest* own =
      strips_[strip_index_].FindOwn(XE_GPU_REG_PA_SC_WINDOW_OFFSET);
  return own && !own->stale;
}

bool StripMerge::IsEveryStripsOwnDraw(const DrawInfo& draw,
                                      bool counted_by_query) const {
  if (!current_packet_own_ || first_strip_draw_ || draw.frame_space ||
      draw.banded || counted_by_query) {
    return false;
  }
  for (const Shader* shader : {draw.vertex_shader, draw.pixel_shader}) {
    if (shader && !shader->texture_bindings().empty()) {
      return false;
    }
  }
  for (uint32_t reg :
       {XE_GPU_REG_PA_SC_WINDOW_OFFSET, XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL,
        XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR}) {
    const OwnLatest* own = strips_[strip_index_].FindOwn(reg);
    if (own && !own->stale) {
      return false;
    }
  }
  return true;
}

bool StripMerge::Step::ReadsFloat(uint32_t reg) const {
  const uint32_t index = reg - XE_GPU_REG_SHADER_CONSTANT_000_X;
  const Shader* shader = index < 256 * 4 ? vertex_shader : pixel_shader;
  const uint32_t local_index = index & (256 * 4 - 1);
  return shader &&
         ((shader->constant_register_map()
               .float_component_bitmap[local_index >> 6] >>
           (local_index & 63)) &
          1) &&
         shader->MayReadFloatConstant(local_index >> 2);
}

void StripMerge::NoteOwnFloatReads() {
  Strip& strip = strips_[strip_index_];
  for (OwnLatest& own : strip.own_shadow) {
    if (own.read || own.stale || !IsFloatConstant(own.reg) ||
        register_file_.values[own.reg] != own.value ||
        !strip.steps.back().ReadsFloat(own.reg)) {
      continue;
    }
    own.read = true;
    if (mode_ == Mode::kMerged &&
        std::find(layout_.unread_own_constants.cbegin(),
                  layout_.unread_own_constants.cend(),
                  own.reg) != layout_.unread_own_constants.cend()) {
      Fail("a draw reads a strip-own constant the strips' draws didn't");
    }
  }
}

bool StripMerge::ReadsOwnConstants(const Shader* shader,
                                   bool is_pixel_shader) const {
  if (!shader) {
    return false;
  }
  const Shader::ConstantRegisterMap& map = shader->constant_register_map();
  for (uint32_t vector_index : own_float_constants_) {
    // Vertex shaders read c0-c255, pixel shaders c256-c511.
    if ((vector_index >= 256) != is_pixel_shader) {
      continue;
    }
    uint32_t local_index = vector_index & 255;
    if (map.float_dynamic_addressing ||
        (map.float_bitmap[local_index >> 6] >> (local_index & 63)) & 1) {
      return true;
    }
  }
  return false;
}

template <typename Function>
bool StripMerge::ForEachReadPages(uint32_t start, uint32_t length,
                                  Function function) {
  if (!length) {
    return true;
  }
  const uint32_t first = (start & 0x1FFFFFFF) >> kReadPageBits;
  const uint32_t last =
      std::min((start & 0x1FFFFFFF) + (length - 1), uint32_t(0x1FFFFFFF)) >>
      kReadPageBits;
  for (uint32_t i = first >> 6; i <= last >> 6; ++i) {
    uint64_t pages = ~uint64_t(0);
    if (i == first >> 6) {
      pages &= ~uint64_t(0) << (first & 63);
    }
    if (i == last >> 6) {
      pages &= ~uint64_t(0) >> (63 - (last & 63));
    }
    if (!function(i, pages)) {
      return false;
    }
  }
  return true;
}

void StripMerge::NoteTextureReads(const Shader* shader) {
  if (!shader) {
    return;
  }
  for (const Shader::TextureBinding& binding : shader->texture_bindings()) {
    const xenos::xe_gpu_texture_fetch_t fetch =
        register_file_.GetTextureFetch(binding.fetch_constant);
    // Draws take turns with the same textures: most have been noted before.
    xenos::xe_gpu_texture_fetch_t& noted =
        read_fetches_[(fetch.base_address ^ (fetch.base_address >> 8)) %
                      xe::countof(read_fetches_)];
    if (!std::memcmp(&fetch, &noted, sizeof(fetch))) {
      continue;
    }
    noted = fetch;
    TextureInfo info;
    if (fetch.type != xenos::FetchConstantType::kTexture ||
        !TextureInfo::Prepare(fetch, &info)) {
      continue;
    }
    for (auto [start, length] :
         {std::pair(info.memory.base_address, info.memory.base_size),
          std::pair(info.memory.mip_address, info.memory.mip_size)}) {
      ForEachReadPages(start, length, [this](size_t index, uint64_t pages) {
        read_pages_[index] |= pages;
        return true;
      });
    }
  }
}

bool StripMerge::HasReadMemory(uint32_t start, uint32_t length) const {
  return !ForEachReadPages(start, length, [this](size_t index, uint64_t pages) {
    return !(read_pages_[index] & pages);
  });
}

bool StripMerge::IsNotedInFirstStrip(const Strip& strip) const {
  // Which of the first strip's own draws it is, some of which the later strips
  // don't do.
  uint32_t own_draw = strip.own_draws - 1;
  for (uint32_t first_strip_draw : layout_.first_strip_draws) {
    own_draw += first_strip_draw <= own_draw;
  }
  const std::vector<Strip::OwnDrawVertices>& noted =
      strips_[0].own_draw_vertices;
  return std::any_of(noted.cbegin(), noted.cend(),
                     [own_draw](const Strip::OwnDrawVertices& vertices) {
                       return vertices.own_draw == own_draw;
                     });
}

bool StripMerge::NoteOwnDrawVertices(const Shader* vertex_shader) {
  // The vertices of a strip-own draw (HashDrawState leaves out where they
  // are): the contents of every vertex fetch range the vertex shader uses.
  uint64_t vertices = 0;
  if (vertex_shader) {
    constexpr uint32_t kMaxHashedBytes = 64 * 1024;
    for (const Shader::VertexBinding& binding :
         vertex_shader->vertex_bindings()) {
      uint32_t reg =
          XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 + binding.fetch_constant * 2;
      uint32_t dword_0 = register_file_[reg];
      uint32_t dword_1 = register_file_[reg + 1];
      uint32_t bytes = ((dword_1 >> 2) & 0xFFFFFF) * 4;
      uint64_t range[3] = {binding.fetch_constant, dword_1, 0};
      if (bytes && backend_ &&
          backend_->StripMergeMemoryUnfinished(dword_0 & ~uint32_t(3), bytes)) {
        // Can't be read yet (the vertex words below are in these ranges).
        return Fail("vertices in memory the GPU has yet to write");
      }
      if (bytes && bytes <= kMaxHashedBytes) {
        range[2] = XXH3_64bits(
            memory_->TranslatePhysical<const uint8_t*>(dword_0 & ~uint32_t(3)),
            bytes);
      } else {
        range[2] = dword_0;
      }
      vertices = XXH3_64bits_withSeed(range, sizeof(range), vertices);
    }
  }
  Strip& strip = strips_[strip_index_];
  Strip::OwnDrawVertices own_vertices;
  own_vertices.draw = strip.draws ? strip.draws - 1 : 0;
  own_vertices.own_draw = strip.own_draws ? strip.own_draws - 1 : 0;
  own_vertices.hash = vertices;
  if (vertex_shader && memory_ &&
      vertex_shader->vertex_bindings().size() == 1) {
    own_vertices.vertex_shader_hash = vertex_shader->ucode_data_hash();
    xenos::xe_gpu_vertex_fetch_t fetch = register_file_.GetVertexFetch(
        vertex_shader->vertex_bindings()[0].fetch_constant);
    if (fetch.type == xenos::FetchConstantType::kVertex && fetch.size &&
        fetch.size <= kMaxClippedQuadDwords) {
      const uint32_t* guest =
          memory_->TranslatePhysical<const uint32_t*>(fetch.address << 2);
      own_vertices.words.resize(fetch.size);
      for (uint32_t i = 0; i < fetch.size; ++i) {
        own_vertices.words[i] = xenos::GpuSwap(guest[i], fetch.endian);
      }
    }
    auto vte = register_file_.Get<reg::PA_CL_VTE_CNTL>();
    own_vertices.tile_height =
        register_file_.Get<reg::RB_SURFACE_INFO>().msaa_samples >=
                xenos::MsaaSamples::k2X
            ? 8
            : 16;
    own_vertices.row_top =
        register_file_.Get<reg::PA_SU_VTX_CNTL>().pix_center ==
                xenos::PixelCenter::kD3DZero
            ? -0.5f
            : 0.0f;
    own_vertices.rows_are_band_rows =
        !vte.vport_y_scale_ena && !vte.vport_y_offset_ena &&
        (!register_file_.Get<reg::PA_SU_SC_MODE_CNTL>()
              .vtx_window_offset_enable ||
         !WindowOffsetY(register_file_.values[XE_GPU_REG_PA_SC_WINDOW_OFFSET]));
  }
  strip.own_draw_vertices.push_back(std::move(own_vertices));
  return true;
}

void StripMerge::CheckDraw(const DrawInfo& draw) {
  if (recording() && mode_ != Mode::kRecovered) {
    Step& step = strips_[strip_index_].steps.back();
    if (draw.banded) {
      step.window_bits |= kDrawWindowBanded;
    }
    if (register_file_.Get<reg::PA_SU_SC_MODE_CNTL>()
            .vtx_window_offset_enable) {
      step.window_bits |= kDrawWindowVertexOffset;
    }
    if (register_file_.Get<reg::PA_SC_WINDOW_SCISSOR_TL>()
            .window_offset_disable) {
      step.window_bits |= kDrawWindowScissorOffsetDisabled;
    }
    step.vertex_shader = draw.vertex_shader;
    step.pixel_shader = draw.pixel_shader;
    // As in DeriveLayout, a draw that draws nothing reads none.
    if (!(step.kind & kDrawKindNoOutput)) {
      NoteOwnFloatReads();
      if (mode_ == Mode::kLearn) {
        const uint64_t state[] = {
            HashDrawState(draw),
            draw.vertex_shader ? draw.vertex_shader->ucode_data_hash() : 0,
            draw.pixel_shader ? draw.pixel_shader->ucode_data_hash() : 0};
        step.state = XXH3_64bits(state, sizeof(state));
      }
    }
    // Only a merged first strip's resolves ask for them, and a session merges
    // from its first draw or not at all.
    if (merging()) {
      NoteTextureReads(draw.vertex_shader);
      NoteTextureReads(draw.pixel_shader);
    }
  }
  if (current_packet_own_ && session_open_ &&
      (mode_ == Mode::kLearn || mode_ == Mode::kMerged) &&
      !NoteOwnDrawVertices(draw.vertex_shader)) {
    return;
  }
  if (!checking_draws()) {
    return;
  }
  if (draw.memexport) {
    Fail("memexport");
    return;
  }
  if (first_strip_draw_) {
    // Drawn as the first strip draws it, into its band alone.
    return;
  }
  // TODO(xenios-jp): a frame-space draw reading the pixel position (PsParamGen)
  // gets the frame's row merged and the band's unmerged. That's only right if
  // the shader adds the strip's row (Halo 3) or repeats within band_rows.
  if (draw.banded && !draw.frame_space) {
    if (WindowScissor{register_file_.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL],
                      register_file_.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR]}
            .IsEmpty()) {
      // Draws nothing in any band.
      return;
    }
    if (draw.tessellated) {
      Fail("a tessellated draw addressing the strip's band");
      return;
    }
    if (draw.pixel_position) {
      Fail("a draw addressing the strip's band reads the pixel position");
      return;
    }
  }
  if (!(draw.banded && draw.frame_space) &&
      (ReadsOwnConstants(draw.vertex_shader, false) ||
       ReadsOwnConstants(draw.pixel_shader, true))) {
    Fail("a draw that doesn't address the frame reads strip-own constants");
  }
}

bool StripMerge::CheckBandFitsEdram(uint32_t base_tiles) {
  const Layout& checked = layout();
  if ((base_tiles & (edram_tile_count_ - 1)) +
          checked.band_tile_rows() * checked.pitch_tiles_at_32bpp <=
      edram_tile_count_) {
    return true;
  }
  // Its last rows are the first tiles, of another render target of the strip
  // (1600x1152 in 2048 tiles). A strip-merged one has them to itself.
  return Fail("a strip's render target running past the EDRAM");
}

void StripMerge::NoteDrawTiles(uint32_t base_tiles, uint32_t length_tiles,
                               bool banded) {
  if (!checking_draw_tiles()) {
    return;
  }
  base_tiles &= edram_tile_count_ - 1;
  if (banded && !CheckBandFitsEdram(base_tiles)) {
    return;
  }
  if (!candidate_.last_band_clipped()) {
    return;
  }
  if (strip_index_ + 1 < candidate_.strip_count) {
    if (banded && std::find(banded_bases_.cbegin(), banded_bases_.cend(),
                            base_tiles) == banded_bases_.cend()) {
      banded_bases_.push_back(base_tiles);
    }
    return;
  }
  if (strip_index_ + 1 != candidate_.strip_count || !length_tiles) {
    return;
  }
  // Nothing may claim the strip surface's rows past the frame, which stay the
  // strip before's. Banded render targets are 32bpp.
  uint32_t pitch_tiles = candidate_.pitch_tiles_at_32bpp;
  uint32_t past_start =
      candidate_.last_band_rows() / candidate_.tile_height() * pitch_tiles;
  uint32_t past_length = candidate_.band_tile_rows() * pitch_tiles - past_start;
  for (uint32_t banded_base : banded_bases_) {
    uint32_t start = (banded_base + past_start) & (edram_tile_count_ - 1);
    // Circular ranges overlap where either starts inside the other.
    if (length_tiles >= edram_tile_count_ ||
        ((start - base_tiles) & (edram_tile_count_ - 1)) < length_tiles ||
        ((base_tiles - start) & (edram_tile_count_ - 1)) < past_length) {
      Fail("a draw of the last strip past the frame");
      return;
    }
  }
}

uint32_t StripMerge::NoteResolve(TraceWriter& trace_writer,
                                 uint32_t& clear_bottom_out) {
  clear_bottom_out = 0;
  bool banded = IsSurfaceBanded();
  bool own = resolve_own();
  if (merging()) {
    if (!failed_ && banded && own) {
      if (merged_resolves_ >= layout_.resolves.size()) {
        Fail("more strip-own resolves than the verified sessions had");
      } else {
        const Layout::OwnResolve& resolve =
            layout_.resolves[merged_resolves_++];
        const uint32_t clears =
            register_file_.values[XE_GPU_REG_RB_COPY_CONTROL] &
            kResolveClearBits;
        if (register_file_.values[XE_GPU_REG_RB_COPY_DEST_PITCH] !=
            resolve.dest_pitch) {
          Fail("a strip-own resolve to a texture of another size");
        } else if ((clears != 0) != (resolve.clear_bottom != 0)) {
          Fail("a strip-own resolve clears unlike the verified ones");
        } else if (resolve.bottom > layout_.band_rows &&
                   !SaveLaterStripRows(trace_writer, resolve.bottom)) {
          Fail("the memory of the later strips' rows can't be saved");
        } else {
          clear_bottom_out = resolve.clear_bottom;
          return resolve.bottom;
        }
      }
    } else if (own) {
      // Learning only accepts strip-own resolves of the strip surface.
      Fail("a strip-own resolve off the strip surface");
    } else if (banded) {
      // The later strips' resolves are skipped, so their rows would be missing.
      Fail("a resolve of the strip's band in every strip");
    }
    if (failed_) {
      // Resolved as the first strip's own.
      RestoreWindowScissor();
      UndoFailedResolves();
    }
    return 0;
  }
  if (!learning()) {
    return 0;
  }
  if (!own) {
    if (banded) {
      Fail("a resolve of the strip's band in every strip");
    }
    return 0;
  }
  // Learning: what DeriveLayout compares across the strips. No trace is being
  // written while recording, so this logs no memory reads.
  ResolveRecord record;
  if (!draw_util::GetResolveInfo(register_file_, *memory_, trace_writer, 1, 1,
                                 edram_tile_count_, false, false,
                                 record.info)) {
    Fail("a strip-own resolve that can't be decoded");
    return 0;
  }
  record.draw = strips_[strip_index_].draws - 1;
  record.copy_dest_pitch = register_file_.values[XE_GPU_REG_RB_COPY_DEST_PITCH];
  strips_[strip_index_].own_resolves.push_back(record);
  return 0;
}

bool StripMerge::Fail(const char* reason, uint32_t strip) {
  if (!session_open_ || failed_) {
    return false;
  }
  failed_ = true;
  failure_reason_ = reason;
  failure_strip_ = strip;
  // EndSession warns once for the session.
  if (mode_ == Mode::kMerged && cvars::strip_merge_log) {
    XELOGI("Strip merge: {} in strip {} of a merged session{}", reason, strip,
           strip_index_ ? ", the frame may be wrong" : ", recovering");
  }
  return false;
}

}  // namespace gpu
}  // namespace xe
