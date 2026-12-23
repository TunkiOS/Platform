#if DBus
import CTKP
import DBus
import Foundation

// GATT by attribute instances, and LE channels, with BlueZ. A device's
// attributes are known by their objects' paths. This computer's services are
// objects that this program offers, apart from those of `publish(_:)` by UUID.

struct BlueZGATT {
    /// The attributes that were told of each device, with their interfaces.
    struct Known { var path: DBusObjectPath; var interfaces: [String: String] }
    var known: [String: Known] = [:]
    /// Characteristics that notifications were asked of, and their devices.
    var notifying: [DBusObjectPath: String] = [:]

    /// A read's value is also announced as a notification's is.
    struct Reading { var active = 0; var held: [[UInt8]] = []; var last: (value: [UInt8], until: ContinuousClock.Instant)? }
    var readings: [DBusObjectPath: Reading] = [:]

    /// Services that BlueZ registers at once, as only those can include each other.
    struct Application { var root: DBusObjectPath; var adapter: DBusObjectPath; var services: [LocalService]; var paths: [DBusObjectPath] = [] }
    var applications: [Application] = []
    var nextApplication = 0
    var characteristics: [UInt64: DBusObjectPath] = [:]
    /// The central that turned a characteristic's notifications on.
    var subscribers: [UInt64: String] = [:]
    var centrals: [DBusObjectPath: String] = [:]
    var mtus: [String: Int] = [:]
    var listeners: [UInt16: ClassicListener] = [:]
}

extension BlueZTransport: GATTTransport {
    private func tell(_ event: GATTEvent) { callbacks.gatt.event(event) }

    func resetInstances() {
        for central in gatt.centrals.values { tell(.centralDisconnected(central)) }
        gatt = BlueZGATT()
        tell(.reset)
    }

    func instanceSignal(_ message: DBusMessage, _ connection: DBusConnection) async {
        let arguments = message.arguments
        switch message.member?.rawValue {
        case "PropertiesChanged":
            guard let path = message.path, arguments.count >= 2 else { return }
            if arguments[0].text == Self.characteristicInterface, let value = arguments[1].properties["Value"]?.byteValues { announced(value, at: path) }
            if arguments[0].text == Self.deviceInterface, arguments[1].properties["Connected"]?.boolean == false { left(path) }
        case "InterfacesAdded":
            guard arguments.count >= 2, let path = arguments[0].path, isAttribute(arguments[1].properties.keys.map { $0 }) else { return }
            for (device, known) in gatt.known where path.rawValue.hasPrefix(known.path.rawValue + "/") && known.interfaces[path.rawValue] == nil { changed(device) }
        case "InterfacesRemoved":
            guard arguments.count >= 2, let path = arguments[0].path else { return }
            let interfaces = arguments[1].array.compactMap(\.text)
            if interfaces.contains(Self.deviceInterface) { left(path) }
            guard isAttribute(interfaces), let (device, known) = gatt.known.first(where: { $0.value.interfaces[path.rawValue] != nil }) else { return }
            // They also go with the connection, which is told by itself.
            let connected = (try? await endpoint(known.path, Self.deviceInterface).properties(connection))?["Connected"]?.boolean
            if connected == true { changed(device) } else { forget(device) }
        default: return
        }
    }
    private func isAttribute(_ interfaces: [String]) -> Bool {
        interfaces.contains(Self.serviceInterface) || interfaces.contains(Self.characteristicInterface) || interfaces.contains(Self.descriptorInterface)
    }
    private func forget(_ device: String) {
        gatt.known[device] = nil
        for (path, owner) in gatt.notifying where owner == device { gatt.notifying[path] = nil; gatt.readings[path] = nil }
    }
    private func changed(_ device: String) {
        guard gatt.known[device] != nil else { return }
        forget(device)
        tell(.invalidated(device))
    }
    private func left(_ path: DBusObjectPath) {
        if let (device, _) = gatt.known.first(where: { $0.value.path == path }) { forget(device) }
        guard let central = gatt.centrals.removeValue(forKey: path) else { return }
        gatt.mtus[central] = nil
        gatt.subscribers = gatt.subscribers.filter { $0.value != central }
        tell(.centralDisconnected(central))
    }

