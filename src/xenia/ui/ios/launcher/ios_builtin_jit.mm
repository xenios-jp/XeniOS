/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_builtin_jit.h"

#import <BackgroundTasks/BackgroundTasks.h>
#import <TargetConditionals.h>
#import <UIKit/UIKit.h>
#import <UserNotifications/UserNotifications.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <arpa/inet.h>
#include <dns_sd.h>
#include <unistd.h>
#include <csignal>
#include <cstdlib>

#include "xenia/base/logging.h"
#include "xenia/cpu/backend/jit_memory_ios.h"
#import "xenia/ui/ios/shared/ios_diagnostics.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"

NSErrorDomain const XeniaIOSBuiltInJITErrorDomain = @"XeniaIOSBuiltInJITErrorDomain";
NSNotificationName const XeniaIOSBuiltInJITPairingFileDidChangeNotification =
    @"XeniaIOSBuiltInJITPairingFileDidChangeNotification";

// The two halves of the connection to the helper. jit_helper_extension.swift
// declares the same selectors.
@protocol XEJITHelperService
- (void)enableJITForPID:(int32_t)pid pairingData:(NSData*)pairingData forceScript:(BOOL)forceScript;
- (void)pairDevice;
- (void)resetDeveloperDiskImage;
@end

@protocol XEJITHelperClient
- (void)helperStage:(NSInteger)stage fraction:(double)fraction;
- (void)helperLog:(NSString*)line;
- (void)helperPairingAdvertiseName:(NSString*)name
                              port:(NSInteger)port
                         txtRecord:(NSData*)txtRecord;
- (void)helperPairingStage:(NSInteger)stage;
- (void)helperPairingCode:(NSString*)code;
- (void)helperPairingFinishedWithData:(NSData*)data error:(NSString*)error;
- (void)helperFinishedWithError:(NSString*)error;
- (void)helperResetFinishedWithError:(NSString*)error;
@end

namespace {

NSString* const kHelperExecutableName = @"XeniOSJITHelper";
NSString* const kListenerEndpointKey = @"XEJITHelperListenerEndpoint";
NSString* const kPairingCodeNotification = @"xenia.jit-pairing-code";
// How long the helper waits to be picked in Settings (kPairingTimeout there).
constexpr NSTimeInterval kPairingSeconds = 600.0;
// What Settings > Privacy & Security > Developer Mode lists under "Pair with".
const char kPairableHostServiceType[] = "_remotepairing-pairable-host._tcp";
// A pairing file is a few kilobytes; anything far larger is some other file.
constexpr unsigned long long kMaxPairingFileSize = 1024 * 1024;
// From asking the system for the helper to its first message.
constexpr NSTimeInterval kHelperStartTimeout = 15.0;
// The system refuses to start the helper again right after it was stopped.
constexpr NSTimeInterval kHelperRestartDelay = 1.0;

enum class HelperRequest { kEnable, kResetDiskImage, kPair };

NSURL* PairingDirectoryURL() {
  NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory
                                                          inDomains:NSUserDomainMask]
                         .firstObject;
  return [documents URLByAppendingPathComponent:@"StikJIT" isDirectory:YES];
}

BOOL IsUsablePairingFile(NSURL* url) {
  NSNumber* size = nil;
  return [url getResourceValue:&size forKey:NSURLFileSizeKey error:nil] &&
         size.unsignedLongLongValue > 0 && size.unsignedLongLongValue <= kMaxPairingFileSize;
}

// A lockdown pairing file is the kind StikDebug and SideStore use. The helper
// needs a remote pairing, and since iOS 27 the device no longer answers a
// lockdown host over LocalDevVPN (measured on iOS 27.3: it resets the
// connection), so a remote pairing can't be made from one on the device.
// iloader writes both kinds into one file, which the helper can read.
BOOL IsLockdownPairing(NSDictionary* pairing) {
  return (pairing[@"HostCertificate"] || pairing[@"DeviceCertificate"]) &&
         !(pairing[@"private_key"] && pairing[@"public_key"] && pairing[@"identifier"]);
}

BOOL IsLockdownPairingFile(NSURL* url) {
  // Asked for on every refresh of the launcher: remembered per file state.
  static NSDate* checked_date;
  static BOOL checked_result;
  NSDate* date = nil;
  if (![url getResourceValue:&date forKey:NSURLContentModificationDateKey error:nil] || !date) {
    return NO;
  }
  if (checked_date && [checked_date isEqualToDate:date]) {
    return checked_result;
  }
  [checked_date release];
  checked_date = [date retain];
  checked_result = IsLockdownPairing([NSDictionary dictionaryWithContentsOfURL:url]);
  return checked_result;
}

NSString* LockdownPairingFileMessage() {
  return NSLocalizedString(
      @"That is a lockdown pairing file, the kind StikDebug uses. XeniOS needs a remote pairing "
      @"file: pair this device in XeniOS, or make one with iloader or idevice_pair.",
      @"Built-in JIT: the pairing file is of the kind that can't be used");
}

NSError* BuiltInJITError(NSInteger code, NSString* description) {
  return [NSError errorWithDomain:XeniaIOSBuiltInJITErrorDomain
                             code:code
                         userInfo:@{NSLocalizedDescriptionKey : description ?: @""}];
}

