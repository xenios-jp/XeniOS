/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The JIT helper: an app extension XeniOS starts so that a second process can
// attach the device's debug server to XeniOS, which is what turns JIT on. A
// process can't do this for itself, so the work that StikDebug did from its own
// app happens here. StikJIT (third_party/StikJIT) does the device side; the
// breakpoint protocol XeniOS speaks to it is in cpu/backend/jit_memory_ios.cc.

import Darwin
import Foundation
import JavaScriptCore
import ObjectiveC.runtime

// The two halves of the connection to XeniOS. launcher/ios_builtin_jit.mm
// declares the same selectors.
@objc(XEJITHelperService)
protocol XEJITHelperService {
  @objc(enableJITForPID:pairingData:forceScript:)
  func enableJIT(forPID pid: Int32, pairingData: Data, forceScript: Bool)
  // Pairs the device with XeniOS itself (jit_helper_pairing.swift).
  @objc(pairDevice)
  func pairDevice()
  @objc(resetDeveloperDiskImage)
  func resetDeveloperDiskImage()
}

@objc(XEJITHelperClient)
protocol XEJITHelperClient {
  // stage is one of XEJITHelperStage; fraction is 0...1, or negative when the
  // stage has no progress to show.
  @objc(helperStage:fraction:)
  func helperStage(_ stage: Int, fraction: Double)
  @objc(helperLog:)
  func helperLog(_ line: String)
  // The helper is listening on `port`: advertise the Bonjour service `name`
  // of type _remotepairing-pairable-host._tcp there, with this TXT record.
  @objc(helperPairingAdvertiseName:port:txtRecord:)
  func helperPairingAdvertise(name: String, port: Int, txtRecord: Data)
  // stage is one of XEJITHelperPairingStage.
  @objc(helperPairingStage:)
  func helperPairingStage(_ stage: Int)
  // The code to type on the device.
  @objc(helperPairingCode:)
  func helperPairingCode(_ code: String)
  // data is the pairing file, for XeniOS to keep.
  @objc(helperPairingFinishedWithData:error:)
  func helperPairingFinished(data: Data?, error: String?)
  @objc(helperFinishedWithError:)
  func helperFinished(error: String?)
  @objc(helperResetFinishedWithError:)
  func helperResetFinished(error: String?)
}

// XeniaIOSBuiltInJITStage in ios_builtin_jit.h.
private enum XEJITHelperStage: Int {
  case checkingConnection = 0
  case checkingDiskImage = 1
  case downloadingDiskImage = 2
  case mountingDiskImage = 3
  case verifyingDiskImage = 4
  case attaching = 5
}

// XeniaIOSBuiltInJITPairingStage in ios_builtin_jit.h.
private enum XEJITHelperPairingStage: Int {
  // 0, waiting, is XeniOS's own: it knows when the advertisement is out.
  case connected = 1
}

// How long a pairing waits to be picked in Settings.
private let kPairingTimeout: TimeInterval = 600

private let kListenerEndpointKey = "XEJITHelperListenerEndpoint"

// The extension's entry point, in place of Foundation's. XeniOS hands the
// helper an NSXPCListenerEndpoint inside the extension request, and the request
// decoder refuses that class; let that one class through before the request
// arrives, then continue into the real NSExtensionMain. LiveContainer and the
// other apps that embed StikJIT start their helpers the same way (they let
// every class through).
@_cdecl("NSExtensionMain")
public func XEJITHelperMain(
  _ argc: Int32, _ argv: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?
) -> Int32 {
  let selector = NSSelectorFromString("_validateAllowedClass:forKey:allowingInvocations:")
  if let decoder = NSClassFromString("NSXPCDecoder"),
    let method = class_getInstanceMethod(decoder, selector)
  {
    // Whatever the check returns is passed on untouched.
    typealias Validate =
      @convention(c) (AnyObject, Selector, AnyClass?, AnyObject?, Bool) -> UnsafeRawPointer?
    let original = unsafeBitCast(method_getImplementation(method), to: Validate.self)
    let validate: @convention(block) (AnyObject, AnyClass?, AnyObject?, Bool) -> UnsafeRawPointer? = {
      decoder, checked, key, allowingInvocations in
      if let checked, checked == NSXPCListenerEndpoint.self {
        return nil
      }
      return original(decoder, selector, checked, key, allowingInvocations)
    }
    method_setImplementation(method, imp_implementationWithBlock(validate))
  }
  typealias ExtensionMain =
    @convention(c) (Int32, UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?) -> Int32
  // RTLD_NEXT: the definition after this one, Foundation's.
  guard let next = dlsym(UnsafeMutableRawPointer(bitPattern: -1), "NSExtensionMain") else {
    return 1
  }
  return unsafeBitCast(next, to: ExtensionMain.self)(argc, argv)
}

@objc(XEJITHelperRequestHandler)
final class XEJITHelperRequestHandler: NSObject, NSExtensionRequestHandling, XEJITHelperService {
  // StikJIT's calls block and must not overlap.
  private let queue = DispatchQueue(label: "jp.xenios.jit-helper", qos: .userInitiated)
  // Held so the request, and with it this process, stays alive while attached.
  private var context: NSExtensionContext?
  private var connection: NSXPCConnection?
  private var client: XEJITHelperClient?

