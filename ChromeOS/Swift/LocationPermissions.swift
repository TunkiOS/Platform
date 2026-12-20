#if ChromeOS
import CTKP
import DBus
import Foundation
import TKPLinuxCore
import TKPLinuxDBus

private enum GeoClue {
    static let name = "org.freedesktop.GeoClue2"
    static let manager = Endpoint(name, DBusObjectPath(rawValue: "/org/freedesktop/GeoClue2/Manager")!, "\(name).Manager")
    static let desktopID = ProcessInfo.processInfo.environment["TKP_CHROMEOS_DESKTOP_ID"]
    static func client(_ connection: DBusConnection, _ accuracy: Double) async throws -> Endpoint {
        guard let desktopID, !desktopID.isEmpty, let path = try await manager.call(connection, "GetClient").first?.path else { throw ServiceError.unavailable }
        let client = Endpoint(name, path, "\(name).Client")
        try await connection.setProperty(destination: client.destination, path: client.path, interface: client.interface, name: "DesktopId", value: .string(desktopID))
        let level: UInt32 = accuracy <= 10 ? 8 : accuracy <= 100 ? 6 : accuracy <= 1000 ? 5 : 4
        try await connection.setProperty(destination: client.destination, path: client.path, interface: client.interface, name: "RequestedAccuracyLevel", value: .uint32(level))
        return client
    }
    static func fix(_ connection: DBusConnection, _ path: DBusObjectPath) async throws -> TKPLocationFix {
        let ep = Endpoint(name, path, "\(name).Location")
        let properties = try await ep.properties(connection)
        func double(_ key: String, _ fallback: Double = -1) -> Double {
            if case .double(let value)? = properties[key], value.isFinite { return value }; return fallback
        }
        let latitude = double("Latitude", .nan), longitude = double("Longitude", .nan)
        guard latitude.isFinite, longitude.isFinite, abs(latitude) <= 90, abs(longitude) <= 180 else { throw ServiceError.unavailable }
        var timestamp = Date().timeIntervalSince1970
        if case .struct(let values)? = properties["Timestamp"], values.count == 2, let seconds = values[0].integer, let micros = values[1].integer { timestamp = Double(seconds) + Double(micros) / 1_000_000 }
        return TKPLocationFix(size: UInt32(MemoryLayout<TKPLocationFix>.size), latitude: latitude, longitude: longitude, altitude: double("Altitude"), accuracy: double("Accuracy"), speed: double("Speed"), course: double("Heading"), timestamp: timestamp)
    }
    static func checkPermission() async -> TKPPermissionStatus {
        do {
            return try await withConnection(.system) { connection in
                let client = try await client(connection, 1000)
                _ = try await client.call(connection, "Start", timeout: .seconds(30))
                _ = try? await client.call(connection, "Stop")
                return .allowed
            }
        } catch let error as DBusError where error.name == .accessDenied || error.name.rawValue.hasSuffix("NotAuthorized") { return .denied }
        catch { return .notDetermined }
    }
}

