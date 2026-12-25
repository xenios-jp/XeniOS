/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_system_utils.h"

#include <TargetConditionals.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>

#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/memory.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"

DECLARE_path(storage_root);
DECLARE_bool(portable);

extern "C" int csops(pid_t pid, unsigned int ops, void* useraddr, size_t usersize);

#ifndef CS_OPS_STATUS
#define CS_OPS_STATUS 0
#endif
#ifndef CS_DEBUGGED
#define CS_DEBUGGED 0x10000000
#endif
#ifndef CS_OPS_ENTITLEMENTS_BLOB
#define CS_OPS_ENTITLEMENTS_BLOB 7
#endif

namespace {

NSString* const kXeniaIOSIncreasedMemoryLimitEntitlement =
    @"com.apple.developer.kernel.increased-memory-limit";

constexpr uint32_t kCodeSigningEntitlementsMagic = 0xFADE7171u;
constexpr uint32_t kCodeSigningDerEntitlementsMagic = 0xFADE7172u;

uint32_t ReadBigEndianU32(const uint8_t* bytes) {
  return (static_cast<uint32_t>(bytes[0]) << 24) | (static_cast<uint32_t>(bytes[1]) << 16) |
         (static_cast<uint32_t>(bytes[2]) << 8) | static_cast<uint32_t>(bytes[3]);
}

NSData* ExtractEntitlementsPlistData(const std::vector<uint8_t>& blob) {
  if (blob.size() < 8) {
    return nil;
  }

  const uint32_t magic = ReadBigEndianU32(blob.data());
  if (magic != kCodeSigningEntitlementsMagic && magic != kCodeSigningDerEntitlementsMagic) {
    return [NSData dataWithBytes:blob.data() length:blob.size()];
  }

  const uint32_t length = ReadBigEndianU32(blob.data() + 4);
  if (length <= 8 || length > blob.size()) {
    return nil;
  }

  return [NSData dataWithBytes:blob.data() + 8 length:length - 8];
}

BOOL EntitlementsBlobContainsKey(const std::vector<uint8_t>& blob, NSString* key) {
  if (!key.length || blob.empty()) {
    return NO;
  }
  NSData* plist_data = ExtractEntitlementsPlistData(blob);
  if (plist_data.length > 0) {
    NSError* error = nil;
    id plist = [NSPropertyListSerialization propertyListWithData:plist_data
                                                         options:0
                                                          format:nil
                                                           error:&error];
    if ([plist isKindOfClass:[NSDictionary class]]) {
      id value = [(NSDictionary*)plist objectForKey:key];
      if ([value respondsToSelector:@selector(boolValue)]) {
        return [value boolValue] ? YES : NO;
      }
      return value != nil ? YES : NO;
    }
  }

  const char* key_utf8 = [key UTF8String];
  if (!key_utf8 || !key_utf8[0]) {
    return NO;
  }
  std::string haystack(reinterpret_cast<const char*>(blob.data()), blob.size());
  return haystack.find(key_utf8) != std::string::npos ? YES : NO;
}

}  // namespace

BOOL xe_is_cs_debugged(void) {
  int flags = 0;
  return !csops(getpid(), CS_OPS_STATUS, &flags, sizeof(flags)) && (flags & CS_DEBUGGED);
}

BOOL xe_can_mmap_exec_page(void) {
  long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0) {
    page_size = 16384;
  }
  void* test =
      mmap(NULL, (size_t)page_size, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (test == MAP_FAILED) {
    return NO;
  }
  munmap(test, (size_t)page_size);
  return YES;
}

