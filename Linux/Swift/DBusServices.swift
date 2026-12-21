#if DBus
import DBus
import Foundation
import CTKP
import TKPLinuxCore
import TKPLinuxDBus

private typealias Argument = DBusMessageArgument

private extension Argument {
    var unwrapped: Argument {
        if case .variant(let value) = self { return value.element.unwrapped }
        return self
    }
    var text: String? { if case .string(let value) = unwrapped { return value }; return nil }
    var path: String? { if case .objectPath(let value) = unwrapped { return value.rawValue }; return nil }
    var number: UInt32? { if case .uint32(let value) = unwrapped { return value }; return nil }
    var bool: Bool? { if case .boolean(let value) = unwrapped { return value }; return nil }
}

private func portalSetting(_ key: String) -> Argument? {
    query(.session) { connection in
        let reply = try await connection.callMethod(
            destination: DBusBusName(rawValue: "org.freedesktop.portal.Desktop")!,
            path: DBusObjectPath(rawValue: "/org/freedesktop/portal/desktop")!,
            interface: DBusInterface(rawValue: "org.freedesktop.portal.Settings")!,
            method: DBusMember(rawValue: "Read")!, arguments: [.string("org.freedesktop.appearance"), .string(key)])
        return reply.first?.unwrapped
    } ?? nil
}

private func colorScheme() -> TKPColorScheme {
    switch portalSetting("color-scheme")?.number {
    case 1: return .dark
    case 2: return .light
    default: return .noPreference
    }
}

private func highContrast() -> Bool { portalSetting("contrast")?.number == 1 }

private func onBattery() -> Bool {
    query(.system) { connection in
        try await connection.getProperty(destination: DBusBusName(rawValue: "org.freedesktop.UPower")!,
            path: DBusObjectPath(rawValue: "/org/freedesktop/UPower")!,
            interface: DBusInterface(rawValue: "org.freedesktop.UPower")!, name: "OnBattery").bool ?? false
    } ?? false
}

private func batteryLevel() -> Double {
    query(.system) { connection in
        let service = DBusBusName(rawValue: "org.freedesktop.UPower")!
        let device = DBusObjectPath(rawValue: "/org/freedesktop/UPower/devices/DisplayDevice")!
        let interface = DBusInterface(rawValue: "org.freedesktop.UPower.Device")!
        let properties = try await connection.getAllProperties(destination: service, path: device, interface: interface)
        guard properties["IsPresent"]?.bool == true, case .double(let percent)? = properties["Percentage"] else { return -1 }
        return min(1, max(0, percent / 100))
    } ?? -1
}

private enum NM {
    static let service = DBusBusName(rawValue: "org.freedesktop.NetworkManager")!
    static let root = DBusObjectPath(rawValue: "/org/freedesktop/NetworkManager")!
    static let manager = DBusInterface(rawValue: "org.freedesktop.NetworkManager")!
    static let device = DBusInterface(rawValue: "org.freedesktop.NetworkManager.Device")!
    static let wireless = DBusInterface(rawValue: "org.freedesktop.NetworkManager.Device.Wireless")!
    static let accessPoint = DBusInterface(rawValue: "org.freedesktop.NetworkManager.AccessPoint")!

    struct Device: Sendable {
        let path: DBusObjectPath
        let name: String
        let address: String?
    }

    static func devices(_ connection: DBusConnection) async throws -> [Device] {
        let reply = try await connection.callMethod(destination: service, path: root, interface: manager,
                                                    method: DBusMember(rawValue: "GetAllDevices")!)
        guard case .array(let paths)? = reply.first else { return [] }
        var result: [Device] = []
        for case .objectPath(let path) in paths {
            let properties = try await connection.getAllProperties(destination: service, path: path, interface: device)
            guard properties["DeviceType"]?.number == 2, let name = properties["Interface"]?.text else { continue }
            result.append(Device(path: path, name: name, address: properties["HwAddress"]?.text))
        }
        return result.sorted { $0.name < $1.name }
    }

    static func power(_ connection: DBusConnection) async throws -> Bool {
        try await connection.getProperty(destination: service, path: root, interface: manager, name: "WirelessEnabled").bool ?? false
    }
}

private func interfaceNames(_ out: UnsafeMutablePointer<UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?>?) -> Int {
    guard let out, let devices = query(.system, { try await NM.devices($0) }), !devices.isEmpty,
          let storage = calloc(devices.count, MemoryLayout<UnsafeMutablePointer<CChar>?>.stride) else { return 0 }
    let names = storage.assumingMemoryBound(to: Optional<UnsafeMutablePointer<CChar>>.self)
    for (index, device) in devices.enumerated() {
        guard let name = strdup(device.name) else {
            for previous in 0..<index { free(names[previous]) }
            free(storage)
            return 0
        }
        names[index] = name
    }
    out.pointee = names
    return devices.count
}

private func hardwareAddress(_ interface: UnsafePointer<CChar>?) -> UnsafeMutablePointer<CChar>? {
    guard let interface else { return nil }
    let name = String(cString: interface)
    let address = query(.system) { connection in
        try await NM.devices(connection).first { $0.name == name }?.address
    } ?? nil
    return address.flatMap { strdup($0) }
}

