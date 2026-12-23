#if DBus
import CTKP
import Foundation

// GATT by attribute instances, and LE channels, for every radio stack. The
// identifiers, transactions and accounting are here; a transport talks to its
// daemon and names a peer's attributes by keys of its own.

/// Why a request failed. The code, if there is one, is the peer's ATT error.
struct GATTFailure: Error, Equatable {
    var status = TKPStatus.unavailable
    var code: UInt8?
}

struct RemoteDescriptor: Sendable { var key: String; var uuid: String }
struct RemoteCharacteristic: Sendable { var key: String; var uuid: String; var properties: UInt8; var descriptors: [RemoteDescriptor] }
struct RemoteService: Sendable {
    var key: String
    var uuid: String
    var primary: Bool
    /// The keys of the services it includes.
    var included: [String]
    var characteristics: [RemoteCharacteristic]
}

struct LocalAttribute: Sendable {
    var identifier: UInt64
    var uuid: String
    var permissions: TKPGATTAttributePermissions
    /// What a read answers without asking the program.
    var value: [UInt8]?

    var readable: Bool { !permissions.isDisjoint(with: [.read, .readEncrypted, .readAuthenticated]) }
    var writable: Bool { !permissions.isDisjoint(with: [.write, .writeEncrypted, .writeAuthenticated]) }
}
struct LocalCharacteristic: Sendable { var attribute: LocalAttribute; var properties: UInt8; var descriptors: [LocalAttribute] }
struct LocalService: Sendable {
    var identifier: UInt64
    var uuid: String
    var primary: Bool
    var characteristics: [LocalCharacteristic]
    var included: [UInt64]

    var attributes: [LocalAttribute] { characteristics.flatMap { [$0.attribute] + $0.descriptors } }
}

/// What a request of a central is answered with: an ATT status, and a value if that is 0.
struct GATTAnswer: Sendable, Equatable { var status: UInt8; var value: [UInt8] = [] }

enum GATTEvent: Sendable {
    /// A notification of a characteristic, by its key.
    case value(String, String, [UInt8])
    /// The attributes that a device was known by have changed.
    case invalidated(String)
    /// A central changed what it wants of a characteristic: 1 for notifications, 2 for indications.
    case configuration(String, UInt64, UInt16)
    case centralDisconnected(String)
    /// The daemon went away, and everything published with it.
    case reset
    /// A channel to a published PSM, whose descriptor is the receiver's.
    case channel(String, UInt16, Int32)
}

struct GATTCallbacks: Sendable {
    var event: @Sendable (GATTEvent) -> Void
    /// The central, the attribute, the offset, and the most that its reply can hold.
    var read: @Sendable (String, UInt64, Int, Int) async -> GATTAnswer
    var write: @Sendable (String, [(UInt64, [UInt8])], Bool) async -> UInt8
}

protocol GATTTransport: Sendable {
    /// All the services of a connected device, in the order of its database.
    func database(of device: String) async throws -> [RemoteService]
    func readAttribute(_ key: String, of device: String, offset: Int) async throws -> [UInt8]
    func writeAttribute(_ key: String, of device: String, offset: Int, _ value: [UInt8], response: Bool) async throws
    func setNotifications(_ key: String, of device: String, _ enabled: Bool) async throws
    /// A connection's signal strength, or nil without a reading.
    func signalStrength(of device: String) async throws -> Int32?

    func publish(_ service: LocalService) async throws
    func unpublish(service: UInt64) async throws
    func unpublishInstances() async
    /// Returns once the value is on its way, and with an indication once it is confirmed, if the daemon tells.
    func send(_ value: [UInt8], of characteristic: UInt64, to central: String, indicate: Bool) async throws

    func listen(encrypted: Bool) async throws -> UInt16
    func stopListening(_ psm: UInt16) async throws
    /// Opens a channel as a stream of bytes.
    func openChannel(to device: String, _ psm: UInt16) async throws -> Int32
}

/// Work that is done in the order it was given, separately for each key.
final class OrderedWork: @unchecked Sendable {
    private let lock = NSLock()
    private var last: [String: (number: UInt64, task: Task<Void, Never>)] = [:]
    private var tasks: [UInt64: Task<Void, Never>] = [:]
    private var next: UInt64 = 0

