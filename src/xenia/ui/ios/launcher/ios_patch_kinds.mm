/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_patch_kinds.h"

#include <algorithm>
#include <map>
#include <set>

#import "xenia/ui/ios/app/windowed_app_context_ios.h"
#include "xenia/ui/ios/launcher/ios_patch_layout.h"

namespace {

NSString* LowerName(const std::string& text) {
  return [[NSString stringWithUTF8String:text.c_str()] ?: @"" lowercaseString];
}

// The first number |pattern|'s first group matches in |text|, or 0.
NSInteger FirstNumber(NSString* text, NSString* pattern) {
  NSRegularExpression* expression =
      [NSRegularExpression regularExpressionWithPattern:pattern
                                                options:NSRegularExpressionCaseInsensitive
                                                  error:nil];
  NSTextCheckingResult* match = [expression firstMatchInString:text
                                                       options:0
                                                         range:NSMakeRange(0, text.length)];
  if (!match || match.numberOfRanges < 2 || [match rangeAtIndex:1].location == NSNotFound) {
    return 0;
  }
  return [[text substringWithRange:[match rangeAtIndex:1]] integerValue];
}

// The rate a frame-rate patch names: "60 FPS", or "up to 120 fps" in its description. Not "the 30
// fps lock" it removes.
NSInteger FrameRateOf(const xe::ui::IOSPatchEntrySummary& patch) {
  NSInteger rate = FirstNumber(LowerName(patch.name), @"(\\d{2,3})\\s*fps");
  if (!rate) {
    rate = FirstNumber(LowerName(patch.description), @"up to (\\d{2,3})\\s*(?:fps|frames)");
  }
  return rate;
}

}  // namespace

XeniaPatchKind XeniaPatchKindOf(const xe::ui::IOSPatchEntrySummary& patch) {
  return XeniaPatchKind(xe::ui::patch_layout::KindOf(patch.name, patch.fills_screen,
                                                     patch.lifts_refresh_cap,
                                                     patch.extended_edram));
}

NSString* XeniaPatchKindTitle(XeniaPatchKind kind) {
  switch (kind) {
    case XeniaPatchKindScreen:
      return NSLocalizedString(@"Screen", @"Mac Library panel: patch group (fill screen)");
    case XeniaPatchKindFrameRate:
      return NSLocalizedString(@"Frame Rate", @"Mac Library panel: patch group");
    case XeniaPatchKindResolution:
      return NSLocalizedString(@"Resolution", @"Mac Library panel: patch group");
    case XeniaPatchKindGraphics:
      return NSLocalizedString(@"Graphics", @"Mac Library panel: patch group");
    case XeniaPatchKindOther:
      return NSLocalizedString(@"More", @"Mac Library panel: patch group (everything else)");
  }
  return nil;
}

UIColor* XeniaPatchKindColor(XeniaPatchKind kind) {
  switch (kind) {
    case XeniaPatchKindScreen:
      return [UIColor colorWithRed:0x64 / 255.0 green:0xD2 / 255.0 blue:0xFF / 255.0 alpha:1.0];
    case XeniaPatchKindFrameRate:
      return [UIColor colorWithRed:0x30 / 255.0 green:0xD1 / 255.0 blue:0x58 / 255.0 alpha:1.0];
    case XeniaPatchKindResolution:
      return [UIColor colorWithRed:0xFF / 255.0 green:0x9F / 255.0 blue:0x0A / 255.0 alpha:1.0];
    default:
      return nil;
  }
}

XeniaPatchVersionMatch XeniaPatchMatchVersion(const xe::ui::IOSPatchEntrySummary& patch,
                                              uint64_t module_hash, const std::string& build) {
  if (patch.apply_status == "needs_update") {
    return XeniaPatchVersionMatch::kOtherVersion;
  }
  if (patch.builds.empty()) {
    return XeniaPatchVersionMatch::kApplies;
  }
  if (!module_hash) {
    return XeniaPatchVersionMatch::kVersionUnknown;
  }
  return !build.empty() &&
                 std::find(patch.builds.begin(), patch.builds.end(), build) != patch.builds.end()
             ? XeniaPatchVersionMatch::kApplies
             : XeniaPatchVersionMatch::kOtherVersion;
}

uint64_t XeniaPatchFilesVersion(const std::vector<xe::ui::IOSPatchFileSummary>& files,
                                std::string* build_out) {
  for (const auto& file : files) {
    if (file.module_hash) {
      if (build_out) {
        *build_out = file.build;
      }
      return file.module_hash;
    }
  }
  if (build_out) {
    build_out->clear();
  }
  return 0;
}