private func wifiPower(_ interface: UnsafePointer<CChar>?) -> Bool {
    guard let interface else { return false }
    let name = String(cString: interface)
    return query(.system) { connection in
        guard try await NM.devices(connection).contains(where: { $0.name == name }) else { return false }
        return try await NM.power(connection)
    } ?? false
}

private func setWiFiPower(_ interface: UnsafePointer<CChar>?, _ on: Bool) -> TKPStatus {
    guard let interface else { return .invalid }
    let name = String(cString: interface)
    let success = query(.system) { connection in
        guard try await NM.devices(connection).contains(where: { $0.name == name }) else { return false }
        try Task.checkCancellation()
        try await connection.setProperty(destination: NM.service, path: NM.root, interface: NM.manager,
                                         name: "WirelessEnabled", value: .boolean(on))
        return true
    } ?? false
    return success ? .success : .unavailable
}

private struct Network: Sendable {
    var ssid: String
    var bssid: String
    var rssi: Int32
    var channel: UInt32
    var band: TKPWiFiBand
    var security: TKPWiFiSecurity
}

private func currentNetwork(_ interface: UnsafePointer<CChar>?, _ network: UnsafeMutablePointer<TKPWiFiNetwork>?,
                            _ ssid: UnsafeMutablePointer<CChar>?, _ ssidCapacity: Int,
                            _ bssid: UnsafeMutablePointer<CChar>?, _ bssidCapacity: Int) -> Bool {
    guard let interface, let network, network.pointee.size >= MemoryLayout<TKPWiFiNetwork>.size,
          let ssid, let bssid, ssidCapacity > 0, bssidCapacity > 0 else { return false }
    let name = String(cString: interface)
    let value: Network? = query(.system) { connection -> Network? in
        guard let device = try await NM.devices(connection).first(where: { $0.name == name }),
              let path = try await connection.getProperty(destination: NM.service, path: device.path,
                                                          interface: NM.wireless, name: "ActiveAccessPoint").path,
              path != "/", let ap = DBusObjectPath(rawValue: path) else { return nil }
        let properties = try await connection.getAllProperties(destination: NM.service, path: ap, interface: NM.accessPoint)
        guard case .array(let bytes)? = properties["Ssid"], let address = properties["HwAddress"]?.text else { return nil }
        let name = String(decoding: bytes.compactMap { if case .byte(let byte) = $0 { return byte }; return nil }, as: UTF8.self)
        let frequency = properties["Frequency"]?.number ?? 0
        let strength: UInt8 = { if case .byte(let strength)? = properties["Strength"] { return strength }; return 0 }()
        let flags = properties["Flags"]?.number ?? 0
        let wpa = properties["WpaFlags"]?.number ?? 0
        let rsn = properties["RsnFlags"]?.number ?? 0
        let band: TKPWiFiBand
        let channel: UInt32
        switch frequency {
        case 2484: band = .band2GHz; channel = 14
        case 2412...2472: band = .band2GHz; channel = (frequency - 2407) / 5
        case 5000...5895: band = .band5GHz; channel = (frequency - 5000) / 5
        case 5935: band = .band6GHz; channel = 2
        case 5955...7115: band = .band6GHz; channel = (frequency - 5950) / 5
        default: band = .bandUnknown; channel = 0
        }
        let security: TKPWiFiSecurity
        if (wpa | rsn) & 0x200 != 0 { security = .enterprise }
        else if rsn & 0x400 != 0 { security = .wpa3Personal }
        else if rsn != 0 { security = .wpa2Personal }
        else if wpa != 0 { security = .wpaPersonal }
        else { security = flags & 1 != 0 ? TKPWiFiSecurity(rawValue: 1)! : .open }
        // NetworkManager supplies signal quality (0...100); approximate dBm.
        return Network(ssid: name, bssid: address, rssi: Int32(strength) / 2 - 100,
                       channel: channel, band: band, security: security)
    } ?? nil
    guard let value, value.ssid.utf8.count < ssidCapacity, value.bssid.utf8.count < bssidCapacity else { return false }
    _ = value.ssid.withCString { strcpy(ssid, $0) }
    _ = value.bssid.withCString { strcpy(bssid, $0) }
    network.pointee = TKPWiFiNetwork(size: UInt32(MemoryLayout<TKPWiFiNetwork>.size), ssid: UnsafePointer(ssid),
                                    bssid: UnsafePointer(bssid), rssi: value.rssi, channel: value.channel,
                                    band: value.band, security: value.security)
    return true
}

// The handler is read and written only on the loop's thread.
private var desktopHandler = TKPDesktopHandler()
private let desktopLoop = PALLoop(TKPLinuxGetInterface(UInt32(kTKPVersion))!)

private func applicationID() -> String {
    if let copy = TKPLinuxCopyApplicationId() {
        defer { free(copy) }
        return String(cString: copy)
    }
    return ProcessInfo.processInfo.processName
}

