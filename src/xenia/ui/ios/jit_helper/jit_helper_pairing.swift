/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Pairing without a computer or a pairing file. Since iOS 27 a device can start
// a pairing itself: a host advertises `_remotepairing-pairable-host._tcp` on the
// local network, and Settings > Privacy & Security > Developer Mode offers
// "Pair with <name>". The device connects to the host, the host shows a 6-digit
// code, and the person types it on the device. Here the helper is that host for
// the device it runs on. idevice (in third_party/StikJIT) makes the host
// identity and runs the pairing; the result is the remote pairing (RPPairing)
// file the helper's tunnel reads. XeniOS does the advertising: iOS 27.3
// refuses the helper's own.

import Darwin
import Foundation
@_implementationOnly import idevice

enum XEJITHelperPairing {
  enum Event {
    // Listening on `port`; XeniOS is to advertise the service `name` there
    // with the TXT record `txt` (in DNS wire format).
    case advertise(name: String, port: UInt16, txt: Data)
    // The device has connected; the code follows.
    case connected
    case code(String)
  }

  struct Failure: LocalizedError {
    let message: String
    var errorDescription: String? { message }
  }

  // Blocks until the device has paired with a host named `name`, and returns
  // the pairing file's bytes. Gives up after `timeout`.
  static func pairThisDevice(
    name: String, timeout: TimeInterval, onEvent: @escaping (Event) -> Void
  ) throws -> Data {
    var host: OpaquePointer?
    var serviceID: UnsafeMutablePointer<CChar>?
    var txt: UnsafeMutablePointer<UInt8>?
    var txtLength: UInt = 0
    try IdeviceFFI.check("failed to prepare the pairing") {
      name.withCString {
        // No model: iOS expects a computer, and idevice names one.
        pairable_host_prepare($0, nil, false, &host, &serviceID, &txt, &txtLength, nil)
      }
    }
    defer { pairable_host_free(host) }
    guard let serviceID, let txt else {
      throw Failure(message: "The pairing host came back without its service.")
    }
    let serviceName = String(cString: serviceID)
    idevice_string_free(serviceID)
    let txtData = Data(bytes: txt, count: Int(txtLength))
    idevice_data_free(txt, txtLength)
    guard let record = txtRecord(from: txtData) else {
      throw Failure(message: "The pairing host's service record is unreadable.")
    }

    let (listener, port) = try listen()
    defer { Darwin.close(listener) }

    onEvent(
      .advertise(name: serviceName, port: port, txt: NetService.data(fromTXTRecord: record)))

    let connection = try acceptFromThisDevice(
      listener, deadline: Date().addingTimeInterval(timeout))
    defer { Darwin.close(connection) }
    onEvent(.connected)

    let code = CodeReport(onEvent)
    var file: OpaquePointer?
    try withExtendedLifetime(code) {
      try IdeviceFFI.check("the pairing didn't complete") {
        pairable_host_accept_fd(
          host, connection,
          { pin, context in
            // `pin` is only valid during this call.
            guard let pin, let context else { return }
            Unmanaged<CodeReport>.fromOpaque(context).takeUnretainedValue()
              .onEvent(.code(String(cString: pin)))
          }, Unmanaged.passUnretained(code).toOpaque(), nil, &file)
      }
    }
    guard let file else { throw Failure(message: "The pairing ended without a pairing file.") }
    defer { rp_pairing_file_free(file) }

    var bytes: UnsafeMutablePointer<UInt8>?
    var length: UInt = 0
    try IdeviceFFI.check("failed to write out the pairing") {
      rp_pairing_file_to_bytes(file, &bytes, &length)
    }
    guard let bytes, length > 0 else { throw Failure(message: "The pairing file came back empty.") }
    defer { idevice_data_free(bytes, length) }
    return Data(bytes: bytes, count: Int(length))
  }

  private final class CodeReport {
    let onEvent: (Event) -> Void
    init(_ onEvent: @escaping (Event) -> Void) { self.onEvent = onEvent }
  }

  // idevice hands the TXT entries over as a property list.
  private static func txtRecord(from data: Data) -> [String: Data]? {
    guard
      let plist = try? PropertyListSerialization.propertyList(from: data, format: nil)
        as? [String: Any]
    else {
      return nil
    }
    var record: [String: Data] = [:]
    for (key, value) in plist {
      if let text = value as? String {
        record[key] = Data(text.utf8)
      } else if let bytes = value as? Data {
        record[key] = bytes
      } else {
        return nil
      }
    }
    return record
  }

  // A TCP socket listening on every IPv4 address, on a port the system picks.
  private static func listen() throws -> (Int32, UInt16) {
    let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
    guard fd >= 0 else { throw Failure(message: systemError()) }
    var on: Int32 = 1
    _ = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, socklen_t(MemoryLayout<Int32>.size))
    var address = sockaddr_in()
    address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
    address.sin_family = sa_family_t(AF_INET)
    var length = socklen_t(MemoryLayout<sockaddr_in>.size)
    let bound = withUnsafeMutablePointer(to: &address) {
      $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, length) }
    }
    let named = withUnsafeMutablePointer(to: &address) {
      $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &length) }
    }
    guard bound == 0, Darwin.listen(fd, 4) == 0, named == 0 else {
      let reason = systemError()
      Darwin.close(fd)
      throw Failure(message: reason)
    }
    return (fd, UInt16(bigEndian: address.sin_port))
  }

  // The first connection that comes from this device. Another device on the
  // network picking this host would pair itself, not this one: those are closed.
  private static func acceptFromThisDevice(
    _ listener: Int32, deadline: Date
  ) throws -> Int32 {
    while true {
      if Date() >= deadline {
        throw Failure(message: "Nothing was picked in Settings in time. Try again.")
      }
      var descriptor = pollfd(fd: listener, events: Int16(POLLIN), revents: 0)
      let ready = poll(&descriptor, 1, 500)
      if ready < 0 && errno != EINTR { throw Failure(message: systemError()) }
      guard ready > 0, descriptor.revents & Int16(POLLIN) != 0 else { continue }
      let accepted = Darwin.accept(listener, nil, nil)
      guard accepted >= 0 else {
        if errno == EINTR || errno == ECONNABORTED { continue }
        throw Failure(message: systemError())
      }
      guard isFromThisDevice(accepted) else {
        Darwin.close(accepted)
        continue
      }
      // idevice writes with send(), which raises SIGPIPE on a closed socket
      // unless the socket says otherwise; its dup() of the socket keeps the flag.
      var on: Int32 = 1
      _ = setsockopt(accepted, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
      return accepted
    }
  }

  // Whether the peer has the address the connection was made to, or loopback.
  private static func isFromThisDevice(_ fd: Int32) -> Bool {
    guard let peer = address(of: fd, peer: true), let local = address(of: fd, peer: false) else {
      return false
    }
    return peer == local || peer >> 24 == 127
  }

  private static func address(of fd: Int32, peer: Bool) -> UInt32? {
    var address = sockaddr_in()
    var length = socklen_t(MemoryLayout<sockaddr_in>.size)
    let result = withUnsafeMutablePointer(to: &address) {
      $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
        peer ? getpeername(fd, $0, &length) : getsockname(fd, $0, &length)
      }
    }
    guard result == 0, address.sin_family == sa_family_t(AF_INET) else { return nil }
    return UInt32(bigEndian: address.sin_addr.s_addr)
  }

  private static func systemError() -> String {
    String(cString: strerror(errno))
  }
}
