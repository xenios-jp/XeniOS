/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_frame_rate_counter.h"

#include <algorithm>
#include <cmath>
#include <vector>

#import "xenia/ui/ios/touch/touch_control_shell_view_ios.h"
#import "xenia/ui/ios/touch/touch_controls_overlay_ios.h"
#include "xenia/ui/metal/metal_frame_rate_readout.h"
#include "xenia/ui/metal/metal_touch_glass.h"
#include "xenia/ui/presenter.h"

namespace {

// In points: the letters' room in the chip, and its corners.
constexpr CGFloat kRatePoints = 26.0;
constexpr CGFloat kTimePoints = 11.0;
constexpr CGFloat kChipSides = 12.0;
constexpr CGFloat kChipTop = 8.0;
constexpr CGFloat kChipBetween = 6.0;
constexpr CGFloat kChipBottom = 7.0;
constexpr CGFloat kChipRadius = 12.0;
// How dark the glass under it is, so the text reads on a bright sky too.
constexpr float kChipShade = 0.72f;
// In points: from the safe area and the edges of a bar, and around touch
// controls and the HUD.
constexpr CGFloat kEdgeMargin = 10.0;
constexpr CGFloat kClearMargin = 6.0;
// Smallest it is drawn to fit a narrow black bar.
constexpr CGFloat kSmallestScale = 0.8;
// The number shown is kept for this long: one changing on every frame can't
// be read.
constexpr NSTimeInterval kShownFor = 0.25;
// Green from 60 frames a second.
constexpr float kTargetRate = 60.0f;

UIColor* RateColor(float rate, float target_rate) {
  if (rate + 0.5f >= target_rate) {
    return [UIColor colorWithRed:0.36 green:0.94 blue:0.54 alpha:1.0];
  }
  if (rate + 0.5f >= target_rate * 0.5f) {
    return [UIColor colorWithRed:1.0 green:0.78 blue:0.25 alpha:1.0];
  }
  return [UIColor colorWithRed:1.0 green:0.36 blue:0.33 alpha:1.0];
}

UIColor* LabelColor() { return [UIColor colorWithRed:0.72 green:0.72 blue:0.74 alpha:1.0]; }

bool Clear(CGRect rect, const std::vector<CGRect>& obstacles) {
  for (const CGRect& obstacle : obstacles) {
    if (CGRectIntersectsRect(rect, obstacle)) {
      return false;
    }
  }
  return true;
}

// Inside `bounds` with corners rounded by `radius`, as a phone's screen is.
bool InsideRounded(CGRect rect, CGRect bounds, CGFloat radius) {
  if (!CGRectContainsRect(CGRectInset(bounds, -0.01, -0.01), rect)) {
    return false;
  }
  if (radius <= 0.0) {
    return true;
  }
  const CGFloat xs[2] = {CGRectGetMinX(rect), CGRectGetMaxX(rect)};
  const CGFloat ys[2] = {CGRectGetMinY(rect), CGRectGetMaxY(rect)};
  for (CGFloat x : xs) {
    for (CGFloat y : ys) {
      const CGFloat cx = x < CGRectGetMidX(bounds) ? CGRectGetMinX(bounds) + radius
                                                   : CGRectGetMaxX(bounds) - radius;
      const CGFloat cy = y < CGRectGetMidY(bounds) ? CGRectGetMinY(bounds) + radius
                                                   : CGRectGetMaxY(bounds) - radius;
      const bool in_corner = (x < CGRectGetMidX(bounds) ? x < cx : x > cx) &&
                             (y < CGRectGetMidY(bounds) ? y < cy : y > cy);
      // A few points in from the curve.
      if (in_corner && std::hypot(x - cx, y - cy) > radius - 4.0) {
        return false;
      }
    }
  }
  return true;
}

// The corner radius of the screen or window the counter is shown in.
CGFloat CornerRadius(const XeniaFrameRatePlacementInput& input) {
  const UIEdgeInsets safe = input.safe;
  const CGFloat most = std::max({safe.top, safe.left, safe.bottom, safe.right});
  // A notch or Dynamic Island: a phone with deeply rounded corners.
  if (most >= 40.0) {
    return 56.0;
  }
  return safe.bottom > 0.0 ? 20.0 : 10.0;
}

// Where in `region` a chip of `size` goes, nearest `preferred` (its origin),
// clear of every obstacle and inside the rounded screen. CGRectNull if nowhere.
CGRect Search(CGSize size, CGRect region, CGPoint preferred, bool fixed_x, bool fixed_y,
              const std::vector<CGRect>& obstacles, CGRect bounds, CGFloat radius) {
  const CGFloat min_x = CGRectGetMinX(region), max_x = CGRectGetMaxX(region) - size.width;
  const CGFloat min_y = CGRectGetMinY(region), max_y = CGRectGetMaxY(region) - size.height;
  if (max_x < min_x - 0.01 || max_y < min_y - 0.01) {
    return CGRectNull;
  }
  // Every place the nearest clear spot can be: where it would like to be, the
  // region's edges, against each obstacle's sides, and a coarse grid for the
  // screen's rounded corners.
  auto candidates = [&](bool fixed, CGFloat want, CGFloat lo, CGFloat hi, bool x_axis) {
    std::vector<CGFloat> values;
    auto add = [&](CGFloat v) {
      if (v >= lo - 0.01 && v <= hi + 0.01) {
        values.push_back(std::clamp(v, lo, std::max(lo, hi)));
      }
    };
    add(std::clamp(want, lo, std::max(lo, hi)));
    if (fixed) {
      return values;
    }
    add(lo);
    add(hi);
    for (const CGRect& obstacle : obstacles) {
      if (x_axis) {
        add(CGRectGetMinX(obstacle) - size.width);
        add(CGRectGetMaxX(obstacle));
      } else {
        add(CGRectGetMinY(obstacle) - size.height);
        add(CGRectGetMaxY(obstacle));
      }
    }
    for (CGFloat v = lo; v <= hi; v += 8.0) {
      add(v);
    }
    return values;
  };
  const std::vector<CGFloat> xs = candidates(fixed_x, preferred.x, min_x, max_x, true);
  const std::vector<CGFloat> ys = candidates(fixed_y, preferred.y, min_y, max_y, false);
  CGRect best = CGRectNull;
  CGFloat best_cost = CGFLOAT_MAX;
  for (CGFloat y : ys) {
    for (CGFloat x : xs) {
      const CGFloat cost = std::abs(x - preferred.x) + std::abs(y - preferred.y);
      if (cost >= best_cost) {
        continue;
      }
      const CGRect rect = CGRectMake(x, y, size.width, size.height);
      if (Clear(rect, obstacles) && InsideRounded(rect, bounds, radius)) {
        best = rect;
        best_cost = cost;
      }
    }
  }
  return best;
}

}  // namespace

