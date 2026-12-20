import CTKP
#if !hasFeature(Embedded)
import Foundation
#endif

/// What a permission is for.
public enum Permission: Hashable, CaseIterable {
    case location, bluetooth, notifications, camera, microphone, contacts, calendars, photos, motion, localNetwork, nearbyWiFi

    fileprivate var raw: TKPPermission {
        switch self {
        case .location: .location
        case .bluetooth: .bluetooth
        case .notifications: .notifications
        case .camera: .camera
        case .microphone: .microphone
        case .contacts: .contacts
        case .calendars: .calendars
        case .photos: .photos
        case .motion: .motion
        case .localNetwork: .localNetwork
        case .nearbyWiFi: .nearbyWiFi
        }
    }

    fileprivate init(_ raw: TKPPermission) {
        self = Permission.allCases.first { $0.raw == raw } ?? .location
    }
}

/// The answer to a request for a permission.
public enum PermissionStatus: Hashable {
    case notDetermined, denied, allowed
    /// The capability does not exist on this platform.
    case unsupported

    fileprivate init(_ raw: TKPPermissionStatus) {
        switch raw {
        case .allowed: self = .allowed
        case .denied: self = .denied
        case .unsupported: self = .unsupported
        default: self = .notDetermined
        }
    }
}

/// The one place to ask for the person's permission to use a capability. It comes from `CPlatform.permissions()`.
public final class PlatformPermissions {
    fileprivate let table: UnsafePointer<TKPPermissionsInterface>
    fileprivate var handler: ((Permission, PermissionStatus) -> Void)?

    fileprivate init(table: UnsafePointer<TKPPermissionsInterface>) { self.table = table }

    deinit { table.pointee.stop() }

    /// The current answer.
    public func status(of permission: Permission) -> PermissionStatus {
        PermissionStatus(table.pointee.status(permission.raw))
    }

    /// Asks the person if the status is not determined. `handler` is told the answer inside the platform's loop, also when it was already decided, and whenever the person later changes it.
    public func request(_ permission: Permission, handler: @escaping (Permission, PermissionStatus) -> Void) throws(PlatformError) {
        self.handler = handler
        var callbacks = TKPPermissionsHandler(size: UInt32(MemoryLayout<TKPPermissionsHandler>.size), context: Unmanaged.passUnretained(self).toOpaque()) { context, permission, status in
            let owner = Unmanaged<PlatformPermissions>.fromOpaque(context!).takeUnretainedValue()
            owner.handler?(Permission(permission), PermissionStatus(status))
        }
        try table.pointee.start(&callbacks).check()
        try table.pointee.request(permission.raw).check()
    }
}

extension CPlatform {
    /// The platform's permissions; throws `.unsupported` if it has none.
    public func permissions() throws(PlatformError) -> PlatformPermissions {
        PlatformPermissions(table: try requireTable(kTKPPermissionsExtension, kTKPPermissionsVersion, as: TKPPermissionsInterface.self))
    }
}
