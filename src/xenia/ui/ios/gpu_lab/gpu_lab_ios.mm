/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/gpu_lab/gpu_lab_ios.h"

#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>

#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/emulator.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_trace_dump.h"
#include "xenia/ui/ios/gpu_lab/metal_pass_metrics.h"
#import "xenia/ui/ios/gpu_lab/trace_viewer_ios.h"
#include "xenia/ui/ios/launcher/ios_game_library_store.h"
#import "xenia/ui/ios/settings/ios_gpu_lab.h"
#import "xenia/ui/ios/shared/ios_diagnostics.h"
#import "xenia/ui/ios/shared/ios_diagnostics_outbox.h"
#import "xenia/ui/ios/shared/ios_online_features.h"
#import "xenia/ui/ios/shared/ios_art_wash.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_mac_form.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

DECLARE_string(cpu);
DECLARE_path(target_trace_file);
DECLARE_int32(metal_pass_metrics_interval);
DECLARE_path(metal_pass_metrics_file);

DEFINE_transient_string(gpu_lab_open, "",
                        "Opens this captured frame (a file name in GPU Lab's folder) in "
                        "GPU Lab's viewer at launch.",
                        "General");

namespace xe {
namespace app {

namespace {

// The metrics switch; on when never set.
NSString* const kMetricsKey = @"XeniaGpuLabPassMetrics";
// One frame in every five minutes of play.
constexpr int32_t kMetricsInterval = 300;
// How far into the metrics file records were taken for upload, and that
// file's number, so a deleted or rewritten file is read from its start.
NSString* const kQueuedOffsetKey = @"XeniaGpuLabPassMetricsQueuedOffset";
NSString* const kQueuedFileKey = @"XeniaGpuLabPassMetricsQueuedFile";
// {"day": UTC day, "counts": {title ID: records queued that day}}.
NSString* const kQueuedTodayKey = @"XeniaGpuLabPassMetricsQueuedToday";
// Records queued per title in a UTC day; the rest stay only in the file.
constexpr NSUInteger kMaxQueuedPerTitlePerDay = 12;
// Older records aren't queued (the outbox wouldn't keep them longer).
constexpr NSTimeInterval kMaxQueuedAge = 48 * 3600;
// The most read from the file at one session's end.
constexpr NSUInteger kMaxQueuedReadBytes = 8u << 20;

std::mutex runner_mutex;
std::function<bool(std::function<void()>)> runner;
std::mutex metadata_mutex;

bool MetricsAllowed() {
  return xe_ios_online_features_enabled() && xe_ios_share_diagnostics_enabled();
}

bool MetricsSwitchOn() {
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  return ![defaults objectForKey:kMetricsKey] || [defaults boolForKey:kMetricsKey];
}

std::filesystem::path MetricsFile() { return GpuLabFolder() / "pass_metrics.jsonl"; }

NSString* MetricsPath() { return [NSString stringWithUTF8String:MetricsFile().c_str()]; }

NSString* UTCDay(NSDate* date) {
  NSDateFormatter* formatter = [[[NSDateFormatter alloc] init] autorelease];
  formatter.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  formatter.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"];
  formatter.dateFormat = @"yyyy-MM-dd";
  return [formatter stringFromDate:date];
}

// Queues the records the sampler wrote since the last call for upload as
// "passes", each without its kind, time and device (the batch header has the
// build and device), while Share Diagnostics and the switch are on. Records
// read while they are off are passed over for good. The file itself stays
// for Export. GPU Lab's queue only.
void QueueMetricsForUpload() {
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  NSString* path = MetricsPath();
  NSDictionary* attributes = [[NSFileManager defaultManager] attributesOfItemAtPath:path error:nil];
  NSFileHandle* file = attributes ? [NSFileHandle fileHandleForReadingAtPath:path] : nil;
  if (!file) {
    [defaults removeObjectForKey:kQueuedOffsetKey];
    [defaults removeObjectForKey:kQueuedFileKey];
    return;
  }
  NSNumber* file_number = attributes[NSFileSystemFileNumber];
  unsigned long long offset = [[defaults objectForKey:kQueuedOffsetKey] unsignedLongLongValue];
  if (![file_number isEqual:[defaults objectForKey:kQueuedFileKey]] ||
      offset > attributes.fileSize) {
    offset = 0;
  }
  NSData* data = nil;
  if ([file seekToOffset:offset error:nil]) {
    data = [file readDataUpToLength:kMaxQueuedReadBytes error:nil];
  }
  [file closeAndReturnError:nil];
  // Whole lines only: the sampler may be writing the last one.
  const char* bytes = static_cast<const char*>(data.bytes);
  NSUInteger length = data.length;
  while (length && bytes[length - 1] != '\n') {
    --length;
  }
  if (!length) {
    return;
  }
  const bool allowed = xe_ios_diagnostics_upload_allowed() && MetricsSwitchOn();
  NSDate* now = [NSDate date];
  NSString* today = UTCDay(now);
  NSDictionary* stored_today = [defaults dictionaryForKey:kQueuedTodayKey];
  NSMutableDictionary* counts = [NSMutableDictionary dictionary];
  if ([stored_today[@"day"] isEqual:today] &&
      [stored_today[@"counts"] isKindOfClass:[NSDictionary class]]) {
    [counts addEntriesFromDictionary:stored_today[@"counts"]];
  }
  NSUInteger queued = 0;
  for (NSUInteger start = 0; start < length;) {
    const char* newline = static_cast<const char*>(memchr(bytes + start, '\n', length - start));
    const NSUInteger end = NSUInteger(newline - bytes);
    NSData* line = [data subdataWithRange:NSMakeRange(start, end - start)];
    start = end + 1;
    if (!allowed || !line.length) {
      continue;
    }
    NSDictionary* record = [NSJSONSerialization JSONObjectWithData:line options:0 error:nil];
    if (![record isKindOfClass:[NSDictionary class]] || ![@[ @1, @2 ] containsObject:record[@"schema"]] ||
        ![record[@"kind"] isEqual:@"passes"]) {
      continue;
    }
    NSNumber* time = record[@"time"];
    NSString* title_id = record[@"titleId"];
    if (![time isKindOfClass:[NSNumber class]] || ![title_id isKindOfClass:[NSString class]] ||
        now.timeIntervalSince1970 - time.doubleValue > kMaxQueuedAge) {
      continue;
    }
    const NSUInteger title_count = [counts[title_id] unsignedIntegerValue];
    if (title_count >= kMaxQueuedPerTitlePerDay) {
      continue;
    }
    counts[title_id] = @(title_count + 1);
    NSMutableDictionary* body = [[record mutableCopy] autorelease];
    [body removeObjectsForKeys:@[ @"kind", @"time", @"device" ]];
    xe_ios_diagnostics_enqueue(@"passes", body);
    ++queued;
  }
  [defaults setObject:@(offset + length) forKey:kQueuedOffsetKey];
  [defaults setObject:file_number forKey:kQueuedFileKey];
  if (queued) {
    [defaults setObject:@{@"day" : today, @"counts" : counts} forKey:kQueuedTodayKey];
    XELOGI("GPU Lab: queued {} timed frames for upload", queued);
    // The session's own upload went out before these were queued.
    dispatch_async(dispatch_get_main_queue(), ^{
      xe_ios_diagnostics_upload_pending();
    });
  }
}

dispatch_queue_t MetricsQueue() {
  static dispatch_queue_t queue = dispatch_queue_create(
      "jp.xenios.gpu-lab-metrics",
      dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
  return queue;
}

// After Delete: the next file is read from its start.
void ForgetQueuedMetrics() {
  dispatch_async(MetricsQueue(), ^{
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    [defaults removeObjectForKey:kQueuedOffsetKey];
    [defaults removeObjectForKey:kQueuedFileKey];
  });
}

bool RunReplay(std::function<void()> replay) {
  std::lock_guard<std::mutex> lock(runner_mutex);
  return runner && runner(std::move(replay));
}

NSString* FrameMetadataPath(NSString* trace_path) {
  return [trace_path stringByAppendingString:@".json"];
}

NSNumber* FrameTitleID(NSString* trace_path) {
  std::string stem = std::filesystem::path(trace_path.fileSystemRepresentation).stem().string();
  if (stem.size() < 8 || (stem.size() > 8 && stem[8] != '_')) {
    return nil;
  }
  char id_text[9] = {};
  for (size_t i = 0; i < 8; ++i) {
    if (!std::isxdigit(static_cast<unsigned char>(stem[i]))) {
      return nil;
    }
    id_text[i] = stem[i];
  }
  char* end = nullptr;
  unsigned long value = std::strtoul(id_text, &end, 16);
  return end == id_text + 8 && value ? @(value) : nil;
}

NSString* TitleIDText(NSNumber* title_id) {
  return title_id ? [NSString stringWithFormat:@"%08X", title_id.unsignedIntValue] : @"";
}

NSDictionary* ReadFrameMetadata(NSString* trace_path) {
  NSData* data = [NSData dataWithContentsOfFile:FrameMetadataPath(trace_path)];
  id value = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
  return [value isKindOfClass:[NSDictionary class]] ? value : nil;
}

void WriteFrameMetadata(NSString* trace_path, NSDictionary* metadata) {
  NSData* data = [NSJSONSerialization dataWithJSONObject:metadata
                                                 options:NSJSONWritingPrettyPrinted
                                                   error:nil];
  if (data) {
    [data writeToFile:FrameMetadataPath(trace_path) options:NSDataWritingAtomic error:nil];
  }
}

NSString* LibraryTitleForID(uint32_t title_id) {
  if (!title_id) {
    return nil;
  }
  for (const auto& game : xe::ui::LoadCachedIOSGameLibrary()) {
    if (game.title_id == title_id && !game.title.empty()) {
      return [NSString stringWithUTF8String:game.title.c_str()];
    }
  }
  return nil;
}

NSDictionary* EnsureFrameMetadata(NSString* trace_path) {
  NSDictionary* existing = ReadFrameMetadata(trace_path);
  if ([existing[@"title"] isKindOfClass:[NSString class]] && [existing[@"title"] length]) {
    return existing;
  }
  NSDictionary* attributes = [[NSFileManager defaultManager] attributesOfItemAtPath:trace_path
                                                                              error:nil];
  NSDate* file_date = attributes.fileModificationDate ?: [NSDate date];
  NSNumber* title_id = FrameTitleID(trace_path);
  NSString* title = nil;
  NSDate* capture_date = file_date;
  if (title_id) {
    NSString* manifest_path =
        [NSString stringWithUTF8String:(GpuLabFolder() / "capture_metadata.json").c_str()];
    NSData* manifest_data = [NSData dataWithContentsOfFile:manifest_path];
    id manifest_value = manifest_data ? [NSJSONSerialization JSONObjectWithData:manifest_data
                                                                        options:0
                                                                          error:nil]
                                      : nil;
    NSArray* manifest = [manifest_value isKindOfClass:[NSArray class]] ? manifest_value : @[];
    NSTimeInterval closest = DBL_MAX;
    for (id record in manifest) {
      if (![record isKindOfClass:[NSDictionary class]] ||
          ![record[@"titleId"] isEqual:TitleIDText(title_id)]) {
        continue;
      }
      NSNumber* timestamp = record[@"captureTime"];
      NSString* record_title = record[@"title"];
      if (![timestamp isKindOfClass:[NSNumber class]] ||
          ![record_title isKindOfClass:[NSString class]] || !record_title.length) {
        continue;
      }
      NSTimeInterval distance = fabs(file_date.timeIntervalSince1970 - timestamp.doubleValue);
      if (distance < closest) {
        closest = distance;
        title = record_title;
        capture_date = [NSDate dateWithTimeIntervalSince1970:timestamp.doubleValue];
      }
    }
    if (!title) {
      title = LibraryTitleForID(title_id.unsignedIntValue);
    }
  }
  if (!title) {
    title = trace_path.lastPathComponent.stringByDeletingPathExtension;
  }
  NSMutableDictionary* metadata =
      existing ? [[existing mutableCopy] autorelease] : [NSMutableDictionary dictionary];
  metadata[@"title"] = title;
  metadata[@"titleId"] = TitleIDText(title_id);
  metadata[@"captureTime"] = @(capture_date.timeIntervalSince1970);
  WriteFrameMetadata(trace_path, metadata);
  return metadata;
}

void DeleteFrameFile(NSString* trace_path) {
  [[NSFileManager defaultManager] removeItemAtPath:trace_path error:nil];
  [[NSFileManager defaultManager] removeItemAtPath:FrameMetadataPath(trace_path) error:nil];
}

}  // namespace

std::filesystem::path GpuLabFolder() {
  NSArray<NSURL*>* urls =
      [[NSFileManager defaultManager] URLsForDirectory:NSApplicationSupportDirectory
                                             inDomains:NSUserDomainMask];
  NSURL* support = urls.firstObject;
  std::filesystem::path folder =
      std::filesystem::path(support.fileSystemRepresentation) / "GPU Lab";
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  // Files visible before this move live in Documents/GPU Lab. Move each item
  // once into Application Support, where captures are private to the app.
  NSString* documents =
      NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
  std::filesystem::path legacy =
      std::filesystem::path(documents.fileSystemRepresentation) / "GPU Lab";
  if (legacy != folder && std::filesystem::exists(legacy, error)) {
    for (std::filesystem::directory_iterator it(legacy, error), end; !error && it != end;
         it.increment(error)) {
      std::filesystem::path destination = folder / it->path().filename();
      if (!std::filesystem::exists(destination, error)) {
        std::filesystem::rename(it->path(), destination, error);
        error.clear();
      }
    }
    std::filesystem::remove(legacy, error);
  }
  NSURL* folder_url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:folder.c_str()]
                                 isDirectory:YES];
  [folder_url setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
  return folder;
}

static bool CanCaptureGpuLabFrame(std::string* message) {
  NSURL* folder = [NSURL fileURLWithPath:[NSString stringWithUTF8String:GpuLabFolder().c_str()]
                             isDirectory:YES];
  NSNumber* free_bytes = nil;
  [folder getResourceValue:&free_bytes
                    forKey:NSURLVolumeAvailableCapacityForImportantUsageKey
                     error:nil];
  if (!free_bytes) {
    [folder getResourceValue:&free_bytes forKey:NSURLVolumeAvailableCapacityKey error:nil];
  }
  if (free_bytes && free_bytes.longLongValue < (1LL << 30)) {
    if (message) {
      *message = "Not enough free space to capture a frame (needs 1 GB).";
    }
    return false;
  }
  return true;
}

static void GpuLabRecordCaptureMetadata(const std::string& title, uint32_t title_id) {
  std::lock_guard<std::mutex> lock(metadata_mutex);
  NSString* manifest_path =
      [NSString stringWithUTF8String:(GpuLabFolder() / "capture_metadata.json").c_str()];
  NSString* title_text = title.empty() ? @"" : [NSString stringWithUTF8String:title.c_str()];
  NSDictionary* record = @{
    @"title" : title_text ?: @"",
    @"titleId" : [NSString stringWithFormat:@"%08X", title_id],
    @"captureTime" : @([NSDate date].timeIntervalSince1970),
  };
  NSData* old_data = [NSData dataWithContentsOfFile:manifest_path];
  id old_value =
      old_data ? [NSJSONSerialization JSONObjectWithData:old_data options:0 error:nil] : nil;
  NSMutableArray* records = [NSMutableArray array];
  if ([old_value isKindOfClass:[NSArray class]]) {
    [records addObjectsFromArray:old_value];
  }
  [records addObject:record];
  NSData* json = [NSJSONSerialization dataWithJSONObject:records
                                                 options:NSJSONWritingPrettyPrinted
                                                   error:nil];
  if (json) {
    [json writeToFile:manifest_path options:NSDataWritingAtomic error:nil];
  }
}

std::string CaptureGpuLabFrame(Emulator* emulator, std::string* refusal) {
  if (!CanCaptureGpuLabFrame(refusal)) {
    return {};
  }
  gpu::GraphicsSystem* graphics = emulator ? emulator->graphics_system() : nullptr;
  if (!graphics) {
    return {};
  }
  uint32_t title_id = emulator->title_id();
  if (!title_id) {
    title_id = emulator->game_config_title_id();
  }
  GpuLabRecordCaptureMetadata(emulator->title_name(), title_id);
  graphics->RequestFrameTrace();
  return xe::path_to_utf8(cvars::trace_gpu_prefix);
}

void SetGpuLabReplayRunner(std::function<bool(std::function<void()>)> new_runner) {
  std::lock_guard<std::mutex> lock(runner_mutex);
  runner = std::move(new_runner);
}

void ApplyGpuLabSettings() {
  // The app's working directory isn't writable: captured frames (the menu's
  // Capture Frame, or trace_gpu_frames) go to GPU Lab's folder.
  if (cvars::trace_gpu_prefix.is_relative()) {
    cvars::trace_gpu_prefix = GpuLabFolder();
  }
  // A launch argument (--metal_pass_metrics_interval) is kept, but only with
  // Share Diagnostics on.
  static const int32_t launch_interval = cvars::metal_pass_metrics_interval;
  int32_t interval = 0;
  if (MetricsAllowed()) {
    if (launch_interval > 0) {
      interval = launch_interval;
    } else if (MetricsSwitchOn()) {
      interval = kMetricsInterval;
    }
  }
  cvars::metal_pass_metrics_interval = interval;
  if (interval && cvars::metal_pass_metrics_file.empty()) {
    cvars::metal_pass_metrics_file = MetricsFile();
  }
  gpu::metal::MetalCommandProcessor::SetSwapObserverFactory(
      interval ? &gpu::metal::MetalPassMetrics::Make : nullptr);
  XELOGI("GPU Lab: per-pass metrics {}", interval ? "on" : "off");
  // At the end of each session, off the emulator's thread.
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    xe_ios_diagnostics_set_session_end_handler(^{
      dispatch_async(MetricsQueue(), ^{
        @autoreleasepool {
          QueueMetricsForUpload();
        }
      });
    });
  });
}

}  // namespace app
}  // namespace xe

