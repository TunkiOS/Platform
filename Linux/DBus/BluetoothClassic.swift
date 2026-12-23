#if DBus
import CTKP
import DBus
import Dispatch
import Foundation

struct ClassicControllerInfo: Sendable {
    var address: String
    var name: String
    var deviceClass: UInt32
    var powered: Bool
    var discoverable: Bool
}

struct ClassicDeviceInfo: Sendable {
    var address: String
    var name: String?
    var deviceClass: UInt32
    var rssi: Int32?
    var paired: Bool
    var connected: Bool
    var services: [String]
}

enum ClassicEvent: Sendable {
    case controller
    case changed(ClassicDeviceInfo)
    case removed(String)
    case found(ClassicDeviceInfo)
    case inquiryFinished
    case accepted(ClassicStream)
}

/// What the user answered to a pairing request that they accepted.
struct ClassicPairingAnswer: Sendable {
    var pin: String?
    var passkey: UInt32
}

struct ClassicCallbacks: Sendable {
    var event: @Sendable (ClassicEvent) -> Void
    /// Asks the user about a device's pairing; nil refuses it.
    var ask: @Sendable (String, TKPBluetoothPairingKind, UInt32) async -> ClassicPairingAnswer?
    /// Shows the user what to type on a device.
    var show: @Sendable (String, TKPBluetoothPairingKind, UInt32, String?) -> Void
    /// Ends what the user is asked about a device, or about all.
    var withdraw: @Sendable (String?) -> Void
}

protocol ClassicTransport: Sendable {
    /// Connects to the system's service if that isn't done, for its events.
    func watch() async
    func controller() async throws -> ClassicControllerInfo
    func setPowered(_ powered: Bool) async throws
    func setName(_ name: String) async throws
    func setDiscoverable(_ discoverable: Bool) async throws
    func devices() async throws -> [ClassicDeviceInfo]
    func startInquiry() async throws
    func stopInquiry() async
    func connect(_ device: String) async throws
    func disconnect(_ device: String) async throws
    func pair(_ device: String) async throws
    func cancelPairing(_ device: String) async throws
    func unpair(_ device: String) async throws
    func records(of service: String?, on device: String) async throws -> [[UInt8]]
    func publish(_ record: [UInt8]) async throws -> UInt64
    func unpublish(_ record: UInt64) async throws
    func open(_ kind: ClassicProtocol, _ device: String, _ number: UInt16, _ service: String?, _ encrypted: Bool) async throws -> ClassicStream
    func listen(_ kind: ClassicProtocol, _ number: UInt16, _ encrypted: Bool) async throws -> UInt16
    func stopListening(_ kind: ClassicProtocol, _ number: UInt16) async throws
    func shutdown() async
}

/// The transport of the system's Bluetooth stack: Floss's while that is enabled, or else BlueZ's.
private actor ClassicRadio {
    let preferFloss: Bool
    let callbacks: ClassicCallbacks
    private var transport: (any ClassicTransport)?
    private var flossSelected = false
    init(preferFloss: Bool, callbacks: ClassicCallbacks) { (self.preferFloss, self.callbacks) = (preferFloss, callbacks) }

    func selected() async throws -> any ClassicTransport {
        if preferFloss, let enabled = await FlossTransport.enabled(), enabled != flossSelected {
            flossSelected = enabled
            await shutdown()
        }
        if let transport { return transport }
        let new: any ClassicTransport = flossSelected ? FlossClassicTransport(callbacks: callbacks) : BlueZClassicTransport(callbacks: callbacks)
        transport = new
        return new
    }
    func shutdown() async {
        let old = transport
        transport = nil
        await old?.shutdown()
    }
}

/// The requests that wait for the user.
private final class ClassicPairings: @unchecked Sendable {
    private struct Waiting { let device: String; let continuation: CheckedContinuation<ClassicPairingAnswer?, Never> }
    private let lock = NSLock()
    private var waiting: [UInt64: Waiting] = [:]
    private var next: UInt64 = 1

    func number() -> UInt64 { lock.withLock { defer { next += 1 }; return next } }
    func add(_ pairing: UInt64, _ device: String, _ continuation: CheckedContinuation<ClassicPairingAnswer?, Never>) {
        lock.withLock { waiting[pairing] = Waiting(device: device.uppercased(), continuation: continuation) }
    }
    /// Whether the request was still waiting.
    func end(_ pairing: UInt64, _ answer: ClassicPairingAnswer?) -> Bool {
        let found = lock.withLock { waiting.removeValue(forKey: pairing) }
        found?.continuation.resume(returning: answer)
        return found != nil
    }
    func pending(_ device: String?) -> [UInt64] {
        lock.withLock { waiting.filter { device == nil || $0.value.device == device?.uppercased() }.map(\.key).sorted() }
    }
}

