/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_STRIP_MERGE_H_
#define XENIA_GPU_STRIP_MERGE_H_

#include <cstdint>
#include <vector>

#include "xenia/base/ring_buffer.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/xenos.h"

namespace xe {
class Memory;
namespace gpu {

class Shader;
class TraceWriter;

// Strip merge: D3D9's predicated tiling draws a frame too big for the EDRAM as
// horizontal strips, running the command buffer once for each with a bin select
// that names it. Without the EDRAM's limit the first strip can draw them all,
// in render targets as tall as the frame.
//
// - A session is one tiling pass: from a bin select with the first tile's bit
//   through those with other strip bits, to any other select or a swap.
// - A learning session runs normally and compares the strips: the same shared
//   packets and state, and own registers that differ only as the strip's place
//   in the frame does. kLearnSessions alike in a row, for each pass of a frame,
//   let the next ones merge.
// - Merged, the first strip draws in the window the strips' ones make together,
//   what addresses its band into every band, and resolves every strip's rows.
//   The later strips skip draws and resolves; their other packets run, for the
//   registers and what the guest sees (interrupts, waits, memory writes).
// - The carry: a strip starts with what the one before left in the EDRAM, which
//   a merged band can only take from the session before. So an unmerged session
//   leaves its strips' ends in the bands first, and only the pass of a frame
//   that left the carry merges. What a strip leaves uncovered is a frame late.
// - A check that fails in the merged first strip makes its band the EDRAM, and
//   the later strips run normally. One that fails later may leave the frame
//   wrong. Both pause merging, for longer each time.
class StripMerge {
 public:
  // Also the most bands of a render target.
  static constexpr uint32_t kMaxStrips = 8;
  static constexpr uint64_t kFirstTileBit = uint64_t(1) << 31;
  // Bits 32-63 are selected alike in every strip (4D530919).
  static constexpr uint64_t kStripBitsMask = kFirstTileBit - 1;

  struct Layout {
    uint32_t strip_count = 0;
    // Guest pixel rows of a strip.
    uint32_t band_rows = 0;
    // The bottom of the last strip's window, which D3D clips to the frame.
    uint32_t frame_rows = 0;
    // The surface the strips render to, as RenderTargetCache keys have it.
    uint32_t pitch_tiles_at_32bpp = 0;
    xenos::MsaaSamples msaa_samples = xenos::MsaaSamples::k1X;
    // PA_SC_WINDOW_SCISSOR_BR of the first strip's draws in the whole strip.
    uint32_t window_br_first = 0;
    uint64_t strip_bits[kMaxStrips] = {};
    // A strip-own resolve of every strip, or of the first one alone.
    struct OwnResolve {
      // The frame row the merged one reaches.
      uint32_t bottom;
      // The frame row its clear reaches, 0 without one. D3D clears the next
      // tile's EDRAM with a tile's resolve, in every strip (575207D7) or all
      // but the last (425307D5).
      uint32_t clear_bottom;
      // RB_COPY_DEST_PITCH: the same draws can resolve to a texture of another
      // size.
      uint32_t dest_pitch;
      bool operator==(const OwnResolve& other) const = default;
    };
    std::vector<OwnResolve> resolves;
    // Which of the first strip's own draws and resolves the later strips don't
    // do, ascending: D3D clears the first tile with a quad of its own
    // (425307D5, 4D5307D5). Merged, they go into the first band alone.
    std::vector<uint32_t> first_strip_draws;
    // Own float constants that don't fit the strips' rows, ascending, which no
    // draw of the verified sessions read.
    std::vector<uint32_t> unread_own_constants;

    bool IsValid() const { return strip_count >= 2 && band_rows && frame_rows; }
    uint32_t window_br_frame() const {
      return (window_br_first & 0x3FFF) | (frame_rows << 16);
    }
    uint32_t band_tile_rows() const { return band_rows / tile_height(); }
    uint32_t tile_height() const {
      return msaa_samples >= xenos::MsaaSamples::k2X ? 8 : 16;
    }
    // The last band's rows below these are what the strip before left there.
    uint32_t last_band_rows() const {
      return frame_rows - (strip_count - 1) * band_rows;
    }
    bool last_band_clipped() const { return last_band_rows() < band_rows; }
    bool operator==(const Layout& other) const = default;
  };