    // MARK: A device's attributes

    func database(of device: String) async throws -> [RemoteService] {
        let connection = try await bus(), (path, objects) = try await resolved(device, connection)
        // The paths have the handles in them, all of one length.
        let attributes = objects.filter { $0.key.rawValue.hasPrefix(path.rawValue + "/") }.sorted { $0.key.rawValue < $1.key.rawValue }
        var interfaces: [String: String] = [:]
        func within(_ parent: String, _ interface: String) -> [(key: String, properties: [String: Argument])] {
            attributes.compactMap { path, all in
                guard path.rawValue.hasPrefix(parent + "/"), let properties = all[interface] else { return nil }
                interfaces[path.rawValue] = interface
                return (path.rawValue, properties)
            }
        }
        func uuid(_ properties: [String: Argument]) -> String { canonicalUUID(properties["UUID"]?.text ?? "") }
        let services = within(path.rawValue, Self.serviceInterface).map { service in
            RemoteService(key: service.key, uuid: uuid(service.properties), primary: service.properties["Primary"]?.boolean ?? true,
                          included: service.properties["Includes"]?.array.compactMap { $0.path?.rawValue } ?? [],
                          characteristics: within(service.key, Self.characteristicInterface).map { characteristic in
                RemoteCharacteristic(key: characteristic.key, uuid: uuid(characteristic.properties), properties: propertyBits(characteristic.properties["Flags"]?.array.compactMap(\.text) ?? []),
                                     descriptors: within(characteristic.key, Self.descriptorInterface).map { RemoteDescriptor(key: $0.key, uuid: uuid($0.properties)) })
            })
        }
        gatt.known[device] = BlueZGATT.Known(path: path, interfaces: interfaces)
        return services
    }

    private func attribute(_ key: String, of device: String) throws -> (path: DBusObjectPath, endpoint: Endpoint) {
        guard let interface = gatt.known[device]?.interfaces[key], let path = DBusObjectPath(rawValue: key) else { throw GATTFailure(status: .stale) }
        return (path, endpoint(path, interface))
    }
    /// Calls one of an attribute's methods, which may take as long as the protocol allows, or as pairing needs.
    private func call(_ attribute: Endpoint, _ method: String, _ arguments: [Argument] = []) async throws -> [Argument] {
        let connection = try await bus()
        do { return try await attribute.call(connection, method, arguments, timeout: .seconds(40)) } catch let error as DBusError {
            throw GATTFailure(code: attStatus(error, writing: method == "WriteValue"))
        }
    }

    func readAttribute(_ key: String, of device: String, offset: Int) async throws -> [UInt8] {
        let (path, endpoint) = try attribute(key, of: device)
        gatt.readings[path, default: .init()].active += 1
        let reply: Result<[UInt8], any Error>
        do { reply = .success(try await call(endpoint, "ReadValue", [.properties(offset == 0 ? [:] : ["offset": .uint16(UInt16(offset))])]).first?.byteValues ?? []) } catch { reply = .failure(error) }
        if var reading = gatt.readings[path] {
            reading.active -= 1
            // The announcement comes before the reply or, as signals are read separately, soon after.
            if case .success(let value) = reply {
                if let index = reading.held.firstIndex(of: value) { reading.held.remove(at: index) } else { reading.last = (value, .now + .milliseconds(200)) }
            }
            let held = reading.active == 0 ? reading.held : []
            if reading.active == 0 { reading.held = [] }
            gatt.readings[path] = reading
            for value in held { notified(value, at: path) }
        }
        return try reply.get()
    }
    private func announced(_ value: [UInt8], at path: DBusObjectPath) {
        guard gatt.notifying[path] != nil else { return }
        if let reading = gatt.readings[path] {
            if reading.active > 0 { gatt.readings[path]?.held.append(value); return }
            gatt.readings[path] = nil
            if let last = reading.last, last.value == value, ContinuousClock.now < last.until { return }
        }
        notified(value, at: path)
    }
    private func notified(_ value: [UInt8], at path: DBusObjectPath) {
        if let device = gatt.notifying[path] { tell(.value(device, path.rawValue, value)) }
    }

