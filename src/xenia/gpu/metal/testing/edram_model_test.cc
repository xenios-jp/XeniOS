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
#include <initializer_list>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/edram_model.h"

namespace xe {
namespace gpu {
namespace metal {
namespace edram_model {
namespace test {

using Content = Piece::Content;
using Load = PassPlan::Load;

constexpr uint8_t kDepthStencil = kPlaneDepth | kPlaneStencil;
constexpr Layout kLayout = {4, 8, 4, false, 32};
constexpr Rect kAll = {0, 0, 32, 32};
constexpr Value kBlue = {0x000000FF000000FF};
constexpr Value kRed = {0xFF000000FF000000};

constexpr Target::TileRun kAllTiles[] = {{0, 32, 0, 0}};

static Target::Taking TakeAll(Target& source, bool keeps_bits = true) {
  Target::Taking taking;
  taking.runs = kAllTiles;
  taking.source = &source;
  taking.keeps_bits = keeps_bits;
  return taking;
}

static PassPlan Plan(std::initializer_list<Target*> targets,
                     const Rect& area = kAll, bool is_open = false) {
  PassPlan plan;
  plan.area = area;
  plan.is_open = is_open;
  for (Target* target : targets) {
    const Rect owned = target->layout().GetBounds();
    plan.attachments.emplace_back(*target, owned, owned);
  }
  return plan;
}

// A pass with this one alone, for which nothing has to be made first.
static PassPlan::Attachment BeginPass(Target& target, const Rect& area = kAll) {
  PassPlan plan = Plan({&target}, area);
  REQUIRE(!plan.Plan());
  CHECK(plan.Begin());
  return plan.attachments[0];
}

// One that has everything in its texture.
struct Drawn : Target {
  Drawn(const Layout& layout, uint8_t planes) : Target(layout, planes) {
    NoteWritten(layout.GetBounds(), planes);
  }
};

TEST_CASE("EDRAM model tile runs", "[edram_model]") {
  Rect rects[Layout::kMaxRects];
  REQUIRE(kLayout.GetRects(4, 8, rects) == 1);
  CHECK(rects[0] == Rect{0, 4, 32, 12});
  REQUIRE(kLayout.GetRects(1, 2, rects) == 1);
  CHECK(rects[0] == Rect{8, 0, 24, 4});
  REQUIRE(kLayout.GetRects(3, 10, rects) == 3);
  CHECK(rects[0] == Rect{24, 0, 32, 4});
  CHECK(rects[1] == Rect{0, 4, 32, 12});
  CHECK(rects[2] == Rect{0, 12, 8, 16});
}

TEST_CASE("EDRAM model loads", "[edram_model]") {
  Drawn target(kLayout, kPlaneColor);
  CHECK(BeginPass(target).color_or_depth.load == Load::kLoad);

  SECTION("A new one has nothing to load") {
    Target fresh(kLayout, kPlaneColor);
    CHECK(BeginPass(fresh).color_or_depth.load == Load::kDontCare);
  }
  SECTION("A clear no load can do is drawn") {
    target.SetValue(kAll, kPlaneColor, kBlue);
    PassPlan plan = Plan({&target});
    REQUIRE(!plan.Plan());
    CHECK(plan.attachments[0].color_or_depth.load == Load::kClear);
    plan.attachments[0].can_clear_at_load = false;
    REQUIRE(!plan.Plan());
    CHECK(plan.attachments[0].color_or_depth.load == Load::kDontCare);
    REQUIRE(plan.attachments[0].draws.size() == 1);
    CHECK(plan.attachments[0].draws[0].value == kBlue);
    // It isn't in the texture before the pass.
    CHECK(target.GetWaitingArea() == kAll);
    CHECK(plan.Begin());
    CHECK(target.GetWaitingArea().IsEmpty());
    // What a pass had is loaded then.
    PassPlan next = Plan({&target});
    next.attachments[0].can_clear_at_load = false;
    REQUIRE(!next.Plan());
    CHECK(next.attachments[0].color_or_depth.load == Load::kLoad);
    CHECK(next.attachments[0].draws.empty());
  }

  SECTION("A clear of everything is the load action") {
    target.SetValue({0, 0, 32, 16}, kPlaneColor, kBlue);
    target.SetValue({0, 16, 32, 32}, kPlaneColor, kBlue);
    const PassPlan::Attachment begin = BeginPass(target);
    CHECK(begin.color_or_depth.load == Load::kClear);
    CHECK(begin.color_or_depth.clear_value == kBlue);
    CHECK(begin.draws.empty());
  }
  SECTION("A clear of a part is drawn") {
    target.SetValue({0, 0, 32, 16}, kPlaneColor, kBlue);
    const PassPlan::Attachment begin = BeginPass(target);
    CHECK(begin.color_or_depth.load == Load::kLoad);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].rect == Rect{0, 0, 32, 16});
  }
  SECTION("The larger of two clears is the load action") {
    target.SetValue(kAll, kPlaneColor, kBlue);
    target.SetValue({8, 8, 16, 16}, kPlaneColor, kRed);
    const PassPlan::Attachment begin = BeginPass(target);
    CHECK(begin.color_or_depth.load == Load::kClear);
    CHECK(begin.color_or_depth.clear_value == kBlue);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].value == kRed);
  }
  SECTION("Below the area it keeps waiting") {
    target.SetValue(kAll, kPlaneColor, kBlue);
    CHECK(BeginPass(target, {0, 0, 32, 16}).color_or_depth.load ==
          Load::kClear);
    CHECK(target.NoteWritten({0, 0, 32, 16}, kPlaneColor));
    CHECK(!target.NoteWritten({0, 0, 32, 17}, kPlaneColor));
  }
  SECTION("A clear isn't the load action above what the texture has") {
    target.SetValue({0, 0, 32, 16}, kPlaneColor, kBlue);
    const PassPlan::Attachment begin = BeginPass(target, {0, 0, 32, 16});
    CHECK(begin.color_or_depth.load == Load::kLoad);
    CHECK(begin.draws.size() == 1);
  }
  SECTION("What the first draw overwrites isn't loaded") {
    target.SetUndefined(kAll, kPlaneColor);
    CHECK(target.DropDeadStore(kAll));
    CHECK(BeginPass(target).color_or_depth.load == Load::kDontCare);
    CHECK(target.NoteWritten({0, 0, 8, 8}, kPlaneColor));
    CHECK(!target.DropDeadStore(kAll));
  }
}

TEST_CASE("EDRAM model keeps only what is owned", "[edram_model]") {
  constexpr Rect kUpper = {0, 0, 32, 16}, kLower = {0, 16, 32, 32};
  Drawn target(kLayout, kPlaneColor);
  auto begin = [&](const Rect& owned) {
    PassPlan plan;
    plan.area = kAll;
    plan.attachments.emplace_back(target, owned, owned);
    REQUIRE(!plan.Plan());
    CHECK(plan.Begin());
    return plan.attachments[0];
  };

  SECTION("What another one took isn't loaded") {
    target.SetUndefined(kUpper, kPlaneColor);
    CHECK(begin(kAll).color_or_depth.load == Load::kLoad);
    CHECK(begin(kUpper).color_or_depth.load == Load::kDontCare);
    // It isn't there anymore.
    CHECK(begin(kAll).color_or_depth.load == Load::kDontCare);
  }
  SECTION("What is owned is loaded") {
    CHECK(begin(kUpper).color_or_depth.load == Load::kLoad);
    target.SetValue({0, 0, 32, 8}, kPlaneColor, kBlue);
    CHECK(begin(kUpper).color_or_depth.load == Load::kLoad);
  }
  SECTION("Nor is what waits there drawn") {
    target.SetValue(kUpper, kPlaneColor, kBlue);
    target.SetValue(kLower, kPlaneColor, kRed);
    const PassPlan::Attachment attachment = begin(kLower);
    CHECK(attachment.color_or_depth.load == Load::kClear);
    CHECK(attachment.color_or_depth.clear_value == kRed);
    CHECK(attachment.draws.empty());
  }
  SECTION("The host depth alone isn't loaded beside a clear") {
    Drawn depth(kLayout, kDepthStencil);
    PassPlan plan;
    plan.area = kAll;
    plan.attachments.emplace_back(depth, kAll, kLower);
    REQUIRE(!plan.Plan());
    CHECK(plan.attachments[0].color_or_depth.load == Load::kLoad);
    CHECK(plan.attachments[0].owned == kAll);
    depth.SetValue(kLower, kDepthStencil, kRed);
    REQUIRE(!plan.Plan());
    CHECK(plan.attachments[0].color_or_depth.load == Load::kClear);
    CHECK(plan.Begin());
    for (const Piece& piece : depth.pieces()) {
      CHECK(piece.content != Content::kUndefined);
      if (piece.planes & kPlaneDepth) {
        CHECK(piece.in_texture);
        CHECK(piece.value == kRed);
      }
    }
    CHECK(!depth.DropDeadStore(kAll));
  }
  SECTION("Or stored") {
    target.SetUndefined(kUpper, kPlaneColor);
    CHECK(!target.DropDeadStore(kAll));
    CHECK(target.DropDeadStore(kUpper));
    CHECK(target.DropDeadStore(Rect()));
  }
}

TEST_CASE("EDRAM model doesn't store what something else replaces",
          "[edram_model]") {
  SECTION("A clear") {
    Drawn target(kLayout, kPlaneColor);
    target.SetValue({0, 0, 32, 16}, kPlaneColor, kBlue);
    CHECK(!target.DropDeadStore(kAll));
    target.SetValue(kAll, kPlaneColor, kBlue);
    CHECK(target.DropDeadStore(kAll));
    CHECK(BeginPass(target).color_or_depth.load == Load::kClear);
    // The texture has it now.
    CHECK(!target.DropDeadStore(kAll));
  }
  SECTION("A clear of the stencil alone") {
    Drawn target(kLayout, kDepthStencil);
    target.SetValue(kAll, kPlaneStencil, kBlue);
    CHECK(!target.DropDeadStore(kAll));
  }
  SECTION("A copy") {
    Drawn a(kLayout, kPlaneColor), b(kLayout, kPlaneColor);
    REQUIRE(!b.Take(TakeAll(a)));
    CHECK(b.DropDeadStore(kAll));
    // The copy reads it.
    CHECK(!a.DropDeadStore(kAll));
    CHECK(BeginPass(b).draws.size() == 1);
  }
  SECTION("Not if the copy keeps the depth it has") {
    Drawn color(kLayout, kPlaneColor), depth(kLayout, kDepthStencil);
    Target::Taking taking = TakeAll(color);
    taking.host_depth_source = &depth;
    REQUIRE(!depth.Take(taking));
    CHECK(!depth.DropDeadStore(kAll));
  }
}

TEST_CASE("EDRAM model depth and stencil", "[edram_model]") {
  Drawn target(kLayout, kDepthStencil);
  target.SetValue(kAll, kPlaneStencil, kBlue);
  const PassPlan::Attachment begin = BeginPass(target);
  CHECK(begin.color_or_depth.load == Load::kLoad);
  CHECK(begin.stencil.load == Load::kClear);
  CHECK(begin.draws.empty());
}

TEST_CASE("EDRAM model copies", "[edram_model]") {
  Drawn a(kLayout, kPlaneColor), b(kLayout, kPlaneColor),
      c(kLayout, kPlaneColor);

  SECTION("A quad cuts the copy") {
    REQUIRE(!b.Take(TakeAll(a)));
    b.SetUndefined({0, 0, 32, 24}, kPlaneColor);
    const PassPlan::Attachment begin = BeginPass(b);
    CHECK(begin.color_or_depth.load == Load::kDontCare);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].rect == Rect{0, 24, 32, 32});
    CHECK(begin.draws[0].source.target == &a);
    CHECK(a.readers().empty());
    CHECK(a.DropDeadStore(kAll));
  }
  SECTION("A copy of a value is the value") {
    a.SetValue(kAll, kPlaneColor, kBlue);
    REQUIRE(!b.Take(TakeAll(a)));
    CHECK(a.readers().empty());
    CHECK(BeginPass(b).color_or_depth.clear_value == kBlue);
  }
  SECTION("Also where a copy would lose bits") {
    Target cleared(kLayout, kPlaneColor), taker(kLayout, kPlaneColor);
    cleared.SetValue(kAll, kPlaneColor, kBlue);
    REQUIRE(!taker.Take(TakeAll(cleared, false)));
    CHECK(BeginPass(taker).color_or_depth.load == Load::kClear);
  }
  SECTION("A clear of some rows is one with another pitch too") {
    Drawn cleared(kLayout, kPlaneColor);
    Target taker({2, 8, 4, false, 32}, kPlaneColor);
    cleared.SetValue({0, 8, 32, 24}, kPlaneColor, kBlue);
    REQUIRE(!taker.Take(TakeAll(cleared)));
    const PassPlan::Attachment begin = BeginPass(taker, {0, 0, 16, 64});
    uint64_t values = 0, copies = 0;
    for (const Piece& piece : begin.draws) {
      const bool is_value = piece.content == Content::kValue;
      CHECK(is_value == (piece.rect.top >= 16 && piece.rect.bottom <= 48));
      (is_value ? values : copies) += piece.rect.Area();
    }
    CHECK(values + (begin.color_or_depth.load == Load::kClear ? 512 : 0) ==
          512);
    CHECK(copies == 512);
  }
  SECTION("A clear of whole pixels is one with other samples too") {
    // 4 samples in a pixel, and 1.
    const Layout samples = {4, 4, 2, false, 32};
    Drawn cleared(samples, kDepthStencil), taker(kLayout, kDepthStencil),
        back(samples, kDepthStencil);
    cleared.SetValue({1, 1, 5, 3}, kPlaneStencil, kBlue);
    Target::Taking taking = TakeAll(cleared);
    taking.keeps_host_depth = true;
    REQUIRE(!taker.Take(taking));
    const auto is_value = [](const Piece& piece) {
      return piece.content == Content::kValue;
    };
    const auto& pieces = taker.pieces();
    auto value = std::find_if(pieces.begin(), pieces.end(), is_value);
    REQUIRE(value != pieces.end());
    CHECK(value->rect == Rect{2, 2, 10, 6});
    CHECK(value->planes == kPlaneStencil);
    CHECK(value->value == kBlue);

    // What isn't whole pixels has to be in the texture first.
    taker.SetValue({1, 0, 8, 8}, kPlaneStencil, kRed);
    taking = TakeAll(taker);
    taking.keeps_host_depth = true;
    CHECK(back.Take(taking) == &taker);
  }
  SECTION("A clear of the stencil in between leaves the depth in place") {
    const Layout samples = {4, 4, 2, false, 32};
    Drawn owner(kLayout, kDepthStencil), cleared(samples, kDepthStencil);
    Target::Taking taking = TakeAll(owner);
    taking.keeps_host_depth = true;
    REQUIRE(!cleared.Take(taking));
    cleared.SetValue({0, 0, 16, 7}, kPlaneStencil, kBlue);
    taking.source = &cleared;
    REQUIRE(!owner.Take(taking));
    CHECK(cleared.readers().empty());
    const PassPlan::Attachment begin = BeginPass(owner);
    CHECK(begin.color_or_depth.load == Load::kLoad);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].rect == Rect{0, 0, 32, 14});
    CHECK(begin.draws[0].planes == kPlaneStencil);
  }
  SECTION("A draw to the stencil in between has the depth copied with it") {
    const Layout samples = {4, 4, 2, false, 32};
    Drawn owner(kLayout, kDepthStencil), drawn(samples, kDepthStencil);
    Target::Taking taking = TakeAll(owner);
    taking.keeps_host_depth = true;
    REQUIRE(!drawn.Take(taking));
    BeginPass(drawn, {0, 0, 16, 16});
    CHECK(drawn.NoteWritten({0, 0, 16, 16}, kPlaneStencil));
    taking.source = &drawn;
    REQUIRE(!owner.Take(taking));
    const PassPlan::Attachment begin = BeginPass(owner);
    CHECK(begin.color_or_depth.load == Load::kDontCare);
    CHECK(begin.stencil.load == Load::kDontCare);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].planes == kDepthStencil);
  }
  SECTION("A copy of a copy is one of the first source") {
    REQUIRE(!b.Take(TakeAll(a)));
    REQUIRE(!c.Take(TakeAll(b)));
    CHECK(b.readers().empty());
    CHECK(a.readers() == std::vector<Target*>{&c});
  }
  SECTION("Unless the copy between lost bits") {
    REQUIRE(!b.Take(TakeAll(a, false)));
    CHECK(c.Take(TakeAll(b)) == &b);
    BeginPass(b);
    REQUIRE(!c.Take(TakeAll(b)));
    CHECK(b.readers() == std::vector<Target*>{&c});
  }
  SECTION("Straight back there is nothing to copy") {
    const bool made = GENERATE(false, true);
    REQUIRE(!b.Take(TakeAll(a)));
    if (made) {
      BeginPass(b);
    }
    REQUIRE(!a.Take(TakeAll(b)));
    CHECK(a.readers().empty());
    const PassPlan::Attachment begin = BeginPass(a);
    CHECK(begin.color_or_depth.load == Load::kLoad);
    CHECK(begin.draws.empty());
    // Nor once more, if the other texture ever got it.
    REQUIRE(!b.Take(TakeAll(a)));
    CHECK(BeginPass(b).draws.size() == (made ? 0 : 1));
  }
  SECTION("Straight back below a clear of the depth") {
    Drawn depth(kLayout, kDepthStencil), other(kLayout, kDepthStencil);
    auto take = [](Target& to, Target& from) {
      Target::Taking taking = TakeAll(from);
      taking.keeps_host_depth = true;
      return to.Take(taking);
    };
    REQUIRE(!take(depth, other));
    BeginPass(depth);
    depth.NoteWritten(kAll, kPlaneDepth);
    REQUIRE(!take(other, depth));
    // The rest of the depth waits for the texture that takes the tiles back.
    other.SetValue({0, 0, 24, 32}, kPlaneDepth, kBlue);
    REQUIRE(!take(depth, other));
    const PassPlan::Attachment begin = BeginPass(depth);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].content == Content::kValue);
  }
  SECTION("Another render target at its address isn't where it came from") {
    std::optional<Drawn> gone;
    gone.emplace(kLayout, kPlaneColor);
    REQUIRE(!b.Take(TakeAll(*gone)));
    BeginPass(b);
    gone.emplace(kLayout, kPlaneColor);
    REQUIRE(!gone->Take(TakeAll(b)));
    CHECK(BeginPass(*gone).draws.size() == 1);
  }
  SECTION("Its own depth isn't made for tiles it clears") {
    Target depth(kLayout, kDepthStencil);
    depth.SetValue(kAll, kDepthStencil, kBlue);
    Target::Taking taking = TakeAll(a);
    taking.host_depth_source = &depth;
    CHECK(depth.Take(taking) == &depth);
    depth.SetUndefined(kAll, kDepthStencil);
    REQUIRE(!depth.Take(taking));
    depth.SetValue(kAll, kDepthStencil, kRed);
    const PassPlan::Attachment begin = BeginPass(depth);
    CHECK(begin.color_or_depth.load == Load::kClear);
    CHECK(begin.draws.empty());
  }
  SECTION("Straight back when the host depth is gone") {
    Drawn depth(kLayout, kDepthStencil);
    auto host_depth = std::make_unique<Drawn>(kLayout, kDepthStencil);
    Target::Taking taking = TakeAll(a);
    taking.host_depth_source = host_depth.get();
    REQUIRE(!depth.Take(taking));
    BeginPass(depth);
    host_depth.reset();
    REQUIRE(!a.Take(TakeAll(depth)));
    CHECK(BeginPass(a).draws.empty());
  }
  SECTION("Host depth of one encoding isn't one of the other") {
    Drawn host_depth(kLayout, kDepthStencil), depth(kLayout, kDepthStencil),
        other_encoding(kLayout, kDepthStencil);
    Target::Taking taking = TakeAll(a);
    taking.host_depth_source = &host_depth;
    REQUIRE(!depth.Take(taking));
    REQUIRE(!other_encoding.Take(TakeAll(depth)));
    const PassPlan::Attachment begin = BeginPass(other_encoding);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].source.target == &a);
    CHECK(!begin.draws[0].host_depth_source.target);
  }
  SECTION("Host depth doesn't come back through color") {
    Drawn depth(kLayout, kDepthStencil), copy(kLayout, kDepthStencil),
        color(kLayout, kPlaneColor), last(kLayout, kDepthStencil);
    Target::Taking taking = TakeAll(depth);
    taking.keeps_host_depth = true;
    REQUIRE(!copy.Take(taking));
    REQUIRE(!color.Take(TakeAll(copy)));
    CHECK(last.Take(TakeAll(color)) == &color);
  }
  SECTION("Depth isn't kept beside a copy with its host depth") {
    Drawn d24s8(kLayout, kDepthStencil), same(kLayout, kDepthStencil),
        other(kLayout, kDepthStencil), color(kLayout, kPlaneColor);
    Target::Taking taking = TakeAll(d24s8);
    // The other format and color may ask for it later.
    REQUIRE(!other.Take(taking));
    BeginPass(other);
    CHECK(BeginPass(d24s8).color_or_depth.load == Load::kLoad);
    REQUIRE(!color.Take(taking));
    BeginPass(color);
    CHECK(BeginPass(d24s8).color_or_depth.load == Load::kLoad);
    taking.keeps_host_depth = true;
    REQUIRE(!same.Take(taking));
    CHECK(BeginPass(same).draws.size() == 1);
    CHECK(BeginPass(d24s8).color_or_depth.load == Load::kDontCare);
  }
  SECTION("Straight back with the colors converted there is") {
    REQUIRE(!b.Take(TakeAll(a)));
    BeginPass(b);
    Target::Taking taking = TakeAll(b, false);
    taking.converts_values = true;
    REQUIRE(!a.Take(taking));
    const PassPlan::Attachment begin = BeginPass(a);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].converts_values);
  }
  SECTION("A conversion is of what its own source has") {
    REQUIRE(!b.Take(TakeAll(a)));
    Target::Taking taking = TakeAll(b, false);
    taking.converts_values = true;
    CHECK(c.Take(taking) == &b);
    BeginPass(b);
    REQUIRE(!c.Take(taking));
    const PassPlan::Attachment begin = BeginPass(c);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].source.target == &b);
    CHECK(begin.draws[0].converts_values);
  }
  SECTION("Back after a draw there is") {
    REQUIRE(!b.Take(TakeAll(a)));
    BeginPass(b);
    CHECK(b.NoteWritten({0, 0, 1, 1}, kPlaneColor));
    REQUIRE(!a.Take(TakeAll(b)));
    CHECK(BeginPass(a).draws.size() == 1);
  }
  SECTION("Back after a draw to the stencil in it there is only that") {
    Drawn depth(kLayout, kDepthStencil);
    REQUIRE(!b.Take(TakeAll(depth)));
    BeginPass(b);
    CHECK(b.NoteWritten({0, 0, 8, 4}, kPlaneStencil));
    CHECK(b.NoteWritten({8, 0, 16, 4}, kPlaneColor));
    Target::Taking taking = TakeAll(b);
    taking.host_depth_source = &depth;
    REQUIRE(!depth.Take(taking));
    const PassPlan::Attachment begin = BeginPass(depth);
    REQUIRE(begin.draws.size() == 2);
    for (const Piece& draw : begin.draws) {
      const bool is_stencil = !draw.rect.left;
      CHECK(draw.rect == (is_stencil ? Rect{0, 0, 8, 4} : Rect{8, 0, 16, 4}));
      CHECK(draw.planes == (is_stencil ? kPlaneStencil : kDepthStencil));
      CHECK(draw.host_depth_source.target == (is_stencil ? nullptr : &depth));
    }
  }
  SECTION("Half a tile is the other half in depth") {
    Drawn depth(kLayout, kDepthStencil);
    const uint32_t tile_width = kLayout.tile_width;
    a.SetValue({0, 0, tile_width / 2, 32}, kPlaneColor, kBlue);
    CHECK(depth.Take(TakeAll(a)) == &a);
    a.SetValue({0, 0, tile_width, 32}, kPlaneColor, kBlue);
    CHECK(!depth.Take(TakeAll(a)));
  }
  SECTION("Back to a texture that wasn't stored since there is") {
    constexpr Target::TileRun kUpper[] = {{0, 16, 0, 0}};
    constexpr Target::TileRun kLower[] = {{16, 16, 16, 0}};
    Target::Taking taking = TakeAll(a);
    taking.runs = kUpper;
    REQUIRE(!c.Take(taking));
    BeginPass(c);
    BeginPass(a);
    taking.runs = kLower;
    REQUIRE(!b.Take(taking));
    b.SetValue(kAll, kPlaneColor, kBlue);
    CHECK(a.DropDeadStore(kAll));
    taking = TakeAll(c);
    taking.runs = kUpper;
    REQUIRE(!a.Take(taking));
    CHECK(BeginPass(a).draws.size() == 1);
  }
  SECTION("Two never wait for each other") {
    constexpr Target::TileRun kUpper[] = {{0, 16, 0, 0}};
    constexpr Target::TileRun kLower[] = {{16, 16, 16, 0}};
    Target::Taking upper = TakeAll(a), lower = TakeAll(b);
    upper.runs = kUpper;
    lower.runs = kLower;
    REQUIRE(!b.Take(upper));
    CHECK(a.Take(lower) == &b);
  }
}