    func start(_ key: String, _ operation: @escaping @Sendable () async -> Void) {
        lock.lock()
        defer { lock.unlock() }
        next += 1
        let number = next, previous = last[key]?.task
        let task = Task.detached {
            await previous?.value
            if !Task.isCancelled { await operation() }
            self.finished(key, number)
        }
        last[key] = (number, task)
        tasks[number] = task
    }
    private func finished(_ key: String, _ number: UInt64) {
        lock.lock()
        tasks[number] = nil
        if last[key]?.number == number { last[key] = nil }
        lock.unlock()
    }
    func cancel() -> [Task<Void, Never>] {
        lock.lock()
        let running = Array(tasks.values)
        lock.unlock()
        for task in running { task.cancel() }
        return running
    }
}

/// A central's request, answered once.
private final class Transaction: @unchecked Sendable {
    private let lock = NSLock()
    private var continuation: CheckedContinuation<GATTAnswer, Never>?
    init(_ continuation: CheckedContinuation<GATTAnswer, Never>) { self.continuation = continuation }
    @discardableResult
    func answer(_ answer: GATTAnswer) -> Bool {
        lock.lock()
        let waiting = continuation
        continuation = nil
        lock.unlock()
        waiting?.resume(returning: answer)
        return waiting != nil
    }
}

private enum ATT {
    static let readNotPermitted: UInt8 = 0x02, writeNotPermitted: UInt8 = 0x03, invalidOffset: UInt8 = 0x07
    static let invalidLength: UInt8 = 0x0D, unlikely: UInt8 = 0x0E
    /// The longest value that an attribute can have.
    static let maximumLength = 512
}

/// Everything but `callbacks` belongs to the thread that pumps the platform's events.
final class GATTProvider: @unchecked Sendable {
    private let loop: PALLoop
    private let work = OrderedWork()
    private let transport: @Sendable () async -> any Sendable

    private var client: TKPGATTClientHandler?
    private var clientGeneration: UInt64 = 0
    private struct Instance { var key: String; var kind: TKPGATTAttributeKind; var properties: UInt8 }
    private struct Peer { var epoch: UInt64; var instances: [Instance] = []; var numbers: [String: Int] = [:] }
    private var peers: [String: Peer] = [:]
    private var epoch: UInt64 = 0

    private var server: TKPGATTServerHandler?
    private var serverGeneration: UInt64 = 0
    private var services: [UInt64: LocalService] = [:]
    private var publishing: [UInt64: LocalService] = [:]
    private var attributes: [UInt64: LocalAttribute] = [:]
    private var transactions: [String: Transaction] = [:]
    private var nextTransaction: UInt64 = 1
    private var subscriptions: [String: [UInt64: UInt16]] = [:]
    private var limits: [String: Int] = [:]
    private struct Notification { var central: String; var indicate: Bool }
    private var notifications: [UInt64: Notification] = [:]
    private var nextNotification: UInt64 = 1

    private var channels: TKPL2CAPHandler?
    private var channelGeneration: UInt64 = 0
    private var listening: Set<UInt16> = []

    /// The transport is asked for before each use, as it can change. One that isn't a `GATTTransport` offers nothing here.
    init(loop: PALLoop, transport: @escaping @Sendable () async -> any Sendable) { (self.loop, self.transport) = (loop, transport) }

    var callbacks: GATTCallbacks {
        GATTCallbacks(event: { [weak self] event in
            guard let self else { return }
            self.loop.post { self.deliver(event) }
        }, read: { [weak self] central, attribute, offset, limit in
            await self?.read(central, attribute, offset, limit) ?? GATTAnswer(status: ATT.unlikely)
        }, write: { [weak self] central, writes, prepared in
            await self?.write(central, writes, prepared) ?? ATT.unlikely
        })
    }

    /// Does something with the transport, after what was started before with the same key, and tells how it went on the event thread.
    private func start<Value: Sendable>(_ key: String, _ operation: @escaping @Sendable (any GATTTransport) async throws -> Value,
                                        completion: @escaping (Result<Value, GATTFailure>) -> Void) {
        let transport = self.transport
        work.start(key) { [loop] in
            var result: Result<Value, GATTFailure>
            do {
                guard let transport = await transport() as? any GATTTransport else { throw GATTFailure(status: .unsupported) }
                result = .success(try await operation(transport))
            } catch { result = .failure(failure(error)) }
            let finished = result
            loop.post { completion(finished) }
        }
    }