// Installers rename the helper with the app, so it is found by its executable.
NSString* HelperBundleIdentifier() {
  NSURL* plugins_url = NSBundle.mainBundle.builtInPlugInsURL;
  if (!plugins_url) {
    return nil;
  }
  NSArray<NSURL*>* items =
      [NSFileManager.defaultManager contentsOfDirectoryAtURL:plugins_url
                                  includingPropertiesForKeys:nil
                                                     options:NSDirectoryEnumerationSkipsHiddenFiles
                                                       error:nil];
  for (NSURL* url in items) {
    if (![url.pathExtension isEqualToString:@"appex"]) {
      continue;
    }
    NSDictionary* info =
        [NSDictionary dictionaryWithContentsOfURL:[url URLByAppendingPathComponent:@"Info.plist"]];
    if ([info[@"CFBundleExecutable"] isEqual:kHelperExecutableName] &&
        [info[@"CFBundleIdentifier"] isKindOfClass:[NSString class]]) {
      return info[@"CFBundleIdentifier"];
    }
  }
  return nil;
}

}  // namespace

@interface XeniaIOSBuiltInJIT () <NSXPCListenerDelegate, XEJITHelperClient>
- (void)pairingAdvertisementFinishedWithResult:(DNSServiceErrorType)result;
@end

// On the main queue, for the advertisement the shared object holds.
static void PairingAdvertisementReply(DNSServiceRef __unused service,
                                      DNSServiceFlags __unused flags, DNSServiceErrorType result,
                                      const char* __unused name, const char* __unused type,
                                      const char* __unused domain, void* context) {
  [(XeniaIOSBuiltInJIT*)context pairingAdvertisementFinishedWithResult:result];
}

@implementation XeniaIOSBuiltInJIT {
  // All of this is touched on the main thread only.
  BOOL _running;
  // Distinguishes this run of the helper from the ones before it, for the
  // handlers that outlive a run.
  NSUInteger _session;
  HelperRequest _request;
  NSData* _pairingData;
  void (^_pairingHandler)(XeniaIOSBuiltInJITPairingStage, NSString*);
  // The Bonjour service Settings finds the helper's pairing host by.
  DNSServiceRef _pairingAdvertisement;
  // What keeps XeniOS running behind Settings while it pairs: a continued
  // processing task (BGContinuedProcessingTask) where iOS has them, and the
  // timer that reports its progress. Without it iOS suspends XeniOS within
  // half a minute and the advertisement goes with it.
  id _pairingTask;
  NSTimer* _pairingProgressTimer;
  NSTimeInterval _pairingStart;
  BOOL _pairingSucceeded;
  UIBackgroundTaskIdentifier _backgroundTask;
  id _extension;  // NSExtension
  NSUUID* _requestIdentifier;
  NSXPCListener* _listener;
  NSXPCConnection* _connection;
  // When the last helper was stopped, for kHelperRestartDelay.
  NSTimeInterval _lastHelperStop;
  // The helper's last log line and how often it came again, so a helper stuck
  // repeating itself doesn't fill the log.
  NSString* _lastHelperLogLine;
  NSUInteger _helperLogRepeats;
  void (^_stageHandler)(XeniaIOSBuiltInJITStage, double);
  void (^_completion)(NSError*);
}

+ (XeniaIOSBuiltInJIT*)shared {
  static XeniaIOSBuiltInJIT* shared;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    shared = [[XeniaIOSBuiltInJIT alloc] init];
  });
  return shared;
}

+ (NSString*)unavailableReason {
  // Nothing it depends on changes while XeniOS runs.
  static NSString* reason;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    reason = [[self findUnavailableReason] copy];
  });
  return reason;
}

+ (NSString*)findUnavailableReason {
#if TARGET_OS_SIMULATOR || TARGET_OS_MACCATALYST
  return NSLocalizedString(@"Built-in JIT is for iPhone and iPad.",
                           @"Built-in JIT: why it is unavailable (not an iOS device)");
#else
  if (std::getenv("LC_HOME_PATH")) {
    return NSLocalizedString(
        @"XeniOS is running inside LiveContainer, which can't start the JIT helper. Use "
        @"StikDebug, with Use LiveContainer's Bundle ID turned on in LiveContainer.",
        @"Built-in JIT: why it is unavailable (LiveContainer)");
  }
  if (!HelperBundleIdentifier()) {
    return NSLocalizedString(
        @"This install of XeniOS doesn't include its JIT helper. Reinstall it and keep app "
        @"extensions when the installer asks (in SideStore: Keep App Extensions).",
        @"Built-in JIT: why it is unavailable (extension removed at install)");
  }
  if (!xe_has_get_task_allow_entitlement()) {
    return NSLocalizedString(
        @"This install of XeniOS wasn't signed for debugging (get-task-allow), which JIT "
        @"needs. Reinstall it with SideStore, AltStore or another installer that keeps it.",
        @"Built-in JIT: why it is unavailable (no get-task-allow)");
  }
  return nil;
#endif
}

+ (BOOL)isAvailable {
  return [self unavailableReason] == nil;
}

+ (BOOL)isReadyToUse {
  return [self hasPairingFile] && [self isAvailable];
}

