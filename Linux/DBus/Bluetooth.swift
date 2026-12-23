#if DBus
import CTKP
import DBus
import Foundation
import Dispatch

struct BLECharacteristic: Sendable {
    let uuid: String
    let properties: UInt8
}
struct BLEService: Sendable {
    let uuid: String
    let primary: Bool
    let characteristics: [BLECharacteristic]
}

func canonicalUUID(_ string: String) -> String {
    let value = string.lowercased()
    if value.count == 4 { return "0000\(value)-0000-1000-8000-00805f9b34fb" }
    if value.count == 8 { return "\(value)-0000-1000-8000-00805f9b34fb" }
    return value
}

struct BLEAdvertisement: Sendable {
    let device: String
    let name: String?
    let rssi: Int32
    let data: [UInt8]
    let services: [String]
}

enum BLEEvent: Sendable {
    case advertisement(BLEAdvertisement)
    case disconnected(String)
    case notification(String, String, [UInt8])
    case subscription(String, String, Bool)
    case centralDisconnected(String)
    /// The longest packet of a connection's ATT channel, whichever side opened it.
    case mtu(String, Int)
}

struct BLECallbacks: Sendable {
    var event: @Sendable (BLEEvent) -> Void
    var read: @Sendable (String, String) async -> [UInt8]?
    var write: @Sendable (String, String, [UInt8]) async -> Bool
    /// The same by attribute instances, for a transport that is a `GATTTransport`.
    var gatt: GATTCallbacks
}

protocol BLETransport: Sendable {
    func state() async -> TKPBluetoothState
    func startScan(_ services: [String], _ duplicates: Bool) async throws
    func stopScan() async
    func connect(_ device: String) async throws
    func disconnect(_ device: String) async
    func maximumWriteLength(_ device: String) async -> Int
    func services(_ device: String) async throws -> [String]
    func characteristics(_ device: String, _ service: String) async throws -> [BLECharacteristic]
    func read(_ device: String, _ characteristic: String) async throws -> [UInt8]
    func write(_ device: String, _ characteristic: String, _ data: [UInt8], _ response: Bool) async throws
    func notifications(_ device: String, _ characteristic: String, _ enabled: Bool) async throws
    func publish(_ services: [BLEService]) async throws
    func unpublish() async
    func advertise(_ name: String?, _ services: [String]) async throws
    func stopAdvertising() async
    func notify(_ characteristic: String, _ value: [UInt8]) async throws
    func shutdown() async
}

private actor BluetoothRadio {
    let preferFloss: Bool
    let callbacks: BLECallbacks
    private var transport: (any BLETransport)?
    private var flossSelected: Bool?
    init(preferFloss: Bool, callbacks: BLECallbacks) { self.preferFloss = preferFloss; self.callbacks = callbacks }

    func selected() async -> any BLETransport {
        let detected = preferFloss ? await FlossTransport.enabled() : false
        let useFloss = detected ?? flossSelected ?? false
        if let transport, flossSelected == useFloss { return transport }
        if let transport { await transport.shutdown() }
        let new: any BLETransport = useFloss ? FlossTransport(callbacks: callbacks) : BlueZTransport(callbacks: callbacks)
        transport = new
        flossSelected = useFloss
        return new
    }
    func shutdown() async {
        await transport?.shutdown()
        transport = nil; flossSelected = nil
    }
}

private final class BluetoothProvider: @unchecked Sendable {
    let loop: PALLoop
    let jobs = ServiceJobs()
    private(set) lazy var gatt: GATTProvider = GATTProvider(loop: loop, transport: { [unowned self] in await self.radio.selected() })
    private let preferFloss: Bool
    private lazy var radio: BluetoothRadio = BluetoothRadio(preferFloss: preferFloss, callbacks: BLECallbacks(event: { [weak self] event in
        self?.loop.post { self?.deliver(event) }
    }, read: { [weak self] device, uuid in await self?.serverRead(device, uuid) }, write: { [weak self] device, uuid, data in
        await self?.serverWrite(device, uuid, data) ?? false
    }, gatt: gatt.callbacks))
    private var handler: TKPBluetoothHandler?
    private var server: TKPBluetoothServerHandler?
    private var serverGeneration: UInt64 = 0
    private var publication: UUID?
    private var generation: UInt64 = 0
    private var monitor: UUID?
    private var pending: Set<UInt64> = []
    init(_ core: UnsafePointer<TKPInterface>, preferFloss: Bool) { loop = PALLoop(core); self.preferFloss = preferFloss }

