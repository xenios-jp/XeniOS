/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/game/window_ios.h"

#import "xenia/ui/ios/game/ios_metal_view.h"

#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "xenia/base/logging.h"
#include "xenia/ui/ios/game/surface_ios.h"
#include "xenia/ui/ios/app/windowed_app_context_ios.h"

namespace xe {
namespace ui {

namespace {
constexpr uint32_t kBaseDrawableHeight = 720;
constexpr double kDefaultDrawableAspect = 16.0 / 9.0;
constexpr double kMaxDrawableHeight = 4096.0;

double GetUIViewDrawableAspect(UIView* view, CGRect bounds) {
  if ([view respondsToSelector:@selector(xeniaDrawableAspectRatio)]) {
    const CGFloat configured_aspect =
        [(XeniaMetalView*)view xeniaDrawableAspectRatio];
    if (std::isfinite(static_cast<double>(configured_aspect)) &&
        configured_aspect > 0.0) {
      return static_cast<double>(configured_aspect);
    }
  }

  double aspect = static_cast<double>(bounds.size.width) /
                  std::max(1.0, static_cast<double>(bounds.size.height));
  if (!std::isfinite(aspect) || aspect <= 0.0) {
    aspect = kDefaultDrawableAspect;
  }
  return aspect;
}

bool GetUIViewFixedDrawableSize(UIView* view, uint32_t& width_out,
                                uint32_t& height_out) {
  if (!view) {
    width_out = 0;
    height_out = 0;
    return false;
  }
  CGRect bounds = view.bounds;
  if (CGRectIsEmpty(bounds)) {
    width_out = 0;
    height_out = 0;
    return false;
  }
  const double aspect = GetUIViewDrawableAspect(view, bounds);
  uint32_t drawable_height = kBaseDrawableHeight;
  if ([view respondsToSelector:@selector(xeniaDrawableHeight)]) {
    const double configured_height =
        static_cast<double>([(XeniaMetalView*)view xeniaDrawableHeight]);
    if (std::isfinite(configured_height) && configured_height >= 1.0) {
      drawable_height = uint32_t(std::llround(configured_height));
    }
  }
  double width = drawable_height * aspect;
  double height = drawable_height;
  if (aspect < kDefaultDrawableAspect) {
    // A shape narrower than 16:9 keeps the 720p-class width, not 720 rows: at
    // 720 rows an upright phone's picture would be about 330 pixels wide.
    // Never wider than the view has pixels for.
    CGFloat scale = view.window.screen.nativeScale;
    if (scale <= 0.0) {
      scale = view.contentScaleFactor > 0.0 ? view.contentScaleFactor : 1.0;
    }
    const double view_width = static_cast<double>(bounds.size.width * scale);
    width = std::max(width, std::min(drawable_height * kDefaultDrawableAspect, view_width));
    height = width / aspect;
    if (height > kMaxDrawableHeight) {
      width *= kMaxDrawableHeight / height;
      height = kMaxDrawableHeight;
    }
  }
  width_out = std::max<uint32_t>(1, uint32_t(std::llround(width)));
  height_out = std::max<uint32_t>(1, uint32_t(std::llround(height)));
  return true;
}

// USB HID keyboard usages (UIKeyboardHIDUsage) as Windows virtual keys, which the keyboard input
// driver's bindings name. Keys without a virtual key are left out.
VirtualKey VirtualKeyFromHIDUsage(uint16_t usage) {
  if (usage >= 0x04 && usage <= 0x1D) {  // A to Z.
    return VirtualKey(uint16_t(VirtualKey::kA) + (usage - 0x04));
  }
  if (usage >= 0x1E && usage <= 0x26) {  // 1 to 9.
    return VirtualKey(uint16_t(VirtualKey::k1) + (usage - 0x1E));
  }
  if (usage >= 0x3A && usage <= 0x45) {  // F1 to F12.
    return VirtualKey(uint16_t(VirtualKey::kF1) + (usage - 0x3A));
  }
  if (usage >= 0x59 && usage <= 0x61) {  // Keypad 1 to 9.
    return VirtualKey(uint16_t(VirtualKey::kNumpad1) + (usage - 0x59));
  }
  static constexpr std::pair<uint16_t, VirtualKey> kOtherKeys[] = {
      {0x27, VirtualKey::k0},        {0x28, VirtualKey::kReturn},
      {0x29, VirtualKey::kEscape},   {0x2A, VirtualKey::kBack},
      {0x2B, VirtualKey::kTab},      {0x2C, VirtualKey::kSpace},
      {0x2D, VirtualKey::kOemMinus}, {0x2E, VirtualKey::kOemPlus},
      {0x2F, VirtualKey::kOem4},     {0x30, VirtualKey::kOem6},
      {0x31, VirtualKey::kOem5},     {0x33, VirtualKey::kOem1},
      {0x34, VirtualKey::kOem7},     {0x35, VirtualKey::kOem3},
      {0x36, VirtualKey::kOemComma}, {0x37, VirtualKey::kOemPeriod},
      {0x38, VirtualKey::kOem2},     {0x39, VirtualKey::kCapital},
      {0x49, VirtualKey::kInsert},   {0x4A, VirtualKey::kHome},
      {0x4B, VirtualKey::kPrior},    {0x4C, VirtualKey::kDelete},
      {0x4D, VirtualKey::kEnd},      {0x4E, VirtualKey::kNext},
      {0x4F, VirtualKey::kRight},    {0x50, VirtualKey::kLeft},
      {0x51, VirtualKey::kDown},     {0x52, VirtualKey::kUp},
      {0x54, VirtualKey::kDivide},   {0x55, VirtualKey::kMultiply},
      {0x56, VirtualKey::kSubtract}, {0x57, VirtualKey::kAdd},
      {0x58, VirtualKey::kReturn},  // Keypad Enter.
      {0x62, VirtualKey::kNumpad0},  {0x63, VirtualKey::kDecimal},
      {0x64, VirtualKey::kOem102},   {0xE0, VirtualKey::kLControl},
      {0xE1, VirtualKey::kLShift},   {0xE2, VirtualKey::kLMenu},
      {0xE3, VirtualKey::kLWin},     {0xE4, VirtualKey::kRControl},
      {0xE5, VirtualKey::kRShift},   {0xE6, VirtualKey::kRMenu},
      {0xE7, VirtualKey::kRWin},
  };
  for (const auto& [key_usage, virtual_key] : kOtherKeys) {
    if (key_usage == usage) {
      return virtual_key;
    }
  }
  return VirtualKey::kNone;
}
}  // namespace

std::unique_ptr<Window> Window::Create(WindowedAppContext& app_context,
                                       const std::string_view title, uint32_t desired_logical_width,
                                       uint32_t desired_logical_height) {
  auto window = std::make_unique<iOSWindow>(app_context, title, desired_logical_width,
                                            desired_logical_height);
  return window;
}

iOSWindow::iOSWindow(WindowedAppContext& app_context, const std::string_view title,
                     uint32_t desired_logical_width, uint32_t desired_logical_height)
    : Window(app_context, title, desired_logical_width, desired_logical_height) {}

iOSWindow::~iOSWindow() {
  EnterDestructor();
  TeardownDisplayLink();
}

void iOSWindow::SetNativeView(UIView* view, UIViewController* view_controller) {
  view_ = view;
  view_controller_ = view_controller;
}

UIScreen* iOSWindow::GetViewScreen() const {
  if (view_ && view_.window && view_.window.windowScene) {
    return view_.window.windowScene.screen;
  }
  return nil;
}

void iOSWindow::FollowViewScreenFromUIThread() {
  if (!display_link_) {
    return;
  }
  UIScreen* screen = GetViewScreen();
  if (!screen || screen == display_link_screen_ || display_link_screen_change_pending_) {
    return;
  }
  // The game view moved to another screen (an external display, or an iPad
  // window dragged across with Stage Manager). A display link stays on the
  // screen it was made for, so make a new one for this screen's refresh. Do it
  // outside the current call, which may come from the display link target.
  display_link_screen_change_pending_ = true;
  dispatch_async(dispatch_get_main_queue(), ^{
    display_link_screen_change_pending_ = false;
    if (!display_link_) {
      return;
    }
    UIScreen* new_screen = GetViewScreen();
    if (!new_screen || new_screen == display_link_screen_) {
      return;
    }
    TeardownDisplayLink();
    SetupDisplayLink();
    XELOGI("iOSWindow: display link moved to a {}x{} screen at up to {} Hz",
           static_cast<uint32_t>(new_screen.nativeBounds.size.width),
           static_cast<uint32_t>(new_screen.nativeBounds.size.height),
           static_cast<int>(new_screen.maximumFramesPerSecond));
  });
}

void iOSWindow::HandleSizeChange() {
  FollowViewScreenFromUIThread();
  uint32_t width = 0;
  uint32_t height = 0;
  if (!GetUIViewFixedDrawableSize(view_, width, height)) {
    return;
  }

  WindowDestructionReceiver destruction_receiver(this);
  OnActualSizeUpdate(width, height, destruction_receiver);
}

void iOSWindow::HandleKey(uint16_t hid_usage, bool down, bool shift, bool ctrl, bool alt) {
  const VirtualKey virtual_key = VirtualKeyFromHIDUsage(hid_usage);
  if (virtual_key == VirtualKey::kNone) {
    return;
  }
  WindowDestructionReceiver destruction_receiver(this);
  if (down) {
    const bool prev_state = !keys_down_.insert(virtual_key).second;
    KeyEvent e(this, virtual_key, 1, prev_state, shift, ctrl, alt, false);
    OnKeyDown(e, destruction_receiver);
  } else if (keys_down_.erase(virtual_key)) {
    KeyEvent e(this, virtual_key, 0, true, shift, ctrl, alt, false);
    OnKeyUp(e, destruction_receiver);
  }
}

void iOSWindow::HandleFocusChange(bool has_focus) {
  if (!has_focus) {
    keys_down_.clear();
  }
  WindowDestructionReceiver destruction_receiver(this);
  OnFocusUpdate(has_focus, destruction_receiver);
}

void iOSWindow::TriggerPaint() {
  paint_request_pending_.store(false, std::memory_order_release);
  OnPaint();
}

void iOSWindow::SetGuestDisplayRefreshCapFromUIThread(bool capped) {
  guest_display_refresh_capped_ = capped;
  ApplyDisplayLinkFrameRateRangeFromUIThread();
  // The view has the screen's own pixels while MetalFX is on, which a patch of
  // the title that has just started may have turned on.
  [view_controller_.view setNeedsLayout];
}

bool iOSWindow::OpenImpl() {
  auto& ios_context = static_cast<IOSWindowedAppContext&>(app_context());
  view_ = ios_context.metal_view();
  view_controller_ = ios_context.view_controller();

  if (!view_) {
    XELOGE("iOSWindow::OpenImpl: No Metal view available from app context");
    return false;
  }

  // On iOS, the window is always effectively fullscreen.
  OnDesiredFullscreenUpdate(true);

  // Report initial monitor info.
  {
    MonitorUpdateEvent monitor_event(this, true, true);
    OnMonitorUpdate(monitor_event);
  }

  CGRect bounds = [view_ bounds];
  CGFloat scale = [view_ contentScaleFactor];
  uint32_t width = 0;
  uint32_t height = 0;
  if (!GetUIViewFixedDrawableSize(view_, width, height)) {
    XELOGE("iOSWindow::OpenImpl: Metal view has no drawable area");
    return false;
  }
  {
    WindowDestructionReceiver destruction_receiver(this);
    OnActualSizeUpdate(width, height, destruction_receiver);
    if (destruction_receiver.IsWindowDestroyed()) {
      return true;
    }
  }

  // Report initial focus (iOS app is always in focus when visible).
  {
    WindowDestructionReceiver destruction_receiver(this);
    OnFocusUpdate(true, destruction_receiver);
    if (destruction_receiver.IsWindowDestroyed()) {
      return true;
    }
  }

  SetupDisplayLink();

  XELOGI("iOSWindow: Opened ({}x{} drawable, view_bounds={}x{} @ {:.0f}x scale)", width, height,
         static_cast<uint32_t>(bounds.size.width), static_cast<uint32_t>(bounds.size.height),
         scale);
  return true;
}

void iOSWindow::RequestCloseImpl() {
  // iOS apps don't close windows in the traditional sense.
  // Signal the close lifecycle for proper cleanup.
  WindowDestructionReceiver destruction_receiver(this);
  OnBeforeClose(destruction_receiver);
  if (destruction_receiver.IsWindowDestroyed()) {
    return;
  }
  TeardownDisplayLink();
  OnAfterClose();
}

uint32_t iOSWindow::GetLatestDpiImpl() const {
  if (view_) {
    // iOS points are 1/163 of an inch at 1x scale.
    // Standard DPI: 163 * scale factor.
    CGFloat scale = [view_ contentScaleFactor];
    return static_cast<uint32_t>(163.0 * scale);
  }
  // Default: 2x Retina = 326 DPI.
  return 326;
}

void iOSWindow::ApplyNewFullscreen() {
  // iOS is always fullscreen. Update status bar/home indicator visibility.
  if (view_controller_) {
    [view_controller_ setNeedsStatusBarAppearanceUpdate];
    [view_controller_ setNeedsUpdateOfHomeIndicatorAutoHidden];
  }
}

std::unique_ptr<Surface> iOSWindow::CreateSurfaceImpl(Surface::TypeFlags allowed_types) {
  if (!view_) {
    return nullptr;
  }
  if (allowed_types & (1 << Surface::kTypeIndex_iOSUIView)) {
    return std::make_unique<iOSUIViewSurface>(view_);
  }
  return nullptr;
}

void iOSWindow::RequestPaintImpl() {
  // Painting is driven by CADisplayLink while the window is visible. Don't
  // enqueue extra immediate paints in that mode - they can pile up under fast
  // guest refresh and race CoreAnimation drawable lifetime tracking.
  if (display_link_driving_paint_.load(std::memory_order_acquire)) {
    return;
  }
  if (paint_request_pending_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!paint_request_pending_.exchange(false, std::memory_order_acq_rel)) {
      return;
    }
    OnPaint();
  });
}