+ (void)openPairingSettings {
  UIApplication* application = UIApplication.sharedApplication;
  // The top of Settings, where the steps start (Privacy & Security, then Developer Mode). iOS 27
  // refuses the deep link to Developer Mode, and UIApplicationOpenSettingsURLString lands on
  // Settings > Apps, so that is only the fallback.
  [application openURL:[NSURL URLWithString:@"App-prefs:"]
                options:@{}
      completionHandler:^(BOOL opened) {
        XELOGI("iOS built-in JIT: opening Settings for pairing ({})",
               opened ? "Settings" : "XeniOS's page");
        if (!opened) {
          [application openURL:[NSURL URLWithString:UIApplicationOpenSettingsURLString]
                        options:@{}
              completionHandler:nil];
        }
      }];
}

+ (NSURL*)pairingFileURL {
  return [PairingDirectoryURL() URLByAppendingPathComponent:@"pairingFile.plist"];
}

+ (BOOL)hasPairingFile {
  return IsUsablePairingFile([self pairingFileURL]) &&
         !IsLockdownPairingFile([self pairingFileURL]);
}

+ (BOOL)hasLockdownPairingFile {
  return IsUsablePairingFile([self pairingFileURL]) && IsLockdownPairingFile([self pairingFileURL]);
}

+ (BOOL)canPairInApp {
  if (@available(iOS 27.0, *)) {
    return [self isAvailable];
  }
  return NO;
}

+ (void)adoptPlacedPairingFile {
  // Where pairing tools put the file for other apps: the Documents folder
  // itself, under these names. A file there is newer than the one in use.
  NSURL* documents = PairingDirectoryURL().URLByDeletingLastPathComponent;
  for (NSString* name in
       @[ @"pairingFile.plist", @"rpPairingFile.plist", @"ALTPairingFile.mobiledevicepairing" ]) {
    NSURL* placed = [documents URLByAppendingPathComponent:name];
    if (!IsUsablePairingFile(placed) ||
        IsLockdownPairing([NSDictionary dictionaryWithContentsOfURL:placed])) {
      // Nothing, or a lockdown pairing file, which stays where its tool put it.
      continue;
    }
    NSFileManager* files = NSFileManager.defaultManager;
    NSURL* destination = [self pairingFileURL];
    [files createDirectoryAtURL:PairingDirectoryURL()
        withIntermediateDirectories:YES
                         attributes:nil
                              error:nil];
    [files removeItemAtURL:destination error:nil];
    NSError* error = nil;
    if (![files moveItemAtURL:placed toURL:destination error:&error]) {
      XELOGW("iOS built-in JIT: couldn't take over the placed pairing file: {}",
             error.localizedDescription.UTF8String ?: "");
      continue;
    }
    XELOGI("iOS built-in JIT: took over a pairing file placed in Documents");
    [NSNotificationCenter.defaultCenter
        postNotificationName:XeniaIOSBuiltInJITPairingFileDidChangeNotification
                      object:nil];
    return;
  }
}

+ (BOOL)importPairingFileAtURL:(NSURL*)url error:(NSError**)error {
  const BOOL scoped = [url startAccessingSecurityScopedResource];
  NSError* read_error = nil;
  NSData* data = [NSData dataWithContentsOfURL:url options:0 error:&read_error];
  if (scoped) {
    [url stopAccessingSecurityScopedResource];
  }
  NSDictionary* pairing = data ? [NSPropertyListSerialization propertyListWithData:data
                                                                           options:0
                                                                            format:nil
                                                                             error:nil]
                               : nil;
  NSError* failure = nil;
  if (!data) {
    failure = read_error;
  } else if ([pairing isKindOfClass:[NSDictionary class]] && IsLockdownPairing(pairing)) {
    failure = BuiltInJITError(1, LockdownPairingFileMessage());
  } else if (data.length == 0 || data.length > kMaxPairingFileSize) {
    failure = BuiltInJITError(
        1, NSLocalizedString(@"That file isn't a pairing file.",
                             @"Built-in JIT: the imported file is empty or far too large"));
  } else {
    NSURL* destination = [self pairingFileURL];
    NSError* write_error = nil;
    if (![NSFileManager.defaultManager
                   createDirectoryAtURL:destination.URLByDeletingLastPathComponent
            withIntermediateDirectories:YES
                             attributes:nil
                                  error:&write_error] ||
        ![data writeToURL:destination options:NSDataWritingAtomic error:&write_error]) {
      failure = write_error;
    }
  }
  if (failure) {
    XELOGW("iOS built-in JIT: pairing file import failed: {}",
           failure.localizedDescription.UTF8String ?: "");
    if (error) {
      *error = failure;
    }
    return NO;
  }
  // The file is the device's trust in whoever holds it: never log its contents.
  XELOGI("iOS built-in JIT: pairing file imported ({} bytes)", data.length);
  [NSNotificationCenter.defaultCenter
      postNotificationName:XeniaIOSBuiltInJITPairingFileDidChangeNotification
                    object:nil];
  return YES;
}

+ (void)removePairingFile {
  [NSFileManager.defaultManager removeItemAtURL:[self pairingFileURL] error:nil];
  XELOGI("iOS built-in JIT: pairing file removed");
  [NSNotificationCenter.defaultCenter
      postNotificationName:XeniaIOSBuiltInJITPairingFileDidChangeNotification
                    object:nil];
}