XeniaFrameRatePlacement XeniaFrameRateCounterPlace(CGSize size,
                                                   const XeniaFrameRatePlacementInput& input) {
  XeniaFrameRatePlacement placement;
  const CGRect bounds = input.bounds;
  const CGRect picture = input.picture;
  if (CGRectIsEmpty(bounds) || size.width <= 0.0 || size.height <= 0.0) {
    return placement;
  }
  const CGRect safe = UIEdgeInsetsInsetRect(bounds, input.safe);
  const bool right = input.corner == XeniaFrameRateCornerTopRight ||
                     input.corner == XeniaFrameRateCornerBottomRight;
  const bool bottom = input.corner == XeniaFrameRateCornerBottomLeft ||
                      input.corner == XeniaFrameRateCornerBottomRight;
  const CGFloat radius = CornerRadius(input);

  // Everything to keep clear of, with room around it.
  std::vector<CGRect> obstacles;
  for (NSValue* value in input.keep_clear) {
    obstacles.push_back(CGRectInset(value.CGRectValue, -kClearMargin, -kClearMargin));
  }
  if (!CGRectIsEmpty(picture)) {
    const CGFloat picture_height = CGRectGetHeight(picture);
    for (size_t i = 0; i < input.hud.size(); ++i) {
      const CGFloat width = input.hud[i][0] * picture_height;
      const CGFloat height = input.hud[i][1] * picture_height;
      if (width > 0.0 && height > 0.0) {
        const CGRect hud = CGRectMake(
            (i & 1) ? CGRectGetMaxX(picture) - width : CGRectGetMinX(picture),
            (i & 2) ? CGRectGetMaxY(picture) - height : CGRectGetMinY(picture), width, height);
        obstacles.push_back(CGRectInset(hud, -kClearMargin, -kClearMargin));
      }
    }
  }
  // A Dynamic Island or notch at the side, sideways: keep off the middle of
  // that side, as the screen's corners still have room.
  const CGFloat island = 80.0;
  if (input.safe.left >= 40.0) {
    obstacles.push_back(CGRectMake(CGRectGetMinX(bounds), CGRectGetMidY(bounds) - island,
                                   input.safe.left, 2.0 * island));
  }
  if (input.safe.right >= 40.0) {
    obstacles.push_back(CGRectMake(CGRectGetMaxX(bounds) - input.safe.right,
                                   CGRectGetMidY(bounds) - island, input.safe.right, 2.0 * island));
  }

  // In a black bar on the chosen side, centred in it, made smaller to fit if
  // need be.
  if (!CGRectIsEmpty(picture)) {
    const CGFloat left_bar = CGRectGetMinX(picture) - CGRectGetMinX(bounds);
    const CGFloat right_bar = CGRectGetMaxX(bounds) - CGRectGetMaxX(picture);
    const CGFloat top_bar = CGRectGetMinY(picture) - CGRectGetMinY(safe);
    const CGFloat bottom_bar = CGRectGetMaxY(safe) - CGRectGetMaxY(picture);
    // Which way the picture is short of the screen (a 16:9 game upright, or
    // sideways on a wider screen); the picture may sit off centre.
    const CGFloat side_bars = std::max<CGFloat>(left_bar, 0.0) + std::max<CGFloat>(right_bar, 0.0);
    const CGFloat end_bars = std::max<CGFloat>(top_bar, 0.0) + std::max<CGFloat>(bottom_bar, 0.0);
    const bool pillarbox = side_bars > 1.0 && side_bars >= end_bars;
    const bool letterbox = end_bars > 1.0 && end_bars > side_bars;
    if (pillarbox) {
      const CGFloat bar = right ? right_bar : left_bar;
      // Smaller as need be, to fit the bar and to clear controls beside it.
      for (CGFloat scale = std::min<CGFloat>(1.0, (bar - 8.0) / size.width);
           scale >= kSmallestScale - 0.001; scale -= 0.05) {
        const CGSize scaled = CGSizeMake(size.width * scale, size.height * scale);
        const CGFloat bar_x = right ? CGRectGetMaxX(picture) : CGRectGetMinX(bounds);
        const CGRect region = CGRectMake(
            bar_x, CGRectGetMinY(safe) + kEdgeMargin, bar,
            std::max<CGFloat>(0.0, CGRectGetHeight(safe) - 2.0 * kEdgeMargin));
        const CGPoint preferred = CGPointMake(
            bar_x + (bar - scaled.width) * 0.5,
            bottom ? CGRectGetMaxY(region) - scaled.height : CGRectGetMinY(region));
        const CGRect at =
            Search(scaled, region, preferred, true, false, obstacles, bounds, radius);
        if (!CGRectIsNull(at)) {
          placement.frame = at;
          placement.scale = scale;
          placement.in_bar = YES;
          return placement;
        }
      }
    } else if (letterbox) {
      const CGFloat bar = bottom ? bottom_bar : top_bar;
      for (CGFloat scale = std::min<CGFloat>(1.0, (bar - 8.0) / size.height);
           scale >= kSmallestScale - 0.001; scale -= 0.05) {
        const CGSize scaled = CGSizeMake(size.width * scale, size.height * scale);
        const CGFloat bar_y = bottom ? CGRectGetMaxY(picture) : CGRectGetMinY(safe);
        const CGRect region =
            CGRectMake(CGRectGetMinX(safe) + kEdgeMargin, bar_y,
                       std::max<CGFloat>(0.0, CGRectGetWidth(safe) - 2.0 * kEdgeMargin), bar);
        // Centred in a thin bar; in a deep one (upright, with the touch
        // controls further down), next to the picture.
        const CGFloat deep = scaled.height + 2.0 * kEdgeMargin;
        const CGFloat y = bar < 2.0 * deep ? bar_y + (bar - scaled.height) * 0.5
                          : bottom        ? bar_y + kEdgeMargin
                                          : bar_y + bar - kEdgeMargin - scaled.height;
        const CGPoint preferred = CGPointMake(
            right ? CGRectGetMaxX(region) - scaled.width : CGRectGetMinX(region), y);
        const CGRect at =
            Search(scaled, region, preferred, false, true, obstacles, bounds, radius);
        if (!CGRectIsNull(at)) {
          placement.frame = at;
          placement.scale = scale;
          placement.in_bar = YES;
          return placement;
        }
      }
    }
  }

  // Otherwise in the chosen corner of the picture within the safe area, or as
  // near it as there is room, along that edge or further in.
  const CGRect region = CGRectInset(safe, kEdgeMargin, kEdgeMargin);
  CGRect corner_of = CGRectIntersection(picture, safe);
  if (CGRectIsNull(corner_of) || CGRectIsEmpty(corner_of)) {
    corner_of = safe;
  }
  corner_of = CGRectInset(corner_of, kEdgeMargin, kEdgeMargin);
  const CGPoint preferred =
      CGPointMake(right ? CGRectGetMaxX(corner_of) - size.width : CGRectGetMinX(corner_of),
                  bottom ? CGRectGetMaxY(corner_of) - size.height : CGRectGetMinY(corner_of));
  placement.frame = Search(size, region, preferred, false, false, obstacles, bounds, radius);
  return placement;
}

