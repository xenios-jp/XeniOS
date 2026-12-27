/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_view_helpers.h"

#import <objc/runtime.h>

#include <cmath>

#include "xenia/app/game_title_db.h"

#import "xenia/ui/ios/shared/ios_art_wash.h"
#import "xenia/ui/ios/shared/ios_glass_card.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_mac_form.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"

UIDocumentPickerViewController* XENewImportPicker(UIViewController* presenter,
                                                  NSArray<UTType*>* types) {
  // Keep the exception boundary around the system initializer alone. Do not
  // enter import mode if UIKit cannot create the picker.
  UIDocumentPickerViewController* picker = nil;
  @try {
    picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types];
  } @catch (__unused NSException* exception) {
    picker = nil;
  }
  if (!picker) {
    XEPresentOKAlert(
        presenter, NSLocalizedString(@"Could Not Open Files", @"File picker error"),
        NSLocalizedString(@"Try opening Files, then try again.", @"File picker error"));
  }
  return picker;
}

NSString* ToNSString(const std::string& value) {
  return [NSString stringWithUTF8String:value.c_str()];
}

NSString* XEFormatByteCount(uint64_t bytes) {
  if (!bytes) {
    return NSLocalizedString(@"None", @"Size of something with nothing in it (not \"Zero KB\")");
  }
  return [NSByteCountFormatter stringFromByteCount:static_cast<long long>(bytes)
                                        countStyle:NSByteCountFormatterCountStyleFile];
}

NSString* XEFormatTitleIDHexUpper(uint32_t title_id) {
  return [NSString stringWithFormat:@"%08X", title_id];
}

NSString* XEFormatTitleIDHexLower(uint32_t title_id) {
  return [NSString stringWithFormat:@"%08x", title_id];
}

NSString* xe_ios_public_game_name(uint32_t title_id) {
  const xe::app::GameTitleInfo* info = title_id ? xe::app::GetGameTitleInfo(title_id) : nullptr;
  return info && !info->name.empty() ? ToNSString(info->name) : nil;
}

UIColor* XEColorFromHexRGB(uint32_t rgb) {
  return [UIColor colorWithRed:((rgb >> 16) & 0xFF) / 255.0
                         green:((rgb >> 8) & 0xFF) / 255.0
                          blue:(rgb & 0xFF) / 255.0
                         alpha:1.0];
}

void XEApplyAccessibility(UIView* view, NSString* label, NSString* value, NSString* hint,
                          UIAccessibilityTraits traits) {
  if (!view) {
    return;
  }
  view.isAccessibilityElement =
      label.length > 0 || value.length > 0 || hint.length > 0 || traits != UIAccessibilityTraitNone;
  view.accessibilityLabel = label;
  view.accessibilityValue = value;
  view.accessibilityHint = hint;
  if (traits != UIAccessibilityTraitNone) {
    view.accessibilityTraits = traits;
  }
}

@interface UIViewController (XESheetKeys)
- (void)xe_closeSheetCommand:(UIKeyCommand*)command;
@end

namespace {

// A Mac sheet sits inside its window: no wider or taller than the window leaves room for, so it
// never runs past the bottom edge of a small window.
CGSize XEFitSheetToWindow(CGSize preferred, CGSize window) {
  return CGSizeMake(MIN(preferred.width, MAX(window.width - 48.0, 320.0)),
                    MIN(preferred.height, MAX(window.height - 48.0, 320.0)));
}

// On a Mac a sheet is its own window, and Esc or ⌘W closes it. Both go the way a swipe down
// closes a sheet on iPad, through the presentation's delegate, so its owner tidies up the same.
void XEAddMacSheetKeys(UIViewController* view_controller) {
  if (!xe_host_is_mac()) {
    return;
  }
  for (NSString* input : @[ UIKeyInputEscape, @"w" ]) {
    UIKeyCommand* command =
        [UIKeyCommand keyCommandWithInput:input
                            modifierFlags:input == UIKeyInputEscape ? 0 : UIKeyModifierCommand
                                   action:@selector(xe_closeSheetCommand:)];
    command.wantsPriorityOverSystemBehavior = YES;
    [view_controller addKeyCommand:command];
  }
}

// The close item of the page showing in |presented|: the top page of a navigation controller,
// and for a split view (Settings) the detail column's, else the sidebar's.
UIBarButtonItem* XEVisibleSheetCloseItem(UIViewController* presented) {
  if ([presented isKindOfClass:[UISplitViewController class]]) {
    UISplitViewController* split = (UISplitViewController*)presented;
    return XEVisibleSheetCloseItem(
               [split viewControllerForColumn:UISplitViewControllerColumnSecondary])
               ?: XEVisibleSheetCloseItem(
                      [split viewControllerForColumn:UISplitViewControllerColumnPrimary]);
  }
  if ([presented isKindOfClass:[UINavigationController class]]) {
    UINavigationController* navigation = (UINavigationController*)presented;
    // A pushed page gets the root's item when it appears.
    return XESheetCloseItem(navigation.topViewController)
               ?: XESheetCloseItem(navigation.viewControllers.firstObject);
  }
  return presented ? XESheetCloseItem(presented) : nil;
}

}  // namespace

@implementation UIViewController (XESheetKeys)

- (void)xe_popSheetPage:(id)__unused sender {
  [self.navigationController popViewControllerAnimated:YES];
}

// Return on a Mac form: its default button, while it can be pressed.
- (void)xe_formCommitCommand:(UIKeyCommand*)__unused command {
  // In a text view Return starts a new line, as it would without the command.
  NSMutableArray<UIView*>* views = [NSMutableArray arrayWithObject:self.view];
  while (views.count) {
    UIView* view = views.lastObject;
    [views removeLastObject];
    if ([view isKindOfClass:[UITextView class]] && view.isFirstResponder) {
      [(UITextView*)view insertText:@"\n"];
      return;
    }
    [views addObjectsFromArray:view.subviews];
  }
  UIButton* button = XEFormCommitButton(self);
  [button sendActionsForControlEvents:UIControlEventTouchUpInside];
}

- (void)xe_closeSheetCommand:(UIKeyCommand*)__unused command {
  // A sheet that can't be swiped away (Settings) closes through its page's own Done, which saves
  // what it has to first.
  UIViewController* presented = self;
  while (presented.parentViewController) {
    presented = presented.parentViewController;
  }
  if (presented.modalInPresentation || self.modalInPresentation) {
    UIBarButtonItem* close = XEVisibleSheetCloseItem(presented);
    if (close.enabled && close.target && close.action) {
      [[UIApplication sharedApplication] sendAction:close.action
                                                 to:close.target
                                               from:close
                                           forEvent:nil];
    }
    return;
  }
  UIPresentationController* presentation = self.presentationController;
  id<UIAdaptivePresentationControllerDelegate> delegate = presentation.delegate;
  if ([delegate respondsToSelector:@selector(presentationControllerShouldDismiss:)] &&
      ![delegate presentationControllerShouldDismiss:presentation]) {
    return;
  }
  if ([delegate respondsToSelector:@selector(presentationControllerWillDismiss:)]) {
    [delegate presentationControllerWillDismiss:presentation];
  }
  [self dismissViewControllerAnimated:YES
                           completion:^{
                             if ([delegate respondsToSelector:@selector
                                           (presentationControllerDidDismiss:)]) {
                               [delegate presentationControllerDidDismiss:presentation];
                             }
                           }];
}

@end

void XEConfigureTaskSheet(UINavigationController* navigation_controller, UIView* host_view,
                          CGSize preferred_size, BOOL prevent_interactive_dismissal) {
  if (!navigation_controller) {
    return;
  }
  // Pages open with a large title on the leading edge, which folds into the bar on scroll.
  navigation_controller.navigationBar.prefersLargeTitles = YES;
  const CGSize bounds_size = host_view ? host_view.bounds.size : UIScreen.mainScreen.bounds.size;
  const BOOL phone = UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPhone;
  navigation_controller.preferredContentSize =
      xe_host_is_mac() ? XEFitSheetToWindow(preferred_size, bounds_size) : preferred_size;
  navigation_controller.modalInPresentation = prevent_interactive_dismissal;

  const BOOL landscape_presentation = bounds_size.width > bounds_size.height;
  // A Mac form sheet takes the window's full height; a page sheet keeps the size asked for.
  navigation_controller.modalPresentationStyle =
      phone || xe_host_is_mac() ? UIModalPresentationPageSheet : UIModalPresentationFormSheet;
  UISheetPresentationController* sheet = navigation_controller.sheetPresentationController;
  sheet.detents =
      landscape_presentation ? @[ [UISheetPresentationControllerDetent largeDetent] ] : @[
        [UISheetPresentationControllerDetent mediumDetent],
        [UISheetPresentationControllerDetent largeDetent]
      ];
  sheet.prefersGrabberVisible = YES;
  sheet.prefersScrollingExpandsWhenScrolledToEdge = YES;
  if (phone) {
    sheet.prefersEdgeAttachedInCompactHeight = YES;
    sheet.widthFollowsPreferredContentSizeWhenEdgeAttached = YES;
  }
  XEAddMacSheetKeys(navigation_controller);
}