private let launcher = LauncherEntry(applicationID: { applicationID() }, chosen: { tag in
    desktopLoop.post { desktopHandler.menuItemChosen?(desktopHandler.context, kTKPMenuDock, tag) }
}, willOpen: {
    _ = await desktopLoop.response { desktopHandler.dockMenuWillOpen?(desktopHandler.context) }
})

private func startDesktop(_ handler: UnsafePointer<TKPDesktopHandler>?) -> TKPStatus {
    guard let handler, handler.pointee.size >= UInt32(MemoryLayout<UInt32>.size) else { return .invalid }
    var copy = TKPDesktopHandler()
    withUnsafeMutableBytes(of: &copy) { buffer in
        buffer.baseAddress!.copyMemory(from: UnsafeRawPointer(handler), byteCount: min(buffer.count, Int(handler.pointee.size)))
    }
    desktopHandler = copy
    return .success
}

/// The launcher shows counts only: a label that is a whole number becomes the count.
private func setBadge(_ label: UnsafePointer<CChar>?) -> TKPStatus {
    guard let label, label.pointee != 0 else { launcher.setCount(nil); return .success }
    let text = String(cString: label)
    guard text.utf8.allSatisfy({ $0 >= UInt8(ascii: "0") && $0 <= UInt8(ascii: "9") }), let count = Int64(text) else {
        launcher.setCount(nil)
        return .unsupported
    }
    launcher.setCount(count)
    return .success
}

private func dockEntries(_ items: UnsafePointer<TKPMenuItem>?, _ count: Int, depth: Int) -> [DockMenuEntry]? {
    guard count >= 0, count <= 1024, depth < 16 else { return nil }
    guard count > 0 else { return [] }
    guard let items else { return nil }
    var entries: [DockMenuEntry] = []
    for index in 0..<count {
        let item = items[index]
        guard Int(item.size) >= MemoryLayout<TKPMenuItem>.size,
              let children = dockEntries(item.children, item.childCount, depth: depth + 1) else { return nil }
        entries.append(DockMenuEntry(tag: item.tag, title: item.title.map { String(cString: $0) } ?? "", enabled: item.enabled,
                                     checked: item.checked, separator: item.separator, children: children))
    }
    return entries
}

// The C tables have process lifetime and contain C-callable Swift functions.
private let desktopTable: UnsafePointer<TKPDesktopInterface> = {
    let table = UnsafeMutablePointer<TKPDesktopInterface>.allocate(capacity: 1)
    var value = TKPDesktopInterface()
    value.size = UInt32(MemoryLayout<TKPDesktopInterface>.size)
    value.version = UInt32(kTKPDesktopDockVersion)
    value.start = { startDesktop($0) }
    value.stop = { desktopLoop.clear(); desktopHandler = TKPDesktopHandler() }
    value.colorScheme = { colorScheme() }
    value.prefersHighContrast = { highContrast() }
    value.onBattery = { onBattery() }
    value.batteryLevel = { batteryLevel() }
    // Of the menus, only the dock tile's has a service: com.canonical.dbusmenu, named by the launcher entry.
    value.setMenu = { menu, items, count in
        guard menu == kTKPMenuDock else { return .unsupported }
        guard let entries = dockEntries(items, count, depth: 0) else { return .invalid }
        launcher.setMenu(entries)
        return .success
    }
    value.setBadge = { setBadge($0) }
    value.requestAttention = { kind, token in
        guard let token, kind == .informational || kind == .critical else { return .invalid }
        token.pointee = launcher.requestAttention(critical: kind == .critical)
        return .success
    }
    value.cancelAttention = { launcher.cancelAttention($0) }
    // The launcher entry has no field for a picture, so setDockPicture stays null.
    table.initialize(to: value)
    return UnsafePointer(table)
}()

private let wifiTable: UnsafePointer<TKPWiFiInterface> = {
    let table = UnsafeMutablePointer<TKPWiFiInterface>.allocate(capacity: 1)
    var value = TKPWiFiInterface()
    value.size = UInt32(MemoryLayout<TKPWiFiInterface>.offset(of: \TKPWiFiInterface.joinWithMode)!)
    value.version = UInt32(kTKPWiFiVersion)
    value.interfaceNames = { interfaceNames($0) }
    value.hardwareAddress = { hardwareAddress($0) }
    value.power = { wifiPower($0) }
    value.setPower = { setWiFiPower($0, $1) }
    value.currentNetwork = { currentNetwork($0, $1, $2, $3, $4, $5) }
    table.initialize(to: value)
    return UnsafePointer(table)
}()

private let installed: Void = {
    var extensions = TKPLinuxExtensions()
    extensions.desktop = desktopTable
    extensions.wifi = wifiTable
    extensions.bluetooth = installBluetooth(TKPLinuxGetInterface(UInt32(kTKPVersion))!, preferFloss: false)
    extensions.shutdown = { shutdownBluetooth(); launcher.shutdown() }
    TKPLinuxSetExtensions(&extensions)
}()
func installDBusExtensions() { _ = installed }
#endif