+ (NSString*)statusTextForStage:(XeniaIOSBuiltInJITStage)stage fraction:(double)fraction {
  switch (stage) {
    case XeniaIOSBuiltInJITStageStartingHelper:
      return NSLocalizedString(@"Starting the JIT helper...", @"Built-in JIT progress");
    case XeniaIOSBuiltInJITStageCheckingConnection:
      return NSLocalizedString(@"Checking LocalDevVPN...", @"Built-in JIT progress");
    case XeniaIOSBuiltInJITStageCheckingDiskImage:
      return NSLocalizedString(@"Checking the developer disk image...", @"Built-in JIT progress");
    case XeniaIOSBuiltInJITStageDownloadingDiskImage:
      if (fraction >= 0.0) {
        return
            [NSString localizedStringWithFormat:NSLocalizedString(
                                                    @"Downloading the developer disk image... %d%%",
                                                    @"Built-in JIT progress; %d is a percentage"),
                                                static_cast<int>(fraction * 100.0)];
      }
      return NSLocalizedString(@"Downloading the developer disk image...",
                               @"Built-in JIT progress");
    case XeniaIOSBuiltInJITStageMountingDiskImage:
      return NSLocalizedString(@"Mounting the developer disk image...", @"Built-in JIT progress");
    case XeniaIOSBuiltInJITStageVerifyingDiskImage:
      return NSLocalizedString(@"Checking the mounted disk image...", @"Built-in JIT progress");
    case XeniaIOSBuiltInJITStageAttaching:
      break;
  }
  return NSLocalizedString(@"Turning on JIT...", @"Built-in JIT progress");
}

- (BOOL)isRunning {
  return _running;
}

- (void)enableWithStageHandler:(void (^)(XeniaIOSBuiltInJITStage, double))stageHandler
                    completion:(void (^)(NSError*))completion {
  if (_running) {
    return;
  }
  NSString* unavailable = [XeniaIOSBuiltInJIT unavailableReason];
  NSData* pairing_data = unavailable || ![XeniaIOSBuiltInJIT hasPairingFile]
                             ? nil
                             : [NSData dataWithContentsOfURL:[XeniaIOSBuiltInJIT pairingFileURL]];
  if (unavailable || pairing_data.length == 0) {
    NSError* error = BuiltInJITError(
        2, unavailable
               ?: ([XeniaIOSBuiltInJIT hasLockdownPairingFile]
                       ? LockdownPairingFileMessage()
                       : NSLocalizedString(@"Pair this device with XeniOS first.",
                                           @"Built-in JIT: there is no pairing yet")));
    // Later, as every other failure arrives: the caller has returned by then.
    dispatch_async(dispatch_get_main_queue(), ^{
      if (completion) {
        completion(error);
      }
    });
    return;
  }
  _pairingData = [pairing_data retain];
  [self startRequest:HelperRequest::kEnable stageHandler:stageHandler completion:completion];
}

- (void)resetDeveloperDiskImageWithCompletion:(void (^)(NSError*))completion {
  if (_running) {
    if (completion) {
      completion(BuiltInJITError(
          3, NSLocalizedString(@"The JIT helper is busy. Try again in a moment.",
                               @"Built-in JIT: a helper request is already running")));
    }
    return;
  }
  NSString* unavailable = [XeniaIOSBuiltInJIT unavailableReason];
  if (unavailable) {
    if (completion) {
      completion(BuiltInJITError(2, unavailable));
    }
    return;
  }
  [self startRequest:HelperRequest::kResetDiskImage stageHandler:nil completion:completion];
}

- (void)pairThisDeviceWithStageHandler:(void (^)(XeniaIOSBuiltInJITPairingStage, NSString*))handler
                            completion:(void (^)(NSError*))completion {
  NSString* unavailable =
      _running ? NSLocalizedString(@"The JIT helper is busy. Try again in a moment.",
                                   @"Built-in JIT: a helper request is already running")
               : ([XeniaIOSBuiltInJIT canPairInApp]
                      ? nil
                      : ([XeniaIOSBuiltInJIT unavailableReason]
                             ?: NSLocalizedString(@"Pairing in XeniOS needs iOS 27 or later.",
                                                  @"Built-in JIT: in-app pairing unavailable")));
  if (unavailable) {
    NSError* error = BuiltInJITError(_running ? 3 : 2, unavailable);
    dispatch_async(dispatch_get_main_queue(), ^{
      if (completion) {
        completion(error);
      }
    });
    return;
  }
  _pairingHandler = [handler copy];
  // The code is typed in Settings, with XeniOS behind it: it goes out as a
  // notification, and XeniOS asks to keep running meanwhile.
  [[UNUserNotificationCenter currentNotificationCenter]
      requestAuthorizationWithOptions:UNAuthorizationOptionAlert | UNAuthorizationOptionSound
                    completionHandler:^(BOOL __unused granted, NSError* __unused error){
                    }];
  _backgroundTask = [UIApplication.sharedApplication
      beginBackgroundTaskWithName:@"xenia.jit-pairing"
                expirationHandler:^{
                  xe_ios_diagnostics_note_lifecycle(XeIOSEventBackgroundTaskExpired);
                  [self endBackgroundTask];
                }];
  _pairingSucceeded = NO;
  [self startRequest:HelperRequest::kPair stageHandler:nil completion:completion];
  [self beginPairingTaskForSession:_session];
}