private final class LocationPermissions: @unchecked Sendable {
    let loop = PALLoop(TKPChromeOSGetInterface(UInt32(kTKPVersion))!)
    let jobs = ServiceJobs()
    let locationAvailable = GeoClue.desktopID != nil && hasService(.system, GeoClue.name)
    private var permissionHandler: TKPPermissionsHandler?
    private var locationHandler: TKPLocationHandler?
    private var status: TKPPermissionStatus = .notDetermined
    private var permissionGeneration: UInt64 = 0
    private var locationGeneration: UInt64 = 0
    private var operation: UUID?
    private var requesting = false
    func permission(_ permission: TKPPermission) -> TKPPermissionStatus {
        switch permission {
        case .location: return locationAvailable ? status : .unsupported
        case .bluetooth:
            guard let table = TKPChromeOSGetInterface(UInt32(kTKPVersion))?.pointee.extension(kTKPBluetoothExtension, 1)?.assumingMemoryBound(to: TKPBluetoothInterface.self) else { return .unsupported }
            switch table.pointee.state() { case .unauthorized: return .denied; case .poweredOff, .poweredOn: return .allowed; case .unsupported: return .unsupported; default: return .notDetermined }
        case .nearbyWiFi: return shillPermission()
        case .notifications: return hasService(.session, "org.freedesktop.Notifications") ? .allowed : .unsupported
        default: return .unsupported
        }
    }
    func startPermissions(_ handler: UnsafePointer<TKPPermissionsHandler>?) -> TKPStatus {
        guard let handler, handler.pointee.size >= MemoryLayout<TKPPermissionsHandler>.size else { return .invalid }
        permissionGeneration &+= 1; permissionHandler = handler.pointee; requesting = false; return .success
    }
    func stopPermissions() { permissionGeneration &+= 1; permissionHandler = nil; requesting = false }
    func request(_ permission: TKPPermission) -> TKPStatus {
        guard permissionHandler != nil else { return .invalid }
        let current = permissionGeneration
        let existing = self.permission(permission)
        if permission == .location && existing == .notDetermined {
            guard !requesting else { return .unavailable }; requesting = true
            jobs.start { [self] in
                let answer = await GeoClue.checkPermission()
                loop.post {
                    guard self.permissionGeneration == current else { return }
                    self.requesting = false; self.status = answer
                    if let handler = self.permissionHandler { handler.statusChanged?(handler.context, permission, answer) }
                }
            }
        } else {
            loop.post { if self.permissionGeneration == current, let handler = self.permissionHandler { handler.statusChanged?(handler.context, permission, existing) } }
        }
        return .success
    }
    func startLocation(_ handler: UnsafePointer<TKPLocationHandler>?) -> TKPStatus {
        guard let handler, handler.pointee.size >= MemoryLayout<TKPLocationHandler>.size else { return .invalid }
        stopUpdates(); locationHandler = handler.pointee; return .success
    }
    func stopLocation() { stopUpdates(); locationHandler = nil }
    func startUpdates(_ accuracy: Double) -> TKPStatus {
        guard locationAvailable, status == .allowed, locationHandler != nil, accuracy.isFinite, accuracy > 0 else { return .unavailable }
        stopUpdates()
        let current = locationGeneration
        operation = jobs.start { [self] in
            do {
                try await withConnection(.system) { connection in
                    let client = try await GeoClue.client(connection, accuracy)
                    let signals = try await connection.signals(interface: client.interface, member: DBusMember(rawValue: "LocationUpdated"), path: client.path, sender: try await connection.getNameOwner(client.destination))
                    _ = try await client.call(connection, "Start", timeout: .seconds(30))
                    do {
                        if let path = try? await connection.getProperty(destination: client.destination, path: client.path, interface: client.interface, name: "Location").path,
                           path.rawValue != "/", let fix = try? await GeoClue.fix(connection, path) {
                            loop.post { if self.locationGeneration == current, let h = self.locationHandler { var value = fix; h.fixUpdated?(h.context, &value) } }
                        }
                        for await signal in signals {
                            try Task.checkCancellation()
                            guard let path = signal.arguments.last?.path, path.rawValue != "/" else { continue }
                            let fix = try await GeoClue.fix(connection, path)
                            loop.post { if self.locationGeneration == current, let h = self.locationHandler { var value = fix; h.fixUpdated?(h.context, &value) } }
                        }
                    } catch { _ = try? await client.call(connection, "Stop"); throw error }
                    _ = try? await client.call(connection, "Stop")
                }
            } catch {
                if !Task.isCancelled { loop.post { if self.locationGeneration == current, let h = self.locationHandler { h.failed?(h.context, .unavailable) } } }
            }
        }
        return .success
    }
    func stopUpdates() {
        locationGeneration &+= 1
        if let operation { jobs.cancel(operation) }; operation = nil
    }
    func shutdown() { stopLocation(); stopPermissions(); jobs.cancelAll(); status = .notDetermined; loop.clear() }
}
private let locationPermissions = LocationPermissions()
func shutdownLocationPermissions() { locationPermissions.shutdown() }
func chromeLocationTable() -> UnsafePointer<TKPLocationInterface>? {
    guard locationPermissions.locationAvailable else { return nil }
    var value = TKPLocationInterface()
    value.size = UInt32(MemoryLayout<TKPLocationInterface>.size); value.version = UInt32(kTKPLocationVersion)
    value.start = { locationPermissions.startLocation($0) }; value.stop = { locationPermissions.stopLocation() }
    value.startUpdates = { locationPermissions.startUpdates($0) }; value.stopUpdates = { locationPermissions.stopUpdates() }
    return table(value)
}
let chromePermissionsTable: UnsafePointer<TKPPermissionsInterface> = {
    var value = TKPPermissionsInterface()
    value.size = UInt32(MemoryLayout<TKPPermissionsInterface>.size); value.version = UInt32(kTKPPermissionsVersion)
    value.start = { locationPermissions.startPermissions($0) }; value.stop = { locationPermissions.stopPermissions() }
    value.status = { locationPermissions.permission($0) }; value.request = { locationPermissions.request($0) }
    return table(value)
}()
#endif