    private func deliver(_ event: GATTEvent) {
        switch event {
        case .value(let device, let key, let value):
            guard let client, let peer = peers[device], let number = peer.numbers[key] else { return }
            bytes(value) { value, count in
                device.withCString { client.valueUpdated?(client.context, 0, $0, peer.epoch << 16 | UInt64(number), value, count, result(nil)) }
            }
        case .invalidated(let device):
            guard let peer = peers.removeValue(forKey: device), !peer.instances.isEmpty, let client else { return }
            device.withCString { client.databaseInvalidated?(client.context, $0) }
        case .configuration(let central, let characteristic, let bits):
            guard attributes[characteristic] != nil else { return }
            subscriptions[central, default: [:]][characteristic] = bits == 0 ? nil : bits
            if let server { central.withCString { server.subscriptionChanged?(server.context, $0, characteristic, bits) } }
        case .centralDisconnected(let central):
            subscriptions[central] = nil
            limits[central] = nil
            if let server { central.withCString { server.centralDisconnected?(server.context, $0) } }
        case .reset:
            peers.removeAll()
            services.removeAll(); attributes.removeAll(); subscriptions.removeAll(); limits.removeAll()
            listening.removeAll()
            endTransactions()
        case .channel(let device, let psm, let descriptor):
            guard let channels, let opened = channels.opened, listening.contains(psm) else { close(descriptor); return }
            device.withCString { opened(channels.context, 0, $0, psm, descriptor, .success) }
        }
    }

    // MARK: A device's attributes

    func setClient(_ handler: UnsafePointer<TKPGATTClientHandler>?) {
        clientGeneration += 1
        client = copied(handler)
    }

    /// The identifiers of a device's attributes are worth nothing once it is gone.
    func disconnected(_ device: String) { peers[device] = nil }

    func mtuChanged(_ device: String, _ mtu: Int) { limits[device] = mtu }

    private func instance(_ identifier: UInt64, of device: String) -> Instance? {
        guard let peer = peers[device], identifier >> 16 == peer.epoch else { return nil }
        let index = Int(identifier & 0xFFFF) - 1
        return peer.instances.indices.contains(index) ? peer.instances[index] : nil
    }

    private func identifier(of instance: Instance, in peer: inout Peer) -> UInt64? {
        if let number = peer.numbers[instance.key] { return peer.epoch << 16 | UInt64(number) }
        guard peer.instances.count < 0xFFFF else { return nil }
        peer.instances.append(instance)
        peer.numbers[instance.key] = peer.instances.count
        return peer.epoch << 16 | UInt64(peer.instances.count)
    }

    /// As `start`, for a device: the answer is stale if its attributes changed meanwhile.
    private func ask<Value: Sendable>(_ device: String, _ operation: @escaping @Sendable (any GATTTransport) async throws -> Value,
                                      completion: @escaping (TKPGATTClientHandler, Result<Value, GATTFailure>) -> Void) -> TKPStatus {
        guard client != nil else { return .invalid }
        if peers[device] == nil {
            epoch += 1
            peers[device] = Peer(epoch: epoch)
        }
        let asked = peers[device]!.epoch, generation = clientGeneration
        start("peer " + device, operation) { [self] outcome in
            guard generation == clientGeneration, let client else { return }
            let stale = peers[device]?.epoch != asked
            if case .success = outcome, stale { completion(client, .failure(GATTFailure(status: .stale))) } else { completion(client, outcome) }
        }
        return .success
    }

    private func discover(_ request: UInt64, _ device: String, _ parent: UInt64, _ kind: TKPGATTAttributeKind,
                          _ found: @escaping @Sendable ([RemoteService]) -> [(instance: (key: String, properties: UInt8), uuid: String, primary: Bool)]) -> TKPStatus {
        ask(device, { found(try await $0.database(of: device)) }) { [self] client, outcome in
            var entries: [TKPGATTAttributeInstance] = [], uuids: [String] = [], failure: GATTFailure?
            switch outcome {
            case .failure(let error): failure = error
            case .success(let list):
                for item in list {
                    guard let identifier = identifier(of: Instance(key: item.instance.key, kind: kind, properties: item.instance.properties), in: &peers[device]!) else { continue }
                    entries.append(TKPGATTAttributeInstance(identifier: identifier, kind: kind, uuid: nil, properties: .init(rawValue: item.instance.properties), primary: item.primary))
                    uuids.append(item.uuid)
                }
            }
            withStrings(uuids) { strings in
                for index in entries.indices { entries[index].uuid = strings[index] }
                entries.withUnsafeBufferPointer { entries in
                    device.withCString { client.discovered?(client.context, request, $0, parent, kind, entries.baseAddress, entries.count, result(failure)) }
                }
            }
        }
    }

