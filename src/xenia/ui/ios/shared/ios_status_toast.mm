/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_status_toast.h"

#import "xenia/ui/ios/shared/ios_host_warning.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"

#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

namespace {

UIColor* AccentForStyle(XeniaIOSStatusToastStyle style) {
  switch (style) {
    case XeniaIOSStatusToastStyleSuccess:
      return [XeniaTheme accent];
    case XeniaIOSStatusToastStyleWarning:
      return [XeniaTheme statusWarning];
    case XeniaIOSStatusToastStyleError:
      return [XeniaTheme statusError];
    case XeniaIOSStatusToastStyleInfo:
    default:
      return [XeniaTheme textSecondary];
  }
}

NSString* SymbolForStyle(XeniaIOSStatusToastStyle style) {
  switch (style) {
    case XeniaIOSStatusToastStyleSuccess:
      return @"checkmark.circle.fill";
    case XeniaIOSStatusToastStyleWarning:
      return @"exclamationmark.triangle.fill";
    case XeniaIOSStatusToastStyleError:
      return @"xmark.octagon.fill";
    case XeniaIOSStatusToastStyleInfo:
    default:
      return @"info.circle.fill";
  }
}

}  // namespace

@implementation XeniaIOSStatusToastPresenter {
  UIView* toast_;
  UILabel* label_;
  NSTimer* timer_;
  void (^tap_)(void);
}

- (void)dealloc {
  [self dismiss];
  [super dealloc];
}

- (void)dismiss {
  [tap_ release];
  tap_ = nil;
  [timer_ invalidate];
  [timer_ release];
  timer_ = nil;
  [toast_.layer removeAllAnimations];
  [toast_ removeFromSuperview];
  [toast_ release];
  toast_ = nil;
  label_ = nil;
}

- (void)dismissGesture:(UIGestureRecognizer*)recognizer {
  void (^tap)(void) = [recognizer isKindOfClass:[UITapGestureRecognizer class]]
                          ? [[tap_ retain] autorelease]
                          : (void (^)(void))nil;
  [self dismiss];
  if (tap) {
    tap();
  }
}

- (void)timerFired:(NSTimer*)timer {
  if (timer != timer_) {
    return;
  }
  [timer_ release];
  timer_ = nil;
  UIView* toast = [toast_ retain];
  [UIView animateWithDuration:UIAccessibilityIsReduceMotionEnabled() ? 0.12 : 0.24
      delay:0
      options:UIViewAnimationOptionCurveEaseIn | UIViewAnimationOptionAllowUserInteraction
      animations:^{
        toast.alpha = 0.0;
        toast.transform = UIAccessibilityIsReduceMotionEnabled()
                              ? CGAffineTransformIdentity
                              : CGAffineTransformMakeTranslation(0.0, -10.0);
      }
      completion:^(__unused BOOL finished) {
        if (toast == self->toast_) {
          [self dismiss];
        }
        [toast release];
      }];
}

- (void)presentMessage:(NSString*)message
                 style:(XeniaIOSStatusToastStyle)style
                inView:(UIView*)view {
  [self presentMessage:message style:style inView:view duration:3.4];
}

- (void)presentMessage:(NSString*)message
                 style:(XeniaIOSStatusToastStyle)style
                inView:(UIView*)view
              duration:(NSTimeInterval)duration {
  [self presentMessage:message style:style inView:view duration:duration tap:nil];
}

