/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LAUNCHER_IOS_PATCH_KINDS_H_
#define XENIA_UI_IOS_LAUNCHER_IOS_PATCH_KINDS_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

#include <cstdint>
#include <string>
#include <vector>

#include "xenia/ui/ios/launcher/ios_patch_layout.h"

namespace xe {
namespace ui {
struct IOSPatchEntrySummary;
struct IOSPatchFileSummary;
}  // namespace ui
}  // namespace xe

// What a patch does, for the Mac Library: the cover chips and the panel's patch groups. The patch
// files have no field for it; it comes from the patch's own fields (aspect_auto, refresh_cap,
// edram) and, for files without them, its name (the names the repository's README uses).
typedef NS_ENUM(NSInteger, XeniaPatchKind) {
  XeniaPatchKindScreen,      // Fills the screen's shape.
  XeniaPatchKindFrameRate,   // Unlocks the frame rate.
  XeniaPatchKindResolution,  // Draws a larger picture.
  XeniaPatchKindGraphics,    // Blur, filtering, shadows and other picture choices.
  XeniaPatchKindOther,
};

XeniaPatchKind XeniaPatchKindOf(const xe::ui::IOSPatchEntrySummary& patch);
// The group's title in the panel, and its colour (the chip's), nil for the plain ones.
NSString* XeniaPatchKindTitle(XeniaPatchKind kind);
UIColor* XeniaPatchKindColor(XeniaPatchKind kind);

// Whether a patch is for the game's version, decided as the patcher decides it when the game
// loads (patcher.cc, CheckPatch): a patch that names builds is for those builds only, so it is not
// for a version the file doesn't know, nor for one not known yet (|module_hash| 0: the game hasn't
// run). A patch that names none is for every version, unless the patcher found it doesn't apply.
enum class XeniaPatchVersionMatch { kApplies, kOtherVersion, kVersionUnknown };
XeniaPatchVersionMatch XeniaPatchMatchVersion(const xe::ui::IOSPatchEntrySummary& patch,
                                              uint64_t module_hash, const std::string& build);
// What applies to this copy, for the Patches tab and the cover chips alike: the files' patches in
// the files' order (|entries_out|, the layout's indices), sorted as ios_patch_layout.h says. The
// copy's version is XeniaPatchFilesVersion's; before the game's first run, the versions it can be
// come from its title update being installed or not.
xe::ui::patch_layout::Layout XeniaPatchLayoutForFiles(
    const std::vector<xe::ui::IOSPatchFileSummary>& files, BOOL titleUpdateInstalled,
    std::vector<const xe::ui::IOSPatchEntrySummary*>* entries_out);
// The version the game's patches were last applied to (its module hash, and its name in the
// file's [builds], empty if the file doesn't know it); 0 if the game hasn't run. The one place
// the copy's version comes from (patch_states, written when the game runs).
uint64_t XeniaPatchFilesVersion(const std::vector<xe::ui::IOSPatchFileSummary>& files,
                                std::string* build_out);

// What a game's cover chips show: the patches that are on, by kind. |frameRate| is the highest
// rate a frame-rate patch names ("120"), an empty string when one is on but names none, nil when
// none is on.
@interface XeniaPatchChips : NSObject
@property(nonatomic, assign) BOOL fillsScreen;
@property(nonatomic, copy) NSString* frameRate;
@property(nonatomic, assign) BOOL highResolution;
// The copy's game file doesn't match its signature (its patch check): damaged or modified.
@property(nonatomic, assign) BOOL copyDamaged;
@property(nonatomic, readonly) BOOL empty;
// |titleUpdateInstalled|: whether the game has a title update in storage. Without one, a game
// that hasn't run yet is its disc's version, so the disc builds' patches count.
+ (XeniaPatchChips*)chipsForFiles:(const std::vector<xe::ui::IOSPatchFileSummary>&)files
             titleUpdateInstalled:(BOOL)titleUpdateInstalled;
@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_LAUNCHER_IOS_PATCH_KINDS_H_
