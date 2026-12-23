#if DBus
import CTKP
import DBus
import Foundation

actor BlueZTransport: BLETransport {
    static let name = "org.bluez"
    private static let adapterInterface = "org.bluez.Adapter1"
    static let deviceInterface = "org.bluez.Device1"
    static let serviceInterface = "org.bluez.GattService1"
    static let characteristicInterface = "org.bluez.GattCharacteristic1"
    static let descriptorInterface = "org.bluez.GattDescriptor1"
    static let managerInterface = "org.bluez.GattManager1"
    private static let advertiserInterface = "org.bluez.LEAdvertisingManager1"
    private static let root = DBusObjectPath(rawValue: "/org/tunki/pal/gatt")!
    private static let advertisement = DBusObjectPath(rawValue: "/org/tunki/pal/advertisement")!
    let callbacks: BLECallbacks
    private(set) var connection: DBusConnection?
    private var connecting = false
    private var listener: Task<Void, Never>?
    private(set) var owner: DBusBusName?
    private var scanning = false
    private var duplicates = false
    private var filters: Set<String> = []
    private var seen: Set<String> = []
    private var connected: Set<String> = []
    private var notificationPaths: [DBusObjectPath: (String, String)] = [:]
    private var published: [String: DBusObjectPath] = [:]
    private var publishedPaths: [DBusObjectPath] = []
    private var advertised = false
    private var publishedAdapter: DBusObjectPath?
    private var advertisingAdapter: DBusObjectPath?
    /// What the attribute instances and LE channels need.
    var gatt = BlueZGATT()
    typealias Objects = [DBusObjectPath: [String: [String: Argument]]]
    init(callbacks: BLECallbacks) { self.callbacks = callbacks }

    func endpoint(_ path: DBusObjectPath, _ interface: String) -> Endpoint { Endpoint(Self.name, path, interface) }
    func bus() async throws -> DBusConnection {
        while connecting { try await Task.sleep(for: .milliseconds(15)) }
        try Task.checkCancellation()
        connecting = true
        defer { connecting = false }
        if let connection, await connection.isConnected,
           let owner = try? await connection.getNameOwner(DBusBusName(rawValue: Self.name)!), owner == self.owner { return connection }
        await reset()
        try Task.checkCancellation()
        let new = try await DBusConnection.connect(to: .system)
        do {
            let owner = try await new.getNameOwner(DBusBusName(rawValue: Self.name)!)
            let stream = try await new.signals(matching: .signal(sender: owner))
            self.owner = owner
            self.connection = new
            listener = Task { [weak self] in for await message in stream { await self?.signal(message) } }
            return new
        } catch { await new.close(); throw error }
    }
    private func reset() async {
        listener?.cancel(); listener = nil
        if let connection { await connection.close() }
        connection = nil; owner = nil
        for device in connected { callbacks.event(.disconnected(device)) }
        resetInstances()
        scanning = false; connected.removeAll(); notificationPaths.removeAll()
        published.removeAll(); publishedPaths.removeAll(); advertised = false
        publishedAdapter = nil; advertisingAdapter = nil
    }
    func objects(_ connection: DBusConnection) async throws -> Objects {
        let reply = try await endpoint(DBusObjectPath(rawValue: "/")!, "org.freedesktop.DBus.ObjectManager").call(connection, "GetManagedObjects")
        guard case .dictionary(let entries)? = reply.first else { throw ServiceError.unavailable }
        var result: Objects = [:]
        for entry in entries {
            guard let path = entry.key.path else { continue }
            result[path] = entry.value.properties.mapValues(\.properties)
        }
        return result
    }
    func adapter(_ objects: Objects, requiring extra: String? = nil) throws -> DBusObjectPath {
        guard let result = objects.keys.sorted(by: { $0.rawValue < $1.rawValue }).first(where: {
            objects[$0]?[Self.adapterInterface] != nil && (extra == nil || objects[$0]?[extra!] != nil)
        }) else { throw ServiceError.unavailable }
        return result
    }
    func device(_ identifier: String, _ objects: Objects) throws -> DBusObjectPath {
        let matches = objects.filter { _, interfaces in interfaces[Self.deviceInterface]?["Address"]?.text?.caseInsensitiveCompare(identifier) == .orderedSame }
        guard matches.count == 1, let path = matches.keys.first else { throw ServiceError.invalid }
        return path
    }
    private func characteristic(_ identifier: String, _ device: String, _ objects: Objects) throws -> (DBusObjectPath, [String: Argument]) {
        let path = try self.device(device, objects)
        let matches = objects.compactMap { object, interfaces -> (DBusObjectPath, [String: Argument])? in
            guard object.rawValue.hasPrefix(path.rawValue + "/"), let props = interfaces[Self.characteristicInterface],
                  props["UUID"]?.text.map(canonicalUUID) == canonicalUUID(identifier) else { return nil }
            return (object, props)
        }
        guard matches.count == 1, let result = matches.first else { throw ServiceError.invalid }
        return result
    }
    func state() async -> TKPBluetoothState {
        do {
            let connection = try await bus(), objects = try await self.objects(connection), adapter = try self.adapter(objects)
            return objects[adapter]?[Self.adapterInterface]?["Powered"]?.boolean == true ? .poweredOn : .poweredOff
        } catch let error as DBusError where error.name == .accessDenied { return .unauthorized }
        catch { return .unsupported }
    }
    func startScan(_ services: [String], _ duplicates: Bool) async throws {
        let connection = try await bus(), objects = try await self.objects(connection), adapter = try self.adapter(objects)
        if scanning { await stopScan() }
        var filter: [String: Argument] = ["Transport": .string("le"), "DuplicateData": .boolean(duplicates)]
        if !services.isEmpty { filter["UUIDs"] = .strings(services) }
        _ = try await endpoint(adapter, Self.adapterInterface).call(connection, "SetDiscoveryFilter", [.properties(filter)])
        self.duplicates = duplicates; filters = Set(services); seen.removeAll(); scanning = true
        do { _ = try await endpoint(adapter, Self.adapterInterface).call(connection, "StartDiscovery") }
        catch { scanning = false; throw error }
    }
    func stopScan() async {
        scanning = false; seen.removeAll()
        guard let connection, let objects = try? await self.objects(connection), let path = try? adapter(objects) else { return }
        _ = try? await endpoint(path, Self.adapterInterface).call(connection, "StopDiscovery")
    }
    private func signal(_ message: DBusMessage) async {
        guard let connection, message.sender == owner else { return }
        let member = message.member?.rawValue
        guard member == "PropertiesChanged" || member == "InterfacesAdded" || member == "InterfacesRemoved" else { return }
        await instanceSignal(message, connection)
        if let path = message.path, let (device, uuid) = notificationPaths[path], member == "PropertiesChanged",
           message.arguments.first?.text == Self.characteristicInterface, let value = message.arguments.dropFirst().first?.properties["Value"] {
            callbacks.event(.notification(device, uuid, value.byteValues))
        }
        guard let objects = try? await self.objects(connection) else { return }
        for identifier in connected {
            let path = try? device(identifier, objects)
            if path.flatMap({ objects[$0]?[Self.deviceInterface]?["Connected"]?.boolean }) != true {
                connected.remove(identifier); callbacks.event(.disconnected(identifier))
            }
        }
        guard scanning else { return }
        let path = member == "InterfacesAdded" ? message.arguments.first?.path : message.path
        guard let path, let props = objects[path]?[Self.deviceInterface], let address = props["Address"]?.text,
              let rssi = props["RSSI"]?.integer else { return }
        let services = props["UUIDs"]?.array.compactMap(\.text).map(canonicalUUID) ?? []
        guard filters.isEmpty || !filters.isDisjoint(with: services), duplicates || seen.insert(address).inserted else { return }
        callbacks.event(.advertisement(BLEAdvertisement(device: address, name: props["Name"]?.text, rssi: Int32(clamping: rssi), data: advertisementData(props), services: services)))
    }
    func connect(_ identifier: String) async throws {
        let connection = try await bus(), objects = try await self.objects(connection), path = try device(identifier, objects)
        if objects[path]?[Self.deviceInterface]?["Connected"]?.boolean != true {
            _ = try await endpoint(path, Self.deviceInterface).call(connection, "Connect", timeout: .seconds(20))
        }
        connected.insert(identifier)
    }
    func disconnect(_ identifier: String) async {
        guard let connection, let objects = try? await self.objects(connection), let path = try? device(identifier, objects) else { return }
        _ = try? await endpoint(path, Self.deviceInterface).call(connection, "Disconnect")
    }
    func maximumWriteLength(_ identifier: String) async -> Int {
        guard let connection = try? await bus(), let objects = try? await self.objects(connection), let path = try? device(identifier, objects),
              objects[path]?[Self.deviceInterface]?["Connected"]?.boolean == true else { return 0 }
        let mtu = objects.filter { $0.key.rawValue.hasPrefix(path.rawValue + "/") }.values.compactMap { $0[Self.characteristicInterface]?["MTU"]?.integer }.min()
            ?? gatt.mtus[identifier] ?? 23
        return max(0, mtu - 3)
    }
    func resolved(_ identifier: String, _ connection: DBusConnection) async throws -> (DBusObjectPath, Objects) {
        let deadline = ContinuousClock.now + .seconds(15)
        while ContinuousClock.now < deadline {
            try Task.checkCancellation()
            let objects = try await self.objects(connection), path = try device(identifier, objects)
            guard objects[path]?[Self.deviceInterface]?["Connected"]?.boolean == true else { throw ServiceError.unavailable }
            if objects[path]?[Self.deviceInterface]?["ServicesResolved"]?.boolean == true { return (path, objects) }
            try await Task.sleep(for: .milliseconds(100))
        }
        throw ServiceError.timedOut
    }
    func services(_ identifier: String) async throws -> [String] {
        let connection = try await bus(), (path, objects) = try await resolved(identifier, connection)
        return objects.compactMap { key, interfaces in key.rawValue.hasPrefix(path.rawValue + "/") ? interfaces[Self.serviceInterface]?["UUID"]?.text.map(canonicalUUID) : nil }.sorted()
    }
    func characteristics(_ identifier: String, _ service: String) async throws -> [BLECharacteristic] {
        let connection = try await bus(), (path, objects) = try await resolved(identifier, connection)
        let matches = objects.filter { $0.key.rawValue.hasPrefix(path.rawValue + "/") && $0.value[Self.serviceInterface]?["UUID"]?.text.map(canonicalUUID) == service }
        guard matches.count == 1, let servicePath = matches.keys.first else { throw ServiceError.invalid }
        return objects.compactMap { key, interfaces in
            guard key.rawValue.hasPrefix(servicePath.rawValue + "/"), let props = interfaces[Self.characteristicInterface], let uuid = props["UUID"]?.text else { return nil }
            return BLECharacteristic(uuid: canonicalUUID(uuid), properties: gattProperties(props["Flags"]?.array.compactMap(\.text) ?? []))
        }.sorted { $0.uuid < $1.uuid }
    }
    func read(_ device: String, _ uuid: String) async throws -> [UInt8] {
        let connection = try await bus(), (path, _) = try await characteristic(uuid, device, objects(connection))
        let result = try await endpoint(path, Self.characteristicInterface).call(connection, "ReadValue", [.properties([:])])
        guard let value = result.first else { throw ServiceError.unavailable }; return value.byteValues
    }
    func write(_ device: String, _ uuid: String, _ data: [UInt8], _ response: Bool) async throws {
        let connection = try await bus(), (path, _) = try await characteristic(uuid, device, objects(connection))
        _ = try await endpoint(path, Self.characteristicInterface).call(connection, "WriteValue", [.bytes(data), .properties(["type": .string(response ? "request" : "command")])])
    }
    func notifications(_ device: String, _ uuid: String, _ enabled: Bool) async throws {
        let connection = try await bus(), (path, _) = try await characteristic(uuid, device, objects(connection))
        _ = try await endpoint(path, Self.characteristicInterface).call(connection, enabled ? "StartNotify" : "StopNotify")
        notificationPaths[path] = enabled ? (device, uuid) : nil
    }
    func publish(_ services: [BLEService]) async throws {
        let uuids = services.flatMap { $0.characteristics.map(\.uuid) }
        guard Set(uuids).count == uuids.count else { throw ServiceError.invalid }
        await unpublish()
        let connection = try await bus(), objects = try await self.objects(connection), adapter = try self.adapter(objects, requiring: Self.managerInterface)
        var managed: [DBusObjectPath: [String: [String: Argument]]] = [:]
        var characteristics: [String: DBusObjectPath] = [:]
        let callbacks = self.callbacks
        let owner = self.owner
        for (index, service) in services.enumerated() {
            let path = DBusObjectPath(rawValue: "\(Self.root.rawValue)/service\(index)")!
            let properties: [String: Argument] = ["UUID": .string(service.uuid), "Primary": .boolean(service.primary)]
            managed[path] = [Self.serviceInterface: properties]
            await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: Self.serviceInterface)!, properties: dbusProperties(properties))]), at: path)
            for (index, characteristic) in service.characteristics.enumerated() {
                guard characteristics[characteristic.uuid] == nil else { throw ServiceError.invalid }
                let characteristicPath = DBusObjectPath(rawValue: "\(path.rawValue)/char\(index)")!
                let properties: [String: Argument] = ["UUID": .string(characteristic.uuid), "Service": .objectPath(path), "Flags": .strings(gattFlags(characteristic.properties))]
                managed[characteristicPath] = [Self.characteristicInterface: properties]
                characteristics[characteristic.uuid] = characteristicPath
                let methods: [DBusInterfaceImplementation.Method] = [
                    method("ReadValue", "a{sv}", "ay") { [weak self] call in
                        guard call.sender == owner else { throw ServiceError.unavailable }
                        let options = call.arguments.first?.properties ?? [:]
                        guard let device = options["device"]?.path, let address = await self?.remoteAddress(device),
                              let bytes = await callbacks.read(address, characteristic.uuid) else { throw ServiceError.unavailable }
                        let offset = options["offset"]?.integer ?? 0
                        guard offset >= 0, offset <= bytes.count else { throw ServiceError.invalid }
                        return [.bytes(Array(bytes.dropFirst(offset)))]
                    },
                    method("WriteValue", "aya{sv}", "") { [weak self] call in
                        guard call.sender == owner else { throw ServiceError.unavailable }
                        let options = call.arguments.dropFirst().first?.properties ?? [:]
                        guard (options["offset"]?.integer ?? 0) == 0, options["prepare-authorize"]?.boolean != true,
                              let device = options["device"]?.path, let address = await self?.remoteAddress(device), let value = call.arguments.first,
                              await callbacks.write(address, characteristic.uuid, value.byteValues) else { throw ServiceError.unavailable }
                        return []
                    },
                    // BlueZ does not pass a peer identity in these callbacks.
                    method("StartNotify", "", "") { call in guard call.sender == owner else { throw ServiceError.unavailable }; return [] },
                    method("StopNotify", "", "") { call in guard call.sender == owner else { throw ServiceError.unavailable }; return [] },
                    method("Confirm", "", "") { call in guard call.sender == owner else { throw ServiceError.unavailable }; return [] }
                ]
                await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: Self.characteristicInterface)!, methods: methods, properties: dbusProperties(properties))]), at: characteristicPath)
            }
        }
        let result = managedObjects(managed)
        await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: "org.freedesktop.DBus.ObjectManager")!, methods: [method("GetManagedObjects", "", "a{oa{sa{sv}}}") { _ in [result] }])]), at: Self.root)
        publishedPaths = Array(managed.keys) + [Self.root]
        do {
            _ = try await endpoint(adapter, Self.managerInterface).call(connection, "RegisterApplication", [.objectPath(Self.root), .properties([:])])
            published = characteristics; publishedAdapter = adapter
        } catch { await unpublish(); throw error }
    }
    private func remoteAddress(_ path: DBusObjectPath) async -> String? {
        guard let connection else { return nil }
        return (try? await endpoint(path, Self.deviceInterface).properties(connection))?["Address"]?.text
    }
    func unpublish() async {
        guard let connection else { return }
        if let adapter = publishedAdapter { _ = try? await endpoint(adapter, Self.managerInterface).call(connection, "UnregisterApplication", [.objectPath(Self.root)]) }
        for path in publishedPaths { await connection.unexport(at: path) }
        publishedPaths.removeAll(); published.removeAll(); publishedAdapter = nil
    }
    func advertise(_ name: String?, _ services: [String]) async throws {
        await stopAdvertising()
        let connection = try await bus(), objects = try await self.objects(connection), adapter = try self.adapter(objects, requiring: Self.advertiserInterface)
        var properties: [String: Argument] = ["Type": .string("peripheral"), "ServiceUUIDs": .strings(services)]
        if let name { properties["LocalName"] = .string(name) }
        await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: "org.bluez.LEAdvertisement1")!, methods: [method("Release", "", "") { _ in [] }], properties: dbusProperties(properties))]), at: Self.advertisement)
        do { _ = try await endpoint(adapter, Self.advertiserInterface).call(connection, "RegisterAdvertisement", [.objectPath(Self.advertisement), .properties([:])]) }
        catch { await connection.unexport(at: Self.advertisement); throw error }
        advertised = true; advertisingAdapter = adapter
    }
    func stopAdvertising() async {
        guard let connection else { return }
        if advertised, let adapter = advertisingAdapter { _ = try? await endpoint(adapter, Self.advertiserInterface).call(connection, "UnregisterAdvertisement", [.objectPath(Self.advertisement)]) }
        await connection.unexport(at: Self.advertisement); advertised = false; advertisingAdapter = nil
    }
    func notify(_ uuid: String, _ value: [UInt8]) async throws {
        guard let connection, let path = published[uuid] else { throw ServiceError.invalid }
        try await connection.emitPropertiesChanged(at: path, interface: DBusInterface(rawValue: Self.characteristicInterface)!, changed: ["Value": .bytes(value)])
    }
    // Closing the unique connection also releases BlueZ discovery sessions,
    // applications and advertisements. This avoids waiting on a stalled daemon
    // during PAL shutdown.
    func shutdown() async { await reset() }
}

