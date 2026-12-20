#if ChromeOS
import CTKP
import DBus
import Foundation
import TKPLinuxCore
import TKPLinuxDBus

private enum Shill {
    static let name = "org.chromium.flimflam"
    static let bus = DBusBusName(rawValue: name)!
    static let manager = Endpoint(name, DBusObjectPath(rawValue: "/")!, "\(name).Manager")
    static func device(_ path: DBusObjectPath) -> Endpoint { Endpoint(name, path, "\(name).Device") }
    static func service(_ path: DBusObjectPath) -> Endpoint { Endpoint(name, path, "\(name).Service") }
    static func props(_ ep: Endpoint, _ connection: DBusConnection) async throws -> [String: Argument] {
        try await ep.call(connection, "GetProperties").first?.properties ?? [:]
    }
    struct Device: Sendable {
        var path: DBusObjectPath
        var properties: [String: Argument]
        var name: String { properties["Interface"]?.text ?? "" }
        var powered: Bool { properties["Powered"]?.boolean ?? false }
        var selected: DBusObjectPath? {
            guard let path = properties["SelectedService"]?.path, path.rawValue != "/" else { return nil }
            return path
        }
    }
    struct Network: Sendable, Equatable {
        let ssid: String
        let bssid: String
        let rssi: Int32
        let channel: UInt32
        let band: TKPWiFiBand
        let security: TKPWiFiSecurity