TEST_CASE("EDRAM model takes several runs of tiles", "[edram_model]") {
  Drawn a(kLayout, kPlaneColor);
  Target b(kLayout, kPlaneColor);
  // The same tiles in both halves.
  constexpr Target::TileRun kBands[] = {{0, 16, 0, 0}, {16, 16, 0, 0}};
  constexpr Rect kUpper = {0, 0, 32, 16}, kLower = {0, 16, 32, 32};
  Target::Taking taking = TakeAll(a);
  taking.runs = kBands;

  SECTION("Of a texture") {
    REQUIRE(!b.Take(taking));
    const PassPlan::Attachment begin = BeginPass(b);
    REQUIRE(begin.draws.size() == 2);
    for (const Piece& draw : begin.draws) {
      CHECK(draw.content == Content::kCopy);
      CHECK(draw.source.target == &a);
      CHECK(draw.source.tile_offset == (draw.rect == kLower ? -16 : 0));
    }
    CHECK(!a.DropDeadStore(kAll));
    CHECK(a.DropDeadStore(kUpper));
  }
  SECTION("Of a clear") {
    a.SetValue(kUpper, kPlaneColor, kBlue);
    REQUIRE(!b.Take(taking));
    const PassPlan::Attachment begin = BeginPass(b);
    CHECK(begin.color_or_depth.load == Load::kClear);
    CHECK(begin.color_or_depth.clear_value == kBlue);
    CHECK(begin.draws.empty());
  }
  SECTION("In two takes") {
    taking.runs = std::span(kBands).first(1);
    taking.source_is_taken_again = true;
    REQUIRE(!b.Take(taking));
    CHECK(!a.DropDeadStore(kAll));
    taking.runs = std::span(kBands).last(1);
    taking.source_is_taken_again = false;
    REQUIRE(!b.Take(taking));
    CHECK(BeginPass(b).draws.size() == 2);
    CHECK(a.DropDeadStore(kUpper));
  }
  SECTION("Of a source that wraps around the EDRAM") {
    constexpr Target::TileRun kWrapped[] = {{0, 16, 16, 0}, {16, 16, 0, 0}};
    a.SetValue(kUpper, kPlaneColor, kBlue);
    taking.runs = kWrapped;
    REQUIRE(!b.Take(taking));
    const PassPlan::Attachment begin = BeginPass(b);
    CHECK(begin.color_or_depth.load == Load::kClear);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].rect == kUpper);
    CHECK(begin.draws[0].source.tile_offset == 16);
    CHECK(a.DropDeadStore(kAll));
  }
}