void XEConfigureDestinationPresentation(UIViewController* view_controller, UIView* host_view,
                                        CGSize preferred_size, BOOL prevent_interactive_dismissal) {
  if (!view_controller) {
    return;
  }

  const CGSize bounds_size = host_view ? host_view.bounds.size : UIScreen.mainScreen.bounds.size;
  const UITraitCollection* traits =
      host_view ? host_view.traitCollection : UIScreen.mainScreen.traitCollection;
  const BOOL compact_width = traits.horizontalSizeClass == UIUserInterfaceSizeClassCompact;
  const BOOL fullscreen = UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPhone || compact_width;

  CGSize content_size = preferred_size;
  if (CGSizeEqualToSize(content_size, CGSizeZero)) {
    content_size = bounds_size;
  }
  if (xe_host_is_mac()) {
    // A Mac sheet keeps the height asked for, so a short page doesn't open window-tall.
    content_size = XEFitSheetToWindow(content_size, bounds_size);
  } else if (!fullscreen && bounds_size.height > 0.0) {
    content_size.height = MAX(content_size.height, bounds_size.height - 24.0);
  }

  if ([view_controller isKindOfClass:[UINavigationController class]]) {
    UINavigationController* navigation_controller = (UINavigationController*)view_controller;
    // Pages open with a large title on the leading edge, which folds into the bar on scroll.
    navigation_controller.navigationBar.prefersLargeTitles = YES;
  }
  view_controller.preferredContentSize = content_size;
  view_controller.modalInPresentation = prevent_interactive_dismissal;
  view_controller.modalPresentationStyle =
      fullscreen ? UIModalPresentationFullScreen : UIModalPresentationPageSheet;
  XEAddMacSheetKeys(view_controller);

  UISheetPresentationController* sheet = view_controller.sheetPresentationController;
  if (sheet) {
    sheet.detents = @[ [UISheetPresentationControllerDetent largeDetent] ];
    sheet.selectedDetentIdentifier = UISheetPresentationControllerDetentIdentifierLarge;
    sheet.prefersGrabberVisible = NO;
    sheet.prefersScrollingExpandsWhenScrolledToEdge = YES;
    sheet.prefersEdgeAttachedInCompactHeight = NO;
    sheet.widthFollowsPreferredContentSizeWhenEdgeAttached = NO;
  }
}

@implementation XeniaTraitObserverView

- (instancetype)initWithFrame:(CGRect)frame {
  if (!(self = [super initWithFrame:frame])) {
    return nil;
  }
  self.userInteractionEnabled = NO;
  self.hidden = YES;
  return self;
}

- (void)dealloc {
  [_onTraitChange release];
  [super dealloc];
}

- (void)traitCollectionDidChange:(UITraitCollection*)previousTraitCollection {
  [super traitCollectionDidChange:previousTraitCollection];
  if (self.onTraitChange &&
      [self.traitCollection
          hasDifferentColorAppearanceComparedToTraitCollection:previousTraitCollection]) {
    self.onTraitChange(previousTraitCollection);
  }
}

@end

namespace {

// Returns the floating-window border CGColor for the given trait collection.
// 10% white in dark mode, 10% black in light mode.
inline UIColor* xe_floating_window_border_color() {
  return [UIColor colorWithDynamicProvider:^UIColor*(UITraitCollection* traits) {
    return (traits.userInterfaceStyle == UIUserInterfaceStyleLight)
               ? [UIColor colorWithWhite:0.0 alpha:0.10]
               : [UIColor colorWithWhite:1.0 alpha:0.10];
  }];
}

// Inserts a UIVisualEffectView wrapping `effect` at index 0 of `host`, sized
// to fill, with the same corner radius as the host's layer. Returns the
// inserted view (autoreleased) for callers that need to reference it.
UIVisualEffectView* xe_install_chrome_backdrop(UIView* host, UIVisualEffect* effect) {
  UIVisualEffectView* backdrop = [[UIVisualEffectView alloc] initWithEffect:effect];
  backdrop.frame = host.bounds;
  backdrop.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  backdrop.layer.cornerRadius = host.layer.cornerRadius;
  backdrop.layer.masksToBounds = YES;
  backdrop.userInteractionEnabled = NO;
  [host insertSubview:backdrop atIndex:0];
  [backdrop autorelease];
  return backdrop;
}

}  // namespace

UIVisualEffect* xe_make_chrome_visual_effect(BOOL clear_variant) {
  UIGlassEffectStyle style = clear_variant ? UIGlassEffectStyleClear : UIGlassEffectStyleRegular;
  return [UIGlassEffect effectWithStyle:style];
}

void xe_apply_floating_window_chrome(UIView* view) {
  if (!view) {
    return;
  }
  view.backgroundColor = [UIColor clearColor];
  view.layer.cornerRadius = 20.0;
  view.layer.borderWidth = 1.0;
  view.layer.borderColor = xe_floating_window_border_color().CGColor;
  view.layer.shadowColor = [UIColor blackColor].CGColor;
  view.layer.shadowOpacity = 0.14f;
  view.layer.shadowRadius = 8.0f;
  view.layer.shadowOffset = CGSizeMake(0.0f, 8.0f);
  // The backdrop sits inside the floating view as a child UIVisualEffectView
  // so the shadow can render outside the masked-to-bounds layer. Picked by
  // xe_make_chrome_visual_effect — liquid glass.
  xe_install_chrome_backdrop(view, xe_make_chrome_visual_effect(NO));

  // Refresh the border CGColor on trait flips. The visual-effect view picks
  // up the new dark/light variant automatically when the trait collection
  // updates, so only the layer's frozen CGColor needs an explicit re-poke.
  // The observer is added as a subview of `view`, so its lifetime never
  // exceeds the host's. Capturing weakly (__unsafe_unretained) avoids
  // forming a retain cycle while remaining safe under MRC.
  XeniaTraitObserverView* observer = [[XeniaTraitObserverView alloc] initWithFrame:CGRectZero];
  __unsafe_unretained UIView* weak_view = view;
  observer.onTraitChange = ^(UITraitCollection* __unused previous) {
    weak_view.layer.borderColor = xe_floating_window_border_color().CGColor;
  };
  [view addSubview:observer];
  [observer release];
}

void xe_apply_glass_card_chrome(UIView* view, BOOL clear_variant) {
  if (!view) {
    return;
  }
  view.backgroundColor = [UIColor clearColor];
  view.layer.cornerRadius = XeniaRadiusLg;
  view.layer.borderWidth = 1.0;
  view.layer.borderColor = xe_floating_window_border_color().CGColor;
  xe_install_chrome_backdrop(view, xe_make_chrome_visual_effect(clear_variant));

  XeniaTraitObserverView* observer = [[XeniaTraitObserverView alloc] initWithFrame:CGRectZero];
  __unsafe_unretained UIView* weak_view = view;
  observer.onTraitChange = ^(UITraitCollection* __unused previous) {
    weak_view.layer.borderColor = xe_floating_window_border_color().CGColor;
  };
  [view addSubview:observer];
  [observer release];
}

void xe_apply_shadow_token(UIView* view, XeniaShadowElevation elevation) {
  if (!view) {
    return;
  }
  const XeniaShadowGeometry geometry = XeniaShadowGeometryForElevation(elevation);
  view.layer.shadowColor = [XeniaTheme shadowColorForElevation:elevation].CGColor;
  view.layer.shadowOpacity = 1.0f;
  view.layer.shadowRadius = geometry.radius;
  view.layer.shadowOffset = geometry.offset;

  // shadowColor is a frozen CGColor — refresh it on trait flips so the
  // dark/light alpha switch actually takes effect.
  XeniaTraitObserverView* observer = [[XeniaTraitObserverView alloc] initWithFrame:CGRectZero];
  __unsafe_unretained UIView* weak_view = view;
  observer.onTraitChange = ^(UITraitCollection* __unused previous) {
    weak_view.layer.shadowColor = [XeniaTheme shadowColorForElevation:elevation].CGColor;
  };
  [view addSubview:observer];
  [observer release];
}

UIViewController* XETopPresenterAbove(UIViewController* root) {
  UIViewController* presenter = root;
  while (UIViewController* presented = presenter.presentedViewController) {
    if (presented.isBeingDismissed ||
        [presented isKindOfClass:[UIDocumentPickerViewController class]]) {
      break;
    }
    presenter = presented;
  }
  return presenter;
}

BOOL XEPresentationIsIdle(UIViewController* presenter) {
  return presenter && presenter.viewIfLoaded.window && !presenter.presentedViewController &&
         !presenter.isBeingPresented && !presenter.isBeingDismissed;
}

UIAlertController* XEAlert(NSString* title, NSString* message) {
  return [UIAlertController alertControllerWithTitle:title
                                             message:message
                                      preferredStyle:UIAlertControllerStyleAlert];
}

UIAlertController* XEActionSheet(NSString* title, NSString* message) {
  return [UIAlertController
      alertControllerWithTitle:title
                       message:message
                preferredStyle:xe_host_is_mac() ? UIAlertControllerStyleAlert
                                                : UIAlertControllerStyleActionSheet];
}

void XEAddAlertButton(UIAlertController* alert, NSString* title, UIAlertActionStyle style,
                      void (^handler)(void)) {
  [alert addAction:[UIAlertAction actionWithTitle:title
                                            style:style
                                          handler:handler ? ^(UIAlertAction* __unused action) {
                                            handler();
                                          } : (void (^)(UIAlertAction*))nil]];
}

