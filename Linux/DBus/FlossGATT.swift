#if DBus
import CTKP
import DBus
import Foundation

// GATT by attribute instances, and LE channels, with Floss. Attributes are
// known by the handles that Floss gives them.

struct FlossGATT {
    /// A published characteristic or descriptor, and the program's identifier of it.
    struct Local { var identifier: UInt64; var writable: Bool }
    var services: [UInt64: Int32] = [:]
    var definitions: [UInt64: LocalService] = [:]
    var attributes: [Int32: Local] = [:]
    var handles: [UInt64: Int32] = [:]
    /// The descriptors that configure notifications: the characteristic of each, and the bits that it allows.
    var configurations: [Int32: (characteristic: UInt64, allowed: UInt16)] = [:]

    struct Central { var mtu = 23; var subscriptions: [UInt64: UInt16] = [:]; var parts: [PreparedPart] = [] }
    var centrals: [String: Central] = [:]
    /// Answers each central in the order that it asked.
    let work = OrderedWork()

    /// What the socket manager knows the callbacks by.
    var sockets: UInt32?
    /// Sockets that listen, and their numbers once those are told, or 0 if they failed.
    var listeners: [UInt64: UInt16?] = [:]
    struct Outcome { var descriptor: Int32? }
    /// How attempts to open channels ended, as long as anything waits for one.
    var outcomes: [UInt64: Outcome] = [:]
    var openers = 0
}

/// A part of a long write.
struct PreparedPart: Sendable { var attribute: UInt64; var offset: Int; var value: [UInt8] }
/// Joins the parts to one value for each attribute, in the order that they were first named, or gives an ATT error.
func joined(_ parts: [PreparedPart]) -> Result<[(UInt64, [UInt8])], GATTFailure> {
    var values: [(UInt64, [UInt8])] = []
    for part in parts {
        let index = values.firstIndex { $0.0 == part.attribute } ?? values.count
        if index == values.count { values.append((part.attribute, [])) }
        let length = values[index].1.count
        guard (0...length).contains(part.offset) else { return .failure(GATTFailure(code: 0x07)) }
        guard part.offset + part.value.count <= 512 else { return .failure(GATTFailure(code: 0x0D)) }
        values[index].1.replaceSubrange(part.offset..<min(length, part.offset + part.value.count), with: part.value)
    }
    return .success(values)
}

extension FlossTransport: GATTTransport {
    private func tell(_ event: GATTEvent) { callbacks.gatt.event(event) }

    func resetInstances() {
        for central in gatt.centrals.keys { tell(.centralDisconnected(central)) }
        for outcome in gatt.outcomes.values { if let descriptor = outcome.descriptor { close(descriptor) } }
        _ = gatt.work.cancel()
        gatt = FlossGATT()
        tell(.reset)
    }

    // MARK: A device's attributes

    func database(of device: String) async throws -> [RemoteService] {
        guard connected.contains(device) else { throw ServiceError.unavailable }
        _ = try await services(device)
        func all(_ properties: [String: Argument], _ name: String) -> [(key: String, uuid: String, properties: [String: Argument])] {
            properties[name]?.array.map(\.properties).compactMap { one in
                guard let handle = one["instance_id"]?.integer, let uuid = one["uuid"].flatMap(flossUUID) else { return nil }
                return (String(handle), uuid, one)
            } ?? []
        }
        return all(["services": flossArray("a{sv}", (discovered[device] ?? []).map(Argument.properties))], "services").map { service in
            RemoteService(key: service.key, uuid: service.uuid, primary: (service.properties["service_type"]?.integer ?? 0) == 0,
                          included: all(service.properties, "included_services").map(\.key),
                          characteristics: all(service.properties, "characteristics").map { characteristic in
                RemoteCharacteristic(key: characteristic.key, uuid: characteristic.uuid, properties: UInt8(truncatingIfNeeded: characteristic.properties["properties"]?.integer ?? 0),
                                     descriptors: all(characteristic.properties, "descriptors").map { RemoteDescriptor(key: $0.key, uuid: $0.uuid) })
            })
        }
    }

