/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The Patches tab's and the cover chips' sorting of a game's patches. Header
// only, so it runs here on macOS.
#include "xenia/ui/ios/launcher/ios_patch_layout.h"

#include <string>
#include <vector>

#include "third_party/catch/include/catch.hpp"

namespace xe {
namespace ui {
namespace test {

using namespace patch_layout;

namespace {

Entry Make(std::string name, std::vector<std::string> builds, bool ours = false,
           bool fills = false, bool uncapped = false) {
  Entry entry;
  entry.kind = KindOf(name, fills, uncapped, false);
  entry.name = std::move(name);
  entry.builds = std::move(builds);
  entry.ours = ours;
  return entry;
}

std::vector<std::string> Names(const std::vector<Entry>& entries,
                               const std::vector<Layout::Row>& rows) {
  std::vector<std::string> names;
  for (const auto& row : rows) {
    names.push_back(entries[row.front()].name);
  }
  return names;
}

Section SectionOfName(const std::string& name) {
  return SectionOf(KindOf(name, false, false, false), name);
}

// As grand_theft_auto_v.patch.toml: Canary's per-title-update patches, ours
// for the disc.
std::vector<Entry> GtaV() {
  return {
      Make("60 FPS", {"tu10"}),
      Make("Skip Intro", {"tu10"}),
      Make("Aspect Ratio", {"tu26"}),
      Make("FPS Uncap", {"tu26"}),
      Make("Skip Intro Logos", {"tu26"}),
      Make("60 FPS", {"tu26"}),
      Make("Aspect Ratio", {"tu27"}),
      Make("FPS Uncap", {"tu27"}),
      Make("Fill Screen", {"disc"}, true, true),
      Make("16x anisotropic filtering", {"disc"}, true),
      Make("Uncapped frame rate", {"disc"}, true, false, true),
      Make("HDR", {}, true),
  };
}
const std::vector<std::vector<std::string>> kGtaVBuilds = {
    {"disc", "tu10", "tu26", "tu27"}};

}  // namespace

TEST_CASE("Patch kinds come from whole words of the name",
          "[ios_patch_layout]") {
  CHECK(SectionOfName("Skip Intro Logos") == Section::kMore);
  CHECK(SectionOfName("Skip Legal Screens") == Section::kMore);
  CHECK(SectionOfName("Highlight Items") == Section::kMore);
  CHECK(SectionOfName("Show FPS") == Section::kMore);
  CHECK(SectionOfName("Show Frametime") == Section::kMore);
  CHECK(SectionOfName("60 FPS") == Section::kFrameRate);
  CHECK(SectionOfName("Unlock 60fps") == Section::kFrameRate);
  CHECK(SectionOfName("Uncapped frame rate") == Section::kFrameRate);
  CHECK(SectionOfName("60Hz mode") == Section::kFrameRate);
  CHECK(SectionOfName("FOV 90") == Section::kScreen);
  CHECK(SectionOfName("21:9 Aspect Ratio") == Section::kScreen);
  CHECK(SectionOfName("1920x1080 Resolution") == Section::kScreen);
  CHECK(SectionOfName("540p Mode, 4x MSAA") == Section::kScreen);
  CHECK(SectionOfName("No MSAA") == Section::kGraphics);
  CHECK(SectionOfName("16x anisotropic filtering") == Section::kGraphics);
  CHECK(SectionOfName("Disable Sunflare") == Section::kGraphics);
  CHECK(SectionOfName("No depth of field") == Section::kGraphics);
  CHECK(SectionOfName("Disable All Post-Processing") == Section::kGraphics);
  CHECK(SectionOfName("No character shadows") == Section::kGraphics);
  CHECK(SectionOfName("Disable LOD") == Section::kGraphics);
  CHECK(SectionOfName("Infinite Ammo") == Section::kMore);
  CHECK(KindOf("Anything", true, false, false) == Kind::kScreen);
  CHECK(KindOf("Anything", false, true, false) == Kind::kFrameRate);
  CHECK(HeightOf("1280x720 Resolution") == 720);
  CHECK(HeightOf("Skip 100 intros") == 0);
}

TEST_CASE("A disc copy leads with the disc's patches", "[ios_patch_layout]") {
  const auto entries = GtaV();
  // The version isn't known yet: every name once, ours first.
  const Layout layout = Arrange(entries, kGtaVBuilds, 0, "", false);
  CHECK(Names(entries, layout.sections[int(Section::kScreen)]) ==
        std::vector<std::string>{"Fill Screen", "Aspect Ratio"});
  CHECK(Names(entries, layout.sections[int(Section::kFrameRate)]) ==
        std::vector<std::string>{"Uncapped frame rate", "60 FPS", "FPS Uncap"});
  CHECK(Names(entries, layout.sections[int(Section::kGraphics)]) ==
        std::vector<std::string>{"16x anisotropic filtering", "HDR"});
  CHECK(Names(entries, layout.sections[int(Section::kMore)]) ==
        std::vector<std::string>{"Skip Intro", "Skip Intro Logos"});
  // The chips count only the disc's.
  CHECK(layout.applies == std::vector<size_t>{8, 9, 10, 11});
  CHECK(layout.by_version.empty());
}

TEST_CASE("A copy with one of several title updates may be any of them",
          "[ios_patch_layout]") {
  const auto entries = GtaV();
  const Layout layout = Arrange(entries, kGtaVBuilds, 0, "", true);
  CHECK(layout.sections[int(Section::kScreen)] ==
        std::vector<Layout::Row>{{8}, {2, 6}});
  CHECK(layout.applies == std::vector<size_t>{11});
  CHECK(layout.by_version == std::vector<size_t>{0, 1, 2, 3, 4, 5, 6, 7});
  CHECK(layout.ambiguous_builds ==
        std::set<std::string>{"tu10", "tu26", "tu27"});
}

TEST_CASE("A known version shows its patches, ours first",
          "[ios_patch_layout]") {
  auto entries = GtaV();
  entries.push_back(Make("Uncapped frame rate", {"tu26"}, true, false, true));
  const Layout layout = Arrange(entries, kGtaVBuilds, 0x1234, "tu26", false);
  CHECK(Names(entries, layout.sections[int(Section::kFrameRate)]) ==
        std::vector<std::string>{"Uncapped frame rate", "FPS Uncap", "60 FPS"});
  CHECK(Names(entries, layout.sections[int(Section::kScreen)]) ==
        std::vector<std::string>{"Aspect Ratio"});
  CHECK(Names(entries, layout.sections[int(Section::kMore)]) ==
        std::vector<std::string>{"Skip Intro Logos"});
  CHECK(layout.ambiguous_builds.empty());
}

TEST_CASE("One title update installed is that update", "[ios_patch_layout]") {
  // As grand_theft_auto_iv.patch.toml: everything for tu8 but one patch.
  const std::vector<Entry> entries = {
      Make("Skip Legal Screens", {"tu8"}),
      Make("Skip Legal Screens", {"stock"}),
      Make("Fill Screen", {"tu8"}, true, true),
      Make("Uncapped frame rate", {"tu8"}, true, false, true),
  };
  const std::vector<std::vector<std::string>> builds = {{"tu8", "stock"}};
  const Layout disc = Arrange(entries, builds, 0, "", false);
  CHECK(disc.sections[int(Section::kMore)] == std::vector<Layout::Row>{{0, 1}});
  CHECK(disc.applies == std::vector<size_t>{1});
  const Layout updated = Arrange(entries, builds, 0, "", true);
  CHECK(updated.applies == std::vector<size_t>{0, 2, 3});
  CHECK(updated.by_version.empty());
}

TEST_CASE("Campaign and multiplayer share a switch", "[ios_patch_layout]") {
  // As call_of_duty_world_at_war.patch.toml.
  const std::vector<Entry> entries = {
      Make("Fill Screen", {"campaign"}, false, true),
      Make("FOV 90", {"campaign"}),
      Make("Fill Screen", {"multiplayer"}, false, true),
      Make("FOV 90", {"multiplayer"}),
      Make("Fixed on-startup crash", {"proto_mp", "proto_sp"}),
      Make("Toggle r_drawEntities", {"proto_sp"}),
  };
  const std::vector<std::vector<std::string>> builds = {
      {"proto_mp", "proto_sp", "campaign", "multiplayer"}};
  const Layout layout = Arrange(entries, builds, 0, "", false);
  REQUIRE(layout.sections[int(Section::kScreen)].size() == 2);
  CHECK(layout.sections[int(Section::kScreen)][0] == Layout::Row{0, 2});
  CHECK(layout.sections[int(Section::kScreen)][1] == Layout::Row{1, 3});
  CHECK(layout.applies == std::vector<size_t>{0, 1, 2, 3});
}

TEST_CASE("Patches of one name share a switch", "[ios_patch_layout]") {
  const int kMore = int(Section::kMore);
  // As minecraft.patch.toml: the patcher finds the variant that fits.
  std::vector<Entry> entries = {
      Make("Performance", {}), Make("Debug Menu", {"tu0"}),
      Make("Performance", {}), Make("Performance", {}),
      Make("Performance", {}),
  };
  const std::vector<std::vector<std::string>> builds = {{"tu0", "tu75"}};
  const std::vector<Layout::Row> both = {{0, 2, 3, 4}, {1}};
  CHECK(Arrange(entries, builds, 0, "", false).sections[kMore] == both);
  CHECK(Arrange(entries, builds, 1, "tu0", false).sections[kMore] == both);
  CHECK(Arrange(entries, builds, 1, "tu75", false).sections[kMore] ==
        std::vector<Layout::Row>{{0, 2, 3, 4}});

  // None fits.
  for (Entry& entry : entries) {
    entry.needs_update = entry.name == "Performance";
  }
  CHECK(Arrange(entries, builds, 1, "tu0", false).sections[kMore] ==
        std::vector<Layout::Row>{{1}});

  // The switch shows the state of the variant for the version, also from
  // another file. A name of one entry is a row as well.
  entries = {Make("Debug Menu", {"tu0"}), Make("Debug Menu", {"tu75"}),
             Make("Skip Intro", {}), Make("Debug Menu", {})};
  entries[3].file = 1;
  CHECK(Arrange(entries, {builds[0], {}}, 1, "tu75", false).sections[kMore] ==
        std::vector<Layout::Row>{{1, 3}, {2}});
}

TEST_CASE("A version the file doesn't name keeps what fits it",
          "[ios_patch_layout]") {
  std::vector<Entry> entries = {Make("Skip Intro", {"tu0"}),
                                Make("Infinite Ammo", {"tu0"}),
                                Make("Skip Logos", {"game_dll"})};
  entries[1].needs_update = true;
  const std::vector<std::vector<std::string>> builds = {{"tu0", "tu75"}};
  CHECK(Arrange(entries, builds, 1, "", false).sections[int(Section::kMore)] ==
        std::vector<Layout::Row>{{0}, {2}});
  // A DLL's patch stays once the executable's version is known.
  CHECK(Arrange(entries, builds, 1, "tu75", false)
            .sections[int(Section::kMore)] == std::vector<Layout::Row>{{2}});
}

TEST_CASE("Graphics keep the file's order", "[ios_patch_layout]") {
  // As halo_3.patch.toml: one of Canary's among ours.
  const std::vector<Entry> entries = {
      Make("No motion blur", {}, true),
      Make("16x anisotropic filtering", {}),
      Make("Sun Shafts", {}, true),
  };
  const Layout layout = Arrange(entries, {{}}, 0, "", false);
  CHECK(Names(entries, layout.sections[int(Section::kGraphics)]) ==
        std::vector<std::string>{"No motion blur", "16x anisotropic filtering",
                                 "Sun Shafts"});
}

TEST_CASE("Title update builds", "[ios_patch_layout]") {
  CHECK(IsTitleUpdateBuild("tu8"));
  CHECK(IsTitleUpdateBuild("TU27"));
  CHECK_FALSE(IsTitleUpdateBuild("tu0"));
  CHECK_FALSE(IsTitleUpdateBuild("stock"));
  CHECK_FALSE(IsTitleUpdateBuild("tuesday"));
}

}  // namespace test
}  // namespace ui
}  // namespace xe
