/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_window_position_overlay.h"

#import "xenia/ui/ios/app/ios_window_layout.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"

#include <cmath>

@implementation XeniaIOSWindowPositionOverlay {
  UILabel* _hintLabel;
  UIButton* _doneButton;
  UIPanGestureRecognizer* _panGesture;
  UIView* _metalView;
  void (^_completion)(void);
  UIView* _resizeBar;
  CAShapeLayer* _outline;
  BOOL _resizing;
  BOOL _panResizes;
  // After a resize, the outline stays at the new size until the game has redrawn at it.
  CGFloat _pendingHeight;
  CGFloat _resizeStartHeight;
  CGFloat _resizeHeight;
}

// The picture's height runs from its 16:9 height to the whole screen; within this many points
// of either end it snaps there.
static const CGFloat kResizeSnap = 18.0;
// How far above and below the picture's bottom edge a drag grabs the bar.
static const CGFloat kResizeGrabAbove = 48.0;
static const CGFloat kResizeGrabBelow = 28.0;

- (instancetype)initWithFrame:(CGRect)frame {
  if (!(self = [super initWithFrame:frame])) {
    return nil;
  }

  self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  self.backgroundColor = [[UIColor blackColor] colorWithAlphaComponent:0.20];

  _hintLabel = [[UILabel alloc] initWithFrame:CGRectZero];
  _hintLabel.text = NSLocalizedString(@"Drag anywhere to reposition the game.",
                                      @"Hint while repositioning the game window");
  _hintLabel.textColor = [UIColor whiteColor];
  _hintLabel.font = [UIFont systemFontOfSize:13.0 weight:UIFontWeightMedium];
  _hintLabel.backgroundColor = [UIColor clearColor];
  [self addSubview:_hintLabel];

  UIButtonConfiguration* done_config = [UIButtonConfiguration filledButtonConfiguration];
  done_config.title = NSLocalizedString(@"Done", @"Button that finishes repositioning");
  done_config.baseBackgroundColor = [XeniaTheme textPrimary];
  done_config.baseForegroundColor = [XeniaTheme bgPrimary];
  done_config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  _doneButton = [xe_make_custom_button(done_config, nil) retain];
  [_doneButton addTarget:self
                  action:@selector(donePressed:)
        forControlEvents:UIControlEventTouchUpInside];
  [self addSubview:_doneButton];

  _resizeBar = [[UIView alloc] initWithFrame:CGRectZero];
  _resizeBar.backgroundColor = [UIColor whiteColor];
  _resizeBar.layer.cornerRadius = 2.5;
  _resizeBar.layer.shadowColor = [UIColor blackColor].CGColor;
  _resizeBar.layer.shadowOpacity = 0.5;
  _resizeBar.layer.shadowRadius = 3.0;
  _resizeBar.layer.shadowOffset = CGSizeZero;
  _resizeBar.hidden = YES;
  _resizeBar.isAccessibilityElement = NO;
  [self addSubview:_resizeBar];

  _outline = [[CAShapeLayer alloc] init];
  _outline.fillColor = nil;
  _outline.strokeColor = [UIColor whiteColor].CGColor;
  _outline.lineWidth = 2.0;
  _outline.lineDashPattern = @[ @8, @6 ];
  _outline.hidden = YES;
  [self.layer addSublayer:_outline];

  _panGesture = [[UIPanGestureRecognizer alloc] initWithTarget:self
                                                        action:@selector(panRecognized:)];
  [self addGestureRecognizer:_panGesture];

  return self;
}

- (void)dealloc {
  [_resizeHandler release];
  [_resizeBar release];
  [_outline release];
  [_completion release];
  [_panGesture release];
  [_hintLabel release];
  [_doneButton release];
  [super dealloc];
}

- (void)beginInView:(UIView*)view
          metalView:(UIView*)metalView
         completion:(void (^)(void))completion {
  if (self.superview || !view) {
    return;
  }
  _metalView = metalView;
  [_completion release];
  _completion = [completion copy];
  self.frame = view.bounds;
  self.alpha = 1.0;
  [view addSubview:self];
  [self setNeedsLayout];
}