    private enum Kind { case characteristic([String: Argument]), descriptor }
    private func attribute(_ key: String, of device: String) throws -> (client: Int32, handle: Int32, kind: Kind) {
        guard let client, let handle = Int32(key), let services = discovered[device] else { throw GATTFailure(status: .stale) }
        for characteristic in services.flatMap({ $0["characteristics"]?.array.map(\.properties) ?? [] }) {
            if characteristic["instance_id"]?.integer == Int(handle) { return (client, handle, .characteristic(characteristic)) }
            if characteristic["descriptors"]?.array.contains(where: { $0.properties["instance_id"]?.integer == Int(handle) }) == true { return (client, handle, .descriptor) }
        }
        throw GATTFailure(status: .stale)
    }
    /// Asks for something of an attribute, which may take as long as the protocol allows, or as pairing needs.
    private func ask(_ callback: String, _ device: String, _ handle: Int32, _ name: String, _ arguments: [Argument], checkReply: Bool = false) async throws -> [Argument] {
        let result = try await request("\(callback):\(device):\(handle)", name, arguments, predicate: { $0.count >= 3 && $0[0].text == device && $0[2].integer == Int(handle) },
                                       timeout: .seconds(40), checkReply: checkReply)
        try check(result[1])
        return result
    }
    private func check(_ status: Argument) throws {
        let status = status.integer ?? -1
        guard status != 0 else { return }
        throw GATTFailure(code: UInt8(exactly: status))
    }

    func readAttribute(_ key: String, of device: String, offset: Int) async throws -> [UInt8] {
        let (client, handle, kind) = try attribute(key, of: device)
        var name = "Descriptor"
        if case .characteristic = kind { name = "Characteristic" }
        // Floss reads the whole value.
        let value = try await ask("On\(name)Read", device, handle, "Read\(name)", [.int32(client), .string(device), .int32(handle), .int32(0)]).last?.byteValues ?? []
        guard offset <= value.count else { throw GATTFailure(code: 0x07) }
        return Array(value[offset...])
    }
    func writeAttribute(_ key: String, of device: String, offset: Int, _ value: [UInt8], response: Bool) async throws {
        let (client, handle, kind) = try attribute(key, of: device)
        // Floss always writes from a value's start.
        guard offset == 0 else { throw GATTFailure(status: .unsupported) }
        guard case .characteristic = kind else { return try await writeDescriptor(client, device, handle, value) }
        let arguments: [Argument] = [.int32(client), .string(device), .int32(handle), .uint32(response ? 2 : 1), .int32(0), .bytes(value)]
        if response { _ = try await ask("OnCharacteristicWrite", device, handle, "WriteCharacteristic", arguments, checkReply: true); return }
        guard try await call("WriteCharacteristic", arguments).first?.integer == 0 else { throw ServiceError.unavailable }
    }
    private func writeDescriptor(_ client: Int32, _ device: String, _ handle: Int32, _ value: [UInt8]) async throws {
        _ = try await ask("OnDescriptorWrite", device, handle, "WriteDescriptor", [.int32(client), .string(device), .int32(handle), .int32(0), .bytes(value)])
    }

    func setNotifications(_ key: String, of device: String, _ enabled: Bool) async throws {
        let (client, handle, kind) = try attribute(key, of: device)
        guard case .characteristic(let properties) = kind else { throw GATTFailure(status: .stale) }
        guard let descriptor = properties["descriptors"]?.array.map(\.properties).first(where: { $0["uuid"].flatMap(flossUUID) == canonicalUUID("2902") })?["instance_id"]?.integer
        else { throw ServiceError.unavailable }
        func register(_ enabled: Bool) async throws { _ = try await call("RegisterForNotification", [.int32(client), .string(device), .int32(handle), .boolean(enabled)]) }
        try await register(enabled)
        let bits: UInt8 = !enabled ? 0 : (properties["properties"]?.integer ?? 0) & 0x10 != 0 ? 1 : 2
        do { try await writeDescriptor(client, device, Int32(clamping: descriptor), [bits, 0]) } catch {
            if enabled { try? await register(false) }
            throw error
        }
    }

    func signalStrength(of device: String) async throws -> Int32? {
        guard let client, connected.contains(device) else { throw ServiceError.unavailable }
        let result = try await request("OnReadRemoteRssi:\(device)", "ReadRemoteRssi", [.int32(client), .string(device)], predicate: { $0.count == 3 && $0[0].text == device }, timeout: .seconds(10))
        try check(result[2])
        return result[1].integer.map { Int32(clamping: $0) }
    }

    // MARK: This computer's attributes

