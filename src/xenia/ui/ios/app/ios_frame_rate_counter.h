/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_FRAME_RATE_COUNTER_H_
#define XENIA_UI_IOS_APP_IOS_FRAME_RATE_COUNTER_H_

#import <UIKit/UIKit.h>

#include <array>

// The frame rate counter over the game (the fps_overlay setting): the rate the
// presenter paints the game at, in a small dark chip in the chosen corner.
//
// It keeps clear of every touch control on screen and of the game's HUD. When
// the picture has black bars (a 16:9 game on a wider or taller screen, with no
// Fill Screen patch), it sits in the bar on the chosen side, centred in it.

NS_ASSUME_NONNULL_BEGIN

// As xe::ui::Presenter::FrameRateOverlayCorner.
typedef NS_ENUM(NSInteger, XeniaFrameRateCorner) {
  XeniaFrameRateCornerTopLeft = 0,
  XeniaFrameRateCornerTopRight = 1,
  XeniaFrameRateCornerBottomLeft = 2,
  XeniaFrameRateCornerBottomRight = 3,
};

// What the counter is placed from, all in the points of the view it is shown
// in (the game's whole screen or window).
struct XeniaFrameRatePlacementInput {
  CGRect bounds = CGRectZero;
  UIEdgeInsets safe = UIEdgeInsetsZero;
  // Where the game's picture is.
  CGRect picture = CGRectZero;
  // Touch controls and anything else to keep clear of.
  NSArray<NSValue*>* _Nullable keep_clear = nil;
  // The game's HUD in the picture's corners (top left, top right, bottom left,
  // bottom right), width and height in parts of the picture's height.
  std::array<std::array<float, 2>, 4> hud = {};
  XeniaFrameRateCorner corner = XeniaFrameRateCornerTopLeft;
};

struct XeniaFrameRatePlacement {
  // CGRectNull when there is no room for it anywhere.
  CGRect frame = CGRectNull;
  // How much smaller than its full size it is drawn, to fit a narrow bar.
  CGFloat scale = 1.0;
  // In a black bar beside the picture, rather than over it.
  BOOL in_bar = NO;
};

// Where the counter goes for a chip of `size` (at full size).
XeniaFrameRatePlacement XeniaFrameRateCounterPlace(CGSize size,
                                                   const XeniaFrameRatePlacementInput& input);

// The touch controls' frames in `host`, for keep_clear: every visible
// XeniaTouchControlShellView under `controls`.
NSArray<NSValue*>* XeniaFrameRateCounterControlFrames(UIView* _Nullable controls, UIView* host);

// The chip itself.
@interface XeniaFrameRateCounterView : UIView
// Shows `frames_per_second` (below 0.5: none yet), green from `target_rate`.
- (void)showRate:(float)frames_per_second targetRate:(float)target_rate;
// Its full size for the text shown.
@property(nonatomic, readonly) CGSize chipSize;
// Dark glass drawn by the presenter under it (over the picture), or a chip of
// its own (in a black bar).
@property(nonatomic) BOOL drawsOwnChip;
@end

// Keeps a XeniaFrameRateCounterView shown, updated and placed over
// `picture_view`, in the view that holds it (on whichever screen), not retained:
// call -stop before it goes.
@interface XeniaFrameRateCounter : NSObject
- (instancetype)initWithPictureView:(UIView*)picture_view;
// Touch controls to keep clear of (not retained).
@property(nonatomic, assign, nullable) UIView* controls;
// Places it again now (after a layout change).
- (void)setNeedsPlacement;
- (void)stop;
@property(nonatomic, readonly) XeniaFrameRateCounterView* view;
@end

NS_ASSUME_NONNULL_END

#endif  // XENIA_UI_IOS_APP_IOS_FRAME_RATE_COUNTER_H_
