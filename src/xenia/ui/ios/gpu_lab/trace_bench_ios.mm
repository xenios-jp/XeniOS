/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Xenia Trace Bench: the Metal trace dumper as an iOS app. Launch arguments
// are the dumper's cvars, relative paths resolve against the app's Documents,
// and the app exits with the dumper's status once the replay ends, e.g.
//   xcrun devicectl device process launch --console --terminate-existing
//     --device ID com.xenios.tracebench --target_trace_file=a.xtr
//     --trace_dump_path=Run/a --trace_dump_capture_frame=3
//     --metal_trace_dump_capture=Run/a/a_f3.gputrace
//
// Opened from the home screen (no --target_trace_file), or with
// --trace_viewer, it shows the replay instead: the trace's render targets as
// they are drawn, and the GPU time of every pass. Scripted runs never pass
// --trace_viewer, so they replay exactly as before, with no view.

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "xenia/app/game_title_db.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/gpu/metal/metal_trace_dump.h"
#import "xenia/ui/ios/gpu_lab/trace_viewer_ios.h"

DECLARE_path(target_trace_file);

// The iOS UI library asks its app for these two; the bench shows no games.
DEFINE_path(storage_root, "", "Unused by the Trace Bench.", "Storage");
namespace xe::app {
const GameTitleInfo* GetGameTitleInfo(uint32_t title_id) { return nullptr; }
}  // namespace xe::app

DEFINE_bool(trace_viewer, false,
            "Trace Bench: show the replay (render targets and per-pass GPU "
            "time) instead of replaying headless and exiting. On when the app "
            "is opened without a trace.",
            "Metal");

namespace {
int launch_argc;
char** launch_argv;
bool viewer_mode = false;

bool HasArgument(const char* argument) {
  for (int i = 1; i < launch_argc; ++i) {
    if (!std::strcmp(launch_argv[i], argument)) {
      return true;
    }
  }
  return false;
}

bool HasArgumentPrefix(const char* prefix) {
  for (int i = 1; i < launch_argc; ++i) {
    if (!std::strncmp(launch_argv[i], prefix, std::strlen(prefix))) {
      return true;
    }
  }
  return false;
}

// Defaults first, so the launch arguments override them. The replay runs no
// guest code, so it needs no JIT and no debugger.
std::vector<std::string> ReplayArguments() {
  std::vector<std::string> args = {launch_argv[0], "--cpu=null", "--framerate_limit=0",
                                   "--framerate_limit_screen=false",
                                   "--metal_trace_dump_timing=true"};
  args.insert(args.end(), launch_argv + 1, launch_argv + launch_argc);
  return args;
}

void ParseArguments(std::vector<std::string>& args) {
  std::vector<char*> argv;
  for (std::string& argument : args) {
    argv.push_back(argument.data());
  }
  int argc = int(argv.size());
  char** argv_data = argv.data();
  cvar::ParseLaunchArguments(argc, argv_data, "", {});
}

}  // namespace

namespace {
NSString* const kNextTraceKey = @"XeniaTraceBenchNextTrace";

// The trace saved for this launch, if any; forgets it.
NSString* TakeNextTrace() {
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  NSString* name = [[[defaults stringForKey:kNextTraceKey] retain] autorelease];
  [defaults removeObjectForKey:kNextTraceKey];
  return name;
}
}  // namespace

NSString* XeniaTraceViewerFolder() {
  return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES)
      .firstObject;
}

bool XeniaTraceViewerIsGpuLab() { return false; }

NSString* XeniaTraceViewerTitle(NSString* trace_path) {
  return trace_path.lastPathComponent.stringByDeletingPathExtension;
}

void XeniaTraceViewerOpenTrace(NSString* path, UIViewController* owner) {
  // One trace per process: the replay owns the emulator.
  // TODO(xenios-jp): switch in place once the emulator can restart in one
  // process.
  NSString* name = path.lastPathComponent;
  [[NSUserDefaults standardUserDefaults] setObject:name forKey:kNextTraceKey];
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:[NSString
                                   stringWithFormat:@"Open %@", name.stringByDeletingPathExtension]
                       message:@"Trace Bench replays one trace per launch. It closes "
                               @"now and opens this trace when you open it again."
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:@"Later"
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  [alert addAction:[UIAlertAction actionWithTitle:@"Close Trace Bench"
                                            style:UIAlertActionStyleDefault
                                          handler:^(UIAlertAction*) {
                                            [[NSUserDefaults standardUserDefaults] synchronize];
                                            std::exit(0);
                                          }]];
  [owner presentViewController:alert animated:YES completion:nil];
}

