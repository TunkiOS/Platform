#if ChromeOS
import CTKP
import DBus
import Foundation
import TKPLinuxCore
import TKPLinuxDBus

private let powerd = Endpoint("org.chromium.PowerManager", DBusObjectPath(rawValue: "/org/chromium/PowerManager")!, "org.chromium.PowerManager")
private let portalPath = DBusObjectPath(rawValue: "/org/freedesktop/portal/desktop")!
private let portal = "org.freedesktop.portal.Desktop"
private let settings = Endpoint(portal, portalPath, "org.freedesktop.portal.Settings")
private let notifications = Endpoint("org.freedesktop.Notifications", DBusObjectPath(rawValue: "/org/freedesktop/Notifications")!, "org.freedesktop.Notifications")
private let screensaver = Endpoint("org.freedesktop.ScreenSaver", DBusObjectPath(rawValue: "/org/freedesktop/ScreenSaver")!, "org.freedesktop.ScreenSaver")

/// Decode the three fields of power_manager.PowerSupplyProperties used by the
/// PAL. Unknown protobuf fields are skipped by their wire type.
struct PowerSupply {
    var externalPower: UInt64?
    var batteryState: UInt64?
    var percent: Double?
    init?(_ bytes: [UInt8]) {
        var index = 0
        func varint() -> UInt64? {
            var value: UInt64 = 0
            for shift in stride(from: 0, through: 63, by: 7) {
                guard index < bytes.count else { return nil }
                let byte = bytes[index]; index += 1
                guard shift < 63 || byte <= 1 else { return nil }
                value |= UInt64(byte & 127) << shift
                if byte & 128 == 0 { return value }
            }
            return nil
        }
        while index < bytes.count {
            guard let tag = varint(), tag >> 3 != 0 else { return nil }
            switch tag & 7 {
            case 0:
                guard let value = varint() else { return nil }
                if tag >> 3 == 14 { externalPower = value }
                if tag >> 3 == 15 { batteryState = value }
            case 1:
                guard bytes.count - index >= 8 else { return nil }
                if tag >> 3 == 7 {
                    let bits = (0..<8).reduce(UInt64(0)) { $0 | (UInt64(bytes[index + $1]) << ($1 * 8)) }
                    percent = Double(bitPattern: bits)
                }
                index += 8
            case 2:
                guard let length = varint(), length <= UInt64(bytes.count - index) else { return nil }; index += Int(length)
            case 5: guard bytes.count - index >= 4 else { return nil }; index += 4
            default: return nil
            }
        }
    }
    var level: Double {
        guard batteryState != 3, let percent, percent.isFinite, percent >= 0 else { return -1 }
        return min(percent / 100, 1)
    }
    var onBattery: Bool { batteryState != 3 && (externalPower == 2 || batteryState == 2) }
}

private func supply() -> PowerSupply? {
    guard let bytes = query(.system, { try await powerd.call($0, "GetPowerSupplyProperties").first?.byteValues }) ?? nil else { return nil }
    return PowerSupply(bytes)
}
private func setting(_ key: String) -> Argument? {
    query(.session) { try await settings.call($0, "Read", [.string("org.freedesktop.appearance"), .string(key)]).first?.unwrapped } ?? nil
}

func hasService(_ bus: DBusBusType, _ name: String) -> Bool {
    query(bus) { connection in
        if try await connection.nameHasOwner(DBusBusName(rawValue: name)!) { return true }
        return try await connection.listActivatableNames().contains(name)
    } ?? false
}

private actor DesktopSession {
    private var connection: DBusConnection?
    private var notificationIDs: [String: UInt32] = [:]
    private var cookies: Set<UInt32> = []
    private var listener: Task<Void, Never>?
    private let event: @Sendable (String, String?, Bool) -> Void
    init(event: @escaping @Sendable (String, String?, Bool) -> Void) { self.event = event }
    private func bus() async throws -> DBusConnection {
        if let connection, await connection.isConnected { return connection }
        let connection = try await DBusConnection.connect(to: .session)
        let stream = try await connection.signals(matching: .signal(interface: notifications.interface, path: notifications.path))
        listener = Task { [weak self] in for await signal in stream { await self?.signal(signal) } }
        self.connection = connection
        return connection
    }
    private func signal(_ signal: DBusMessage) async {
        guard let connection, signal.sender == (try? await connection.getNameOwner(notifications.destination)) else { return }
        guard let id = signal.arguments.first?.integer,
              let identifier = notificationIDs.first(where: { Int($0.value) == id })?.key else { return }
        if signal.member?.rawValue == "ActionInvoked" { event(identifier, signal.arguments.dropFirst().first?.text, false) }
        if signal.member?.rawValue == "NotificationClosed" { notificationIDs[identifier] = nil; event(identifier, nil, true) }
    }
    func show(_ id: String, _ title: String, _ body: String, _ actions: [String], _ timeout: Int32) async throws {
        let connection = try await bus()
        let reply = try await notifications.call(connection, "Notify", [.string("Tunki"), .uint32(notificationIDs[id] ?? 0), .string(""), .string(title), .string(body), .strings(actions), .properties([:]), .int32(timeout)])
        guard let value = reply.first?.integer, let native = UInt32(exactly: value) else { throw ServiceError.unavailable }
        notificationIDs[id] = native
    }
    func close(_ id: String) async {
        guard let connection, let native = notificationIDs[id] else { return }
        _ = try? await notifications.call(connection, "CloseNotification", [.uint32(native)])
    }
    func inhibit(_ reason: String) async throws -> UInt32 {
        let connection = try await bus()
        guard let result = try await screensaver.call(connection, "Inhibit", [.string("Tunki"), .string(reason)]).first?.integer, let cookie = UInt32(exactly: result) else { throw ServiceError.unavailable }
        cookies.insert(cookie); return cookie
    }
    func uninhibit(_ cookie: UInt32) async {
        if let connection, cookies.remove(cookie) != nil { _ = try? await screensaver.call(connection, "UnInhibit", [.uint32(cookie)]) }
    }
    func shutdown() async {
        for cookie in cookies { await uninhibit(cookie) }
        listener?.cancel(); listener = nil
        if let connection { await connection.close() }
        connection = nil; notificationIDs.removeAll(); cookies.removeAll()
    }
}