    func discoverServices(_ request: UInt64, _ device: String, primary: Bool) -> TKPStatus {
        discover(request, device, 0, .serviceInstance) { $0.filter { $0.primary == primary }.map { (($0.key, 0), $0.uuid, $0.primary) } }
    }
    func discoverIncluded(_ request: UInt64, _ device: String, _ service: UInt64) -> TKPStatus {
        guard let parent = instance(service, of: device), parent.kind == .serviceInstance else { return .stale }
        return discover(request, device, service, .serviceInstance) { services in
            let included = services.first { $0.key == parent.key }?.included ?? []
            return included.compactMap { key in services.first { $0.key == key } }.map { (($0.key, 0), $0.uuid, $0.primary) }
        }
    }
    func discoverCharacteristics(_ request: UInt64, _ device: String, _ service: UInt64) -> TKPStatus {
        guard let parent = instance(service, of: device), parent.kind == .serviceInstance else { return .stale }
        return discover(request, device, service, .characteristicInstance) { services in
            (services.first { $0.key == parent.key }?.characteristics ?? []).map { (($0.key, $0.properties), $0.uuid, false) }
        }
    }
    func discoverDescriptors(_ request: UInt64, _ device: String, _ characteristic: UInt64) -> TKPStatus {
        guard let parent = instance(characteristic, of: device), parent.kind == .characteristicInstance else { return .stale }
        return discover(request, device, characteristic, .descriptorInstance) { services in
            (services.lazy.flatMap(\.characteristics).first { $0.key == parent.key }?.descriptors ?? []).map { (($0.key, 0), $0.uuid, false) }
        }
    }

    func read(_ request: UInt64, _ device: String, _ attribute: UInt64, _ offset: Int) -> TKPStatus {
        guard let instance = instance(attribute, of: device), instance.kind != .serviceInstance else { return .stale }
        guard offset <= ATT.maximumLength else { return .invalid }
        return ask(device, { try await $0.readAttribute(instance.key, of: device, offset: offset) }) { client, outcome in
            bytes((try? outcome.get()) ?? []) { value, count in
                device.withCString { client.valueUpdated?(client.context, request, $0, attribute, value, count, result(outcome.failure)) }
            }
        }
    }
    func write(_ request: UInt64, _ device: String, _ attribute: UInt64, _ offset: Int, _ value: [UInt8], _ response: Bool) -> TKPStatus {
        guard let instance = instance(attribute, of: device), instance.kind != .serviceInstance else { return .stale }
        // Only a write with a response has an offset, and descriptors have no other kind.
        guard offset + value.count <= ATT.maximumLength, response || offset == 0 && instance.kind == .characteristicInstance else { return .invalid }
        return ask(device, { try await $0.writeAttribute(instance.key, of: device, offset: offset, value, response: response); return true }) { client, outcome in
            device.withCString { client.writeFinished?(client.context, request, $0, attribute, result(outcome.failure)) }
        }
    }
    func setNotifications(_ request: UInt64, _ device: String, _ characteristic: UInt64, _ enabled: Bool) -> TKPStatus {
        guard let instance = instance(characteristic, of: device), instance.kind == .characteristicInstance else { return .stale }
        guard instance.properties & 0x30 != 0 else { return .unsupported }
        return ask(device, { try await $0.setNotifications(instance.key, of: device, enabled); return true }) { client, outcome in
            device.withCString { client.notificationsChanged?(client.context, request, $0, characteristic, enabled, result(outcome.failure)) }
        }
    }
    func readSignalStrength(_ request: UInt64, _ device: String) -> TKPStatus {
        ask(device, { try await $0.signalStrength(of: device) }) { client, outcome in
            let reading = (try? outcome.get()).flatMap { $0 }.flatMap { (-127...20).contains($0) ? $0 : nil }
            device.withCString { client.rssiRead?(client.context, request, $0, reading ?? 127, result(outcome.failure)) }
        }
    }