void iOSWindow::ApplyDisplayLinkFrameRateRangeFromUIThread() {
  if (!display_link_) {
    return;
  }
  UIScreen* screen = GetViewScreen();
  if (!screen) {
    screen = UIScreen.mainScreen;
  }
  const float screen_max_fps =
      screen ? static_cast<float>(screen.maximumFramesPerSecond) : 60.0f;
  const float maximum_fps = std::max(30.0f, screen_max_fps);
  const float capped_fps = std::min(60.0f, maximum_fps);
  const float preferred_fps =
      guest_display_refresh_capped_ ? capped_fps : maximum_fps;
  const float maximum_range_fps =
      guest_display_refresh_capped_ ? capped_fps : maximum_fps;
  display_link_.preferredFrameRateRange =
      CAFrameRateRangeMake(capped_fps, maximum_range_fps, preferred_fps);
}

}  // namespace ui
}  // namespace xe

// Helper Objective-C class for display link callback.
// Must be at global scope (ObjC declarations cannot appear inside C++
// namespaces).
@interface XeniaDisplayLinkTarget : NSObject {
  xe::ui::iOSWindow* _window;
  CADisplayLink* _displayLink;
  // Set only when the background transition is what paused the link, so
  // becoming active again never resumes a link something else paused (the
  // emulation pause itself runs at the GPU worker and guest scheduler, see
  // xenia_main_ios.mm, and leaves the link alone).
  BOOL _pausedForBackground;
}
- (instancetype)initWithWindow:(xe::ui::iOSWindow*)window;
- (void)displayLinkFired:(CADisplayLink*)link;
- (void)setDisplayLink:(CADisplayLink*)link;
- (void)startObservingLifecycle;
- (void)stopObservingLifecycle;
@end