- (void)finishEnd {
  [_panGesture setEnabled:NO];
  [self removeFromSuperview];
  _metalView = nil;
  void (^completion)(void) = [_completion copy];
  [_completion release];
  _completion = nil;
  if (completion) {
    completion();
    [completion release];
  }
}

- (void)endAnimated:(BOOL)animated {
  if (!self.superview) {
    return;
  }

  [self retain];
  if (animated) {
    [UIView animateWithDuration:0.15
        animations:^{
          self.alpha = 0.0;
        }
        completion:^(__unused BOOL finished) {
          [self finishEnd];
          [self release];
        }];
    return;
  }

  [self finishEnd];
  [self release];
}

- (void)layoutSubviews {
  [super layoutSubviews];

  const CGRect bounds = self.bounds;
  const CGFloat top = self.safeAreaInsets.top + 12.0;
  const CGFloat right = bounds.size.width - self.safeAreaInsets.right - 12.0;
  const CGSize done_size = CGSizeMake(96.0, 36.0);
  _doneButton.frame = CGRectMake(right - done_size.width, top, done_size.width, done_size.height);
  _hintLabel.frame =
      CGRectMake(self.safeAreaInsets.left + 16.0, top + 4.0,
                 right - done_size.width - self.safeAreaInsets.left - 32.0, 28.0);
  _hintLabel.text =
      _allowsResize
          ? NSLocalizedString(@"Drag to move. Drag the bar to resize.",
                              @"Hint while repositioning or resizing the upright game picture")
          : NSLocalizedString(@"Drag anywhere to reposition the game.",
                              @"Hint while repositioning the game window");
  _hintLabel.adjustsFontSizeToFitWidth = YES;
  _hintLabel.minimumScaleFactor = 0.7;
  [self layoutResizeChrome];
}

- (CGRect)pictureFrame {
  return _metalView ? [self convertRect:_metalView.bounds fromView:_metalView] : CGRectZero;
}

- (CGFloat)leastPictureHeight {
  return self.bounds.size.width * 9.0 / 16.0;
}

// The picture as it will be at `height`: same top, unless that runs past the bottom of the
// screen; then it rises, to the whole screen at the most.
- (CGRect)pictureFrameForHeight:(CGFloat)height {
  CGRect picture = [self pictureFrame];
  picture.size.height = height;
  picture.origin.y = MAX(MIN(picture.origin.y, CGRectGetMaxY(self.bounds) - height), 0.0);
  return picture;
}

- (void)layoutResizeChrome {
  if (_pendingHeight > 0.0 && std::abs([self pictureFrame].size.height - _pendingHeight) < 2.0) {
    _pendingHeight = 0.0;
  }
  const CGFloat shown_height = _resizing ? _resizeHeight : _pendingHeight;
  const CGRect picture =
      shown_height > 0.0 ? [self pictureFrameForHeight:shown_height] : [self pictureFrame];
  const BOOL show = _allowsResize && !CGRectIsEmpty(picture);
  _resizeBar.hidden = !show;
  _outline.hidden = !show;
  if (!show) {
    return;
  }
  // The bar sits just inside the picture's bottom edge (clear of the home indicator when the
  // picture reaches the bottom of the screen).
  const CGFloat bottom =
      MIN(CGRectGetMaxY(picture), CGRectGetMaxY(self.bounds) - self.safeAreaInsets.bottom);
  _resizeBar.frame = CGRectMake(CGRectGetMidX(picture) - 28.0, bottom - 14.0, 56.0, 5.0);
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _outline.frame = self.bounds;
  UIBezierPath* path = [UIBezierPath bezierPathWithRect:CGRectInset(picture, 1.0, 1.0)];
  _outline.path = path.CGPath;
  _outline.opacity = shown_height > 0.0 ? 1.0 : 0.45;
  [CATransaction commit];
}

- (void)setAllowsResize:(BOOL)allowsResize {
  _allowsResize = allowsResize;
  [self setNeedsLayout];
}

