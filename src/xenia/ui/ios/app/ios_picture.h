/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_PICTURE_H_
#define XENIA_UI_IOS_APP_IOS_PICTURE_H_

#ifdef __OBJC__
#import <Foundation/Foundation.h>

#import "xenia/ui/ios/app/windowed_app_context_ios.h"

// A game's Picture setting in plain words: what each choice gives and costs, never how.
// Levels are 0 High, 1 Medium, 2 Original (patcher::PatchPictureSize).
using XeniaIOSPicture = xe::ui::IOSWindowedAppContext::Picture;

// What "auto" draws at on this device (patcher::Patcher::SetPictureLimits).
struct XeniaIOSPictureLimits {
  int automatic, memory_max;
  double high_pixel_budget;
};
XeniaIOSPictureLimits XeniaIOSPictureLimitsHere(void);

// The menu's row: "Picture: Fill · Auto (High)", and a line of what it gives.
NSString* XeniaIOSPictureRowTitle(const XeniaIOSPicture& picture, BOOL fill, BOOL metalfx);
NSString* XeniaIOSPictureRowLine(const XeniaIOSPicture& picture);

// The 2 s banners: the game starts above Original, its level changed once a resize settled, or a
// lower level (XeniaIOSPictureLower) would provably run smoother.
enum class XeniaIOSPictureBannerKind { kStart, kChange, kSlow };
NSString* XeniaIOSPictureBanner(const XeniaIOSPicture& picture, XeniaIOSPictureBannerKind kind,
                                BOOL fill);
int XeniaIOSPictureLower(const XeniaIOSPicture& picture);

// The Picture page: Screen (fill: -1 when the game has no Fill), Quality and MetalFX (metalfx: -1
// when not offered), each with what the choice gives and costs. What is drawn comes from the GPU.
@class XeniaIOSDisplayRow;
NSArray<XeniaIOSDisplayRow*>* XeniaIOSPictureRows(const XeniaIOSPicture& picture, int fill,
                                                  int metalfx, void (^set_fill)(BOOL fill),
                                                  void (^set_quality)(const char* quality),
                                                  void (^set_metalfx)(BOOL on));

// Suggests a lower level only when it would provably help: two 5 s windows in a row where the
// game's frames come slower than its own rate (60 a second, or 30 for a game that held 60 in less
// than a third of the windows) and the GPU is busy at least 90% of that frame time. A game the
// CPU holds back shows nothing.
struct XeniaIOSPictureSlowWatch {
  bool Sample(double frames_per_second, uint64_t gpu_busy_ns, double seconds);
  uint32_t windows = 0, held_60 = 0, slow_in_row = 0;
  uint64_t last_busy_ns = 0;
};

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_APP_IOS_PICTURE_H_