// Three strips of 8 tiles. The bands of a strip-merged render target lie one
// below the other in its texture.
constexpr uint32_t kBands = 3, kBandTiles = 8;
constexpr Layout kMergedLayout = {4, 8, 4, false, kBands* kBandTiles};
constexpr Rect kMergedAll = {0, 0, 32, 24};

struct Origin {
  const Target* target = nullptr;
  uint32_t tile = 0;
  const Target* host_depth_target = nullptr;
  uint32_t host_depth_tile = 0;
  bool operator==(const Origin& other) const = default;
};

// Where a tile that waits comes from.
static Origin GetOrigin(const Target& target, uint32_t tile) {
  Rect rects[Layout::kMaxRects];
  REQUIRE(target.layout().GetRects(tile, 1, rects) == 1);
  Origin origin;
  for (const Piece& piece : target.pieces()) {
    if (piece.IsWaiting() && piece.content == Content::kCopy &&
        piece.rect.Intersect(rects[0]) == rects[0]) {
      origin.target = piece.source.target;
      origin.tile = tile + piece.source.tile_offset;
      if (piece.host_depth_source.target) {
        origin.host_depth_target = piece.host_depth_source.target;
        origin.host_depth_tile = tile + piece.host_depth_source.tile_offset;
      }
    }
  }
  return origin;
}

TEST_CASE("EDRAM model moves what waits by whole rows", "[edram_model]") {
  // Two clears in the source, which a run two rows of tiles further on gets.
  Target source(kLayout, kPlaneColor), target(kLayout, kPlaneColor);
  source.NoteWritten(kAll, kPlaneColor);
  source.SetValue({0, 8, 32, 14}, kPlaneColor, kBlue);
  source.SetValue({0, 14, 32, 16}, kPlaneColor, kRed);
  constexpr Target::TileRun kRuns[] = {{0, 8, 8, 0}};
  Target::Taking taking;
  taking.runs = kRuns;
  taking.source = &source;
  taking.keeps_bits = true;
  REQUIRE(!target.Take(taking));
  CHECK(source.readers().empty());
  for (const Piece& piece : target.pieces()) {
    if (piece.rect.top < 8) {
      REQUIRE(piece.content == Content::kValue);
      CHECK(piece.value == (piece.rect.top < 6 ? kBlue : kRed));
    }
  }
}