- (BOOL)pointGrabsResizeBar:(CGPoint)point {
  if (!_allowsResize) {
    return NO;
  }
  const CGRect picture = [self pictureFrame];
  const CGFloat bottom =
      MIN(CGRectGetMaxY(picture), CGRectGetMaxY(self.bounds) - self.safeAreaInsets.bottom);
  return point.y >= bottom - kResizeGrabAbove && point.y <= bottom + kResizeGrabBelow &&
         point.x >= CGRectGetMinX(picture) && point.x <= CGRectGetMaxX(picture);
}

- (void)resizeRecognized:(UIPanGestureRecognizer*)pan {
  const CGFloat least = [self leastPictureHeight];
  const CGFloat most = MAX(self.bounds.size.height, least);
  switch (pan.state) {
    case UIGestureRecognizerStateBegan:
      _resizing = YES;
      _resizeStartHeight = [self pictureFrame].size.height;
      _resizeHeight = _resizeStartHeight;
      break;
    case UIGestureRecognizerStateChanged: {
      CGFloat height = _resizeStartHeight + [pan translationInView:self].y;
      height = MIN(MAX(height, least), most);
      if (height - least < kResizeSnap) {
        height = least;
      } else if (most - height < kResizeSnap) {
        height = most;
      }
      if (height != _resizeHeight && (height == least || height == most)) {
        UISelectionFeedbackGenerator* feedback = [[UISelectionFeedbackGenerator alloc] init];
        [feedback selectionChanged];
        [feedback release];
      }
      _resizeHeight = height;
      break;
    }
    case UIGestureRecognizerStateEnded: {
      _resizing = NO;
      const CGFloat height = _resizeHeight;
      if (_resizeHandler && std::abs(height - _resizeStartHeight) >= 1.0) {
        _pendingHeight = height;
        // The game takes a few frames to redraw at the new shape; never hold the outline
        // longer than this if it does not.
        __unsafe_unretained XeniaIOSWindowPositionOverlay* unsafe_self = self;
        [self retain];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.5 * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
                         if (unsafe_self->_pendingHeight == height) {
                           unsafe_self->_pendingHeight = 0.0;
                           [unsafe_self layoutResizeChrome];
                         }
                         [unsafe_self release];
                       });
        _resizeHandler(height);
      }
      break;
    }
    default:
      _resizing = NO;
      break;
  }
  [self layoutResizeChrome];
}

- (void)donePressed:(UIButton*)__unused sender {
  [self endAnimated:NO];
}

- (void)panRecognized:(UIPanGestureRecognizer*)pan {
  if (!_metalView || !_metalView.superview) {
    return;
  }
  if (pan.state == UIGestureRecognizerStateBegan) {
    // Where the drag starts decides it: on the bar it resizes, anywhere else it moves.
    const CGPoint location = [pan locationInView:self];
    const CGPoint moved = [pan translationInView:self];
    _panResizes =
        [self pointGrabsResizeBar:CGPointMake(location.x - moved.x, location.y - moved.y)];
  }
  if (_panResizes) {
    [self resizeRecognized:pan];
    return;
  }

  const CGRect parent = self.bounds;
  const CGRect frame = _metalView.frame;
  const CGFloat slack_x = MAX(parent.size.width - frame.size.width, 0.0);
  const CGFloat slack_y = MAX(parent.size.height - frame.size.height, 0.0);
  if (slack_x <= 0.0 && slack_y <= 0.0) {
    return;
  }

  CGPoint translation = [pan translationInView:self];
  [pan setTranslation:CGPointZero inView:self];
  XeniaIOSSetPortraitWindowOffset(XeniaIOSPortraitWindowOffsetByApplyingDrag(
      XeniaIOSCurrentPortraitWindowOffset(), CGSizeMake(slack_x, slack_y), translation));
  UIView* host_view = self.superview;
  [host_view setNeedsLayout];
  [host_view layoutIfNeeded];
  [self layoutResizeChrome];
}

@end
