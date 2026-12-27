/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_app_delegate.h"
#import "xenia/ui/ios/app/ios_external_display.h"

#include <dispatch/dispatch.h>
#include <objc/message.h>
#include <signal.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/ui/ios/gpu_lab/gpu_lab_ios.h"
#import "xenia/ui/ios/shared/ios_background_refresh.h"
#include "xenia/ui/metal/metal_frame_shaders.h"
#include "xenia/ui/windowed_app.h"

#import "xenia/ui/ios/app/ios_lifecycle_observer.h"
#import "xenia/ui/ios/app/ios_main_menu.h"
#import "xenia/ui/ios/app/ios_main_view_controller.h"
#import "xenia/ui/ios/app/ios_main_window.h"
#import "xenia/ui/ios/app/windowed_app_context_ios.h"
#import "xenia/ui/ios/game/ios_metal_view.h"
#import "xenia/ui/ios/launcher/ios_game_library_store.h"
#import "xenia/ui/ios/launcher/ios_storage.h"
#import "xenia/ui/ios/shared/ios_crash_reporting.h"
#import "xenia/ui/ios/shared/ios_diagnostics.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_network_status.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

DECLARE_path(log_file);
DECLARE_bool(log_to_stdout);
DECLARE_path(target);

namespace {

// The process's arguments for the option parser: on a Mac, those it was started with, as the
// desktop app takes them (--cvar=value options and a game to run). Single-dash arguments are
// never the app's (it has no short options): they are what macOS, Finder and Xcode add, such as
// -psn_0_1234 or user-defaults overrides like -NSDocumentRevisionsDebugMode YES, which the parser
// would reject. Those go, with the value that follows them. iOS apps get theirs from the config
// file alone.
std::vector<std::string> LaunchArguments() {
  NSArray<NSString*>* process_arguments = NSProcessInfo.processInfo.arguments;
  std::vector<std::string> arguments = {process_arguments.firstObject.UTF8String ?: "xenios"};
  if (!xe_host_is_mac()) {
    return arguments;
  }
  for (NSUInteger i = 1; i < process_arguments.count; ++i) {
    NSString* argument = process_arguments[i];
    if ([argument hasPrefix:@"-"] && ![argument hasPrefix:@"--"]) {
      if (![argument hasPrefix:@"-psn_"] && i + 1 < process_arguments.count &&
          ![process_arguments[i + 1] hasPrefix:@"-"]) {
        ++i;
      }
      continue;
    }
    if (const char* utf8 = argument.UTF8String) {
      arguments.emplace_back(utf8);
    }
  }
  return arguments;
}

// Quits as AppKit's terminate: does: AppKit has UIKit run applicationWillTerminate: (the app's
// teardown) and then exits. UIKit itself has no call for it. terminate: waits in a nested event
// loop for UIKit's answer, which comes as a main-queue block, so it must run from the run loop
// and not from inside a main-queue block (the signal source): there it waits ~5 s and the app
// exits without its teardown.
// AppKit doesn't quit while a window has a sheet, and on a Mac every UIKit page or form sheet is
// one (Game Settings, say): they close first, without animation.
// One quit at a time: while terminate: waits, AppKit closes the windows and the Library scene's
// disconnect asks to quit again. A second terminate: inside the first one's wait exits at once,
// without applicationWillTerminate:, so static destructors ran under the emulator's live threads
// (the GPU frame limiter thread died on a destroyed mutex). terminate: returns only when the quit
// is cancelled; the next request quits again.
bool mac_quit_in_progress = false;

void QuitMacApp() {
  if (mac_quit_in_progress) {
    return;
  }
  mac_quit_in_progress = true;
  void (^terminate)(void) = ^{
    [NSTimer scheduledTimerWithTimeInterval:0
                                    repeats:NO
                                      block:^(NSTimer* __unused timer) {
                                        id application = [NSClassFromString(@"NSApplication")
                                            performSelector:@selector(sharedApplication)];
                                        [application performSelector:@selector(terminate:)
                                                          withObject:nil];
                                        mac_quit_in_progress = false;
                                      }];
  };
  UIViewController* root = UIApplication.sharedApplication.delegate.window.rootViewController;
  if (root.presentedViewController) {
    [root dismissViewControllerAnimated:NO completion:terminate];
  } else {
    terminate();
  }
}

// SIGTERM (kill, launchd, test scripts) and SIGINT (Control-C in a shell) quit through the same
// teardown as the Quit menu item. Taking them first also keeps SDL, which installs its own
// handlers only where none is set, from turning them into a quit event that nothing reads.
void HandleMacQuitSignals() {
  for (int signal_number : {SIGTERM, SIGINT}) {
    signal(signal_number, SIG_IGN);
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, signal_number, 0,
                                                      dispatch_get_main_queue());
    dispatch_source_set_event_handler(source, ^{
      XELOGI("iOS lifecycle: quitting on signal {}", signal_number);
      QuitMacApp();
    });
    dispatch_resume(source);
  }
}

}  // namespace