// Asks iOS to let the pairing go on while XeniOS is behind Settings. iOS shows
// the task and its text while it runs.
- (void)beginPairingTaskForSession:(NSUInteger)session {
#if !TARGET_OS_MACCATALYST
  if (@available(iOS 26.0, *)) {
    // One identifier a pairing, under the wildcard in the Info.plist.
    NSString* identifier =
        [NSString stringWithFormat:@"%@.jit-pairing.%lu", NSBundle.mainBundle.bundleIdentifier,
                                   static_cast<unsigned long>(session)];
    const BOOL registered = [BGTaskScheduler.sharedScheduler
        registerForTaskWithIdentifier:identifier
                           usingQueue:dispatch_get_main_queue()
                        launchHandler:^(BGTask* task) {
                          if (session != self->_session || !self->_running ||
                              ![task isKindOfClass:[BGContinuedProcessingTask class]]) {
                            [task setTaskCompletedWithSuccess:NO];
                            return;
                          }
                          [self pairingTaskStarted:(BGContinuedProcessingTask*)task];
                        }];
    BGContinuedProcessingTaskRequest* request = [[[BGContinuedProcessingTaskRequest alloc]
        initWithIdentifier:identifier
                     title:NSLocalizedString(@"Pairing with XeniOS",
                                             @"Background task title while pairing")
                  subtitle:NSLocalizedString(@"In Settings, tap Pair with XeniOS",
                                             @"Background task text while pairing")] autorelease];
    request.strategy = BGContinuedProcessingTaskRequestSubmissionStrategyFail;
    NSError* error = nil;
    if (!registered || ![BGTaskScheduler.sharedScheduler submitTaskRequest:request error:&error]) {
      XELOGW("iOS built-in JIT: no background time for the pairing beyond the first half minute "
             "(registered {}, {} {})",
             registered ? 1 : 0, error.domain.UTF8String ?: "", static_cast<long>(error.code));
    }
  }
#endif
}

#if !TARGET_OS_MACCATALYST
- (void)pairingTaskStarted:(BGContinuedProcessingTask*)task API_AVAILABLE(ios(26.0)) {
  XELOGI("iOS built-in JIT: the pairing may go on in the background");
  _pairingTask = [task retain];
  _pairingStart = NSDate.timeIntervalSinceReferenceDate;
  task.progress.totalUnitCount = static_cast<int64_t>(kPairingSeconds);
  task.expirationHandler = ^{
    // iOS, or the person from the task's own display, ended it.
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->_pairingTask != task) {
        return;
      }
      XELOGW("iOS built-in JIT: iOS ended the pairing's background time");
      [self finishWithError:BuiltInJITError(
                                12, NSLocalizedString(@"The pairing was stopped. Try again.",
                                                      @"Built-in JIT: the background task for "
                                                      @"pairing was ended"))];
    });
  };
  // iOS ends a task that reports no progress; this one's is the time it waits.
  _pairingProgressTimer = [[NSTimer
      scheduledTimerWithTimeInterval:2.0
                             repeats:YES
                               block:^(NSTimer* __unused timer) {
                                 const NSTimeInterval waited =
                                     NSDate.timeIntervalSinceReferenceDate - self->_pairingStart;
                                 task.progress.completedUnitCount = static_cast<int64_t>(
                                     waited < kPairingSeconds - 1.0 ? waited
                                                                    : kPairingSeconds - 1.0);
                               }] retain];
}
#endif

- (void)endPairingTask {
  [_pairingProgressTimer invalidate];
  [_pairingProgressTimer release];
  _pairingProgressTimer = nil;
#if !TARGET_OS_MACCATALYST
  if (@available(iOS 26.0, *)) {
    if (_pairingTask) {
      BGContinuedProcessingTask* task = (BGContinuedProcessingTask*)_pairingTask;
      // Its handler holds the task.
      task.expirationHandler = nil;
      [task setTaskCompletedWithSuccess:_pairingSucceeded];
    }
  }
#endif
  [_pairingTask release];
  _pairingTask = nil;
}

- (void)endBackgroundTask {
  if (_backgroundTask != UIBackgroundTaskInvalid) {
    const UIBackgroundTaskIdentifier task = _backgroundTask;
    _backgroundTask = UIBackgroundTaskInvalid;
    [UIApplication.sharedApplication endBackgroundTask:task];
  }
}

- (void)cancel {
  if (!_running) {
    return;
  }
  XELOGI("iOS built-in JIT: cancelled");
  [self endSession];
}

// Asks the system to start the helper, giving it the listener it calls back on.
// NSExtension is how one app extension of this kind gets started by its own
// app; it has no public interface on iOS.
- (void)startRequest:(HelperRequest)request
        stageHandler:(void (^)(XeniaIOSBuiltInJITStage, double))stageHandler
          completion:(void (^)(NSError*))completion {
  _running = YES;
  _request = request;
  const NSUInteger session = ++_session;
  _stageHandler = [stageHandler copy];
  _completion = [completion copy];
  if (_stageHandler) {
    _stageHandler(XeniaIOSBuiltInJITStageStartingHelper, -1.0);
  }
  const NSTimeInterval since_stop = NSDate.timeIntervalSinceReferenceDate - _lastHelperStop;
  const NSTimeInterval wait =
      since_stop < kHelperRestartDelay ? kHelperRestartDelay - since_stop : 0.0;
  // Never inside the caller's own call: failures reach it like any later one.
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(wait * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   if (session == self->_session && self->_running) {
                     [self startHelperForSession:session];
                   }
                 });
}

