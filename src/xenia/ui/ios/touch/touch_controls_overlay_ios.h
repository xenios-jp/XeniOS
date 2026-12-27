/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_TOUCH_CONTROLS_OVERLAY_IOS_H_
#define XENIA_UI_TOUCH_CONTROLS_OVERLAY_IOS_H_

namespace xe {
namespace hid {
namespace touch {
class IOSTouchRuntimeModel;
}  // namespace touch
}  // namespace hid
}  // namespace xe

#ifdef __OBJC__

#import <UIKit/UIKit.h>

#import "xenia/ui/ios/touch/touch_layout_library_view_ios.h"

@class XeniaIOSTouchLayoutUICoordinator;

// Posted when the touch controls on screen change: shown, hidden or moved.
extern NSNotificationName const XeniaTouchGlassDidChangeNotification;

@interface XeniaTouchControlsOverlayView : UIView

@property(nonatomic, copy) void (^pauseHandler)(void);
// The view showing the game's picture: the glass drawn into it is placed in its points.
@property(nonatomic, assign) UIView* glassTargetView;
// A control's glass moved, faded or changed (from its shell view).
- (void)touchGlassChanged;
@property(nonatomic, copy) void (^doneEditingHandler)(void);
// Where the game picture is, in this view's coordinates. Upright, the built-in layouts keep
// their controls in the area below it.
@property(nonatomic, assign) CGRect pictureFrame;

- (instancetype)initWithRuntimeModel:(xe::hid::touch::IOSTouchRuntimeModel*)runtime_model
                   layoutCoordinator:(XeniaIOSTouchLayoutUICoordinator*)coordinator
    NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithCoder:(NSCoder*)coder NS_UNAVAILABLE;
- (instancetype)initWithFrame:(CGRect)frame NS_UNAVAILABLE;

- (BOOL)isShowingLayoutLibrary;
- (void)setEditingControlsEnabled:(BOOL)enabled animated:(BOOL)animated;
- (void)refreshLayoutModel;
- (void)setGameplayOverlayVisible:(BOOL)visible animated:(BOOL)animated;
- (void)showLayoutLibraryWithItems:(NSArray<XeniaTouchLayoutLibraryItem*>*)items
              currentLayoutLocalID:(NSString*)currentLayoutLocalID;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_TOUCH_CONTROLS_OVERLAY_IOS_H_
