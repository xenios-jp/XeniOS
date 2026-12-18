/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_marquee_view.h"

#include <cmath>

@implementation XeniaMarqueeView {
  UILabel* _label;
  // The label's trailing edge on this view's: on while the text fits or wraps, off while it
  // scrolls.
  NSLayoutConstraint* _fit;
  CGFloat _distance;
}

- (instancetype)initWithLabel:(UILabel*)label {
  self = [super initWithFrame:CGRectZero];
  if (self) {
    _label = [label retain];
    self.clipsToBounds = YES;
    label.translatesAutoresizingMaskIntoConstraints = NO;
    [self addSubview:label];
    _fit = [[label.trailingAnchor constraintEqualToAnchor:self.trailingAnchor] retain];
    [NSLayoutConstraint activateConstraints:@[
      [label.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
      [label.topAnchor constraintEqualToAnchor:self.topAnchor],
      [label.bottomAnchor constraintEqualToAnchor:self.bottomAnchor], _fit
    ]];
    [[NSNotificationCenter defaultCenter]
        addObserver:self
           selector:@selector(setNeedsLayout)
               name:UIAccessibilityReduceMotionStatusDidChangeNotification
             object:nil];
  }
  return self;
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [_fit release];
  [_label release];
  [super dealloc];
}

- (UILabel*)label {
  return _label;
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const BOOL wrap = UIAccessibilityIsReduceMotionEnabled();
  _label.numberOfLines = wrap ? 2 : 1;
  _label.lineBreakMode = wrap ? NSLineBreakByTruncatingTail : NSLineBreakByClipping;
  const CGFloat width = CGRectGetWidth(self.bounds);
  const CGFloat text = ceil([_label sizeThatFits:CGSizeMake(CGFLOAT_MAX, CGFLOAT_MAX)].width);
  const CGFloat distance = wrap || width <= 0.0 ? 0.0 : text - width;
  if (distance <= 1.0) {
    _fit.active = YES;
    if (_distance != 0.0) {
      _distance = 0.0;
      [_label.layer removeAnimationForKey:@"marquee"];
    }
    return;
  }
  _fit.active = NO;
  if (fabs(distance - _distance) < 0.5 && [_label.layer animationForKey:@"marquee"]) {
    return;
  }
  _distance = distance;
  // As the Library's tile titles: 30 points a second, 1.6 s at each end.
  const CGFloat travel = distance / 30.0;
  const CGFloat hold = 1.6;
  const CGFloat total = 2.0 * (hold + travel);
  CAKeyframeAnimation* marquee =
      [CAKeyframeAnimation animationWithKeyPath:@"transform.translation.x"];
  marquee.values = @[ @0.0, @0.0, @(-distance), @(-distance), @0.0 ];
  marquee.keyTimes =
      @[ @0.0, @(hold / total), @((hold + travel) / total), @((2 * hold + travel) / total), @1.0 ];
  CAMediaTimingFunction* linear =
      [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionLinear];
  CAMediaTimingFunction* ease =
      [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
  marquee.timingFunctions = @[ linear, ease, linear, ease ];
  marquee.duration = total;
  marquee.repeatCount = HUGE_VALF;
  [_label.layer addAnimation:marquee forKey:@"marquee"];
}

@end