    // MARK: This computer's attributes

    func setServer(_ handler: UnsafePointer<TKPGATTServerHandler>?) {
        if handler == nil {
            if server != nil { start("server", { await $0.unpublishInstances() }) { _ in } }
            serverGeneration += 1
            services.removeAll(); publishing.removeAll(); attributes.removeAll()
            subscriptions.removeAll(); notifications.removeAll()
            endTransactions()
        }
        server = copied(handler)
    }

    private func endTransactions() {
        let waiting = transactions.values
        transactions.removeAll()
        for transaction in waiting { transaction.answer(GATTAnswer(status: ATT.unlikely)) }
    }

    func publish(_ request: UInt64, _ service: LocalService) -> TKPStatus {
        guard server != nil else { return .unavailable }
        let taken = [services, publishing].flatMap { $0.values.flatMap { [$0.identifier] + $0.attributes.map(\.identifier) } }
        let identifiers = [service.identifier] + service.attributes.map(\.identifier)
        guard !identifiers.contains(0), Set(identifiers).count == identifiers.count, Set(taken).isDisjoint(with: identifiers),
              service.included.allSatisfy({ services[$0] != nil }) else { return .invalid }
        publishing[service.identifier] = service
        // A central may ask as soon as the daemon has the service.
        for attribute in service.attributes { attributes[attribute.identifier] = attribute }
        let generation = serverGeneration
        start("server", { try await $0.publish(service); return true }) { [self] outcome in
            guard generation == serverGeneration, let server else { return }
            publishing[service.identifier] = nil
            if case .success = outcome { services[service.identifier] = service } else { forget(service) }
            server.published?(server.context, request, service.identifier, result(outcome.failure))
        }
        return .success
    }
    private func forget(_ service: LocalService) {
        for attribute in service.attributes {
            attributes[attribute.identifier] = nil
            for central in subscriptions.keys { subscriptions[central]?[attribute.identifier] = nil }
        }
    }
    func unpublish(_ request: UInt64, _ identifier: UInt64) -> TKPStatus {
        guard server != nil else { return .unavailable }
        guard services[identifier] != nil else { return .stale }
        let generation = serverGeneration
        start("server", { try await $0.unpublish(service: identifier); return true }) { [self] outcome in
            guard generation == serverGeneration, let server else { return }
            if case .success = outcome, let service = services.removeValue(forKey: identifier) { forget(service) }
            server.unpublished?(server.context, request, identifier, result(outcome.failure))
        }
        return .success
    }

    /// Has the program answer a request, for which `ask` calls its handler, or answers at once.
    private func transact(_ ask: @escaping (String) -> GATTAnswer?) async -> GATTAnswer {
        await withCheckedContinuation { continuation in
            let transaction = Transaction(continuation)
            loop.post { [self] in
                let name = String(nextTransaction)
                nextTransaction += 1
                transactions[name] = transaction
                if let answer = ask(name) { transactions[name] = nil; transaction.answer(answer) }
            }
            // As long as the protocol waits, even if the program stops pumping.
            DispatchQueue.global().asyncAfter(deadline: .now() + 30) { transaction.answer(GATTAnswer(status: ATT.unlikely)) }
        }
    }

    private func read(_ central: String, _ identifier: UInt64, _ offset: Int, _ limit: Int) async -> GATTAnswer {
        let answer = await transact { [self] transaction in
            guard let server, let read = server.read, let attribute = attributes[identifier], attribute.readable else { return GATTAnswer(status: ATT.readNotPermitted) }
            if let value = attribute.value { return GATTAnswer(status: 0, value: value) }
            guard offset <= ATT.maximumLength else { return GATTAnswer(status: ATT.invalidOffset) }
            transaction.withCString { transaction in central.withCString { read(server.context, transaction, $0, identifier, UInt16(offset), limit) } }
            return nil
        }
        // An answer is the whole value, whatever part was asked for.
        guard answer.status == 0 else { return GATTAnswer(status: answer.status) }
        return offset > answer.value.count ? GATTAnswer(status: ATT.invalidOffset) : GATTAnswer(status: 0, value: Array(answer.value[offset...]))
    }