// Trace Bench's viewer, hosted by XeniOS.

NSString* XeniaTraceViewerFolder() {
  return [NSString stringWithUTF8String:xe::app::GpuLabFolder().c_str()];
}

bool XeniaTraceViewerIsGpuLab() { return true; }

NSString* XeniaTraceViewerTitle(NSString* trace_path) {
  // What the GPU Lab list calls the capture.
  NSString* title = xe::app::EnsureFrameMetadata(trace_path)[@"title"];
  return title.length ? title : trace_path.lastPathComponent.stringByDeletingPathExtension;
}

void XeniaTraceViewerOpenTrace(NSString* path, UIViewController* viewer) {
  // The replay of this one ends as the viewer closes; the next one waits for it
  // on the emulator's thread.
  UIViewController* presenter = viewer.presentingViewController;
  XeniaTraceViewerQuit(viewer);
  [presenter dismissViewControllerAnimated:NO
                                completion:^{
                                  UIViewController* next = XeniaTraceViewerRootController(path);
                                  next.modalPresentationStyle = UIModalPresentationFullScreen;
                                  [presenter presentViewController:next animated:NO completion:nil];
                                }];
}

void XeniaTraceViewerStart(const std::string& path, xe::gpu::metal::TraceViewer* viewer,
                           void (^finished)(void)) {
  void (^done)(void) = [finished copy];
  bool started = xe::app::RunReplay([path, viewer, done]() {
    // The replay's settings, for this replay only.
    const std::string cpu = cvars::cpu;
    const uint32_t framerate_limit = cvars::framerate_limit;
    const bool framerate_limit_screen = cvars::framerate_limit_screen;
    const bool async_shader_compilation = cvars::async_shader_compilation;
    cvars::cpu = "none";
    cvars::framerate_limit = 0;
    cvars::framerate_limit_screen = false;
    cvars::target_trace_file = path;
    std::string name = std::filesystem::path(path).filename().string();
    int result = xe::gpu::metal::trace_view_main(
        {"XeniOS"},
        [viewer, name](xe::gpu::metal::MetalCommandProcessor* cp, xe::gpu::TracePlayer* player) {
          return viewer->Run(cp, player, name);
        });
    cvars::cpu = cpu;
    cvars::framerate_limit = framerate_limit;
    cvars::framerate_limit_screen = framerate_limit_screen;
    cvars::async_shader_compilation = async_shader_compilation;
    cvars::target_trace_file = std::filesystem::path();
    if (result) {
      XELOGW("GPU Lab: replay ended with {}", result);
      viewer->ReportFailure(result);
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      done();
      [done release];
    });
  });
  if (!started) {
    viewer->ReportFailure(-1);
    dispatch_async(dispatch_get_main_queue(), ^{
      done();
      [done release];
    });
  }
}