@implementation XeniaDisplayLinkTarget
- (instancetype)initWithWindow:(xe::ui::iOSWindow*)window {
  if (self = [super init]) {
    _window = window;
    _displayLink = nil;
    _pausedForBackground = NO;
  }
  return self;
}

- (void)setDisplayLink:(CADisplayLink*)link {
  _displayLink = link;
}

- (void)displayLinkFired:(CADisplayLink*)link {
  if (_window) {
    _window->TriggerPaint();
  }
}

- (void)startObservingLifecycle {
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(appWillResignActive:)
                                               name:UIApplicationWillResignActiveNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(appDidBecomeActive:)
                                               name:UIApplicationDidBecomeActiveNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(appDidEnterBackground:)
                                               name:UIApplicationDidEnterBackgroundNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(appWillEnterForeground:)
                                               name:UIApplicationWillEnterForegroundNotification
                                             object:nil];
}

- (void)stopObservingLifecycle {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)appWillResignActive:(NSNotification*)notification {
  // Transient resign-active transitions can happen while remaining visible
  // (for example around debugger / system overlays), so don't pause here.
  XELOGI("iOS lifecycle: app resigned active");
  // The game keeps running; only the keyboard lets go.
  if (_window) {
    _window->HandleFocusChange(false);
  }
}

