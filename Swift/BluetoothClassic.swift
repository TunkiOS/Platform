import CTKP
#if canImport(Darwin)
import Darwin
#elseif canImport(Glibc)
import Glibc
#elseif canImport(Musl)
import Musl
#elseif canImport(Android)
import Android
#elseif canImport(WASILibc)
import WASILibc
#endif

// Classic Bluetooth (BR/EDR) as an object with a delegate, over the optional
// classic table of the platform's Bluetooth extension.

/// The computer's own controller, for classic Bluetooth.
public struct ClassicController: Equatable {
    /// nil if the platform doesn't tell it.
    public var address: String?
    public var name: String
    /// The 24-bit class of device, or 0 if it isn't known.
    public var deviceClass: UInt32
    public var isPowered: Bool
    /// Whether other devices' inquiries find it.
    public var isDiscoverable: Bool
}

/// What is known of another device.
public struct ClassicDevice: Equatable {
    public var address: String
    public var name: String?
    public var deviceClass: UInt32
    /// The signal's strength in dBm, if it is known.
    public var rssi: Int?
    public var isPaired: Bool
    public var isConnected: Bool
    /// The services it was last known to offer.
    public var services: [BluetoothUUID]

    init(_ device: TKPBluetoothDevice) {
        address = String(cString: device.address)
        name = device.name.map { String(cString: $0) }
        deviceClass = device.deviceClass
        rssi = device.rssiKnown ? Int(device.rssi) : nil
        (isPaired, isConnected) = (device.paired, device.connected)
        services = (0..<device.serviceCount).compactMap { index in
            device.services[index].flatMap { BluetoothUUID(normalizing: String(cString: $0)) }
        }
    }
}

/// What a device being paired needs of the user.
public enum ClassicPairingRequest: Equatable {
    /// The device's PIN.
    case pin
    /// The number the device shows.
    case passkey
    /// Whether the device shows this number too.
    case confirm(UInt32)
    /// Whether the device may pair, with nothing to compare.
    case authorize
    /// A number to type on the device. It needs no reply.
    case displayPasskey(UInt32)
    /// A PIN to type on the device. It needs no reply.
    case displayPIN(String)
}

/// The user's answer to a pairing request.
public enum ClassicPairingReply: Equatable {
    case refuse, accept
    case pin(String)
    case passkey(UInt32)
}

/// How a channel is numbered.
public enum ClassicEndpoint: Hashable {
    /// An RFCOMM server channel.
    case rfcomm(UInt8)
    /// An L2CAP protocol/service multiplexer.
    case l2cap(UInt16)

    var raw: (TKPBluetoothProtocol, UInt16) {
        switch self {
        case .rfcomm(let channel): (.RFCOMM, UInt16(channel))
        case .l2cap(let psm): (.L2CAP, psm)
        }
    }

    init?(_ kind: TKPBluetoothProtocol, _ number: UInt16) {
        switch kind {
        case .RFCOMM: self = .rfcomm(UInt8(truncatingIfNeeded: number))
        case .L2CAP: self = .l2cap(number)
        default: return nil
        }
    }
}

/// An open channel. Whoever gets it owns the descriptor, and closes it to close the channel.
public struct ClassicChannel {
    public var device: String
    public var endpoint: ClassicEndpoint
    /// A stream of bytes with RFCOMM; with L2CAP each read or write is a packet.
    public var descriptor: Int32
    /// The largest packets in bytes, or 0 if the platform doesn't tell.
    public var incomingMTU: Int
    public var outgoingMTU: Int
}

/// Told of classic Bluetooth's events, inside the platform's loop. Every method has a default: a pairing request is refused, and a channel that a device opens is closed.
public protocol BluetoothClassicDelegate: AnyObject {
    func classicDidUpdateController(_ classic: BluetoothClassic)
    func classic(_ classic: BluetoothClassic, didUpdate device: ClassicDevice)
    func classic(_ classic: BluetoothClassic, didForget address: String)
    func classic(_ classic: BluetoothClassic, didFind device: ClassicDevice)
    /// The platform ended the inquiry.
    func classic(_ classic: BluetoothClassic, didFinishInquiry error: PlatformError?)
    /// `pairing` is for `reply(to:_:)`.
    func classic(_ classic: BluetoothClassic, device: String, asks request: ClassicPairingRequest, pairing: UInt64)
    /// A pairing request is over without a reply.
    func classic(_ classic: BluetoothClassic, didEndPairingRequest pairing: UInt64)
    /// A device opened a channel that is listened for.
    func classic(_ classic: BluetoothClassic, didAccept channel: ClassicChannel)
}