    private func write(_ central: String, _ writes: [(UInt64, [UInt8])], _ prepared: Bool) async -> UInt8 {
        await transact { [self] transaction in
            guard let server, let write = server.write, !writes.isEmpty,
                  writes.allSatisfy({ attributes[$0.0]?.writable == true }) else { return GATTAnswer(status: ATT.writeNotPermitted) }
            guard writes.allSatisfy({ $0.1.count <= ATT.maximumLength }) else { return GATTAnswer(status: ATT.invalidLength) }
            writes.flatMap(\.1).withUnsafeBufferPointer { values in
                var start = 0
                let list = writes.map { identifier, value -> TKPGATTLocalWrite in
                    defer { start += value.count }
                    return TKPGATTLocalWrite(attribute: identifier, value: values.baseAddress.map { $0 + start }, length: value.count)
                }
                transaction.withCString { transaction in central.withCString { write(server.context, transaction, $0, list, list.count, prepared) } }
            }
            return nil
        }.status
    }

    func respond(_ name: String, _ status: UInt8, _ value: [UInt8]) -> TKPStatus {
        guard value.count <= ATT.maximumLength else { return .invalid }
        guard let transaction = transactions.removeValue(forKey: name) else { return .stale }
        return transaction.answer(GATTAnswer(status: status, value: value)) ? .success : .stale
    }

    func canNotify(_ centrals: [String], _ characteristic: UInt64, _ length: Int) -> TKPStatus {
        guard server != nil else { return .unavailable }
        guard length <= ATT.maximumLength, centrals.count <= 64, Set(centrals).count == centrals.count else { return .invalid }
        guard attributes[characteristic] != nil else { return .stale }
        guard notifications.count + centrals.count <= 64 else { return .noMemory }
        for central in centrals {
            guard let configuration = subscriptions[central]?[characteristic], length <= max(23, limits[central] ?? 23) - 3 else { return .invalid }
            // ATT has one indication at a time wait for its confirmation.
            if configuration & 3 == 2, notifications.values.contains(where: { $0.central == central && $0.indicate }) { return .noMemory }
        }
        return .success
    }
    func notify(_ request: UInt64, _ central: String, _ characteristic: UInt64, _ value: [UInt8]) -> TKPStatus {
        let possible = canNotify([central], characteristic, value.count)
        guard possible == .success, let configuration = subscriptions[central]?[characteristic] else { return possible }
        let number = nextNotification, generation = serverGeneration, indicate = configuration & 3 == 2
        nextNotification += 1
        notifications[number] = Notification(central: central, indicate: indicate)
        start("central " + central, { try await $0.send(value, of: characteristic, to: central, indicate: indicate); return true }) { [self] outcome in
            guard generation == serverGeneration, notifications.removeValue(forKey: number) != nil, let server else { return }
            central.withCString { server.notificationFinished?(server.context, request, $0, characteristic, result(outcome.failure)) }
            server.notificationCapacityChanged?(server.context)
        }
        return .success
    }

    // MARK: Channels

    func setChannels(_ handler: UnsafePointer<TKPL2CAPHandler>?) {
        if handler == nil {
            channelGeneration += 1
            for psm in listening { start("channels", { try await $0.stopListening(psm) }) { _ in } }
            listening.removeAll()
        }
        channels = copied(handler)
    }
    func publishChannel(_ request: UInt64, encrypted: Bool) -> TKPStatus {
        guard channels != nil else { return .unavailable }
        let generation = channelGeneration
        start("channels", { try await $0.listen(encrypted: encrypted) }) { [self] outcome in
            let psm = try? outcome.get()
            guard generation == channelGeneration, let channels else {
                if let psm { start("channels", { try await $0.stopListening(psm) }) { _ in } }
                return
            }
            if let psm { listening.insert(psm) }
            channels.published?(channels.context, request, psm ?? 0, outcome.failure?.status ?? .success)
        }
        return .success
    }
    func unpublishChannel(_ request: UInt64, _ psm: UInt16) -> TKPStatus {
        guard listening.contains(psm) else { return .invalid }
        let generation = channelGeneration
        start("channels", { try await $0.stopListening(psm) }) { [self] outcome in
            guard generation == channelGeneration, let channels else { return }
            if outcome.failure == nil { listening.remove(psm) }
            channels.unpublished?(channels.context, request, psm, outcome.failure?.status ?? .success)
        }
        return .success
    }
    func openChannel(_ request: UInt64, _ device: String, _ psm: UInt16) -> TKPStatus {
        guard (1...0xFF).contains(psm) else { return .invalid }
        guard channels != nil else { return .unavailable }
        let generation = channelGeneration
        start("channel \(request)", { try await $0.openChannel(to: device, psm) }) { [self] outcome in
            let descriptor = try? outcome.get()
            guard generation == channelGeneration, let channels, let opened = channels.opened else {
                if let descriptor { close(descriptor) }
                return
            }
            device.withCString { opened(channels.context, request, $0, psm, descriptor ?? -1, outcome.failure?.status ?? .success) }
        }
        return .success
    }