private final class DesktopProvider: @unchecked Sendable {
    let jobs = ServiceJobs()
    let loop = PALLoop(TKPChromeOSGetInterface(UInt32(kTKPVersion))!)
    private var handler: TKPDesktopHandler?
    private var monitors: [UUID] = []
    private var generation: UInt64 = 0
    lazy var session = DesktopSession { [weak self] identifier, action, closed in self?.loop.post { self?.notification(identifier, action, closed) } }
    func start(_ pointer: UnsafePointer<TKPDesktopHandler>?) -> TKPStatus {
        guard let pointer, pointer.pointee.size >= MemoryLayout<TKPDesktopHandler>.size else { return .invalid }
        stop(); handler = pointer.pointee
        let current = generation
        monitors.append(jobs.start { [self] in
            try? await withConnection(.system) { connection in
                let signals = try await connection.signals(interface: powerd.interface, path: powerd.path, sender: try await connection.getNameOwner(powerd.destination))
                for await signal in signals {
                    let name = signal.member?.rawValue
                    guard name == "SuspendImminent" || name == "SuspendDone" else { continue }
                    loop.post { if self.generation == current, let h = self.handler { h.sleepChanged?(h.context, name == "SuspendImminent") } }
                }
            }
        })
        monitors.append(jobs.start { [self] in
            try? await withConnection(.session) { connection in
                let signals = try await connection.signals(interface: settings.interface, member: DBusMember(rawValue: "SettingChanged"), sender: try await connection.getNameOwner(settings.destination))
                for await signal in signals where signal.arguments.first?.text == "org.freedesktop.appearance" {
                    loop.post { if self.generation == current, let h = self.handler { h.appearanceChanged?(h.context) } }
                }
            }
        })
        return .success
    }
    func stop() { generation &+= 1; handler = nil; monitors.forEach(jobs.cancel); monitors.removeAll() }
    private func notification(_ identifier: String, _ action: String?, _ closed: Bool) {
        guard let handler else { return }
        identifier.withCString { id in
            if closed { handler.notificationClosed?(handler.context, id) }
            else if let action, action != "default" { action.withCString { handler.notificationActivated?(handler.context, id, $0) } }
            else { handler.notificationActivated?(handler.context, id, nil) }
        }
    }
    func shutdown() { stop(); let session = self.session; _ = bounded { await session.shutdown(); return true }; jobs.cancelAll(); loop.clear() }
    func dialog(_ request: UInt64, _ title: String, _ options: [String: Argument], _ save: Bool) -> TKPStatus {
        guard handler != nil else { return .invalid }
        let current = generation
        jobs.start { [self] in
            let paths = try? await withConnection(.session) { connection in
                let token = "tkp_" + UUID().uuidString.replacingOccurrences(of: "-", with: "")
                guard let unique = await connection.uniqueName?.rawValue else { throw ServiceError.unavailable }
                let sender = unique.dropFirst().replacingOccurrences(of: ".", with: "_")
                let path = DBusObjectPath(rawValue: "/org/freedesktop/portal/desktop/request/\(sender)/\(token)")!
                let signal = try await connection.signals(interface: DBusInterface(rawValue: "org.freedesktop.portal.Request")!, member: DBusMember(rawValue: "Response"), path: path)
                var options = options; options["handle_token"] = .string(token)
                let ep = Endpoint(portal, portalPath, "org.freedesktop.portal.FileChooser")
                let reply = try await ep.call(connection, save ? "SaveFile" : "OpenFile", [.string(""), .string(title), .properties(options)])
                guard reply.first?.path == path else { throw ServiceError.unavailable }
                for await message in signal {
                    guard message.sender == (try? await connection.getNameOwner(DBusBusName(rawValue: portal)!)) else { continue }
                    guard let status = message.arguments.first?.integer else { throw ServiceError.unavailable }
                    if status == 1 { return [String]() }
                    guard status == 0 else { throw ServiceError.unavailable }
                    return message.arguments.dropFirst().first?.properties["uris"]?.array.compactMap { $0.text.flatMap(URL.init(string:)).map { $0.isFileURL ? $0.path : $0.absoluteString } } ?? []
                }
                throw ServiceError.unavailable
            }
            loop.post {
                guard self.generation == current, let h = self.handler else { return }
                let strings = (paths ?? []).map { strdup($0) }; defer { strings.forEach { free($0) } }
                strings.map { $0.map { UnsafePointer($0) } }.withUnsafeBufferPointer { h.dialogFinished?(h.context, request, $0.baseAddress, $0.count, paths == nil ? .unavailable : .success) }
            }
        }
        return .success
    }
}
private let desktop = DesktopProvider()
func shutdownDesktop() { desktop.shutdown() }