int xe_ios_product_major_version(void) {
#if TARGET_OS_TV
  return -1;
#else
  size_t version_size = 0;
  if (sysctlbyname("kern.osproductversion", nullptr, &version_size, nullptr, 0) == 0 &&
      version_size > 0) {
    std::string version(version_size, '\0');
    if (sysctlbyname("kern.osproductversion", version.data(), &version_size, nullptr, 0) == 0 &&
        version_size > 0) {
      if (!version.empty() && version.back() == '\0') {
        version.pop_back();
      }
      int parsed_major = 0;
      size_t index = 0;
      while (index < version.size() && version[index] >= '0' && version[index] <= '9') {
        parsed_major = parsed_major * 10 + (version[index] - '0');
        ++index;
      }
      if (parsed_major > 0) {
        return parsed_major;
      }
    }
  }
  return -1;
#endif
}

BOOL xe_ios_requires_debugger_broker(void) {
  const int major = xe_ios_product_major_version();
  return major >= 26;
}

NSString* xe_jit_waiting_status_message(void) {
#if XE_ARCH_ARM64
  if (!xe_host_is_mac()) {
    return NSLocalizedString(@"Using the slower interpreter.", @"Launcher notice when JIT is off");
  }
#endif
  return NSLocalizedString(@"Games need it to start.", @"Guidance when JIT is not active");
}

NSString* xe_jit_not_detected_guidance_message(void) {
  return NSLocalizedString(@"For better performance, open StikDebug to turn on JIT, then start "
                           @"the game.",
                           @"Guidance when JIT is not active before launching a game");
}

// A plain RX mmap probe can succeed on iOS 18.5 while guest JIT execution is
// still unavailable. Treat debugger/JIT-enabled process state as part of the
// runtime readiness check so the launcher and automation don't produce false
// positives.
BOOL xe_check_jit_available(void) {
  if (!xe_host_needs_jit_helper()) {
    // A Mac process has JIT through MAP_JIT and its entitlement, no debugger needed.
    return xe::memory::IsWritableExecutableMemorySupported();
  }
  return xe_is_cs_debugged() && xe_can_mmap_exec_page();
}

uint32_t xe_ios_code_sign_flags(void) {
  int flags = 0;
  return !csops(getpid(), CS_OPS_STATUS, &flags, sizeof(flags)) ? static_cast<uint32_t>(flags) : 0u;
}

BOOL xe_has_increased_memory_limit_entitlement(void) {
  if (xe_host_is_mac()) {
    // The Mac has no per-app memory limit for the entitlement to raise.
    return YES;
  }
  std::vector<uint8_t> blob(256 * 1024);
  if (csops(getpid(), CS_OPS_ENTITLEMENTS_BLOB, blob.data(), blob.size()) != 0) {
    return NO;
  }
  return EntitlementsBlobContainsKey(blob, kXeniaIOSIncreasedMemoryLimitEntitlement);
}

BOOL xe_has_get_task_allow_entitlement(void) {
  std::vector<uint8_t> blob(256 * 1024);
  if (csops(getpid(), CS_OPS_ENTITLEMENTS_BLOB, blob.data(), blob.size()) != 0) {
    return NO;
  }
  return EntitlementsBlobContainsKey(blob, @"get-task-allow");
}

NSString* xe_memory_entitlement_missing_status_message(void) {
  return NSLocalizedString(@"Most games will crash. Turn on Get More RAM, then refresh XeniOS.",
                           @"Short status line when the memory entitlement is missing");
}

NSString* xe_memory_entitlement_not_detected_guidance_message(void) {
  return NSLocalizedString(
      @"The increased-memory entitlement is not enabled in the installed app. Most games will "
      @"likely crash without it.\n\nEnable Get More RAM for XeniOS, then refresh or reinstall the "
      @"app so it is signed with increased memory.",
      @"Alert message when the memory entitlement is missing");
}

std::filesystem::path xe_get_ios_container_path(void) {
  @autoreleasepool {
#if XE_PLATFORM_MACCATALYST
    // Unsandboxed, the home folder and its Documents and Library are the user's own.
    NSArray* paths =
        NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
    const std::filesystem::path support =
        paths.count > 0 ? std::filesystem::path([paths[0] UTF8String])
                        : std::filesystem::path([NSHomeDirectory() UTF8String]) / "Library" /
                              "Application Support";
    return support / "XeniOS";
#else
    return std::filesystem::path([NSHomeDirectory() UTF8String]);
#endif
  }
}