TEST_CASE("EDRAM model takes the bands of merged strips", "[edram_model]") {
  // The EDRAM before the session, and a session's own render targets.
  Drawn edram(kLayout, kPlaneColor), merged(kMergedLayout, kPlaneColor);
  Target next(kMergedLayout, kPlaneColor);
  Target::Taking taking;
  taking.keeps_bits = true;
  // Tiles 2 to 7 of the band.
  constexpr uint32_t kFirst = 2, kCount = 6;
  auto check = [&](const Target& target, uint32_t band, const Target& source,
                   uint32_t source_tile) {
    CAPTURE(band);
    for (uint32_t i = 0; i < kCount; ++i) {
      CHECK(GetOrigin(target, band * kBandTiles + kFirst + i) ==
            Origin{&source, source_tile + i});
    }
    CHECK(GetOrigin(target, band * kBandTiles + kFirst - 1) == Origin());
  };

  SECTION("Every strip starts with the EDRAM") {
    constexpr Target::TileRun kRuns[] = {{2, 6, 18}, {10, 6, 18}, {18, 6, 18}};
    taking.runs = kRuns;
    taking.source = &edram;
    REQUIRE(!next.Take(taking));
    for (uint32_t band = 0; band < kBands; ++band) {
      check(next, band, edram, 18);
    }
  }
  SECTION("A clear of the EDRAM is one of every band") {
    constexpr Target::TileRun kRuns[] = {{0, 8, 0}, {8, 8, 0}, {16, 8, 0}};
    edram.SetValue(kAll, kPlaneColor, kBlue);
    taking.runs = kRuns;
    taking.source = &edram;
    REQUIRE(!next.Take(taking));
    const PassPlan::Attachment begin = BeginPass(next, kMergedAll);
    CHECK(begin.color_or_depth.load == Load::kClear);
    CHECK(begin.color_or_depth.clear_value == kBlue);
    CHECK(begin.draws.empty());
  }
  SECTION("Each strip keeps its own band in the same session") {
    constexpr Target::TileRun kRuns[] = {{2, 6, 2}, {10, 6, 10}, {18, 6, 18}};
    taking.runs = kRuns;
    taking.source = &merged;
    REQUIRE(!next.Take(taking));
    for (uint32_t band = 0; band < kBands; ++band) {
      check(next, band, merged, band * kBandTiles + kFirst);
    }
  }
  SECTION("Later strips start with what the strip before left") {
    // The last strip of the session before left the EDRAM.
    constexpr Target::TileRun kRuns[] = {{2, 6, 18}, {10, 6, 2}, {18, 6, 10}};
    taking.runs = kRuns;
    taking.source = &merged;
    REQUIRE(!next.Take(taking));
    check(next, 0, merged, 18);
    check(next, 1, merged, 2);
    check(next, 2, merged, 10);
    BeginPass(next, kMergedAll);
    CHECK(merged.DropDeadStore({0, 4, 32, 8}));
  }
  SECTION("Unless something else has the EDRAM since") {
    constexpr Target::TileRun kFirstBand[] = {{2, 6, 18}};
    constexpr Target::TileRun kLaterBands[] = {{10, 6, 2}, {18, 6, 10}};
    taking.runs = kFirstBand;
    taking.source = &edram;
    REQUIRE(!next.Take(taking));
    taking.runs = kLaterBands;
    taking.source = &merged;
    REQUIRE(!next.Take(taking));
    check(next, 0, edram, 18);
    check(next, 1, merged, 2);
    check(next, 2, merged, 10);
  }
  SECTION("After the session the last band is the EDRAM") {
    Target after(kLayout, kPlaneColor);
    constexpr Target::TileRun kRuns[] = {{2, 6, 18}};
    taking.runs = kRuns;
    taking.source = &merged;
    REQUIRE(!after.Take(taking));
    check(after, 0, merged, 18);
  }
  SECTION("Below the frame it is the band before") {
    // The last strip has one row of tiles, below it is what the one before
    // left.
    Target after(kLayout, kPlaneColor);
    constexpr Target::TileRun kRuns[] = {{0, 4, 16}, {4, 4, 12}};
    taking.runs = kRuns;
    taking.source = &merged;
    REQUIRE(!after.Take(taking));
    CHECK(GetOrigin(after, 3) == Origin{&merged, 19});
    CHECK(GetOrigin(after, 4) == Origin{&merged, 12});
  }
  SECTION("A strip of an unmerged session leaves its band for the next one") {
    constexpr Target::TileRun kRuns[] = {{10, 6, 18}};
    taking.runs = kRuns;
    taking.source = &edram;
    // It still has the EDRAM.
    taking.source_is_taken_again = true;
    REQUIRE(!next.Take(taking));
    check(next, 1, edram, 18);
    REQUIRE(BeginPass(next, kMergedAll).draws.size() == 2);
    CHECK(!edram.DropDeadStore({0, 20, 32, 24}));
  }
}

TEST_CASE("EDRAM model takes depth of merged strips", "[edram_model]") {
  Drawn color(kLayout, kPlaneColor), edram(kLayout, kDepthStencil),
      merged(kMergedLayout, kDepthStencil),
      merged_color(kMergedLayout, kPlaneColor);
  Target next(kMergedLayout, kDepthStencil);
  Target::Taking taking;
  taking.keeps_bits = true;

  SECTION("Of the same format with what only the host depth has") {
    // RenderTargetCache names the source as its own host depth source, which is
    // the same as none.
    constexpr Target::TileRun kRuns[] = {{0, 8, 16, 16}, {8, 16, 0, 0}};
    taking.runs = kRuns;
    taking.source = taking.host_depth_source = &merged;
    taking.keeps_host_depth = true;
    REQUIRE(!next.Take(taking));
    for (const Piece& piece : next.pieces()) {
      CHECK(piece.keeps_host_depth);
      CHECK(!piece.host_depth_source.target);
    }
    CHECK(GetOrigin(next, 0) == Origin{&merged, 16});
    CHECK(GetOrigin(next, 8) == Origin{&merged, 0});
  }
  SECTION("With the host depth in another band than the bits") {
    // Color in the EDRAM's tiles, the host depth in the last band.
    constexpr Target::TileRun kRuns[] = {
        {0, 8, 0, 16}, {8, 8, 0, 16}, {16, 8, 0, 16}};
    taking.runs = kRuns;
    taking.source = &color;
    taking.host_depth_source = &merged;
    REQUIRE(!next.Take(taking));
    for (uint32_t band = 0; band < kBands; ++band) {
      CHECK(GetOrigin(next, band * kBandTiles) ==
            Origin{&color, 0, &merged, 16});
    }
  }
  SECTION("From color of the same session, the host depth before it") {
    // Each band's own bits, the host depth the same in all.
    constexpr Target::TileRun kRuns[] = {
        {0, 8, 0, 0}, {8, 8, 8, 0}, {16, 8, 16, 0}};
    taking.runs = kRuns;
    taking.source = &merged_color;
    taking.host_depth_source = &edram;
    REQUIRE(!next.Take(taking));
    for (uint32_t band = 0; band < kBands; ++band) {
      CHECK(GetOrigin(next, band * kBandTiles) ==
            Origin{&merged_color, band * kBandTiles, &edram, 0});
    }
  }
}

TEST_CASE("EDRAM model keeps its own host depth in place", "[edram_model]") {
  Drawn color(kLayout, kPlaneColor), a(kLayout, kDepthStencil),
      b(kLayout, kDepthStencil);
  // The lower half of b gets the host depth of the upper one of a.
  constexpr Target::TileRun kShifted[] = {{16, 16, 0, 0}};
  constexpr Target::TileRun kLower[] = {{16, 16, 16, 0}};
  Target::Taking taking = TakeAll(color);
  taking.runs = kShifted;
  taking.host_depth_source = &a;
  REQUIRE(!b.Take(taking));
  // Which a pass could overwrite before the copy back is made.
  Target::Taking back = TakeAll(b);
  back.runs = kLower;
  back.keeps_host_depth = true;
  CHECK(a.Take(back) == &b);
}

TEST_CASE("EDRAM model plans all attachments together", "[edram_model]") {
  Drawn a(kLayout, kPlaneColor), b(kLayout, kPlaneColor);
  REQUIRE(!b.Take(TakeAll(a)));
  // The copy would read what the pass draws to, whichever comes first.
  PassPlan plan = Plan({&a, &b}), other_order = Plan({&b, &a});
  CHECK(plan.Plan() == &b);
  CHECK(other_order.Plan() == &b);
  BeginPass(b);
  CHECK(!plan.Plan());
  CHECK(plan.Begin());
  // It is of the area it was planned for.
  REQUIRE(!plan.Plan());
  plan.area.bottom = 16;
  CHECK(!plan.Begin());
  plan.area = kAll;
  // Something came in between.
  REQUIRE(!plan.Plan());
  a.SetValue(kAll, kPlaneColor, kBlue);
  CHECK(!plan.Begin());
}

TEST_CASE("EDRAM model leaves nothing to the loads of an open pass",
          "[edram_model]") {
  constexpr Target::TileRun kLower[] = {{16, 16, 16, 16}};
  Drawn a(kLayout, kPlaneColor), b(kLayout, kPlaneColor);
  BeginPass(b);
  PassPlan plan = Plan({&b}, kAll, true);

  SECTION("Tiles taken since it began") {
    Target::Taking taking = TakeAll(a);
    taking.runs = kLower;
    REQUIRE(!b.Take(taking));
    REQUIRE(!plan.Plan());
    CHECK(plan.attachments[0].color_or_depth.load == Load::kLoad);
    REQUIRE(plan.attachments[0].draws.size() == 1);
    CHECK(plan.attachments[0].draws[0].source.target == &a);
    CHECK(plan.Begin());
    CHECK(b.NoteWritten(kAll, kPlaneColor));
  }
  SECTION("A clear of everything") {
    b.SetValue(kAll, kPlaneColor, kBlue);
    REQUIRE(!plan.Plan());
    CHECK(plan.attachments[0].color_or_depth.load == Load::kLoad);
    REQUIRE(plan.attachments[0].draws.size() == 1);
    CHECK(plan.attachments[0].draws[0].value == kBlue);
  }
  SECTION("Its own host depth can't be read") {
    Drawn depth(kLayout, kDepthStencil);
    Target::Taking taking = TakeAll(a);
    taking.runs = kLower;
    taking.host_depth_source = &depth;
    REQUIRE(!depth.Take(taking));
    PassPlan depth_plan = Plan({&depth}, kAll, true);
    CHECK(depth_plan.Plan() == &depth);
    CHECK(BeginPass(depth).draws_read_own_depth);
    CHECK(!depth_plan.Plan());
  }
}