// The main menu's Settings… command (ios_main_menu.mm).
@interface XeniaViewController (AppDelegateSettingsCommand)
- (void)settingsCommand:(id)sender;
@end

@implementation XeniaAppDelegate {
  std::unique_ptr<xe::ui::IOSWindowedAppContext> app_context_;
  std::unique_ptr<xe::ui::WindowedApp> app_;
}

- (void)evaluateAutomaticStikDebugJITHandoffIfNeeded:(const char*)source_tag {
  if (!xe_host_needs_jit_helper()) {
    return;
  }
  XeniaViewController* view_controller = [self xeniaViewController];
  if (!view_controller) {
    XELOGW("iOS: Skipping automatic StikDebug handoff evaluation ({}) with no view controller",
           source_tag ? source_tag : "unknown");
    return;
  }
  XELOGI("iOS: Evaluating automatic StikDebug handoff ({})", source_tag ? source_tag : "unknown");
  [view_controller evaluateAutomaticStikDebugJITHandoffIfNeeded];
}

- (BOOL)application:(UIApplication*)application
    didFinishLaunchingWithOptions:(NSDictionary*)launchOptions {
  (void)application;
  // First, so --storage_root and the other options apply to everything below.
  std::vector<std::string> arguments = LaunchArguments();
  std::vector<char*> argv;
  for (std::string& argument : arguments) {
    argv.push_back(argument.data());
  }
  int argc = static_cast<int>(argv.size());
  char** argv_ptr = argv.data();
  cvar::ParseLaunchArguments(argc, argv_ptr, "[Path to .iso/.xex]", {"target"});
  if (xe_host_is_mac()) {
    HandleMacQuitSignals();
    // The quit Apple event (the Dock, logging out, scripts) quits the same way. AppKit sets its own
    // handler as launching finishes, so this one replaces it after that. NSAppleEventManager is
    // AppKit's (not in the iOS SDK), reached like NSApplication in QuitMacApp. The codes are
    // kCoreEventClass ('aevt') and kAEQuitApplication ('quit').
    dispatch_async(dispatch_get_main_queue(), ^{
      id manager = [NSClassFromString(@"NSAppleEventManager")
          performSelector:NSSelectorFromString(@"sharedAppleEventManager")];
      using SetEventHandler = void (*)(id, SEL, id, SEL, uint32_t, uint32_t);
      reinterpret_cast<SetEventHandler>(objc_msgSend)(
          manager, NSSelectorFromString(@"setEventHandler:andSelector:forEventClass:andEventID:"),
          self, @selector(handleQuitAppleEvent:withReplyEvent:), 0x61657674u, 0x71756974u);
    });
  }
  XeniaInstallMainMenu();
  // Before launching ends, as iOS requires: a closed app may be woken for it.
  xe_ios_background_refresh_register();
  xe_ios_network_status_start();
  xe_ios_storage_launch_maintenance();
  xe::ui::metal::MetalFrameShaders::Prepare();
  NSURL* launch_url = nil;
  if (launchOptions) {
    launch_url = [launchOptions objectForKey:UIApplicationLaunchOptionsURLKey];
  }
  if (launch_url) {
    XELOGI("iOS: launch URL deferred to scene bootstrap");
  }
  return YES;
}