namespace {

// Foundation's folder of this kind for the app, which is `in_container` in the app's home. On Mac
// Catalyst Foundation's folders are the user's own, so it is always the one in the app's home.
std::filesystem::path AppFolder(NSSearchPathDirectory directory, const char* in_container) {
  @autoreleasepool {
#if XE_PLATFORM_MACCATALYST
    (void)directory;
#else
    NSArray* paths = NSSearchPathForDirectoriesInDomains(directory, NSUserDomainMask, YES);
    if (paths.count > 0) {
      return std::filesystem::path([paths[0] UTF8String]);
    }
#endif
    return xe_get_ios_container_path() / in_container;
  }
}

// --storage_root, read once: a config file loaded later can't move the storage mid-run.
const std::filesystem::path& StorageRootOption() {
  static const std::filesystem::path root = cvars::storage_root.empty()
                                                ? std::filesystem::path()
                                                : std::filesystem::absolute(cvars::storage_root);
  return root;
}

}  // namespace

std::filesystem::path xe_get_ios_documents_path(void) {
  // --storage_root (a Mac app started from a shell or a test script) replaces Documents, as it
  // replaces the desktop app's storage folder.
  if (!StorageRootOption().empty()) {
    return StorageRootOption();
  }
  return AppFolder(NSDocumentDirectory, "Documents");
}

std::filesystem::path xe_get_ios_storage_root(void) {
  if (!StorageRootOption().empty()) {
    return StorageRootOption();
  }
#if XE_PLATFORM_MACCATALYST
  // As the desktop app chooses it (xenia_main.cc): the folder the app is in with portable.txt
  // there or --portable, otherwise the user's Xenia folder.
  const std::filesystem::path executable_folder = xe::filesystem::GetExecutableFolder();
  std::error_code ec;
  if (cvars::portable || std::filesystem::exists(executable_folder / "portable.txt", ec)) {
    return executable_folder;
  }
  return xe::filesystem::GetUserFolder() / "Xenia";
#else
  return xe_get_ios_documents_path();
#endif
}

std::filesystem::path xe_get_ios_caches_path(void) {
  return AppFolder(NSCachesDirectory, "Library/Caches");
}

std::filesystem::path xe_get_ios_application_support_path(void) {
  return AppFolder(NSApplicationSupportDirectory, "Library/Application Support");
}

std::filesystem::path xe_get_ios_default_cache_root(void) {
  // In the --storage_root, where the desktop app keeps it.
  if (!StorageRootOption().empty()) {
    return StorageRootOption() / "cache_host";
  }
  return xe_get_ios_application_support_path() / "xenia" / "cache";
}

void xe_prepare_ios_default_cache_root(void) {
  @autoreleasepool {
    const std::filesystem::path root = xe_get_ios_default_cache_root();
    std::error_code ec;
    if (!std::filesystem::exists(root, ec)) {
      std::filesystem::create_directories(root.parent_path(), ec);
      // Builds before this one kept the cache in Library/Caches/xenia. Moving it
      // keeps the stored shaders; both are in the app's container, so this is a
      // rename.
      const std::filesystem::path old_root = xe_get_ios_caches_path() / "xenia";
      if (StorageRootOption().empty() && std::filesystem::is_directory(old_root, ec)) {
        std::filesystem::rename(old_root, root, ec);
      }
      ec.clear();
      std::filesystem::create_directories(root, ec);
    }
    // Rebuildable data, so not for iCloud or device backups. The flag is set on
    // every launch: Apple documents it as a hint that some file operations
    // reset.
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:root.c_str()]
                            isDirectory:YES];
    [url setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
  }
}