// Settings > GPU Lab.

typedef NS_ENUM(NSInteger, XeniaGpuLabSection) {
  XeniaGpuLabSectionFrames = 0,
  XeniaGpuLabSectionCount,
};

@interface XeniaGpuLabController : UITableViewController <UIDocumentPickerDelegate>
@property(nonatomic, assign) BOOL gameRunning;
- (void)openTrace:(NSString*)path;
- (void)refreshTraces;
- (void)confirmDelete:(NSString*)path;
- (void)confirmDeleteAll;
- (void)renameTrace:(NSString*)path;
- (void)confirmShare:(NSString*)path source:(UIView*)source;
- (void)playFrameButtonTapped:(UIButton*)sender;
@end

@implementation XeniaGpuLabController {
  NSArray<NSString*>* _traces;
  UIDocumentPickerViewController* _picker;
}

- (void)dealloc {
  [_traces release];
  [_picker release];
  [super dealloc];
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.title = @"GPU Lab";
  self.tableView.backgroundColor = [XeniaTheme bgPrimary];
  if (xe_host_is_mac()) {
    // A Mac's Settings page: the form's rows and gaps (ios_mac_form.h) on the art wash.
    self.viewRespectsSystemMinimumLayoutMargins = NO;
    self.tableView.sectionHeaderTopPadding = 0.0;
    self.tableView.rowHeight = UITableViewAutomaticDimension;
    self.tableView.estimatedRowHeight = kXEMacFormRowMinHeight;
    XEUseArtWash(self);
  }
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  if (xe_host_is_mac()) {
    XEMacFormLayoutTable(self.tableView);
  }
}

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  [_traces release];
  _traces = [XeniaTraceViewerTraces() retain];
  for (NSString* path in _traces) {
    xe::app::EnsureFrameMetadata(path);
  }
  [self.tableView reloadData];
  // A Mac's sheet closes with Done at the bottom of the page (XESetSheetClose).
  XEAttachFormCommit(self);
}

