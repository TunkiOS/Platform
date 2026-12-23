#if DBus
import CTKP
import DBus
import Foundation

/// Classic Bluetooth with ChromeOS's Floss. It has a connection to the bus of its own, and Floss tells its callbacks of what happens.
actor FlossClassicTransport: ClassicTransport {
    private static let service = "org.chromium.bluetooth"
    private static let manager = Endpoint("org.chromium.bluetooth.Manager", DBusObjectPath(rawValue: "/org/chromium/bluetooth/Manager")!, "org.chromium.bluetooth.Manager")
    private static let callbackPath = DBusObjectPath(rawValue: "/org/tunki/pal/flossclassic")!

    private let callbacks: ClassicCallbacks
    private var connection: DBusConnection?
    private var connecting = false
    private var listener: Task<Void, Never>?
    private var owner: DBusBusName?
    private var index: Int32 = 0
    /// What the socket manager knows this connection's callbacks by.
    private var socketCallback: UInt32 = 0

    private var inquiring = false
    /// The devices that an inquiry found and Floss still knows.
    private var found: Set<String> = []
    /// The devices that this connection pairs, and whether that succeeded once it is over.
    private var pairing: [String: Bool?] = [:]
    private var failedConnections: Set<String> = []
    private struct Search { var device: String; var service: String; var headers: [[String: Argument]]? }
    private var search: Search?
    private struct Creation { var service: String; var channel: Int; var handle: Int32? }
    private var creation: Creation?
    /// The published records' handles.
    private var records: [UInt64: Int32] = [:]
    private var nextRecord: UInt64 = 1

    private struct Listener { var number: UInt16? }
    /// The sockets that Floss listens with, whose numbers it tells later.
    private var listeners: [UInt64: Listener] = [:]
    private struct Outcome { var stream: ClassicStream? }
    /// How attempts to open channels ended, by their sockets, as long as anything waits for one.
    private var outcomes: [UInt64: Outcome] = [:]
    private var openers = 0
    private var ended: Set<UInt64> = []

    init(callbacks: ClassicCallbacks) { self.callbacks = callbacks }

    // MARK: The bus

    private func endpoint(_ interface: String) -> Endpoint {
        Endpoint(Self.service, DBusObjectPath(rawValue: "/org/chromium/bluetooth/hci\(index)/adapter")!, "\(Self.service).\(interface)")
    }
    private static func adapter(_ connection: DBusConnection) async throws -> (index: Int32, enabled: Bool) {
        guard let number = try await manager.call(connection, "GetDefaultAdapter").first?.integer, let index = Int32(exactly: number), index >= 0 else { throw ServiceError.unavailable }
        return (index, try await manager.call(connection, "GetAdapterEnabled", [.int32(index)]).first?.boolean == true)
    }

    private func bus() async throws -> DBusConnection {
        while connecting { try await Task.sleep(for: .milliseconds(15)) }
        try Task.checkCancellation()
        connecting = true
        defer { connecting = false }
        let service = DBusBusName(rawValue: Self.service)!
        if let connection, await connection.isConnected, let owner = try? await connection.getNameOwner(service), owner == self.owner,
           let adapter = try? await Self.adapter(connection), adapter.enabled, adapter.index == index { return connection }
        await reset()
        let new = try await DBusConnection.connect(to: .system)
        do {
            let adapter = try await Self.adapter(new)
            guard adapter.enabled else { throw ServiceError.unavailable }
            index = adapter.index
            let owner = try await new.getNameOwner(service)
            self.owner = owner
            let (told, continuation) = AsyncStream.makeStream(of: Told.self)
            await export(new, owner, continuation)
            listener = Task { [weak self] in for await told in told { await self?.receive(told.name, told.arguments) } }
            let path = [Argument.objectPath(Self.callbackPath)]
            _ = try await endpoint("Bluetooth").call(new, "RegisterCallback", path)
            _ = try await endpoint("Bluetooth").call(new, "RegisterConnectionCallback", path)
            guard let number = try await endpoint("SocketManager").call(new, "RegisterCallback", path).first?.integer else { throw ServiceError.unavailable }
            socketCallback = UInt32(clamping: number)
            connection = new
        } catch { await new.close(); throw error }
        callbacks.event(.controller)
        return new
    }

    /// Closing the connection also ends what Floss does for it, except for its records.
    private func reset() async {
        let old = connection
        connection = nil; owner = nil
        listener?.cancel(); listener = nil
        if let old { await old.close() }
        found.removeAll(); failedConnections.removeAll()
        records.removeAll(); listeners.removeAll(); ended.removeAll()
        for device in pairing.keys { pairing[device] = .some(false) }
        search?.headers = []
        if inquiring { inquiring = false; callbacks.event(.inquiryFinished) }
        if old != nil { callbacks.event(.controller) }
    }

    func watch() async { _ = try? await bus() }
    func shutdown() async {
        inquiring = false
        if let connection {
            let adapter = endpoint("Bluetooth")
            for handle in records.values { _ = try? await adapter.call(connection, "RemoveSdpRecord", [.int32(handle)], timeout: .milliseconds(500)) }
        }
        await reset()
    }

    /// Calls a method of the adapter.
    private func call(_ name: String, _ arguments: [Argument] = []) async throws -> [Argument] {
        let connection = try await bus()
        return try await endpoint("Bluetooth").call(connection, name, arguments)
    }
    /// Calls a method that tells whether it did what was asked.
    private func perform(_ name: String, _ arguments: [Argument] = []) async throws {
        guard try await call(name, arguments).first?.boolean == true else { throw ServiceError.unavailable }
    }
    /// Waits for something that a callback brings.
    private func wait<Value>(_ limit: Duration, for value: () -> Value?) async throws -> Value {
        let deadline = ContinuousClock.now + limit
        while true {
            if let value = value() { return value }
            guard ContinuousClock.now < deadline else { throw ServiceError.timedOut }
            try await Task.sleep(for: .milliseconds(15))
        }
    }

    private struct Told: Sendable { var name: String; var arguments: [Argument] }

    /// Floss waits for the answer to a callback, and describing a device asks it more, so what it tells is only queued.
    private func export(_ connection: DBusConnection, _ owner: DBusBusName, _ queue: AsyncStream<Told>.Continuation) async {
        let specs: [(String, [(String, String)])] = [
            ("BluetoothCallback", [("OnAdapterPropertyChanged", "u"), ("OnDevicePropertiesChanged", "a{sv}au"), ("OnAddressChanged", "s"), ("OnNameChanged", "s"),
                                   ("OnDiscoverableChanged", "b"), ("OnDeviceFound", "a{sv}"), ("OnDeviceCleared", "a{sv}"), ("OnDeviceKeyMissing", "a{sv}"),
                                   ("OnDiscoveringChanged", "b"), ("OnSspRequest", "a{sv}uuu"), ("OnPinRequest", "a{sv}ub"), ("OnPinDisplay", "a{sv}s"),
                                   ("OnBondStateChanged", "usu"), ("OnSdpSearchComplete", "a{sv}ayaa{sv}"), ("OnSdpRecordCreated", "a{sv}i")]),
            ("BluetoothConnectionCallback", [("OnDeviceConnected", "a{sv}"), ("OnDeviceDisconnected", "a{sv}"), ("OnDeviceConnectionFailed", "a{sv}u")]),
            ("SocketManagerCallback", [("OnIncomingSocketReady", "a{sv}u"), ("OnIncomingSocketClosed", "tu"), ("OnHandleIncomingConnection", "ta{sv}"),
                                       ("OnOutgoingConnectionResult", "tua{sv}")])
        ]
        let interfaces = specs.map { name, methods in
            DBusInterfaceImplementation(name: DBusInterface(rawValue: "\(Self.service).\(name)")!, methods: methods.map { name, signature in
                method(name, signature) { call in
                    guard call.sender == owner, case .enqueued = queue.yield(Told(name: name, arguments: call.arguments)) else {
                        if let descriptor = flossStream(call.arguments.last)?.descriptor { close(descriptor) }
                        throw ServiceError.unavailable
                    }
                    return []
                }
            })
        }
        await connection.export(DBusExportedObject(interfaces), at: Self.callbackPath)
    }

    private func receive(_ name: String, _ arguments: [Argument]) async {
        let device = arguments.first?.properties["address"]?.text?.uppercased()
        func number(_ index: Int) -> Int? { arguments.count > index ? arguments[index].integer : nil }
        switch name {
        case "OnAddressChanged", "OnNameChanged", "OnDiscoverableChanged": callbacks.event(.controller)
        case "OnAdapterPropertyChanged": if number(0) == Property.deviceClass { callbacks.event(.controller) }
        case "OnDeviceFound":
            guard inquiring, let device, let info = await described(device) else { return }
            found.insert(device)
            callbacks.event(.found(info))
        case "OnDeviceCleared": if let device, found.remove(device) != nil { callbacks.event(.removed(device)) }
        case "OnDevicePropertiesChanged":
            let changed = arguments.count > 1 ? arguments[1].array.compactMap(\.integer) : []
            // What an inquiry's answer brings isn't a change of the device.
            if let device, changed.contains(where: { $0 != Property.signalStrength }) { await tell(device) }
        case "OnDeviceConnected", "OnDeviceDisconnected": if let device { await tell(device) }
        case "OnDeviceConnectionFailed": if let device { failedConnections.insert(device) }
        case "OnDiscoveringChanged":
            if inquiring, arguments.first?.boolean == false { inquiring = false; callbacks.event(.inquiryFinished) }
        case "OnBondStateChanged":
            guard let device = arguments.dropFirst().first?.text?.uppercased(), let state = number(2), state != BondState.bonding else { return }
            if pairing[device] != nil { pairing[device] = .some(state == BondState.bonded) }
            await tell(device)
        case "OnSspRequest": if let device, let kind = number(2) { Task { await request(device, kind, UInt32(clamping: number(3) ?? 0)) } }
        case "OnPinRequest":
            if let device { Task { await requestPIN(device) } }
        case "OnPinDisplay": if let device, pairing[device] != nil { callbacks.show(device, .displayPIN, 0, arguments.last?.text) }
        case "OnSdpSearchComplete":
            guard arguments.count == 3, let device, device == search?.device, flossUUID(arguments[1]) == search?.service, search?.headers == nil else { return }
            search?.headers = arguments[2].array.map { header($0) }
        case "OnSdpRecordCreated":
            guard arguments.count == 2, let handle = number(1) else { return }
            let header = header(arguments[0])
            if header["uuid"].flatMap(flossUUID) == creation?.service, header["rfcomm_channel_number"]?.integer == creation?.channel { creation?.handle = Int32(clamping: handle) }
        case "OnIncomingSocketReady": await ready(arguments)
        case "OnIncomingSocketClosed": if let socket = number(0) { ended.insert(UInt64(socket)); listeners[UInt64(socket)] = nil }
        case "OnHandleIncomingConnection":
            guard let socket = number(0), let accepted = flossStream(arguments.last) else { return }
            guard let listened = listeners[UInt64(socket)]?.number else { close(accepted.descriptor); return }
            var stream = accepted
            stream.number = listened
            callbacks.event(.accepted(stream))
        case "OnOutgoingConnectionResult":
            guard let socket = number(0) else { return }
            let opened = flossStream(arguments.last)
            guard openers > 0 else {
                if let opened { close(opened.descriptor) }
                return
            }
            outcomes[UInt64(socket)] = Outcome(stream: opened)
        default: break
        }
    }

    // MARK: The controller

    func controller() async throws -> ClassicControllerInfo {
        guard let connection = try? await bus() else {
            // The adapter's own service isn't there while it is off.
            let adapter = try await withConnection(.system) { try await Self.adapter($0) }
            guard !adapter.enabled else { throw ServiceError.unavailable }
            return ClassicControllerInfo(address: "", name: "", deviceClass: 0, powered: false, discoverable: false)
        }
        let adapter = endpoint("Bluetooth")
        return ClassicControllerInfo(address: try await adapter.call(connection, "GetAddress").first?.text?.uppercased() ?? "",
                                     name: try await adapter.call(connection, "GetName").first?.text ?? "",
                                     deviceClass: UInt32(clamping: try await adapter.call(connection, "GetBluetoothClass").first?.integer ?? 0), powered: true,
                                     discoverable: try await adapter.call(connection, "GetDiscoverable").first?.boolean == true)
    }
    func setPowered(_ powered: Bool) async throws {
        try await withConnection(.system) { connection in
            let adapter = try await Self.adapter(connection)
            if adapter.enabled != powered { _ = try await Self.manager.call(connection, powered ? "Start" : "Stop", [.int32(adapter.index)]) }
        }
    }
    func setName(_ name: String) async throws { try await perform("SetName", [.string(name)]) }
    /// With no limit of time.
    func setDiscoverable(_ discoverable: Bool) async throws { try await perform("SetDiscoverable", [.uint32(discoverable ? 2 : 0), .uint32(0)]) }

    // MARK: Devices

    private func described(address: String) -> Argument { .properties(["address": .string(address), "name": .string("")]) }

    /// What Floss knows of a device, or nil for one that is Low Energy only.
    private func described(_ address: String) async -> ClassicDeviceInfo? {
        guard let connection else { return nil }
        let (adapter, device) = (endpoint("Bluetooth"), [described(address: address)])
        func get(_ name: String) async -> Argument? { try? await adapter.call(connection, name, device).first }
        let deviceClass = UInt32(clamping: await get("GetRemoteClass")?.integer ?? 0)
        switch await get("GetRemoteType")?.integer {
        case 1, 3: break
        case 0: guard deviceClass != 0 else { return nil }
        default: return nil
        }
        let name = await get("GetRemoteName")?.text, rssi = await get("GetRemoteRSSI")?.integer
        return ClassicDeviceInfo(address: address, name: name?.isEmpty == false ? name : nil, deviceClass: deviceClass,
                                 // An invalid strength is 127, and one that isn't known is 0.
                                 rssi: rssi.flatMap { $0 < 0 ? Int32(clamping: $0) : nil }, paired: await get("GetBondState")?.integer == BondState.bonded,
                                 connected: await get("GetRemoteConnected")?.boolean == true,
                                 services: await get("GetRemoteUuids")?.array.compactMap(flossUUID) ?? [])
    }
    private func tell(_ device: String) async { if let info = await described(device) { callbacks.event(.changed(info)) } }

    func devices() async throws -> [ClassicDeviceInfo] {
        var addresses = found
        for list in ["GetBondedDevices", "GetConnectedDevices"] {
            addresses.formUnion(try await call(list).first?.array.compactMap { $0.properties["address"]?.text?.uppercased() } ?? [])
        }
        var devices: [ClassicDeviceInfo] = []
        for address in addresses.sorted() { if let device = await described(address) { devices.append(device) } }
        return devices
    }

    func startInquiry() async throws {
        _ = try await bus()
        guard !inquiring else { return }
        inquiring = true
        do { try await perform("StartDiscovery") } catch { inquiring = false; throw error }
    }
    func stopInquiry() async {
        guard inquiring else { return }
        inquiring = false
        _ = try? await call("CancelDiscovery")
    }

    private func isConnected(_ device: String) async throws -> Bool { try await call("GetRemoteConnected", [described(address: device)]).first?.boolean == true }

    /// Connects the profiles that Floss has. It has no way to connect to a device with none of them.
    func connect(_ device: String) async throws {
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        let device = device.uppercased()
        if try await isConnected(device) { return }
        failedConnections.remove(device)
        guard try await call("ConnectAllEnabledProfiles", [described(address: device)]).first?.integer == 0 else { throw ServiceError.unavailable }
        let deadline = ContinuousClock.now + .seconds(20)
        while try await !isConnected(device) {
            guard failedConnections.remove(device) == nil, ContinuousClock.now < deadline else { throw ServiceError.unavailable }
            try await Task.sleep(for: .milliseconds(200))
        }
    }
    /// Floss also ends the channels to the device.
    func disconnect(_ device: String) async throws {
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        try await perform("DisconnectAllEnabledProfiles", [described(address: device.uppercased())])
    }

    // MARK: Pairing

    func pair(_ device: String) async throws {
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        let device = device.uppercased(), argument = described(address: device)
        if try await call("GetBondState", [argument]).first?.integer == BondState.bonded { return }
        guard pairing[device] == nil else { throw ServiceError.unavailable }
        pairing[device] = .some(nil)
        defer { pairing[device] = nil; callbacks.withdraw(device) }
        // Over classic Bluetooth, also with a device that has both.
        guard try await call("CreateBond", [argument, .uint32(1)]).first?.integer == 0 else { throw ServiceError.unavailable }
        do {
            // As long as a device waits for its user, and then some.
            guard try await wait(.seconds(90), for: { pairing[device] ?? false }) else { throw ServiceError.unavailable }
        } catch {
            // Unless it is over.
            if pairing[device] == .some(nil) { _ = try? await call("CancelBondProcess", [argument]) }
            throw error
        }
    }
    func cancelPairing(_ device: String) async throws {
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        try await perform("CancelBondProcess", [described(address: device.uppercased())])
    }
    func unpair(_ device: String) async throws {
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        try await perform("RemoveBond", [described(address: device.uppercased())])
    }

    /// Asks about a pairing that this connection began. Floss tells every callback of each request, so the system's own window has the others.
    private func request(_ device: String, _ kind: Int, _ passkey: UInt32) async {
        guard pairing[device] != nil else { return }
        let argument = described(address: device)
        switch kind {
        case 1:
            let answer = await callbacks.ask(device, .passkey, 0), number = answer?.passkey ?? .max
            let accepted = number <= 999_999
            // In the computer's own byte order.
            let bytes = withUnsafeBytes(of: accepted ? number : 0) { Array($0) }
            _ = try? await call("SetPasskey", [argument, .boolean(accepted), .bytes(bytes)])
        case 3: callbacks.show(device, .displayPasskey, passkey, nil)
        default:
            let answer = await callbacks.ask(device, kind == 0 ? .confirm : .authorize, kind == 0 ? passkey : 0)
            _ = try? await call("SetPairingConfirmation", [argument, .boolean(answer != nil)])
        }
    }

    private func requestPIN(_ device: String) async {
        guard pairing[device] != nil else { return }
        let pin = await callbacks.ask(device, .PIN, 0)?.pin.map { Array($0.utf8) } ?? []
        let accepted = (1...16).contains(pin.count)
        _ = try? await call("SetPin", [described(address: device), .boolean(accepted), .bytes(accepted ? pin : [])])
    }

    // MARK: Service records

    /// Asks a device for a service, and gives what Floss reads of its records.
    private func headers(of service: String, on device: String) async throws -> [[String: Argument]] {
        let identifier = try flossUUIDArgument(service)
        // One at a time: Floss refuses another.
        while search != nil { try await Task.sleep(for: .milliseconds(15)) }
        search = Search(device: device, service: canonicalUUID(service))
        defer { search = nil }
        try await perform("SdpSearch", [described(address: device), identifier])
        return try await wait(.seconds(15)) { search?.headers }
    }

    /// Floss doesn't give a device's records themselves, so these are made of what it read of them.
    func records(of service: String?, on device: String) async throws -> [[UInt8]] {
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        let device = device.uppercased()
        if let service { return try await headers(of: service, on: device).compactMap { record($0, service) } }
        // Nor does it list them all: it knows the services that a device had when it was paired.
        let services = try await services(on: device)
        guard !services.isEmpty else { throw ServiceError.unavailable }
        var records: [[UInt8]] = []
        for service in services { records += try await headers(of: service, on: device).compactMap { record($0, service) } }
        return records
    }
    private func services(on device: String) async throws -> [String] {
        try await call("GetRemoteUuids", [described(address: device)]).first?.array.compactMap(flossUUID) ?? []
    }

    /// Floss makes a record of its own, with a service, an RFCOMM channel and a name.
    func publish(_ record: [UInt8]) async throws -> UInt64 {
        guard let record = SDPRecord(record) else { throw ServiceError.invalid }
        guard case .sequence(let services)? = record[1], case .uuid(let bytes)? = services.first, let channel = record.rfcommChannel else { throw ServiceError.unavailable }
        let service = canonicalUUID(bytes.count == 16 ? flossUUID(.bytes(bytes)) ?? "" : bytes.map { String(format: "%02x", $0) }.joined())
        var name = ""
        if case .text(let text)? = record[0x100] { name = String(decoding: text.filter { $0 != 0 }, as: UTF8.self) }
        let header: [String: Argument] = ["sdp_type": .uint32(0), "uuid": try flossUUIDArgument(service), "service_name_length": .uint32(UInt32(name.utf8.count)),
                                          "service_name": .string(name), "rfcomm_channel_number": .int32(Int32(channel)), "l2cap_psm": .int32(-1), "profile_version": .int32(0),
                                          "user1_len": .int32(0), "user1_data": .bytes([]), "user2_len": .int32(0), "user2_data": .bytes([])]
        while creation != nil { try await Task.sleep(for: .milliseconds(15)) }
        creation = Creation(service: service, channel: Int(channel))
        defer { creation = nil }
        try await perform("CreateSdpRecord", [.properties(["type": .uint32(0), "0": .properties(header)])])
        let handle = try await wait(.seconds(3)) { creation?.handle }, number = nextRecord
        nextRecord += 1
        records[number] = handle
        return number
    }
    func unpublish(_ record: UInt64) async throws {
        guard let handle = records.removeValue(forKey: record) else { throw ServiceError.invalid }
        try await perform("RemoveSdpRecord", [.int32(handle)])
    }

    // MARK: Channels

    private func sockets(_ name: String, _ arguments: [Argument]) async throws -> [Argument] {
        let connection = try await bus()
        return try await endpoint("SocketManager").call(connection, name, [.uint32(socketCallback)] + arguments)
    }
    /// The socket that a call made.
    private func socket(_ reply: [Argument]) throws -> UInt64 {
        guard let result = reply.first?.properties, result["status"]?.integer == 0, let socket = result["id"]?.integer, socket > 0 else { throw ServiceError.unavailable }
        return UInt64(socket)
    }

    func open(_ kind: ClassicProtocol, _ device: String, _ number: UInt16, _ service: String?, _ encrypted: Bool) async throws -> ClassicStream {
        guard addressBytes(device) != nil else { throw ServiceError.invalid }
        // Floss gives L2CAP channels as streams, in which the packets can't be told apart.
        guard kind == .rfcomm else { throw ServiceError.unavailable }
        let device = device.uppercased()
        if number == 0 {
            guard let service else { throw ServiceError.invalid }
            return try await open(service, on: device, encrypted)
        }
        // Floss opens a channel only by its service, so this looks for the one with that number.
        for service in try await services(on: device) {
            guard try await headers(of: service, on: device).contains(where: { $0["rfcomm_channel_number"]?.integer == Int(number) }) else { continue }
            let stream = try await open(service, on: device, encrypted)
            if stream.number == number { return stream }
            close(stream.descriptor)
        }
        throw ServiceError.unavailable
    }
    private func open(_ service: String, on device: String, _ encrypted: Bool) async throws -> ClassicStream {
        let identifier = try flossUUIDArgument(service)
        openers += 1
        defer {
            openers -= 1
            if openers == 0 {
                for outcome in outcomes.values { if let stream = outcome.stream { close(stream.descriptor) } }
                outcomes.removeAll()
            }
        }
        let name = encrypted ? "CreateRfcommSocketToServiceRecord" : "CreateInsecureRfcommSocketToServiceRecord"
        let socket = try socket(try await sockets(name, [described(address: device), identifier]))
        let outcome = try await wait(.seconds(30)) { outcomes.removeValue(forKey: socket) }
        guard let stream = outcome.stream else { throw ServiceError.unavailable }
        return stream
    }

    func listen(_ kind: ClassicProtocol, _ number: UInt16, _ encrypted: Bool) async throws -> UInt16 {
        guard kind == .rfcomm else { throw ServiceError.unavailable }
        // Without a record, which `publish` makes: 4. Encryption and authentication: 3.
        let flags: Int32 = 4 | (encrypted ? 3 : 0)
        let socket = try socket(try await sockets("ListenUsingRfcomm", [flossOption(number == 0 ? nil : .int32(Int32(number))), flossOption(nil), flossOption(nil), flossOption(.int32(flags))]))
        // Its number may have been told already.
        if listeners[socket] == nil { listeners[socket] = Listener() }
        do {
            return try await wait(.seconds(12)) { listeners[socket]?.number ?? (ended.contains(socket) ? 0 : nil) }.nonzero()
        } catch {
            listeners[socket] = nil
            ended.insert(socket)
            _ = try? await sockets("Close", [.uint64(socket)])
            throw error
        }
    }
    /// A socket listens, or its last wait for a channel is over: either way it is to accept again.
    private func ready(_ arguments: [Argument]) async {
        guard arguments.count == 2, let properties = arguments.first?.properties, let id = properties["id"]?.integer, arguments[1].integer == 0, !ended.contains(UInt64(id)),
              let number = properties["channel"].flatMap(flossValue)?.integer, (1...30).contains(number) else { return }
        listeners[UInt64(id), default: Listener()].number = UInt16(number)
        _ = try? await sockets("Accept", [.uint64(UInt64(id)), flossOption(nil)])
    }
    func stopListening(_ kind: ClassicProtocol, _ number: UInt16) async throws {
        guard kind == .rfcomm, let socket = listeners.first(where: { $0.value.number == number })?.key else { throw ServiceError.invalid }
        listeners[socket] = nil
        ended.insert(socket)
        guard try await sockets("Close", [.uint64(socket)]).first?.integer == 0 else { throw ServiceError.unavailable }
    }
}