    func publish(_ service: LocalService) async throws {
        let server = try await serverID()
        func attribute(_ attribute: LocalAttribute, _ more: [String: Argument] = [:]) throws -> Argument {
            .properties(["uuid": try flossUUIDArgument(attribute.uuid), "instance_id": .int32(0), "permissions": .int32(flossPermissions(attribute.permissions))].merging(more) { $1 })
        }
        func definition(_ service: LocalService, handle: Int32, _ characteristics: [Argument], _ included: [Argument]) throws -> Argument {
            .properties(["uuid": try flossUUIDArgument(service.uuid), "instance_id": .int32(handle), "service_type": .int32(service.primary ? 0 : 1),
                         "characteristics": flossArray("a{sv}", characteristics), "included_services": flossArray("a{sv}", included)])
        }
        let included = try service.included.map { identifier in
            guard let handle = gatt.services[identifier], let service = gatt.definitions[identifier] else { throw GATTFailure(status: .invalid) }
            return try definition(service, handle: handle, [], [])
        }
        let characteristics = try service.characteristics.map { characteristic in
            var descriptors = try characteristic.descriptors.map { try attribute($0) }
            if characteristic.properties & 0x30 != 0 { descriptors.append(.properties(["uuid": try flossUUIDArgument("2902"), "instance_id": .int32(0), "permissions": .int32(0x11)])) }
            return try attribute(characteristic.attribute, ["properties": .int32(Int32(characteristic.properties)), "key_size": .int32(16), "write_type": .uint32(2),
                                                            "descriptors": flossArray("a{sv}", descriptors)])
        }
        let result = try await request("OnServiceAdded", "AddService", [.int32(server), try definition(service, handle: 0, characteristics, included)], timeout: .seconds(10))
        guard result.count == 2, result[0].integer == 0, let handle = result[1].properties["instance_id"]?.integer.flatMap(Int32.init(exactly:)) else { throw ServiceError.unavailable }
        // The same attributes in the same order, with their handles.
        func handles(_ properties: [String: Argument], _ name: String) -> [(handle: Int32, properties: [String: Argument])] {
            properties[name]?.array.map(\.properties).compactMap { one in one["instance_id"]?.integer.flatMap(Int32.init(exactly:)).map { ($0, one) } } ?? []
        }
        let added = handles(result[1].properties, "characteristics")
        guard added.count == service.characteristics.count, zip(added, service.characteristics).allSatisfy({ handles($0.properties, "descriptors").count == $1.descriptors.count + ($1.properties & 0x30 != 0 ? 1 : 0) })
        else {
            _ = try? await call("RemoveService", [.int32(server), .int32(handle)])
            throw ServiceError.unavailable
        }
        (gatt.services[service.identifier], gatt.definitions[service.identifier]) = (handle, service)
        for (added, characteristic) in zip(added, service.characteristics) {
            let descriptors = handles(added.properties, "descriptors").map(\.handle)
            for (handle, attribute) in zip([added.handle] + descriptors, [characteristic.attribute] + characteristic.descriptors) {
                gatt.attributes[handle] = FlossGATT.Local(identifier: attribute.identifier, writable: attribute.writable)
                gatt.handles[attribute.identifier] = handle
            }
            if characteristic.properties & 0x30 != 0, let last = descriptors.last {
                gatt.configurations[last] = (characteristic.attribute.identifier, UInt16(characteristic.properties & 0x30) >> 4)
            }
        }
    }
    func unpublish(service: UInt64) async throws {
        guard let server, let handle = gatt.services[service], let definition = gatt.definitions[service] else { throw GATTFailure(status: .stale) }
        let result = try await request("OnServiceRemoved", "RemoveService", [.int32(server), .int32(handle)], predicate: { $0.count == 2 && $0[1].integer == Int(handle) }, timeout: .seconds(10))
        guard result[0].integer == 0 else { throw ServiceError.unavailable }
        (gatt.services[service], gatt.definitions[service]) = (nil, nil)
        for attribute in definition.attributes {
            if let handle = gatt.handles.removeValue(forKey: attribute.identifier) { gatt.attributes[handle] = nil }
            gatt.configurations = gatt.configurations.filter { $0.value.characteristic != attribute.identifier }
            for central in gatt.centrals.keys { gatt.centrals[central]?.subscriptions[attribute.identifier] = nil }
        }
    }
    func unpublishInstances() async {
        guard let server, !gatt.services.isEmpty else { return }
        _ = try? await call("ClearServices", [.int32(server)])
        (gatt.services, gatt.definitions, gatt.attributes, gatt.handles, gatt.configurations) = ([:], [:], [:], [:], [:])
        for central in gatt.centrals.keys { gatt.centrals[central]?.subscriptions = [:] }
    }