- (NSInteger)numberOfSectionsInTableView:(UITableView*)tableView {
  return XeniaGpuLabSectionCount;
}

- (NSInteger)tableView:(UITableView*)tableView numberOfRowsInSection:(NSInteger)section {
  return NSInteger(_traces.count) + 2;
}

- (NSString*)tableView:(UITableView*)tableView titleForHeaderInSection:(NSInteger)section {
  return @"Captured Frames";
}

- (UIView*)tableView:(UITableView*)tableView viewForHeaderInSection:(NSInteger)section {
  if (section != XeniaGpuLabSectionFrames) {
    return nil;
  }
  unsigned long long bytes = 0;
  for (NSString* path in _traces) {
    NSDictionary* attributes = [[NSFileManager defaultManager] attributesOfItemAtPath:path
                                                                                error:nil];
    bytes += attributes.fileSize;
  }
  UIView* header = [[[UIView alloc] initWithFrame:CGRectMake(0, 0, tableView.bounds.size.width, 52)]
      autorelease];
  header.backgroundColor = UIColor.clearColor;
  UILabel* title = [[[UILabel alloc]
      initWithFrame:CGRectMake(16, 4, tableView.bounds.size.width - 32, 22)] autorelease];
  title.text = @"Captured Frames";
  title.font = xe_host_is_mac() ? xe_scaled_system_font(UIFontTextStyleHeadline, 17.0,
                                                        UIFontWeightSemibold)
                                : [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline];
  title.textColor = [XeniaTheme textPrimary];
  UILabel* summary = [[[UILabel alloc]
      initWithFrame:CGRectMake(16, 27, tableView.bounds.size.width - 32, 18)] autorelease];
  summary.text = [NSString
      stringWithFormat:@"%lu frames · %.1f MB", (unsigned long)_traces.count, bytes / 1048576.0];
  summary.font = xe_host_is_mac()
                     ? xe_scaled_system_font(UIFontTextStyleFootnote, 13.0, UIFontWeightRegular)
                     : [UIFont preferredFontForTextStyle:UIFontTextStyleCaption1];
  summary.textColor = [XeniaTheme textSecondary];
  [header addSubview:title];
  [header addSubview:summary];
  return header;
}