  class Backend {
   public:
    virtual ~Backend() = default;
    // Null to merge the session about to run, else why it can't be.
    virtual const char* StripMergeBegin(const Layout& layout) = 0;
    // Band `band` of every merged render target becomes the EDRAM. With carry,
    // the bands stay for the next session's later strips.
    virtual void StripMergeEnd(uint32_t band, bool carry) = 0;
    // What strip `band` of an unmerged session left becomes that band of the
    // carry, band 0 replacing the one there was. False if there is no carry
    // now.
    virtual bool StripMergeSeedCarry(const Layout& layout, uint32_t band) = 0;
    // The seeded carry isn't to be used.
    virtual void StripMergeDropCarry() = 0;
    // Whether recorded GPU work has yet to write memory in a range.
    virtual bool StripMergeMemoryUnfinished(uint32_t address,
                                            uint32_t length) = 0;
    // Copies memory as the GPU work so far leaves it, before the merged first
    // strip writes it. False if it can't.
    virtual bool StripMergeSaveMemory(uint32_t address, uint32_t length) = 0;
    // Puts back all copies made since StripMergeBegin.
    virtual void StripMergeRestoreMemory() = 0;
    // Runs what the merged resolves left to the end of the pass, and checks
    // what the pass leaves. Either may still fail the merge.
    virtual void StripMergeFinishResolves() = 0;
  };

  // What CheckDraw needs about the draw besides the registers.
  struct DrawInfo {
    const Shader* vertex_shader = nullptr;
    const Shader* pixel_shader = nullptr;
    bool is_rasterization_done = false;
    bool memexport = false;
    bool tessellated = false;
    bool counted_by_query = false;
  };

  // What becomes of a draw of the merged first strip. Nothing of it is set for
  // any other, and for one that failed, which is drawn as that strip's own.
  struct DrawPlan {
    // The strip's band itself is addressed: the draw is moved into, and clamped
    // to, each of so many bands. 0 if it's drawn once, into the frame.
    uint32_t band_count = 0;
    // On another surface than the strips':
    // The first strip alone does it, and takes the tiles for itself: the later
    // bands of the merged render targets still start from the carry.
    bool keeps_carries = false;
    // It is where it is in the frame (IsPlacedInFrame): the strips drew it at
    // other rows of theirs, or only the first one did.
    bool is_placed = false;
    // Every strip does the same (IsEveryStripsOwnDraw).
    bool is_every_strips = false;
  };
  const DrawPlan& draw_plan() const { return draw_plan_; }

  // What of the session decides how a draw is drawn.
  struct DrawRole {
    uint64_t session = 0;
    uint32_t strip_index = 0;
    uint32_t mode = 0;
    bool session_open = false;
    bool recording = false;
    bool failed = false;
    bool frame_space = false;
    bool first_strip_draw = false;
    bool operator==(const DrawRole& other) const = default;
  };
  DrawRole draw_role() const {
    return {sessions_,  strip_index_, uint32_t(mode_), session_open_,
            recording_, failed_,      frame_space_,    first_strip_draw_};
  }

  // What NoteResolve records for DeriveLayout, from draw_util::ResolveInfo.
  struct ResolveRecord {
    // Index among the strip's draws (and resolves).
    uint32_t draw = 0;
    // The later strips don't do it (DropFirstStripDraws).
    bool first_strip_only = false;
    // RB_COPY_DEST_PITCH.
    uint32_t copy_dest_pitch = 0;
    draw_util::ResolveInfo info;
    const draw_util::ResolveEdramInfo& edram_info() const {
      return info.IsCopyingDepth() ? info.depth_edram_info
                                   : info.color_edram_info;
    }
  };

  StripMerge(RegisterFile& register_file, const Memory* memory)
      : register_file_(register_file), memory_(memory) {}
  // Set by the render target cache the merging is for.
  void set_edram_tile_count(uint32_t edram_tile_count) {
    edram_tile_count_ = edram_tile_count;
  }

  void SetBackend(Backend* backend) { backend_ = backend; }

  // The PM4 hooks below have to run.
  bool recording() const { return session_open_ && recording_; }
  // BeforeDraw has to run, also for the draws of unrecorded sessions.
  bool session_open() const { return session_open_; }