    func writeAttribute(_ key: String, of device: String, offset: Int, _ value: [UInt8], response: Bool) async throws {
        let (_, endpoint) = try attribute(key, of: device)
        var options: [String: Argument] = [:]
        if gatt.known[device]?.interfaces[key] == Self.characteristicInterface { options["type"] = .string(response ? "request" : "command") }
        if offset > 0 { options["offset"] = .uint16(UInt16(offset)) }
        _ = try await call(endpoint, "WriteValue", [.bytes(value), .properties(options)])
    }

    func setNotifications(_ key: String, of device: String, _ enabled: Bool) async throws {
        let (path, endpoint) = try attribute(key, of: device)
        guard enabled != (gatt.notifying[path] != nil) else { return }
        // Before the call, since the first notification may come with its reply.
        if enabled { gatt.notifying[path] = device }
        do { _ = try await call(endpoint, enabled ? "StartNotify" : "StopNotify") } catch {
            if enabled { gatt.notifying[path] = nil }
            throw error
        }
        if !enabled { gatt.notifying[path] = nil }
    }

    /// BlueZ has a reading only while a scan sees the device.
    func signalStrength(of device: String) async throws -> Int32? {
        let connection = try await bus(), objects = try await self.objects(connection), path = try self.device(device, objects)
        let properties = objects[path]?[Self.deviceInterface]
        guard properties?["Connected"]?.boolean == true else { throw ServiceError.unavailable }
        return properties?["RSSI"]?.integer.map { Int32(clamping: $0) }
    }

    // MARK: This computer's attributes

    func publish(_ service: LocalService) async throws {
        // What it includes has to be registered with it, and so again.
        let including = gatt.applications.indices.filter { index in gatt.applications[index].services.contains { service.included.contains($0.identifier) } }
        let old = including.map { gatt.applications[$0] }
        for application in old { await unregister(application) }
        do { try await register(old.flatMap(\.services) + [service]) } catch {
            for application in old { try? await register(application.services) }
            throw error
        }
    }
    func unpublish(service: UInt64) async throws {
        guard let application = gatt.applications.first(where: { $0.services.contains { $0.identifier == service } }) else { throw GATTFailure(status: .stale) }
        await unregister(application)
        let rest = application.services.filter { $0.identifier != service }
        if !rest.isEmpty { try await register(rest) }
    }
    func unpublishInstances() async { for application in gatt.applications { await unregister(application) } }