- (BOOL)bootstrapApplicationWithWindow:(UIWindow*)window
                             launchURL:(NSURL*)launch_url
                             sourceTag:(const char*)source_tag {
  if (!window) {
    XELOGE("iOS: Cannot bootstrap app without a UIWindow");
    return NO;
  }
  UIWindow* previous_window = self.window;
  self.window = window;
  // One accent everywhere: bar buttons, checkmarks and switches use the XeniOS mint instead of
  // system blue and green.
  window.tintColor = [XeniaTheme accent];
  // A Mac's switches are the system's own, in its accent colour, as in System Settings.
  if (!xe_host_is_mac()) {
    [UISwitch appearance].onTintColor = [XeniaTheme accent];
  }
  if (app_) {
    UIViewController* existing_root = previous_window.rootViewController;
    if (!self.window.rootViewController && existing_root) {
      self.window.rootViewController = existing_root;
      [self.window makeKeyAndVisible];
    }
    if (launch_url) {
      [self handleExternalLaunchURL:launch_url sourceTag:source_tag ? source_tag : "bootstrap"];
    }
    [self
        evaluateAutomaticStikDebugJITHandoffIfNeeded:source_tag ? source_tag : "bootstrapExisting"];
    return YES;
  }

  // Create the app context.
  app_context_ = std::make_unique<xe::ui::IOSWindowedAppContext>();

  // Set up the UIKit window and view controller FIRST, so the Metal view
  // is available when the app initializes.
  XeniaViewController* vc = [[XeniaViewController alloc] init];
  self.window.rootViewController = XeniaNewMainWindowRootController(vc);
  [self.window makeKeyAndVisible];
  xe_request_current_orientation(vc);

  // Force layout so the Metal view is created.
  [vc.view layoutIfNeeded];

  // Store the Metal view and view controller in the app context for
  // iOSWindow to use.
  app_context_->set_metal_view(vc.metalView);
  app_context_->set_view_controller(vc);
  app_context_->set_touch_runtime_model([vc touchRuntimeModel]);
  vc.appContext = app_context_.get();
  app_context_->set_signin_ui_prompt_callback([vc](uint32_t user_index, uint32_t users_needed) {
    if ([NSThread isMainThread]) {
      [vc presentSystemSigninPromptForUserIndex:user_index usersNeeded:users_needed completion:nil];
      return true;
    }
    __block BOOL success = NO;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
      [vc presentSystemSigninPromptForUserIndex:user_index
                                    usersNeeded:users_needed
                                     completion:^(BOOL prompt_success) {
                                       success = prompt_success;
                                       dispatch_semaphore_signal(sem);
                                     }];
    });
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    dispatch_release(sem);
    return success ? true : false;
  });
  app_context_->set_achievements_ui_prompt_callback([vc](uint32_t user_index, uint32_t title_id) {
    if ([NSThread isMainThread]) {
      [vc presentAchievementsForUserIndex:user_index titleID:title_id completion:nil];
      return true;
    }
    __block BOOL success = NO;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
      [vc presentAchievementsForUserIndex:user_index
                                  titleID:title_id
                               completion:^(BOOL prompt_success) {
                                 success = prompt_success;
                                 dispatch_semaphore_signal(sem);
                               }];
    });
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    dispatch_release(sem);
    return success ? true : false;
  });
  app_context_->set_gamer_card_ui_prompt_callback([vc](uint32_t, uint64_t xuid) {
    if ([NSThread isMainThread]) {
      [vc presentGamerCardForXuid:xuid completion:nil];
      return true;
    }
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
      [vc presentGamerCardForXuid:xuid
                       completion:^{
                         dispatch_semaphore_signal(sem);
                       }];
    });
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    dispatch_release(sem);
    return true;
  });
  app_context_->set_online_panel_prompt_callback([vc](uint32_t) {
    if ([NSThread isMainThread]) {
      [vc presentOnlineSheetWithCompletion:nil];
      return true;
    }
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
      [vc presentOnlineSheetWithCompletion:^{
        dispatch_semaphore_signal(sem);
      }];
    });
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    dispatch_release(sem);
    return true;
  });
  app_context_->set_achievement_notification_callback(
      [vc](const xe::ui::AchievementNotificationPayload& payload) {
        if (!vc) {
          return false;
        }
        xe::ui::AchievementNotificationPayload payload_copy = payload;
        dispatch_async(dispatch_get_main_queue(), ^{
          [vc presentAchievementNotification:payload_copy];
        });
        return true;
      });
  app_context_->set_keyboard_prompt_callback(
      [vc](const std::string& title, const std::string& description,
           const std::string& default_text, size_t max_length, std::string* text_out,
           bool* cancelled_out) {
        if ([NSThread isMainThread]) {
          if (cancelled_out) {
            *cancelled_out = true;
          }
          return false;
        }
        __block BOOL cancelled = YES;
        __block NSString* typed_text = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        dispatch_async(dispatch_get_main_queue(), ^{
          [vc presentSystemKeyboardPromptWithTitle:ToNSString(title)
                                       description:ToNSString(description)
                                       defaultText:ToNSString(default_text)
                                         maxLength:max_length
                                        completion:^(BOOL prompt_cancelled, NSString* prompt_text) {
                                          cancelled = prompt_cancelled;
                                          typed_text = [(prompt_text ?: @"") copy];
                                          dispatch_semaphore_signal(sem);
                                        }];
        });
        dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
        dispatch_release(sem);
        if (text_out) {
          *text_out = std::string([typed_text UTF8String]);
        }
        if (cancelled_out) {
          *cancelled_out = cancelled ? true : false;
        }
        [typed_text release];
        return true;
      });
  app_context_->set_game_exited_callback([vc]() { [vc showLauncherOverlay]; });
  app_context_->set_game_launch_failed_callback([vc](const std::string& reason) {
    [vc presentGameLaunchFailureAlertWithMessage:ToNSString(reason)];
  });
  app_context_->set_game_stop_stuck_callback([vc]() { [vc presentGameStopStuckAlert]; });
  xe::ui::IOSLifecycleObserverInstall(app_context_.get());
  app_context_->set_profile_services_ready_callback([vc]() {
    dispatch_async(dispatch_get_main_queue(), ^{
      [vc refreshSignedInProfileUI];
    });
  });
  XELOGI("iOS: Metal view ready ({}x{})",
         static_cast<uint32_t>(vc.metalView.bounds.size.width * vc.metalView.contentScaleFactor),
         static_cast<uint32_t>(vc.metalView.bounds.size.height * vc.metalView.contentScaleFactor));

  // Create and initialize the Xenia app.
  app_ = xe::ui::GetWindowedAppCreator()(*app_context_);
  if (cvars::log_file.empty()) {
    cvars::log_file = xe_get_ios_documents_path() / "xenia.log";
  }
  // Keeps the previous session's log and notes how that session ended, so a crash can be
  // reported on this launch. Must run before the log file is opened.
  xe_ios_begin_session_log(cvars::log_file);
  // Launched by a JIT tool, stdout feeds that tool's live console, which renders every line.
  // A game's log keeps StikDebug busy until it stops serving JIT requests and iOS kills it for
  // CPU use, leaving the game stopped at its next one. The log file keeps everything;
  // XENIA_LOG_TO_STDOUT=1 (an Xcode scheme, say) mirrors it to stdout anyway. A Mac app has no
  // JIT tool and keeps --log_to_stdout as given, for a shell or a test script.
  if (xe_host_needs_jit_helper() && !getenv("XENIA_LOG_TO_STDOUT")) {
    cvars::log_to_stdout = false;
  }
  xe::InitializeLogging(app_->GetName());

  if (!app_->OnInitialize()) {
    XELOGE("iOS: App initialization failed");
    // After the scene's window is on screen.
    dispatch_async(dispatch_get_main_queue(), ^{
      xe_ios_present_init_failure_alert(
          vc, NSLocalizedString(
                  @"The emulator could not be initialized. Sharing the log helps find out why.",
                  @"Alert message when the emulator fails to initialize"));
    });
    return NO;
  }

  [vc refreshSignedInProfileUI];
  if (vc.appContext) {
    vc.appContext->LaunchGame(std::string());
    if (!cvars::target.empty()) {
      NSString* target = [NSString stringWithUTF8String:xe::path_to_utf8(cvars::target).c_str()];
      // After the scene's window is on screen.
      dispatch_async(dispatch_get_main_queue(), ^{
        [vc launchGameAtStartupPath:target];
      });
    }
  }

  {
    // Leftover copies of opened files; keep the one this launch is about to import.
    const std::filesystem::path keep_path =
        launch_url.isFileURL ? std::filesystem::path([launch_url.path UTF8String])
                             : std::filesystem::path();
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      xe::ui::CleanupIOSDocumentsInbox(keep_path);
    });
  }
  if (launch_url) {
    [self handleExternalLaunchURL:launch_url sourceTag:source_tag ? source_tag : "bootstrap"];
  }
  [self evaluateAutomaticStikDebugJITHandoffIfNeeded:source_tag ? source_tag : "bootstrapNew"];

  XELOGI("iOS: Application launched successfully");
  return YES;
}