    func state() -> TKPBluetoothState { bounded { [radio] in await radio.selected().state() } ?? .unknown }
    func setHandler(_ pointer: UnsafePointer<TKPBluetoothHandler>?) {
        generation &+= 1; pending.removeAll()
        if let monitor { jobs.cancel(monitor) }; monitor = nil
        handler = pointer.flatMap { $0.pointee.size >= MemoryLayout<TKPBluetoothHandler>.size ? $0.pointee : nil }
        if handler != nil {
            let current = generation
            let radio = self.radio
            monitor = jobs.start { [self] in
                var previous: TKPBluetoothState?
                while !Task.isCancelled {
                    let state = await radio.selected().state()
                    if state != previous {
                        previous = state
                        loop.post { if self.generation == current, let h = self.handler { h.stateChanged?(h.context, state) } }
                    }
                    try? await Task.sleep(for: .seconds(1))
                }
            }
        }
    }
    func setServer(_ pointer: UnsafePointer<TKPBluetoothServerHandler>?) {
        serverGeneration &+= 1
        let minimum = MemoryLayout<TKPBluetoothServerHandler>.offset(of: \TKPBluetoothServerHandler.servicesPublished)!
        guard let pointer, pointer.pointee.size >= minimum else { server = nil; return }
        var handler = TKPBluetoothServerHandler()
        let size = min(Int(pointer.pointee.size), MemoryLayout<TKPBluetoothServerHandler>.size)
        withUnsafeMutableBytes(of: &handler) { destination in
            _ = memcpy(destination.baseAddress!, pointer, size)
        }
        server = handler
    }
    func publish(_ services: [BLEService]) -> TKPStatus {
        guard publication == nil else { return .unavailable }
        return simple { try await $0.publish(services) }
    }
    func publishAsync(_ request: UInt64, _ services: [BLEService]) -> TKPStatus {
        guard publication == nil, server?.servicesPublished != nil else { return .invalid }
        let generation = serverGeneration, radio = self.radio
        publication = jobs.start { [self] in
            let success = (try? await radio.selected().publish(services)) != nil
            loop.post {
                self.publication = nil
                if self.serverGeneration == generation, let server = self.server {
                    server.servicesPublished?(server.context, request, success ? .success : .unavailable)
                }
            }
        }
        return .success
    }
    func unpublish() {
        if let publication { jobs.cancel(publication) }
        _ = simple { await $0.unpublish() }
    }
    func deliver(_ event: BLEEvent) {
        switch event {
        case .advertisement(let ad):
            guard let h = handler else { return }
            ad.device.withCString { device in
                (ad.name ?? "").withCString { name in
                    ad.data.withUnsafeBufferPointer { h.deviceDiscovered?(h.context, device, name, ad.rssi, $0.baseAddress, $0.count) }
                }
            }
        case .disconnected(let device):
            gatt.disconnected(device)
            if let h = handler { device.withCString { h.disconnected?(h.context, $0, .success) } }
        case .notification(let device, let uuid, let data): if let h = handler { deliverValue(h, 0, device, uuid, data, .success) }
        case .subscription(let device, let uuid, let enabled):
            if let h = server { device.withCString { device in uuid.withCString { h.subscriptionChanged?(h.context, device, $0, enabled) } } }
        case .centralDisconnected(let device): if let h = server { device.withCString { h.centralDisconnected?(h.context, $0) } }
        case .mtu(let device, let mtu):
            gatt.mtuChanged(device, mtu)
            if let h = handler { device.withCString { h.mtuChanged?(h.context, $0, UInt16(clamping: mtu)) } }
        }
    }
    // Server handlers have synchronous return values but run on the PAL loop.
    // Expire the request independently of the host loop if the host stops pumping.
    private func serverRead(_ device: String, _ uuid: String) async -> [UInt8]? {
        await loop.response { [weak self] in
            guard let h = self?.server, let callback = h.read else { return nil }
            var value = [UInt8](repeating: 0, count: 512)
            let length = value.withUnsafeMutableBufferPointer { buffer in
                device.withCString { device in uuid.withCString { callback(h.context, device, $0, buffer.baseAddress, buffer.count) } }
            }
            guard length >= 0, length <= value.count else { return nil }
            return Array(value.prefix(Int(length)))
        } ?? nil
    }
    private func serverWrite(_ device: String, _ uuid: String, _ data: [UInt8]) async -> Bool {
        await loop.response { [weak self] in
            guard let h = self?.server, let callback = h.write else { return false }
            return data.withUnsafeBufferPointer { buffer in device.withCString { device in uuid.withCString { callback(h.context, device, $0, buffer.baseAddress, buffer.count) } } }
        } ?? false
    }
    private func deliverValue(_ h: TKPBluetoothHandler, _ request: UInt64, _ device: String, _ uuid: String, _ bytes: [UInt8], _ status: TKPStatus) {
        bytes.withUnsafeBufferPointer { buffer in device.withCString { device in uuid.withCString { h.valueUpdated?(h.context, request, device, $0, buffer.baseAddress, buffer.count, status) } } }
    }
    func sync<T: Sendable>(_ operation: @escaping @Sendable (any BLETransport) async throws -> T) -> T? {
        bounded { [radio] in try await operation(radio.selected()) }
    }
    func simple(_ operation: @escaping @Sendable (any BLETransport) async throws -> Void) -> TKPStatus {
        sync { try await operation($0); return true } == true ? .success : .unavailable
    }
    func asyncOperation<T: Sendable>(_ request: UInt64, _ operation: @escaping @Sendable (any BLETransport) async throws -> T,
                                    completion: @escaping (TKPBluetoothHandler, T?) -> Void) -> TKPStatus {
        guard handler != nil, pending.insert(request).inserted else { return .invalid }
        let current = generation, radio = self.radio
        jobs.start { [self] in
            let result = try? await operation(radio.selected())
            loop.post {
                guard self.generation == current, self.pending.remove(request) != nil, let h = self.handler else { return }
                completion(h, result)
            }
        }
        return .success
    }
    func connect(_ request: UInt64, _ device: String) -> TKPStatus {
        asyncOperation(request, { try await $0.connect(device); return true }) { h, result in
            device.withCString { h.connected?(h.context, request, $0, result == true ? .success : .unavailable) }
        }
    }
    func services(_ request: UInt64, _ device: String) -> TKPStatus {
        asyncOperation(request, { try await $0.services(device) }) { h, result in
            withStrings(result ?? []) { values in device.withCString { h.servicesDiscovered?(h.context, request, $0, values.baseAddress, values.count, result == nil ? .unavailable : .success) } }
        }
    }
    func characteristics(_ request: UInt64, _ device: String, _ service: String) -> TKPStatus {
        asyncOperation(request, { try await $0.characteristics(device, canonicalUUID(service)) }) { h, result in
            let characteristics = result ?? []
            let properties = characteristics.map(\.properties)
            withStrings(characteristics.map(\.uuid)) { values in
                properties.withUnsafeBufferPointer { flags in device.withCString { device in service.withCString { h.characteristicsDiscovered?(h.context, request, device, $0, values.baseAddress, flags.baseAddress, values.count, result == nil ? .unavailable : .success) } } }
            }
        }
    }
    func read(_ request: UInt64, _ device: String, _ uuid: String) -> TKPStatus {
        asyncOperation(request, { try await $0.read(device, canonicalUUID(uuid)) }) { h, result in
            self.deliverValue(h, request, device, uuid, result ?? [], result == nil ? .unavailable : .success)
        }
    }
    func write(_ request: UInt64, _ device: String, _ uuid: String, _ data: [UInt8], _ response: Bool) -> TKPStatus {
        if !response { return simple { try await $0.write(device, canonicalUUID(uuid), data, false) } }
        return asyncOperation(request, { try await $0.write(device, canonicalUUID(uuid), data, true); return true }) { h, result in
            device.withCString { device in uuid.withCString { h.writeFinished?(h.context, request, device, $0, result == true ? .success : .unavailable) } }
        }
    }
    func shutdown() {
        setHandler(nil); setServer(nil)
        publication = nil
        let radio = self.radio
        let tasks = jobs.cancel() + gatt.shutdown()
        _ = bounded { await radio.shutdown(); for task in tasks { await task.value }; return true }
        loop.clear()
    }
}