- (void)presentMessage:(NSString*)message
                 style:(XeniaIOSStatusToastStyle)style
                inView:(UIView*)view
              duration:(NSTimeInterval)duration
                   tap:(void (^)(void))action {
  if (!view || message.length == 0) {
    return;
  }
  [self dismiss];
  tap_ = [action copy];

  UIView* toast = [[[UIView alloc] init] autorelease];
  toast.translatesAutoresizingMaskIntoConstraints = NO;
  // Tap or swipe up dismisses early; a tap also does the banner's one action, if it has one.
  toast.userInteractionEnabled = YES;
  UITapGestureRecognizer* tap =
      [[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(dismissGesture:)]
          autorelease];
  [toast addGestureRecognizer:tap];
  UISwipeGestureRecognizer* swipe =
      [[[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(dismissGesture:)]
          autorelease];
  swipe.direction = UISwipeGestureRecognizerDirectionUp;
  [toast addGestureRecognizer:swipe];
  // Glass on iOS 26+, SystemMaterial on iOS 18-25. The card chrome sets
  // backgroundColor=clear, cornerRadius=XeniaRadiusLg, the hairline border,
  // and inserts the visual-effect backdrop at index 0 — content subviews
  // (icon + label row) stack above it.
  xe_apply_glass_card_chrome(toast, NO);
  xe_apply_shadow_token(toast, XeniaShadowElevationMedium);
  toast.alpha = 0.0;
  toast.transform = UIAccessibilityIsReduceMotionEnabled()
                        ? CGAffineTransformIdentity
                        : CGAffineTransformMakeTranslation(0, -12.0);

  UIImageView* icon = [[[UIImageView alloc]
      initWithImage:[UIImage systemImageNamed:SymbolForStyle(style)]] autorelease];
  icon.translatesAutoresizingMaskIntoConstraints = NO;
  icon.tintColor = AccentForStyle(style);

  UILabel* label = [[[UILabel alloc] init] autorelease];
  label.translatesAutoresizingMaskIntoConstraints = NO;
  label.text = message;
  label.textColor = [XeniaTheme textPrimary];
  label.numberOfLines = 2;
  xe_apply_label_font(label, UIFontTextStyleFootnote, 13.0, UIFontWeightSemibold);
  label_ = label;

  UIStackView* row = [[[UIStackView alloc] initWithArrangedSubviews:@[ icon, label ]] autorelease];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  row.axis = UILayoutConstraintAxisHorizontal;
  row.alignment = UIStackViewAlignmentCenter;
  // A Mac's toast is a notice under the toolbar at the Mac's sizes.
  const BOOL mac = xe_host_is_mac();
  row.spacing = mac ? 8.0 : 10.0;
  row.layoutMargins = mac ? UIEdgeInsetsMake(8, 10, 8, 12) : UIEdgeInsetsMake(10, 12, 10, 14);
  row.layoutMarginsRelativeArrangement = YES;
  [toast addSubview:row];
  [view addSubview:toast];

  UILayoutGuide* safe = view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    // Below the library's title row (its gear and profile buttons), not over it. A Mac's library
    // has a toolbar instead, above the safe area: the toast sits just under it.
    [toast.topAnchor constraintEqualToAnchor:safe.topAnchor constant:mac ? 12 : 62],
    [toast.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
    [toast.widthAnchor constraintLessThanOrEqualToAnchor:safe.widthAnchor
                                                constant:mac ? -2 * kXEMacContentInset : -32],
    [toast.widthAnchor constraintGreaterThanOrEqualToConstant:mac ? 200 : 220],
    [row.topAnchor constraintEqualToAnchor:toast.topAnchor],
    [row.leadingAnchor constraintEqualToAnchor:toast.leadingAnchor],
    [row.trailingAnchor constraintEqualToAnchor:toast.trailingAnchor],
    [row.bottomAnchor constraintEqualToAnchor:toast.bottomAnchor],
    [icon.widthAnchor constraintEqualToConstant:mac ? 16 : 20],
    [icon.heightAnchor constraintEqualToConstant:mac ? 16 : 20],
  ]];

  XEApplyAccessibility(toast, message, nil, nil, UIAccessibilityTraitStaticText);
  UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, message);

  toast_ = [toast retain];
  switch (style) {
    case XeniaIOSStatusToastStyleSuccess:
    case XeniaIOSStatusToastStyleWarning:
    case XeniaIOSStatusToastStyleError: {
      UINotificationFeedbackGenerator* feedback =
          [[[UINotificationFeedbackGenerator alloc] init] autorelease];
      [feedback notificationOccurred:style == XeniaIOSStatusToastStyleError
                                         ? UINotificationFeedbackTypeError
                                     : style == XeniaIOSStatusToastStyleSuccess
                                         ? UINotificationFeedbackTypeSuccess
                                         : UINotificationFeedbackTypeWarning];
      break;
    }
    case XeniaIOSStatusToastStyleInfo:
    default:
      break;  // Info is silent.
  }
  [UIView animateWithDuration:UIAccessibilityIsReduceMotionEnabled() ? 0.12 : 0.22
                   animations:^{
                     toast.alpha = 1.0;
                     toast.transform = CGAffineTransformIdentity;
                   }];
  if (duration > 0.0) {
    timer_ = [[NSTimer scheduledTimerWithTimeInterval:duration
                                               target:self
                                             selector:@selector(timerFired:)
                                             userInfo:nil
                                              repeats:NO] retain];
  }
}

- (void)updateMessage:(NSString*)message {
  if (!toast_ || !label_ || message.length == 0) {
    return;
  }
  label_.text = message;
  XEApplyAccessibility(toast_, message, nil, nil, UIAccessibilityTraitStaticText);
}

@end

void xe_ios_show_host_warning(const std::string& message) {
  NSString* text = [NSString stringWithUTF8String:message.c_str()];
  if (!text.length) {
    return;
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    UIWindow* window = nil;
    for (UIScene* scene in [UIApplication sharedApplication].connectedScenes) {
      if (![scene isKindOfClass:[UIWindowScene class]]) {
        continue;
      }
      for (UIWindow* candidate in static_cast<UIWindowScene*>(scene).windows) {
        if (candidate.isKeyWindow) {
          window = candidate;
          break;
        }
      }
      if (window) {
        break;
      }
    }
    if (!window) {
      return;
    }
    static XeniaIOSStatusToastPresenter* presenter = [[XeniaIOSStatusToastPresenter alloc] init];
    [presenter presentMessage:text
                        style:XeniaIOSStatusToastStyleWarning
                       inView:window.rootViewController.view ?: window];
  });
}