TEST_CASE("EDRAM model knows when a depth texture can be replaced",
          "[edram_model]") {
  constexpr Rect kUpper = {0, 0, 32, 16};
  Drawn color(kLayout, kPlaneColor), depth(kLayout, kDepthStencil);
  Target::Taking taking = TakeAll(color);
  taking.host_depth_source = &depth;
  auto plan_area = [&](const Rect& area, const Rect& owned) {
    PassPlan plan = Plan({&depth}, area);
    plan.attachments[0].owned = owned;
    REQUIRE(!plan.Plan());
    return plan;
  };

  SECTION("If the pass draws all of it") {
    REQUIRE(!depth.Take(taking));
    PassPlan plan = plan_area(kAll, kAll);
    CHECK(plan.attachments[0].draws_read_own_depth);
    REQUIRE(plan.attachments[0].can_replace_texture);
    plan.attachments[0].replaces_texture = true;
    CHECK(plan.Begin());
  }
  SECTION("Not if the old one has some that waits for itself") {
    REQUIRE(!depth.Take(taking));
    CHECK(!plan_area(kUpper, kAll).attachments[0].can_replace_texture);
    // Unless nobody owns that.
    CHECK(plan_area(kUpper, kUpper).attachments[0].can_replace_texture);
  }
  SECTION("Not if the old one has some that is owned") {
    constexpr Target::TileRun kUpperTiles[] = {{0, 16, 0, 0}};
    taking.runs = kUpperTiles;
    REQUIRE(!depth.Take(taking));
    CHECK(!plan_area(kUpper, kAll).attachments[0].can_replace_texture);
    PassPlan plan = plan_area(kUpper, kUpper);
    REQUIRE(plan.attachments[0].can_replace_texture);
    plan.attachments[0].replaces_texture = true;
    CHECK(plan.Begin());
    CHECK(depth.DropDeadStore({0, 16, 32, 32}));
  }
  SECTION("A clear that waits stays") {
    constexpr Rect kLower = {0, 16, 32, 32};
    constexpr Target::TileRun kUpperTiles[] = {{0, 16, 0, 0}};
    taking.runs = kUpperTiles;
    REQUIRE(!depth.Take(taking));
    depth.SetValue(kLower, kDepthStencil, kBlue);
    PassPlan plan = plan_area(kUpper, kAll);
    REQUIRE(plan.attachments[0].can_replace_texture);
    plan.attachments[0].replaces_texture = true;
    CHECK(plan.Begin());
    const PassPlan::Attachment begin = BeginPass(depth);
    REQUIRE(begin.draws.size() == 1);
    CHECK(begin.draws[0].rect == kLower);
    CHECK(begin.draws[0].value == kBlue);
  }
}

TEST_CASE("EDRAM model finds a missed write", "[edram_model]") {
  Drawn a(kLayout, kPlaneColor), b(kLayout, kPlaneColor);
  REQUIRE(!b.Take(TakeAll(a)));
  // The copy should have been made first.
  CHECK(!a.NoteWritten({0, 0, 1, 1}, kPlaneColor));
  PassPlan plan = Plan({&b});
  CHECK(!plan.Plan());
  CHECK(!plan.Begin());
}

// Render targets whose copies wait, beside the same ones with every clear and
// copy done at once.
class Simulation {
 public:
  explicit Simulation(uint32_t seed, bool miss_writes, bool with_strips = false)
      : random_(seed), miss_writes_(miss_writes), with_strips_(with_strips) {
    const Layout narrow = {4, 4, 2, false, kTiles},
                 wide = {8, 4, 2, false, kTiles},
                 narrow_64bpp = {4, 2, 2, true, kTiles};
    Add(narrow, kPlaneColor, 0, false);
    Add(narrow, kPlaneColor, 0, true);
    Add(narrow, kDepthStencil, 0, false);
    Add(wide, kPlaneColor, 0, false);
    Add(narrow_64bpp, kPlaneColor, 0, false);
    // Wraps around the EDRAM.
    Add(narrow, kPlaneColor, 8, false);
    Add(narrow, kDepthStencil, 0, false);
    Add(narrow, kDepthStencil, 0, false);
    targets_.back()->other_depth_encoding = true;
    // With 2 and 4 samples in a pixel.
    Add({4, 4, 1, false, kTiles}, kDepthStencil, 0, false);
    Add({4, 2, 1, false, kTiles}, kDepthStencil, 0, false);
    Add({4, 2, 1, false, kTiles}, kPlaneColor, 0, false);
    unmerged_count_ = uint32_t(targets_.size());
    // Two sets, as one session starts with what the one before left.
    const Layout merged = {4, 4, 2, false, kBands * kBandTiles};
    for (uint32_t set = 0; set < 2; ++set) {
      Add(merged, kPlaneColor, 0, false);
      Add(merged, kPlaneColor, 24, false);
      Add(merged, kDepthStencil, 0, false);
    }
    carries_.assign(kTiles, nullptr);
    targets_[0]->target.NoteWritten(targets_[0]->target.layout().GetBounds(),
                                    kPlaneColor);
    owners_.assign(kTiles, targets_[0].get());
    for (auto& owners : depth_owners_) {
      owners.assign(kTiles, nullptr);
    }
  }
  ~Simulation() {
    for (auto& surface : targets_) {
      Make(*surface);
    }
  }

  enum class Result { kSame, kReported, kDifferent };
  // Until the model reports a missed write, or the textures differ.
  Result Run(uint32_t passes) {
    for (uint32_t i = 0; i < passes; ++i) {
      Pass();
      const bool matches = Matches();
      if (!valid_) {
        return Result::kReported;
      }
      if (!matches) {
        return Result::kDifferent;
      }
    }
    return Result::kSame;
  }
  uint64_t dwords_eager() const { return dwords_eager_; }
  uint64_t dwords_made() const { return dwords_made_; }
  uint32_t carries_taken() const { return carries_taken_; }
  uint32_t host_depths_cleared() const { return host_depths_cleared_; }

 private:
  static constexpr uint32_t kTiles = 32;
  static constexpr uint32_t kBands = 3, kBandTiles = 12;
  static constexpr Value kGarbage = {0xDEADBEEFDEADBEEF};

  // Of a depth pixel, the guest has bits 8 and up. The low ones are what only
  // the host depth has.
  struct Pixel {
    uint64_t bits = 0;
    uint8_t extra = 0;
    bool operator==(const Pixel& other) const = default;
  };
  using Texture = std::vector<Pixel>;
  struct Surface {
    Surface(const Layout& layout, uint8_t planes, uint32_t base, bool lossy)
        : target(layout, planes), planes(planes), base(base), lossy(lossy) {}
    Target target;
    uint8_t planes;
    uint32_t base;
    bool lossy;
    bool other_depth_encoding = false;
    // Of the textures, in samples, and how many a pixel has.
    uint32_t width, height;
    uint32_t samples_x, samples_y;
    Texture waiting, eager;
    bool is_merged = false;
    // Which band is the EDRAM since the session ended, and from which row of
    // tiles on it is the one before (0 for none).
    bool is_ended = false;
    uint32_t edram_band = 0, edram_band_rows = 0;
  };

  void Add(const Layout& layout, uint8_t planes, uint32_t base, bool lossy) {
    auto surface = std::make_unique<Surface>(layout, planes, base, lossy);
    const uint32_t tile_width = layout.is_64bpp ? 2 : 4;
    surface->width = layout.pitch_tiles * tile_width;
    surface->height = layout.tile_count / layout.pitch_tiles * 2;
    surface->samples_x = tile_width / layout.tile_width;
    surface->samples_y = 2 / layout.tile_height;
    surface->is_merged = layout.tile_count != kTiles;
    surface->waiting.resize(surface->width * surface->height);
    surface->eager = surface->waiting;
    targets_.push_back(std::move(surface));
  }

  uint32_t Random(uint32_t count) { return random_() % count; }

  // Of the EDRAM, in the texture, as the strip sees it.
  static uint32_t TileIn(const Surface& surface, uint32_t tile,
                         uint32_t strip = 0) {
    const uint32_t local = (tile + kTiles - surface.base) % kTiles;
    if (!surface.is_merged) {
      return local;
    }
    if (surface.is_ended) {
      strip = surface.edram_band;
      if (surface.edram_band_rows &&
          local / surface.target.layout().pitch_tiles >=
              surface.edram_band_rows) {
        --strip;
      }
    }
    return strip * kBandTiles + local;
  }

  // Of the current session.
  bool IsMerging(const Surface& surface) const {
    return is_merging_ && surface.is_merged && !surface.is_ended;
  }

  Surface& Find(const Target* target) {
    for (auto& surface : targets_) {
      if (&surface->target == target) {
        return *surface;
      }
    }
    FAIL("unknown render target");
    return *targets_[0];
  }

  static uint32_t& Half(Pixel& pixel, uint32_t index) {
    return reinterpret_cast<uint32_t*>(&pixel.bits)[index];
  }

  // Depth has the halves of a tile swapped.
  static uint32_t Column(const Surface& surface, uint32_t dword) {
    return (dword % 4) ^ ((surface.planes & kPlaneDepth) ? 2 : 0);
  }

  // The sample, and the half of it, of a dword of a tile.
  static Pixel& Dword(const Surface& surface, Texture& texture, uint32_t tile,
                      uint32_t dword, uint32_t& half_out) {
    const Layout& layout = surface.target.layout();
    const uint32_t x = Column(surface, dword), y = dword / 4;
    half_out = layout.is_64bpp ? x % 2 : 0;
    return texture[(tile / layout.pitch_tiles * 2 + y) * surface.width +
                   (tile % layout.pitch_tiles * 4 + x) /
                       (layout.is_64bpp ? 2 : 1)];
  }