    /// Takes what a central asks of an attribute published here, or returns false for one that isn't.
    func instanceRequest(_ name: String, _ arguments: [Argument]) -> Bool {
        guard let central = arguments.first?.text, let request = arguments.dropFirst().first?.integer.flatMap(Int32.init(exactly:)) else { return false }
        switch name {
        case "OnCharacteristicReadRequest", "OnDescriptorReadRequest":
            guard arguments.count == 5, let offset = arguments[2].integer, let handle = arguments[4].integer.flatMap(Int32.init(exactly:)) else { return false }
            if let configuration = gatt.configurations[handle] {
                let bits = gatt.centrals[central]?.subscriptions[configuration.characteristic] ?? 0
                answer(central, request, offset) { _ in GATTAnswer(status: offset > 2 || offset < 0 ? 0x07 : 0, value: Array([UInt8(bits), 0].dropFirst(max(0, offset)))) }
            } else if let attribute = gatt.attributes[handle] {
                let limit = (gatt.centrals[central]?.mtu ?? 23) - 1
                answer(central, request, offset) { callbacks in
                    guard offset >= 0 else { return GATTAnswer(status: 0x07) }
                    let answer = await callbacks.read(central, attribute.identifier, offset, limit)
                    return GATTAnswer(status: answer.status, value: Array(answer.value.prefix(limit)))
                }
            } else { return false }
        case "OnCharacteristicWriteRequest", "OnDescriptorWriteRequest":
            guard arguments.count == 8, let offset = arguments[2].integer, let handle = arguments[6].integer.flatMap(Int32.init(exactly:)) else { return false }
            let value = arguments[7].byteValues, prepared = arguments[4].boolean == true, responds = arguments[5].boolean == true
            if let configuration = gatt.configurations[handle] {
                let status = configure(central, configuration, offset, value, prepared)
                answer(central, responds ? request : nil, offset) { _ in GATTAnswer(status: status) }
            } else if let attribute = gatt.attributes[handle] {
                var refusal: UInt8? = attribute.writable ? nil : 0x03
                if refusal == nil, prepared {
                    // Its offset and length are judged when it is written.
                    if gatt.centrals[central, default: .init()].parts.count < 128 { gatt.centrals[central]?.parts.append(PreparedPart(attribute: attribute.identifier, offset: offset, value: value)) } else { refusal = 0x09 }
                } else if refusal == nil, offset != 0 { refusal = 0x07 }
                let known = refusal
                answer(central, responds ? request : nil, offset) { callbacks in
                    if let known { return GATTAnswer(status: known) }
                    // The central compares what it is answered with the part that it sent.
                    if prepared { return GATTAnswer(status: 0, value: value) }
                    return GATTAnswer(status: await callbacks.write(central, [(attribute.identifier, value)], false))
                }
            } else { return false }
        case "OnExecuteWrite":
            guard arguments.count == 3, !gatt.services.isEmpty else { return false }
            let parts = arguments[2].boolean == true ? gatt.centrals[central]?.parts ?? [] : []
            gatt.centrals[central]?.parts = []
            answer(central, request, 0) { callbacks in
                switch joined(parts) {
                case .failure(let error): return GATTAnswer(status: error.code ?? 0x0E)
                case .success(let values): return GATTAnswer(status: values.isEmpty ? 0 : await callbacks.write(central, values, true))
                }
            }
        default: return false
        }
        return true
    }
    private func configure(_ central: String, _ configuration: (characteristic: UInt64, allowed: UInt16), _ offset: Int, _ value: [UInt8], _ prepared: Bool) -> UInt8 {
        if prepared { return 0x06 }
        if offset != 0 { return 0x07 }
        guard value.count == 2 else { return 0x0D }
        let bits = UInt16(value[0]) | UInt16(value[1]) << 8
        guard bits & ~configuration.allowed == 0 else { return 0xFD }
        let before = gatt.centrals[central, default: .init()].subscriptions.updateValue(bits, forKey: configuration.characteristic) ?? 0
        if before != bits { tell(.configuration(central, configuration.characteristic, bits)) }
        return 0
    }
    /// Answers a request, if there is one to answer, once those that the central made before are. Floss waits for its callbacks to return, so nothing here does.
    private func answer(_ central: String, _ request: Int32?, _ offset: Int, _ answer: @escaping @Sendable (GATTCallbacks) async -> GATTAnswer) {
        let callbacks = self.callbacks.gatt
        gatt.work.start(central) { [weak self] in
            let answer = await answer(callbacks)
            if let request { await self?.respond(central, request, offset, answer) }
        }
    }
    private func respond(_ central: String, _ request: Int32, _ offset: Int, _ answer: GATTAnswer) async {
        guard let server else { return }
        _ = try? await call("SendResponse", [.int32(server), .string(central), .int32(request), .uint32(flossStatus(answer.status)), .int32(Int32(clamping: offset)), .bytes(answer.status == 0 ? answer.value : [])])
    }