- (void)startHelperForSession:(NSUInteger)session {
  NSString* identifier = HelperBundleIdentifier();
  Class extension_class = NSClassFromString(@"NSExtension");
  SEL create_selector =
      NSSelectorFromString(@"extensionWithIdentifier:excludingDisabledExtensions:error:");
  SEL begin_selector = NSSelectorFromString(@"beginExtensionRequestWithInputItems:error:");
  NSError* start_error = nil;
  id extension = nil;
  if (identifier && [extension_class respondsToSelector:create_selector]) {
    extension = ((id (*)(Class, SEL, NSString*, BOOL, NSError**))objc_msgSend)(
        extension_class, create_selector, identifier, NO, &start_error);
  }
  if (!extension || ![extension respondsToSelector:begin_selector]) {
    XELOGE("iOS built-in JIT: the system didn't offer the helper extension: {}",
           start_error.localizedDescription.UTF8String ?: "no NSExtension");
    [self finishWithError:BuiltInJITError(
                              4, NSLocalizedString(
                                     @"iOS didn't find the JIT helper. Reinstall XeniOS and "
                                     @"keep app extensions when the installer asks.",
                                     @"Built-in JIT: the helper extension is not registered"))];
    return;
  }
  _extension = [extension retain];

  // The helper stopping on its own: a crash, or the system ending it.
  SEL interruption_selector = NSSelectorFromString(@"setRequestInterruptionBlock:");
  if ([extension respondsToSelector:interruption_selector]) {
    void (^interrupted)(NSUUID*) = ^(NSUUID* __unused request_identifier) {
      dispatch_async(dispatch_get_main_queue(), ^{
        if (session == self->_session && self->_running) {
          XELOGW("iOS built-in JIT: the helper stopped");
          [self finishWithError:BuiltInJITError(
                                    5, NSLocalizedString(
                                           @"The JIT helper stopped before it finished. Try "
                                           @"again.",
                                           @"Built-in JIT: the helper process ended early"))];
        }
      });
    };
    ((void (*)(id, SEL, id))objc_msgSend)(extension, interruption_selector, interrupted);
  }

  _listener = [[NSXPCListener anonymousListener] retain];
  _listener.delegate = self;
  [_listener resume];
  NSExtensionItem* item = [[[NSExtensionItem alloc] init] autorelease];
  item.userInfo = @{kListenerEndpointKey : _listener.endpoint};
  NSUUID* request_identifier = ((id (*)(id, SEL, NSArray*, NSError**))objc_msgSend)(
      extension, begin_selector, @[ item ], &start_error);
  if (!request_identifier) {
    XELOGE("iOS built-in JIT: the helper didn't start: {}",
           start_error.localizedDescription.UTF8String ?: "");
    [self finishWithError:BuiltInJITError(
                              6,
                              [NSString stringWithFormat:NSLocalizedString(
                                                             @"The JIT helper didn't start: %@",
                                                             @"Built-in JIT: starting the helper "
                                                             @"failed; %@ is the system's reason"),
                                                         start_error.localizedDescription ?: @""])];
    return;
  }
  _requestIdentifier = [request_identifier retain];

  dispatch_after(
      dispatch_time(DISPATCH_TIME_NOW, (int64_t)(kHelperStartTimeout * NSEC_PER_SEC)),
      dispatch_get_main_queue(), ^{
        if (session == self->_session && self->_running && !self->_connection) {
          XELOGE("iOS built-in JIT: the helper never connected");
          [self finishWithError:BuiltInJITError(
                                    7, NSLocalizedString(@"The JIT helper didn't respond. Try "
                                                         @"again, or restart XeniOS.",
                                                         @"Built-in JIT: the helper started but "
                                                         @"never connected"))];
        }
      });
}

// Stops the helper and forgets this run. The helper also exits by itself when
// its connection goes away.
- (void)endSession {
  ++_session;
  _running = NO;
  if (_extension) {
    _lastHelperStop = NSDate.timeIntervalSinceReferenceDate;
  }
  [_lastHelperLogLine release];
  _lastHelperLogLine = nil;
  _helperLogRepeats = 0;
  NSXPCConnection* connection = _connection;
  _connection = nil;
  [connection invalidate];
  [connection release];
  if (_extension) {
    SEL kill_selector = NSSelectorFromString(@"_kill:");
    if ([_extension respondsToSelector:kill_selector]) {
      ((void (*)(id, SEL, int))objc_msgSend)(_extension, kill_selector, SIGKILL);
    }
    [_extension release];
    _extension = nil;
  }
  [_requestIdentifier release];
  _requestIdentifier = nil;
  [_listener invalidate];
  [_listener release];
  _listener = nil;
  [_pairingData release];
  _pairingData = nil;
  [_pairingHandler release];
  _pairingHandler = nil;
  if (_pairingAdvertisement) {
    DNSServiceRefDeallocate(_pairingAdvertisement);
    _pairingAdvertisement = nullptr;
  }
  [self endPairingTask];
  [self endBackgroundTask];
  [[UNUserNotificationCenter currentNotificationCenter]
      removeDeliveredNotificationsWithIdentifiers:@[ kPairingCodeNotification ]];
  [_stageHandler release];
  _stageHandler = nil;
  [_completion release];
  _completion = nil;
}