void xe_request_orientation(UIViewController* view_controller, UIInterfaceOrientationMask mask,
                            UIInterfaceOrientation orientation) {
  // A Mac window has no orientation; the request only fails there.
  if (!view_controller || xe_host_is_mac()) {
    return;
  }
  (void)orientation;
#if !TARGET_OS_TV
  [view_controller setNeedsUpdateOfSupportedInterfaceOrientations];
  UIWindowScene* scene = view_controller.view.window.windowScene;
  if (!scene) {
    for (UIScene* connected_scene in [UIApplication sharedApplication].connectedScenes) {
      if ([connected_scene isKindOfClass:[UIWindowScene class]]) {
        scene = (UIWindowScene*)connected_scene;
        break;
      }
    }
  }
  if (scene) {
    UIWindowSceneGeometryPreferencesIOS* preferences =
        [[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:mask];
    [scene requestGeometryUpdateWithPreferences:preferences
                                   errorHandler:^(NSError* error) {
                                     XELOGW("iOS: Orientation geometry update failed: {}",
                                            [[error localizedDescription] UTF8String]);
                                   }];
  }
  [UIViewController attemptRotationToDeviceOrientation];
#endif
}

void xe_request_landscape_orientation(UIViewController* view_controller) {
  xe_request_orientation(view_controller, UIInterfaceOrientationMaskLandscape,
                         UIInterfaceOrientationLandscapeRight);
}

UIInterfaceOrientation xe_interface_orientation_from_device_orientation(
    UIDeviceOrientation orientation) {
  switch (orientation) {
    case UIDeviceOrientationLandscapeLeft:
      return UIInterfaceOrientationLandscapeRight;
    case UIDeviceOrientationLandscapeRight:
      return UIInterfaceOrientationLandscapeLeft;
    case UIDeviceOrientationPortrait:
      return UIInterfaceOrientationPortrait;
    case UIDeviceOrientationPortraitUpsideDown:
      return UIInterfaceOrientationPortraitUpsideDown;
    default:
      return UIInterfaceOrientationUnknown;
  }
}

UIInterfaceOrientationMask xe_interface_orientation_mask(UIInterfaceOrientation orientation) {
  switch (orientation) {
    case UIInterfaceOrientationLandscapeLeft:
    case UIInterfaceOrientationLandscapeRight:
      return UIInterfaceOrientationMaskLandscape;
    case UIInterfaceOrientationPortraitUpsideDown:
      return UIInterfaceOrientationMaskPortraitUpsideDown;
    case UIInterfaceOrientationPortrait:
    default:
      return UIInterfaceOrientationMaskPortrait;
  }
}

UIInterfaceOrientation xe_current_interface_orientation(UIView* view) {
#if !TARGET_OS_TV
  UIWindowScene* scene = view.window.windowScene;
  if (!scene) {
    for (UIScene* connected_scene in [UIApplication sharedApplication].connectedScenes) {
      if ([connected_scene isKindOfClass:[UIWindowScene class]]) {
        scene = (UIWindowScene*)connected_scene;
        break;
      }
    }
  }
  if (scene && scene.interfaceOrientation != UIInterfaceOrientationUnknown) {
    return scene.interfaceOrientation;
  }
#endif
  UIInterfaceOrientation device_orientation =
      xe_interface_orientation_from_device_orientation([UIDevice currentDevice].orientation);
  if (device_orientation != UIInterfaceOrientationUnknown) {
    return device_orientation;
  }
  return UIInterfaceOrientationPortrait;
}

void xe_request_current_orientation(UIViewController* view_controller) {
  if (!view_controller) {
    return;
  }
  UIInterfaceOrientation orientation = UIInterfaceOrientationUnknown;
#if !TARGET_OS_TV
  UIWindowScene* scene = view_controller.view.window.windowScene;
  if (scene && scene.interfaceOrientation != UIInterfaceOrientationUnknown) {
    orientation = scene.interfaceOrientation;
  }
#endif
  if (orientation == UIInterfaceOrientationUnknown) {
    orientation =
        xe_interface_orientation_from_device_orientation([UIDevice currentDevice].orientation);
  }
  if (orientation == UIInterfaceOrientationUnknown) {
    [view_controller setNeedsUpdateOfSupportedInterfaceOrientations];
    [UIViewController attemptRotationToDeviceOrientation];
    return;
  }
  xe_request_orientation(view_controller, xe_interface_orientation_mask(orientation), orientation);
}

NSURL* xe_first_open_url_context_url(NSSet<UIOpenURLContext*>* url_contexts) {
  if (!url_contexts || url_contexts.count == 0) {
    return nil;
  }
  UIOpenURLContext* context = [url_contexts anyObject];
  return context.URL;
}

NSString* xe_report_platform(void) { return xe_host_is_mac() ? @"macos" : @"ios"; }

NSString* xe_report_os_version(void) {
  if (!xe_host_is_mac()) {
    return UIDevice.currentDevice.systemVersion;
  }
  // UIDevice gives a Mac app the iOS version it matches.
  const NSOperatingSystemVersion version = NSProcessInfo.processInfo.operatingSystemVersion;
  NSString* text = [NSString
      stringWithFormat:@"%ld.%ld", (long)version.majorVersion, (long)version.minorVersion];
  return version.patchVersion ? [text stringByAppendingFormat:@".%ld", (long)version.patchVersion]
                              : text;
}

// Nil if the system doesn't have it.
static NSString* xe_sysctl_string(const char* name) {
  size_t size = 0;
  if (sysctlbyname(name, nullptr, &size, nullptr, 0) != 0 || size == 0) {
    return nil;
  }
  std::string value(size, '\0');
  if (sysctlbyname(name, value.data(), &size, nullptr, 0) != 0) {
    return nil;
  }
  return [NSString stringWithUTF8String:value.c_str()];
}

NSString* xe_device_machine(void) {
  // On a Mac hw.machine is only "arm64".
  return xe_sysctl_string(xe_host_is_mac() ? "hw.model" : "hw.machine") ?: @"Unknown";
}

NSString* xe_device_display_name_for_machine(NSString* raw_machine) {
  if (![raw_machine isKindOfClass:[NSString class]]) {
    return @"Unknown";
  }
  NSString* machine = [raw_machine
      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (machine.length == 0) {
    return @"Unknown";
  }
  static NSDictionary<NSString*, NSString*>* overrides = nil;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    NSMutableDictionary<NSString*, NSString*>* map = [NSMutableDictionary dictionary];
    void (^add_names)(NSArray<NSString*>*, NSString*) =
        ^(NSArray<NSString*>* codes, NSString* name) {
          for (NSString* code in codes) {
            map[code] = name;
          }
        };

    // Apple's own product names, as in Settings › General › About.
    add_names(@[ @"iPhone13,1" ], @"iPhone 12 mini");
    add_names(@[ @"iPhone13,2" ], @"iPhone 12");
    add_names(@[ @"iPhone13,3" ], @"iPhone 12 Pro");
    add_names(@[ @"iPhone13,4" ], @"iPhone 12 Pro Max");
    add_names(@[ @"iPhone14,2" ], @"iPhone 13 Pro");
    add_names(@[ @"iPhone14,3" ], @"iPhone 13 Pro Max");
    add_names(@[ @"iPhone14,4" ], @"iPhone 13 mini");
    add_names(@[ @"iPhone14,5" ], @"iPhone 13");
    add_names(@[ @"iPhone14,6" ], @"iPhone SE (3rd generation)");
    add_names(@[ @"iPhone14,7" ], @"iPhone 14");
    add_names(@[ @"iPhone14,8" ], @"iPhone 14 Plus");
    add_names(@[ @"iPhone15,2" ], @"iPhone 14 Pro");
    add_names(@[ @"iPhone15,3" ], @"iPhone 14 Pro Max");
    add_names(@[ @"iPhone15,4" ], @"iPhone 15");
    add_names(@[ @"iPhone15,5" ], @"iPhone 15 Plus");
    add_names(@[ @"iPhone16,1" ], @"iPhone 15 Pro");
    add_names(@[ @"iPhone16,2" ], @"iPhone 15 Pro Max");
    add_names(@[ @"iPhone17,1" ], @"iPhone 16 Pro");
    add_names(@[ @"iPhone17,2" ], @"iPhone 16 Pro Max");
    add_names(@[ @"iPhone17,3" ], @"iPhone 16");
    add_names(@[ @"iPhone17,4" ], @"iPhone 16 Plus");
    add_names(@[ @"iPhone17,5" ], @"iPhone 16e");
    add_names(@[ @"iPhone18,1" ], @"iPhone 17 Pro");
    add_names(@[ @"iPhone18,2" ], @"iPhone 17 Pro Max");
    add_names(@[ @"iPhone18,3" ], @"iPhone 17");
    add_names(@[ @"iPhone18,4" ], @"iPhone Air");

    // Collapse WiFi and cellular iPad SKUs to a single product label.
    add_names(@[ @"iPad8,9", @"iPad8,10" ], @"iPad Pro 11-inch (2nd generation)");
    add_names(@[ @"iPad8,11", @"iPad8,12" ], @"iPad Pro 12.9-inch (4th generation)");
    add_names(@[ @"iPad11,1", @"iPad11,2" ], @"iPad mini (5th generation)");
    add_names(@[ @"iPad11,3", @"iPad11,4" ], @"iPad Air (3rd generation)");
    add_names(@[ @"iPad11,6", @"iPad11,7" ], @"iPad (8th generation)");
    add_names(@[ @"iPad12,1", @"iPad12,2" ], @"iPad (9th generation)");
    add_names(@[ @"iPad13,1", @"iPad13,2" ], @"iPad Air (4th generation)");
    add_names(@[ @"iPad13,4", @"iPad13,5", @"iPad13,6", @"iPad13,7" ],
              @"iPad Pro 11-inch (3rd generation)");
    add_names(@[ @"iPad13,8", @"iPad13,9", @"iPad13,10", @"iPad13,11" ],
              @"iPad Pro 12.9-inch (5th generation)");
    add_names(@[ @"iPad13,16", @"iPad13,17" ], @"iPad Air (5th generation)");
    add_names(@[ @"iPad13,18", @"iPad13,19" ], @"iPad (10th generation)");
    add_names(@[ @"iPad14,1", @"iPad14,2" ], @"iPad mini (6th generation)");
    add_names(@[ @"iPad14,3", @"iPad14,4" ], @"iPad Pro 11-inch (4th generation)");
    add_names(@[ @"iPad14,5", @"iPad14,6" ], @"iPad Pro 12.9-inch (6th generation)");
    add_names(@[ @"iPad14,8", @"iPad14,9" ], @"iPad Air 11-inch (M2)");
    add_names(@[ @"iPad14,10", @"iPad14,11" ], @"iPad Air 13-inch (M2)");
    add_names(@[ @"iPad15,3", @"iPad15,4" ], @"iPad Air 11-inch (M3)");
    add_names(@[ @"iPad15,5", @"iPad15,6" ], @"iPad Air 13-inch (M3)");
    add_names(@[ @"iPad15,7", @"iPad15,8" ], @"iPad (A16)");
    add_names(@[ @"iPad16,1", @"iPad16,2" ], @"iPad mini (A17 Pro)");
    add_names(@[ @"iPad16,3", @"iPad16,4" ], @"iPad Pro 11-inch (M4)");
    add_names(@[ @"iPad16,5", @"iPad16,6" ], @"iPad Pro 13-inch (M4)");

    overrides = [map copy];
  });

  NSString* display_name = overrides[machine];
  if ([display_name isKindOfClass:[NSString class]] && display_name.length > 0) {
    return display_name;
  }
  return machine;
}