    /// Forgets every handler, and returns the work that is still going on, which it cancelled.
    func shutdown() -> [Task<Void, Never>] {
        (client, server, channels) = (nil, nil, nil)
        clientGeneration += 1; serverGeneration += 1; channelGeneration += 1
        peers.removeAll(); services.removeAll(); publishing.removeAll(); attributes.removeAll()
        subscriptions.removeAll(); limits.removeAll(); notifications.removeAll(); listening.removeAll()
        endTransactions()
        return work.cancel()
    }
}

private extension Result where Failure == GATTFailure {
    var failure: GATTFailure? { if case .failure(let error) = self { return error }; return nil }
}

private func failure(_ error: any Error) -> GATTFailure {
    switch error {
    case let error as GATTFailure: error
    case ServiceError.invalid: GATTFailure(status: .invalid)
    default: GATTFailure()
    }
}

private let attDomain: StaticString = "att"
private func result(_ failure: GATTFailure?) -> TKPGATTResult {
    guard let failure else { return TKPGATTResult(status: .success, domain: nil, code: 0) }
    guard let code = failure.code else { return TKPGATTResult(status: failure.status, domain: nil, code: 0) }
    return TKPGATTResult(status: failure.status, domain: UnsafeRawPointer(attDomain.utf8Start).assumingMemoryBound(to: CChar.self), code: Int64(code))
}

private func bytes(_ values: [UInt8], _ body: (UnsafePointer<UInt8>?, Int) -> Void) {
    values.withUnsafeBufferPointer { body($0.baseAddress, $0.count) }
}

/// A handler that may be of an older, shorter kind: the members that it doesn't have are null.
private func copied<Handler>(_ pointer: UnsafePointer<Handler>?) -> Handler? {
    guard let pointer else { return nil }
    let source = UnsafeRawPointer(pointer), size = MemoryLayout<Handler>.size
    return withUnsafeTemporaryAllocation(byteCount: size, alignment: MemoryLayout<Handler>.alignment) { buffer in
        buffer.initializeMemory(as: UInt8.self, repeating: 0)
        buffer.baseAddress!.copyMemory(from: source, byteCount: min(size, Int(source.load(as: UInt32.self))))
        return buffer.baseAddress!.load(as: Handler.self)
    }
}

// MARK: The tables

private func text(_ value: UnsafePointer<CChar>?) -> String? { value.map { String(cString: $0) } }
private func list<Element>(_ values: UnsafePointer<Element>?, _ count: Int) -> [Element]? {
    guard count == 0 || values != nil, count >= 0, count <= 1024 else { return nil }
    return Array(UnsafeBufferPointer(start: values, count: count))
}