private enum BondState { static let bonding = 1, bonded = 2 }
private enum Property { static let deviceClass = 4, signalStrength = 11 }

private extension UInt16 {
    func nonzero() throws -> UInt16 { if self == 0 { throw ServiceError.unavailable }; return self }
}

/// A value that may be absent, as Floss writes it.
func flossOption(_ value: Argument?) -> Argument { .properties(value.map { ["optional_value": $0] } ?? [:]) }
func flossValue(_ option: Argument) -> Argument? { option.properties["optional_value"] }

/// What the records of every kind begin with, which is all there is of most.
private func header(_ record: Argument) -> [String: Argument] {
    let record = record.properties["0"]?.properties ?? [:]
    return record["hdr"]?.properties ?? record
}

/// A record of the service, its protocols and its name.
private func record(_ header: [String: Argument], _ service: String) -> [UInt8]? {
    guard let service = SDPElement.service(service) else { return nil }
    var attributes: [SDPElement] = [.unsigned([0, 1]), .sequence([service])]
    let l2cap = SDPElement.uuid([0x01, 0x00])
    if let channel = header["rfcomm_channel_number"]?.integer, (1...30).contains(channel) {
        attributes += [.unsigned([0, 4]), .sequence([.sequence([l2cap]), .sequence([.uuid([0x00, 0x03]), .unsigned([UInt8(channel)])])])]
    } else if let psm = header["l2cap_psm"]?.integer, let psm = UInt16(exactly: psm), psm > 0 {
        attributes += [.unsigned([0, 4]), .sequence([.sequence([l2cap, .unsigned(bigEndian(psm))])])]
    }
    if let name = header["service_name"]?.text, !name.isEmpty { attributes += [.unsigned([1, 0]), .text(Array(name.utf8))] }
    return SDPElement.sequence(attributes).bytes
}

/// The channel in a socket's description, which may be in an option. Its descriptor is the program's.
func flossStream(_ argument: Argument?) -> ClassicStream? {
    guard let argument else { return nil }
    let properties = (flossValue(argument) ?? argument).properties
    guard case .fileDescriptor(let descriptor)? = properties["fd"].flatMap(flossValue) else { return nil }
    guard let device = properties["remote_device"]?.properties["address"]?.text else { close(descriptor.rawValue); return nil }
    func size(_ name: String) -> UInt16 { UInt16(clamping: max(0, properties[name]?.integer ?? 0)) }
    return ClassicStream(device: device.uppercased(), protocol: .rfcomm, number: size("port"), descriptor: descriptor.rawValue,
                         incomingMTU: size("max_rx_size"), outgoingMTU: size("max_tx_size"))
}
#endif