- (CGFloat)tableView:(UITableView*)tableView heightForHeaderInSection:(NSInteger)section {
  return 52.0;
}

- (NSString*)tableView:(UITableView*)tableView titleForFooterInSection:(NSInteger)section {
  return @"Captured frames contain the game's own graphics code and data. Keep them for your own "
         @"devices — don't post or send them to other people.";
}

- (UIView*)tableView:(UITableView*)tableView viewForFooterInSection:(NSInteger)section {
  return xe_host_is_mac()
             ? XEMacFormFooterView(tableView,
                                   [self tableView:tableView titleForFooterInSection:section], nil)
             : nil;
}

- (CGFloat)tableView:(UITableView*)tableView heightForFooterInSection:(NSInteger)section {
  return xe_host_is_mac()
             ? XEMacFormViewHeight(tableView,
                                   [self tableView:tableView viewForFooterInSection:section])
             : UITableViewAutomaticDimension;
}

- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  UITableViewCell* cell = [[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault
                                                  reuseIdentifier:nil] autorelease];
  cell.backgroundColor = [XeniaTheme bgSurface];
  UIListContentConfiguration* c = [UIListContentConfiguration subtitleCellConfiguration];
  c.textProperties.color = [XeniaTheme textPrimary];
  c.secondaryTextProperties.color = [XeniaTheme textSecondary];
  if (indexPath.section == XeniaGpuLabSectionFrames) {
    if (indexPath.row < _traces.count) {
      NSString* path = _traces[indexPath.row];
      NSDictionary* attributes = [[NSFileManager defaultManager] attributesOfItemAtPath:path
                                                                                  error:nil];
      NSDictionary* metadata = xe::app::EnsureFrameMetadata(path);
      c.text = metadata[@"title"] ?: path.lastPathComponent.stringByDeletingPathExtension;
      c.secondaryText = [NSString
          stringWithFormat:@"%@ · %.1f MB",
                           [NSDateFormatter localizedStringFromDate:attributes.fileModificationDate
                                                          dateStyle:NSDateFormatterShortStyle
                                                          timeStyle:NSDateFormatterShortStyle],
                           attributes.fileSize / 1048576.0];
      c.image = [UIImage systemImageNamed:@"film.stack"];
      c.imageProperties.tintColor = [XeniaTheme accent];
      UIButton* play_button = [UIButton buttonWithType:UIButtonTypeSystem];
      play_button.frame = CGRectMake(0, 0, 44, 44);
      [play_button setImage:[UIImage systemImageNamed:@"play.fill"] forState:UIControlStateNormal];
      play_button.tintColor = [XeniaTheme accent];
      play_button.accessibilityLabel = @"Play Frame";
      play_button.tag = indexPath.row;
      [play_button addTarget:self
                      action:@selector(playFrameButtonTapped:)
            forControlEvents:UIControlEventTouchUpInside];
      UIButton* menu_button = [UIButton buttonWithType:UIButtonTypeSystem];
      menu_button.frame = CGRectMake(0, 0, 44, 44);
      [menu_button setImage:[UIImage systemImageNamed:@"ellipsis"] forState:UIControlStateNormal];
      menu_button.tintColor = [XeniaTheme textSecondary];
      menu_button.accessibilityLabel = @"More Actions";
      UIAction* replay = [UIAction actionWithTitle:@"Replay"
                                             image:[UIImage systemImageNamed:@"play.fill"]
                                        identifier:nil
                                           handler:^(__kindof UIAction* action) {
                                             [self openTrace:path];
                                           }];
      NSString* share_title = xe_host_is_mac() ? @"Share…" : @"Send to Mac / Share";
      UIAction* share = [UIAction actionWithTitle:share_title
                                            image:[UIImage systemImageNamed:@"square.and.arrow.up"]
                                       identifier:nil
                                          handler:^(__kindof UIAction* action) {
                                            [self confirmShare:path source:menu_button];
                                          }];
      UIAction* rename = [UIAction actionWithTitle:@"Rename"
                                             image:[UIImage systemImageNamed:@"pencil"]
                                        identifier:nil
                                           handler:^(__kindof UIAction* action) {
                                             [self renameTrace:path];
                                           }];
      UIAction* delete_action = [UIAction actionWithTitle:@"Delete"
                                                    image:[UIImage systemImageNamed:@"trash"]
                                               identifier:nil
                                                  handler:^(__kindof UIAction* action) {
                                                    [self confirmDelete:path];
                                                  }];
      delete_action.attributes = UIMenuElementAttributesDestructive;
      menu_button.menu = [UIMenu menuWithChildren:@[ replay, share, rename, delete_action ]];
      menu_button.showsMenuAsPrimaryAction = YES;
      UIStackView* actions = [[[UIStackView alloc]
          initWithArrangedSubviews:@[ play_button, menu_button ]] autorelease];
      actions.axis = UILayoutConstraintAxisHorizontal;
      actions.spacing = 0;
      actions.frame = CGRectMake(0, 0, 88, 44);
      cell.accessoryView = actions;
    } else if (indexPath.row == _traces.count) {
      c.text = @"Delete All Frames…";
      c.textProperties.color = _traces.count ? [XeniaTheme statusError] : [XeniaTheme textMuted];
      cell.selectionStyle =
          _traces.count ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
    } else {
      c.text = @"Open a Frame…";
      c.image = [UIImage systemImageNamed:@"square.and.arrow.down"];
      c.imageProperties.tintColor = [XeniaTheme accent];
    }
  }
  if (xe_host_is_mac()) {
    // The form's 13-pt rows with their padding, not the Mac idiom's compact list rows.
    c.textProperties.font = xe_scaled_system_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
    c.secondaryTextProperties.font =
        xe_scaled_system_font(UIFontTextStyleFootnote, 13.0, UIFontWeightRegular);
    c = XEMacFormListContent(c);
  }
  cell.contentConfiguration = c;
  return cell;
}