NSArray<NSValue*>* XeniaFrameRateCounterControlFrames(UIView* controls, UIView* host) {
  NSMutableArray<NSValue*>* frames = [NSMutableArray array];
  if (!controls || controls.hidden || controls.alpha <= 0.01 || controls.window != host.window) {
    return frames;
  }
  NSMutableArray<UIView*>* pending = [NSMutableArray arrayWithObject:controls];
  while (pending.count) {
    UIView* view = pending.lastObject;
    [pending removeLastObject];
    for (UIView* child in view.subviews) {
      if (child.hidden || child.alpha <= 0.01) {
        continue;
      }
      if ([child isKindOfClass:[XeniaTouchControlShellView class]]) {
        [frames addObject:[NSValue valueWithCGRect:[child convertRect:child.bounds toView:host]]];
      } else {
        [pending addObject:child];
      }
    }
  }
  return frames;
}

@implementation XeniaFrameRateCounterView {
  UIFont* rate_font_;
  UIFont* time_font_;
  UILabel* rate_label_;
  UILabel* time_label_;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.userInteractionEnabled = NO;
    self.accessibilityElementsHidden = YES;
    UIFont* rate = [UIFont monospacedDigitSystemFontOfSize:kRatePoints weight:UIFontWeightHeavy];
    UIFontDescriptor* rounded =
        [rate.fontDescriptor fontDescriptorWithDesign:UIFontDescriptorSystemDesignRounded];
    rate_font_ = rounded ? [UIFont fontWithDescriptor:rounded size:kRatePoints] : rate;
    time_font_ = [UIFont monospacedDigitSystemFontOfSize:kTimePoints weight:UIFontWeightSemibold];
    [rate_font_ retain];
    [time_font_ retain];
    rate_label_ = [[UILabel alloc] init];
    rate_label_.font = rate_font_;
    rate_label_.textAlignment = NSTextAlignmentCenter;
    time_label_ = [[UILabel alloc] init];
    time_label_.font = time_font_;
    time_label_.textAlignment = NSTextAlignmentCenter;
    time_label_.textColor = LabelColor();
    [self addSubview:rate_label_];
    [self addSubview:time_label_];
    self.layer.cornerRadius = kChipRadius;
    self.layer.cornerCurve = kCACornerCurveContinuous;
    [self showRate:0.0f targetRate:kTargetRate];
  }
  return self;
}

