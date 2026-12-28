/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LAUNCHER_IOS_PATCH_LAYOUT_H_
#define XENIA_UI_IOS_LAUNCHER_IOS_PATCH_LAYOUT_H_

// How a game's patches are sorted for the cover chips and the Patches tab: what
// each does, from its fields and the words of its name (the files have no field
// for it), and which are for the user's copy. Plain C++ and header only, so it
// is tested on macOS (xenia-app-tests).

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace xe {
namespace ui {
namespace patch_layout {

// What a patch does. The values are XeniaPatchKind's (ios_patch_kinds.h).
enum class Kind : int { kScreen, kFrameRate, kResolution, kGraphics, kOther };

// The Patches tab's groups, in order: SCREEN (the screen's shape, picture size
// and field of view), FRAME RATE, GRAPHICS, MORE.
enum class Section : int { kScreen, kFrameRate, kGraphics, kMore };
constexpr int kSectionCount = 4;

// A name's words, lower case: runs of letters and runs of digits ("60FPS" is
// "60", "fps"; "Anti-Aliasing" is "anti", "aliasing").
inline std::vector<std::string> NameWords(std::string_view name) {
  std::vector<std::string> words;
  std::string word;
  int type = 0;  // 1 letters, 2 digits.
  for (char c : name) {
    const unsigned char u = static_cast<unsigned char>(c);
    const int t = std::isalpha(u) ? 1 : std::isdigit(u) ? 2 : 0;
    if (t != type && !word.empty()) {
      words.push_back(word);
      word.clear();
    }
    type = t;
    if (t) {
      word.push_back(static_cast<char>(std::tolower(u)));
    }
  }
  if (!word.empty()) {
    words.push_back(word);
  }
  return words;
}

// Whether |words| has |phrase|'s words in a row. A phrase word ending in '*'
// matches any word it starts ("shadow*": "shadows"); others match whole words
// only, so "lod" isn't in "logos".
inline bool HasPhrase(const std::vector<std::string>& words,
                      std::string_view phrase) {
  std::vector<std::string_view> parts;
  for (size_t start = 0; start < phrase.size();) {
    size_t end = phrase.find(' ', start);
    if (end == std::string_view::npos) {
      end = phrase.size();
    }
    if (end > start) {
      parts.push_back(phrase.substr(start, end - start));
    }
    start = end + 1;
  }
  if (parts.empty() || parts.size() > words.size()) {
    return false;
  }
  for (size_t i = 0; i + parts.size() <= words.size(); ++i) {
    bool match = true;
    for (size_t j = 0; match && j < parts.size(); ++j) {
      std::string_view part = parts[j];
      const std::string& word = words[i + j];
      if (!part.empty() && part.back() == '*') {
        part.remove_suffix(1);
        match = word.compare(0, part.size(), part) == 0;
      } else {
        match = word == part;
      }
    }
    if (match) {
      return true;
    }
  }
  return false;
}

inline bool HasAny(const std::vector<std::string>& words,
                   std::initializer_list<std::string_view> phrases) {
  return std::any_of(
      phrases.begin(), phrases.end(),
      [&](std::string_view phrase) { return HasPhrase(words, phrase); });
}

// The height a picture-size patch names: "1920x1080", "1080p"; 0 if none.
inline int HeightOf(std::string_view name) {
  const std::vector<std::string> words = NameWords(name);
  auto number = [](const std::string& word) {
    return word.size() >= 3 && word.size() <= 4 &&
                   std::isdigit(static_cast<unsigned char>(word[0]))
               ? std::stoi(word)
               : 0;
  };
  for (size_t i = 0; i < words.size(); ++i) {
    if (i + 2 < words.size() && number(words[i]) && words[i + 1] == "x" &&
        number(words[i + 2])) {
      return number(words[i + 2]);
    }
    if (i + 1 < words.size() && number(words[i]) && words[i + 1] == "p") {
      return number(words[i]);
    }
  }
  return 0;
}

// What a patch does: its fields (aspect_auto, refresh_cap = false, edram =
// "extended"), else the words of its name. "Show FPS" and "FPS counter" are
// counters, not unlocks.
inline Kind KindOf(std::string_view name, bool fills_screen,
                   bool lifts_refresh_cap, bool extended_edram) {
  const std::vector<std::string> words = NameWords(name);
  if (fills_screen ||
      HasAny(words, {"fill screen", "aspect ratio", "widescreen", "ultrawide",
                     "ultra wide"})) {
    return Kind::kScreen;
  }
  if (lifts_refresh_cap ||
      (!HasAny(words, {"show", "counter", "display fps", "fps display"}) &&
       HasAny(words, {"fps", "hz", "frame", "frames", "framerate", "framerates",
                      "vsync", "v sync"}))) {
    return Kind::kFrameRate;
  }
  if (extended_edram || HeightOf(name) ||
      HasAny(words, {"resolution*", "res"})) {
    return Kind::kResolution;
  }
  if (HasAny(words, {"blur*",
                     "dof",
                     "depth of field",
                     "bloom",
                     "aa",
                     "msaa",
                     "fxaa",
                     "smaa",
                     "taa",
                     "anti aliasing",
                     "antialias*",
                     "aliasing",
                     "af",
                     "anisotropic",
                     "filtering",
                     "texture filter*",
                     "flare",
                     "flares",
                     "sunflare",
                     "lens flare",
                     "shadow*",
                     "lod",
                     "lods",
                     "light",
                     "lights",
                     "lighting",
                     "hdr",
                     "detail*",
                     "reflection*",
                     "shading",
                     "shader*",
                     "post processing",
                     "postprocessing",
                     "ambient occlusion",
                     "ssao",
                     "edge smoothing",
                     "grass",
                     "foliage",
                     "sharp*",
                     "sun shafts",
                     "god rays",
                     "fog",
                     "draw distance",
                     "view distance",
                     "vignette",
                     "chromatic aberration",
                     "film grain",
                     "grain",
                     "dithering",
                     "gamma",
                     "upscal*",
                     "metalfx"})) {
    return Kind::kGraphics;
  }
  return Kind::kOther;
}

// The tab's group for a patch: picture size and field of view go with the
// screen's shape.
inline Section SectionOf(Kind kind, std::string_view name) {
  switch (kind) {
    case Kind::kScreen:
    case Kind::kResolution:
      return Section::kScreen;
    case Kind::kFrameRate:
      return Section::kFrameRate;
    case Kind::kGraphics:
      return Section::kGraphics;
    case Kind::kOther:
      break;
  }
  const std::vector<std::string> words = NameWords(name);
  return HasAny(words, {"fov", "field of view", "aspect", "letterbox*",
                        "pillarbox*", "black bars"})
             ? Section::kScreen
             : Section::kMore;
}

// A title update's build, by the format's names for one (the repository's
// README: `tu3 = { hash = "…" }`): "tu" and a number above 0. "tu0", "stock",
// "disc" and the region names are a disc's.
inline bool IsTitleUpdateBuild(std::string_view name) {
  if (name.size() < 3 || (name[0] != 't' && name[0] != 'T') ||
      (name[1] != 'u' && name[1] != 'U')) {
    return false;
  }
  bool above_zero = false;
  for (size_t i = 2; i < name.size(); ++i) {
    if (name[i] < '0' || name[i] > '9') {
      return false;
    }
    above_zero |= name[i] != '0';
  }
  return above_zero;
}

// One patch of a file, as far as sorting goes.
struct Entry {
  std::string name;
  Kind kind = Kind::kOther;
  // The file's builds it is for; empty: every build.
  std::vector<std::string> builds;
  // The patcher found it doesn't apply to the game's version ("needs_update").
  bool needs_update = false;
  // One of XeniOS's own (author xenios-jp), not one taken over from Canary's
  // files.
  bool ours = false;
  // Its file's index in the list of files.
  size_t file = 0;
};

// The versions a copy whose version isn't known yet can be, of one file.
// |executable_builds|: the file's [builds] that are the game's executable, not
// a DLL. |patch_builds|, and |screen_builds|: the builds any patch of the file
// names, and those its screen and frame-rate patches name.
//   - No title update installed: the disc's builds (not "tuN"). With one: the
//   title updates'
//     builds, else (a file whose builds aren't named by title update) every
//     build.
//   - Of those, the ones the game's screen and frame-rate patches are written
//   for, if they are
//     written for any: a prototype's builds in the file are not the copy's.
// |ambiguous| when they are versions of the game the copy can't be all of at
// once: more than one title update.
struct Candidates {
  std::set<std::string> builds;
  std::set<std::string> executable;
  bool ambiguous = false;
};
inline Candidates CandidateBuilds(
    const std::vector<std::string>& executable_builds,
    const std::set<std::string>& patch_builds,
    const std::set<std::string>& screen_builds, bool title_update_installed) {
  Candidates out;
  out.executable = executable_builds.empty()
                       ? patch_builds
                       : std::set<std::string>(executable_builds.begin(),
                                               executable_builds.end());
  for (const std::string& name : out.executable) {
    if (IsTitleUpdateBuild(name) == bool(title_update_installed)) {
      out.builds.insert(name);
    }
  }
  if (out.builds.empty()) {
    out.builds = out.executable;
  }
  std::set<std::string> shipped;
  for (const std::string& name : out.builds) {
    if (screen_builds.contains(name)) {
      shipped.insert(name);
    }
  }
  if (!shipped.empty()) {
    out.builds = std::move(shipped);
  }
  out.ambiguous =
      out.builds.size() > 1 &&
      std::all_of(out.builds.begin(), out.builds.end(),
                  [](const std::string& b) { return IsTitleUpdateBuild(b); });
  return out;
}

// The files' candidates, one per file, from the entries.
inline std::vector<Candidates> FileCandidates(
    const std::vector<Entry>& entries,
    const std::vector<std::vector<std::string>>& executable_builds,
    bool title_update_installed) {
  std::vector<std::set<std::string>> patch_builds(executable_builds.size());
  std::vector<std::set<std::string>> screen_builds(executable_builds.size());
  for (const Entry& entry : entries) {
    if (entry.file >= executable_builds.size()) {
      continue;
    }
    patch_builds[entry.file].insert(entry.builds.begin(), entry.builds.end());
    if (entry.kind == Kind::kScreen || entry.kind == Kind::kFrameRate) {
      screen_builds[entry.file].insert(entry.builds.begin(),
                                       entry.builds.end());
    }
  }
  std::vector<Candidates> out;
  out.reserve(executable_builds.size());
  for (size_t i = 0; i < executable_builds.size(); ++i) {
    out.push_back(CandidateBuilds(executable_builds[i], patch_builds[i],
                                  screen_builds[i], title_update_installed));
  }
  return out;
}

// The tab, by entry index. A row is the entries one switch turns: a file's
// patches of one name are variants of one patch, for the game's versions or
// its executables (campaign and multiplayer).
struct Layout {
  using Row = std::vector<size_t>;
  // The patches for the copy, by Section, in the files' order; in SCREEN and
  // FRAME RATE XeniOS's own first.
  std::vector<Row> sections[kSectionCount];
  // The version isn't known and the copy can be one of several title updates:
  // their patches, one group per set of builds ("tu26"), in the order the files
  // name them.
  std::vector<std::pair<std::string, std::vector<Row>>> by_version;
  // The title updates' builds those groups are for.
  std::set<std::string> ambiguous_builds;
  // The patches for versions the copy isn't.
  std::vector<size_t> others;
};

// |module_hash| and |build|: the version the game last ran as (0 before its
// first run) and its name in the file's [builds]. |executable_builds|: per
// file, as in CandidateBuilds.
inline Layout Arrange(
    const std::vector<Entry>& entries,
    const std::vector<std::vector<std::string>>& executable_builds,
    uint64_t module_hash, const std::string& build,
    bool title_update_installed) {
  using Row = Layout::Row;
  Layout layout;
  const std::vector<Candidates> candidates =
      FileCandidates(entries, executable_builds, title_update_installed);
  if (!module_hash) {
    for (const Candidates& file : candidates) {
      if (file.ambiguous) {
        layout.ambiguous_builds.insert(file.builds.begin(), file.builds.end());
      }
    }
  }
  enum class Place { kApplies, kByVersion, kOther };
  std::vector<Place> place(entries.size(), Place::kOther);
  for (size_t i = 0; i < entries.size(); ++i) {
    const Entry& entry = entries[i];
    if (entry.needs_update) {
      place[i] = Place::kOther;
    } else if (entry.builds.empty()) {
      place[i] = Place::kApplies;
    } else if (module_hash) {
      place[i] = std::find(entry.builds.begin(), entry.builds.end(), build) !=
                         entry.builds.end()
                     ? Place::kApplies
                     : Place::kOther;
    } else if (entry.file < candidates.size()) {
      const Candidates& file = candidates[entry.file];
      const bool executable = std::any_of(
          entry.builds.begin(), entry.builds.end(),
          [&](const std::string& b) { return file.executable.contains(b); });
      const bool candidate = std::any_of(
          entry.builds.begin(), entry.builds.end(),
          [&](const std::string& b) { return file.builds.contains(b); });
      // A DLL's patch is for the copy whenever the DLL loads.
      place[i] = !executable      ? Place::kApplies
                 : !candidate     ? Place::kOther
                 : file.ambiguous ? Place::kByVersion
                                  : Place::kApplies;
    } else {
      place[i] = Place::kApplies;
    }
  }
  auto same_patch = [&](size_t a, size_t b) {
    return entries[a].name == entries[b].name &&
           entries[a].file == entries[b].file;
  };
  // Rows: one per name and file. In SCREEN and FRAME RATE every patch does what
  // the others do (fill the screen, unlock the rate), so a third-party one ("60
  // FPS") goes under XeniOS's own ("Uncapped frame rate"). The other groups
  // keep the file's order, which its authors chose.
  auto add_rows = [&](std::vector<size_t> indices, Section section,
                      std::vector<Row>* rows) {
    if (section == Section::kScreen || section == Section::kFrameRate) {
      std::stable_partition(indices.begin(), indices.end(),
                            [&](size_t i) { return entries[i].ours; });
    }
    for (size_t i : indices) {
      auto same = std::find_if(rows->begin(), rows->end(), [&](const Row& row) {
        return same_patch(row.front(), i);
      });
      if (same != rows->end()) {
        same->push_back(i);
      } else {
        rows->push_back({i});
      }
    }
  };
  std::vector<size_t> by_section[kSectionCount];
  for (size_t i = 0; i < entries.size(); ++i) {
    switch (place[i]) {
      case Place::kApplies:
        by_section[int(SectionOf(entries[i].kind, entries[i].name))].push_back(
            i);
        break;
      case Place::kByVersion: {
        std::string key;
        for (const std::string& b : entries[i].builds) {
          key += (key.empty() ? "" : ", ") + b;
        }
        auto group =
            std::find_if(layout.by_version.begin(), layout.by_version.end(),
                         [&](const auto& g) { return g.first == key; });
        if (group == layout.by_version.end()) {
          layout.by_version.push_back({key, {}});
          group = layout.by_version.end() - 1;
        }
        group->second.push_back({i});
      } break;
      case Place::kOther:
        // Variants that name no build would all read the same.
        if (std::none_of(layout.others.begin(), layout.others.end(),
                         [&](size_t j) {
                           return entries[i].builds.empty() &&
                                  entries[j].builds.empty() &&
                                  same_patch(i, j);
                         })) {
          layout.others.push_back(i);
        }
        break;
    }
  }
  for (int s = 0; s < kSectionCount; ++s) {
    add_rows(by_section[s], Section(s), &layout.sections[s]);
  }
  // Within a version's group, in the sections' order.
  for (auto& [key, rows] : layout.by_version) {
    std::vector<size_t> indices;
    for (const Row& row : rows) {
      indices.push_back(row.front());
    }
    std::stable_sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
      return int(SectionOf(entries[a].kind, entries[a].name)) <
             int(SectionOf(entries[b].kind, entries[b].name));
    });
    rows.clear();
    for (size_t i : indices) {
      rows.push_back({i});
    }
  }
  return layout;
}

}  // namespace patch_layout
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_IOS_LAUNCHER_IOS_PATCH_LAYOUT_H_