- (void)finishWithError:(NSError*)error {
  void (^completion)(NSError*) = [_completion retain];
  [self endSession];
  if (completion) {
    completion(error);
    [completion release];
  }
}

#pragma mark - NSXPCListenerDelegate

- (BOOL)listener:(NSXPCListener*)listener shouldAcceptNewConnection:(NSXPCConnection*)connection {
  connection.exportedInterface =
      [NSXPCInterface interfaceWithProtocol:@protocol(XEJITHelperClient)];
  connection.exportedObject = self;
  connection.remoteObjectInterface =
      [NSXPCInterface interfaceWithProtocol:@protocol(XEJITHelperService)];
  [connection resume];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (listener != self->_listener || self->_connection) {
      // A run that has ended, or a second caller: only the helper is expected.
      [connection invalidate];
      return;
    }
    self->_connection = [connection retain];
    const NSUInteger session = self->_session;
    // The helper going away with no message in flight: only the connection says so.
    void (^lost)(void) = ^{
      dispatch_async(dispatch_get_main_queue(), ^{
        if (session == self->_session && self->_running) {
          XELOGW("iOS built-in JIT: lost the connection to the helper");
          [self finishWithError:BuiltInJITError(
                                    5, NSLocalizedString(
                                           @"The JIT helper stopped before it finished. Try "
                                           @"again.",
                                           @"Built-in JIT: the helper process ended early"))];
        }
      });
    };
    connection.invalidationHandler = lost;
    connection.interruptionHandler = lost;
    id<XEJITHelperService> helper =
        [connection remoteObjectProxyWithErrorHandler:^(NSError* error) {
          XELOGW("iOS built-in JIT: message to the helper failed: {}",
                 error.localizedDescription.UTF8String ?: "");
          lost();
        }];
    if (self->_request == HelperRequest::kResetDiskImage) {
      [helper resetDeveloperDiskImage];
      return;
    }
    if (self->_request == HelperRequest::kPair) {
      XELOGI("iOS built-in JIT: asking the helper to pair this device");
      [helper pairDevice];
      return;
    }
    // Where XeniOS will ask the tool to prepare its code region, the tool must
    // be running the script that answers, whatever the helper detects itself.
    const BOOL force_script = xe::cpu::backend::IOSJitMemory::NeedsToolPreparation() ? YES : NO;
    XELOGI("iOS built-in JIT: asking the helper to attach (script forced: {})", force_script);
    [helper enableJITForPID:getpid() pairingData:self->_pairingData forceScript:force_script];
  });
  return YES;
}

#pragma mark - XEJITHelperClient (called on the connection's queue)

- (void)helperStage:(NSInteger)stage fraction:(double)fraction {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection == self->_connection && self->_stageHandler) {
      self->_stageHandler(static_cast<XeniaIOSBuiltInJITStage>(stage), fraction);
    }
  });
}

- (void)helperLog:(NSString*)line {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection != self->_connection && self->_connection) {
      return;
    }
    if (self->_lastHelperLogLine && [line isEqualToString:self->_lastHelperLogLine]) {
      // Say that it repeats, at 10, 100, 1000... times.
      NSUInteger repeats = ++self->_helperLogRepeats;
      NSUInteger power = 10;
      while (power < repeats) {
        power *= 10;
      }
      if (repeats == power) {
        XELOGI("iOS built-in JIT helper: (repeated {} times) {}", repeats, line.UTF8String ?: "");
      }
      return;
    }
    [self->_lastHelperLogLine release];
    self->_lastHelperLogLine = [line copy];
    self->_helperLogRepeats = 0;
    XELOGI("iOS built-in JIT helper: {}", line.UTF8String ?: "");
  });
}

// The helper holds the pairing host's socket; the service that leads Settings
// to it is published here, where iOS allows it.
- (void)helperPairingAdvertiseName:(NSString*)name
                              port:(NSInteger)port
                         txtRecord:(NSData*)txtRecord {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection != self->_connection || self->_pairingAdvertisement) {
      return;
    }
    DNSServiceErrorType result = kDNSServiceErr_BadParam;
    if (name.length && port > 0 && port <= UINT16_MAX && txtRecord.length <= UINT16_MAX) {
      result = DNSServiceRegister(&self->_pairingAdvertisement, 0, kDNSServiceInterfaceIndexAny,
                                  name.UTF8String, kPairableHostServiceType, nullptr, nullptr,
                                  htons(static_cast<uint16_t>(port)),
                                  static_cast<uint16_t>(txtRecord.length), txtRecord.bytes,
                                  PairingAdvertisementReply, self);
    }
    if (result == kDNSServiceErr_NoError) {
      // The reply comes on the main queue, and none after endSession lets go of it.
      result = DNSServiceSetDispatchQueue(self->_pairingAdvertisement, dispatch_get_main_queue());
    }
    if (result != kDNSServiceErr_NoError) {
      [self pairingAdvertisementFinishedWithResult:result];
    }
  });
}