func withStrings(_ strings: [String], _ body: (UnsafeBufferPointer<UnsafePointer<CChar>?>) -> Void) {
    let storage = strings.map { strdup($0) }
    defer { storage.forEach { free($0) } }
    storage.map { $0.map { UnsafePointer($0) } }.withUnsafeBufferPointer(body)
}
private func strings(_ values: UnsafePointer<UnsafePointer<CChar>?>?, _ count: Int) -> [String]? {
    guard count >= 0, count == 0 || values != nil else { return nil }
    return count == 0 ? [] : (0..<count).compactMap { values![$0].map { String(cString: $0) } }
}
private func bytes(_ value: UnsafePointer<UInt8>?, _ length: Int) -> [UInt8]? {
    guard length >= 0, length == 0 || value != nil else { return nil }
    return length == 0 ? [] : Array(UnsafeBufferPointer(start: value, count: length))
}

private var bluetooth: BluetoothProvider!
public func shutdownBluetooth() { bluetooth?.shutdown(); shutdownClassic() }
public func installBluetooth(_ core: UnsafePointer<TKPInterface>, preferFloss: Bool) -> UnsafePointer<TKPBluetoothInterface> {
    if bluetooth == nil { bluetooth = BluetoothProvider(core, preferFloss: preferFloss) }
    if bluetoothTable == nil {
        installGATT(bluetooth.gatt)
        // Floss has no attribute instances yet, and a program that finds these tables uses nothing else.
        let instances = !preferFloss || bounded { await FlossTransport.enabled() } == false
        bluetoothTable = makeBluetoothTable(classic: installClassic(core, preferFloss: preferFloss), instances: instances)
    }
    return bluetoothTable
}
private var bluetoothTable: UnsafePointer<TKPBluetoothInterface>!
private func makeBluetoothTable(classic: UnsafePointer<TKPBluetoothClassicInterface>, instances: Bool) -> UnsafePointer<TKPBluetoothInterface> {
    var value = TKPBluetoothInterface()
    value.size = UInt32(MemoryLayout<TKPBluetoothInterface>.size)
    value.version = UInt32(kTKPBluetoothVersion)
    value.setHandler = { bluetooth.setHandler($0) }
    value.state = { bluetooth.state() }
    value.startScan = { services, count, duplicates in
        guard let list = strings(services, count), list.count == count else { return .invalid }
        return bluetooth.simple { try await $0.startScan(list.map(canonicalUUID), duplicates) }
    }
    value.stopScan = { _ = bluetooth.simple { await $0.stopScan() } }
    value.connect = { request, device in guard let device else { return .invalid }; return bluetooth.connect(request, String(cString: device)) }
    value.disconnect = { device in guard let device else { return }; let id = String(cString: device); _ = bluetooth.simple { await $0.disconnect(id) } }
    value.maximumWriteLength = { device in guard let device else { return 0 }; let id = String(cString: device); return bluetooth.sync { await $0.maximumWriteLength(id) } ?? 0 }
    value.discoverServices = { request, device in guard let device else { return .invalid }; return bluetooth.services(request, String(cString: device)) }
    value.discoverCharacteristics = { request, device, service in guard let device, let service else { return .invalid }; return bluetooth.characteristics(request, String(cString: device), String(cString: service)) }
    value.read = { request, device, characteristic in guard let device, let characteristic else { return .invalid }; return bluetooth.read(request, String(cString: device), String(cString: characteristic)) }
    value.write = { request, device, characteristic, data, length, response in
        guard let device, let characteristic, let data = bytes(data, length) else { return .invalid }
        return bluetooth.write(request, String(cString: device), String(cString: characteristic), data, response)
    }
    value.setNotifications = { device, characteristic, enabled in
        guard let device, let characteristic else { return .invalid }
        let id = String(cString: device), uuid = canonicalUUID(String(cString: characteristic))
        return bluetooth.simple { try await $0.notifications(id, uuid, enabled) }
    }
    value.setServerHandler = { bluetooth.setServer($0) }
    value.publishServices = { services, count in
        guard let list = publishedServices(services, count) else { return .invalid }
        return bluetooth.publish(list)
    }
    value.publishServicesAsync = { request, services, count in
        guard let list = publishedServices(services, count) else { return .invalid }
        return bluetooth.publishAsync(request, list)
    }
    value.unpublishServices = { bluetooth.unpublish() }
    value.startAdvertising = { name, services, count in
        guard let list = strings(services, count), list.count == count else { return .invalid }
        let localName = name.map { String(cString: $0) }
        return bluetooth.simple { try await $0.advertise(localName, list.map(canonicalUUID)) }
    }
    value.stopAdvertising = { _ = bluetooth.simple { await $0.stopAdvertising() } }
    value.notify = { characteristic, data, length in
        guard let characteristic, let data = bytes(data, length) else { return .invalid }
        let uuid = canonicalUUID(String(cString: characteristic))
        return bluetooth.simple { try await $0.notify(uuid, data) }
    }
    if instances { (value.gattClient, value.gattServer, value.l2cap) = (gattClientTable, gattServerTable, channelTable) }
    value.classic = classic
    return table(value)
}

private func publishedServices(_ services: UnsafePointer<TKPGATTService>?, _ count: Int) -> [BLEService]? {
    guard count >= 0, count == 0 || services != nil else { return nil }
    let list: [BLEService] = (0..<count).compactMap { index in
        let service = services![index]
        guard let uuid = service.uuid, service.count >= 0, service.count == 0 || service.characteristics != nil else { return nil }
        let characteristics: [BLECharacteristic] = (0..<service.count).compactMap { index in
            let characteristic = service.characteristics![index]
            guard let uuid = characteristic.uuid else { return nil }
            return BLECharacteristic(uuid: canonicalUUID(String(cString: uuid)), properties: characteristic.properties.rawValue)
        }
        guard characteristics.count == service.count else { return nil }
        return BLEService(uuid: canonicalUUID(String(cString: uuid)), primary: service.primary, characteristics: characteristics)
    }
    return list.count == count ? list : nil
}
#endif