private func status(_ error: any Error) -> TKPStatus {
    if case ServiceError.invalid = error { return .invalid }
    return .unavailable
}

private final class ClassicProvider: @unchecked Sendable {
    private let loop: PALLoop
    private let jobs = ServiceJobs()
    private let pairings = ClassicPairings()
    private let preferFloss: Bool
    private lazy var radio = ClassicRadio(preferFloss: preferFloss, callbacks: ClassicCallbacks(event: { [weak self] event in
        guard let self else { return }
        self.loop.post { self.deliver(event) }
    }, ask: { [weak self] device, kind, passkey in await self?.ask(device, kind, passkey) }, show: { [weak self] device, kind, passkey, pin in
        guard let self else { return }
        self.loop.post { self.request(self.pairings.number(), device, kind, passkey, pin) }
    }, withdraw: { [weak self] in self?.withdraw($0) }))
    private var handler: TKPBluetoothClassicHandler?
    private var generation: UInt64 = 0
    private var monitor: UUID?
    private var pending: Set<UInt64> = []

    init(_ core: UnsafePointer<TKPInterface>, preferFloss: Bool) { loop = PALLoop(core); self.preferFloss = preferFloss }

    func setHandler(_ pointer: UnsafePointer<TKPBluetoothClassicHandler>?) {
        generation &+= 1; pending.removeAll()
        if let monitor { jobs.cancel(monitor) }
        (monitor, handler) = (nil, nil)
        withdraw(nil)
        guard let pointer, pointer.pointee.size >= MemoryLayout<TKPBluetoothClassicHandler>.offset(of: \.controllerChanged)! else { return }
        var copy = TKPBluetoothClassicHandler()
        let size = min(Int(pointer.pointee.size), MemoryLayout<TKPBluetoothClassicHandler>.size)
        withUnsafeMutableBytes(of: &copy) { $0.copyMemory(from: UnsafeRawBufferPointer(start: pointer, count: size)) }
        handler = copy
        let radio = self.radio
        // Events need a connection to the service, also after it starts again.
        monitor = jobs.start {
            while !Task.isCancelled {
                if let transport = try? await radio.selected() { await transport.watch() }
                try? await Task.sleep(for: .seconds(2))
            }
        }
    }

    // MARK: Calls

    func call<Value: Sendable>(_ operation: @escaping @Sendable (any ClassicTransport) async throws -> Value) -> Swift.Result<Value, any Error> {
        bounded { [radio] in
            do { return Swift.Result<Value, any Error>.success(try await operation(radio.selected())) } catch { return .failure(error) }
        } ?? .failure(ServiceError.timedOut)
    }
    func simple(_ operation: @escaping @Sendable (any ClassicTransport) async throws -> Void) -> TKPStatus {
        switch call(operation) {
        case .success: .success
        case .failure(let error): status(error)
        }
    }

    /// Does what a request asks, and tells the handler in the loop.
    func start<Value: Sendable>(_ request: UInt64, _ operation: @escaping @Sendable (any ClassicTransport) async throws -> Value,
                                discard: @escaping @Sendable (Value) -> Void = { _ in },
                                completion: @escaping (TKPBluetoothClassicHandler, Value?, TKPStatus) -> Void) -> TKPStatus {
        guard handler != nil, pending.insert(request).inserted else { return .invalid }
        let current = generation, radio = self.radio
        jobs.start { [self] in
            var value: Value?, result = TKPStatus.success
            do { value = try await operation(radio.selected()) } catch { result = status(error) }
            let (made, told) = (value, result)
            loop.post {
                guard self.generation == current, self.pending.remove(request) != nil, let handler = self.handler else {
                    if let made { discard(made) }
                    return
                }
                completion(handler, made, told)
            }
        }
        return .success
    }

    // MARK: Events

    private func deliver(_ event: ClassicEvent) {
        guard let handler else {
            if case .accepted(let stream) = event { close(stream.descriptor) }
            return
        }
        switch event {
        case .controller: handler.controllerChanged?(handler.context)
        case .changed(let device): withDevice(device) { handler.deviceChanged?(handler.context, $0) }
        case .found(let device): withDevice(device) { handler.deviceFound?(handler.context, $0) }
        case .removed(let address): address.withCString { handler.deviceRemoved?(handler.context, $0) }
        case .inquiryFinished: handler.inquiryFinished?(handler.context, .success)
        case .accepted(let stream): opened(handler, 0, stream.device, stream.protocol, stream.number, stream, .success)
        }
    }