- (void)playFrameButtonTapped:(UIButton*)sender {
  if (sender.tag < _traces.count) {
    [self openTrace:_traces[sender.tag]];
  }
}

- (BOOL)tableView:(UITableView*)tableView canEditRowAtIndexPath:(NSIndexPath*)indexPath {
  return indexPath.section == XeniaGpuLabSectionFrames && _traces.count;
}

- (void)tableView:(UITableView*)tableView
    commitEditingStyle:(UITableViewCellEditingStyle)style
     forRowAtIndexPath:(NSIndexPath*)indexPath {
  if (style != UITableViewCellEditingStyleDelete) {
    return;
  }
  xe::app::DeleteFrameFile(_traces[indexPath.row]);
  [_traces release];
  _traces = [XeniaTraceViewerTraces() retain];
  [tableView reloadData];
}

- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];
  if (indexPath.section == XeniaGpuLabSectionFrames) {
    if (indexPath.row == _traces.count) {
      if (_traces.count) {
        [self confirmDeleteAll];
      }
      return;
    }
    if (indexPath.row > _traces.count) {
      _picker = [[UIDocumentPickerViewController alloc]
          initForOpeningContentTypes:@[ [UTType typeWithFilenameExtension:@"xtr"] ?: UTTypeData ]
                              asCopy:YES];
      _picker.delegate = self;
      [self presentViewController:_picker animated:YES completion:nil];
      return;
    }
    [self openTrace:_traces[indexPath.row]];
    return;
  }
}