NSString* xe_device_display_name(void) {
  NSString* chip = xe_host_is_mac() ? xe_sysctl_string("machdep.cpu.brand_string") : nil;
  if (chip.length > 0) {
    return
        [NSString stringWithFormat:@"Mac (%@)", [chip stringByReplacingOccurrencesOfString:@"Apple "
                                                                                withString:@""]];
  }
  return xe_device_display_name_for_machine(xe_device_machine());
}

void xe_ios_exit_after(std::chrono::milliseconds delay, std::function<bool()> done,
                       std::function<void()> last_words) {
  struct Deadline {
    std::chrono::milliseconds delay;
    std::function<bool()> done;
    std::function<void()> last_words;
  };
  auto* deadline = new Deadline{delay, std::move(done), std::move(last_words)};
  auto run = [](void* arg) -> void* {
    auto* deadline = static_cast<Deadline*>(arg);
    std::this_thread::sleep_for(deadline->delay);
    if (deadline->done && deadline->done()) {
      delete deadline;
      return nullptr;
    }
    if (deadline->last_words) {
      deadline->last_words();
      xe::FlushLog();
    }
    _exit(0);
  };
  // pthread_create rather than std::thread, which throws on failure: this runs inside
  // applicationWillTerminate, where an exception would abort the quit. Without a thread there is
  // simply no deadline.
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_t thread;
  if (pthread_create(&thread, &attr, run, deadline) != 0) {
    delete deadline;
  }
  pthread_attr_destroy(&attr);
}