extension BluetoothClassicDelegate {
    public func classicDidUpdateController(_ classic: BluetoothClassic) {}
    public func classic(_ classic: BluetoothClassic, didUpdate device: ClassicDevice) {}
    public func classic(_ classic: BluetoothClassic, didForget address: String) {}
    public func classic(_ classic: BluetoothClassic, didFind device: ClassicDevice) {}
    public func classic(_ classic: BluetoothClassic, didFinishInquiry error: PlatformError?) {}
    public func classic(_ classic: BluetoothClassic, device: String, asks request: ClassicPairingRequest, pairing: UInt64) {
        try? classic.reply(to: pairing, .refuse)
    }
    public func classic(_ classic: BluetoothClassic, didEndPairingRequest pairing: UInt64) {}
    public func classic(_ classic: BluetoothClassic, didAccept channel: ClassicChannel) { _ = close(channel.descriptor) }
}

/// Classic Bluetooth: the controller, the devices around it, and channels to them. Completions and delegate calls come inside the platform's loop.
public final class BluetoothClassic {
    /// How a request went.
    public typealias Completion<Value> = (Swift.Result<Value, PlatformError>) -> Void

    private let table: UnsafePointer<TKPBluetoothClassicInterface>
    private let platform: CPlatform
    private enum Pending {
        case done(Completion<Void>)
        case records(Completion<[[UInt8]]>)
        case published(Completion<UInt64>)
        case listening(Completion<ClassicEndpoint>)
        case channel(Completion<ClassicChannel>)
    }
    private var pending: [UInt64: Pending] = [:]
    private var nextRequest: UInt64 = 1
#if hasFeature(Embedded)
    public var delegate: BluetoothClassicDelegate?
#else
    public weak var delegate: BluetoothClassicDelegate?
#endif

    /// Starts using the platform's classic Bluetooth; throws `.unsupported` if it has none.
    public init(platform: CPlatform, delegate: BluetoothClassicDelegate? = nil) throws(PlatformError) {
        let bluetooth = try platform.requireTable(kTKPBluetoothExtension, kTKPBluetoothVersion, as: TKPBluetoothInterface.self)
        // A library older than the member has a shorter table.
        guard Int(bluetooth.pointee.size) >= MemoryLayout<TKPBluetoothInterface>.size, let classic = bluetooth.pointee.classic else {
            throw PlatformError(.unsupported)
        }
        (table, self.platform, self.delegate) = (classic, platform, delegate)
        var handler = makeHandler()
        table.pointee.setHandler(&handler)
    }

    deinit { table.pointee.setHandler(nil) }

    // MARK: The controller

    /// The controller, or nil without one.
    public var controller: ClassicController? {
        var found: ClassicController?
        _ = withUnsafeMutablePointer(to: &found) { result in
            table.pointee.controller?({ context, controller in
                let controller = controller!.pointee
                let address = String(cString: controller.address)
                context!.assumingMemoryBound(to: ClassicController?.self).pointee = ClassicController(
                    address: address.isEmpty ? nil : address, name: String(cString: controller.name), deviceClass: controller.deviceClass,
                    isPowered: controller.powered, isDiscoverable: controller.discoverable)
            }, result)
        }
        return found
    }

    public func setPowered(_ isPowered: Bool) throws(PlatformError) { try check(table.pointee.setPowered?(isPowered)) }
    public func setName(_ name: String) throws(PlatformError) { try check(table.pointee.setName?(name)) }
    public func setDiscoverable(_ isDiscoverable: Bool) throws(PlatformError) { try check(table.pointee.setDiscoverable?(isDiscoverable)) }

    // MARK: Devices

    /// The devices that the platform knows.
    public var devices: [ClassicDevice] {
        var found: [ClassicDevice] = []
        _ = withUnsafeMutablePointer(to: &found) { result in
            table.pointee.devices?({ context, device in
                context!.assumingMemoryBound(to: [ClassicDevice].self).pointee.append(ClassicDevice(device!.pointee))
            }, result)
        }
        return found
    }

    /// Looks for devices; the delegate hears of each.
    public func startInquiry() throws(PlatformError) { try check(table.pointee.startInquiry?()) }
    public func stopInquiry() { table.pointee.stopInquiry?() }

