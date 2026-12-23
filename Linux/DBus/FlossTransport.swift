#if DBus
import CTKP
import DBus
import Foundation

/// ChromeOS Floss GATT client, server, scanner and advertiser use callback
/// objects on the same unique system-bus connection as their registrations.
actor FlossTransport: BLETransport {
    private static let manager = Endpoint("org.chromium.bluetooth.Manager", DBusObjectPath(rawValue: "/org/chromium/bluetooth/Manager")!, "org.chromium.bluetooth.Manager")
    private static let service = "org.chromium.bluetooth"
    private static let gattInterface = "org.chromium.bluetooth.BluetoothGatt"
    static let callbackPath = DBusObjectPath(rawValue: "/org/tunki/pal/floss")!
    let callbacks: BLECallbacks
    private var connection: DBusConnection?
    private var connecting = false
    private var endpoint: Endpoint?
    private var owner: DBusBusName?
    private(set) var adapter: Int32?
    private(set) var client: Int32?
    private(set) var server: Int32?
    private var scannerCallback: UInt32?
    private var scanner: UInt8?
    private var advertiserCallback: UInt32?
    private var advertiser: Int32?
    private var scanFilters: Set<String> = []
    private var duplicates = false
    private var seen: Set<String> = []
    private var scanning = false
    private(set) var connected: Set<String> = []
    private var mtus: [String: Int] = [:]
    private(set) var discovered: [String: [[String: Argument]]] = [:]
    private var local: [Int32: BLECharacteristic] = [:]
    private var descriptors: [Int32: BLECharacteristic] = [:]
    private var subscriptions: [String: [String: UInt16]] = [:]
    private struct Waiter {
        let predicate: @Sendable ([Argument]) -> Bool
        var reply: [Argument]?
    }
    private var waits: [String: Waiter] = [:]
    /// Attribute instances and channels.
    var gatt = FlossGATT()
    init(callbacks: BLECallbacks) { self.callbacks = callbacks }

    static func enabled() async -> Bool? {
        try? await withConnection(.system) { connection in
            if let enabled = try? await manager.call(connection, "GetFlossEnabled").first?.boolean { return enabled }
            let managerPresent = try await connection.nameHasOwner(manager.destination)
            let flossPresent = try await connection.nameHasOwner(DBusBusName(rawValue: service)!)
            // Keep a previously selected stack during a transient outage. A
            // live BlueZ service with no Floss manager or adapter is a valid
            // fallback, including on older BlueZ-only images.
            if !managerPresent && !flossPresent,
               try await connection.nameHasOwner(DBusBusName(rawValue: "org.bluez")!) { return false }
            return nil
        } ?? nil
    }
    private func defaultAdapter(_ connection: DBusConnection) async throws -> (Int32, Bool) {
        guard let index = try await Self.manager.call(connection, "GetDefaultAdapter").first?.integer, let adapter = Int32(exactly: index), adapter >= 0 else { throw ServiceError.unavailable }
        let enabled = try await Self.manager.call(connection, "GetAdapterEnabled", [.int32(adapter)]).first?.boolean == true
        return (adapter, enabled)
    }
    func state() async -> TKPBluetoothState {
        do {
            let (status, currentOwner) = try await withConnection(.system) { connection in
                let status = try await self.defaultAdapter(connection)
                let owner = try? await connection.getNameOwner(DBusBusName(rawValue: Self.service)!)
                return (status, owner)
            }
            if !status.1 || (adapter != nil && adapter != status.0) || (owner != nil && owner != currentOwner) { await reset() }
            if status.1 && currentOwner == nil { return .unknown }
            return status.1 ? .poweredOn : .poweredOff
        } catch let error as DBusError where error.name == .accessDenied { await reset(); return .unauthorized }
        catch { await reset(); return .unknown }
    }
    func bus() async throws -> DBusConnection {
        while connecting { try await Task.sleep(for: .milliseconds(15)) }
        try Task.checkCancellation()
        connecting = true
        defer { connecting = false }
        if let connection, await connection.isConnected,
           let owner = try? await connection.getNameOwner(DBusBusName(rawValue: Self.service)!), self.owner == owner,
           let active = try? await defaultAdapter(connection), active.0 == adapter, active.1 { return connection }
        await reset()
        try Task.checkCancellation()
        let connection = try await DBusConnection.connect(to: .system)
        do {
            let (adapter, enabled) = try await defaultAdapter(connection)
            guard enabled else { throw ServiceError.unavailable }
            let owner = try await connection.getNameOwner(DBusBusName(rawValue: Self.service)!)
            self.owner = owner; self.adapter = adapter; self.connection = connection
            self.endpoint = Endpoint(Self.service, DBusObjectPath(rawValue: "/org/chromium/bluetooth/hci\(adapter)/gatt")!, Self.gattInterface)
            await exportCallbacks(connection, owner)
            return connection
        } catch { await connection.close(); throw error }
    }
    private func reset() async {
        if let connection { await connection.close() }
        connection = nil; endpoint = nil; adapter = nil; owner = nil
        client = nil; server = nil; scannerCallback = nil; scanner = nil; advertiserCallback = nil; advertiser = nil
        scanning = false; waits.removeAll(); discovered.removeAll(); mtus.removeAll()
        local.removeAll(); descriptors.removeAll(); subscriptions.removeAll()
        for address in connected { callbacks.event(.disconnected(address)) }
        connected.removeAll()
        resetInstances()
    }
    private func exportCallbacks(_ connection: DBusConnection, _ owner: DBusBusName) async {
        let specs: [(String, [(String, String)])] = [
            ("ScannerCallback", [("OnScannerRegistered", "ayyu"), ("OnScanResult", "a{sv}"), ("OnAdvertisementFound", "ya{sv}"), ("OnAdvertisementLost", "ya{sv}")]),
            ("BluetoothGattCallback", [("OnClientRegistered", "ui"), ("OnClientConnectionState", "uibs"), ("OnSearchComplete", "saa{sv}u"), ("OnCharacteristicRead", "suiay"), ("OnCharacteristicWrite", "sui"), ("OnDescriptorRead", "suiay"), ("OnDescriptorWrite", "sui"), ("OnNotify", "siay"), ("OnConfigureMtu", "siu"), ("OnServiceChanged", "s"), ("OnPhyUpdate", "suuu"), ("OnPhyRead", "suuu"), ("OnExecuteWrite", "su"), ("OnReadRemoteRssi", "siu"), ("OnConnectionUpdated", "siiiu")]),
            ("BluetoothGattServerCallback", [("OnServerRegistered", "ui"), ("OnServerConnectionState", "ibs"), ("OnServiceAdded", "ua{sv}"), ("OnServiceRemoved", "ui"), ("OnCharacteristicReadRequest", "siibi"), ("OnDescriptorReadRequest", "siibi"), ("OnCharacteristicWriteRequest", "siiibbiay"), ("OnDescriptorWriteRequest", "siiibbiay"), ("OnExecuteWrite", "sib"), ("OnNotificationSent", "su"), ("OnMtuChanged", "si"), ("OnPhyUpdate", "suuu"), ("OnPhyRead", "suuu"), ("OnConnectionUpdated", "siiiu")]),
            ("AdvertisingSetCallback", [("OnAdvertisingSetStarted", "iiiu"), ("OnAdvertisingSetStopped", "i"), ("OnOwnAddressRead", "iis"), ("OnAdvertisingEnabled", "ibu"), ("OnAdvertisingDataSet", "iu"), ("OnScanResponseDataSet", "iu"), ("OnAdvertisingParametersUpdated", "iiu"), ("OnPeriodicAdvertisingParametersUpdated", "iu"), ("OnPeriodicAdvertisingDataSet", "iu"), ("OnPeriodicAdvertisingEnabled", "ibu")]),
            ("SocketManagerCallback", [("OnIncomingSocketReady", "a{sv}u"), ("OnIncomingSocketClosed", "tu"), ("OnHandleIncomingConnection", "ta{sv}"), ("OnOutgoingConnectionResult", "tua{sv}")])
        ]
        let interfaces = specs.map { name, callbacks in
            DBusInterfaceImplementation(name: DBusInterface(rawValue: "org.chromium.bluetooth.\(name)")!, methods: callbacks.map { name, signature in
                method(name, signature) { [weak self] call in
                    guard call.sender == owner, let self else {
                        if let descriptor = flossStream(call.arguments.last)?.descriptor { close(descriptor) }
                        throw ServiceError.unavailable
                    }
                    await self.receive(name, call.arguments)
                    return []
                }
            })
        }
        await connection.export(DBusExportedObject(interfaces), at: Self.callbackPath)
    }
    func call(_ name: String, _ args: [Argument]) async throws -> [Argument] {
        guard let connection, let endpoint else { throw ServiceError.unavailable }
        return try await endpoint.call(connection, name, args)
    }
    /// Reserve each callback key before making the D-Bus call; reject concurrent
    /// requests that the daemon's callback format cannot disambiguate.
    func request(_ key: String, _ name: String, _ args: [Argument], predicate: @escaping @Sendable ([Argument]) -> Bool = { _ in true }, timeout: Duration = .seconds(3), checkReply: Bool = false,
                 refused: ([Argument]) -> Bool = { _ in false }, retires: Bool = true) async throws -> [Argument] {
        guard waits[key] == nil else { throw ServiceError.unavailable }
        waits[key] = Waiter(predicate: predicate)
        defer { waits[key] = nil }
        let reply = try await call(name, args)
        if checkReply && reply.first?.integer != 0 || refused(reply) { throw ServiceError.unavailable }
        let deadline = ContinuousClock.now + timeout
        while ContinuousClock.now < deadline {
            if Task.isCancelled { if retires { await reset() }; throw CancellationError() }
            guard let waiter = waits[key] else { throw ServiceError.unavailable }
            if let result = waiter.reply { return result }
            try await Task.sleep(for: .milliseconds(15))
        }
        // A later callback cannot be safely assigned to a new request for the
        // same handle. Retire this connection and its native registrations.
        if retires { await reset() }
        throw ServiceError.timedOut
    }
    private func receive(_ name: String, _ args: [Argument]) async {
        for key in waits.keys where key == name || key.hasPrefix(name + ":") {
            if let waiter = waits[key], waiter.reply == nil, waiter.predicate(args) { waits[key]?.reply = args; break }
        }
        switch name {
        case "OnScanResult", "OnAdvertisementFound":
            guard scanning, let properties = args.last?.properties, let address = properties["address"]?.text else { return }
            let uuids = properties["service_uuids"]?.array.compactMap(flossUUID) ?? []
            guard scanFilters.isEmpty || !scanFilters.isDisjoint(with: uuids), duplicates || seen.insert(address).inserted else { return }
            let rssi = properties["rssi"]?.integer ?? 0
            callbacks.event(.advertisement(BLEAdvertisement(device: address, name: properties["name"]?.text, rssi: Int32(Int8(bitPattern: UInt8(truncatingIfNeeded: rssi))), data: properties["adv_data"]?.byteValues ?? [], services: uuids)))
        case "OnClientConnectionState":
            guard args.count == 4, args[1].integer == client.map(Int.init), let address = args[3].text else { return }
            if args[2].boolean == true, args[0].integer == 0 { connected.insert(address) }
            else if connected.remove(address) != nil { discovered[address] = nil; mtus[address] = nil; callbacks.event(.disconnected(address)) }
        case "OnConfigureMtu":
            if args.count == 3, args[2].integer == 0, let address = args[0].text, let mtu = args[1].integer { mtus[address] = mtu; callbacks.event(.mtu(address, mtu)) }
        case "OnServiceChanged": if let address = args.first?.text {
            discovered[address] = nil
            callbacks.gatt.event(.invalidated(address))
        }
        case "OnNotify":
            guard args.count == 3, let address = args[0].text, let handle = args[1].integer,
                  let characteristic = remoteCharacteristic(address, handle: handle), let uuid = characteristic["uuid"].flatMap(flossUUID) else { return }
            callbacks.event(.notification(address, uuid, args[2].byteValues))
            callbacks.gatt.event(.value(address, String(handle), args[2].byteValues))
        case "OnServerConnectionState":
            guard args.count == 3, let address = args[2].text else { return }
            if args[1].boolean == false { subscriptions[address] = nil; callbacks.event(.centralDisconnected(address)) }
            instanceCentral(address, connected: args[1].boolean == true)
        case "OnMtuChanged": if args.count == 2, let address = args[0].text, let mtu = args[1].integer { instanceMTU(address, mtu) }
        case "OnCharacteristicReadRequest", "OnDescriptorReadRequest", "OnCharacteristicWriteRequest", "OnDescriptorWriteRequest", "OnExecuteWrite":
            if !instanceRequest(name, args) { await serverRequest(name, args) }
        case "OnIncomingSocketReady", "OnIncomingSocketClosed", "OnHandleIncomingConnection", "OnOutgoingConnectionResult": socketEvent(name, args)
        default: break
        }
    }
    /// The same for what was published by UUID.
    private func serverRequest(_ name: String, _ args: [Argument]) async {
        switch name {
        case "OnCharacteristicReadRequest", "OnDescriptorReadRequest": await serverRead(name, args)
        case "OnCharacteristicWriteRequest", "OnDescriptorWriteRequest": await serverWrite(name, args)
        case "OnExecuteWrite":
            if args.count == 3, let server, let address = args[0].text, let request = args[1].integer {
                _ = try? await call("SendResponse", [.int32(server), .string(address), .int32(Int32(clamping: request)), .uint32(6), .int32(0), .bytes([])])
            }
        default: break
        }
    }
    private func clientID() async throws -> Int32 {
        _ = try await bus()
        if let client { return client }
        let result = try await request("OnClientRegistered", "RegisterClient", [.string(UUID().uuidString.lowercased()), .objectPath(Self.callbackPath), .boolean(false)])
        guard result.count == 2, result[0].integer == 0, let id = result[1].integer else { throw ServiceError.unavailable }
        client = Int32(clamping: id); return client!
    }
    func serverID() async throws -> Int32 {
        _ = try await bus()
        if let server { return server }
        let result = try await request("OnServerRegistered", "RegisterServer", [.string(UUID().uuidString.lowercased()), .objectPath(Self.callbackPath), .boolean(false)])
        guard result.count == 2, result[0].integer == 0, let id = result[1].integer else { throw ServiceError.unavailable }
        server = Int32(clamping: id); return server!
    }
    func startScan(_ services: [String], _ duplicates: Bool) async throws {
        _ = try await bus(); await stopScan()
        if scannerCallback == nil {
            guard let value = try await call("RegisterScannerCallback", [.objectPath(Self.callbackPath)]).first?.integer else { throw ServiceError.unavailable }
            scannerCallback = UInt32(clamping: value)
        }
        guard let callback = scannerCallback else { throw ServiceError.unavailable }
        let result = try await request("OnScannerRegistered", "RegisterScanner", [.uint32(callback)])
        guard result.count == 3, result[2].integer == 0, let scannerID = result[1].integer else { throw ServiceError.unavailable }
        let scanner = UInt8(clamping: scannerID); self.scanner = scanner
        scanFilters = Set(services); self.duplicates = duplicates; seen.removeAll(); scanning = true
        do {
            let reply = try await call("StartScan", [.byte(scanner), .properties([:]), .properties([:])])
            guard reply.first?.integer == 0 else { throw ServiceError.unavailable }
        } catch { await stopScan(); throw error }
    }
    func stopScan() async {
        scanning = false
        if let scanner { _ = try? await call("StopScan", [.byte(scanner)]); _ = try? await call("UnregisterScanner", [.byte(scanner)]) }
        scanner = nil; seen.removeAll()
    }
    func connect(_ address: String) async throws {
        let id = try await clientID()
        if connected.contains(address) { return }
        let result = try await request("OnClientConnectionState:\(address)", "ClientConnect", [.int32(id), .string(address), .boolean(true), .uint32(2), .boolean(false), .uint32(0)], predicate: { $0.count == 4 && $0[3].text == address }, timeout: .seconds(25))
        guard result[0].integer == 0, result[2].boolean == true else { throw ServiceError.unavailable }
        connected.insert(address)
        _ = try? await call("ConfigureMtu", [.int32(id), .string(address), .int32(517)])
    }
    func disconnect(_ address: String) async { if let client { _ = try? await call("ClientDisconnect", [.int32(client), .string(address)]) } }
    func maximumWriteLength(_ address: String) async -> Int { connected.contains(address) ? max(0, (mtus[address] ?? 23) - 3) : max(0, (gatt.centrals[address]?.mtu ?? 3) - 3) }
    func services(_ address: String) async throws -> [String] {
        let id = try await clientID()
        let result = try await request("OnSearchComplete:\(address)", "DiscoverServices", [.int32(id), .string(address)], predicate: { $0.first?.text == address }, timeout: .seconds(20))
        guard result.count == 3, result[2].integer == 0 else { throw ServiceError.unavailable }
        let services = result[1].array.map(\.properties); discovered[address] = services
        return services.compactMap { $0["uuid"].flatMap(flossUUID) }
    }
    func characteristics(_ address: String, _ service: String) async throws -> [BLECharacteristic] {
        if discovered[address] == nil { _ = try await services(address) }
        let matches = discovered[address]?.filter { $0["uuid"].flatMap(flossUUID) == service } ?? []
        guard matches.count == 1, let value = matches.first else { throw ServiceError.invalid }
        return value["characteristics"]?.array.compactMap { argument in
            let props = argument.properties
            guard let uuid = props["uuid"].flatMap(flossUUID), let flags = props["properties"]?.integer else { return nil }
            return BLECharacteristic(uuid: uuid, properties: UInt8(clamping: flags))
        } ?? []
    }
    private func remoteCharacteristic(_ address: String, handle: Int) -> [String: Argument]? {
        discovered[address]?.flatMap { $0["characteristics"]?.array.map(\.properties) ?? [] }.first { $0["instance_id"]?.integer == handle }
    }
    private func remoteCharacteristic(_ address: String, uuid: String) async throws -> [String: Argument] {
        if discovered[address] == nil { _ = try await services(address) }
        let matches = discovered[address]?.flatMap { $0["characteristics"]?.array.map(\.properties) ?? [] }.filter { $0["uuid"].flatMap(flossUUID) == uuid } ?? []
        guard matches.count == 1, let result = matches.first else { throw ServiceError.invalid }; return result
    }
    func read(_ address: String, _ uuid: String) async throws -> [UInt8] {
        let id = try await clientID(), characteristic = try await remoteCharacteristic(address, uuid: uuid)
        guard let handle = characteristic["instance_id"]?.integer else { throw ServiceError.invalid }
        let result = try await request("OnCharacteristicRead:\(address):\(handle)", "ReadCharacteristic", [.int32(id), .string(address), .int32(Int32(clamping: handle)), .int32(0)], predicate: { $0.count == 4 && $0[0].text == address && $0[2].integer == handle })
        guard result[1].integer == 0 else { throw ServiceError.unavailable }; return result[3].byteValues
    }
    func write(_ address: String, _ uuid: String, _ data: [UInt8], _ response: Bool) async throws {
        let id = try await clientID(), characteristic = try await remoteCharacteristic(address, uuid: uuid)
        guard let handle = characteristic["instance_id"]?.integer else { throw ServiceError.invalid }
        let args: [Argument] = [.int32(id), .string(address), .int32(Int32(clamping: handle)), .uint32(response ? 2 : 1), .int32(0), .bytes(data)]
        if response {
            let result = try await request("OnCharacteristicWrite:\(address):\(handle)", "WriteCharacteristic", args, predicate: { $0.count == 3 && $0[0].text == address && $0[2].integer == handle }, checkReply: true)
            guard result[1].integer == 0 else { throw ServiceError.unavailable }
        } else { guard try await call("WriteCharacteristic", args).first?.integer == 0 else { throw ServiceError.unavailable } }
    }
    func notifications(_ address: String, _ uuid: String, _ enabled: Bool) async throws {
        let id = try await clientID(), characteristic = try await remoteCharacteristic(address, uuid: uuid)
        guard let handle = characteristic["instance_id"]?.integer else { throw ServiceError.invalid }
        _ = try await call("RegisterForNotification", [.int32(id), .string(address), .int32(Int32(clamping: handle)), .boolean(enabled)])
        if let descriptor = characteristic["descriptors"]?.array.map(\.properties).first(where: { $0["uuid"].flatMap(flossUUID) == canonicalUUID("2902") }), let handle = descriptor["instance_id"]?.integer {
            let flags = characteristic["properties"]?.integer ?? 0
            let value: UInt8 = enabled ? (flags & 16 != 0 ? 1 : 2) : 0
            let result = try await request("OnDescriptorWrite:\(address):\(handle)", "WriteDescriptor", [.int32(id), .string(address), .int32(Int32(clamping: handle)), .int32(0), .bytes([value, 0])], predicate: { $0.count == 3 && $0[0].text == address && $0[2].integer == handle })
            guard result[1].integer == 0 else { throw ServiceError.unavailable }
        }
    }
    func publish(_ services: [BLEService]) async throws {
        let id = try await serverID(); await unpublish()
        do {
            for service in services {
                let argument = try flossService(service)
                let result = try await request("OnServiceAdded", "AddService", [.int32(id), argument])
                guard result.count == 2, result[0].integer == 0 else { throw ServiceError.unavailable }
                for characteristic in result[1].properties["characteristics"]?.array.map(\.properties) ?? [] {
                    guard let uuid = characteristic["uuid"].flatMap(flossUUID), let handle = characteristic["instance_id"]?.integer, let flags = characteristic["properties"]?.integer else { throw ServiceError.unavailable }
                    let value = BLECharacteristic(uuid: uuid, properties: UInt8(clamping: flags))
                    guard !local.values.contains(where: { $0.uuid == uuid }) else { throw ServiceError.invalid }
                    local[Int32(clamping: handle)] = value
                    for descriptor in characteristic["descriptors"]?.array.map(\.properties) ?? [] {
                        if descriptor["uuid"].flatMap(flossUUID) == canonicalUUID("2902"), let handle = descriptor["instance_id"]?.integer { descriptors[Int32(clamping: handle)] = value }
                    }
                }
            }
        } catch { await unpublish(); throw error }
    }
    func unpublish() async {
        if let server { _ = try? await call("ClearServices", [.int32(server)]) }
        local.removeAll(); descriptors.removeAll(); subscriptions.removeAll()
    }
    private func serverRead(_ name: String, _ args: [Argument]) async {
        guard args.count == 5, let server, let address = args[0].text, let request = args[1].integer, let offset = args[2].integer, let handle = args[4].integer else { return }
        let value: [UInt8]?
        if name == "OnDescriptorReadRequest", let characteristic = descriptors[Int32(clamping: handle)] {
            let flags = subscriptions[address]?[characteristic.uuid] ?? 0; value = [UInt8(truncatingIfNeeded: flags), UInt8(flags >> 8)]
        } else if let characteristic = local[Int32(clamping: handle)] { value = await callbacks.read(address, characteristic.uuid) }
        else { value = nil }
        let status: UInt32 = value == nil ? 2 : (offset < 0 || offset > value!.count ? 7 : 0)
        let bytes = status == 0 ? Array(value!.dropFirst(offset)) : []
        _ = try? await call("SendResponse", [.int32(server), .string(address), .int32(Int32(clamping: request)), .uint32(status), .int32(Int32(clamping: offset)), .bytes(bytes)])
    }
    private func serverWrite(_ name: String, _ args: [Argument]) async {
        guard args.count == 8, let server, let address = args[0].text, let request = args[1].integer, let offset = args[2].integer, let handle = args[6].integer else { return }
        let bytes = args[7].byteValues
        var status: UInt32 = 3
        if offset == 0, args[4].boolean != true {
            if name == "OnDescriptorWriteRequest", let characteristic = descriptors[Int32(clamping: handle)], bytes.count == 2 {
                let flags = UInt16(bytes[0]) | (UInt16(bytes[1]) << 8)
                if flags <= 3, flags & 1 == 0 || characteristic.properties & 16 != 0, flags & 2 == 0 || characteristic.properties & 32 != 0 {
                    subscriptions[address, default: [:]][characteristic.uuid] = flags
                    callbacks.event(.subscription(address, characteristic.uuid, flags != 0)); status = 0
                }
            } else if let characteristic = local[Int32(clamping: handle)], await callbacks.write(address, characteristic.uuid, bytes) { status = 0 }
        }
        if args[5].boolean == true { _ = try? await call("SendResponse", [.int32(server), .string(address), .int32(Int32(clamping: request)), .uint32(status), .int32(Int32(clamping: offset)), .bytes([])]) }
    }
    func advertise(_ name: String?, _ services: [String]) async throws {
        let connection = try await bus(); await stopAdvertising()
        if advertiserCallback == nil {
            guard let value = try await call("RegisterAdvertiserCallback", [.objectPath(Self.callbackPath)]).first?.integer else { throw ServiceError.unavailable }
            advertiserCallback = UInt32(clamping: value)
        }
        guard let callback = advertiserCallback else { throw ServiceError.unavailable }
        // Floss advertises the adapter's existing name; it cannot set a private
        // name per advertiser. Never mutate the host's Bluetooth name.
        if let name, let adapter {
            let ep = Endpoint(Self.service, DBusObjectPath(rawValue: "/org/chromium/bluetooth/hci\(adapter)/adapter")!, "org.chromium.bluetooth.Bluetooth")
            guard try await ep.call(connection, "GetName").first?.text == name else { throw ServiceError.unavailable }
        }
        let parameters = Argument.properties(["discoverable": .uint32(3), "connectable": .boolean(true), "scannable": .boolean(true), "is_legacy": .boolean(true), "is_anonymous": .boolean(false), "include_tx_power": .boolean(false), "primary_phy": .uint32(1), "secondary_phy": .uint32(1), "interval": .int32(160), "tx_power_level": .int32(0), "own_address_type": .int32(-1)])
        let data = Argument.properties(["service_uuids": flossArray("ay", try services.map(flossUUIDArgument)), "solicit_uuids": flossArray("ay", []), "transport_discovery_data": flossArray("ay", []), "manufacturer_data": .dictionary(.init(keyType: .uint16, valueType: .array(.byte), [])!), "service_data": .dictionary(.init(keyType: .string, valueType: .array(.byte), [])!), "include_tx_power_level": .boolean(false), "include_device_name": .boolean(name != nil)])
        let result = try await request("OnAdvertisingSetStarted", "StartAdvertisingSet", [parameters, data, .properties([:]), .properties([:]), .properties([:]), .int32(0), .int32(0), .uint32(callback)])
        guard result.count == 4, result[3].integer == 0, let identifier = result[1].integer else { throw ServiceError.unavailable }
        advertiser = Int32(clamping: identifier)
    }
    func stopAdvertising() async { if let advertiser { _ = try? await call("StopAdvertisingSet", [.int32(advertiser)]) }; advertiser = nil }
    func notify(_ uuid: String, _ value: [UInt8]) async throws {
        guard let server, let handle = local.first(where: { $0.value.uuid == uuid })?.key else { throw ServiceError.invalid }
        for (address, subscribed) in subscriptions {
            if let flags = subscribed[uuid], flags != 0 { _ = try await call("SendNotification", [.int32(server), .string(address), .int32(handle), .boolean(flags & 2 != 0), .bytes(value)]) }
        }
    }
    // Floss registrations are owned by the unique bus connection. Disconnect
    // promptly on shutdown even if the daemon is unavailable.
    func shutdown() async { await reset() }
}