- (void)pairingAdvertisementFinishedWithResult:(DNSServiceErrorType)result {
  if (!_running || _request != HelperRequest::kPair) {
    return;
  }
  if (result == kDNSServiceErr_NoError) {
    XELOGI("iOS built-in JIT: advertising the pairing host; waiting for Settings");
    if (_pairingHandler) {
      _pairingHandler(XeniaIOSBuiltInJITPairingStageWaiting, nil);
    }
    return;
  }
  XELOGE("iOS built-in JIT: couldn't advertise the pairing host (DNS-SD error {})",
         static_cast<int>(result));
  NSString* message =
      result == kDNSServiceErr_PolicyDenied
          ? NSLocalizedString(@"XeniOS needs the local network to pair. Turn on Local Network "
                              @"for XeniOS in Settings, under Privacy & Security, then try again.",
                              @"Built-in JIT: Local Network is off for XeniOS")
      : result == kDNSServiceErr_DefunctConnection
          ? NSLocalizedString(@"iOS paused XeniOS before the pairing finished. Try again, and "
                              @"tap Pair with XeniOS in Settings right away.",
                              @"Built-in JIT: XeniOS was suspended while pairing")
          : [NSString
                stringWithFormat:NSLocalizedString(
                                     @"iOS didn't let XeniOS offer itself for pairing (error %d). "
                                     @"Try again.",
                                     @"Built-in JIT: Bonjour refused; %d is an error number"),
                                 static_cast<int>(result)];
  [self finishWithError:BuiltInJITError(11, message)];
}

- (void)helperPairingStage:(NSInteger)stage {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection != self->_connection) {
      return;
    }
    XELOGI("iOS built-in JIT: pairing stage {}", stage);
    if (self->_pairingHandler) {
      self->_pairingHandler(static_cast<XeniaIOSBuiltInJITPairingStage>(stage), nil);
    }
  });
}

- (void)helperPairingCode:(NSString*)code {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection != self->_connection || code.length == 0) {
      return;
    }
    // The code is typed into Settings: with XeniOS behind it, a notification
    // is where the person sees it.
    UNMutableNotificationContent* content =
        [[[UNMutableNotificationContent alloc] init] autorelease];
    content.title =
        [NSString stringWithFormat:NSLocalizedString(@"Pairing code: %@",
                                                     @"Notification title; %@ is a 6-digit code"),
                                   code];
    content.body = NSLocalizedString(@"Type it in Settings to pair with XeniOS.",
                                     @"Notification text under the pairing code");
    content.sound = UNNotificationSound.defaultSound;
    UNUserNotificationCenter* center = [UNUserNotificationCenter currentNotificationCenter];
    [center
        addNotificationRequest:[UNNotificationRequest requestWithIdentifier:kPairingCodeNotification
                                                                    content:content
                                                                    trigger:nil]
         withCompletionHandler:nil];
    // Never the code itself: only whether the person can have seen it.
    [center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings* settings) {
      XELOGI("iOS built-in JIT: the pairing code is out (notifications {})",
             settings.authorizationStatus == UNAuthorizationStatusAuthorized ||
                     settings.authorizationStatus == UNAuthorizationStatusProvisional
                 ? "allowed"
                 : "not allowed: it shows in XeniOS only");
    }];
#if !TARGET_OS_MACCATALYST
    if (@available(iOS 26.0, *)) {
      [(BGContinuedProcessingTask*)self->_pairingTask
          updateTitle:content.title
             subtitle:NSLocalizedString(@"Type it in Settings",
                                        @"Background task text under the pairing code")];
    }
#endif
    if (self->_pairingHandler) {
      self->_pairingHandler(XeniaIOSBuiltInJITPairingStageCode, code);
    }
  });
}

- (void)helperPairingFinishedWithData:(NSData*)data error:(NSString*)error {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection != self->_connection) {
      return;
    }
    NSError* failure = nil;
    if (error || data.length == 0 || data.length > kMaxPairingFileSize) {
      XELOGE("iOS built-in JIT: pairing failed: {}", error.UTF8String ?: "no pairing file");
      failure = BuiltInJITError(
          10, error
                  ?: NSLocalizedString(@"The pairing ended without a result. Try again.",
                                       @"Built-in JIT: pairing returned nothing"));
    } else {
      NSURL* destination = [XeniaIOSBuiltInJIT pairingFileURL];
      if (![NSFileManager.defaultManager createDirectoryAtURL:PairingDirectoryURL()
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:&failure] ||
          ![data writeToURL:destination options:NSDataWritingAtomic error:&failure]) {
        XELOGE("iOS built-in JIT: couldn't keep the pairing: {}",
               failure.localizedDescription.UTF8String ?: "");
      } else {
        failure = nil;
        // The file is the device's trust in whoever holds it: never its contents.
        XELOGI("iOS built-in JIT: paired with this device ({} bytes)", data.length);
        self->_pairingSucceeded = YES;
        [NSNotificationCenter.defaultCenter
            postNotificationName:XeniaIOSBuiltInJITPairingFileDidChangeNotification
                          object:nil];
      }
    }
    [self finishWithError:failure];
  });
}

- (void)helperFinishedWithError:(NSString*)error {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection != self->_connection) {
      return;
    }
    if (error) {
      XELOGE("iOS built-in JIT: {}", error.UTF8String ?: "");
      [self finishWithError:BuiltInJITError(8, error)];
    } else {
      XELOGI("iOS built-in JIT: the helper finished");
      [self finishWithError:nil];
    }
  });
}

- (void)helperResetFinishedWithError:(NSString*)error {
  NSXPCConnection* connection = [NSXPCConnection currentConnection];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (connection == self->_connection) {
      [self finishWithError:error ? BuiltInJITError(9, error) : nil];
    }
  });
}

@end