- (void)appDidBecomeActive:(NSNotification*)notification {
  // Resume the display link when the app returns to foreground.
  if (_displayLink && _pausedForBackground) {
    _displayLink.paused = NO;
  }
  _pausedForBackground = NO;
  // Notify the window of potential size changes (e.g. split-view transitions).
  if (_window) {
    _window->HandleSizeChange();
    _window->HandleFocusChange(true);
  }
  XELOGI("iOS lifecycle: display link resumed (app became active)");
}

- (void)appDidEnterBackground:(NSNotification*)notification {
  // Pause rendering only once the app is actually backgrounded.
  if (_displayLink && !_displayLink.paused) {
    _displayLink.paused = YES;
    _pausedForBackground = YES;
  }
  XELOGI("iOS lifecycle: display link paused (app entered background)");
}

- (void)appWillEnterForeground:(NSNotification*)notification {
  XELOGI("iOS lifecycle: app will enter foreground");
}

- (void)dealloc {
  [self stopObservingLifecycle];
  [super dealloc];
}
@end

static XeniaDisplayLinkTarget* g_display_link_target = nil;

namespace xe {
namespace ui {

void iOSWindow::SetupDisplayLink() {
  if (display_link_) {
    return;
  }

  g_display_link_target = [[XeniaDisplayLinkTarget alloc] initWithWindow:this];
  UIScreen* screen = GetViewScreen();
  if (screen && screen != UIScreen.mainScreen) {
    // An external display: pace to its refresh, not the device's.
    display_link_ = [screen displayLinkWithTarget:g_display_link_target
                                         selector:@selector(displayLinkFired:)];
  } else {
    display_link_ = [CADisplayLink displayLinkWithTarget:g_display_link_target
                                                selector:@selector(displayLinkFired:)];
  }
  display_link_screen_ = screen;
  // The display link retains its target until it is invalidated, so drop the
  // creation reference. g_display_link_target stays valid until
  // TeardownDisplayLink invalidates the link.
  [g_display_link_target release];
  [g_display_link_target setDisplayLink:display_link_];
  // Keep presenter pacing display-link driven, with the preferred refresh rate
  // following the guest display cap toggle.
  ApplyDisplayLinkFrameRateRangeFromUIThread();
  [display_link_ addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
  display_link_driving_paint_.store(true, std::memory_order_release);

  // Observe iOS lifecycle events to pause/resume display link.
  [g_display_link_target startObservingLifecycle];
}

void iOSWindow::TeardownDisplayLink() {
  if (g_display_link_target) {
    [g_display_link_target stopObservingLifecycle];
  }
  if (display_link_) {
    // Releases the target (and deallocates it, as nothing else holds it).
    [display_link_ invalidate];
    display_link_ = nil;
  }
  display_link_screen_ = nullptr;
  display_link_driving_paint_.store(false, std::memory_order_release);
  paint_request_pending_.store(false, std::memory_order_release);
  g_display_link_target = nil;
}

}  // namespace ui
}  // namespace xe