    private func register(_ services: [LocalService]) async throws {
        let connection = try await bus(), adapter = try adapter(await objects(connection), requiring: Self.managerInterface)
        let root = DBusObjectPath(rawValue: "/org/tunki/pal/server\(gatt.nextApplication)")!
        gatt.nextApplication += 1
        var application = BlueZGATT.Application(root: root, adapter: adapter, services: services)
        let paths = Dictionary(uniqueKeysWithValues: services.enumerated().map { ($1.identifier, DBusObjectPath(rawValue: "\(root.rawValue)/service\($0)")!) })
        var managed: Objects = [:]
        func offer(_ path: DBusObjectPath, _ interface: String, _ properties: [String: Argument], _ methods: [DBusInterfaceImplementation.Method] = []) async {
            managed[path] = [interface: properties]
            application.paths.append(path)
            await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: interface)!, methods: methods, properties: dbusProperties(properties))]), at: path)
        }
        for service in services {
            let path = paths[service.identifier]!
            var properties: [String: Argument] = ["UUID": .string(service.uuid), "Primary": .boolean(service.primary)]
            let included = service.included.compactMap { paths[$0] }.map(Argument.objectPath)
            if !included.isEmpty { properties["Includes"] = .array(.init(type: .objectPath, included)!) }
            await offer(path, Self.serviceInterface, properties)
            for (index, characteristic) in service.characteristics.enumerated() {
                let attribute = characteristic.attribute, characteristicPath = DBusObjectPath(rawValue: "\(path.rawValue)/char\(index)")!
                var properties: [String: Argument] = ["UUID": .string(attribute.uuid), "Service": .objectPath(path),
                                                      "Flags": .strings(propertyFlags(characteristic.properties, attribute.permissions))]
                var methods = access(attribute.identifier)
                if characteristic.properties & 0x30 != 0 {
                    properties["NotifyAcquired"] = .boolean(false)
                    methods += notifying(attribute.identifier, bits: characteristic.properties & 0x10 != 0 ? 1 : 2)
                }
                gatt.characteristics[attribute.identifier] = characteristicPath
                await offer(characteristicPath, Self.characteristicInterface, properties, methods)
                for (index, descriptor) in characteristic.descriptors.enumerated() {
                    await offer(DBusObjectPath(rawValue: "\(characteristicPath.rawValue)/desc\(index)")!, Self.descriptorInterface,
                                ["UUID": .string(descriptor.uuid), "Characteristic": .objectPath(characteristicPath), "Flags": .strings(accessFlags(descriptor.permissions))],
                                access(descriptor.identifier))
                }
            }
        }
        let list = managedObjects(managed)
        application.paths.append(root)
        await connection.export(DBusExportedObject([.init(name: DBusInterface(rawValue: "org.freedesktop.DBus.ObjectManager")!, methods: [method("GetManagedObjects", "", "a{oa{sa{sv}}}") { _ in [list] }])]), at: root)
        gatt.applications.append(application)
        do { _ = try await endpoint(adapter, Self.managerInterface).call(connection, "RegisterApplication", [.objectPath(root), .properties([:])], timeout: .seconds(10)) } catch {
            await unregister(application)
            throw error
        }
    }
    private func unregister(_ application: BlueZGATT.Application) async {
        gatt.applications.removeAll { $0.root == application.root }
        for attribute in application.services.flatMap(\.attributes) {
            gatt.characteristics[attribute.identifier] = nil
            unsubscribe(attribute.identifier)
        }
        guard let connection else { return }
        _ = try? await endpoint(application.adapter, Self.managerInterface).call(connection, "UnregisterApplication", [.objectPath(application.root)])
        for path in application.paths { await connection.unexport(at: path) }
    }

    /// The methods by which BlueZ passes a central's reads and writes on.
    private func access(_ identifier: UInt64) -> [DBusInterfaceImplementation.Method] {
        let callbacks = self.callbacks.gatt, owner = self.owner
        return [
            method("ReadValue", "a{sv}", "ay") { [weak self] call in
                let options = call.arguments.first?.properties ?? [:]
                guard call.sender == owner, let central = await self?.central(options) else { throw ServiceError.unavailable }
                let answer = await callbacks.read(central.address, identifier, options["offset"]?.integer ?? 0, central.mtu - 1)
                if let error = dbusError(answer.status) { throw error }
                return [.bytes(answer.value)]
            },
            method("WriteValue", "aya{sv}", "") { [weak self] call in
                let options = call.arguments.dropFirst().first?.properties ?? [:]
                guard call.sender == owner, let central = await self?.central(options), let value = call.arguments.first?.byteValues else { throw ServiceError.unavailable }
                // Only asks whether parts of a value may be sent. The program is asked once it is whole.
                if options["prepare-authorize"]?.boolean == true { return [] }
                // The part before the offset would be needed for the whole value, and BlueZ doesn't have it.
                guard (options["offset"]?.integer ?? 0) == 0 else { throw dbusError(0x07)! }
                if let error = dbusError(await callbacks.write(central.address, [(identifier, value)], options["type"]?.text == "reliable")) { throw error }
                return []
            }
        ]
    }

    /// BlueZ says that notifications are wanted when the first central wants them, and that they aren't when the last
    /// one doesn't. It names the first central only as it asks for a socket to read them from, which can be refused: it
    /// then watches the value, as without a socket.
    private func notifying(_ identifier: UInt64, bits: UInt16) -> [DBusInterfaceImplementation.Method] {
        let owner = self.owner
        func when(_ name: String, _ input: String = "", _ output: String = "", _ body: @escaping @Sendable (isolated BlueZTransport, [String: Argument]) async throws -> Void) -> DBusInterfaceImplementation.Method {
            method(name, input, output) { [weak self] call in
                guard call.sender == owner, let self else { throw ServiceError.unavailable }
                try await body(self, call.arguments.first?.properties ?? [:])
                return []
            }
        }
        return [
            when("AcquireNotify", "a{sv}", "hq") { transport, options in
                if let central = await transport.central(options) { transport.subscribe(identifier, central.address, bits) }
                throw dbusError(0x06)!
            },
            when("StartNotify") { transport, _ in
                if transport.gatt.subscribers[identifier] == nil, let central = await transport.onlyCentral() { transport.subscribe(identifier, central, bits) }
            },
            when("StopNotify") { transport, _ in transport.unsubscribe(identifier) },
            when("Confirm") { _, _ in }
        ]
    }
    private func subscribe(_ identifier: UInt64, _ central: String, _ bits: UInt16) {
        guard gatt.subscribers[identifier] == nil else { return }
        gatt.subscribers[identifier] = central
        tell(.configuration(central, identifier, bits))
    }
    private func unsubscribe(_ identifier: UInt64) {
        if let central = gatt.subscribers.removeValue(forKey: identifier) { tell(.configuration(central, identifier, 0)) }
    }

    /// The central that a call is for, and the longest packet it takes.
    private func central(_ options: [String: Argument]) async -> (address: String, mtu: Int)? {
        guard let path = options["device"]?.path, let connection else { return nil }
        if gatt.centrals[path] == nil {
            guard let address = (try? await endpoint(path, Self.deviceInterface).properties(connection))?["Address"]?.text else { return nil }
            gatt.centrals[path] = address
        }
        guard let address = gatt.centrals[path] else { return nil }
        if let mtu = options["mtu"]?.integer, mtu >= 23, gatt.mtus[address] != mtu {
            gatt.mtus[address] = mtu
            callbacks.event(.mtu(address, mtu))
        }
        return (address, gatt.mtus[address] ?? 23)
    }
    /// The connected device, if there is just one.
    private func onlyCentral() async -> String? {
        guard let connection, let objects = try? await objects(connection) else { return nil }
        let connected = objects.filter { $0.value[Self.deviceInterface]?["Connected"]?.boolean == true }
        guard connected.count == 1, let path = connected.keys.first, let address = connected[path]?[Self.deviceInterface]?["Address"]?.text else { return nil }
        gatt.centrals[path] = address
        return address
    }

    /// BlueZ sends a value to all that want it, of whom only one is known here. It doesn't tell when it was sent.
    func send(_ value: [UInt8], of characteristic: UInt64, to central: String, indicate: Bool) async throws {
        guard let connection, let path = gatt.characteristics[characteristic], gatt.subscribers[characteristic] == central else { throw GATTFailure(status: .stale) }
        try await connection.emitPropertiesChanged(at: path, interface: DBusInterface(rawValue: Self.characteristicInterface)!, changed: ["Value": .bytes(value)])
    }

    // MARK: Channels

    func listen(encrypted: Bool) async throws -> UInt16 {
        _ = try await bus()
        let callbacks = self.callbacks.gatt
        let listener = try BluetoothSocket.listenLow(encrypted: encrypted) { callbacks.event(.channel($0, $1, $2)) }
        gatt.listeners[listener.number] = listener
        return listener.number
    }
    func stopListening(_ psm: UInt16) async throws {
        guard gatt.listeners.removeValue(forKey: psm) != nil else { throw ServiceError.invalid }
    }
    func openChannel(to device: String, _ psm: UInt16) async throws -> Int32 {
        let connection = try await bus(), objects = try await self.objects(connection), path = try self.device(device, objects)
        guard let properties = objects[path]?[Self.deviceInterface], properties["Connected"]?.boolean == true else { throw ServiceError.unavailable }
        return try await BluetoothSocket.openLow(device: device, properties["AddressType"]?.text == "random" ? .random : .public, number: psm)
    }
}