func method(_ name: String, _ input: String, _ output: String = "", _ handler: @escaping @Sendable (DBusMethodCall) async throws -> [Argument]) -> DBusInterfaceImplementation.Method {
    .init(name: DBusMember(rawValue: name)!, inputSignature: DBusSignature(rawValue: input)!, outputSignature: DBusSignature(rawValue: output)!, handler: handler)
}
func dbusProperties(_ properties: [String: Argument]) -> [DBusInterfaceImplementation.Property] {
    properties.map { key, value in .init(name: key, type: value.type, get: { value }) }
}
func managedObjects(_ objects: BlueZTransport.Objects) -> Argument {
    let interfaceType = DBusSignature(rawValue: "a{sa{sv}}")!.first!
    let propertyType = DBusSignature(rawValue: "a{sv}")!.first!
    return .dictionary(.init(keyType: .objectPath, valueType: interfaceType, objects.map { path, interfaces in
        let value = Argument.dictionary(.init(keyType: .string, valueType: propertyType, interfaces.map { interface, props in .init(key: .string(interface), value: .properties(props)) })!)
        return .init(key: .objectPath(path), value: value)
    })!)
}
func gattFlags(_ properties: UInt8) -> [String] {
    let all: [(UInt8, String)] = [(2, "read"), (4, "write-without-response"), (8, "write"), (16, "notify"), (32, "indicate")]
    return all.filter { properties & $0.0 != 0 }.map(\.1)
}
func gattProperties(_ flags: [String]) -> UInt8 {
    let all: [(UInt8, String)] = [(2, "read"), (4, "write-without-response"), (8, "write"), (16, "notify"), (32, "indicate")]
    return all.reduce(0) { $0 | (flags.contains($1.1) ? $1.0 : 0) }
}
private func advertisementData(_ props: [String: Argument]) -> [UInt8] {
    var bytes: [UInt8] = []
    func append(_ type: UInt8, _ data: [UInt8]) { if data.count <= 254 { bytes += [UInt8(data.count + 1), type] + data } }
    if let name = props["Name"]?.text { append(0x09, Array(name.utf8)) }
    if let power = props["TxPower"]?.integer { append(0x0a, [UInt8(bitPattern: Int8(clamping: power))]) }
    func encodedUUID(_ string: String) -> (UInt8, UInt8, [UInt8])? {
        let normalized = canonicalUUID(string)
        if normalized.hasSuffix("-0000-1000-8000-00805f9b34fb"), let value = UInt32(normalized.prefix(8), radix: 16) {
            if value <= UInt16.max { return (0x03, 0x16, [UInt8(truncatingIfNeeded: value), UInt8(truncatingIfNeeded: value >> 8)]) }
            return (0x05, 0x20, (0..<4).map { UInt8(truncatingIfNeeded: value >> ($0 * 8)) })
        }
        guard let uuid = UUID(uuidString: normalized) else { return nil }
        var raw = uuid.uuid
        return (0x07, 0x21, withUnsafeBytes(of: &raw) { Array($0.reversed()) })
    }
    let uuids = props["UUIDs"]?.array.compactMap(\.text) ?? []
    for type: UInt8 in [0x03, 0x05, 0x07] {
        let values = uuids.compactMap(encodedUUID).filter { $0.0 == type }.flatMap { $0.2 }
        if !values.isEmpty { append(type, values) }
    }
    if case .dictionary(let entries)? = props["ManufacturerData"]?.unwrapped {
        for entry in entries { if let id = entry.key.integer, id >= 0, id <= 65535 { append(0xff, [UInt8(truncatingIfNeeded: id), UInt8(id >> 8)] + entry.value.byteValues) } }
    }
    if case .dictionary(let entries)? = props["ServiceData"]?.unwrapped {
        for entry in entries { if let uuid = entry.key.text.flatMap(encodedUUID) { append(uuid.1, uuid.2 + entry.value.byteValues) } }
    }
    return bytes
}
#endif
