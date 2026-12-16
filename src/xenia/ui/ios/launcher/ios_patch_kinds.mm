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

namespace {

NSString* LowerName(const std::string& text) {
  return [[NSString stringWithUTF8String:text.c_str()] ?: @"" lowercaseString];
}

BOOL Contains(NSString* text, NSString* part) {
  return [text rangeOfString:part].location != NSNotFound;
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

// The height a resolution patch names ("1920x1080 resolution"), or 0.
NSInteger HeightOf(const xe::ui::IOSPatchEntrySummary& patch) {
  return FirstNumber(LowerName(patch.name), @"\\d{3,4}\\s*[x×]\\s*(\\d{3,4})");
}

}  // namespace

XeniaPatchKind XeniaPatchKindOf(const xe::ui::IOSPatchEntrySummary& patch) {
  NSString* name = LowerName(patch.name);
  if (patch.fills_screen || Contains(name, @"fill screen") || Contains(name, @"aspect ratio") ||
      Contains(name, @"widescreen") || Contains(name, @"ultrawide")) {
    return XeniaPatchKindScreen;
  }
  // "Show FPS" and "Show Frametime" are counters, not unlocks.
  if (patch.lifts_refresh_cap ||
      (!Contains(name, @"show") && (Contains(name, @"fps") || Contains(name, @"frame rate") ||
                                    Contains(name, @"framerate")))) {
    return XeniaPatchKindFrameRate;
  }
  if (patch.extended_edram || HeightOf(patch) || Contains(name, @"resolution")) {
    return XeniaPatchKindResolution;
  }
  for (NSString* word in @[
         @"blur", @"depth of field", @"bloom", @"msaa", @"fxaa", @"anisotropic", @"lens flare",
         @"shadow", @"light", @"hdr", @"detail", @"reflection", @"shading", @"post-processing",
         @"ambient occlusion", @"edge smoothing", @"grass", @"sharp", @"sun shafts", @"fog",
         @"draw distance", @"view distance", @"lod"
       ]) {
    if (Contains(name, word)) {
      return XeniaPatchKindGraphics;
    }
  }
  return XeniaPatchKindOther;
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

namespace {

// What chips patches give. An uncapped frame rate is NSIntegerMax.
struct ChipGives {
  bool fill = false;
  bool high_resolution = false;
  bool unlocked = false;
  NSInteger rate = 0;

  void Add(const xe::ui::IOSPatchEntrySummary& patch) {
    // A picture larger than the console's, from any patch that is on.
    if (patch.extended_edram || HeightOf(patch) > 720) {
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
  return !_fillsScreen && !_frameRate && !_highResolution;
}

+ (XeniaPatchChips*)chipsForFiles:(const std::vector<xe::ui::IOSPatchFileSummary>&)files {
  XeniaPatchChips* chips = [[[XeniaPatchChips alloc] init] autorelease];
  // Only the patches for this copy's version count, as in the panel. Before the game's first
  // run its version isn't known: a patch for named versions then counts only if every version
  // the file names has an enabled patch that gives the same.
  std::string build;
  const uint64_t module_hash = XeniaPatchFilesVersion(files, &build);
  ChipGives gives;
  for (const auto& file : files) {
    std::set<std::string> file_builds;
    std::map<std::string, ChipGives> by_build;
    for (const auto& patch : file.patches) {
      file_builds.insert(patch.builds.begin(), patch.builds.end());
      if (!patch.is_enabled) {
        continue;
      }
      switch (XeniaPatchMatchVersion(patch, module_hash, build)) {
        case XeniaPatchVersionMatch::kApplies:
          gives.Add(patch);
          break;
        case XeniaPatchVersionMatch::kVersionUnknown:
          for (const std::string& name : patch.builds) {
            by_build[name].Add(patch);
          }
          break;
        case XeniaPatchVersionMatch::kOtherVersion:
          break;
      }
    }
    if (by_build.empty()) {
      continue;
    }
    // What every version gives; a version with nothing on gives nothing.
    ChipGives agreed = by_build[*file_builds.begin()];
    for (const std::string& name : file_builds) {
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