// MARK: BlueZ's words

private let propertyNames: [(UInt8, String)] = [(0x01, "broadcast"), (0x02, "read"), (0x04, "write-without-response"), (0x08, "write"), (0x10, "notify"),
                                                (0x20, "indicate"), (0x40, "authenticated-signed-writes"), (0x80, "extended-properties")]
private func propertyBits(_ flags: [String]) -> UInt8 { propertyNames.reduce(0) { $0 | (flags.contains($1.1) ? $1.0 : 0) } }

/// The strictest flag of each direction, as each allows what it names.
private func accessFlags(_ permissions: TKPGATTAttributePermissions) -> [String] {
    var flags: [String] = []
    for (allowed, encrypted, authenticated, name) in [(TKPGATTAttributePermissions.read, TKPGATTAttributePermissions.readEncrypted, TKPGATTAttributePermissions.readAuthenticated, "read"),
                                                      (.write, .writeEncrypted, .writeAuthenticated, "write")] {
        if permissions.contains(authenticated) { flags.append("encrypt-authenticated-" + name) }
        else if permissions.contains(encrypted) { flags.append("encrypt-" + name) }
        else if permissions.contains(allowed) { flags.append(name) }
    }
    if permissions.contains(.authorized) { flags.append("authorize") }
    return flags
}
private func propertyFlags(_ properties: UInt8, _ permissions: TKPGATTAttributePermissions) -> [String] {
    var flags = propertyNames.filter { $0.0 != 0x80 && properties & $0.0 != 0 }.map(\.1)
    for flag in accessFlags(permissions) where flag.hasPrefix("encrypt") {
        if flag.hasSuffix("read") { flags = flags.map { $0 == "read" ? flag : $0 } }
        if flag.hasSuffix("write"), properties & 0x0C != 0 { flags = flags.filter { $0 != "write" } + [flag] }
    }
    return flags + (permissions.contains(.authorized) ? ["authorize"] : [])
}