- (void)dealloc {
  [rate_font_ release];
  [time_font_ release];
  [rate_label_ release];
  [time_label_ release];
  [super dealloc];
}

- (void)showRate:(float)frames_per_second targetRate:(float)target_rate {
  const bool has_rate = frames_per_second >= 0.5f;
  rate_label_.text = has_rate ? [NSString stringWithFormat:@"%.0f", frames_per_second] : @"–";
  time_label_.text =
      has_rate ? [NSString stringWithFormat:@"%.1f ms", 1000.0f / frames_per_second] : @"–";
  rate_label_.textColor = has_rate ? RateColor(frames_per_second, target_rate) : LabelColor();
  // As wide as two digits at least, so it doesn't change with every number.
  NSDictionary* rate_style = @{NSFontAttributeName : rate_font_};
  const CGFloat width =
      std::ceil(std::max({[@"00" sizeWithAttributes:rate_style].width,
                          [rate_label_.text sizeWithAttributes:rate_style].width,
                          [time_label_.text sizeWithAttributes:@{NSFontAttributeName : time_font_}]
                              .width})) +
      2.0 * kChipSides;
  const CGFloat height = std::ceil(rate_font_.capHeight + time_font_.capHeight + kChipTop +
                                   kChipBetween + kChipBottom);
  _chipSize = CGSizeMake(width, height);
  [self setNeedsLayout];
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGFloat width = self.bounds.size.width;
  const CGFloat rate_baseline = kChipTop + rate_font_.capHeight;
  const CGFloat time_baseline = rate_baseline + kChipBetween + time_font_.capHeight;
  rate_label_.frame = CGRectMake(0.0, rate_baseline - rate_font_.ascender, width,
                                 std::ceil(rate_font_.lineHeight));
  time_label_.frame = CGRectMake(0.0, time_baseline - time_font_.ascender, width,
                                 std::ceil(time_font_.lineHeight));
}