    func opened(_ handler: TKPBluetoothClassicHandler, _ request: UInt64, _ device: String, _ kind: ClassicProtocol, _ number: UInt16, _ stream: ClassicStream?, _ status: TKPStatus) {
        guard let callback = handler.channelOpened else {
            if let stream { close(stream.descriptor) }
            return
        }
        device.withCString { device in
            var channel = TKPBluetoothChannel()
            channel.size = UInt32(MemoryLayout<TKPBluetoothChannel>.size)
            (channel.request, channel.device, channel.protocol) = (request, device, kind == .rfcomm ? .RFCOMM : .L2CAP)
            (channel.number, channel.incomingMTU, channel.outgoingMTU) = (stream?.number ?? number, stream?.incomingMTU ?? 0, stream?.outgoingMTU ?? 0)
            (channel.fd, channel.status) = (stream?.descriptor ?? -1, status)
            callback(handler.context, &channel)
        }
    }

    // MARK: Pairing

    private func request(_ pairing: UInt64, _ device: String, _ kind: TKPBluetoothPairingKind, _ passkey: UInt32, _ pin: String?) {
        guard let handler, let callback = handler.pairingRequested else { _ = pairings.end(pairing, nil); return }
        device.withCString { device in
            if let pin { pin.withCString { callback(handler.context, pairing, device, kind, passkey, $0) } } else { callback(handler.context, pairing, device, kind, passkey, nil) }
        }
    }

    private func ask(_ device: String, _ kind: TKPBluetoothPairingKind, _ passkey: UInt32) async -> ClassicPairingAnswer? {
        let pairing = pairings.number()
        return await withCheckedContinuation { continuation in
            pairings.add(pairing, device, continuation)
            loop.post { self.request(pairing, device, kind, passkey, nil) }
            // Also if the loop doesn't run.
            DispatchQueue.global().asyncAfter(deadline: .now() + 30) { self.expire(pairing) }
        }
    }
    private func expire(_ pairing: UInt64) {
        guard pairings.end(pairing, nil) else { return }
        loop.post { if let handler = self.handler { handler.pairingEnded?(handler.context, pairing) } }
    }
    private func withdraw(_ device: String?) { for pairing in pairings.pending(device) { expire(pairing) } }

    func reply(_ pairing: UInt64, _ accepted: Bool, _ pin: String?, _ passkey: UInt32) -> TKPStatus {
        pairings.end(pairing, accepted ? ClassicPairingAnswer(pin: pin, passkey: passkey) : nil) ? .success : .invalid
    }

    func shutdown() {
        setHandler(nil)
        let radio = self.radio, tasks = jobs.cancel()
        _ = bounded { await radio.shutdown(); for task in tasks { await task.value }; return true }
        loop.clear()
    }
}

private func withDevice(_ device: ClassicDeviceInfo, _ body: (UnsafePointer<TKPBluetoothDevice>) -> Void) {
    withStrings(device.services) { services in
        device.address.withCString { address in
            func call(_ name: UnsafePointer<CChar>?) {
                var value = TKPBluetoothDevice()
                value.size = UInt32(MemoryLayout<TKPBluetoothDevice>.size)
                (value.address, value.name, value.deviceClass) = (address, name, device.deviceClass)
                (value.rssi, value.rssiKnown) = (device.rssi ?? 0, device.rssi != nil)
                (value.paired, value.connected) = (device.paired, device.connected)
                (value.services, value.serviceCount) = (services.baseAddress, services.count)
                body(&value)
            }
            if let name = device.name { name.withCString { call($0) } } else { call(nil) }
        }
    }
}

private extension ClassicProtocol {
    init?(_ kind: TKPBluetoothProtocol) {
        switch kind {
        case .RFCOMM: self = .rfcomm
        case .L2CAP: self = .l2cap
        default: return nil
        }
    }
}
private func text(_ value: UnsafePointer<CChar>?) -> String? { value.map { String(cString: $0) } }

private var classic: ClassicProvider!
func shutdownClassic() { classic?.shutdown() }
func installClassic(_ core: UnsafePointer<TKPInterface>, preferFloss: Bool) -> UnsafePointer<TKPBluetoothClassicInterface> {
    if classic == nil { classic = ClassicProvider(core, preferFloss: preferFloss) }
    return classicTable
}