  // The developer disk image, kept between launches: a mount lasts until the
  // device restarts, and the download is only needed when it has to be mounted.
  private let diskImagePaths: DDIPaths = {
    let library = FileManager.default.urls(for: .libraryDirectory, in: .userDomainMask)[0]
    return DDIPaths.default(in: library.appendingPathComponent("StikJIT"))
  }()

  func beginRequest(with context: NSExtensionContext) {
    // A run that was stopped while attached never got to delete its copy.
    Self.removePairingFiles()
    guard let item = context.inputItems.first as? NSExtensionItem,
      let endpoint = item.userInfo?[kListenerEndpointKey] as? NSXPCListenerEndpoint
    else {
      context.cancelRequest(withError: NSError(domain: "XEJITHelper", code: 1))
      return
    }
    self.context = context

    let connection = NSXPCConnection(listenerEndpoint: endpoint)
    connection.exportedInterface = NSXPCInterface(with: XEJITHelperService.self)
    connection.exportedObject = self
    connection.remoteObjectInterface = NSXPCInterface(with: XEJITHelperClient.self)
    // XeniOS is gone or has finished with the helper.
    connection.invalidationHandler = {
      Self.removePairingFiles()
      exit(0)
    }
    connection.resume()
    self.connection = connection
    client = connection.remoteObjectProxyWithErrorHandler { _ in } as? XEJITHelperClient
    // The connection opens with its first message; XeniOS waits for this one.
    client?.helperLog("JIT helper started (pid \(getpid()))")
  }

  func enableJIT(forPID pid: Int32, pairingData: Data, forceScript: Bool) {
    let client = self.client
    queue.async { [diskImagePaths] in
      // Stops in a row where the script found no thread in the reply. Once the
      // device's debug connection is gone every reply is empty, and the script
      // would ask again for ever; a few in a row end it with that error.
      var emptyStops = 0
      do {
        try Self.withPairingFile(pairingData) { pairingFile in
          try StikJIT.enableJIT(
            targetPID: pid,
            pairingFile: pairingFile,
            ddiPaths: diskImagePaths,
            // The script that answers jit_memory_ios.cc's breakpoints.
            script: .universal,
            forceScript: forceScript,
            preparationProgress: { stage in
              switch stage {
              case .checkingReachability:
                client?.helperStage(XEJITHelperStage.checkingConnection.rawValue, fraction: -1)
              case .checkingDDI:
                client?.helperStage(XEJITHelperStage.checkingDiskImage.rawValue, fraction: -1)
              case .downloadingDDI(let fraction, _):
                client?.helperStage(
                  XEJITHelperStage.downloadingDiskImage.rawValue, fraction: fraction)
              case .mountingDDI(let fraction):
                client?.helperStage(XEJITHelperStage.mountingDiskImage.rawValue, fraction: fraction)
              case .verifyingDDI:
                client?.helperStage(XEJITHelperStage.verifyingDiskImage.rawValue, fraction: -1)
              case .ready:
                client?.helperStage(XEJITHelperStage.attaching.rawValue, fraction: -1)
              }
            },
            progress: { line in
              client?.helperLog(line)
              if line.hasPrefix("Failed to extract registers") {
                emptyStops += 1
              } else if line.hasPrefix("instruction at pc") {
                emptyStops = 0
              }
              // Called from the script: an exception set here is thrown there.
              if emptyStops >= 3, let context = JSContext.current() {
                context.exception = JSValue(newErrorFromMessage: "lost the device", in: context)
              }
            })
        }
        client?.helperFinished(error: nil)
      } catch {
        client?.helperFinished(error: error.localizedDescription)
      }
    }
  }

  func pairDevice() {
    let client = self.client
    queue.async {
      do {
        let data = try XEJITHelperPairing.pairThisDevice(name: "XeniOS", timeout: kPairingTimeout) {
          event in
          switch event {
          case .advertise(let name, let port, let txt):
            client?.helperPairingAdvertise(name: name, port: Int(port), txtRecord: txt)
          case .connected:
            client?.helperPairingStage(XEJITHelperPairingStage.connected.rawValue)
          case .code(let code):
            client?.helperPairingCode(code)
          }
        }
        client?.helperPairingFinished(data: data, error: nil)
      } catch {
        client?.helperPairingFinished(data: nil, error: error.localizedDescription)
      }
    }
  }

  func resetDeveloperDiskImage() {
    let client = self.client
    queue.async { [diskImagePaths] in
      do {
        try StikJIT.resetCachedDDI(at: diskImagePaths)
        client?.helperResetFinished(error: nil)
      } catch {
        client?.helperResetFinished(error: error.localizedDescription)
      }
    }
  }

  // StikJIT reads the pairing file from a path. XeniOS sends its bytes, since
  // the two processes share no folder; they exist here only for the call.
  private static func removePairingFiles() {
    let directory = FileManager.default.temporaryDirectory
    let names = (try? FileManager.default.contentsOfDirectory(atPath: directory.path)) ?? []
    for name in names where name.hasPrefix("pairing-") {
      try? FileManager.default.removeItem(at: directory.appendingPathComponent(name))
    }
  }

  private static func withPairingFile(_ data: Data, _ body: (URL) throws -> Void) throws {
    let url = FileManager.default.temporaryDirectory
      .appendingPathComponent("pairing-\(UUID().uuidString).plist")
    try data.write(to: url, options: [.atomic, .completeFileProtectionUnlessOpen])
    defer { try? FileManager.default.removeItem(at: url) }
    try body(url)
  }
}