        init?(_ properties: [String: Argument]) {
            guard properties["Type"]?.text == "wifi" else { return nil }
            if let hex = properties["WiFi.HexSSID"]?.text, !hex.isEmpty {
                let digits = Array(hex)
                guard digits.count.isMultiple(of: 2) else { return nil }
                let bytes = stride(from: 0, to: digits.count, by: 2).compactMap { UInt8(String(digits[$0...($0 + 1)]), radix: 16) }
                guard bytes.count == digits.count / 2, let string = String(bytes: bytes, encoding: .utf8), !string.contains("\0") else { return nil }
                ssid = string
            } else if let string = properties["Name"]?.text, !string.contains("\0") { ssid = string }
            else { return nil }
            bssid = properties["WiFi.BSSID"]?.text ?? ""
            rssi = Int32(clamping: properties["WiFi.SignalStrengthRssi"]?.integer ?? -32768)
            let frequency = properties["WiFi.Frequency"]?.integer ?? 0
            switch frequency {
            case 2484: band = .band2GHz; channel = 14
            case 2412...2472: band = .band2GHz; channel = UInt32((frequency - 2407) / 5)
            case 5000...5895: band = .band5GHz; channel = UInt32((frequency - 5000) / 5)
            case 5935: band = .band6GHz; channel = 2
            case 5955...7115: band = .band6GHz; channel = UInt32((frequency - 5950) / 5)
            default: band = .bandUnknown; channel = 0
            }
            let mode = properties["Security"]?.text ?? ""
            switch properties["SecurityClass"]?.text {
            case "802_1x": security = .enterprise
            case "wep": security = TKPWiFiSecurity(rawValue: 1)!
            case "psk": security = mode.contains("wpa3") ? .wpa3Personal : (mode == "wpa" ? .wpaPersonal : .wpa2Personal)
            default: security = .open
            }
        }
        func native(_ ssid: UnsafePointer<CChar>?, _ bssid: UnsafePointer<CChar>?) -> TKPWiFiNetwork {
            TKPWiFiNetwork(size: UInt32(MemoryLayout<TKPWiFiNetwork>.size), ssid: ssid, bssid: bssid,
                           rssi: rssi, channel: channel, band: band, security: security)
        }
    }
    static func devices(_ connection: DBusConnection) async throws -> [Device] {
        let paths = try await props(manager, connection)["Devices"]?.array.compactMap(\.path) ?? []
        var result: [Device] = []
        for path in paths {
            let properties = try await props(device(path), connection)
            guard properties["Type"]?.text == "wifi", properties["Interface"]?.text?.isEmpty == false else { continue }
            result.append(Device(path: path, properties: properties))
        }
        return result.sorted { $0.name < $1.name }
    }
    static func find(_ connection: DBusConnection, _ name: String) async throws -> Device {
        guard let device = try await devices(connection).first(where: { $0.name == name }) else { throw ServiceError.unavailable }
        return device
    }
    static func connected(_ properties: [String: Argument]) -> Bool {
        ["ready", "online", "no-connectivity", "redirect-found", "portal-suspected", "portal"].contains(properties["State"]?.text ?? "")
    }
    static func current(_ connection: DBusConnection, _ device: Device) async throws -> Network? {
        guard let selected = device.selected else { return nil }
        let properties = try await props(service(selected), connection)
        return connected(properties) ? Network(properties) : nil
    }
    static func services(_ connection: DBusConnection) async throws -> [(DBusObjectPath, [String: Argument])] {
        let paths = try await props(manager, connection)["Services"]?.array.compactMap(\.path) ?? []
        var result: [(DBusObjectPath, [String: Argument])] = []
        for path in paths {
            if let properties = try? await props(service(path), connection), properties["Type"]?.text == "wifi" { result.append((path, properties)) }
        }
        return result
    }
    static func scan(_ connection: DBusConnection, _ name: String) async throws -> [Network] {
        let device = try await find(connection, name)
        guard device.powered else { throw ServiceError.unavailable }
        let signals = try await connection.signals(interface: self.device(device.path).interface, member: DBusMember(rawValue: "PropertyChanged"), path: device.path, sender: try await connection.getNameOwner(bus))
        let initial = try await props(self.device(device.path), connection)["Scanning"]?.boolean == true
        if !initial { _ = try await manager.call(connection, "RequestScan", [.string("wifi")]) }
        try await withThrowingTaskGroup(of: Void.self) { group in
            group.addTask {
                var scanning = initial
                for await message in signals {
                    try Task.checkCancellation()
                    guard message.arguments.first?.text == "Scanning", let value = message.arguments.dropFirst().first?.boolean else { continue }
                    if scanning && !value { return }
                    scanning = value
                }
                throw ServiceError.unavailable
            }
            group.addTask { try await Task.sleep(for: .seconds(20)); throw ServiceError.timedOut }
            defer { group.cancelAll() }
            _ = try await group.next()
        }
        return try await services(connection).compactMap { _, properties in
            guard properties["Visible"]?.boolean != false else { return nil }
            return Network(properties)
        }
    }
    static func join(_ connection: DBusConnection, _ name: String, _ ssid: String, _ passphrase: String?) async throws {
        let devices = try await devices(connection)
        guard let device = devices.first(where: { $0.name == name }), device.powered else { throw ServiceError.unavailable }
        let candidates = try await services(connection).filter { Network($0.1)?.ssid == ssid }
        let matching = candidates.filter { _, properties in
            let security = properties["SecurityClass"]?.text
            return passphrase == nil ? (security == "none" || properties["Connectable"]?.boolean == true) : security == "psk" || security == "wep"
        }
        let selected = matching.first { $0.1["Device"]?.path == device.path } ?? (devices.count == 1 ? matching.first : nil)
        let path: DBusObjectPath
        if let selected {
            path = selected.0
            if let passphrase {
                _ = try await service(path).call(connection, "SetProperty", [.string("Passphrase"), .variant(.init(.string(passphrase)))])
            }
        } else {
            guard devices.count == 1 else { throw ServiceError.unavailable }
            var properties: [String: Argument] = ["Type": .string("wifi"), "Mode": .string("managed"),
                "WiFi.HexSSID": .string(ssid.utf8.map { String(format: "%02X", $0) }.joined()),
                "SecurityClass": .string(passphrase == nil ? "none" : "psk")]
            if let passphrase { properties["Passphrase"] = .string(passphrase) }
            guard let configured = try await manager.call(connection, "ConfigureService", [.properties(properties)]).first?.path else { throw ServiceError.unavailable }
            path = configured
        }
        if !connected(try await props(service(path), connection)) { _ = try await service(path).call(connection, "Connect") }
        let deadline = ContinuousClock.now + .seconds(45)
        while ContinuousClock.now < deadline {
            try Task.checkCancellation()
            let properties = try await props(service(path), connection)
            if connected(properties) {
                guard try await find(connection, name).selected == path else { throw ServiceError.unavailable }
                return
            }
            if properties["State"]?.text == "failure" { throw ServiceError.unavailable }
            try await Task.sleep(for: .milliseconds(150))
        }
        throw ServiceError.timedOut
    }
}

private final class ShillProvider: @unchecked Sendable {
    let jobs = ServiceJobs()
    let loop: PALLoop
    var handler: TKPWiFiHandler?
    private var monitor: UUID?
    private var generation: UInt64 = 0
    private var requests: Set<UInt64> = []
    private var scanRequests: [String: [UInt64]] = [:]
    init(_ loop: PALLoop) { self.loop = loop }