  // PM4 hooks, before what they are for executes. While tracing nothing merges:
  // a merged trace couldn't be played unmerged.
  void OnBinSelect(uint64_t bin_select, bool tracing);
  // Every type 3 packet while recording, before it executes, with its payload.
  void OnPacketType3(uint32_t header, uint32_t opcode, uint64_t bin_mask,
                     uint64_t bin_select, const RingBuffer::ReadRange& payload);
  // Type 0 and 1 register writes while recording.
  void OnPacketType01(uint32_t header, const RingBuffer::ReadRange& payload);
  // Draws and resolves. False to skip it.
  bool BeforeDraw(bool counted_by_query, const Shader* vertex_shader);
  // An unpredicated swap: the next tiling session is the frame's first.
  void OnSwap();

  // The first strip of a merged session is running.
  bool merging() const {
    return session_open_ && mode_ == Mode::kMerged && strip_index_ == 0;
  }
  // A learning session is running.
  bool learning() const { return recording() && mode_ == Mode::kLearn; }
  // The strips are drawn where their bands are, the window offset in the
  // viewport. Unmerged ones are drawn at the frame's rows, so that coordinates
  // round alike.
  bool NeedsStripBands() const {
    return session_open_ && mode_ == Mode::kMerged;
  }
  // A merged first strip that failed stays merged to its end.
  bool failed() const { return failed_; }
  // Why the last session failed, null if it didn't.
  const char* failure_reason() const { return failure_reason_; }
  // The layout the current session renders (merged) or checks against.
  const Layout& layout() const {
    return mode_ == Mode::kMerged ? layout_ : candidate_;
  }
  // In the first strip, with a layout to check against.
  bool checking_draws() const {
    return recording() && strip_index_ == 0 && !failed_ &&
           (mode_ == Mode::kMerged ||
            (mode_ == Mode::kLearn && candidate_.IsValid()));
  }
  // The packet being executed is strip-own.
  bool current_packet_own() const { return current_packet_own_; }
  // Its packet is the strip's own, or the strip's own registers place it.
  bool resolve_own() const { return resolve_own_; }
  // The merged first strip failed at the draw BeforeDraw let through: it's
  // drawn as the first strip's own, and not counted for the later strips.
  void TakeBackFailedDraw();
  // Undoes what the merged resolves wrote for the later strips, which will run.
  void UndoFailedResolves();
  bool HasFailedResolves() const {
    return failed_ && merging() && saved_bytes_ && !overwritten_memory_.empty();
  }
  // In a recovered session, the failed first strip drew it for this strip too,
  // so an occlusion query has its samples.
  bool DrawCountedInFirstStrip() const;
  // The current draw is among Layout::first_strip_draws.
  bool first_strip_only_draw() const { return first_strip_draw_; }
  // Render targets at this pitch and MSAA are banded (merged when merging).
  bool IsBanded(uint32_t pitch_tiles_at_32bpp,
                xenos::MsaaSamples msaa_samples) const;
  // The surface's pitch in 32bpp tiles.
  static uint32_t SurfacePitchTiles(reg::RB_SURFACE_INFO surface_info);
  // The strips' windows cut the current draw into bands: drawn once into the
  // frame, others into every band.
  bool IsFrameSpace() const { return frame_space_; }
  // Makes the draw's plan, or fails the session for what can't be drawn merged.
  void CheckDraw(const DrawInfo& draw);
  // The frame rows a strip-own resolve of the merged first strip and its clear
  // reach down to, 0 for others.
  uint32_t NoteResolve(TraceWriter& trace_writer, uint32_t& clear_bottom_out);
  // NoteDrawTiles has to be called for the render targets of draws.
  bool checking_draw_tiles() const {
    return learning() && !failed_ && candidate_.IsValid();
  }
  // Fails the session for a render target running past the EDRAM, or in the
  // last strip reaching the strip surface's rows past the frame.
  void NoteDrawTiles(uint32_t base_tiles, uint32_t length_tiles, bool banded);
  // The whole band counts: a draw's rows are only known roughly.
  bool CheckBandFitsEdram(uint32_t base_tiles);
  // The session can't be merged, or the merged first strip has to recover, or a
  // later strip went wrong. False.
  bool Fail(const char* reason) { return Fail(reason, strip_index_); }