func flossUUID(_ argument: Argument) -> String? {
    if let text = argument.text { return canonicalUUID(text) }
    let bytes = argument.byteValues
    guard bytes.count == 16 else { return nil }
    let hex = bytes.map { String(format: "%02x", $0) }.joined()
    let digits = Array(hex)
    return [0..<8, 8..<12, 12..<16, 16..<20, 20..<32].map { String(digits[$0]) }.joined(separator: "-")
}
func flossUUIDArgument(_ uuid: String) throws -> Argument {
    guard let uuid = UUID(uuidString: canonicalUUID(uuid)) else { throw ServiceError.invalid }
    var value = uuid.uuid
    return .bytes(withUnsafeBytes(of: &value) { Array($0) })
}
func flossArray(_ signature: String, _ values: [Argument]) -> Argument { .array(.init(type: DBusSignature(rawValue: signature)!.first!, values)!) }
private func flossService(_ service: BLEService) throws -> Argument {
    let characteristics = try service.characteristics.map { characteristic -> Argument in
        let flags = characteristic.properties
        let permissions: Int32 = (flags & 2 != 0 ? 1 : 0) | (flags & 12 != 0 ? 16 : 0)
        var descriptors: [Argument] = []
        if flags & 48 != 0 {
            descriptors.append(.properties(["uuid": try flossUUIDArgument("2902"), "instance_id": .int32(0), "permissions": .int32(17)]))
        }
        return .properties(["uuid": try flossUUIDArgument(characteristic.uuid), "instance_id": .int32(0), "properties": .int32(Int32(flags)), "permissions": .int32(permissions), "key_size": .int32(16), "write_type": .uint32(2), "descriptors": flossArray("a{sv}", descriptors)])
    }
    return .properties(["uuid": try flossUUIDArgument(service.uuid), "instance_id": .int32(0), "service_type": .int32(service.primary ? 0 : 1), "characteristics": flossArray("a{sv}", characteristics), "included_services": flossArray("a{sv}", [])])
}
#endif