- (void)openTrace:(NSString*)path {
  if (self.gameRunning) {
    UIAlertController* alert =
        [UIAlertController alertControllerWithTitle:@"Stop the Game First"
                                            message:@"A frame replays once no game is running."
                                     preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK"
                                              style:UIAlertActionStyleCancel
                                            handler:nil]];
    [self presentViewController:alert animated:YES completion:nil];
    return;
  }
  UIViewController* viewer = XeniaTraceViewerRootController(path);
  viewer.modalPresentationStyle = UIModalPresentationFullScreen;
  viewer.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
  [self presentViewController:viewer animated:YES completion:nil];
}

- (void)refreshTraces {
  [_traces release];
  _traces = [XeniaTraceViewerTraces() retain];
  for (NSString* path in _traces) {
    xe::app::EnsureFrameMetadata(path);
  }
  [self.tableView reloadSections:[NSIndexSet indexSetWithIndex:XeniaGpuLabSectionFrames]
                withRowAnimation:UITableViewRowAnimationNone];
}

- (void)confirmDelete:(NSString*)path {
  UIAlertController* alert =
      [UIAlertController alertControllerWithTitle:@"Delete Frame?"
                                          message:@"This permanently deletes the captured frame."
                                   preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:@"Cancel"
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  [alert addAction:[UIAlertAction actionWithTitle:@"Delete"
                                            style:UIAlertActionStyleDestructive
                                          handler:^(__unused UIAlertAction* action) {
                                            xe::app::DeleteFrameFile(path);
                                            [self refreshTraces];
                                          }]];
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)confirmDeleteAll {
  UIAlertController* alert =
      [UIAlertController alertControllerWithTitle:@"Delete All Frames?"
                                          message:@"This permanently deletes all captured frames."
                                   preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:@"Cancel"
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  [alert addAction:[UIAlertAction actionWithTitle:@"Delete All"
                                            style:UIAlertActionStyleDestructive
                                          handler:^(__unused UIAlertAction* action) {
                                            for (NSString* path in _traces) {
                                              xe::app::DeleteFrameFile(path);
                                            }
                                            NSString* metadata_path = [NSString
                                                stringWithUTF8String:(xe::app::GpuLabFolder() /
                                                                      "capture_metadata.json")
                                                                         .c_str()];
                                            [[NSFileManager defaultManager]
                                                removeItemAtPath:metadata_path
                                                           error:nil];
                                            [self refreshTraces];
                                          }]];
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)renameTrace:(NSString*)path {
  UIAlertController* alert =
      [UIAlertController alertControllerWithTitle:@"Rename Frame"
                                          message:nil
                                   preferredStyle:UIAlertControllerStyleAlert];
  [alert addTextFieldWithConfigurationHandler:^(UITextField* field) {
    field.text = xe::app::EnsureFrameMetadata(path)[@"title"]
                     ?: path.lastPathComponent.stringByDeletingPathExtension;
    field.clearButtonMode = UITextFieldViewModeWhileEditing;
  }];
  [alert addAction:[UIAlertAction actionWithTitle:@"Cancel"
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  [alert
      addAction:[UIAlertAction
                    actionWithTitle:@"Rename"
                              style:UIAlertActionStyleDefault
                            handler:^(__unused UIAlertAction* action) {
                              NSString* base = [alert.textFields.firstObject.text
                                  stringByTrimmingCharactersInSet:
                                      NSCharacterSet.whitespaceAndNewlineCharacterSet];
                              if (!base.length || [base containsString:@"/"] ||
                                  [base containsString:@"\\"] || [base containsString:@":"]) {
                                return;
                              }
                              NSString* destination = [[path.stringByDeletingLastPathComponent
                                  stringByAppendingPathComponent:base]
                                  stringByAppendingPathExtension:@"xtr"];
                              if (![[NSFileManager defaultManager] fileExistsAtPath:destination]) {
                                NSMutableDictionary* metadata =
                                    [[xe::app::EnsureFrameMetadata(path) mutableCopy] autorelease];
                                metadata[@"title"] = base;
                                if ([[NSFileManager defaultManager] moveItemAtPath:path
                                                                            toPath:destination
                                                                             error:nil]) {
                                  xe::app::WriteFrameMetadata(destination, metadata);
                                  [[NSFileManager defaultManager]
                                      removeItemAtPath:xe::app::FrameMetadataPath(path)
                                                 error:nil];
                                  [self refreshTraces];
                                }
                              }
                            }]];
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)confirmShare:(NSString*)path source:(UIView*)source {
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:@"Only for your own devices"
                       message:@"This frame contains the game's graphics code and data, which "
                               @"belong to the game's publisher. Send it only to your own devices. "
                               @"Don't share it with others or post it online."
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:@"Cancel"
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  [alert
      addAction:[UIAlertAction
                    actionWithTitle:@"Send to My Device"
                              style:UIAlertActionStyleDefault
                            handler:^(__unused UIAlertAction* action) {
                              UIActivityViewController* share = [[[UIActivityViewController alloc]
                                  initWithActivityItems:@[ [NSURL fileURLWithPath:path] ]
                                  applicationActivities:nil] autorelease];
                              share.popoverPresentationController.sourceView = source ?: self.view;
                              share.popoverPresentationController.sourceRect =
                                  source ? source.bounds : self.view.bounds;
                              [self presentViewController:share animated:YES completion:nil];
                            }]];
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)documentPicker:(UIDocumentPickerViewController*)controller
    didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
  NSURL* source = urls.firstObject;
  if (!source) {
    return;
  }
  BOOL scoped = [source startAccessingSecurityScopedResource];
  NSString* base = source.lastPathComponent.stringByDeletingPathExtension;
  NSString* target = [[NSString stringWithUTF8String:xe::app::GpuLabFolder().c_str()]
      stringByAppendingPathComponent:[base stringByAppendingPathExtension:@"xtr"]];
  if ([[NSFileManager defaultManager] fileExistsAtPath:target]) {
    target = [[NSString stringWithUTF8String:xe::app::GpuLabFolder().c_str()]
        stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%@.xtr", base,
                                                                  NSUUID.UUID.UUIDString]];
  }
  [[NSFileManager defaultManager] copyItemAtURL:source
                                          toURL:[NSURL fileURLWithPath:target]
                                          error:nil];
  if (scoped) {
    [source stopAccessingSecurityScopedResource];
  }
  [_picker release];
  _picker = nil;
  [self refreshTraces];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
  [_picker release];
  _picker = nil;
}

@end

void XeniaGpuLabOpenFromLaunch(UIViewController* presenter) {
  static bool opened = false;
  if (opened || cvars::gpu_lab_open.empty() || presenter.presentedViewController) {
    return;
  }
  opened = true;
  std::filesystem::path path = xe::app::GpuLabFolder() / cvars::gpu_lab_open;
  UIViewController* viewer =
      XeniaTraceViewerRootController([NSString stringWithUTF8String:path.c_str()]);
  viewer.modalPresentationStyle = UIModalPresentationFullScreen;
  [presenter presentViewController:viewer animated:NO completion:nil];
}

UIViewController* XeniaGpuLabViewController(BOOL game_running) {
  XeniaGpuLabController* controller =
      [[[XeniaGpuLabController alloc] initWithStyle:UITableViewStyleInsetGrouped] autorelease];
  controller.gameRunning = game_running;
  return controller;
}

NSInteger XeniaGpuLabMetricsFrameCount(void) {
  NSString* text = [NSString stringWithContentsOfFile:xe::app::MetricsPath()
                                             encoding:NSUTF8StringEncoding
                                                error:nil];
  __block NSInteger lines = 0;
  [text enumerateLinesUsingBlock:^(NSString* line, BOOL*) {
    lines += line.length > 0;
  }];
  return lines;
}

NSString* XeniaGpuLabMetricsFilePath(void) { return xe::app::MetricsPath(); }

BOOL XeniaGpuLabPerPassMetricsEnabled(void) {
  return xe::app::MetricsAllowed() && xe::app::MetricsSwitchOn();
}

void XeniaGpuLabSetPerPassMetricsEnabled(BOOL enabled) {
  [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:xe::app::kMetricsKey];
}

void XeniaGpuLabDeleteMetrics(void) {
  [[NSFileManager defaultManager] removeItemAtPath:xe::app::MetricsPath() error:nil];
  xe::app::ForgetQueuedMetrics();
}

bool xe::app::GpuLabImportOpenedFrame(NSURL* url, UIViewController* presenter) {
  if (!url.isFileURL || ![[url.pathExtension lowercaseString] isEqualToString:@"xtr"] ||
      !presenter) {
    return false;
  }
  BOOL scoped = [url startAccessingSecurityScopedResource];
  NSString* base = url.lastPathComponent.stringByDeletingPathExtension;
  NSString* folder = [NSString stringWithUTF8String:xe::app::GpuLabFolder().c_str()];
  NSString* target =
      [folder stringByAppendingPathComponent:[base stringByAppendingPathExtension:@"xtr"]];
  if ([[NSFileManager defaultManager] fileExistsAtPath:target]) {
    target =
        [folder stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%@.xtr", base,
                                                                          NSUUID.UUID.UUIDString]];
  }
  NSError* error = nil;
  BOOL copied = [[NSFileManager defaultManager] copyItemAtURL:url
                                                        toURL:[NSURL fileURLWithPath:target]
                                                        error:&error];
  if (scoped) {
    [url stopAccessingSecurityScopedResource];
  }
  if (!copied) {
    XELOGW("GPU Lab: could not import frame: {}",
           error.localizedDescription.UTF8String ?: "unknown error");
    return true;
  }
  UIViewController* lab = XeniaGpuLabViewController(NO);
  UINavigationController* navigation =
      [[[UINavigationController alloc] initWithRootViewController:lab] autorelease];
  navigation.modalPresentationStyle = UIModalPresentationFormSheet;
  [presenter presentViewController:navigation animated:YES completion:nil];
  return true;
}