namespace {
// Never freed: exit() must not destroy what a waiting thread may still wake on.
struct AppState {
  std::mutex mutex;
  std::condition_variable changed;
  bool background = false;  // mutex
};
AppState& GetAppState() {
  static AppState* state = new AppState;
  return *state;
}

void SetAppInBackground(bool background, const char* what) {
  AppState& state = GetAppState();
  {
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.background == background) {
      return;
    }
    state.background = background;
  }
  XELOGI("iOS: app state {}", what);
  state.changed.notify_all();
}
}  // namespace

void xe_ios_track_app_state(void) {
  // On a Mac the app keeps running with its windows hidden or minimised: nothing pauses there.
  if (xe_host_is_mac()) {
    return;
  }
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    [center addObserverForName:UIApplicationDidEnterBackgroundNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification* __unused notification) {
                      SetAppInBackground(true, "background (did enter background)");
                    }];
    [center addObserverForName:UIApplicationWillEnterForegroundNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification* __unused notification) {
                      SetAppInBackground(false, "foreground (will enter foreground)");
                    }];
    // Also cleared when the app becomes active, in case no will-enter-foreground follows: a
    // scene-based app may still report the background while its first scene connects.
    [center addObserverForName:UIApplicationDidBecomeActiveNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification* __unused notification) {
                      SetAppInBackground(false, "foreground (did become active)");
                    }];
    // iOS can start the app straight into the background (a background refresh), with no
    // transition to tell the observers.
    const bool background =
        UIApplication.sharedApplication.applicationState == UIApplicationStateBackground;
    SetAppInBackground(background, background ? "not on screen yet (at launch)" : "foreground");
  });
}

bool xe_ios_app_in_background(void) {
  AppState& state = GetAppState();
  std::lock_guard<std::mutex> lock(state.mutex);
  return state.background;
}

void xe_ios_wait_for_foreground(void) {
  // The main thread delivers the change, so it must never wait for it.
  if ([NSThread isMainThread]) {
    return;
  }
  AppState& state = GetAppState();
  std::unique_lock<std::mutex> lock(state.mutex);
  state.changed.wait(lock, [&state] { return !state.background; });
}