 private:
  // IsBanded for the current RB_SURFACE_INFO.
  bool IsSurfaceBanded() const;
  // The strips' windows or window offsets place the current draw in the frame.
  bool IsPlacedInFrame() const;
  // The current draw, on another surface, is one every strip does the same: at
  // the same place in its EDRAM, without a texture (a strip may have resolved
  // it), and counted by no query.
  bool IsEveryStripsOwnDraw(const DrawInfo& draw) const;
  // CheckDraw, but for the plan.
  void NoteDraw(const DrawInfo& draw, bool banded);
  // Verified sessions with the same layout in a row before strips are merged.
  static constexpr uint32_t kLearnSessions = 2;
  // Merged sessions between two verifying (unmerged) ones.
  static constexpr uint32_t kRelearnInterval = 300;
  // Sessions unmerged after a failed merge, twice as many after each further
  // one: up to 1,920 if it recovered, 7,680 if the frame may be wrong.
  static constexpr uint32_t kCooldownSessions = 120;
  static constexpr uint32_t kMaxFirstStripCooldownShift = 4;
  static constexpr uint32_t kMaxLaterStripCooldownShift = 6;
  // The last ones of a pause are recorded, to merge right after it.
  static constexpr uint32_t kCooldownRecordedSessions = 4;
  // Swaps without a merged session after which another layout may merge.
  static constexpr uint32_t kLayoutUnusedSwaps = 30;
  // Learning sessions of a pass that fail in a row before it runs unrecorded,
  // for 16 sessions at first, twice as many after each failing relearn.
  static constexpr uint32_t kDormantAfterSessions = 4;
  static constexpr uint32_t kDormantMaxSessions = 256;

  enum class Mode {
    kLearn,
    kMerged,
    // A merged first strip failed, the later strips run normally.
    kRecovered,
  };

