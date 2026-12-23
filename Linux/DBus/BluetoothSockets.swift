#if DBus
import Dispatch
import Foundation

// Channels, as the kernel's Bluetooth sockets. BlueZ's D-Bus services open
// classic ones only for the profiles that they know, and no LE ones.

enum ClassicProtocol: Hashable, Sendable { case rfcomm, l2cap }

/// An open channel, whose descriptor belongs to whoever has this.
struct ClassicStream: Sendable {
    var device: String
    var `protocol`: ClassicProtocol
    var number: UInt16
    var descriptor: Int32
    var incomingMTU: UInt16 = 0
    var outgoingMTU: UInt16 = 0
}

/// A device's address as the kernel has it, last byte first.
func addressBytes(_ text: String) -> [UInt8]? {
    let parts = text.split(separator: ":", omittingEmptySubsequences: false)
    let bytes = parts.compactMap { $0.utf8.count == 2 && $0.allSatisfy(\.isHexDigit) ? UInt8($0, radix: 16) : nil }
    return parts.count == 6 && bytes.count == 6 ? bytes.reversed() : nil
}
private func addressText(_ bytes: ArraySlice<UInt8>) -> String {
    bytes.reversed().map { String(format: "%02X", $0) }.joined(separator: ":")
}

/// Whether a channel can have a number. A PSM is odd, and the lowest bit of its high byte is clear.
func isChannelNumber(_ number: UInt16, _ kind: ClassicProtocol) -> Bool {
    switch kind {
    case .rfcomm: (1...30).contains(number)
    case .l2cap: number & 0x0101 == 0x0001
    }
}

/// What an LE device's address is. The kernel's numbers for them.
enum LEAddressKind: UInt8, Sendable { case `public` = 1, random = 2 }

enum BluetoothSocket {
    // From the kernel's interface; these libraries' headers don't have them.
    private static let family: Int32 = 31, stream: Int32 = 1, packets: Int32 = 5
    private static let bluetoothLevel: Int32 = 274, securityOption: Int32 = 4
    private static let l2capLevel: Int32 = 6, l2capOptions: Int32 = 1
    private static let sendLimit: Int32 = 12, receiveLimit: Int32 = 13

    /// A socket's address: the family in the computer's byte order, then a PSM and a device, or a device and a channel.
    private static func address(_ kind: ClassicProtocol, _ device: [UInt8], _ number: UInt16, _ low: LEAddressKind? = nil) -> [UInt8] {
        let family = withUnsafeBytes(of: UInt16(family)) { Array($0) }
        let number = withUnsafeBytes(of: number.littleEndian) { Array($0) }
        // With L2CAP a channel identifier and the kind of address follow, both 0 for a classic device.
        return kind == .l2cap ? family + number + device + [0, 0, low?.rawValue ?? 0, 0] : family + device + [number[0], 0]
    }

    private static func make(_ kind: ClassicProtocol, encrypted: Bool) throws -> Int32 {
#if os(Linux)
        let descriptor = socket(family, kind == .l2cap ? packets : stream, kind == .l2cap ? 0 : 3)
        guard descriptor >= 0 else { throw ServiceError.unavailable }
        // Medium security is a paired device, with encryption.
        var security: [UInt8] = [encrypted ? 2 : 1, 0]
        guard fcntl(descriptor, F_SETFD, FD_CLOEXEC) == 0, fcntl(descriptor, F_SETFL, O_NONBLOCK) == 0,
              setsockopt(descriptor, bluetoothLevel, securityOption, &security, socklen_t(security.count)) == 0 else {
            close(descriptor)
            throw ServiceError.unavailable
        }
        return descriptor
#else
        throw ServiceError.unavailable
#endif
    }

    private static func withAddress(_ bytes: [UInt8], _ call: (UnsafePointer<sockaddr>, socklen_t) -> Int32) -> Int32 {
        bytes.withUnsafeBytes { call($0.baseAddress!.assumingMemoryBound(to: sockaddr.self), socklen_t(bytes.count)) }
    }
    private static func readAddress(_ call: (UnsafeMutablePointer<sockaddr>, UnsafeMutablePointer<socklen_t>) -> Int32) -> (Int32, [UInt8]) {
        var bytes = [UInt8](repeating: 0, count: 32), length = socklen_t(32)
        let result = bytes.withUnsafeMutableBytes { call($0.baseAddress!.assumingMemoryBound(to: sockaddr.self), &length) }
        return (result, bytes)
    }