    func instanceCentral(_ central: String, connected: Bool) {
        if connected { gatt.centrals[central, default: .init()].mtu = 23 } else if gatt.centrals.removeValue(forKey: central) != nil { tell(.centralDisconnected(central)) }
    }
    func instanceMTU(_ central: String, _ mtu: Int) {
        guard mtu >= 23 else { return }
        gatt.centrals[central, default: .init()].mtu = mtu
        callbacks.event(.mtu(central, mtu))
    }

    func send(_ value: [UInt8], of characteristic: UInt64, to central: String, indicate: Bool) async throws {
        guard let server, let handle = gatt.handles[characteristic], gatt.centrals[central] != nil else { throw GATTFailure(status: .stale) }
        let result = try await request("OnNotificationSent:\(central)", "SendNotification", [.int32(server), .string(central), .int32(handle), .boolean(indicate), .bytes(value)],
                                       predicate: { $0.count == 2 && $0[0].text == central }, timeout: .seconds(indicate ? 32 : 5), refused: { $0.first?.boolean != true }, retires: false)
        try check(result[1])
    }

    // MARK: Channels

    private func adapterEndpoint(_ interface: String) throws -> Endpoint {
        guard let adapter else { throw ServiceError.unavailable }
        return Endpoint("org.chromium.bluetooth", DBusObjectPath(rawValue: "/org/chromium/bluetooth/hci\(adapter)/adapter")!, "org.chromium.bluetooth." + interface)
    }
    private func sockets(_ name: String, _ arguments: [Argument]) async throws -> [Argument] {
        let connection = try await bus(), manager = try adapterEndpoint("SocketManager")
        if gatt.sockets == nil {
            guard let number = try await manager.call(connection, "RegisterCallback", [.objectPath(Self.callbackPath)]).first?.integer else { throw ServiceError.unavailable }
            gatt.sockets = UInt32(clamping: number)
        }
        return try await manager.call(connection, name, [.uint32(gatt.sockets!)] + arguments)
    }
    /// The socket that a call made.
    private func socket(_ reply: [Argument]) throws -> UInt64 {
        guard let result = reply.first?.properties, result["status"]?.integer == 0, let socket = result["id"]?.integer, socket > 0 else { throw ServiceError.unavailable }
        return UInt64(socket)
    }
    private func wait<Value>(_ limit: Duration, for value: () -> Value?) async throws -> Value {
        let deadline = ContinuousClock.now + limit
        while true {
            if let value = value() { return value }
            guard ContinuousClock.now < deadline else { throw ServiceError.timedOut }
            try await Task.sleep(for: .milliseconds(15))
        }
    }