    public func connect(_ device: String, completion: @escaping Completion<Void>) throws(PlatformError) {
        try submit(.done(completion)) { table.pointee.connect?($0, device) }
    }
    /// Ends the connection to a device, with every channel to it.
    public func disconnect(_ device: String) throws(PlatformError) { try check(table.pointee.disconnect?(device)) }

    /// Pairs with a device; the delegate is asked what it needs of the user.
    public func pair(_ device: String, completion: @escaping Completion<Void>) throws(PlatformError) {
        try submit(.done(completion)) { table.pointee.pair?($0, device) }
    }
    public func cancelPairing(_ device: String) throws(PlatformError) { try check(table.pointee.cancelPairing?(device)) }
    /// Forgets a pairing.
    public func unpair(_ device: String) throws(PlatformError) { try check(table.pointee.unpair?(device)) }

    /// Answers a pairing request of the delegate's.
    public func reply(to pairing: UInt64, _ reply: ClassicPairingReply) throws(PlatformError) {
        switch reply {
        case .refuse: try check(table.pointee.replyPairing?(pairing, false, nil, 0))
        case .accept: try check(table.pointee.replyPairing?(pairing, true, nil, 0))
        case .pin(let pin): try check(table.pointee.replyPairing?(pairing, true, pin, 0))
        case .passkey(let passkey): try check(table.pointee.replyPairing?(pairing, true, nil, passkey))
        }
    }

    // MARK: Service records

    /// Asks a device for its records of a service, or for all that are public, each an encoded SDP sequence of attributes.
    public func findRecords(of service: BluetoothUUID? = nil, on device: String, completion: @escaping Completion<[[UInt8]]>) throws(PlatformError) {
        let service = service?.rawValue
        try submit(.records(completion)) { table.pointee.findRecords?($0, device, service) }
    }

    /// Offers a record to other devices. The completion gets what `unpublishRecord` takes.
    public func publishRecord(_ bytes: [UInt8], completion: @escaping Completion<UInt64>) throws(PlatformError) {
        try submit(.published(completion)) { request in
            bytes.withUnsafeBufferPointer { bytes in
                var record = TKPBluetoothServiceRecord(bytes: bytes.baseAddress, length: bytes.count)
                return table.pointee.publishRecord?(request, &record)
            }
        }
    }
    public func unpublishRecord(_ record: UInt64) throws(PlatformError) { try check(table.pointee.unpublishRecord?(record)) }

    // MARK: Channels

    /// Opens a channel to a device.
    public func open(_ endpoint: ClassicEndpoint, on device: String, encrypted: Bool = true, completion: @escaping Completion<ClassicChannel>) throws(PlatformError) {
        let (kind, number) = endpoint.raw
        try submit(.channel(completion)) { table.pointee.openChannel?($0, device, kind, number, nil, encrypted) }
    }

    /// Opens the RFCOMM channel of a service.
    public func open(service: BluetoothUUID, on device: String, encrypted: Bool = true, completion: @escaping Completion<ClassicChannel>) throws(PlatformError) {
        try submit(.channel(completion)) { table.pointee.openChannel?($0, device, .RFCOMM, 0, service.rawValue, encrypted) }
    }

    /// Accepts channels that devices open, which the delegate gets. A number of 0 lets the platform choose; the completion gets the choice.
    public func listen(_ endpoint: ClassicEndpoint, encrypted: Bool = true, completion: @escaping Completion<ClassicEndpoint>) throws(PlatformError) {
        let (kind, number) = endpoint.raw
        try submit(.listening(completion)) { table.pointee.listen?($0, kind, number, encrypted) }
    }
    public func stopListening(_ endpoint: ClassicEndpoint) throws(PlatformError) {
        let (kind, number) = endpoint.raw
        try check(table.pointee.stopListening?(kind, number))
    }

    // MARK: Requests

    /// A member that the platform lacks is a call it doesn't support.
    private func check(_ status: TKPStatus?) throws(PlatformError) { try (status ?? .unsupported).check() }

    private func submit(_ request: Pending, _ call: (UInt64) -> TKPStatus?) throws(PlatformError) {
        let number = nextRequest
        nextRequest += 1
        pending[number] = request
        let status = call(number) ?? .unsupported
        if status != .success { pending[number] = nil }
        try status.check()
    }

    private func finish(_ request: UInt64, _ status: TKPStatus) {
        guard case .done(let completion)? = pending.removeValue(forKey: request) else { return }
        completion(status == .success ? .success(()) : .failure(PlatformError(status)))
    }

