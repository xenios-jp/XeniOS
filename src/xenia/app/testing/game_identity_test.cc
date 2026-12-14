/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/game_identity.h"

#include <string>
#include <vector>

#include "third_party/catch/include/catch.hpp"

namespace xe {
namespace app {
namespace test {

TEST_CASE("File and executable names are not game titles", "[game_identity]") {
  CHECK(IsFileLikeGameTitle("XuiTutorial.exe"));
  CHECK(IsFileLikeGameTitle("GearGame-Xbox360-Shipping.pe"));
  CHECK(IsFileLikeGameTitle("Halo - Combat Evolved (USA).xiso"));
  CHECK(IsFileLikeGameTitle("Default"));
  CHECK(IsFileLikeGameTitle(""));
  CHECK_FALSE(IsFileLikeGameTitle("Gears of War 3"));
  CHECK_FALSE(IsFileLikeGameTitle("Dr. Jekyll"));
}

TEST_CASE("A better name replaces a worse one", "[game_identity]") {
  std::string title;
  GameTitleSource source = GameTitleSource::kFileName;
  CHECK(ImproveGameTitle(title, source, "Crysis 2 (World) (En,Fr)",
                         GameTitleSource::kFileName));
  CHECK_FALSE(ImproveGameTitle(title, source, "GearGame-Xbox360-Shipping.pe",
                               GameTitleSource::kCompatList));
  CHECK(ImproveGameTitle(title, source, "Crysis 2",
                         GameTitleSource::kCompatList));
  CHECK(ImproveGameTitle(title, source, "Crysis® 2",
                         GameTitleSource::kTitleDatabase));
  // The compatibility list only names what the database doesn't.
  CHECK_FALSE(ImproveGameTitle(title, source, "Crysis 2",
                               GameTitleSource::kCompatList));
  CHECK(ImproveGameTitle(title, source, "CRYSIS 2", GameTitleSource::kPackage));
  // The game's own name is the last word.
  CHECK(ImproveGameTitle(title, source, "Crysis 2", GameTitleSource::kGame));
  CHECK_FALSE(
      ImproveGameTitle(title, source, "CRYSIS 2", GameTitleSource::kPackage));
  CHECK(title == "Crysis 2");
}

TEST_CASE("Two names from one source resolve the same in any order",
          "[game_identity]") {
  std::string a, b;
  GameTitleSource sa = GameTitleSource::kFileName;
  GameTitleSource sb = GameTitleSource::kFileName;
  ImproveGameTitle(a, sa, "Oblivion", GameTitleSource::kPackage);
  ImproveGameTitle(a, sa, "OBLIVION", GameTitleSource::kPackage);
  ImproveGameTitle(b, sb, "OBLIVION", GameTitleSource::kPackage);
  ImproveGameTitle(b, sb, "Oblivion", GameTitleSource::kPackage);
  CHECK(a == b);
}

TEST_CASE("The game's own name beats the database's", "[game_identity]") {
  std::string title;
  GameTitleSource source = GameTitleSource::kFileName;
  CHECK(ImproveGameTitle(title, source, "SteinsGate FD",
                         GameTitleSource::kTitleDatabase));
  CHECK(ImproveGameTitle(title, source, "STEINS;GATE 比翼恋理のだーりん",
                         GameTitleSource::kGame));
  CHECK_FALSE(ImproveGameTitle(title, source, "SteinsGate FD",
                               GameTitleSource::kTitleDatabase));
  CHECK(title == "STEINS;GATE 比翼恋理のだーりん");
}

TEST_CASE("Copies of one disc count once", "[game_identity]") {
  // Oblivion as an installed package and an extracted folder.
  const std::vector<GameDiscCopy> two_formats = {{0x5B652ACF, 1, 1, true},
                                                 {0x6E0B7FE3, 0, 0, false}};
  CHECK(CountGameDiscs(two_formats) == 1);
  // One package in two folders.
  const std::vector<GameDiscCopy> same_package = {{0x7CD33B56, 0, 0, true},
                                                  {0x7CD33B56, 0, 0, true}};
  CHECK(CountGameDiscs(same_package) == 1);
  // Halo 3 and its Mythic disc.
  const std::vector<GameDiscCopy> mythic = {{0x2BCF91BB, 1, 1, true},
                                            {0x00D91BBA, 1, 1, true}};
  CHECK(CountGameDiscs(mythic) == 2);
  // Two discs of four, one of them in two formats.
  const std::vector<GameDiscCopy> set = {{0x368DE6DD, 1, 4, false},
                                         {0x1888BE4E, 2, 4, false},
                                         {0x12345678, 2, 4, true}};
  CHECK(CountGameDiscs(set) == 2);
  // A game as a folder and an image, with its install disc.
  const std::vector<GameDiscCopy> installer = {{0x72EA8B94, 1, 1, false},
                                               {0x72EA8B94, 1, 1, false},
                                               {0x0C94D453, 1, 1, false, true}};
  CHECK(CountGameDiscs(installer) == 2);
}

}  // namespace test
}  // namespace app
}  // namespace xe