  struct Record {
    uint64_t mask;
    uint64_t hash;
    uint32_t opcode;
    bool executed;
  };
  // The registers a register or constant write packet sets.
  struct RegisterWrites {
    uint32_t base = 0;
    uint32_t count = 0;
    // From dword payload_first of the payload, or big-endian from guest memory.
    const RingBuffer::ReadRange* payload = nullptr;
    uint32_t payload_first = 0;
    const uint32_t* memory = nullptr;
    uint32_t value(uint32_t index) const;
  };
  struct OwnLatest {
    uint32_t reg;
    uint32_t value;
    // Written by something else since.
    bool stale = false;
    // A draw read it while it held the strip's own value.
    bool read = false;
  };
  struct OwnValue {
    uint32_t reg;
    uint32_t value;
    bool operator==(const OwnValue& other) const = default;
  };
  // What kind of draw a draw packet is, as far as the strips' own registers
  // are concerned.
  enum DrawKind : uint8_t {
    kDrawKindOwn = 1 << 0,
    kDrawKindResolve = 1 << 1,
    // Writes no color or depth and no query counts it: it isn't compared.
    kDrawKindNoOutput = 1 << 2,
  };
  // RB_HIZCONTROL hiz_enable, the only bit of it Xenia reads.
  static constexpr uint32_t kHiZEnableBit = 1 << 1;
  // RB_COPY_CONTROL color_clear_enable and depth_clear_enable.
  static constexpr uint32_t kResolveClearBits = 0b11 << 8;
  enum DrawWindow : uint8_t {
    // A draw on the strip surface (CheckDraw).
    kDrawWindowBanded = 1 << 0,
    // PA_SU_SC_MODE_CNTL vtx_window_offset_enable.
    kDrawWindowVertexOffset = 1 << 1,
    // PA_SC_WINDOW_SCISSOR_TL window_offset_disable.
    kDrawWindowScissorOffsetDisabled = 1 << 2,
    // The strips' window offsets, and any window registers, differ
    // (DeriveLayout).
    kDrawWindowOffsetDiffers = 1 << 3,
    kDrawWindowDiffers = 1 << 4,
  };
  // PA_SC_WINDOW_SCISSOR_TL and _BR.
  struct WindowScissor {
    uint32_t tl = 0;
    uint32_t br = 0;
    bool IsEmpty() const {
      return (tl & 0x3FFF) >= (br & 0x3FFF) ||
             ((tl >> 16) & 0x3FFF) >= ((br >> 16) & 0x3FFF);
    }
    bool operator==(const WindowScissor& other) const = default;
  };
  // A draw or a resolve of a strip.
  struct Step {
    // DrawKind and DrawWindow (CheckDraw) bits.
    uint8_t kind = 0;
    uint8_t window_bits = 0;
    // IsFrameSpace when it was checked or merged.
    bool frame_space = false;
    // Its own, and the one it's merged in.
    WindowScissor window, merged_window;
    // The own values it sees in Strip::own_values, shared with the step before
    // if the same.
    uint32_t own_begin = 0, own_end = 0;
    // Null for resolves and draws that aren't drawn. They live as long as the
    // pipeline cache.
    const Shader* vertex_shader = nullptr;
    const Shader* pixel_shader = nullptr;
    // HashDrawState or HashResolveState, while learning, and HashDrawOwnState.
    uint64_t state = 0;
    uint64_t own_state = 0;
    // Whether the shaders may read a register of the float constants.
    bool ReadsFloat(uint32_t reg) const;
  };
  struct Strip {
    uint64_t bits = 0;
    std::vector<Record> records;
    std::vector<ResolveRecord> own_resolves;
    std::vector<Step> steps;
    // Those of a step are sorted by register.
    std::vector<OwnValue> own_values;
    // NoteOwnDrawVertices, for each own draw.
    struct OwnDrawVertices {
      // Index among the strip's draws, and among its own ones.
      uint32_t draw;
      uint32_t own_draw;
      uint64_t hash;
      // For MatchClippedQuad: the vertices, host endian, of a single small
      // binding; whether the vertex rows are the band's pixel rows; and the
      // band's top edge, -0.5 with pixel centers at integers.
      uint64_t vertex_shader_hash = 0;
      std::vector<uint32_t> words;
      // The EDRAM tile height in pixel rows of the surface it draws to.
      uint32_t tile_height = 16;
      bool rows_are_band_rows = false;
      float row_top = 0.0f;
    };
    std::vector<OwnDrawVertices> own_draw_vertices;
    // The latest own value of every register it wrote itself, sorted by
    // register.
    std::vector<OwnLatest> own_shadow;
    // Float constant vectors set since the session began, by any packet.
    uint64_t floats_written[8] = {};
    // RB_SAMPLE_COUNT_ADDR at each occlusion query event.
    std::vector<uint32_t> query_addresses;
    uint32_t draws = 0;
    // Resolves among the draws, in a recovered session.
    uint32_t recovered_resolves = 0;
    // Own ones among the draws, with resolves.
    uint32_t own_draws = 0;
    // The strip's latest own value of a register, null if it wrote none.
    const OwnLatest* FindOwn(uint32_t reg) const;
    void Clear();
  };