- (void)setDrawsOwnChip:(BOOL)draws_own_chip {
  _drawsOwnChip = draws_own_chip;
  // In a black bar there is no picture to make glass from.
  self.backgroundColor = draws_own_chip ? [UIColor colorWithWhite:0.11 alpha:0.92] : nil;
  self.layer.borderWidth = draws_own_chip ? 0.5 : 0.0;
  self.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.14].CGColor;
}

@end

@implementation XeniaFrameRateCounter {
  UIView* picture_view_;
  NSTimer* timer_;
  BOOL shown_;
}

- (instancetype)initWithPictureView:(UIView*)picture_view {
  if ((self = [super init])) {
    picture_view_ = picture_view;
    _view = [[XeniaFrameRateCounterView alloc] initWithFrame:CGRectZero];
    _view.hidden = YES;
    // Not retaining self: -stop and -dealloc invalidate it.
    __block XeniaFrameRateCounter* block_self = self;
    timer_ = [[NSTimer timerWithTimeInterval:kShownFor
                                     repeats:YES
                                       block:^(NSTimer*) {
                                         [block_self update];
                                       }] retain];
    [[NSRunLoop mainRunLoop] addTimer:timer_ forMode:NSRunLoopCommonModes];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(setNeedsPlacement)
                                                 name:XeniaTouchGlassDidChangeNotification
                                               object:nil];
  }
  return self;
}

