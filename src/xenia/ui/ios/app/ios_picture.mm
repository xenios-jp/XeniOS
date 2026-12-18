/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_picture.h"

#import <UIKit/UIKit.h>
#include <mach/mach.h>
#include <os/proc.h>
#include <cstdlib>
#include <vector>

#import "xenia/ui/ios/app/ios_display_page.h"
#if TARGET_OS_MACCATALYST
#include <IOKit/IOKitLib.h>
#endif

namespace {

// A level that needs the 40 MB EDRAM grows the game's graphics memory. On a 6 GB iPhone, where
// an app may use about 4.1 GB, GTA V at such a level was closed by the system at world load
// (2.4.0 reports); on 8 GB and up it ran. So such levels need room for an app of 5 GB.
constexpr uint64_t kEdramLevelMemory = uint64_t(5) << 30;

// A Mac draws High while High's frame (the console's pixels times the level's, widened with the
// screen) is at most this many pixels per GPU core, else Medium. An M1 (8 cores) drops frames in
// Midnight Club at High in full screen (testers; High there is 1.8 million pixels), so it gets
// Medium; an M4 Pro (16) keeps High for it, and Medium for Halo 3, whose High is 4.4x the console.
constexpr double kPixelsPerGpuCore = 220000.0;

int GpuCores() {
  int cores = 0;
#if TARGET_OS_MACCATALYST
  io_service_t gpu =
      IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"));
  if (CFTypeRef value = gpu ? IORegistryEntryCreateCFProperty(gpu, CFSTR("gpu-core-count"),
                                                              kCFAllocatorDefault, 0)
                            : nullptr) {
    CFNumberGetValue(CFNumberRef(value), kCFNumberIntType, &cores);
    CFRelease(value);
  }
  if (gpu) {
    IOObjectRelease(gpu);
  }
#endif
  return cores;
}

// The most memory the system lets the app use (0: no limit, as on a Mac).
// XENIOS_TEST_MEMORY_LIMIT_MB stands in for it in Simulator tests.
uint64_t AppMemoryLimit() {
  if (const char* test = std::getenv("XENIOS_TEST_MEMORY_LIMIT_MB")) {
    return uint64_t(std::atoll(test)) << 20;
  }
  task_vm_info_data_t info = {};
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  task_info(mach_task_self(), TASK_VM_INFO, task_info_t(&info), &count);
  const uint64_t available = os_proc_available_memory();
  return available ? available + info.phys_footprint : 0;
}

bool IsPad() { return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad; }

NSString* ThisDevice() {
  return TARGET_OS_MACCATALYST ? NSLocalizedString(@"this Mac", @"Picture")
         : IsPad()             ? NSLocalizedString(@"this iPad", @"Picture")
                               : NSLocalizedString(@"this iPhone", @"Picture");
}

NSString* Name(int level) {
  return level == 0   ? NSLocalizedString(@"High", @"Picture")
         : level == 1 ? NSLocalizedString(@"Medium", @"Picture")
                      : NSLocalizedString(@"Original", @"Picture");
}

// The device's memory can't hold the level: the system could close the game.
bool TooBig(const XeniaIOSPicture& picture, int level) {
  return level < picture.memory_max && (picture.edram & (1u << level));
}

NSString* Pixels(const XeniaIOSPicture& picture, int level) {
  const float pixels = picture.pixels[level];
  return pixels > 1.05f ? [NSString stringWithFormat:NSLocalizedString(
                                                         @"%.1f× the console's pixels", @"Picture"),
                                                     pixels]
                        : NSLocalizedString(@"Above the console's pixels", @"Picture");
}

NSString* LevelLine(const XeniaIOSPicture& picture, int level) {
  NSString* line =
      level == 2 ? NSLocalizedString(
                       @"Exactly as on the console. The lightest on battery and heat.", @"Picture")
      : level == 1
          ? [NSString
                stringWithFormat:NSLocalizedString(@"%@: sharper, and still light.", @"Picture"),
                                 Pixels(picture, 1)]
          : [NSString stringWithFormat:NSLocalizedString(
                                           @"%@: much sharper. On older devices the frame rate "
                                           @"can drop, and it uses more battery and heat.",
                                           @"Picture: what High gives and costs"),
                                       Pixels(picture, 0)];
  return TooBig(picture, level)
             ? [line
                   stringByAppendingFormat:NSLocalizedString(@" It needs more memory than %@ "
                                                             @"has: the system may close the game.",
                                                             @"Picture"),
                                           ThisDevice()]
             : line;
}

NSString* AutoLine(const XeniaIOSPicture& picture) {
  NSString* why =
      picture.why == 1
          ? NSLocalizedString(@"High would draw more than this Mac's graphics hold at full speed.",
                              @"Picture")
      : picture.why == 2
          ? (TooBig(picture, 1) && TooBig(picture, 0)
                 ? NSLocalizedString(@"Medium and High need more memory than %@ has.", @"Picture")
                 : NSLocalizedString(@"High needs more memory than %@ has.", @"Picture"))
      : picture.automatic == 2
          ? NSLocalizedString(@"Where %@ starts. Pick a level for sharper.", @"Picture")
          : NSLocalizedString(@"What %@ draws at full speed.", @"Picture");
  return [NSString stringWithFormat:NSLocalizedString(@"Auto (%@): %@", @"Picture"),
                                    Name(picture.automatic),
                                    [NSString stringWithFormat:why, ThisDevice()]];
}

}  // namespace