    private func opened(_ channel: TKPBluetoothChannel) {
        let made = ClassicEndpoint(channel.protocol, channel.number).map {
            ClassicChannel(device: String(cString: channel.device), endpoint: $0, descriptor: channel.fd,
                           incomingMTU: Int(channel.incomingMTU), outgoingMTU: Int(channel.outgoingMTU))
        }
        if channel.request != 0, case .channel(let completion)? = pending.removeValue(forKey: channel.request) {
            if channel.status == .success, let made { completion(.success(made)) } else { completion(.failure(PlatformError(channel.status))) }
        } else if channel.request == 0, channel.status == .success, let made, let delegate {
            delegate.classic(self, didAccept: made)
        } else if channel.status == .success {
            _ = close(channel.fd)
        }
    }

    private func makeHandler() -> TKPBluetoothClassicHandler {
        var handler = TKPBluetoothClassicHandler()
        handler.size = UInt32(MemoryLayout<TKPBluetoothClassicHandler>.size)
        handler.context = Unmanaged.passUnretained(self).toOpaque()
        handler.controllerChanged = { context in
            let classic = BluetoothClassic.from(context)
            classic.delegate?.classicDidUpdateController(classic)
        }
        handler.deviceChanged = { context, device in
            let classic = BluetoothClassic.from(context)
            classic.delegate?.classic(classic, didUpdate: ClassicDevice(device!.pointee))
        }
        handler.deviceRemoved = { context, device in
            let classic = BluetoothClassic.from(context)
            classic.delegate?.classic(classic, didForget: String(cString: device!))
        }
        handler.deviceFound = { context, device in
            let classic = BluetoothClassic.from(context)
            classic.delegate?.classic(classic, didFind: ClassicDevice(device!.pointee))
        }
        handler.inquiryFinished = { context, status in
            let classic = BluetoothClassic.from(context)
            classic.delegate?.classic(classic, didFinishInquiry: status == .success ? nil : PlatformError(status))
        }
        handler.connected = { context, request, _, status in BluetoothClassic.from(context).finish(request, status) }
        handler.paired = { context, request, _, status in BluetoothClassic.from(context).finish(request, status) }
        handler.pairingRequested = { context, pairing, device, kind, passkey, pin in
            let classic = BluetoothClassic.from(context)
            let request: ClassicPairingRequest
            switch kind {
            case .PIN: request = .pin
            case .passkey: request = .passkey
            case .confirm: request = .confirm(passkey)
            case .authorize: request = .authorize
            case .displayPasskey: request = .displayPasskey(passkey)
            case .displayPIN: request = .displayPIN(pin.map { String(cString: $0) } ?? "")
            default: try? classic.reply(to: pairing, .refuse); return
            }
            guard let delegate = classic.delegate else { try? classic.reply(to: pairing, .refuse); return }
            delegate.classic(classic, device: String(cString: device!), asks: request, pairing: pairing)
        }
        handler.pairingEnded = { context, pairing in
            let classic = BluetoothClassic.from(context)
            classic.delegate?.classic(classic, didEndPairingRequest: pairing)
        }
        handler.recordsFound = { context, request, _, records, count, status in
            guard case .records(let completion)? = BluetoothClassic.from(context).pending.removeValue(forKey: request) else { return }
            guard status == .success else { completion(.failure(PlatformError(status))); return }
            completion(.success((0..<count).map { Array(UnsafeBufferPointer(start: records![$0].bytes, count: records![$0].length)) }))
        }
        handler.recordPublished = { context, request, record, status in
            guard case .published(let completion)? = BluetoothClassic.from(context).pending.removeValue(forKey: request) else { return }
            completion(status == .success ? .success(record) : .failure(PlatformError(status)))
        }
        handler.listening = { context, request, kind, number, status in
            guard case .listening(let completion)? = BluetoothClassic.from(context).pending.removeValue(forKey: request) else { return }
            guard status == .success, let endpoint = ClassicEndpoint(kind, number) else { completion(.failure(PlatformError(status))); return }
            completion(.success(endpoint))
        }
        handler.channelOpened = { context, channel in BluetoothClassic.from(context).opened(channel!.pointee) }
        return handler
    }

    private static func from(_ context: UnsafeMutableRawPointer?) -> BluetoothClassic {
        Unmanaged<BluetoothClassic>.fromOpaque(context!).takeUnretainedValue()
    }
}