private func dbusError(_ status: UInt8) -> DBusError? {
    let name = switch status {
    case 0x00: ""
    case 0x02, 0x03: "NotPermitted"
    case 0x05, 0x08, 0x0C, 0x0F: "NotAuthorized"
    case 0x06: "NotSupported"
    case 0x07: "InvalidOffset"
    case 0x0D: "InvalidValueLength"
    default: "Failed"
    }
    guard !name.isEmpty else { return nil }
    // An application's own errors are passed on by their numbers.
    return DBusError(name: DBusError.Name(rawValue: "org.bluez.Error." + name)!, message: (0x80...0x9F).contains(status) ? String(format: "0x%02x", status) : name)
}
/// The peer's error in one of BlueZ's, if it has one.
private func attStatus(_ error: DBusError, writing: Bool) -> UInt8? {
    switch error.name.rawValue {
    case "org.bluez.Error.NotPermitted": writing ? 0x03 : 0x02
    case "org.bluez.Error.NotAuthorized": 0x08
    case "org.bluez.Error.NotSupported": 0x06
    case "org.bluez.Error.InvalidOffset": 0x07
    case "org.bluez.Error.InvalidValueLength": 0x0D
    case "org.bluez.Error.Failed": error.message.range(of: "0x").flatMap { UInt8(error.message[$0.upperBound...].prefix(2), radix: 16) }
    default: nil
    }
}
#endif