  // Of the given strip.
  bool Fail(const char* reason, uint32_t strip);
  void BeginSession(uint64_t bin_select);
  void BeginStrip(uint64_t bin_select);
  void EndStrip();
  // False if it failed.
  bool NoteOwnDrawVertices(const Shader* vertex_shader);
  // Whether the merged first strip noted the vertices of this same draw.
  bool IsNotedInFirstStrip(const Strip& strip) const;
  // Learns from a recorded session.
  void EndRecordedSession();
  void EndSession();
  // Whether another pass of the recent frames may merge and saves more draws.
  bool HasLargerCandidate() const;
  // The current session's merge didn't hold, was refused or found no carry.
  void NoteFailedMerge();
  // Nothing drawn or resolved in it.
  bool IsSessionEmpty() const;
  // Saves what the merged resolve overwrites for the later strips, if the strip
  // has read it. False if it can't.
  bool SaveLaterStripRows(TraceWriter& trace_writer, uint32_t resolve_bottom);
  bool SaveMemory(uint32_t start, uint32_t end, bool read,
                  size_t first_overwritten = 0);
  // Calls it with each word of read_pages_ and the memory's bits in it until it
  // returns false. Whether it never did.
  template <typename Function>
  static bool ForEachReadPages(uint32_t start, uint32_t length,
                               Function function);
  // Notes the memory a draw of the merged first strip reads through textures.
  void NoteTextureReads(const Shader* shader);
  // Whether the first strip's draws so far have read any of the memory.
  bool HasReadMemory(uint32_t start, uint32_t length) const;
  // False if a packet is predicated on some strips but not all.
  bool CheckMasks();
  // Takes the draws only the first strip does (4D530919's depth through another
  // surface, D3D's clear of the first tile) out of the comparison. Learning,
  // finds them. False if a merged first strip has fewer.
  bool DropFirstStripDraws(std::vector<uint32_t>& own_draws);
  // False if the strip differs from the first one.
  bool CompareStrip(uint32_t index, const Layout& layout);
  // Whether the last strip's own draw is the first strip's clipped to the
  // frame: D3D's tiling clear quad, but for the bottom vertices' rows.
  bool MatchClippedQuad(const Strip::OwnDrawVertices& first,
                        const Strip::OwnDrawVertices& last,
                        const Layout& layout) const;
  static constexpr uint32_t kMaxClippedQuadDwords = 64;
  // False if the session isn't one. The later strips of a merged session skip
  // their resolves, which then aren't checked.
  bool DeriveLayout(Layout& layout_out, bool check_resolves);
  // False if merging can't reproduce the values a draw sees in the strips.
  bool CheckOwnValues(uint32_t reg, const uint32_t* values, uint8_t kind,
                      int32_t& band_rows);
  // Whether they are whole strips one below the other, the last one maybe
  // clipped.
  static bool AreStripWindows(const WindowScissor* windows, uint32_t count);
  // The window of the frame that they cut into bands. False if there is none.
  static bool CombineWindows(const WindowScissor* windows, uint32_t count,
                             uint32_t band_rows, WindowScissor& window_out);
  // The windows the packets up to here set for the later strips, by their
  // masks.
  void NoteStripWindows(const RegisterWrites& writes, uint64_t mask);
  // Without a layout, the surface of the strip's first own resolve.
  bool IsStripSurface(const Strip& strip) const;
  // Whether a resolve sees the strip's own destination or window offset.
  bool SeesOwnPlacement(const Strip& strip) const;
  // Sets OwnLatest::read. Fails a merged session for a constant the verified
  // ones didn't read.
  void NoteOwnFloatReads();
  void HashDrawOwnState(Strip& strip);
  // False for packets that aren't register or constant writes.
  bool GetRegisterWrites(uint32_t opcode, const RingBuffer::ReadRange& payload,
                         RegisterWrites& writes_out) const;
  void MarkOwnStale(uint32_t base, uint32_t count);
  void RecordOwnWrites(const RegisterWrites& writes);
  // Marks float constants among the registers in Strip::floats_written.
  void NoteFloatWrites(uint32_t base, uint32_t count);
  bool ReadsOwnConstants(const Shader* shader, bool is_pixel_shader) const;
  // What a draw or a resolve reads, but for the strip's own.
  uint64_t HashDrawState(const DrawInfo& draw);
  uint64_t HashResolveState() const;
  void RestoreWindowScissor();

  RegisterFile& register_file_;
  uint32_t edram_tile_count_ = xenos::kEdramTileCount;
  const Memory* memory_;
  std::vector<uint32_t> draw_own_scratch_;
  Backend* backend_ = nullptr;