func chromeDesktopTable() -> UnsafePointer<TKPDesktopInterface> {
    var value = TKPDesktopInterface()
    value.size = UInt32(MemoryLayout<TKPDesktopInterface>.size); value.version = UInt32(kTKPDesktopVersion)
    value.start = { desktop.start($0) }; value.stop = { desktop.stop() }
    value.onBattery = { supply()?.onBattery ?? false }
    value.batteryLevel = { supply()?.level ?? -1 }
    if hasService(.session, portal) {
        value.colorScheme = { switch setting("color-scheme")?.integer { case 1: return .dark; case 2: return .light; default: return .noPreference } }
        value.prefersHighContrast = { setting("contrast")?.integer == 1 }
        value.openURL = { url in
            guard let url else { return .invalid }; let string = String(cString: url)
            return query(.session) { connection in _ = try await Endpoint(portal, portalPath, "org.freedesktop.portal.OpenURI").call(connection, "OpenURI", [.string(""), .string(string), .properties([:])]); return true } == true ? .success : .unavailable
        }
        value.openFileDialog = { request, _, title, types, count, multiple, directories in
            guard count >= 0, count == 0 || types != nil else { return .invalid }
            var options: [String: Argument] = ["multiple": .boolean(multiple), "directory": .boolean(directories)]
            if count > 0, let types {
                let filters = (0..<count).compactMap { types[$0].map { String(cString: $0) } }.map { pattern in
                    Argument.struct(.init([.string(pattern), .array(.init(type: DBusSignature(rawValue: "(us)")!.first!, [.struct(.init([.uint32(0), .string(pattern)])!)])!)])!)
                }
                options["filters"] = .array(.init(type: DBusSignature(rawValue: "(sa(us))")!.first!, filters)!)
            }
            return desktop.dialog(request, title.map { String(cString: $0) } ?? "Open", options, false)
        }
        value.saveFileDialog = { request, _, title, name in
            var options: [String: Argument] = [:]
            if let name { options["current_name"] = .string(String(cString: name)) }
            return desktop.dialog(request, title.map { String(cString: $0) } ?? "Save", options, true)
        }
    }
    if hasService(.session, notifications.destination.rawValue) {
        value.showNotification = { notification in
            guard let notification, notification.pointee.size >= MemoryLayout<TKPNotification>.size, let identifier = notification.pointee.identifier else { return .invalid }
            let value = notification.pointee, id = String(cString: identifier), title = value.title.map { String(cString: $0) } ?? "", body = value.body.map { String(cString: $0) } ?? ""
            guard value.actionCount >= 0, value.actionCount <= Int.max / 2, value.actionCount == 0 || value.actions != nil else { return .invalid }
            let actions = (0..<(value.actionCount * 2)).compactMap { value.actions![$0].map { String(cString: $0) } }
            let timeout = value.timeout.isFinite && value.timeout > 0 ? Int32(min(value.timeout * 1000, Double(Int32.max))) : -1
            let session = desktop.session
            return bounded { try await session.show(id, title, body, actions, timeout); return true } == true ? .success : .unavailable
        }
        value.closeNotification = { id in guard let id else { return }; let identifier = String(cString: id), session = desktop.session; _ = bounded { await session.close(identifier); return true } }
    }
    if hasService(.session, screensaver.destination.rawValue) {
        value.inhibit = { what, reason, token in
            guard let token, !what.contains(.sleep) else { return .unsupported }
            let reason = reason.map { String(cString: $0) } ?? "Tunki", session = desktop.session
            guard let cookie = bounded({ try await session.inhibit(reason) }) else { return .unavailable }; token.pointee = UInt64(cookie); return .success
        }
        value.uninhibit = { token in guard let cookie = UInt32(exactly: token) else { return }; let session = desktop.session; _ = bounded { await session.uninhibit(cookie); return true } }
    }
    return table(value)
}
#endif