    func setHandler(_ pointer: UnsafePointer<TKPWiFiHandler>?) {
        generation &+= 1
        if let monitor { jobs.cancel(monitor) }
        monitor = nil
        requests.removeAll(); scanRequests.removeAll()
        handler = pointer.flatMap { $0.pointee.size >= MemoryLayout<TKPWiFiHandler>.size ? $0.pointee : nil }
        if handler != nil { startMonitor() }
    }
    private struct Link: Equatable, Sendable {
        let power: Bool
        let network: String?
        let bssid: String?
    }
    private actor LinkMonitor {
        private var previous: [String: Link]?
        func changes(_ links: [String: Link]) -> [String] {
            defer { previous = links }
            guard let previous else { return [] }
            return Set(previous.keys).union(links.keys).filter { previous[$0] != links[$0] }.sorted()
        }
    }
    private func startMonitor() {
        let current = generation
        monitor = jobs.start { [self] in
            let tracker = LinkMonitor()
            while !Task.isCancelled {
                do {
                    try await withConnection(.system) { connection in
                        let owner = try await connection.getNameOwner(Shill.bus)
                        let signals = try await connection.signals(matching: .signal(member: DBusMember(rawValue: "PropertyChanged"), sender: owner))
                        let owners = try await connection.signals(matching: .nameOwnerChanged(name: Shill.bus))
                        let refresh: @Sendable () async throws -> Void = {
                            var links: [String: Link] = [:]
                            for device in try await Shill.devices(connection) {
                                let network = try await Shill.current(connection, device)
                                links[device.name] = Link(power: device.powered, network: network?.ssid, bssid: network?.bssid)
                            }
                            for name in await tracker.changes(links) {
                                self.loop.post { if self.generation == current, let handler = self.handler { name.withCString { handler.linkChanged?(handler.context, $0) } } }
                            }
                        }
                        try await refresh()
                        try await withThrowingTaskGroup(of: Void.self) { group in
                            group.addTask {
                                for await _ in signals { try Task.checkCancellation(); try await refresh() }
                            }
                            group.addTask {
                                for await _ in owners { return }
                            }
                            defer { group.cancelAll() }
                            _ = try await group.next()
                        }
                    }
                } catch { }
                try? await Task.sleep(for: .seconds(1))
            }
        }
    }
    func scan(_ request: UInt64, _ name: String) -> TKPStatus {
        guard handler != nil, requests.insert(request).inserted else { return .invalid }
        let current = generation
        if scanRequests[name] != nil { scanRequests[name]?.append(request); return .success }
        scanRequests[name] = [request]
        jobs.start { [self] in
            let result = try? await withConnection(.system) { try await Shill.scan($0, name) }
            loop.post {
                guard self.generation == current, let pending = self.scanRequests.removeValue(forKey: name) else { return }
                let values = result ?? []
                let strings = values.map { (strdup($0.ssid), strdup($0.bssid)) }
                defer { for (ssid, bssid) in strings { free(ssid); free(bssid) } }
                let networks = zip(values, strings).map { $0.native(UnsafePointer($1.0), UnsafePointer($1.1)) }
                for request in pending {
                    guard self.generation == current, self.requests.remove(request) != nil, let handler = self.handler else { continue }
                    networks.withUnsafeBufferPointer { buffer in
                        name.withCString { handler.scanFinished?(handler.context, request, $0, buffer.baseAddress, buffer.count, result == nil ? .unavailable : .success) }
                    }
                }
            }
        }
        return .success
    }
    func join(_ request: UInt64, _ name: String, _ ssid: String, _ passphrase: String?) -> TKPStatus {
        guard !ssid.isEmpty, ssid.utf8.count <= 32, handler != nil, requests.insert(request).inserted else { return .invalid }
        let current = generation
        jobs.start { [self] in
            let success = (try? await withConnection(.system) { connection in try await Shill.join(connection, name, ssid, passphrase); return true }) ?? false
            loop.post {
                guard self.generation == current, self.requests.remove(request) != nil, let handler = self.handler else { return }
                name.withCString { handler.joinFinished?(handler.context, request, $0, success ? .success : .unavailable) }
            }
        }
        return .success
    }
    func shutdown() { setHandler(nil); jobs.cancelAll(); loop.clear() }
}

func shillPermission() -> TKPPermissionStatus {
    bounded {
        do {
            let devices = try await withConnection(.system) { try await Shill.devices($0) }
            return devices.isEmpty ? TKPPermissionStatus.unsupported : .allowed
        } catch let error as DBusError where error.name == .accessDenied || error.name.rawValue.hasSuffix("PermissionDenied") {
            return .denied
        } catch { return .unsupported }
    } ?? .notDetermined
}

