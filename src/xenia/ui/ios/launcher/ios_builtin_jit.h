/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LAUNCHER_IOS_BUILTIN_JIT_H_
#define XENIA_UI_IOS_LAUNCHER_IOS_BUILTIN_JIT_H_

#import <Foundation/Foundation.h>

// Built-in JIT: XeniOS turns JIT on by itself, without StikDebug. It starts the
// helper extension it carries (ui/ios/jit_helper), and the helper attaches the
// device's debug server to XeniOS over LocalDevVPN with a pairing file the user
// imported once.

// What the helper is doing; XEJITHelperStage in the helper. Raw values travel
// over the connection.
typedef NS_ENUM(NSInteger, XeniaIOSBuiltInJITStage) {
  XeniaIOSBuiltInJITStageStartingHelper = -1,
  XeniaIOSBuiltInJITStageCheckingConnection = 0,
  XeniaIOSBuiltInJITStageCheckingDiskImage = 1,
  XeniaIOSBuiltInJITStageDownloadingDiskImage = 2,
  XeniaIOSBuiltInJITStageMountingDiskImage = 3,
  XeniaIOSBuiltInJITStageVerifyingDiskImage = 4,
  XeniaIOSBuiltInJITStageAttaching = 5,
};

// How far a pairing has come; XEJITHelperPairingStage in the helper, plus Code.
typedef NS_ENUM(NSInteger, XeniaIOSBuiltInJITPairingStage) {
  // Waiting for XeniOS to be picked in Settings.
  XeniaIOSBuiltInJITPairingStageWaiting = 0,
  // Settings has connected; the code follows.
  XeniaIOSBuiltInJITPairingStageConnected = 1,
  // The code to type in Settings is known.
  XeniaIOSBuiltInJITPairingStageCode = 2,
};

extern NSErrorDomain const XeniaIOSBuiltInJITErrorDomain;
// Posted on the main thread when a pairing file is imported or removed.
extern NSNotificationName const XeniaIOSBuiltInJITPairingFileDidChangeNotification;

// Main thread only; the handlers are called there.
@interface XeniaIOSBuiltInJIT : NSObject

+ (XeniaIOSBuiltInJIT*)shared;

// nil when this install can use built-in JIT, otherwise why not, for the user.
+ (NSString*)unavailableReason;
+ (BOOL)isAvailable;
// Available, and a pairing file is imported: the launcher uses built-in JIT.
+ (BOOL)isReadyToUse;

// Documents/StikJIT/pairingFile.plist, where StikJIT's pairing tools put it.
// A remote pairing (RPPairing) file: made by pairing in XeniOS, or by iloader
// or idevice_pair.
+ (NSURL*)pairingFileURL;
+ (BOOL)hasPairingFile;
// The file there is a lockdown pairing file (StikDebug's kind), which the
// helper can't use.
+ (BOOL)hasLockdownPairingFile;
// iOS 27 and later: XeniOS can pair with the device itself, with no file.
+ (BOOL)canPairInApp;
// Opens Settings as near to Privacy & Security > Developer Mode, where the
// device lists "Pair with XeniOS", as iOS takes an app.
+ (void)openPairingSettings;
// Takes over a pairing file that a pairing tool (iloader, idevice_pair) or the
// user put in the Documents folder, so that nothing has to be imported by hand.
+ (void)adoptPlacedPairingFile;
+ (BOOL)importPairingFileAtURL:(NSURL*)url error:(NSError**)error;
+ (void)removePairingFile;

// One line for the user about `stage`; `fraction` is 0...1 or negative.
+ (NSString*)statusTextForStage:(XeniaIOSBuiltInJITStage)stage fraction:(double)fraction;

@property(nonatomic, readonly, getter=isRunning) BOOL running;

// Starts the helper and has it attach to this process. JIT becoming usable shows
// as it does with any tool (CS_DEBUGGED, IOSJitMemory::ToolAttached), usually
// before `completion`: where the tool has to prepare JIT memory, the helper
// stays attached until the first game has prepared its code region, and
// `completion` comes after that. `completion` gets nil on success. Does nothing
// when already running.
- (void)enableWithStageHandler:(void (^)(XeniaIOSBuiltInJITStage stage,
                                         double fraction))stageHandler
                    completion:(void (^)(NSError* error))completion;
// Pairs this device with XeniOS: the helper advertises XeniOS as a host, the
// person picks "Pair with XeniOS" under Settings > Privacy & Security >
// Developer Mode and types the code `stageHandler` gets (also sent as a
// notification, since XeniOS is behind Settings then). On success the pairing
// file is in place and `completion` gets nil.
- (void)pairThisDeviceWithStageHandler:(void (^)(XeniaIOSBuiltInJITPairingStage stage,
                                                 NSString* code))stageHandler
                            completion:(void (^)(NSError* error))completion;

// Stops the helper; `completion` is not called.
- (void)cancel;

// Deletes the helper's downloaded developer disk image, to be fetched again.
- (void)resetDeveloperDiskImageWithCompletion:(void (^)(NSError* error))completion;

@end

#endif  // XENIA_UI_IOS_LAUNCHER_IOS_BUILTIN_JIT_H_