  bool session_open_ = false;
  // A learning session is recorded until it fails, a dormant one not at all.
  bool recording_ = false;
  bool dormant_ = false;
  // A dormant session past kSessionSlots, whose slot is the carry's session's.
  bool leaves_slot_ = false;
  Mode mode_ = Mode::kLearn;
  // Merging begins at the first draw: a session without one (555308AE opens one
  // before each drawing one) changes nothing.
  bool merge_planned_ = false;
  uint64_t current_select_ = 0;
  uint32_t strip_index_ = 0;
  uint32_t strip_count_ = 0;
  uint64_t strip_bits_union_ = 0;
  // Of the pass's last session with more than one strip.
  uint64_t previous_strip_bits_union_ = 0;
  Strip strips_[kMaxStrips];
  bool failed_ = false;
  // Strip-own resolves the merged first strip has done.
  uint32_t merged_resolves_ = 0;
  // The 4 KB pages the first strip has read through textures. A strip that
  // reads memory and then resolves to it (434307D2) would read the merged
  // result if it runs after a failure.
  static constexpr uint32_t kReadPageBits = 12;
  uint64_t read_pages_[(0x20000000 >> kReadPageBits) / 64] = {};
  // Fetch constants noted there, by address.
  xenos::xe_gpu_texture_fetch_t read_fetches_[256] = {};
  // What merged resolves have overwritten, start and end.
  std::vector<std::pair<uint32_t, uint32_t>> overwritten_memory_;
  uint32_t saved_bytes_ = 0;
  // Draws the merged first strip has drawn for every strip, and whether the
  // current one is among them.
  uint32_t merged_draws_ = 0;
  bool draw_counted_ = false;
  const char* failure_reason_ = nullptr;
  uint32_t failure_strip_ = 0;
  bool current_packet_own_ = false;
  bool resolve_own_ = false;
  bool first_strip_draw_ = false;
  DrawPlan draw_plan_;
  // EDRAM bases the strips before the last drew to on the strip surface.
  std::vector<uint32_t> banded_bases_;
  bool frame_space_ = false;
  // The registers hold the current draw's window in the frame, not
  // window_saved_.
  bool window_extended_ = false;
  WindowScissor window_saved_;
  // NoteStripWindows. Known registers: bit 0 TL, bit 1 BR.
  WindowScissor strip_windows_[kMaxStrips];
  uint8_t strip_windows_set_[kMaxStrips] = {};
  // An unmerged session that leaves the carry, and that all strips so far have.
  bool seed_planned_ = false;
  bool seeding_ = false;

  // Of the pass's last session, from its slot.
  Layout candidate_;
  // Merged sessions since the last learning one.
  uint32_t merged_since_learning_ = 0;

  // What is known of a tiling pass, by its order in the frame. Those past the
  // last slot share it.
  struct SessionSlot {
    Layout candidate;
    // In a row, with that layout.
    uint32_t verified_sessions = 0;
    uint32_t merged_since_learning = 0;
    uint64_t previous_strip_bits_union = 0;
    // In a row (kDormantAfterSessions).
    uint32_t failed_sessions = 0;
    // Left to run unrecorded, and the length of the last such run.
    uint32_t dormant_sessions = 0;
    uint32_t dormant_length = 0;
    // What merging it saves, and when it last ran.
    uint32_t later_draws = 0;
    uint32_t last_swap = 0;
    // In a row. From kFailedMerges on it sits out while another pass can merge,
    // for as many relearns of that one, doubling.
    uint32_t failed_merges = 0;
    uint32_t sits_out = 0;
  };
  static constexpr uint32_t kSessionSlots = 4;
  static constexpr uint32_t kFailedMerges = 2;
  static constexpr uint32_t kMaxSitsOutShift = 4;
  SessionSlot slots_[kSessionSlots];
  uint32_t slot_ = 0;
  // Tiling sessions since the last swap (up to the last slot).
  uint32_t frame_sessions_ = 0;
  // The same without that limit, and the current session's.
  uint32_t frame_session_order_ = 0;
  uint32_t session_order_ = 0;
  // Of the session that left the carry, merged or seeding it.
  static constexpr uint32_t kNoCarry = UINT32_MAX;
  uint32_t carry_session_order_ = kNoCarry;

  // What merged sessions use, until none has merged for kLayoutUnusedSwaps.
  Layout layout_;
  uint32_t unused_swaps_ = 0;
  uint32_t swaps_ = 0;
  // Of merged sessions, for the length of the next pause.
  uint32_t later_strip_failures_ = 0;
  uint32_t first_strip_failures_ = 0;
  // Sessions left before merging may resume after a failure.
  uint32_t cooldown_sessions_ = 0;
  uint64_t sessions_ = 0;
  // Vectors (0-511) that strip-own packets have written.
  std::vector<uint32_t> own_float_constants_;
  // DeriveLayout: Layout::unread_own_constants of the session so far.
  std::vector<uint32_t> unread_own_constants_;

  std::vector<uint32_t> draw_state_scratch_;
};

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_STRIP_MERGE_H_