- (void)handleQuitAppleEvent:(id __unused)event withReplyEvent:(id __unused)reply {
  XELOGI("iOS lifecycle: quitting on the quit Apple event");
  QuitMacApp();
}

- (void)quitCommand:(id __unused)sender {
  QuitMacApp();
}

// XeniOS > Settings… (⌘,) while the app has no key window: with the app inactive, or its windows
// minimised, the menu's responder chain starts at the application, whose next responder is this.
// The Library's controller decides, as it does when it is in the chain.
- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
  if (action == @selector(settingsCommand:)) {
    // iPhone and iPad: only the Library's controller in the chain.
    XeniaViewController* main = xe_host_is_mac() ? [self xeniaViewController] : nil;
    return main && [main canPerformAction:action withSender:sender];
  }
  return [super canPerformAction:action withSender:sender];
}

- (void)settingsCommand:(id)sender {
  [[self xeniaViewController] settingsCommand:sender];
}

- (XeniaViewController*)xeniaViewController {
  UIViewController* root_view_controller =
      XeniaMainWindowLibraryController(self.window.rootViewController);
  if ([root_view_controller isKindOfClass:[XeniaViewController class]]) {
    return (XeniaViewController*)root_view_controller;
  }
  return nil;
}

- (BOOL)handleExternalLaunchURL:(NSURL*)url sourceTag:(const char*)source_tag {
  if (!url) {
    return NO;
  }

  // Scheme and host only: file URLs and launch queries carry paths.
  XELOGI("iOS: Received app URL ({}) scheme={} host={}", source_tag ? source_tag : "unknown",
         url.scheme ? [url.scheme UTF8String] : "", url.host ? [url.host UTF8String] : "");

  XeniaViewController* view_controller = [self xeniaViewController];
  if (!view_controller) {
    XELOGW("iOS: Ignoring URL launch; root view controller unavailable");
    return NO;
  }

  // Files opened from Files/AirDrop go through the import flow (security scope,
  // copy or link, Inbox cleanup); xenios:// URLs keep the launch path.
  BOOL handled = url.isFileURL && [[url.pathExtension lowercaseString] isEqualToString:@"xtr"]
                     ? xe::app::GpuLabImportOpenedFrame(url, view_controller)
                 : url.isFileURL ? [view_controller handleOpenedFileURL:url]
                                 : [view_controller handleExternalLaunchURL:url];
  if (!handled) {
    XELOGW("iOS: URL launch was not handled");
  }
  return handled ? YES : NO;
}