// Trace Bench's replay runs until the app exits, so finished is never called.
void XeniaTraceViewerStart(const std::string& trace_path, xe::gpu::metal::TraceViewer* viewer,
                           void (^finished)(void)) {
  // The block copies a value, not what a reference refers to.
  std::string path = trace_path;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    // The scene delegate has parsed the launch arguments.
    std::vector<std::string> args = ReplayArguments();
    cvars::target_trace_file = path;
    xe::InitializeLogging("xenia-gpu-metal-trace-app");
    std::string name = std::filesystem::path(path).filename().string();
    int result = xe::gpu::metal::trace_view_main(
        {args[0]},
        [viewer, name](xe::gpu::metal::MetalCommandProcessor* cp, xe::gpu::TracePlayer* player) {
          return viewer->Run(cp, player, name);
        });
    xe::ShutdownLogging();
    if (result) {
      viewer->ReportFailure(result);
    }
  });
}

@interface XeniaTraceBenchAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation XeniaTraceBenchAppDelegate

- (BOOL)application:(UIApplication*)application
    didFinishLaunchingWithOptions:(NSDictionary*)launchOptions {
  application.idleTimerDisabled = YES;
  viewer_mode = HasArgument("--trace_viewer") || HasArgument("--trace_viewer=true") ||
                !HasArgumentPrefix("--target_trace_file");
  if (viewer_mode) {
    // The view controllers start the replay.
    return YES;
  }
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    std::vector<std::string> args = ReplayArguments();
    ParseArguments(args);
    xe::InitializeLogging("xenia-gpu-metal-trace-app");
    int result = xe::gpu::metal::trace_dump_main({args[0]});
    xe::ShutdownLogging();
    std::fprintf(stderr, "Xenia Trace Bench: exit %d\n", result);
    std::exit(result);
  });
  return YES;
}

@end

// iOS requires the scene life cycle. A headless replay draws nothing, so its
// scene has no window; the viewer's has.
// Copies an .xtr opened from Files or the share sheet into Documents; its
// name there, or nil.
static NSString* ImportTrace(NSURL* url) {
  if (!url.isFileURL || ![url.pathExtension.lowercaseString isEqualToString:@"xtr"]) {
    return nil;
  }
  NSString* documents =
      NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
  NSString* name = url.lastPathComponent;
  NSURL* destination = [NSURL fileURLWithPath:[documents stringByAppendingPathComponent:name]];
  if ([destination.URLByStandardizingPath isEqual:url.URLByStandardizingPath]) {
    return name;
  }
  BOOL scoped = [url startAccessingSecurityScopedResource];
  NSFileManager* files = [NSFileManager defaultManager];
  [files removeItemAtURL:destination error:nil];
  // Opened as a copy, it is in Documents/Inbox already.
  BOOL copied = [url.path hasPrefix:[documents stringByAppendingPathComponent:@"Inbox/"]]
                    ? [files moveItemAtURL:url toURL:destination error:nil]
                    : [files copyItemAtURL:url toURL:destination error:nil];
  if (scoped) {
    [url stopAccessingSecurityScopedResource];
  }
  return copied ? name : nil;
}

@interface XeniaTraceBenchSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, retain) UIWindow* window;
@end

@implementation XeniaTraceBenchSceneDelegate
- (void)scene:(UIScene*)scene
    willConnectToSession:(UISceneSession*)session
                 options:(UISceneConnectionOptions*)connectionOptions {
  if (!viewer_mode || ![scene isKindOfClass:UIWindowScene.class]) {
    return;
  }
  // The cvars the view starts from (the replay parses them again).
  std::vector<std::string> args = ReplayArguments();
  ParseArguments(args);
  // A trace opened from elsewhere, else the launch argument's, else the one
  // picked last time.
  NSString* trace = ImportTrace(connectionOptions.URLContexts.anyObject.URL);
  NSString* next = TakeNextTrace();
  if (!trace && HasArgumentPrefix("--target_trace_file")) {
    trace = [NSString stringWithUTF8String:cvars::target_trace_file.string().c_str()];
  }
  if (!trace) {
    trace = next;
  }
  UIWindow* window = [[[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene] autorelease];
  window.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
  window.rootViewController = XeniaTraceViewerRootController(trace);
  self.window = window;
  [window makeKeyAndVisible];
}
- (void)scene:(UIScene*)scene openURLContexts:(NSSet<UIOpenURLContext*>*)contexts {
  NSString* trace = ImportTrace(contexts.anyObject.URL);
  UIViewController* root = self.window.rootViewController;
  if (trace && root) {
    while (root.presentedViewController) {
      root = root.presentedViewController;
    }
    XeniaTraceViewerOpenTrace(trace, root);
  }
}
- (void)dealloc {
  [_window release];
  [super dealloc];
}
@end

int main(int argc, char* argv[]) {
  @autoreleasepool {
    launch_argc = argc;
    launch_argv = argv;
    NSString* documents =
        NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    chdir(documents.fileSystemRepresentation);
    return UIApplicationMain(argc, argv, nil, NSStringFromClass(XeniaTraceBenchAppDelegate.class));
  }
}