void XEAddCancelButton(UIAlertController* alert, void (^handler)(void)) {
  XEAddAlertButton(alert, NSLocalizedString(@"Cancel", @"Alert button: cancel"),
                   UIAlertActionStyleCancel, handler);
}

void XEPresentOKAlert(UIViewController* presenter, NSString* title, NSString* message) {
  if (!presenter) {
    return;
  }
  UIAlertController* alert = XEAlert(
      title ?: NSLocalizedString(@"Notice", @"Fallback title of a plain alert"), message ?: @"");
  XEAddAlertButton(alert, NSLocalizedString(@"OK", @"Alert button: dismiss"),
                   UIAlertActionStyleCancel);
  [presenter presentViewController:alert animated:YES completion:nil];
}

static char kXESheetCloseKey;
static char kXESheetActionsKey;
static char kXESafeCloseActiveKey;

// A sheet's close item. On a Mac it is not shown: the push button that stands for it at the
// bottom of the sheet (Done or Cancel) is enabled with it.
@interface XESheetCloseBarItem : UIBarButtonItem
@property(nonatomic, retain) UIButton* macButton;
@end

@implementation XESheetCloseBarItem
@synthesize macButton;
- (void)dealloc {
  [macButton release];
  [super dealloc];
}
- (void)setEnabled:(BOOL)enabled {
  [super setEnabled:enabled];
  self.macButton.enabled = enabled;
}
@end

static char kXEFormCommitKey;
static char kXEFormCancelKey;
static char kXEFormExtraKey;

static void XELayoutSheetHeader(UIViewController* view_controller) {
  UIBarButtonItem* close = objc_getAssociatedObject(view_controller, &kXESheetCloseKey);
  // The page's own ✕ inside the safe area stands in for it. A Mac sheet closes with push
  // buttons at the bottom (XEAttachFormCommit): Done, or Cancel beside a form's default button.
  if ([objc_getAssociatedObject(view_controller, &kXESafeCloseActiveKey) boolValue] ||
      xe_host_is_mac()) {
    close = nil;
  }
  NSArray<UIBarButtonItem*>* actions =
      objc_getAssociatedObject(view_controller, &kXESheetActionsKey);
  // UIKit lays rightBarButtonItems out from the trailing edge in.
  NSMutableArray<UIBarButtonItem*>* items = [NSMutableArray array];
  if (close) {
    [items addObject:close];
  }
  for (UIBarButtonItem* item in actions.reverseObjectEnumerator) {
    [items addObject:item];
  }
  if (![view_controller.navigationItem.rightBarButtonItems isEqualToArray:items]) {
    view_controller.navigationItem.rightBarButtonItems = items;
  }
}

// The ✕ of a sheet or page. UIKit puts a bar button where the screen's side status column is (the
// Duo's, down the right in portrait), under the column. With a side inset the bar's ✕ gives way to
// one pinned to the navigation view's safe area, top and trailing, so nothing to tap is under it.
static const NSInteger kXESafeCloseTag = 0x5AFE;

static void XEUpdateSafeAreaClose(UIViewController* view_controller) {
  UINavigationController* navigation = view_controller.navigationController;
  if (!navigation || navigation.topViewController != view_controller ||
      navigation.view.window == nil) {
    return;
  }
  UIBarButtonItem* close = objc_getAssociatedObject(view_controller, &kXESheetCloseKey);
  const UIEdgeInsets safe = navigation.view.safeAreaInsets;
  // A Mac's sheet closes with its Done button at the bottom (XESetSheetClose), never with a ✕.
  const BOOL wanted = !xe_host_is_mac() && close != nil && (safe.right > 0.0 || safe.left > 0.0);
  UIButton* button = (UIButton*)[navigation.view viewWithTag:kXESafeCloseTag];
  const BOOL active = [objc_getAssociatedObject(view_controller, &kXESafeCloseActiveKey) boolValue];
  if (!wanted) {
    [button removeFromSuperview];
    if (active) {
      objc_setAssociatedObject(view_controller, &kXESafeCloseActiveKey, nil,
                               OBJC_ASSOCIATION_RETAIN_NONATOMIC);
      XELayoutSheetHeader(view_controller);
    }
    return;
  }
  if (!button) {
    UIButtonConfiguration* config = [UIButtonConfiguration glassButtonConfiguration];
    config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    config.image =
        [UIImage systemImageNamed:@"xmark"
                withConfiguration:[UIImageSymbolConfiguration
                                      configurationWithPointSize:15.0
                                                          weight:UIImageSymbolWeightSemibold]];
    config.baseForegroundColor = [XeniaTheme textPrimary];
    button = [UIButton buttonWithConfiguration:config primaryAction:nil];
    button.tag = kXESafeCloseTag;
    button.translatesAutoresizingMaskIntoConstraints = NO;
    button.accessibilityLabel = NSLocalizedString(@"Close", @"sheet close button");
    [navigation.view addSubview:button];
    UILayoutGuide* guide = navigation.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
      [button.topAnchor constraintEqualToAnchor:guide.topAnchor constant:8.0],
      [button.trailingAnchor constraintEqualToAnchor:guide.trailingAnchor constant:-16.0],
      [button.widthAnchor constraintEqualToConstant:44.0],
      [button.heightAnchor constraintEqualToConstant:44.0],
    ]];
  }
  // Whichever page is on top owns the button: its close, its target.
  [button removeTarget:nil action:NULL forControlEvents:UIControlEventAllEvents];
  __unsafe_unretained UIBarButtonItem* item = close;
  [button addAction:[UIAction actionWithHandler:^(UIAction* __unused action) {
            [UIApplication.sharedApplication sendAction:item.action
                                                     to:item.target
                                                   from:item
                                               forEvent:nil];
          }]
      forControlEvents:UIControlEventTouchUpInside];
  [navigation.view bringSubviewToFront:button];
  if (!active) {
    objc_setAssociatedObject(view_controller, &kXESafeCloseActiveKey, @YES,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    XELayoutSheetHeader(view_controller);
  }
}