  static bool KeepsHostDepth(const Surface& dest, const Surface& source) {
    return dest.planes == source.planes &&
           dest.other_depth_encoding == source.other_depth_encoding;
  }

  // One pixel of a copy, with the source and host depth from the textures.
  void CopyPixel(Surface& dest, Texture& dest_texture, uint32_t tile,
                 uint32_t dword, uint8_t planes, Surface& source,
                 Texture& source_texture, uint32_t source_tile,
                 bool converts_values, Surface* host_depth,
                 Texture* host_depth_texture, uint32_t host_depth_tile) {
    uint32_t half, source_half;
    Pixel& to = Dword(dest, dest_texture, tile, dword, half);
    Pixel from = Dword(source, source_texture, source_tile, dword, source_half);
    uint32_t bits = Half(from, source_half);
    uint8_t extra = KeepsHostDepth(dest, source) ? from.extra : 0;
    if (host_depth) {
      uint32_t unused;
      const Pixel& depth = Dword(*host_depth, *host_depth_texture,
                                 host_depth_tile, dword, unused);
      if (uint32_t(depth.bits) >> 8 == bits >> 8) {
        extra = depth.extra;
      }
    }
    if (converts_values) {
      bits = ~bits * 3;
    }
    if (dest.lossy) {
      bits &= ~uint32_t(0x10);
    }
    Write(dest, to, half, planes, bits, extra);
  }

  static void Write(const Surface& surface, Pixel& pixel, uint32_t half,
                    uint8_t planes, uint32_t bits, uint8_t extra) {
    uint32_t& to = Half(pixel, half);
    if (planes & kPlaneColor) {
      to = bits;
    }
    if (planes & kPlaneDepth) {
      to = (to & 0xFF) | (bits & ~uint32_t(0xFF));
      pixel.extra = extra;
    }
    if (planes & kPlaneStencil) {
      to = (to & ~uint32_t(0xFF)) | (bits & 0xFF);
    }
  }

  static void Fill(const Surface& surface, Texture& texture, const Rect& rect,
                   uint8_t planes, const Value& value) {
    const uint32_t samples_x = surface.samples_x, samples_y = surface.samples_y;
    for (uint32_t y = rect.top * samples_y; y < rect.bottom * samples_y; ++y) {
      for (uint32_t x = rect.left * samples_x; x < rect.right * samples_x;
           ++x) {
        Pixel& pixel = texture[y * surface.width + x];
        const uint8_t extra =
            value.has_host_depth ? uint8_t(value.host_depth) : 0;
        Write(surface, pixel, 0, planes, uint32_t(value.bits), extra);
        if (surface.target.layout().is_64bpp) {
          Write(surface, pixel, 1, planes, uint32_t(value.bits >> 32), extra);
        }
      }
    }
  }

  // From the first to the last row it owns or may be asked for the host depth
  // of, or not the latter.
  Rect GetOwned(Surface& surface, bool bits_only = false) {
    const Layout& layout = surface.target.layout();
    Rect owned = layout.GetBounds();
    if (is_taking_) {
      return owned;
    }
    std::swap(owned.top, owned.bottom);
    auto own = [&](uint32_t tile) {
      owned.top =
          std::min(owned.top, tile / layout.pitch_tiles * layout.tile_height);
      owned.bottom = std::max(
          owned.bottom, (tile / layout.pitch_tiles + 1) * layout.tile_height);
    };
    for (uint32_t tile = 0; tile < kTiles; ++tile) {
      if (owners_[tile] == &surface ||
          (!bits_only && DepthOwners(surface)[tile] == &surface)) {
        // The bands of the strips between are, too.
        own(TileIn(surface, tile, 0));
        own(TileIn(surface, tile, kBands - 1));
      }
      if (carries_[tile] == &surface) {
        const uint32_t local = (tile + kTiles - surface.base) % kTiles;
        own(local);
        own((kBands - 2) * kBandTiles + local);
      }
    }
    return owned;
  }

  // What the loads and the head of the pass do. Returns false if the pass has
  // to end because something is made first.
  bool Begin(const std::vector<Surface*>& surfaces, const Rect& area,
             bool is_open) {
    if (!is_open) {
      EndPass();
    }
    PassPlan plan;
    plan.area = area;
    plan.is_open = is_open;
    for (Surface* surface : surfaces) {
      plan.attachments
          .emplace_back(surface->target, GetOwned(*surface),
                        GetOwned(*surface, true))
          .can_clear_at_load = Random(4) != 0;
    }
    while (Target* first = plan.Plan()) {
      if (miss_writes_ && Random(2)) {
        break;
      }
      Make(Find(first));
      if (is_open) {
        return false;
      }
    }
    for (PassPlan::Attachment& attachment : plan.attachments) {
      attachment.replaces_texture = attachment.can_replace_texture && Random(2);
    }
    valid_ &= plan.Begin();
    for (const PassPlan::Attachment& attachment : plan.attachments) {
      Surface& surface = Find(attachment.target);
      BeginAttachment(surface, attachment, area);
      if (attachment.kept != attachment.owned) {
        ++host_depths_cleared_;
        for (uint32_t i = 0; i < surface.eager.size(); ++i) {
          const uint32_t y = i / surface.width / surface.samples_y;
          if (y < attachment.kept.top || y >= attachment.kept.bottom) {
            surface.eager[i] = surface.waiting[i];
          }
        }
      }
    }
    open_surfaces_ = surfaces;
    return true;
  }

  // A pass stays open until the next one, and what it stores is decided then.
  void EndPass() {
    for (Surface* surface : open_surfaces_) {
      if (Random(4) && surface->target.DropDeadStore(GetOwned(*surface))) {
        Fill(*surface, surface->waiting, surface->target.layout().GetBounds(),
             surface->planes, kGarbage);
      }
    }
    open_surfaces_.clear();
  }

  void BeginAttachment(Surface& surface, const PassPlan::Attachment& attachment,
                       const Rect& area) {
    // A copy may keep its own depth, which the clear must not be ahead of.
    Texture before = surface.waiting;
    if (attachment.replaces_texture) {
      Fill(surface, surface.waiting, surface.target.layout().GetBounds(),
           surface.planes, kGarbage);
    }
    auto load = [&](const PassPlan::PlaneLoad& plane, uint8_t planes) {
      if (planes && plane.load != Load::kLoad) {
        // Of the whole texture, not only where the pass is.
        Fill(surface, surface.waiting, surface.target.layout().GetBounds(),
             planes, plane.load == Load::kClear ? plane.clear_value : kGarbage);
      }
    };
    load(attachment.color_or_depth, surface.planes & ~kPlaneStencil);
    load(attachment.stencil, surface.planes & kPlaneStencil);
    const Layout& layout = surface.target.layout();
    for (const Piece& piece : attachment.draws) {
      if (piece.content == Content::kValue) {
        Fill(surface, surface.waiting, piece.rect, piece.planes, piece.value);
        continue;
      }
      dwords_made_ += piece.rect.Area() * (layout.is_64bpp ? 2 : 1);
      Surface& source = Find(piece.source.target);
      Surface* host_depth = piece.host_depth_source.target
                                ? &Find(piece.host_depth_source.target)
                                : nullptr;
      Texture* host_depth_texture =
          host_depth ? (host_depth == &surface ? &before : &host_depth->waiting)
                     : nullptr;
      for (uint32_t tile = 0; tile < layout.tile_count; ++tile) {
        for (uint32_t dword = 0; dword < 8; ++dword) {
          const uint32_t column = Column(surface, dword);
          const uint32_t x =
              tile % layout.pitch_tiles * layout.tile_width +
              (layout.is_64bpp ? column / 2 : column) / surface.samples_x;
          const uint32_t y = tile / layout.pitch_tiles * layout.tile_height +
                             dword / 4 / surface.samples_y;
          if (piece.rect.Intersect({x, y, x + 1, y + 1}).IsEmpty()) {
            continue;
          }
          CopyPixel(surface, surface.waiting, tile, dword, piece.planes, source,
                    source.waiting, tile + piece.source.tile_offset,
                    piece.converts_values, host_depth, host_depth_texture,
                    tile + piece.host_depth_source.tile_offset);
        }
      }
    }
  }

  // The last ones with the depth encoding that had each tile. They may be asked
  // for the host depth when they don't own it anymore.
  std::vector<Surface*>& DepthOwners(const Surface& surface) {
    return depth_owners_[surface.other_depth_encoding];
  }

  // Everything that waits for the surface.
  void Make(Surface& surface) {
    const Rect area = surface.target.GetWaitingArea();
    if (!area.IsEmpty()) {
      Begin({&surface}, area, false);
    }
  }