private let provider = ShillProvider(PALLoop(TKPChromeOSGetInterface(UInt32(kTKPVersion))!))
func shutdownWiFi() { provider.shutdown() }

let shillTable = makeShillTable(UInt32(kTKPWiFiVersion))
let shillJoinModesTable = makeShillTable(UInt32(kTKPWiFiJoinModesVersion))
private func makeShillTable(_ version: UInt32) -> UnsafePointer<TKPWiFiInterface> {
    var value = TKPWiFiInterface()
    value.size = version == 1 ? UInt32(MemoryLayout<TKPWiFiInterface>.offset(of: \TKPWiFiInterface.joinWithMode)!) : UInt32(MemoryLayout<TKPWiFiInterface>.size)
    value.version = version
    value.setHandler = { provider.setHandler($0) }
    value.interfaceNames = { out in
        guard let out else { return 0 }
        out.pointee = nil
        guard let devices = query(.system, { try await Shill.devices($0) }), !devices.isEmpty,
              let storage = calloc(devices.count, MemoryLayout<UnsafeMutablePointer<CChar>?>.stride) else { return 0 }
        let names = storage.assumingMemoryBound(to: Optional<UnsafeMutablePointer<CChar>>.self)
        for (index, device) in devices.enumerated() {
            guard let name = strdup(device.name) else {
                for i in 0..<index { free(names[i]) }; free(storage); return 0
            }
            names[index] = name
        }
        out.pointee = names
        return devices.count
    }
    value.hardwareAddress = { interface in
        guard let interface else { return nil }
        let name = String(cString: interface)
        return (query(.system) { try await Shill.find($0, name).properties["Address"]?.text } ?? nil).flatMap { strdup($0) }
    }
    value.power = { interface in
        guard let interface else { return false }
        let name = String(cString: interface)
        return query(.system) { try await Shill.find($0, name).powered } ?? false
    }
    value.setPower = { interface, on in
        guard let interface else { return .invalid }
        let name = String(cString: interface)
        let success = query(.system) { connection in
            let device = try await Shill.find(connection, name)
            if device.powered != on { _ = try await Shill.manager.call(connection, on ? "EnableTechnology" : "DisableTechnology", [.string("wifi")]) }
            return true
        }
        return success == true ? .success : .unavailable
    }
    value.scan = { request, interface in
        guard let interface else { return .invalid }; return provider.scan(request, String(cString: interface))
    }
    value.join = { request, interface, ssid, passphrase in
        guard let interface, let ssid else { return .invalid }
        return provider.join(request, String(cString: interface), String(cString: ssid), passphrase.map { String(cString: $0) })
    }
    value.leave = { interface in
        guard let interface else { return }; let name = String(cString: interface)
        provider.jobs.start {
            _ = try? await withConnection(.system) { connection in
                if let path = try await Shill.find(connection, name).selected { _ = try await Shill.service(path).call(connection, "Disconnect") }
            }
        }
    }
    value.currentNetwork = { interface, network, ssid, ssidCapacity, bssid, bssidCapacity in
        guard let interface, let network, network.pointee.size >= MemoryLayout<TKPWiFiNetwork>.size,
              let ssid, let bssid, ssidCapacity > 0, bssidCapacity > 0 else { return false }
        let name = String(cString: interface)
        guard let current = query(.system, { connection in try await Shill.current(connection, Shill.find(connection, name)) }) ?? nil,
              current.ssid.utf8.count < ssidCapacity, current.bssid.utf8.count < bssidCapacity else { return false }
        _ = current.ssid.withCString { strcpy(ssid, $0) }
        _ = current.bssid.withCString { strcpy(bssid, $0) }
        network.pointee = current.native(UnsafePointer(ssid), UnsafePointer(bssid))
        return true
    }
    if version >= 2 {
        value.joinWithMode = { request, interface, ssid, passphrase, mode in
            guard mode == .system else { return .unsupported }
            guard let interface, let ssid else { return .invalid }
            return provider.join(request, String(cString: interface), String(cString: ssid), passphrase.map { String(cString: $0) })
        }
        // Shill owns system radio connections; it does not create a per-app
        // local network identified by a PAL token.
        value.bindSocket = { _, _ in .unsupported }
        value.leaveRequest = { _ in }
    }
    return table(value)
}
#endif