XeniaIOSPictureLimits XeniaIOSPictureLimitsHere(void) {
  const uint64_t memory = AppMemoryLimit();
  // An iPhone starts at the console's own picture, an iPad a step sharper, a Mac at High.
  return {TARGET_OS_MACCATALYST ? 0
          : IsPad()             ? 1
                                : 2,
          memory && memory < kEdramLevelMemory ? 2 : 0, GpuCores() * kPixelsPerGpuCore};
}

NSString* XeniaIOSPictureRowTitle(const XeniaIOSPicture& picture, BOOL fill, BOOL metalfx) {
  NSMutableArray<NSString*>* parts =
      [NSMutableArray arrayWithObject:fill ? NSLocalizedString(@"Fill", @"Picture") : @"16:9"];
  if (picture.levels & 3) {
    [parts addObject:picture.chosen_auto
                         ? [NSString stringWithFormat:NSLocalizedString(@"Auto (%@)", @"Picture"),
                                                      Name(picture.level)]
                         : Name(picture.level)];
  }
  if (metalfx) {
    [parts addObject:@"MetalFX"];
  }
  return [NSString stringWithFormat:NSLocalizedString(@"Picture: %@", @"Picture"),
                                    [parts componentsJoinedByString:@" · "]];
}

NSString* XeniaIOSPictureRowLine(const XeniaIOSPicture& picture) {
  if (!picture.alternative.empty()) {
    return [NSString
        stringWithFormat:NSLocalizedString(@"“%@” sets the size, so Fill is off", @"Picture"),
                         @(picture.alternative.c_str())];
  }
  return picture.level == 2
             ? NSLocalizedString(@"As on the console · lightest", @"Picture")
             : [NSString
                   stringWithFormat:NSLocalizedString(@"%@ · sharper, uses more power", @"Picture"),
                                    Pixels(picture, picture.level)];
}

int XeniaIOSPictureLower(const XeniaIOSPicture& picture) {
  int lower = picture.level + 1;
  while (lower < 2 && !(picture.levels & (1u << lower))) {
    ++lower;
  }
  return lower;
}

NSString* XeniaIOSPictureBanner(const XeniaIOSPicture& picture, XeniaIOSPictureBannerKind kind,
                                BOOL fill) {
  NSString* name = Name(picture.level);
  switch (kind) {
    case XeniaIOSPictureBannerKind::kStart:
      return [NSString
          stringWithFormat:NSLocalizedString(@"%@%@: sharper than the console, uses more power",
                                             @"Picture"),
                           fill ? NSLocalizedString(@"Filling your screen · ", @"Picture") : @"",
                           name];
    case XeniaIOSPictureBannerKind::kChange:
      return [NSString stringWithFormat:NSLocalizedString(@"Picture is now %@ · %@", @"Picture"),
                                        name, XeniaIOSPictureRowLine(picture)];
    case XeniaIOSPictureBannerKind::kSlow:
      return [NSString
          stringWithFormat:NSLocalizedString(@"Running slow at %@ · %@ is smoother. Tap to switch.",
                                             @"Picture"),
                           name, Name(XeniaIOSPictureLower(picture))];
  }
}