  // Tiles of the surface, with those of the source and the EDRAM they get.
  struct TakenTile {
    uint32_t tile, source_tile, edram_tile, strip = 0;
    bool is_carry = false;
  };
  using Tiles = std::vector<TakenTile>;
  // Returns false if something had to be made first.
  bool Take(Surface& surface, Surface& source, const Tiles& tiles) {
    const bool keeps_host_depth = KeepsHostDepth(surface, source);
    Surface* host_depth = nullptr;
    auto host_depth_tile = [&](const TakenTile& tile) {
      return host_depth ? TileIn(*host_depth, tile.edram_tile, tile.strip) : 0;
    };
    if (surface.planes == kDepthStencil && !keeps_host_depth && Random(8)) {
      const std::vector<Surface*>& owners = DepthOwners(surface);
      host_depth = owners[tiles[0].edram_tile];
      for (const TakenTile& tile : tiles) {
        if (tile.is_carry || owners[tile.edram_tile] != host_depth ||
            (host_depth == &surface && tile.tile != host_depth_tile(tile))) {
          host_depth = nullptr;
          break;
        }
      }
    }
    std::vector<Target::TileRun> runs;
    for (const TakenTile& tile : tiles) {
      const Target::TileRun run = {tile.tile, 1, tile.source_tile,
                                   host_depth_tile(tile)};
      if (!runs.empty()) {
        Target::TileRun& last = runs.back();
        if (last.first_tile + last.tile_count == run.first_tile &&
            last.source_first_tile + last.tile_count == run.source_first_tile &&
            (!host_depth || last.host_depth_first_tile + last.tile_count ==
                                run.host_depth_first_tile)) {
          ++last.tile_count;
          continue;
        }
      }
      runs.push_back(run);
    }
    Target::Taking taking;
    taking.runs = runs;
    taking.source = &source.target;
    taking.host_depth_source = host_depth ? &host_depth->target : nullptr;
    taking.converts_values = surface.planes == kPlaneColor &&
                             source.planes == kPlaneColor && !Random(4);
    taking.keeps_bits = !surface.lossy && !taking.converts_values;
    taking.keeps_host_depth = keeps_host_depth;
    // The band before the last one may be the EDRAM below the frame and what
    // the last strip of the next session starts with.
    taking.source_is_taken_again =
        is_seeding_ ||
        std::any_of(tiles.cbegin(), tiles.cend(), [&](const TakenTile& tile) {
          return IsCarried(source, tile);
        });
    // As in RenderTargetCache::Update, or once it is taken.
    const bool is_owned_first = Random(2);
    if (is_owned_first) {
      SetOwner(surface, tiles);
    }
    is_taking_ = true;
    bool is_first = true;
    for (uint32_t tries = 0;; ++tries) {
      REQUIRE(tries < 8);
      Target* blocker = surface.target.Take(taking);
      if (!blocker) {
        break;
      }
      Make(Find(blocker));
      is_first = false;
    }
    is_taking_ = false;
    dwords_eager_ += tiles.size() * 8;
    Texture before = surface.eager;
    for (const TakenTile& tile : tiles) {
      for (uint32_t dword = 0; dword < 8; ++dword) {
        CopyPixel(surface, surface.eager, tile.tile, dword, surface.planes,
                  source, source.eager, tile.source_tile,
                  taking.converts_values, host_depth,
                  host_depth == &surface ? &before
                  : host_depth           ? &host_depth->eager
                                         : nullptr,
                  host_depth_tile(tile));
      }
    }
    if (!is_owned_first) {
      SetOwner(surface, tiles);
    }
    return is_first;
  }

  void SetOwner(Surface& surface, const Tiles& tiles) {
    if (is_seeding_) {
      return;
    }
    if (moved_) {
      for (auto* owners : {&owners_, &depth_owners_[0], &depth_owners_[1]}) {
        std::replace(owners->begin(), owners->end(), moved_, &surface);
      }
      return;
    }
    for (const TakenTile& tile : tiles) {
      const uint32_t edram_tile =
          (surface.base +
           tile.tile % (surface.is_merged ? kBandTiles : kTiles)) %
          kTiles;
      owners_[edram_tile] = &surface;
      if (surface.planes == kDepthStencil) {
        DepthOwners(surface)[edram_tile] = &surface;
      }
    }
  }

  // Whether a later strip still starts with this tile of the source.
  bool IsCarried(const Surface& source, const TakenTile& tile) const {
    const uint32_t edram_tile =
        (source.base +
         tile.source_tile % (source.is_merged ? kBandTiles : kTiles)) %
        kTiles;
    return carries_[edram_tile] == &source &&
           tile.source_tile < (kBands - 1) * kBandTiles;
  }

  // Tiles of the strip for all bands. Each band has its own of a render target
  // of this session, and else starts with what the strip before left, or the
  // EDRAM as it was.
  bool TakeStrips(Surface& surface, uint32_t first, uint32_t end) {
    bool is_first = true;
    for (uint32_t i = first; i < std::min(end, kBandTiles); ++i) {
      const uint32_t first_tile = (surface.base + i) % kTiles;
      Surface* owner = owners_[first_tile];
      if (owner == &surface) {
        continue;
      }
      Surface* carry = IsMerging(*owner) ? nullptr : carries_[first_tile];
      Tiles start, later;
      for (uint32_t j = i; j < std::min(end, kBandTiles); ++j) {
        const uint32_t tile = (surface.base + j) % kTiles;
        if (owners_[tile] != owner || carries_[tile] != carries_[first_tile] ||
            DepthOwners(surface)[tile] != DepthOwners(surface)[first_tile]) {
          continue;
        }
        for (uint32_t strip = 0; strip < kBands; ++strip) {
          const uint32_t to = strip * kBandTiles + j;
          if (carry && strip) {
            later.push_back({to,
                             (strip - 1) * kBandTiles +
                                 (tile + kTiles - carry->base) % kTiles,
                             tile, strip, true});
          } else {
            start.push_back({to, TileIn(*owner, tile, strip), tile, strip});
          }
        }
      }
      carries_taken_ += carry != nullptr;
      // Both of one source in one take, or the first leaves it the rest.
      if (carry == owner && Random(2)) {
        ReleaseCarry(start);
        start.insert(start.end(), later.cbegin(), later.cend());
        later.clear();
      }
      is_first &= Take(surface, *owner, start);
      ReleaseCarry(start);
      if (!later.empty()) {
        is_first &= Take(surface, *carry, later);
      }
    }
    return is_first;
  }
  void ReleaseCarry(const Tiles& tiles) {
    for (const TakenTile& tile : tiles) {
      carries_[tile.edram_tile] = nullptr;
    }
  }

  // An ordinary one takes the tiles a merged one of an ended session still has,
  // and those it only has the host depth of, though the bits are another one's.
  void MoveToTwin(Surface& surface) {
    Surface& twin = *targets_[surface.planes == kDepthStencil ? 2
                              : surface.base                  ? 5
                                                              : 0];
    Tiles tiles;
    for (uint32_t tile = 0; tile < kTiles; ++tile) {
      if (owners_[tile] == &surface || DepthOwners(surface)[tile] == &surface) {
        tiles.push_back({TileIn(twin, tile), TileIn(surface, tile), tile});
      }
    }
    if (!tiles.empty()) {
      moved_ = &surface;
      Take(twin, surface, tiles);
      moved_ = nullptr;
    }
  }

  // The render targets of the other set become those of the session.
  void BeginSession() {
    EndPass();
    set_ ^= 1;
    for (uint32_t i = 0; i < 3; ++i) {
      Surface& surface = *targets_[unmerged_count_ + set_ * 3 + i];
      for (uint32_t tile = 0; tile < kTiles; ++tile) {
        if (carries_[tile] == &surface) {
          carries_[tile] = nullptr;
        }
      }
      // Drawn again.
      MoveToTwin(surface);
      surface.is_ended = false;
    }
    is_merging_ = true;
  }

  // In any band, as a merge may fail, but only all strips leave a carry.
  void EndSession() {
    EndPass();
    const uint32_t band = Random(2) ? kBands - 1 : Random(kBands);
    const bool leaves_carry = band == kBands - 1 && Random(4);
    const uint32_t rows =
        band && Random(2) ? 1 + Random(kBandTiles / 4 - 1) : 0;
    std::fill(carries_.begin(), carries_.end(), nullptr);
    for (uint32_t i = 0; i < 3; ++i) {
      Surface& surface = *targets_[unmerged_count_ + set_ * 3 + i];
      surface.is_ended = true;
      surface.edram_band = band;
      surface.edram_band_rows = rows;
      for (uint32_t tile = 0; leaves_carry && tile < kTiles; ++tile) {
        if (owners_[tile] == &surface) {
          carries_[tile] = &surface;
        }
      }
    }
    is_merging_ = false;
  }

  // What a strip of an unmerged session left becomes its band of the carry.
  void Seed() {
    const uint32_t strip = Random(kBands - 1);
    is_seeding_ = true;
    for (uint32_t tile = 0; tile < kTiles; ++tile) {
      Surface* carry = carries_[tile];
      Surface* owner = owners_[tile];
      if (!carry || owner->is_merged || owner->planes != carry->planes) {
        continue;
      }
      Take(*carry, *owner,
           {{strip * kBandTiles + (tile + kTiles - carry->base) % kTiles,
             TileIn(*owner, tile), tile}});
    }
    is_seeding_ = false;
  }

  // Tiles of the surface from whoever owns them.
  bool TakeAll(Surface& surface, uint32_t first, uint32_t end) {
    if (surface.is_merged) {
      return TakeStrips(surface, first, end);
    }
    bool is_first = true;
    const std::vector<Surface*>& depth_owners = DepthOwners(surface);
    for (uint32_t i = first; i < end; ++i) {
      Surface* owner = owners_[(surface.base + i) % kTiles];
      if (owner == &surface) {
        continue;
      }
      Surface* depth_owner = depth_owners[(surface.base + i) % kTiles];
      Tiles tiles;
      for (uint32_t j = i; j < end; ++j) {
        const uint32_t tile = (surface.base + j) % kTiles;
        if (owners_[tile] == owner && depth_owners[tile] == depth_owner) {
          tiles.push_back({j, TileIn(*owner, tile), tile});
        }
      }
      is_first &= Take(surface, *owner, tiles);
    }
    return is_first;
  }

  // The same tiles of another one in both halves of the surface.
  void TakeBands(Surface& surface) {
    Tiles tiles;
    Surface* owner = owners_[surface.base];
    for (uint32_t i = 0; i < kTiles; ++i) {
      const uint32_t tile = (surface.base + i % (kTiles / 2)) % kTiles;
      if (owners_[tile] != owner) {
        return;
      }
      tiles.push_back({i, TileIn(*owner, tile), tile});
    }
    if (owner != &surface) {
      Take(surface, *owner, tiles);
    }
  }

  // Another render target in the place of one that owns nothing.
  void Replace(Surface& surface) {
    if (std::find(owners_.cbegin(), owners_.cend(), &surface) !=
            owners_.cend() ||
        std::find(carries_.cbegin(), carries_.cend(), &surface) !=
            carries_.cend()) {
      return;
    }
    EndPass();
    for (auto& owners : depth_owners_) {
      std::replace(owners.begin(), owners.end(), &surface,
                   static_cast<Surface*>(nullptr));
    }
    while (!surface.target.readers().empty()) {
      Make(Find(surface.target.readers().front()));
    }
    const Layout layout = surface.target.layout();
    std::destroy_at(&surface.target);
    std::construct_at(&surface.target, layout, surface.planes);
    for (Pixel& pixel : surface.eager) {
      pixel.bits = Random(4) * 0x0101010101010101ull;
      pixel.extra = uint8_t(Random(3));
    }
    surface.waiting = surface.eager;
  }