    /// Waits until a descriptor is ready, giving way to other work and ending with its task.
    static func wait(_ descriptor: Int32, for events: Int32, until deadline: ContinuousClock.Instant) async throws {
        while true {
            try Task.checkCancellation()
            var entry = pollfd(fd: descriptor, events: Int16(events), revents: 0)
            let result = poll(&entry, 1, 0)
            if result > 0 { return }
            guard result == 0 || errno == EINTR else { throw ServiceError.unavailable }
            guard ContinuousClock.now < deadline else { throw ServiceError.timedOut }
            try await Task.sleep(for: .milliseconds(20))
        }
    }

    static func open(_ kind: ClassicProtocol, device: String, number: UInt16, encrypted: Bool) async throws -> ClassicStream {
        guard let bytes = addressBytes(device), isChannelNumber(number, kind) else { throw ServiceError.invalid }
        let descriptor = try make(kind, encrypted: encrypted)
        do {
            try await connected(descriptor, to: address(kind, bytes, number))
            return described(ClassicStream(device: device.uppercased(), protocol: kind, number: number, descriptor: descriptor))
        } catch { close(descriptor); throw error }
    }

    private static func connected(_ descriptor: Int32, to address: [UInt8]) async throws {
        if withAddress(address, { connect(descriptor, $0, $1) }) == 0 { return }
        guard errno == EINPROGRESS || errno == EAGAIN else { throw ServiceError.unavailable }
        try await wait(descriptor, for: Int32(POLLOUT), until: .now + .seconds(30))
        var failure: Int32 = 0, length = socklen_t(MemoryLayout<Int32>.size)
        guard getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &failure, &length) == 0, failure == 0 else { throw ServiceError.unavailable }
    }

    // MARK: LE

    /// Opens an LE channel, as a stream of bytes.
    static func openLow(device: String, _ low: LEAddressKind, number: UInt16) async throws -> Int32 {
        guard let bytes = addressBytes(device) else { throw ServiceError.invalid }
        let descriptor = try make(.l2cap, encrypted: false)
        do {
            // Being bound to an LE address is what makes it an LE channel.
            guard withAddress(address(.l2cap, [UInt8](repeating: 0, count: 6), 0, .public), { bind(descriptor, $0, $1) }) == 0 else { throw ServiceError.unavailable }
            try await connected(descriptor, to: address(.l2cap, bytes, number, low))
        } catch { close(descriptor); throw error }
        return try stream(descriptor)
    }

    /// Accepts LE channels, as streams of bytes, at the first number that is free of those that servers may choose.
    static func listenLow(encrypted: Bool, accepted: @escaping @Sendable (String, UInt16, Int32) -> Void) throws -> ClassicListener {
        let descriptor = try make(.l2cap, encrypted: encrypted)
        let free = (0x80...0xFF).first { number in
            withAddress(address(.l2cap, [UInt8](repeating: 0, count: 6), UInt16(number), .public)) { bind(descriptor, $0, $1) } == 0
        }
        guard let free, startListening(descriptor) == 0 else { close(descriptor); throw ServiceError.unavailable }
        let number = UInt16(free)
        return ClassicListener(descriptor: descriptor, number: number) {
            let (channel, bytes) = readAddress { accept(descriptor, $0, $1) }
            guard channel >= 0 else { return }
            _ = fcntl(channel, F_SETFD, FD_CLOEXEC)
            if let stream = try? stream(channel) { accepted(addressText(bytes[4..<10]), number, stream) }
        }
    }

    /// An LE channel's packets as a stream of bytes. The channel is closed with it, or if this fails.
    private static func stream(_ channel: Int32) throws -> Int32 {
        func limit(_ option: Int32) -> Int {
            var value: UInt16 = 0, length = socklen_t(2)
            return getsockopt(channel, bluetoothLevel, option, &value, &length) == 0 && value >= 23 ? Int(value) : 23
        }
        return try packetStream(channel, sending: limit(sendLimit), receiving: limit(receiveLimit))
    }

    private static func described(_ stream: ClassicStream) -> ClassicStream {
        var stream = stream
        guard stream.protocol == .l2cap else { return stream }
        // The outgoing and incoming sizes begin the options.
        var options = [UInt16](repeating: 0, count: 8), length = socklen_t(16)
        if getsockopt(stream.descriptor, l2capLevel, l2capOptions, &options, &length) == 0 { (stream.outgoingMTU, stream.incomingMTU) = (options[0], options[1]) }
        return stream
    }

    /// Accepts the channels of a number, or of one that the kernel chooses if it is 0.
    static func listen(_ kind: ClassicProtocol, number: UInt16, encrypted: Bool, accepted: @escaping @Sendable (ClassicStream) -> Void) throws -> ClassicListener {
        guard number == 0 || isChannelNumber(number, kind) else { throw ServiceError.invalid }
        let descriptor = try make(kind, encrypted: encrypted)
        guard withAddress(address(kind, [UInt8](repeating: 0, count: 6), number), { bind(descriptor, $0, $1) }) == 0, startListening(descriptor) == 0 else {
            close(descriptor)
            throw ServiceError.unavailable
        }
        let (result, bytes) = readAddress { getsockname(descriptor, $0, $1) }
        let chosen = kind == .l2cap ? UInt16(bytes[2]) | UInt16(bytes[3]) << 8 : UInt16(bytes[8])
        guard result == 0, chosen != 0 else { close(descriptor); throw ServiceError.unavailable }
        return ClassicListener(descriptor: descriptor, number: chosen) {
            let (channel, bytes) = readAddress { accept(descriptor, $0, $1) }
            guard channel >= 0 else { return }
            _ = fcntl(channel, F_SETFD, FD_CLOEXEC)
            let device = addressText(kind == .l2cap ? bytes[4..<10] : bytes[2..<8])
            accepted(described(ClassicStream(device: device, protocol: kind, number: chosen, descriptor: channel)))
        }
    }

    /// Asks a device's service discovery server, which is at PSM 1.
    static func records(of service: String?, on device: String) async throws -> [[UInt8]] {
        let channel = try await open(.l2cap, device: device, number: 1, encrypted: false)
        defer { close(channel.descriptor) }
        return try await records(of: service, over: channel.descriptor)
    }

    static func records(of service: String?, over descriptor: Int32) async throws -> [[UInt8]] {
        try await SDPClient { request in
            guard send(descriptor, request, request.count, 0) == request.count else { throw ServiceError.unavailable }
            try await wait(descriptor, for: Int32(POLLIN), until: .now + .seconds(10))
            var reply = [UInt8](repeating: 0, count: 65536)
            let count = recv(descriptor, &reply, reply.count, 0)
            guard count > 0 else { throw ServiceError.unavailable }
            return Array(reply[..<count])
        }.records(of: service)
    }
}