void XESetSheetClose(UIViewController* view_controller, id target, SEL action) {
  // On a Mac the item stays out of the bar: the sheet's Done (or Cancel) push button at the
  // bottom stands for it (XEAttachMacFormButtons) and follows its enabled state.
  UIBarButtonItem* close =
      [[[XESheetCloseBarItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemClose
                                                         target:target
                                                         action:action] autorelease];
  close.accessibilityLabel = NSLocalizedString(@"Close", @"sheet close button");
  objc_setAssociatedObject(view_controller, &kXESheetCloseKey, close,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  XELayoutSheetHeader(view_controller);
}

void XESetSheetActions(UIViewController* view_controller, NSArray<UIBarButtonItem*>* actions) {
  objc_setAssociatedObject(view_controller, &kXESheetActionsKey, [[actions copy] autorelease],
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  XELayoutSheetHeader(view_controller);
}

UIBarButtonItem* XESheetCloseItem(UIViewController* view_controller) {
  return objc_getAssociatedObject(view_controller, &kXESheetCloseKey);
}

UIBarButtonItem* XESheetPrimaryAction(UIViewController* view_controller) {
  NSArray<UIBarButtonItem*>* actions =
      objc_getAssociatedObject(view_controller, &kXESheetActionsKey);
  return actions.lastObject;
}

void XEApplySheetHeader(UIViewController* view_controller) {
  // A page pushed in a Mac sheet goes back with a plain chevron, not UIKit's round glass button.
  UINavigationController* sheet_navigation = view_controller.navigationController;
  if (xe_host_is_mac() && sheet_navigation.presentingViewController &&
      sheet_navigation.viewControllers.firstObject != view_controller &&
      !view_controller.navigationItem.leftBarButtonItem) {
    UIBarButtonItem* back =
        [[[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"chevron.backward"]
                                          style:UIBarButtonItemStylePlain
                                         target:view_controller
                                         action:@selector(xe_popSheetPage:)] autorelease];
    back.accessibilityLabel = NSLocalizedString(@"Back", @"Mac sheet: back button");
    if (@available(iOS 26.0, *)) {
      back.hidesSharedBackground = YES;
    }
    view_controller.navigationItem.hidesBackButton = YES;
    view_controller.navigationItem.leftBarButtonItem = back;
  }
  // A large title is for the page a sheet opens on; pushed pages centre theirs in the bar. A Mac
  // page has its title in the bar only, as a Mac window does.
  UINavigationController* navigation = view_controller.navigationController;
  if (xe_host_is_mac()) {
    view_controller.navigationItem.largeTitleDisplayMode =
        UINavigationItemLargeTitleDisplayModeNever;
    navigation.navigationBar.prefersLargeTitles = NO;
  }
  if (navigation.viewControllers.firstObject != view_controller &&
      view_controller.navigationItem.largeTitleDisplayMode ==
          UINavigationItemLargeTitleDisplayModeAutomatic) {
    view_controller.navigationItem.largeTitleDisplayMode =
        UINavigationItemLargeTitleDisplayModeNever;
  }
  UIBarButtonItem* close = objc_getAssociatedObject(view_controller, &kXESheetCloseKey);
  if (!close) {
    // Pushed inside a sheet: the root's ✕ closes the whole sheet from here too.
    UIViewController* root = view_controller.navigationController.viewControllers.firstObject;
    UIBarButtonItem* root_close =
        root && root != view_controller ? objc_getAssociatedObject(root, &kXESheetCloseKey) : nil;
    if (!root_close) {
      return;  // Not closable (or not ours): leave the page's own items alone.
    }
    if (!objc_getAssociatedObject(view_controller, &kXESheetActionsKey)) {
      // Items the page set directly become its extra actions.
      objc_setAssociatedObject(
          view_controller, &kXESheetActionsKey,
          view_controller.navigationItem.rightBarButtonItems.reverseObjectEnumerator.allObjects,
          OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    XESetSheetClose(view_controller, root_close.target, root_close.action);
    return;
  }
  XELayoutSheetHeader(view_controller);
}

static const CGFloat kXEFormCommitHeight = 52.0;
static const CGFloat kXEFormCommitMargin = 16.0;
// A Mac sheet's push buttons: 20 from the sheet's edges, 12 apart, as AppKit lays them out.
static const CGFloat kXEMacSheetButtonMargin = kXEMacContentInset;
static const CGFloat kXEMacSheetButtonSpacing = kXEMacButtonSpacing;
static const CGFloat kXEMacSheetButtonHeight = 28.0;
static char kXEFormReturnKey;
static char kXEMacAutoDoneKey;

// Return presses a Mac form's default button.
static void XEAddMacReturnCommand(UIViewController* view_controller) {
  if (objc_getAssociatedObject(view_controller, &kXEFormReturnKey)) {
    return;
  }
  UIKeyCommand* command = [UIKeyCommand keyCommandWithInput:@"\r"
                                              modifierFlags:0
                                                     action:@selector(xe_formCommitCommand:)];
  [view_controller addKeyCommand:command];
  objc_setAssociatedObject(view_controller, &kXEFormReturnKey, command,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

// Shown in a sheet on a Mac.
static BOOL XEIsMacSheetPage(UIViewController* view_controller) {
  if (!xe_host_is_mac()) {
    return NO;
  }
  UIViewController* container = view_controller.navigationController ?: view_controller;
  return container.presentingViewController != nil;
}

// The page's form buttons that are in use: Cancel (Mac) and the commit.
static NSArray<UIButton*>* XEFormButtons(UIViewController* view_controller) {
  NSMutableArray<UIButton*>* buttons = [NSMutableArray array];
  UIButton* cancel = objc_getAssociatedObject(view_controller, &kXEFormCancelKey);
  UIButton* commit = objc_getAssociatedObject(view_controller, &kXEFormCommitKey);
  if (cancel) {
    [buttons addObject:cancel];
  }
  if (commit) {
    [buttons addObject:commit];
  }
  return buttons;
}

static char kXEMacButtonBarKey;

// Every form button of the page: the trailing row and the leading extra one, and on a Mac the
// bar behind them (a plain view; only removed and faded with them).
static NSArray<UIButton*>* XEAllFormButtons(UIViewController* view_controller) {
  NSMutableArray<UIButton*>* buttons = [[XEFormButtons(view_controller) mutableCopy] autorelease];
  UIButton* extra = objc_getAssociatedObject(view_controller, &kXEFormExtraKey);
  if (extra) {
    [buttons addObject:extra];
  }
  UIView* bar = objc_getAssociatedObject(view_controller, &kXEMacButtonBarKey);
  if (bar) {
    [buttons addObject:(UIButton*)bar];
  }
  return buttons;
}

UIButton* XESetFormExtra(UIViewController* view_controller, NSString* title, id target,
                         SEL action) {
  if (!xe_host_is_mac()) {
    return nil;
  }
  UIButton* old = objc_getAssociatedObject(view_controller, &kXEFormExtraKey);
  [old removeFromSuperview];
  UIButton* extra = xe_mac_push_button(title, XEMacButtonRoleNormal, nil);
  [extra addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
  objc_setAssociatedObject(view_controller, &kXEFormExtraKey, extra,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  if (view_controller.viewIfLoaded.window) {
    XEAttachFormCommit(view_controller);
  }
  return extra;
}

UIButton* XESetFormHelp(UIViewController* view_controller, id target, SEL action) {
  if (!xe_host_is_mac()) {
    return nil;
  }
  UIButton* old = objc_getAssociatedObject(view_controller, &kXEFormExtraKey);
  [old removeFromSuperview];
  UIButton* help = [UIButton buttonWithType:UIButtonTypeSystem];
  [help setImage:[UIImage systemImageNamed:@"questionmark.circle"] forState:UIControlStateNormal];
  help.tintColor = [UIColor secondaryLabelColor];
  help.accessibilityLabel = NSLocalizedString(@"Help", @"Mac sheet: the help button");
  help.translatesAutoresizingMaskIntoConstraints = NO;
  [help addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
  objc_setAssociatedObject(view_controller, &kXEFormExtraKey, help,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  if (view_controller.viewIfLoaded.window) {
    XEAttachFormCommit(view_controller);
  }
  return help;
}

void XEFitMacSheetToTable(UIViewController* page, CGFloat width) {
  UINavigationController* navigation = page.navigationController;
  // A page of the Settings sheet (beside its list) keeps the sheet's size.
  if (!xe_host_is_mac() || navigation.topViewController != page ||
      !navigation.presentingViewController || page.splitViewController ||
      ![page isKindOfClass:[UITableViewController class]]) {
    return;
  }
  UITableView* table = ((UITableViewController*)page).tableView;
  [table layoutIfNeeded];
  const CGFloat bar =
      navigation.navigationBarHidden ? 0.0 : navigation.navigationBar.frame.size.height;
  CGFloat content = table.contentSize.height;
  // A grouped table ends in its last section's empty footer padding: with no footer there, the
  // content ends at the last row; 20 pt under it when no button bar below gives that space.
  const NSInteger last = table.numberOfSections - 1;
  const NSInteger rows = last >= 0 ? [table numberOfRowsInSection:last] : 0;
  if (rows > 0 && table.tableFooterView.bounds.size.height < 1.0) {
    id<UITableViewDataSource> source = table.dataSource;
    id<UITableViewDelegate> delegate = table.delegate;
    const BOOL footer =
        ([source respondsToSelector:@selector(tableView:titleForFooterInSection:)] &&
         [source tableView:table titleForFooterInSection:last].length > 0) ||
        ([delegate respondsToSelector:@selector(tableView:viewForFooterInSection:)] &&
         [delegate tableView:table viewForFooterInSection:last] != nil);
    if (!footer) {
      NSIndexPath* last_row = [NSIndexPath indexPathForRow:rows - 1 inSection:last];
      const CGFloat under = page.additionalSafeAreaInsets.bottom > 0.0 ? 0.0 : kXEMacContentInset;
      content = MIN(content, CGRectGetMaxY([table rectForRowAtIndexPath:last_row]) + under);
    }
  }
  // The navigation controller adds its bar to the size set on it (set 250, read 296 under a
  // 46-pt bar), so the size is what is under the bar: the table's insets once laid out, less
  // the bar.
  const UIEdgeInsets adjusted = table.adjustedContentInset;
  const CGFloat height =
      adjusted.top > 0.0 ? std::ceil(MAX(adjusted.top - bar, 0.0) + content + adjusted.bottom)
                         : std::ceil(content + table.contentInset.top + table.contentInset.bottom +
                                     page.additionalSafeAreaInsets.bottom);
  // No taller than the window leaves room for (XEFitSheetToWindow).
  const CGFloat window = navigation.presentingViewController.view.window.bounds.size.height;
  const CGFloat tallest = window > 0.0 ? MIN(640.0, MAX(window - 48.0, 320.0)) : 640.0;
  const CGSize size =
      CGSizeMake(navigation.preferredContentSize.width ?: (width ?: kXEMacSheetWidthRegular),
                 MIN(MAX(height, 200.0), tallest));
  if (std::fabs(navigation.preferredContentSize.height - size.height) >= 1.0) {
    navigation.preferredContentSize = size;
  }
  // A sheet that shows all of its rows has no scroll bar (the table may still scroll over the
  // padding trimmed above); one capped by the window keeps it.
  table.showsVerticalScrollIndicator = height > tallest;
}

void XEFitMacSheetToHeight(UIViewController* page, CGFloat content_height, CGFloat width) {
  UINavigationController* navigation = page.navigationController;
  if (!xe_host_is_mac() || navigation.topViewController != page ||
      !navigation.presentingViewController || page.splitViewController || content_height <= 0.0) {
    return;
  }
  const CGFloat window = navigation.presentingViewController.view.window.bounds.size.height;
  const CGFloat tallest = window > 0.0 ? MAX(window - 48.0, 320.0) : 640.0;
  // Under the bar: the navigation controller adds the bar to the size set on it.
  const CGFloat height = std::ceil(content_height + page.additionalSafeAreaInsets.bottom);
  const CGSize size =
      CGSizeMake(navigation.preferredContentSize.width ?: (width ?: kXEMacSheetWidthRegular),
                 MIN(MAX(height, 160.0), tallest));
  if (std::fabs(navigation.preferredContentSize.height - size.height) >= 1.0) {
    navigation.preferredContentSize = size;
  }
}

UIButton* XESetFormCancel(UIViewController* view_controller, NSString* title, id target,
                          SEL action) {
  if (!xe_host_is_mac()) {
    return nil;
  }
  UIButton* old = objc_getAssociatedObject(view_controller, &kXEFormCancelKey);
  [old removeFromSuperview];
  UIButton* cancel =
      xe_mac_push_button(title ?: NSLocalizedString(@"Cancel", @"Mac sheet: button that closes it"),
                         XEMacButtonRoleNormal, nil);
  [cancel addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
  objc_setAssociatedObject(view_controller, &kXEFormCancelKey, cancel,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  if (view_controller.viewIfLoaded.window) {
    XEAttachFormCommit(view_controller);
  }
  return cancel;
}

UIButton* XESetFormCommit(UIViewController* view_controller, NSString* title, id target,
                          SEL action) {
  if (xe_host_is_mac()) {
    // The default push button at the bottom right of the sheet; Return presses it.
    UIButton* button = xe_mac_push_button(title, XEMacButtonRoleDefault, nil);
    button.enabled = NO;
    [button addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
    XEDetachFormCommit(view_controller);
    objc_setAssociatedObject(view_controller, &kXEFormCommitKey, button,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    objc_setAssociatedObject(view_controller, &kXEMacAutoDoneKey, nil,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    XEAddMacReturnCommand(view_controller);
    XELayoutSheetHeader(view_controller);
    if (view_controller.viewIfLoaded.window) {
      XEAttachFormCommit(view_controller);
    }
    return button;
  }
  UIButtonConfiguration* config = [UIButtonConfiguration filledButtonConfiguration];
  config.title = title;
  config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  config.titleTextAttributesTransformer =
      ^NSDictionary<NSAttributedStringKey, id>*(NSDictionary<NSAttributedStringKey, id>* in) {
    NSMutableDictionary* out = [[in mutableCopy] autorelease];
    out[NSFontAttributeName] = xe_form_font(UIFontTextStyleBody, 17.0, UIFontWeightSemibold);
    return out;
  };
  UIButton* button = xe_make_button(config, nil);
  // White with black text; dimmed, not grey, while it can't be used.
  button.configurationUpdateHandler = ^(UIButton* b) {
    UIButtonConfiguration* c = [[b.configuration copy] autorelease];
    const BOOL usable = b.enabled || c.showsActivityIndicator;
    c.background.backgroundColor = [UIColor colorWithWhite:1.0 alpha:usable ? 1.0 : 0.3];
    c.baseForegroundColor = [UIColor colorWithWhite:0.0 alpha:usable ? 1.0 : 0.5];
    b.configuration = c;
  };
  button.translatesAutoresizingMaskIntoConstraints = NO;
  button.enabled = NO;
  [button addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
  XEDetachFormCommit(view_controller);
  objc_setAssociatedObject(view_controller, &kXEFormCommitKey, button,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  if (view_controller.viewIfLoaded.window) {
    XEAttachFormCommit(view_controller);
  }
  return button;
}

void XESetFormCommitBusy(UIViewController* view_controller, BOOL busy) {
  UIButton* button = objc_getAssociatedObject(view_controller, &kXEFormCommitKey);
  if (xe_host_is_mac()) {
    // A push button has no spinner: it dims and ignores clicks while the work runs.
    button.alpha = busy ? 0.5 : 1.0;
    button.userInteractionEnabled = !busy;
    return;
  }
  UIButtonConfiguration* config = [[button.configuration copy] autorelease];
  config.showsActivityIndicator = busy;
  config.imagePlacement = NSDirectionalRectEdgeLeading;
  button.configuration = config;
  button.userInteractionEnabled = !busy;
}

void XESetFormCommitHidden(UIViewController* view_controller, BOOL hidden) {
  UIButton* button = objc_getAssociatedObject(view_controller, &kXEFormCommitKey);
  button.hidden = hidden;
  if (xe_host_is_mac()) {
    // Cancel stays: it is how the sheet closes.
    UIButton* cancel = objc_getAssociatedObject(view_controller, &kXEFormCancelKey);
    const CGFloat inset =
        (button && !hidden) || cancel || objc_getAssociatedObject(view_controller, &kXEFormExtraKey)
            ? kXEMacSheetButtonHeight + 2.0 * kXEMacSheetButtonMargin
            : 0.0;
    UIEdgeInsets safe = view_controller.additionalSafeAreaInsets;
    if (safe.bottom != inset) {
      safe.bottom = inset;
      view_controller.additionalSafeAreaInsets = safe;
    }
    UIView* bar = objc_getAssociatedObject(view_controller, &kXEMacButtonBarKey);
    bar.hidden = inset == 0.0;
    return;
  }
  // Rows scroll clear of the button only while it is there.
  // In a glass card the button keeps a full margin off the card's rounded bottom edge.
  const CGFloat card_extra = XEIsInGlassCard(view_controller) ? kXEFormCommitMargin * 0.5 : 0.0;
  const CGFloat inset =
      button && !hidden ? kXEFormCommitHeight + kXEFormCommitMargin + card_extra : 0.0;
  UIEdgeInsets safe = view_controller.additionalSafeAreaInsets;
  if (safe.bottom != inset) {
    safe.bottom = inset;
    view_controller.additionalSafeAreaInsets = safe;
  }
}

UIButton* XEFormCommitButton(UIViewController* view_controller) {
  UIButton* button = objc_getAssociatedObject(view_controller, &kXEFormCommitKey);
  if (!button.window || button.hidden || !button.enabled || !button.userInteractionEnabled) {
    return nil;
  }
  return button;
}

static void XEAttachMacFormButtons(UIViewController* view_controller) {
  UIButton* button = objc_getAssociatedObject(view_controller, &kXEFormCommitKey);
  UIButton* cancel = objc_getAssociatedObject(view_controller, &kXEFormCancelKey);
  // A sheet's close becomes Cancel, left of the default button.
  UIBarButtonItem* close = objc_getAssociatedObject(view_controller, &kXESheetCloseKey);
  if (!button && close.target && close.action && XEIsMacSheetPage(view_controller)) {
    // A sheet without a form commit closes with Done, its default button (Return), at the
    // bottom right as AppKit puts it.
    button = xe_mac_push_button(NSLocalizedString(@"Done", @"Mac sheet: button that closes it"),
                                XEMacButtonRoleDefault, nil);
    [button addTarget:close.target
                  action:close.action
        forControlEvents:UIControlEventTouchUpInside];
    button.enabled = close.enabled;
    objc_setAssociatedObject(view_controller, &kXEFormCommitKey, button,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    objc_setAssociatedObject(view_controller, &kXEMacAutoDoneKey, @YES,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    XEAddMacReturnCommand(view_controller);
  }
  // The item's enabled state follows to the button that stands for it.
  if ([close isKindOfClass:[XESheetCloseBarItem class]]) {
    ((XESheetCloseBarItem*)close).macButton =
        [objc_getAssociatedObject(view_controller, &kXEMacAutoDoneKey) boolValue] ? button : cancel;
  }
  // Not when the default button is itself the close (a Done sheet).
  const BOOL commit_closes = button && [button.allTargets containsObject:close.target] &&
                             [[button actionsForTarget:close.target
                                       forControlEvent:UIControlEventTouchUpInside]
                                 containsObject:NSStringFromSelector(close.action)];
  if (button && !cancel && close.target && close.action && !commit_closes) {
    // Not yet in a window (viewWillAppear), XESetFormCancel only records it: attach it below.
    cancel = XESetFormCancel(view_controller, nil, close.target, close.action);
    cancel.enabled = close.enabled;
    if ([close isKindOfClass:[XESheetCloseBarItem class]]) {
      ((XESheetCloseBarItem*)close).macButton = cancel;
    }
    if (cancel.superview) {
      return;  // XESetFormCancel attached both.
    }
  }
  UIView* host = view_controller.navigationController.view ?: view_controller.view;
  UILayoutGuide* safe = host.safeAreaLayoutGuide;
  // The buttons sit on a bar in the page's own background, as an AppKit sheet's do below its
  // scroll view: rows scroll under it rather than behind the buttons.
  UIView* bar = objc_getAssociatedObject(view_controller, &kXEMacButtonBarKey);
  if (!bar) {
    bar = [[[UIView alloc] init] autorelease];
    bar.translatesAutoresizingMaskIntoConstraints = NO;
    objc_setAssociatedObject(view_controller, &kXEMacButtonBarKey, bar,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  }
  UIColor* page_color = view_controller.view.backgroundColor;
  bar.backgroundColor = page_color && CGColorGetAlpha(page_color.CGColor) > 0.0
                            ? page_color
                            : [UIColor systemBackgroundColor];
  if (bar.superview != host) {
    [bar removeFromSuperview];
    [host addSubview:bar];
    bar.alpha = 1.0;
    [NSLayoutConstraint activateConstraints:@[
      [bar.leadingAnchor constraintEqualToAnchor:host.leadingAnchor],
      [bar.trailingAnchor constraintEqualToAnchor:host.trailingAnchor],
      [bar.bottomAnchor constraintEqualToAnchor:host.bottomAnchor],
      [bar.topAnchor
          constraintEqualToAnchor:host.keyboardLayoutGuide.topAnchor
                         constant:-(kXEMacSheetButtonHeight + 2.0 * kXEMacSheetButtonMargin)],
    ]];
  }
  UIView* trailing = nil;
  for (UIButton* each in [XEFormButtons(view_controller) reverseObjectEnumerator]) {
    if (each.superview != host) {
      [each removeFromSuperview];
      [host addSubview:each];
      each.alpha = 1.0;
      NSLayoutXAxisAnchor* edge =
          each == button || !button || !trailing ? safe.trailingAnchor : trailing.leadingAnchor;
      const CGFloat gap =
          edge == safe.trailingAnchor ? kXEMacSheetButtonMargin : kXEMacSheetButtonSpacing;
      [NSLayoutConstraint activateConstraints:@[
        [each.trailingAnchor constraintEqualToAnchor:edge constant:-gap],
        [each.bottomAnchor constraintEqualToAnchor:host.keyboardLayoutGuide.topAnchor
                                          constant:-kXEMacSheetButtonMargin],
        // Push buttons in a row share a width (AppKit's 80-pt minimum or the widest title).
        [each.widthAnchor constraintGreaterThanOrEqualToConstant:80.0],
      ]];
    }
    trailing = each;
  }
  // The extra action at the bottom left, as a Mac sheet puts an alternative action.
  UIButton* extra = objc_getAssociatedObject(view_controller, &kXEFormExtraKey);
  if (extra && extra.superview != host) {
    [extra removeFromSuperview];
    [host addSubview:extra];
    extra.alpha = 1.0;
    [NSLayoutConstraint activateConstraints:@[
      [extra.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor
                                          constant:kXEMacSheetButtonMargin],
      [extra.bottomAnchor constraintEqualToAnchor:host.keyboardLayoutGuide.topAnchor
                                         constant:-kXEMacSheetButtonMargin],
    ]];
  }
  for (UIButton* each in XEAllFormButtons(view_controller)) {
    if (each != (UIButton*)bar && each.superview == host) {
      [host bringSubviewToFront:each];
    }
  }
  XESetFormCommitHidden(view_controller, button.hidden);
}

void XEAttachFormCommit(UIViewController* view_controller) {
  if (xe_host_is_mac()) {
    XEAttachMacFormButtons(view_controller);
    return;
  }
  UIButton* button = objc_getAssociatedObject(view_controller, &kXEFormCommitKey);
  if (!button) {
    return;
  }
  // The navigation controller's view, not the page's own: a table's view scrolls.
  UIView* host = view_controller.navigationController.view ?: view_controller.view;
  if (button.superview != host) {
    [button removeFromSuperview];
    [host addSubview:button];
    // Pushed or popped to: fade in with the slide. Presented: it rides in with the sheet.
    id<UIViewControllerTransitionCoordinator> coordinator = view_controller.transitionCoordinator;
    const BOOL presenting =
        view_controller.isBeingPresented || view_controller.navigationController.isBeingPresented;
    if (coordinator.isAnimated && !presenting) {
      button.alpha = 0.0;
      [coordinator
          animateAlongsideTransition:^(
              id<UIViewControllerTransitionCoordinatorContext> __unused context) {
            button.alpha = 1.0;
          }
                          completion:nil];
    } else {
      button.alpha = 1.0;
    }
    UILayoutGuide* safe = host.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
      [button.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor
                                           constant:kXEFormCommitMargin],
      [button.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor
                                            constant:-kXEFormCommitMargin],
      [button.heightAnchor constraintEqualToConstant:kXEFormCommitHeight],
      [button.bottomAnchor
          constraintEqualToAnchor:host.keyboardLayoutGuide.topAnchor
                         constant:XEIsInGlassCard(view_controller) ? -kXEFormCommitMargin
                                                                   : -kXEFormCommitMargin * 0.5],
    ]];
  }
  XESetFormCommitHidden(view_controller, button.hidden);
}

void XEDetachFormCommit(UIViewController* view_controller) {
  for (UIButton* button in XEAllFormButtons(view_controller)) {
    [button removeFromSuperview];
  }
}

void XEFormCommitWillDisappear(UIViewController* view_controller) {
  if (xe_host_is_mac()) {
    // A page pushed over or popped takes its buttons off with the slide.
    if (view_controller.isBeingDismissed || view_controller.navigationController.isBeingDismissed) {
      return;
    }
    id<UIViewControllerTransitionCoordinator> coordinator = view_controller.transitionCoordinator;
    NSArray<UIButton*>* buttons = XEAllFormButtons(view_controller);
    if (!coordinator.isAnimated) {
      for (UIButton* each in buttons) {
        [each removeFromSuperview];
      }
      return;
    }
    [coordinator
        animateAlongsideTransition:^(
            id<UIViewControllerTransitionCoordinatorContext> __unused context) {
          for (UIButton* each in buttons) {
            each.alpha = 0.0;
          }
        }
        completion:^(id<UIViewControllerTransitionCoordinatorContext> context) {
          for (UIButton* each in buttons) {
            if (context.isCancelled) {
              each.alpha = 1.0;
            } else {
              [each removeFromSuperview];
            }
          }
        }];
    return;
  }
  UIButton* button = objc_getAssociatedObject(view_controller, &kXEFormCommitKey);
  if (!button.superview) {
    return;
  }
  if (view_controller.isBeingDismissed || view_controller.navigationController.isBeingDismissed) {
    return;  // Slides away with the sheet; viewDidDisappear takes it off.
  }
  id<UIViewControllerTransitionCoordinator> coordinator = view_controller.transitionCoordinator;
  if (!coordinator.isAnimated) {
    [button removeFromSuperview];
    return;
  }
  [coordinator
      animateAlongsideTransition:^(
          id<UIViewControllerTransitionCoordinatorContext> __unused context) {
        button.alpha = 0.0;
      }
      completion:^(id<UIViewControllerTransitionCoordinatorContext> context) {
        if (context.isCancelled) {
          button.alpha = 1.0;  // The swipe back was let go: the page stays.
        } else {
          [button removeFromSuperview];
        }
      }];
}

UITableViewCell* XEMacButtonRowCell(NSArray<UIButton*>* buttons) {
  UITableViewCell* cell = [[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault
                                                  reuseIdentifier:nil] autorelease];
  cell.selectionStyle = UITableViewCellSelectionStyleNone;
  cell.backgroundConfiguration = [UIBackgroundConfiguration clearConfiguration];
  cell.accessibilityElementsHidden = NO;
  UIStackView* row = [[[UIStackView alloc] initWithArrangedSubviews:buttons] autorelease];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  row.spacing = kXEMacButtonSpacing;
  row.alignment = UIStackViewAlignmentCenter;
  [cell.contentView addSubview:row];
  UILayoutGuide* margins = cell.contentView.layoutMarginsGuide;
  [NSLayoutConstraint activateConstraints:@[
    [row.trailingAnchor constraintEqualToAnchor:margins.trailingAnchor],
    [row.leadingAnchor constraintGreaterThanOrEqualToAnchor:margins.leadingAnchor],
    [row.topAnchor constraintEqualToAnchor:cell.contentView.topAnchor constant:4.0],
    [row.bottomAnchor constraintEqualToAnchor:cell.contentView.bottomAnchor constant:-4.0],
  ]];
  return cell;
}

UIView* XEMacRowButtonAccessory(NSString* value, UIButton* button) {
  NSMutableArray<UIView*>* views = [NSMutableArray array];
  if (value.length) {
    UILabel* label = [[[UILabel alloc] init] autorelease];
    label.text = value;
    label.font = xe_text_style_font(UIFontTextStyleBody);
    label.textColor = [UIColor secondaryLabelColor];
    [views addObject:label];
  }
  [views addObject:button];
  UIStackView* row = [[[UIStackView alloc] initWithArrangedSubviews:views] autorelease];
  row.spacing = 10.0;
  row.alignment = UIStackViewAlignmentCenter;
  const CGSize size = [row systemLayoutSizeFittingSize:UILayoutFittingCompressedSize];
  row.frame = CGRectMake(0.0, 0.0, std::ceil(size.width), std::ceil(size.height));
  return row;
}

UIContextMenuConfiguration* XEContextMenuForSwipeActions(UITableView* table_view,
                                                         NSIndexPath* index_path,
                                                         UISwipeActionsConfiguration* actions) {
  if (!actions.actions.count) {
    return nil;
  }
  UIView* source = [table_view cellForRowAtIndexPath:index_path] ?: table_view;
  NSMutableArray<UIMenuElement*>* items = [NSMutableArray array];
  for (UIContextualAction* contextual in actions.actions) {
    UIAction* item = [UIAction actionWithTitle:contextual.title ?: @""
                                         image:contextual.image
                                    identifier:nil
                                       handler:^(__unused UIAction* action) {
                                         if (contextual.handler) {
                                           contextual.handler(contextual, source,
                                                              ^(__unused BOOL done){
                                                              });
                                         }
                                       }];
    if (contextual.style == UIContextualActionStyleDestructive) {
      item.attributes = UIMenuElementAttributesDestructive;
    }
    [items addObject:item];
  }
  return [UIContextMenuConfiguration
      configurationWithIdentifier:nil
                  previewProvider:nil
                   actionProvider:^UIMenu*(__unused NSArray<UIMenuElement*>* suggested) {
                     return [UIMenu menuWithChildren:items];
                   }];
}

// A Mac's grouped page starts just under its bar, as System Settings' do: without a header view
// a grouped table adds about 35 pt of its own space above the first group. Checked again at each
// layout, as a page may take its header view away later (a config page on an appearance change).
static void XEFitMacTableTop(UITableView* table) {
  if (!xe_host_is_mac() || table.style == UITableViewStylePlain || table.tableHeaderView) {
    return;
  }
  table.tableHeaderView =
      [[[UIView alloc] initWithFrame:CGRectMake(0.0, 0.0, 0.0, 8.0)] autorelease];
}

@implementation XESheetTableViewController

@synthesize glassStyle;
@synthesize macKeepsSheetSize;
@synthesize macKeepsTableLayout;

// The Control-click menu is a Mac's only: iPhone and iPad keep long presses as they were. So are
// the Mac form's group titles and heights (below), unless a page has its own.
- (BOOL)respondsToSelector:(SEL)selector {
  if (selector == @selector(tableView:contextMenuConfigurationForRowAtIndexPath:point:) &&
      !xe_host_is_mac()) {
    return NO;
  }
  if ((selector == @selector(tableView:viewForHeaderInSection:) ||
       selector == @selector(tableView:heightForHeaderInSection:) ||
       selector == @selector(tableView:heightForFooterInSection:)) &&
      (!xe_host_is_mac() || self.macKeepsTableLayout) &&
      [self methodForSelector:selector] ==
          [XESheetTableViewController instanceMethodForSelector:selector]) {
    return NO;
  }
  return [super respondsToSelector:selector];
}

// The page's title for |section|, from titleForHeaderInSection: / titleForFooterInSection:.
- (NSString*)xe_macFormTitleOfSection:(NSInteger)section
                               footer:(BOOL)footer
                                table:(UITableView*)table {
  id<UITableViewDataSource> source = table.dataSource;
  if (footer) {
    return [source respondsToSelector:@selector(tableView:titleForFooterInSection:)]
               ? [source tableView:table titleForFooterInSection:section]
               : nil;
  }
  return [source respondsToSelector:@selector(tableView:titleForHeaderInSection:)]
             ? [source tableView:table titleForHeaderInSection:section]
             : nil;
}

// Whether the first group's title was made without the gap above it, for the page to see when
// its own header view (a status headline, set up after the rows) changes that.
static char kXEMacFormFirstGapKey;

// The first group right under the bar (no gap above it); a page with a header view of its own
// (a status headline) keeps the gap under that.
static BOOL XEMacFormIsFirstSection(UITableView* table, NSInteger section) {
  return section == 0 && CGRectGetHeight(table.tableHeaderView.bounds) <= 8.5;
}

// A Mac group's title on the form metrics (ios_mac_form.h); nil, the gap alone, without one.
- (UIView*)tableView:(UITableView*)tableView viewForHeaderInSection:(NSInteger)section {
  const BOOL first = XEMacFormIsFirstSection(tableView, section);
  if (section == 0) {
    objc_setAssociatedObject(self, &kXEMacFormFirstGapKey, @(first),
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  }
  return XEMacFormHeaderView(
      tableView, [self xe_macFormTitleOfSection:section footer:NO table:tableView], first);
}

- (CGFloat)tableView:(UITableView*)tableView heightForHeaderInSection:(NSInteger)section {
  UIView* view = [self tableView:tableView viewForHeaderInSection:section];
  if (view) {
    return XEMacFormViewHeight(tableView, view);
  }
  if ([self xe_macFormTitleOfSection:section footer:NO table:tableView].length) {
    return UITableViewAutomaticDimension;
  }
  return XEMacFormEmptyHeaderHeight(XEMacFormIsFirstSection(tableView, section));
}

- (CGFloat)tableView:(UITableView*)tableView heightForFooterInSection:(NSInteger)section {
  UIView* view = [self tableView:tableView viewForFooterInSection:section];
  if (view) {
    return XEMacFormViewHeight(tableView, view);
  }
  if ([self xe_macFormTitleOfSection:section footer:YES table:tableView].length) {
    return UITableViewAutomaticDimension;
  }
  return XEMacFormEmptyFooterHeight();
}

- (UIContextMenuConfiguration*)tableView:(UITableView*)tableView
    contextMenuConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath
                                        point:(CGPoint __unused)point {
  SEL swipe_actions = @selector(tableView:trailingSwipeActionsConfigurationForRowAtIndexPath:);
  if (![self respondsToSelector:swipe_actions]) {
    return nil;
  }
  return XEContextMenuForSwipeActions(
      tableView, indexPath,
      [self tableView:tableView trailingSwipeActionsConfigurationForRowAtIndexPath:indexPath]);
}

- (void)setGlassStyle:(BOOL)glass_style {
  glassStyle = glass_style && !xe_host_is_mac();
}

- (void)viewDidLoad {
  [super viewDidLoad];
  // Dragging the list puts the keyboard away, as in Settings.
  self.tableView.keyboardDismissMode = UIScrollViewKeyboardDismissModeInteractive;
  if (xe_host_is_mac() && !self.macKeepsTableLayout) {
    // The form's own gaps (ios_mac_form.h): none of UIKit's above each group title, and margins
    // the page sets (XEMacFormLayoutTable) rather than the system's minimum.
    self.viewRespectsSystemMinimumLayoutMargins = NO;
    self.tableView.sectionHeaderTopPadding = 0.0;
    self.tableView.estimatedSectionHeaderHeight = 28.0;
    self.tableView.estimatedSectionFooterHeight = 20.0;
    // Rows scrolled down end at the sheet's button bar with an edge, not cut off by it.
    self.tableView.bottomEdgeEffect.style = UIScrollEdgeEffectStyle.hardStyle;
  }
  if (self.glassStyle) {
    self.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
    self.tableView.backgroundColor = [UIColor clearColor];
    self.tableView.separatorColor = [XeniaTheme glassHairline];
  }
}

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  XEFitMacTableTop(self.tableView);
  XEApplySheetHeader(self);
  XEAttachFormCommit(self);
  if (self.glassStyle) {
    // Glass rows sit on the art wash, never on a flat sheet.
    XEUseArtWash(self);
  }
  XEInstallArtWashIfNeeded(self);
  id<UIViewControllerTransitionCoordinator> coordinator = self.transitionCoordinator;
  if (!self.isMovingToParentViewController && coordinator && XEIsInGlassCard(self)) {
    // Back from a pushed page, UIKit lays the section headers out mid-pop a few points too tall,
    // and the card would keep that. Size them again once the pop lands.
    UITableView* table = self.tableView;
    [coordinator animateAlongsideTransition:nil
                                 completion:^(id<UIViewControllerTransitionCoordinatorContext> c) {
                                   if (c.isCancelled) {
                                     return;
                                   }
                                   // Only fresh header views measure right; the reused ones
                                   // keep the mid-pop height.
                                   [UIView performWithoutAnimation:^{
                                     [table reloadData];
                                     [table layoutIfNeeded];
                                   }];
                                   XEFitGlassCardToTable(self);
                                 }];
  }
  XEFitGlassCardToTable(self);
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  XEUpdateSafeAreaClose(self);
  XEFitMacTableTop(self.tableView);
  XEFitGlassCardToTable(self);
  if (!self.macKeepsTableLayout) {
    XEMacFormLayoutTable(self.tableView);
    // The first title was measured before the page put its header view in: measure it again.
    NSNumber* first = objc_getAssociatedObject(self, &kXEMacFormFirstGapKey);
    if (xe_host_is_mac() && first &&
        first.boolValue != XEMacFormIsFirstSection(self.tableView, 0)) {
      objc_setAssociatedObject(self, &kXEMacFormFirstGapKey, nil, OBJC_ASSOCIATION_ASSIGN);
      [self.tableView reloadData];
    }
  }
  // A Mac sheet is as tall as its rows (a page of the Settings sheet keeps the sheet's size).
  if (XEIsMacSheetPage(self) && !self.macKeepsSheetSize) {
    XEFitMacSheetToTable(self, 0.0);
  }
}

- (void)viewWillDisappear:(BOOL)animated {
  [super viewWillDisappear:animated];
  // The keyboard goes down with the page, not after it.
  [self.view endEditing:YES];
  XEFormCommitWillDisappear(self);
}

- (void)viewDidDisappear:(BOOL)animated {
  [super viewDidDisappear:animated];
  XEDetachFormCommit(self);
}

- (void)tableView:(UITableView* __unused)tableView
      willDisplayCell:(UITableViewCell*)cell
    forRowAtIndexPath:(NSIndexPath* __unused)indexPath {
  // A cell the page made clear on purpose (a heading drawn as a row) stays clear.
  if (self.glassStyle &&
      !(cell.backgroundColor && CGColorGetAlpha(cell.backgroundColor.CGColor) == 0.0)) {
    cell.backgroundColor = [XeniaTheme glassGroupFill];
  }
}

// Group titles as drawn: 13 pt semibold in the secondary colour, in sentence case.
- (void)tableView:(UITableView* __unused)tableView
    willDisplayHeaderView:(UIView*)view
               forSection:(NSInteger __unused)section {
  if (![view isKindOfClass:[UITableViewHeaderFooterView class]]) {
    return;
  }
  UITableViewHeaderFooterView* header = (UITableViewHeaderFooterView*)view;
  // The Mac form's own titles (ios_mac_form.h) are drawn already.
  if ([header.reuseIdentifier isEqualToString:@"XeniaMacFormText"]) {
    return;
  }
  // A Mac's are System Settings' group titles: the Mac's Headline (13 pt bold) in the label colour.
  const BOOL mac = xe_host_is_mac();
  UIFont* font = mac ? xe_text_style_font(UIFontTextStyleHeadline)
                     : xe_form_font(UIFontTextStyleFootnote, 13.0, UIFontWeightSemibold);
  UIColor* color = mac ? [UIColor labelColor] : [XeniaTheme textSecondary];
  id configuration = header.contentConfiguration;
  if (![configuration isKindOfClass:[UIListContentConfiguration class]]) {
    // A title from titleForHeaderInSection: shows in the legacy label.
    header.textLabel.font = font;
    header.textLabel.textColor = color;
    return;
  }
  UIListContentConfiguration* content = [[configuration copy] autorelease];
  content.textProperties.font = font;
  content.textProperties.color = color;
  content.textProperties.transform = UIListContentTextTransformNone;
  header.contentConfiguration = content;
}

// A footer's text at the iOS size on a Mac (xe_table_footer_view); nil, UIKit's own footer, on
// iPhone and iPad. A page with footer views of its own returns super's for the other sections.
- (UIView*)tableView:(UITableView*)tableView viewForFooterInSection:(NSInteger)section {
  id<UITableViewDataSource> source = tableView.dataSource;
  if (!xe_host_is_mac() || ![source respondsToSelector:@selector(tableView:
                                                           titleForFooterInSection:)]) {
    return nil;
  }
  return xe_table_footer_view(tableView, [source tableView:tableView
                                             titleForFooterInSection:section]);
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return UIInterfaceOrientationMaskAll;
}

- (UIInterfaceOrientation)preferredInterfaceOrientationForPresentation {
  return xe_current_interface_orientation(self.view);
}

@end

@implementation XESheetViewController

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  XEApplySheetHeader(self);
  XEAttachFormCommit(self);
  XEInstallArtWashIfNeeded(self);
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  XEUpdateSafeAreaClose(self);
}

- (void)viewWillDisappear:(BOOL)animated {
  [super viewWillDisappear:animated];
  XEFormCommitWillDisappear(self);
}

- (void)viewDidDisappear:(BOOL)animated {
  [super viewDidDisappear:animated];
  XEDetachFormCommit(self);
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return UIInterfaceOrientationMaskAll;
}

- (UIInterfaceOrientation)preferredInterfaceOrientationForPresentation {
  return xe_current_interface_orientation(self.view);
}

@end

UIImage* XERowSymbolImage(NSString* symbol, UIColor* state_color) {
  // A bare 22-pt symbol, centred in a fixed 29-pt box so every row's text starts at the same
  // place. White 85% unless the row carries a state (destructive, warning, the mint accent).
  // On a Mac a 15-pt symbol in a 20-pt box, the size of System Settings' row icons, drawn as a
  // template so it takes the row's tint in light and dark alike.
  static NSCache<NSString*, UIImage*>* cache = [[NSCache alloc] init];
  const BOOL mac = xe_host_is_mac();
  const BOOL template_image = mac && !state_color;
  if (template_image) {
    state_color = [UIColor blackColor];  // Only the alpha counts in a template.
  }
  UIColor* color = state_color ?: [UIColor colorWithWhite:1.0 alpha:0.85];
  CGFloat r = 0, g = 0, b = 0, a = 0;
  [color getRed:&r green:&g blue:&b alpha:&a];
  NSString* key = [NSString
      stringWithFormat:@"%@|%.3f|%.3f|%.3f|%.3f|%d", symbol, r, g, b, a, (int)template_image];
  if (UIImage* cached = [cache objectForKey:key]) {
    return cached;
  }
  const CGFloat side = mac ? 20.0 : 29.0;
  const CGFloat glyph_max = mac ? 16.0 : 22.0;
  UIImage* source =
      [UIImage systemImageNamed:symbol
              withConfiguration:[UIImageSymbolConfiguration
                                    configurationWithPointSize:mac ? 13.0 : 19.0
                                                        weight:UIImageSymbolWeightMedium]]
          ?: [UIImage imageNamed:symbol];
  UIImage* glyph = [source imageWithTintColor:color
                                renderingMode:UIImageRenderingModeAlwaysOriginal];
  UIGraphicsImageRenderer* renderer =
      [[[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(side, side)] autorelease];
  UIImage* image = [renderer imageWithActions:^(UIGraphicsImageRendererContext* __unused context) {
    if (glyph) {
      // Fit wide symbols inside the box.
      CGSize size = glyph.size;
      const CGFloat scale = MIN(1.0, glyph_max / MAX(size.width, size.height));
      size = CGSizeMake(size.width * scale, size.height * scale);
      [glyph drawInRect:CGRectMake((side - size.width) * 0.5, (side - size.height) * 0.5,
                                   size.width, size.height)];
    }
  }];
  image = [image imageWithRenderingMode:template_image ? UIImageRenderingModeAlwaysTemplate
                                                       : UIImageRenderingModeAlwaysOriginal];
  [cache setObject:image forKey:key];
  return image;
}

@implementation XEStatusHeaderView {
  UIView* dot_;
  UILabel* title_label_;
  UILabel* detail_label_;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if (!(self = [super initWithFrame:frame])) {
    return nil;
  }
  // A Mac's status reads as System Settings' does: an 8-pt dot and a 13-pt bold line (the
  // Mac headline) over a secondary detail line, not a 22-pt headline.
  const BOOL mac = xe_host_is_mac();
  const CGFloat dot_size = mac ? 8.0 : 12.0;
  dot_ = [[UIView alloc] init];
  dot_.translatesAutoresizingMaskIntoConstraints = NO;
  dot_.layer.cornerRadius = dot_size * 0.5;
  dot_.backgroundColor = [XeniaTheme textMuted];
  [NSLayoutConstraint activateConstraints:@[
    [dot_.widthAnchor constraintEqualToConstant:dot_size],
    [dot_.heightAnchor constraintEqualToConstant:dot_size],
  ]];
  title_label_ = [[UILabel alloc] init];
  title_label_.font = mac ? xe_scaled_system_font(UIFontTextStyleHeadline, 17.0, UIFontWeightBold)
                          : xe_form_font(UIFontTextStyleTitle1, 28.0, UIFontWeightBold);
  title_label_.adjustsFontForContentSizeCategory = YES;
  title_label_.textColor = [XeniaTheme textPrimary];
  title_label_.numberOfLines = 0;
  title_label_.accessibilityTraits = UIAccessibilityTraitHeader;
  UIStackView* headline =
      [[[UIStackView alloc] initWithArrangedSubviews:@[ dot_, title_label_ ]] autorelease];
  headline.alignment = UIStackViewAlignmentCenter;
  headline.spacing = mac ? 7.0 : 10.0;
  detail_label_ = [[UILabel alloc] init];
  detail_label_.font = xe_form_font(UIFontTextStyleSubheadline, 15.0, UIFontWeightRegular);
  detail_label_.adjustsFontForContentSizeCategory = YES;
  detail_label_.textColor = [XeniaTheme textSecondary];
  detail_label_.numberOfLines = 0;
  UIStackView* column =
      [[[UIStackView alloc] initWithArrangedSubviews:@[ headline, detail_label_ ]] autorelease];
  column.axis = UILayoutConstraintAxisVertical;
  column.alignment = UIStackViewAlignmentLeading;
  column.spacing = 4.0;
  column.translatesAutoresizingMaskIntoConstraints = NO;
  [self addSubview:column];
  [NSLayoutConstraint activateConstraints:@[
    // A Mac's page has its first line as far under the bar as the group titles of the others.
    [column.topAnchor constraintEqualToAnchor:self.topAnchor
                                     constant:xe_host_is_mac() ? 10.0 : 4.0],
    [column.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-6.0],
    [column.leadingAnchor constraintEqualToAnchor:self.layoutMarginsGuide.leadingAnchor],
    [column.trailingAnchor constraintEqualToAnchor:self.layoutMarginsGuide.trailingAnchor],
  ]];
  return self;
}

- (void)dealloc {
  [dot_ release];
  [title_label_ release];
  [detail_label_ release];
  [super dealloc];
}

- (UIView*)dot {
  return dot_;
}

- (UILabel*)titleLabel {
  return title_label_;
}

- (UILabel*)detailLabel {
  return detail_label_;
}

- (void)fitAsHeaderOfTable:(UITableView*)table {
  // The table sizes its header from the header's frame: fit it to the width it has, lined up
  // with the groups' text.
  const CGFloat width = CGRectGetWidth(table.bounds);
  detail_label_.hidden = detail_label_.text.length == 0;
  if (xe_host_is_mac()) {
    // A Mac's page runs under the sidebar beside it, and its safe area is the part beside the
    // sidebar: the table's margins already hold it, so the header's own mustn't add it again.
    // In line with the group titles.
    self.insetsLayoutMarginsFromSafeArea = NO;
    self.layoutMargins = UIEdgeInsetsMake(0, table.layoutMargins.left + kXEMacFormRowInset, 0,
                                          table.layoutMargins.right + kXEMacFormRowInset);
  } else {
    self.layoutMargins =
        UIEdgeInsetsMake(0, table.layoutMargins.left + 4.0, 0, table.layoutMargins.right);
  }
  const CGFloat height =
      [self systemLayoutSizeFittingSize:CGSizeMake(width, UILayoutFittingCompressedSize.height)
          withHorizontalFittingPriority:UILayoutPriorityRequired
                verticalFittingPriority:UILayoutPriorityFittingSizeLevel]
          .height;
  if (table.tableHeaderView != self || std::fabs(CGRectGetHeight(self.frame) - height) >= 0.5 ||
      std::fabs(CGRectGetWidth(self.frame) - width) >= 0.5) {
    self.frame = CGRectMake(0, 0, width, height);
    table.tableHeaderView = self;
  }
}

@end