  Rect RandomRect(const Rect& area) {
    if (!Random(3)) {
      return area;
    }
    const uint32_t left = Random(area.right), top = Random(area.bottom);
    return {left, top, left + 1 + Random(area.right - left),
            top + 1 + Random(area.bottom - top)};
  }

  Value RandomValue(const Surface& surface) {
    Value value;
    value.bits = Random(4) * 0x01010101u;
    value.bits |= (surface.target.layout().is_64bpp
                       ? Random(2) * 0x02020202ull + value.bits
                       : value.bits)
                  << 32;
    if (surface.planes == kDepthStencil) {
      value.has_host_depth = true;
      value.host_depth = float(Random(3));
    }
    return value;
  }

  void Clear(Surface& surface, const Rect& area) {
    const Rect rect = RandomRect(area);
    const Value value = RandomValue(surface);
    const uint8_t kinds[] = {kDepthStencil, kPlaneStencil, kPlaneDepth};
    const uint8_t planes =
        surface.planes == kDepthStencil ? kinds[Random(3)] : surface.planes;
    surface.target.SetValue(rect, planes, value);
    Fill(surface, surface.eager, rect, planes, value);
  }

  void Draw(Surface& surface, const Rect& rect, uint8_t planes) {
    const Value value = RandomValue(surface);
    Fill(surface, surface.waiting, rect, planes, value);
    Fill(surface, surface.eager, rect, planes, value);
    valid_ &= surface.target.NoteWritten(
        rect, planes, planes == surface.planes && Random(2) ? &value : nullptr);
  }

  // One that can be drawn to now.
  Surface& RandomSurface() {
    if (is_merging_ && Random(2)) {
      return *targets_[unmerged_count_ + set_ * 3 + Random(3)];
    }
    return *targets_[Random(unmerged_count_)];
  }

  void Pass() {
    if (with_strips_ && !Random(is_merging_ ? 4 : 3)) {
      if (is_merging_) {
        EndSession();
      } else {
        BeginSession();
      }
    }
    if (!is_merging_ && !Random(4)) {
      Seed();
    }
    if (with_strips_ && !Random(6)) {
      // A resolve reads it.
      Surface& surface = *targets_[unmerged_count_ + Random(2) * 3 + Random(3)];
      if (surface.is_ended) {
        MoveToTwin(surface);
      }
    }
    if (!Random(4)) {
      Replace(*targets_[Random(uint32_t(targets_.size()))]);
    }
    while (!Random(3)) {
      const uint32_t first = Random(2) ? Random(kTiles) : 0;
      Surface& surface = RandomSurface();
      TakeAll(surface, first, first + 1 + Random(kTiles - first));
      if (Random(2)) {
        Clear(surface, surface.target.layout().GetBounds());
      }
    }
    std::vector<Surface*> surfaces;
    Rect area = {0, 0, 32, 1 + Random(is_merging_ ? 24 : 16)};
    while (surfaces.empty() || !Random(3)) {
      Surface* surface = &RandomSurface();
      if (std::find(surfaces.cbegin(), surfaces.cend(), surface) ==
          surfaces.cend()) {
        surfaces.push_back(surface);
        area = area.Intersect(surface->target.layout().GetBounds());
      }
    }
    auto tiles_to = [](const Surface& surface, uint32_t row) {
      const Layout& layout = surface.target.layout();
      if (surface.is_merged) {
        return kBandTiles;
      }
      return (row + layout.tile_height - 1) / layout.tile_height *
             layout.pitch_tiles;
    };
    // What the later ones share with the earlier ones is theirs then.
    for (Surface* surface : surfaces) {
      if (!Random(3)) {
        // Only what it has already is loaded.
        continue;
      }
      if (surface->is_merged || Random(6)) {
        // Some of it may only come once the pass is open.
        TakeAll(*surface, 0, tiles_to(*surface, Random(4) ? area.bottom : 1));
      } else {
        TakeBands(*surface);
      }
    }
    // The copies wait for a later pass.
    if (!Random(3)) {
      return;
    }
    if (!Random(3)) {
      Clear(*surfaces[Random(uint32_t(surfaces.size()))], area);
      if (Random(2)) {
        return;
      }
    }
    // Everything a draw writes has to be taken before it.
    auto take_drawn = [&] {
      Surface& surface = *surfaces.back();
      return TakeAll(surface, 0, tiles_to(surface, area.bottom));
    };
    // Without a draw, the pass only loads what isn't drawn to.
    bool is_open = Random(2) && Begin(surfaces, area, false);
    for (uint32_t draws = Random(4); draws; --draws) {
      if (draws == 1 && !take_drawn()) {
        is_open = false;
      }
      if (!Random(4)) {
        Clear(*surfaces[Random(uint32_t(surfaces.size()))], area);
      }
      Surface& surface = *surfaces[Random(uint32_t(surfaces.size()))];
      const Rect rect = RandomRect(area);
      // Of color, the bits that are the stencil in depth.
      const uint8_t planes = surface.planes == kPlaneColor && !Random(3)
                                 ? kPlaneStencil
                                 : surface.planes;
      // The draw overwrites all of a rectangle.
      if (planes == surface.planes && Random(2)) {
        surface.target.SetUndefined(rect, surface.planes);
      }
      if (!Begin(surfaces, area, is_open)) {
        Begin(surfaces, area, false);
      }
      is_open = true;
      Draw(surface, rect, planes);
    }
  }

  // Compares a copy of the textures with all that waits in them.
  bool Matches() {
    if (Random(4)) {
      return true;
    }
    EndPass();
    for (auto& surface : targets_) {
      Make(*surface);
    }
    auto is_same = [](Surface& surface, uint32_t tile) {
      for (uint32_t dword = 0; dword < 8; ++dword) {
        uint32_t half;
        if (!(Dword(surface, surface.waiting, tile, dword, half) ==
              Dword(surface, surface.eager, tile, dword, half))) {
          return false;
        }
      }
      return true;
    };
    for (uint32_t i = 0; i < kTiles * kBands; ++i) {
      const uint32_t tile = i % kTiles, strip = i / kTiles;
      Surface& owner = *owners_[tile];
      if (!is_same(owner, TileIn(owner, tile, strip))) {
        return false;
      }
      Surface* carry = carries_[tile];
      if (carry && strip < kBands - 1 &&
          !is_same(*carry, strip * kBandTiles +
                               (tile + kTiles - carry->base) % kTiles)) {
        return false;
      }
      for (uint32_t dword = 0; dword < 8; ++dword) {
        uint32_t half;
        for (const auto& owners : depth_owners_) {
          if (Surface* depth = owners[tile]) {
            const uint32_t depth_tile = TileIn(*depth, tile, strip);
            const Pixel& waiting =
                Dword(*depth, depth->waiting, depth_tile, dword, half);
            const Pixel& eager =
                Dword(*depth, depth->eager, depth_tile, dword, half);
            if (uint32_t(waiting.bits ^ eager.bits) >> 8 ||
                waiting.extra != eager.extra) {
              return false;
            }
          }
        }
      }
    }
    return true;
  }

  std::mt19937 random_;
  bool miss_writes_;
  bool with_strips_;
  bool is_merging_ = false, is_seeding_ = false;
  Surface* moved_ = nullptr;
  // Of the two sets of merged render targets, after the others.
  uint32_t set_ = 0, unmerged_count_ = 0, carries_taken_ = 0,
           host_depths_cleared_ = 0;
  // Which merged one has what the strips before the last one left.
  std::vector<Surface*> carries_;
  bool valid_ = true;
  // The owners may be the new ones already.
  bool is_taking_ = false;
  uint64_t dwords_eager_ = 0, dwords_made_ = 0;
  std::vector<std::unique_ptr<Surface>> targets_;
  std::vector<Surface*> owners_;
  std::vector<Surface*> depth_owners_[2];
  std::vector<Surface*> open_surfaces_;
};

TEST_CASE("EDRAM model gives what copying at once does", "[edram_model]") {
  uint64_t dwords_eager = 0, dwords_made = 0;
  for (uint32_t seed = 0; seed < 500; ++seed) {
    CAPTURE(seed);
    Simulation simulation(seed, false);
    REQUIRE(simulation.Run(100) == Simulation::Result::kSame);
    dwords_eager += simulation.dwords_eager();
    dwords_made += simulation.dwords_made();
  }
  CHECK(dwords_made < dwords_eager);
}

TEST_CASE("EDRAM model gives what copying at once does with merged strips",
          "[edram_model]") {
  uint64_t dwords_eager = 0, dwords_made = 0;
  uint32_t carries_taken = 0, host_depths_cleared = 0;
  for (uint32_t seed = 0; seed < 800; ++seed) {
    CAPTURE(seed);
    Simulation simulation(seed, false, true);
    REQUIRE(simulation.Run(100) == Simulation::Result::kSame);
    dwords_eager += simulation.dwords_eager();
    dwords_made += simulation.dwords_made();
    carries_taken += simulation.carries_taken();
    host_depths_cleared += simulation.host_depths_cleared();
  }
  CHECK(dwords_made < dwords_eager);
  CHECK(carries_taken > 500);
  CHECK(host_depths_cleared > 400);
}

TEST_CASE("EDRAM model reports every missed write", "[edram_model]") {
  bool reported = false;
  for (uint32_t seed = 0; seed < 100; ++seed) {
    CAPTURE(seed);
    Simulation simulation(seed, true, seed % 2 != 0);
    const Simulation::Result result = simulation.Run(100);
    CHECK(result != Simulation::Result::kDifferent);
    reported |= result == Simulation::Result::kReported;
  }
  CHECK(reported);
}

}  // namespace test
}  // namespace edram_model
}  // namespace metal
}  // namespace gpu
}  // namespace xe