- (BOOL)application:(UIApplication*)application
            openURL:(NSURL*)url
            options:(NSDictionary<UIApplicationOpenURLOptionsKey, id>*)options {
  (void)application;
  (void)options;
  return [self handleExternalLaunchURL:url sourceTag:"openURL"];
}

- (void)applicationDidBecomeActive:(UIApplication*)application {
  (void)application;
  [self evaluateAutomaticStikDebugJITHandoffIfNeeded:"applicationDidBecomeActive"];
}

- (UISceneConfiguration*)application:(UIApplication*)application
    configurationForConnectingSceneSession:(UISceneSession*)connectingSceneSession
                                   options:(UISceneConnectionOptions*)options {
  (void)application;
  (void)options;
  if ([connectingSceneSession.role
          isEqualToString:UIWindowSceneSessionRoleExternalDisplayNonInteractive]) {
    UISceneConfiguration* configuration =
        [[[UISceneConfiguration alloc] initWithName:@"External Display"
                                        sessionRole:connectingSceneSession.role] autorelease];
    configuration.delegateClass = [XeniaExternalDisplaySceneDelegate class];
    return configuration;
  }
  UISceneConfiguration* configuration =
      [[[UISceneConfiguration alloc] initWithName:@"Default Configuration"
                                      sessionRole:connectingSceneSession.role] autorelease];
  configuration.delegateClass = [XeniaSceneDelegate class];
  return configuration;
}