private func localAttribute(_ value: TKPGATTLocalAttribute) -> LocalAttribute? {
    guard let uuid = text(value.uuid).map(canonicalUUID), UUID(uuidString: uuid) != nil, value.length <= ATT.maximumLength,
          let bytes = list(value.value, value.length) else { return nil }
    // Without bytes there is no fixed value, whatever the pointer is, and reads ask the program.
    return LocalAttribute(identifier: value.identifier, uuid: uuid, permissions: value.permissions, value: bytes.isEmpty ? nil : bytes)
}
private func localService(_ service: TKPGATTLocalService) -> LocalService? {
    guard let uuid = text(service.uuid).map(canonicalUUID), UUID(uuidString: uuid) != nil,
          let characteristics = list(service.characteristics, service.characteristicCount),
          let included = list(service.includedServices, service.includedServiceCount) else { return nil }
    var made = LocalService(identifier: service.identifier, uuid: uuid, primary: service.primary, characteristics: [], included: included)
    for characteristic in characteristics {
        guard let attribute = localAttribute(characteristic.attribute), let descriptors = list(characteristic.descriptors, characteristic.descriptorCount) else { return nil }
        let attributes = descriptors.compactMap(localAttribute)
        // Centrals configure notifications with a descriptor that the daemon adds.
        guard attributes.count == descriptors.count, !attributes.contains(where: { $0.uuid == canonicalUUID("2902") }) else { return nil }
        made.characteristics.append(LocalCharacteristic(attribute: attribute, properties: characteristic.properties.rawValue, descriptors: attributes))
    }
    return made
}

private var gatt: GATTProvider!
/// Makes a provider the one that the tables use.
func installGATT(_ provider: GATTProvider) { gatt = provider }

let gattClientTable: UnsafePointer<TKPGATTClientInterface> = {
    var value = TKPGATTClientInterface()
    value.size = UInt32(MemoryLayout<TKPGATTClientInterface>.size)
    value.setHandler = { gatt.setClient($0) }
    value.discoverServices = { request, device, primary in
        guard let device = text(device) else { return .invalid }
        return gatt.discoverServices(request, device, primary: primary)
    }
    value.discoverIncludedServices = { request, device, service in
        guard let device = text(device) else { return .invalid }
        return gatt.discoverIncluded(request, device, service)
    }
    value.discoverCharacteristics = { request, device, service in
        guard let device = text(device) else { return .invalid }
        return gatt.discoverCharacteristics(request, device, service)
    }
    value.discoverDescriptors = { request, device, characteristic in
        guard let device = text(device) else { return .invalid }
        return gatt.discoverDescriptors(request, device, characteristic)
    }
    value.read = { request, device, attribute, offset in
        guard let device = text(device) else { return .invalid }
        return gatt.read(request, device, attribute, Int(offset))
    }
    value.write = { request, device, attribute, offset, value, length, response in
        guard let device = text(device), let value = list(value, length) else { return .invalid }
        return gatt.write(request, device, attribute, Int(offset), value, response)
    }
    value.setNotifications = { request, device, characteristic, enabled in
        guard let device = text(device) else { return .invalid }
        return gatt.setNotifications(request, device, characteristic, enabled)
    }
    value.readRSSI = { request, device in
        guard let device = text(device) else { return .invalid }
        return gatt.readSignalStrength(request, device)
    }
    return table(value)
}()

let gattServerTable: UnsafePointer<TKPGATTServerInterface> = {
    var value = TKPGATTServerInterface()
    value.size = UInt32(MemoryLayout<TKPGATTServerInterface>.size)
    value.setHandler = { gatt.setServer($0) }
    value.publish = { request, service in
        guard let service = service.flatMap({ localService($0.pointee) }) else { return .invalid }
        return gatt.publish(request, service)
    }
    value.unpublish = { gatt.unpublish($0, $1) }
    value.respond = { transaction, status, value, length in
        guard let transaction = text(transaction), let value = list(value, length) else { return .invalid }
        return gatt.respond(transaction, status, value)
    }
    value.notify = { request, central, characteristic, value, length in
        guard let central = text(central), let value = list(value, length) else { return .invalid }
        return gatt.notify(request, central, characteristic, value)
    }
    value.canNotify = { centrals, count, characteristic, length in
        guard let centrals = list(centrals, count) else { return .invalid }
        let names = centrals.compactMap(text)
        return names.count == count ? gatt.canNotify(names, characteristic, length) : .invalid
    }
    return table(value)
}()

let channelTable: UnsafePointer<TKPL2CAPInterface> = {
    var value = TKPL2CAPInterface()
    value.size = UInt32(MemoryLayout<TKPL2CAPInterface>.size)
    value.setHandler = { gatt.setChannels($0) }
    value.publish = { gatt.publishChannel($0, encrypted: $1) }
    value.unpublish = { gatt.unpublishChannel($0, $1) }
    value.open = { request, device, psm in
        guard let device = text(device) else { return .invalid }
        return gatt.openChannel(request, device, psm)
    }
    return table(value)
}()
#endif