/// Joins a descriptor whose reads and writes are packets to one that is a stream of bytes, and closes either with the other.
func packetStream(_ channel: Int32, sending: Int, receiving: Int) throws -> Int32 {
    var pair: [Int32] = [-1, -1]
#if os(Linux)
    let made = socketpair(AF_UNIX, Int32(SOCK_STREAM.rawValue), 0, &pair)
#else
    let made = socketpair(AF_UNIX, SOCK_STREAM, 0, &pair)
#endif
    guard made == 0 else { close(channel); throw ServiceError.unavailable }
    let (given, kept) = (pair[0], pair[1])
    for descriptor in pair { _ = fcntl(descriptor, F_SETFD, FD_CLOEXEC) }
#if !os(Linux)
    var on: Int32 = 1
    for descriptor in pair + [channel] { setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size)) }
#endif
    let done = DispatchGroup()
    for (source, destination, limit) in [(kept, channel, sending), (channel, kept, receiving)] {
        done.enter()
        Thread.detachNewThread {
            carry(from: source, to: destination, limit: limit)
            // What was already carried can still be read.
            shutdown(source, Int32(SHUT_RDWR))
            shutdown(destination, Int32(SHUT_RDWR))
            done.leave()
        }
    }
    done.notify(queue: .global()) { close(channel); close(kept) }
    return given
}

private func carry(from source: Int32, to destination: Int32, limit: Int) {
#if os(Linux)
    let flags = Int32(MSG_NOSIGNAL)
#else
    let flags: Int32 = 0
#endif
    func ready(_ descriptor: Int32, _ events: Int32) -> Bool {
        guard errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR else { return false }
        var entry = pollfd(fd: descriptor, events: Int16(events), revents: 0)
        return poll(&entry, 1, -1) >= 0 || errno == EINTR
    }
    var bytes = [UInt8](repeating: 0, count: limit)
    while true {
        let count = recv(source, &bytes, limit, 0)
        if count < 0, ready(source, Int32(POLLIN)) { continue }
        guard count > 0 else { return }
        var sent = 0
        while sent < count {
            let part = bytes[sent..<count].withUnsafeBytes { send(destination, $0.baseAddress, $0.count, flags) }
            if part > 0 { sent += part } else if !ready(destination, Int32(POLLOUT)) { return }
        }
    }
}

private func startListening(_ descriptor: Int32) -> Int32 { listen(descriptor, 8) }

/// Accepts channels for as long as it lives.
final class ClassicListener: @unchecked Sendable {
    let number: UInt16
    private let source: any DispatchSourceRead

    init(descriptor: Int32, number: UInt16, ready: @escaping @Sendable () -> Void) {
        self.number = number
        source = DispatchSource.makeReadSource(fileDescriptor: descriptor, queue: DispatchQueue(label: "org.tunki.platform.bluetooth.listener"))
        source.setEventHandler(handler: ready)
        source.setCancelHandler { close(descriptor) }
        source.resume()
    }
    deinit { source.cancel() }
}
#endif
