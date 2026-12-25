/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_SYSTEM_UTILS_H_
#define XENIA_UI_IOS_SYSTEM_UTILS_H_

#import <UIKit/UIKit.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>

// System / runtime utilities used across the iOS UI: code-signing &
// debugger-broker readiness, JIT availability, orientation control, app
// directories and device hardware identification.

// JIT / W^X readiness.
BOOL xe_is_cs_debugged(void);
BOOL xe_can_mmap_exec_page(void);
BOOL xe_check_jit_available(void);
uint32_t xe_ios_code_sign_flags(void);

// Runtime signing entitlement readiness.
BOOL xe_has_increased_memory_limit_entitlement(void);
// Whether this install can be debugged, which every way of turning JIT on needs.
BOOL xe_has_get_task_allow_entitlement(void);

// iOS major-version reporting (returns -1 if unavailable, e.g. tvOS).
int xe_ios_product_major_version(void);
BOOL xe_ios_requires_debugger_broker(void);

// User-visible JIT status copy.
NSString* xe_jit_waiting_status_message(void);
NSString* xe_jit_not_detected_guidance_message(void);
NSString* xe_memory_entitlement_missing_status_message(void);
NSString* xe_memory_entitlement_not_detected_guidance_message(void);

// File system locations.
// The app's own home: the container on iOS. On Mac Catalyst, which has no container
// unsandboxed, a folder in Application Support laid out like one.
// Every other folder the app writes to derives from it, so on a Mac nothing the app writes or
// deletes is outside it.
std::filesystem::path xe_get_ios_container_path(void);
// Documents in the app's home (the library's games, the log, touch layouts), or the
// --storage_root given at launch.
std::filesystem::path xe_get_ios_documents_path(void);
// The emulator's storage root (config, content and saves, system files, patches): Documents on
// iOS; on a Mac the desktop app's, GetUserFolder()/Xenia (~/.local/share/Xenia), or the app's
// folder with portable.txt or --portable; --storage_root on both.
std::filesystem::path xe_get_ios_storage_root(void);
// The app's Library/Caches (small caches the system may empty) and Library/Application Support.
std::filesystem::path xe_get_ios_caches_path(void);
std::filesystem::path xe_get_ios_application_support_path(void);
// The default host cache root (stored shaders, pipelines, title images):
// Library/Application Support/xenia/cache, or cache_host in a --storage_root.
// Not Library/Caches: iOS may empty that while the app isn't running, and keeps
// it across updates only by chance, and every stored shader lost is a compile
// hitch the next session.
std::filesystem::path xe_get_ios_default_cache_root(void);
// Creates the default cache root, moves an older Library/Caches/xenia into it
// once, and excludes it from backup. Call before anything opens files there.
void xe_prepare_ios_default_cache_root(void);

// Quitting: iOS ends an app that hasn't exited 5 s after it was asked to (0x8BADF00D). Calls
// `last_words` (it logs where the teardown is) and exits after `delay`, unless `done` says by then
// that the teardown finished. The wait is a thread of its own, so it still ends the process when
// the main thread or the dispatch queues are stuck. With no callbacks, the deadline
// exits without taking locks or waiting for the log sink.
void xe_ios_exit_after(std::chrono::milliseconds delay, std::function<bool()> done,
                       std::function<void()> last_words);

// Whether the app is in the background, for any thread, from the first xe_ios_track_app_state on
// (main thread, at launch; later calls do nothing). Never on a Mac.
void xe_ios_track_app_state(void);
bool xe_ios_app_in_background(void);
// Blocks the calling thread while the app is in the background, so reading done for the user
// stops there between files. Returns at once on the main thread.
void xe_ios_wait_for_foreground(void);

// Orientation helpers.
void xe_request_orientation(UIViewController* view_controller, UIInterfaceOrientationMask mask,
                            UIInterfaceOrientation orientation);
void xe_request_landscape_orientation(UIViewController* view_controller);
void xe_request_current_orientation(UIViewController* view_controller);
UIInterfaceOrientation xe_interface_orientation_from_device_orientation(
    UIDeviceOrientation orientation);
UIInterfaceOrientationMask xe_interface_orientation_mask(UIInterfaceOrientation orientation);
UIInterfaceOrientation xe_current_interface_orientation(UIView* view);

// URL context helpers.
NSURL* xe_first_open_url_context_url(NSSet<UIOpenURLContext*>* url_contexts);

// The platform and system version a compatibility report names: "ios", or "macos" from a Mac, with
// the Mac's own version ("26.1").
NSString* xe_report_platform(void);
NSString* xe_report_os_version(void);

// Device hardware identification. A Mac's machine is its model ("Mac16,1"), its display name the
// chip ("Mac (M4 Pro)").
NSString* xe_device_machine(void);
NSString* xe_device_display_name_for_machine(NSString* raw_machine);
NSString* xe_device_display_name(void);

#endif  // XENIA_UI_IOS_SYSTEM_UTILS_H_
