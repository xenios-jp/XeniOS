/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_WINDOW_LAYOUT_H_
#define XENIA_UI_IOS_WINDOW_LAYOUT_H_

#import <UIKit/UIKit.h>

// User-selectable mode for how the aspect-aware presenter surface is fit into
// the device screen. Persisted in NSUserDefaults by the helper functions below.
typedef NS_ENUM(NSInteger, XeniaIOSWindowScalingMode) {
  XeniaIOSWindowScalingModeFit = 0,
  XeniaIOSWindowScalingModeStretch = 1,
  XeniaIOSWindowScalingModeZoom = 2,
};

XeniaIOSWindowScalingMode XeniaIOSCurrentWindowScalingMode(void);
void XeniaIOSSetCurrentWindowScalingMode(XeniaIOSWindowScalingMode mode);

// Whether a game that can fill the screen by itself does so, or shows its own
// 16:9 picture. Kept apart for upright and sideways screens; on unless turned off.
BOOL XeniaIOSScreenFillEnabled(BOOL portrait);
void XeniaIOSSetScreenFillEnabled(BOOL portrait, BOOL enabled);

// Upright, how tall a game that fills the screen by itself is shown: from its 16:9 height (0)
// to the whole screen (1, the default). The game draws at exactly that shape.
CGFloat XeniaIOSUprightFillHeight(void);
void XeniaIOSSetUprightFillHeight(CGFloat height);
// Whether the user has chosen that height; until then the view controller picks one (the
// picture down to the touch controls when they are in use).
BOOL XeniaIOSUprightFillHeightChosen(void);
// The width / height of that picture on an upright screen of `parent` size.
CGFloat XeniaIOSUprightFillAspect(CGSize parent, CGFloat height);
// The height choice for a picture `picture_height` points tall on that screen.
CGFloat XeniaIOSUprightFillHeightForPictureHeight(CGSize parent, CGFloat picture_height);

// Where the upright picture sits: the user's own placement, or the default the view
// controller last set (the top of the screen when the touch controls fit below it).
CGPoint XeniaIOSCurrentPortraitWindowOffset(void);
void XeniaIOSSetDefaultPortraitWindowOffset(CGPoint offset);
void XeniaIOSSetPortraitWindowOffset(CGPoint offset);
void XeniaIOSResetPortraitWindowOffset(void);

CGRect XeniaIOSMetalViewFrameForParent(CGRect parent, CGFloat guest_aspect,
                                       XeniaIOSWindowScalingMode mode, CGPoint portrait_offset);
CGPoint XeniaIOSPortraitWindowOffsetByApplyingDrag(CGPoint current_offset, CGSize slack,
                                                   CGPoint translation);

#endif  // XENIA_UI_IOS_WINDOW_LAYOUT_H_