    func listen(encrypted: Bool) async throws -> UInt16 {
        let socket = try socket(try await sockets(encrypted ? "ListenUsingL2capLeChannel" : "ListenUsingInsecureL2capLeChannel", []))
        // Its number may have been told already.
        if gatt.listeners[socket] == nil { gatt.listeners[socket] = .some(nil) }
        do {
            let psm = try await wait(.seconds(12)) { gatt.listeners[socket] ?? 0 }
            guard psm != 0 else { throw ServiceError.unavailable }
            return psm
        } catch {
            gatt.listeners[socket] = nil
            _ = try? await sockets("Close", [.uint64(socket)])
            throw error
        }
    }
    func stopListening(_ psm: UInt16) async throws {
        guard let socket = gatt.listeners.first(where: { $0.value == psm })?.key else { throw ServiceError.invalid }
        gatt.listeners[socket] = nil
        guard try await sockets("Close", [.uint64(socket)]).first?.integer == 0 else { throw ServiceError.unavailable }
    }
    func openChannel(to device: String, _ psm: UInt16) async throws -> Int32 {
        let connection = try await bus()
        guard connected.contains(device) || gatt.centrals[device] != nil else { throw ServiceError.unavailable }
        gatt.openers += 1
        defer {
            gatt.openers -= 1
            if gatt.openers <= 0 {
                for outcome in gatt.outcomes.values { if let descriptor = outcome.descriptor { close(descriptor) } }
                (gatt.outcomes, gatt.openers) = ([:], 0)
            }
        }
        let peer = Argument.properties(["address": .string(device), "name": .string("")])
        // The secure kind pairs with a device that isn't paired, which only the device may ask for.
        let bonded = try await adapterEndpoint("Bluetooth").call(connection, "GetBondState", [peer]).first?.integer == 2
        let socket = try socket(try await sockets(bonded ? "CreateL2capLeChannel" : "CreateInsecureL2capLeChannel", [peer, .int32(Int32(psm))]))
        guard let descriptor = try await wait(.seconds(30), for: { gatt.outcomes.removeValue(forKey: socket) }).descriptor else { throw ServiceError.unavailable }
        return descriptor
    }
    func socketEvent(_ name: String, _ arguments: [Argument]) {
        switch name {
        case "OnIncomingSocketReady":
            // A socket listens, or its last wait for a channel is over: either way it is to accept again.
            guard arguments.count == 2, let properties = arguments.first?.properties, let id = properties["id"]?.integer.map(UInt64.init) else { return }
            guard arguments[1].integer == 0, let psm = properties["psm"].flatMap(flossValue)?.integer.flatMap(UInt16.init(exactly:)), psm > 0 else {
                // This may come before the reply that tells of the socket.
                if case .some(.some) = gatt.listeners[id] { return }
                gatt.listeners[id] = 0
                return
            }
            gatt.listeners[id] = psm
            // Not in the callback, which Floss waits for.
            Task { _ = try? await sockets("Accept", [.uint64(id), flossOption(nil)]) }
        case "OnIncomingSocketClosed":
            guard let id = arguments.first?.integer.map(UInt64.init), let listener = gatt.listeners[id] else { return }
            gatt.listeners[id] = listener == nil ? 0 : nil
        case "OnHandleIncomingConnection":
            guard let id = arguments.first?.integer.map(UInt64.init), let channel = channel(arguments.last) else { return }
            guard case .some(.some(let psm)) = gatt.listeners[id], psm != 0 else { close(channel.descriptor); return }
            tell(.channel(channel.device, psm, channel.descriptor))
        case "OnOutgoingConnectionResult":
            guard let id = arguments.first?.integer.map(UInt64.init) else { return }
            let descriptor = channel(arguments.last)?.descriptor
            if gatt.openers > 0 { gatt.outcomes[id] = FlossGATT.Outcome(descriptor: descriptor) } else if let descriptor { close(descriptor) }
        default: break
        }
    }
    /// A channel as a stream of bytes, whichever kind of socket Floss gives.
    private func channel(_ argument: Argument?) -> (device: String, descriptor: Int32)? {
        guard let socket = flossStream(argument) else { return nil }
        var kind: Int32 = 0, size = socklen_t(MemoryLayout<Int32>.size)
#if os(Linux)
        let stream = Int32(SOCK_STREAM.rawValue)
#else
        let stream = SOCK_STREAM
#endif
        guard getsockopt(socket.descriptor, SOL_SOCKET, SO_TYPE, &kind, &size) == 0 else { close(socket.descriptor); return nil }
        if kind == stream { return (socket.device, socket.descriptor) }
        guard let joined = try? packetStream(socket.descriptor, sending: max(23, Int(socket.outgoingMTU)), receiving: max(23, Int(socket.incomingMTU))) else { return nil }
        return (socket.device, joined)
    }
}

/// The strictest of each kind. Floss has none for an authorization, but the program is asked about every request.
private func flossPermissions(_ permissions: TKPGATTAttributePermissions) -> Int32 {
    func strictest(_ allowed: TKPGATTAttributePermissions, _ encrypted: TKPGATTAttributePermissions, _ authenticated: TKPGATTAttributePermissions) -> Int32 {
        permissions.contains(authenticated) ? 4 : permissions.contains(encrypted) ? 2 : permissions.contains(allowed) ? 1 : 0
    }
    return strictest(.read, .readEncrypted, .readAuthenticated) | strictest(.write, .writeEncrypted, .writeAuthenticated) << 4
}
/// Floss passes on only the errors that it has names for, and drops an answer with another.
private func flossStatus(_ status: UInt8) -> UInt32 {
    switch status {
    case 0x00...0x13, 0x7F...0x92, 0xFD...0xFF: UInt32(status)
    default: 0x0E
    }
}
#endif