NSArray<XeniaIOSDisplayRow*>* XeniaIOSPictureRows(const XeniaIOSPicture& picture, int fill,
                                                  int metalfx, void (^set_fill)(BOOL fill),
                                                  void (^set_quality)(const char* quality),
                                                  void (^set_metalfx)(BOOL on)) {
  NSMutableArray<XeniaIOSDisplayRow*>* rows = [NSMutableArray array];
  auto choice = ^(NSString* title, NSString* symbol, NSArray* options, NSInteger selected,
                  NSString* subtitle, void (^handler)(NSInteger)) {
    XeniaIOSDisplayRow* row = [XeniaIOSDisplayRow choiceWithTitle:title
                                                           symbol:symbol
                                                          options:options
                                                         selected:selected
                                                          handler:handler];
    row.subtitle = subtitle;
    [rows addObject:row];
  };
  if (!picture.alternative.empty()) {
    [rows addObject:[XeniaIOSDisplayRow headingWithTitle:XeniaIOSPictureRowLine(picture)]];
  } else if (fill >= 0) {
    choice(NSLocalizedString(@"Screen", @"Picture"), @"rectangle.ratio.16.to.9",
           @[ NSLocalizedString(@"Fill", @"Picture"), @"16:9" ], fill ? 0 : 1,
           fill ? NSLocalizedString(@"Fills the screen's shape: the world shows more.", @"Picture")
                : NSLocalizedString(@"The console's own 16:9 picture, with bars.", @"Picture"),
           ^(NSInteger index) {
             set_fill(index == 0);
           });
  }
  if ((picture.levels & 3) && picture.alternative.empty()) {
    // Auto, then the game's levels from the console's own up; one too big for memory is marked.
    static const char* const kQuality[] = {"high", "medium", "original"};
    std::vector<int> levels;
    NSMutableArray<NSString*>* titles =
        [NSMutableArray arrayWithObject:NSLocalizedString(@"Auto", @"Picture")];
    NSInteger selected = 0;
    for (int level = 2; level >= 0; --level) {
      if (picture.levels & (1u << level)) {
        levels.push_back(level);
        [titles addObject:TooBig(picture, level) ? [Name(level) stringByAppendingString:@" ⚠︎"]
                                                 : Name(level)];
        selected =
            !picture.chosen_auto && level == picture.level ? NSInteger(levels.size()) : selected;
      }
    }
    NSMutableArray<NSString*>* lines = [NSMutableArray array];
    if (picture.chosen_auto) {
      [lines addObject:AutoLine(picture)];
    }
    [lines addObject:LevelLine(picture, picture.level)];
    if (!picture.live) {
      [lines addObject:NSLocalizedString(@"Changes when the game next starts.", @"Picture")];
    } else if ((picture.edram & (1u << picture.level)) && !picture.extended_edram) {
      [lines addObject:NSLocalizedString(@"Fully sharp from the game's next start.", @"Picture")];
    }
    if (picture.width) {
      [lines addObject:[NSString
                           stringWithFormat:NSLocalizedString(@"Drawing %u × %u now.", @"Picture"),
                                            picture.width, picture.height]];
    }
    choice(NSLocalizedString(@"Quality", @"Picture"), @"sparkles", titles, selected,
           [lines componentsJoinedByString:@"\n"], ^(NSInteger index) {
             set_quality(index ? kQuality[levels[index - 1]] : "auto");
           });
  }
  if (picture.metalfx && metalfx >= 0) {
    choice(
        @"MetalFX", @"arrow.up.left.and.arrow.down.right",
        @[ NSLocalizedString(@"On", @"Picture"), NSLocalizedString(@"Off", @"Picture") ],
        metalfx ? 0 : 1,
        metalfx
            ? NSLocalizedString(@"Sharpens the picture to fit your screen, at little extra cost.",
                                @"Picture: what MetalFX On gives")
            : NSLocalizedString(@"The picture is scaled to your screen as it is.", @"Picture"),
        ^(NSInteger index) {
          set_metalfx(index == 0);
        });
  }
  return rows;
}

bool XeniaIOSPictureSlowWatch::Sample(double frames_per_second, uint64_t gpu_busy_ns,
                                      double seconds) {
  const uint64_t busy = gpu_busy_ns - last_busy_ns;
  const bool first = !last_busy_ns;
  last_busy_ns = gpu_busy_ns;
  if (first || frames_per_second < 1.0) {
    slow_in_row = 0;
    return false;
  }
  held_60 += frames_per_second >= 54.0;
  const double target = held_60 * 3 >= ++windows ? 60.0 : 30.0;
  const double busy_per_frame = busy * 1e-9 / (frames_per_second * seconds);
  slow_in_row =
      frames_per_second < target / 1.1 && busy_per_frame >= 0.9 / target ? slow_in_row + 1 : 0;
  return slow_in_row == 2;
}