- (void)dealloc {
  [self stop];
  [_view release];
  [super dealloc];
}

- (void)stop {
  [timer_ invalidate];
  [timer_ release];
  timer_ = nil;
  picture_view_ = nil;
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [_view removeFromSuperview];
  xe::ui::metal::TouchGlass::Get().SetFrameRatePiece(0.0f, 0.0f, nullptr);
}

- (void)hide {
  if (shown_) {
    shown_ = NO;
    _view.hidden = YES;
    xe::ui::metal::TouchGlass::Get().SetFrameRatePiece(0.0f, 0.0f, nullptr);
  }
}

- (void)update {
  UIView* picture = picture_view_;
  UIView* host = picture.superview;
  float frames_per_second = 0.0f;
  if (!host || !picture || !picture.window || picture.hidden ||
      !xe::ui::Presenter::IsFrameRateOverlayOn() ||
      !xe::ui::metal::FrameRateReadout::Get().Read(frames_per_second, 1.0)) {
    [self hide];
    return;
  }
  [_view showRate:frames_per_second targetRate:kTargetRate];
  shown_ = YES;
  [self place];
}

- (void)setNeedsPlacement {
  if (shown_) {
    [self place];
  }
}

- (void)place {
  UIView* picture = picture_view_;
  UIView* host = picture.superview;
  if (!host || !picture) {
    return;
  }
  if (_view.superview != host) {
    [host insertSubview:_view aboveSubview:picture];
  } else if ([host.subviews indexOfObject:_view] < [host.subviews indexOfObject:picture]) {
    [host insertSubview:_view aboveSubview:picture];
  }
  XeniaFrameRatePlacementInput input;
  input.bounds = host.bounds;
  input.safe = host.safeAreaInsets;
  input.picture = [picture convertRect:picture.bounds toView:host];
  input.keep_clear = XeniaFrameRateCounterControlFrames(self.controls, host);
  input.hud = xe::ui::Presenter::GetFrameRateOverlayHud();
  input.corner = XeniaFrameRateCorner(xe::ui::Presenter::GetFrameRateOverlayCorner());
  const CGSize size = _view.chipSize;
  const XeniaFrameRatePlacement placement = XeniaFrameRateCounterPlace(size, input);
  if (CGRectIsNull(placement.frame)) {
    _view.hidden = YES;
    xe::ui::metal::TouchGlass::Get().SetFrameRatePiece(0.0f, 0.0f, nullptr);
    return;
  }
  _view.transform = CGAffineTransformIdentity;
  _view.bounds = CGRectMake(0.0, 0.0, size.width, size.height);
  _view.center = CGPointMake(CGRectGetMidX(placement.frame), CGRectGetMidY(placement.frame));
  _view.transform = CGAffineTransformMakeScale(placement.scale, placement.scale);
  _view.hidden = NO;
  // Over the picture: dark glass made from it, drawn by the presenter.
  const BOOL over_picture =
      !placement.in_bar && CGRectContainsRect(input.picture, placement.frame);
  _view.drawsOwnChip = !over_picture;
  if (over_picture) {
    const CGRect at = [host convertRect:placement.frame toView:picture];
    const xe::ui::metal::TouchGlassPiece piece = {
        float(at.origin.x), float(at.origin.y), float(at.size.width), float(at.size.height),
        float(kChipRadius * placement.scale), 1.0f, kChipShade};
    xe::ui::metal::TouchGlass::Get().SetFrameRatePiece(float(picture.bounds.size.width),
                                                       float(picture.bounds.size.height), &piece);
  } else {
    xe::ui::metal::TouchGlass::Get().SetFrameRatePiece(0.0f, 0.0f, nullptr);
  }
}

@end
