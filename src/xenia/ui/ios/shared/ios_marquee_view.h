/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_SHARED_IOS_MARQUEE_VIEW_H_
#define XENIA_UI_IOS_SHARED_IOS_MARQUEE_VIEW_H_

#import <UIKit/UIKit.h>

// One line of text that slowly scrolls to its end and back, pausing at each end, when it doesn't
// fit; it stands still when it does. With Reduce Motion it wraps onto two lines instead.
@interface XeniaMarqueeView : UIView
- (instancetype)initWithLabel:(UILabel*)label;
@property(nonatomic, readonly) UILabel* label;
@end

#endif  // XENIA_UI_IOS_SHARED_IOS_MARQUEE_VIEW_H_