private let classicTable: UnsafePointer<TKPBluetoothClassicInterface> = {
    var value = TKPBluetoothClassicInterface()
    value.size = UInt32(MemoryLayout<TKPBluetoothClassicInterface>.size)
    value.setHandler = { classic.setHandler($0) }
    value.controller = { visit, context in
        guard let visit else { return .invalid }
        switch classic.call({ try await $0.controller() }) {
        case .failure(let error): return status(error)
        case .success(let info):
            info.address.withCString { address in
                info.name.withCString { name in
                    var controller = TKPBluetoothController(size: UInt32(MemoryLayout<TKPBluetoothController>.size), address: address, name: name,
                                                            deviceClass: info.deviceClass, powered: info.powered, discoverable: info.discoverable)
                    visit(context, &controller)
                }
            }
            return .success
        }
    }
    value.setPowered = { powered in classic.simple { try await $0.setPowered(powered) } }
    value.setName = { name in
        guard let name = text(name) else { return .invalid }
        return classic.simple { try await $0.setName(name) }
    }
    value.setDiscoverable = { discoverable in classic.simple { try await $0.setDiscoverable(discoverable) } }
    value.devices = { visit, context in
        guard let visit else { return .invalid }
        switch classic.call({ try await $0.devices() }) {
        case .failure(let error): return status(error)
        case .success(let devices):
            for device in devices { withDevice(device) { visit(context, $0) } }
            return .success
        }
    }
    value.startInquiry = { classic.simple { try await $0.startInquiry() } }
    value.stopInquiry = { _ = classic.simple { await $0.stopInquiry() } }
    value.connect = { request, device in
        guard let device = text(device) else { return .invalid }
        return classic.start(request, { try await $0.connect(device); return true }) { handler, _, status in
            device.withCString { handler.connected?(handler.context, request, $0, status) }
        }
    }
    value.disconnect = { device in
        guard let device = text(device) else { return .invalid }
        return classic.simple { try await $0.disconnect(device) }
    }
    value.pair = { request, device in
        guard let device = text(device) else { return .invalid }
        return classic.start(request, { try await $0.pair(device); return true }) { handler, _, status in
            device.withCString { handler.paired?(handler.context, request, $0, status) }
        }
    }
    value.cancelPairing = { device in
        guard let device = text(device) else { return .invalid }
        return classic.simple { try await $0.cancelPairing(device) }
    }
    value.unpair = { device in
        guard let device = text(device) else { return .invalid }
        return classic.simple { try await $0.unpair(device) }
    }
    value.replyPairing = { pairing, accepted, pin, passkey in classic.reply(pairing, accepted, text(pin), passkey) }
    value.findRecords = { request, device, service in
        guard let device = text(device) else { return .invalid }
        let service = text(service)
        return classic.start(request, { try await $0.records(of: service, on: device) }) { handler, records, status in
            let records = records ?? [], bytes = records.flatMap { $0 }
            bytes.withUnsafeBufferPointer { bytes in
                var offset = 0
                let list = records.map { record -> TKPBluetoothServiceRecord in
                    defer { offset += record.count }
                    return TKPBluetoothServiceRecord(bytes: bytes.baseAddress.map { $0 + offset }, length: record.count)
                }
                list.withUnsafeBufferPointer { list in
                    device.withCString { handler.recordsFound?(handler.context, request, $0, list.baseAddress, list.count, status) }
                }
            }
        }
    }
    value.publishRecord = { request, record in
        guard let record, let bytes = record.pointee.bytes else { return .invalid }
        let value = Array(UnsafeBufferPointer(start: bytes, count: record.pointee.length))
        return classic.start(request, { try await $0.publish(value) }) { handler, record, status in
            handler.recordPublished?(handler.context, request, record ?? 0, status)
        }
    }
    value.unpublishRecord = { record in classic.simple { try await $0.unpublish(record) } }
    value.openChannel = { request, device, kind, number, service, encrypted in
        guard let device = text(device), let kind = ClassicProtocol(kind) else { return .invalid }
        let service = text(service)
        guard number == 0 ? kind == .rfcomm && service != nil : isChannelNumber(number, kind) else { return .invalid }
        return classic.start(request, { try await $0.open(kind, device, number, service, encrypted) }, discard: { close($0.descriptor) }) { handler, stream, status in
            classic.opened(handler, request, device, kind, number, stream, status)
        }
    }
    value.listen = { request, kind, number, encrypted in
        guard let kind = ClassicProtocol(kind), number == 0 || isChannelNumber(number, kind) else { return .invalid }
        return classic.start(request, { try await $0.listen(kind, number, encrypted) }) { handler, chosen, status in
            handler.listening?(handler.context, request, kind == .rfcomm ? .RFCOMM : .L2CAP, chosen ?? number, status)
        }
    }
    value.stopListening = { kind, number in
        guard let kind = ClassicProtocol(kind) else { return .invalid }
        return classic.simple { try await $0.stopListening(kind, number) }
    }
    return table(value)
}()
#endif