xe::ui::patch_layout::Layout XeniaPatchLayoutForFiles(
    const std::vector<xe::ui::IOSPatchFileSummary>& files, BOOL titleUpdateInstalled,
    std::vector<const xe::ui::IOSPatchEntrySummary*>* entries_out) {
  std::vector<xe::ui::patch_layout::Entry> entries;
  std::vector<std::vector<std::string>> executable_builds;
  if (entries_out) {
    entries_out->clear();
  }
  for (size_t f = 0; f < files.size(); ++f) {
    executable_builds.push_back(files[f].executable_builds);
    for (const auto& patch : files[f].patches) {
      xe::ui::patch_layout::Entry& entry = entries.emplace_back();
      entry.name = patch.name;
      entry.kind = xe::ui::patch_layout::Kind(XeniaPatchKindOf(patch));
      entry.builds = patch.builds;
      entry.needs_update = patch.apply_status == "needs_update";
      entry.ours = patch.author == "xenios-jp";
      entry.file = f;
      if (entries_out) {
        entries_out->push_back(&patch);
      }
    }
  }
  std::string build;
  const uint64_t module_hash = XeniaPatchFilesVersion(files, &build);
  return xe::ui::patch_layout::Arrange(entries, executable_builds, module_hash, build,
                                       titleUpdateInstalled);
}

namespace {

// What chips patches give. An uncapped frame rate is NSIntegerMax.
struct ChipGives {
  bool fill = false;
  bool high_resolution = false;
  bool unlocked = false;
  NSInteger rate = 0;

  void Add(const xe::ui::IOSPatchEntrySummary& patch) {
    // A picture larger than the console's, from any patch that is on.
    if (patch.extended_edram || xe::ui::patch_layout::HeightOf(patch.name) > 720) {
      high_resolution = true;
    }
    switch (XeniaPatchKindOf(patch)) {
      case XeniaPatchKindScreen:
        fill = true;
        break;
      case XeniaPatchKindFrameRate: {
        const NSInteger patch_rate = FrameRateOf(patch);
        rate = unlocked ? MAX(rate, patch_rate ?: NSIntegerMax) : (patch_rate ?: NSIntegerMax);
        unlocked = true;
        break;
      }
      default:
        break;
    }
  }
  void Join(const ChipGives& other) {
    fill |= other.fill;
    high_resolution |= other.high_resolution;
    if (other.unlocked) {
      rate = unlocked ? MAX(rate, other.rate) : other.rate;
      unlocked = true;
    }
  }
  // Only what both give; the lower frame rate.
  void Keep(const ChipGives& other) {
    fill &= other.fill;
    high_resolution &= other.high_resolution;
    if (unlocked && other.unlocked) {
      rate = MIN(rate, other.rate);
    } else {
      unlocked = false;
      rate = 0;
    }
  }
};

}  // namespace

@implementation XeniaPatchChips

- (void)dealloc {
  [_frameRate release];
  [super dealloc];
}

- (BOOL)empty {
  return !_fillsScreen && !_frameRate && !_highResolution && !_copyDamaged;
}

+ (XeniaPatchChips*)chipsForFiles:(const std::vector<xe::ui::IOSPatchFileSummary>&)files
             titleUpdateInstalled:(BOOL)titleUpdateInstalled {
  XeniaPatchChips* chips = [[[XeniaPatchChips alloc] init] autorelease];
  // Only the patches for this copy count, as in the Patches tab (XeniaPatchLayoutForFiles).
  // When the copy may be one of several title updates, a patch counts only if every one of them
  // has an enabled patch that gives the same.
  std::vector<const xe::ui::IOSPatchEntrySummary*> entries;
  const xe::ui::patch_layout::Layout layout =
      XeniaPatchLayoutForFiles(files, titleUpdateInstalled, &entries);
  ChipGives gives;
  for (const auto& section : layout.sections) {
    for (const auto& row : section) {
      for (size_t i : row) {
        if (entries[i]->is_enabled) {
          gives.Add(*entries[i]);
        }
      }
    }
  }
  if (!layout.ambiguous_builds.empty()) {
    std::map<std::string, ChipGives> by_build;
    for (const auto& [key, rows] : layout.by_version) {
      for (const auto& row : rows) {
        for (size_t i : row) {
          if (entries[i]->is_enabled) {
            for (const std::string& name : entries[i]->builds) {
              by_build[name].Add(*entries[i]);
            }
          }
        }
      }
    }
    // What every version gives; a version with nothing on gives nothing.
    ChipGives agreed = by_build[*layout.ambiguous_builds.begin()];
    for (const std::string& name : layout.ambiguous_builds) {
      agreed.Keep(by_build[name]);
    }
    gives.Join(agreed);
  }
  chips.fillsScreen = gives.fill;
  chips.highResolution = gives.high_resolution;
  if (gives.unlocked) {
    chips.frameRate = gives.rate == NSIntegerMax
                          ? @""
                          : [NSString stringWithFormat:@"%ld", (long)gives.rate];
  }
  return chips;
}

@end
