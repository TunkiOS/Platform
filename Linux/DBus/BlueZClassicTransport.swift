#if DBus
import CTKP
import DBus
import Foundation

/// Classic Bluetooth with BlueZ. It has a connection to the bus of its own, so that its discovery filter and pairing agent are apart from Low Energy's.
actor BlueZClassicTransport: ClassicTransport {
    private static let name = "org.bluez"
    private static let adapterInterface = "org.bluez.Adapter1"
    private static let deviceInterface = "org.bluez.Device1"
    private static let agentInterface = "org.bluez.Agent1"
    private static let manager = DBusObjectPath(rawValue: "/org/bluez")!
    private static let agent = DBusObjectPath(rawValue: "/org/tunki/pal/agent")!
    typealias Properties = [String: Argument]

    private let callbacks: ClassicCallbacks
    private var connection: DBusConnection?
    private var owner: DBusBusName?
    private var connecting = false
    private var listener: Task<Void, Never>?
    /// The adapters' and devices' properties, kept up to date by BlueZ's signals.
    private var adapters: [DBusObjectPath: Properties] = [:]
    private var devices: [DBusObjectPath: Properties] = [:]
    private var inquiring = false
    private var hasAgent = false
    private var records: [UInt64: DBusObjectPath] = [:]
    private var nextRecord: UInt64 = 1
    private struct Listened: Hashable { var kind: ClassicProtocol; var number: UInt16 }
    private var listeners: [Listened: ClassicListener] = [:]
    /// Channels that keep connections to devices BlueZ has no profile for.
    private var held: [String: Int32] = [:]

    init(callbacks: ClassicCallbacks) { self.callbacks = callbacks }

    // MARK: The bus

    private func endpoint(_ path: DBusObjectPath, _ interface: String) -> Endpoint { Endpoint(Self.name, path, interface) }

    private func bus() async throws -> DBusConnection {
        while connecting { try await Task.sleep(for: .milliseconds(15)) }
        try Task.checkCancellation()
        connecting = true
        defer { connecting = false }
        let service = DBusBusName(rawValue: Self.name)!
        if let connection, await connection.isConnected, let owner = try? await connection.getNameOwner(service), owner == self.owner { return connection }
        await reset()
        let new = try await DBusConnection.connect(to: .system)
        do {
            let owner = try await new.getNameOwner(service)
            // The signals first: a change while the objects are read is only told by one.
            let signals = try await new.signals(matching: .signal(sender: owner))
            let reply = try await endpoint(DBusObjectPath(rawValue: "/")!, "org.freedesktop.DBus.ObjectManager").call(new, "GetManagedObjects")
            guard case .dictionary(let entries)? = reply.first else { throw ServiceError.unavailable }
            for entry in entries { if let path = entry.key.path { add(path, entry.value.properties) } }
            (self.owner, connection) = (owner, new)
            listener = Task { [weak self] in for await message in signals { await self?.receive(message) } }
        } catch { await new.close(); throw error }
        callbacks.event(.controller)
        return new
    }

    private func reset() async {
        let wasConnected = connection != nil
        listener?.cancel(); listener = nil
        if let connection { await connection.close() }
        connection = nil; owner = nil
        adapters.removeAll(); devices.removeAll(); records.removeAll()
        hasAgent = false
        for descriptor in held.values { close(descriptor) }
        held.removeAll()
        if inquiring { inquiring = false; callbacks.event(.inquiryFinished) }
        if wasConnected { callbacks.event(.controller) }
    }

    func watch() async { _ = try? await bus() }
    func shutdown() async { listeners.removeAll(); inquiring = false; await reset() }

    private func add(_ path: DBusObjectPath, _ interfaces: Properties) {
        if let properties = interfaces[Self.adapterInterface]?.properties { adapters[path] = properties }
        if let properties = interfaces[Self.deviceInterface]?.properties { devices[path] = properties }
    }

    private func receive(_ message: DBusMessage) {
        guard message.sender == owner else { return }
        let arguments = message.arguments
        switch message.member?.rawValue {
        case "InterfacesAdded":
            guard let path = arguments.first?.path, let interfaces = arguments.dropFirst().first?.properties else { return }
            add(path, interfaces)
            if interfaces[Self.adapterInterface] != nil { callbacks.event(.controller) }
            if interfaces[Self.deviceInterface] != nil { changed(path, found: true, other: true) }
        case "InterfacesRemoved":
            guard let path = arguments.first?.path, let interfaces = arguments.dropFirst().first?.array.compactMap(\.text) else { return }
            if interfaces.contains(Self.adapterInterface), adapters.removeValue(forKey: path) != nil { callbacks.event(.controller) }
            if interfaces.contains(Self.deviceInterface), let device = devices.removeValue(forKey: path).flatMap({ described($0) }) {
                release(device.address)
                callbacks.event(.removed(device.address))
            }
        case "PropertiesChanged":
            guard let path = message.path, let interface = arguments.first?.text, arguments.count == 3 else { return }
            let values = arguments[1].properties, invalidated = arguments[2].array.compactMap(\.text)
            func merge(_ properties: inout Properties) {
                properties.merge(values) { $1 }
                for name in invalidated { properties[name] = nil }
            }
            if interface == Self.adapterInterface, var properties = adapters[path] {
                let wasDiscovering = properties["Discovering"]?.boolean == true
                merge(&properties); adapters[path] = properties
                callbacks.event(.controller)
                if inquiring, wasDiscovering, properties["Discovering"]?.boolean == false { inquiring = false; callbacks.event(.inquiryFinished) }
            } else if interface == Self.deviceInterface, var properties = devices[path] {
                merge(&properties); devices[path] = properties
                if values["Connected"]?.boolean == false, let address = properties["Address"]?.text { release(address) }
                // What an advertisement or an inquiry's answer brings isn't a change of the device.
                let names = Set(values.keys).union(invalidated).subtracting(["RSSI", "TxPower", "ManufacturerData", "ServiceData", "AdvertisingFlags"])
                changed(path, found: values["RSSI"] != nil, other: !names.isEmpty)
            }
        default: break
        }
    }

    private func changed(_ path: DBusObjectPath, found: Bool, other: Bool) {
        guard let device = devices[path].flatMap({ described($0) }) else { return }
        if other { callbacks.event(.changed(device)) }
        if found, inquiring, device.rssi != nil { callbacks.event(.found(device)) }
    }

    // MARK: The controller

    private func adapter() throws -> (DBusObjectPath, Properties) {
        guard let first = adapters.min(by: { $0.key.rawValue < $1.key.rawValue }) else { throw ServiceError.unavailable }
        return (first.key, first.value)
    }
    private func set(_ name: String, _ value: Argument) async throws {
        let connection = try await bus(), endpoint = endpoint(try adapter().0, Self.adapterInterface)
        try await connection.setProperty(destination: endpoint.destination, path: endpoint.path, interface: endpoint.interface, name: name, value: value)
    }

    func controller() async throws -> ClassicControllerInfo {
        _ = try await bus()
        let properties = try adapter().1
        return ClassicControllerInfo(address: properties["Address"]?.text ?? "", name: properties["Alias"]?.text ?? properties["Name"]?.text ?? "",
                                     deviceClass: UInt32(clamping: properties["Class"]?.integer ?? 0), powered: properties["Powered"]?.boolean == true,
                                     discoverable: properties["Discoverable"]?.boolean == true)
    }
    func setPowered(_ powered: Bool) async throws { try await set("Powered", .boolean(powered)) }
    func setName(_ name: String) async throws { try await set("Alias", .string(name)) }
    func setDiscoverable(_ discoverable: Bool) async throws { try await set("Discoverable", .boolean(discoverable)) }

    // MARK: Devices

    /// A device's description, or nil for one that is Low Energy only: those have no class.
    private func described(_ properties: Properties) -> ClassicDeviceInfo? {
        guard let address = properties["Address"]?.text, let deviceClass = properties["Class"]?.integer else { return nil }
        return ClassicDeviceInfo(address: address, name: properties["Name"]?.text, deviceClass: UInt32(clamping: deviceClass),
                                 rssi: properties["RSSI"]?.integer.map { Int32(clamping: $0) }, paired: properties["Paired"]?.boolean == true,
                                 connected: properties["Connected"]?.boolean == true,
                                 services: properties["UUIDs"]?.array.compactMap(\.text).map(canonicalUUID) ?? [])
    }
    private func path(_ device: String) throws -> DBusObjectPath {
        let root = try adapter().0.rawValue + "/"
        guard let path = devices.first(where: { path, properties in
            path.rawValue.hasPrefix(root) && properties["Address"]?.text?.caseInsensitiveCompare(device) == .orderedSame
        })?.key else { throw ServiceError.invalid }
        return path
    }

    func devices() async throws -> [ClassicDeviceInfo] {
        _ = try await bus()
        let root = try adapter().0.rawValue + "/"
        return devices.filter { $0.key.rawValue.hasPrefix(root) }.sorted { $0.key.rawValue < $1.key.rawValue }.compactMap { described($0.value) }
    }

    func startInquiry() async throws {
        let connection = try await bus(), endpoint = endpoint(try adapter().0, Self.adapterInterface)
        guard !inquiring else { return }
        _ = try await endpoint.call(connection, "SetDiscoveryFilter", [.properties(["Transport": .string("bredr")])])
        inquiring = true
        do { _ = try await endpoint.call(connection, "StartDiscovery") } catch { inquiring = false; throw error }
    }
    func stopInquiry() async {
        guard inquiring else { return }
        inquiring = false
        guard let connection, let path = try? adapter().0 else { return }
        _ = try? await endpoint(path, Self.adapterInterface).call(connection, "StopDiscovery")
    }

    func connect(_ device: String) async throws {
        let connection = try await bus()
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        let path = try? path(device)
        if let path, devices[path]?["Connected"]?.boolean == true { return }
        if let path, (try? await endpoint(path, Self.deviceInterface).call(connection, "Connect", timeout: .seconds(30))) != nil { return }
        // BlueZ connects only to profiles that it has. Any channel makes a connection, and every device has service discovery.
        let channel = try await BluetoothSocket.open(.l2cap, device: device, number: 1, encrypted: false)
        release(device)
        held[device.uppercased()] = channel.descriptor
    }
    private func release(_ device: String) { if let descriptor = held.removeValue(forKey: device.uppercased()) { close(descriptor) } }

    func disconnect(_ device: String) async throws {
        let connection = try await bus()
        release(device)
        _ = try await endpoint(try path(device), Self.deviceInterface).call(connection, "Disconnect")
    }

    // MARK: Pairing

    func pair(_ device: String) async throws {
        let connection = try await bus(), path = try path(device)
        if devices[path]?["Paired"]?.boolean == true { return }
        try await registerAgent(connection)
        defer { callbacks.withdraw(device) }
        // As long as a device waits for its user, and then some.
        _ = try await endpoint(path, Self.deviceInterface).call(connection, "Pair", timeout: .seconds(90))
    }
    func cancelPairing(_ device: String) async throws {
        let connection = try await bus()
        _ = try await endpoint(try path(device), Self.deviceInterface).call(connection, "CancelPairing")
    }
    func unpair(_ device: String) async throws {
        let connection = try await bus(), path = try path(device)
        release(device)
        _ = try await endpoint(try adapter().0, Self.adapterInterface).call(connection, "RemoveDevice", [.objectPath(path)])
    }

    private func address(_ argument: Argument?) -> String? { argument?.path.flatMap { devices[$0]?["Address"]?.text } }

    /// Registers what BlueZ asks about the pairings that this connection begins. It isn't made the system's agent, which has the ones that devices begin.
    private func registerAgent(_ connection: DBusConnection) async throws {
        guard !hasAgent else { return }
        let owner = self.owner, callbacks = self.callbacks
        let ask: @Sendable (DBusMethodCall, TKPBluetoothPairingKind, UInt32) async throws -> ClassicPairingAnswer = { [weak self] call, kind, passkey in
            guard call.sender == owner, let device = await self?.address(call.arguments.first),
                  let answer = await callbacks.ask(device, kind, passkey) else { throw Self.rejected }
            return answer
        }
        let show: @Sendable (DBusMethodCall, TKPBluetoothPairingKind, UInt32, String?) async throws -> Void = { [weak self] call, kind, passkey, pin in
            guard call.sender == owner, let device = await self?.address(call.arguments.first) else { throw Self.rejected }
            callbacks.show(device, kind, passkey, pin)
        }
        @Sendable func number(_ call: DBusMethodCall, _ index: Int) -> UInt32 { UInt32(clamping: call.arguments.count > index ? call.arguments[index].integer ?? 0 : 0) }
        let methods: [DBusInterfaceImplementation.Method] = [
            method("RequestPinCode", "o", "s") { call in
                guard let pin = try await ask(call, .PIN, 0).pin, (1...16).contains(pin.utf8.count) else { throw Self.rejected }
                return [.string(pin)]
            },
            method("RequestPasskey", "o", "u") { call in
                let passkey = try await ask(call, .passkey, 0).passkey
                guard passkey <= 999_999 else { throw Self.rejected }
                return [.uint32(passkey)]
            },
            method("RequestConfirmation", "ou") { call in _ = try await ask(call, .confirm, number(call, 1)); return [] },
            method("RequestAuthorization", "o") { call in _ = try await ask(call, .authorize, 0); return [] },
            method("AuthorizeService", "os") { call in _ = try await ask(call, .authorize, 0); return [] },
            method("DisplayPinCode", "os") { call in try await show(call, .displayPIN, 0, call.arguments.last?.text); return [] },
            method("DisplayPasskey", "ouq") { call in
                // Again for each digit that is typed.
                if number(call, 2) == 0 { try await show(call, .displayPasskey, number(call, 1), nil) }
                return []
            },
            method("Cancel", "") { call in if call.sender == owner { callbacks.withdraw(nil) }; return [] },
            method("Release", "") { _ in [] }
        ]
        await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: Self.agentInterface)!, methods: methods)]), at: Self.agent)
        _ = try await endpoint(Self.manager, "org.bluez.AgentManager1").call(connection, "RegisterAgent", [.objectPath(Self.agent), .string("KeyboardDisplay")])
        hasAgent = true
    }
    private static var rejected: DBusError { DBusError(name: .init(rawValue: "org.bluez.Error.Rejected")!, message: "The pairing was refused") }

    // MARK: Service records

    func records(of service: String?, on device: String) async throws -> [[UInt8]] { try await BluetoothSocket.records(of: service, on: device) }

    func publish(_ record: [UInt8]) async throws -> UInt64 {
        guard let record = SDPRecord(record) else { throw ServiceError.invalid }
        let connection = try await bus(), number = nextRecord
        nextRecord += 1
        let path = DBusObjectPath(rawValue: "/org/tunki/pal/record\(number)")!
        await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: "org.bluez.Profile1")!, methods: [method("Release", "") { _ in [] }])]), at: path)
        // With an identifier that BlueZ doesn't know, it adds nothing of its own, and listens for nothing.
        let options: Properties = ["ServiceRecord": .string(record.xml), "Role": .string("server")]
        do {
            _ = try await endpoint(Self.manager, "org.bluez.ProfileManager1").call(connection, "RegisterProfile", [.objectPath(path), .string(UUID().uuidString.lowercased()), .properties(options)])
        } catch { await connection.unexport(at: path); throw error }
        records[number] = path
        return number
    }
    func unpublish(_ record: UInt64) async throws {
        guard let connection, let path = records.removeValue(forKey: record) else { throw ServiceError.invalid }
        defer { Task { await connection.unexport(at: path) } }
        _ = try await endpoint(Self.manager, "org.bluez.ProfileManager1").call(connection, "UnregisterProfile", [.objectPath(path)])
    }

    // MARK: Channels

    func open(_ kind: ClassicProtocol, _ device: String, _ number: UInt16, _ service: String?, _ encrypted: Bool) async throws -> ClassicStream {
        var number = number
        if number == 0, kind == .rfcomm, let service {
            guard let channel = try await records(of: service, on: device).lazy.compactMap({ SDPRecord($0)?.rfcommChannel }).first else { throw ServiceError.unavailable }
            number = UInt16(channel)
        }
        return try await BluetoothSocket.open(kind, device: device, number: number, encrypted: encrypted)
    }
    func listen(_ kind: ClassicProtocol, _ number: UInt16, _ encrypted: Bool) async throws -> UInt16 {
        let callbacks = self.callbacks
        let listener = try BluetoothSocket.listen(kind, number: number, encrypted: encrypted) { callbacks.event(.accepted($0)) }
        listeners[Listened(kind: kind, number: listener.number)] = listener
        return listener.number
    }
    func stopListening(_ kind: ClassicProtocol, _ number: UInt16) async throws {
        guard listeners.removeValue(forKey: Listened(kind: kind, number: number)) != nil else { throw ServiceError.invalid }
    }
}
#endif