- (UIInterfaceOrientationMask)application:(UIApplication*)application
    supportedInterfaceOrientationsForWindow:(UIWindow*)window {
  // This replaces the Info.plist list, so keep its iPhone exclusion of upside-down portrait,
  // which Face ID iPhones don't support.
  UIInterfaceOrientationMask allowed =
      UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPhone
          ? UIInterfaceOrientationMaskAllButUpsideDown
          : UIInterfaceOrientationMaskAll;
  UIViewController* root = window.rootViewController;
  if (root) {
    return [root supportedInterfaceOrientations] & allowed;
  }
  return allowed;
}

- (void)applicationWillTerminate:(UIApplication*)application {
  // Arm the final deadline before touching the logger. The earlier teardown
  // deadline can report a stall, but this one must work even if logging stalls.
  xe_ios_exit_after(std::chrono::seconds(4), nullptr, nullptr);
  XELOGI("iOS lifecycle: applicationWillTerminate");
  xe_ios_diagnostics_note_lifecycle(XeIOSEventWillTerminate);
  xe::ui::IOSLifecycleObserverRemove();
  // The app and its context stay allocated until the process exits: on a Mac, AppKit runs the
  // main run loop for a while after this returns, and timers that hold them (controller
  // navigation, Live friends) still fire.
  if (app_) {
    // No library for a quitting app: its scan and pictures would only take time from the quit.
    XeniaViewController* vc = static_cast<XeniaViewController*>(app_context_->view_controller());
    app_context_->set_game_exited_callback([vc]() { [vc leaveGame]; });
    app_->InvokeOnDestroy();
  }
  // exit() destroys statics that background threads (a library scan, a patch check) still use and
  // crash on. Registered last, this runs first, once AppKit has closed and saved the windows.
  atexit([] {
    xe::FlushLog();
    _exit(0);
  });
}

@end

@implementation XeniaSceneDelegate

- (void)scene:(UIScene*)scene
    willConnectToSession:(UISceneSession*)session
                 options:(UISceneConnectionOptions*)connectionOptions {
  if (![scene isKindOfClass:[UIWindowScene class]]) {
    XELOGE("iOS: scene connection ignored because scene is not a UIWindowScene");
    return;
  }

  UIWindowScene* window_scene = (UIWindowScene*)scene;
  XeniaConfigureMainWindowScene(window_scene);
  UIWindow* scene_window = [[[UIWindow alloc] initWithWindowScene:window_scene] autorelease];
  self.window = scene_window;

  NSURL* launch_url = xe_first_open_url_context_url(connectionOptions.URLContexts);
  XeniaAppDelegate* app_delegate = (XeniaAppDelegate*)[UIApplication sharedApplication].delegate;
  if (!app_delegate || ![app_delegate bootstrapApplicationWithWindow:scene_window
                                                           launchURL:launch_url
                                                           sourceTag:"sceneConnect"]) {
    XELOGE("iOS: scene bootstrap failed");
  }
}

- (void)scene:(UIScene*)scene openURLContexts:(NSSet<UIOpenURLContext*>*)URLContexts {
  (void)scene;
  NSURL* url = xe_first_open_url_context_url(URLContexts);
  XeniaAppDelegate* app_delegate = (XeniaAppDelegate*)[UIApplication sharedApplication].delegate;
  if (app_delegate) {
    [app_delegate handleExternalLaunchURL:url sourceTag:"sceneOpenURL"];
  }
}

// On a Mac, closing the Library's window, the app's only one, quits the app.
- (void)sceneDidDisconnect:(UIScene* __unused)scene {
  if (xe_host_is_mac()) {
    XELOGI("iOS lifecycle: the Library window closed; quitting");
    QuitMacApp();
  }
}

- (void)sceneDidBecomeActive:(UIScene*)scene {
  (void)scene;
  XeniaAppDelegate* app_delegate = (XeniaAppDelegate*)[UIApplication sharedApplication].delegate;
  if (app_delegate) {
    [app_delegate evaluateAutomaticStikDebugJITHandoffIfNeeded:"sceneDidBecomeActive"];
  }
}

@end
