#if ChromeOS
import CTKP
import DBus
import Foundation
import TKPLinuxDBus

// A custom image can supply an application-isolated Secret Service instance.
// The image is responsible for authenticating callers, access control and
// encryption at rest (e.g. a key protected by the user's Chaps token).
// A generic shared session keyring is not necessarily application-isolated.
private enum Secrets {
    static let app = ProcessInfo.processInfo.environment["TKP_CHROMEOS_DESKTOP_ID"]
    static let serviceName = ProcessInfo.processInfo.environment["TKP_CHROMEOS_SECRET_SERVICE"]
    static func endpoint(_ path: DBusObjectPath, _ interface: String) -> Endpoint {
        Endpoint(serviceName!, path, "org.freedesktop.Secret.\(interface)")
    }
    static var service: Endpoint { endpoint(DBusObjectPath(rawValue: "/org/freedesktop/secrets")!, "Service") }
    static func attributes(_ domain: String, _ account: String) -> Argument {
        let values = ["application": app!, "service": domain, "account": account]
        return .dictionary(.init(keyType: .string, valueType: .string, values.map { .init(key: .string($0.key), value: .string($0.value)) })!)
    }
    static func collection(_ connection: DBusConnection) async throws -> Endpoint {
        guard let path = try await service.call(connection, "ReadAlias", [.string("default")]).first?.path, path.rawValue != "/" else { throw ServiceError.unavailable }
        return endpoint(path, "Collection")
    }
    static func find(_ connection: DBusConnection, _ collection: Endpoint, _ attributes: Argument) async throws -> [DBusObjectPath] {
        try await collection.call(connection, "SearchItems", [attributes]).first?.array.compactMap(\.path) ?? []
    }
    static func session<T: Sendable>(_ connection: DBusConnection, _ operation: (DBusObjectPath) async throws -> T) async throws -> T {
        // The private authenticated session bus carries the Secret Service
        // protocol's plain session; the service handles encryption at rest.
        let reply = try await service.call(connection, "OpenSession", [.string("plain"), .variant(.init(.string("")))])
        guard reply.count == 2, let path = reply[1].path, path.rawValue != "/" else { throw ServiceError.unavailable }
        do {
            let result = try await operation(path)
            _ = try? await endpoint(path, "Session").call(connection, "Close")
            return result
        } catch { _ = try? await endpoint(path, "Session").call(connection, "Close"); throw error }
    }
    static func set(_ domain: String, _ account: String, _ bytes: [UInt8]) async throws {
        try await withConnection(.session) { connection in
            let collection = try await collection(connection)
            let attributes = attributes(domain, account)
            try await session(connection) { session in
                let value = Argument.struct(.init([.objectPath(session), .bytes([]), .bytes(bytes), .string("application/octet-stream")])!)
                let properties = Argument.properties(["org.freedesktop.Secret.Item.Label": .string(domain), "org.freedesktop.Secret.Item.Attributes": attributes])
                let reply = try await collection.call(connection, "CreateItem", [properties, value, .boolean(true)])
                guard reply.count == 2, reply[0].path?.rawValue != "/", reply[1].path?.rawValue == "/" else { throw ServiceError.unavailable }
            }
        }
    }
    static func copy(_ domain: String, _ account: String) async throws -> [UInt8]? {
        try await withConnection(.session) { connection in
            let collection = try await collection(connection)
            let items = try await find(connection, collection, attributes(domain, account))
            if items.isEmpty { return nil }
            guard items.count == 1 else { throw ServiceError.unavailable }
            return try await session(connection) { session in
                let item = endpoint(items[0], "Item")
                let reply = try await item.call(connection, "GetSecret", [.objectPath(session)])
                guard case .struct(let value)? = reply.first, value.count == 4, value[0].path == session else { throw ServiceError.unavailable }
                return value[2].byteValues
            }
        }
    }
    static func remove(_ domain: String, _ account: String) async throws {
        try await withConnection(.session) { connection in
            let collection = try await collection(connection)
            for item in try await find(connection, collection, attributes(domain, account)) {
                guard try await endpoint(item, "Item").call(connection, "Delete").first?.path?.rawValue == "/" else { throw ServiceError.unavailable }
            }
        }
    }
}

func chromeSecretsTable() -> UnsafePointer<TKPSecretsInterface>? {
    guard let service = Secrets.serviceName, !service.isEmpty, DBusBusName(rawValue: service) != nil,
          let app = Secrets.app, !app.isEmpty, hasService(.session, service) else { return nil }
    var value = TKPSecretsInterface()
    value.size = UInt32(MemoryLayout<TKPSecretsInterface>.size); value.version = UInt32(kTKPSecretsVersion)
    value.set = { service, account, bytes, length in
        guard let service, let account, length >= 0, length == 0 || bytes != nil else { return .invalid }
        let domain = String(cString: service), accountName = String(cString: account)
        let data = length == 0 ? [] : Array(UnsafeRawBufferPointer(start: bytes, count: length))
        return bounded { try await Secrets.set(domain, accountName, data); return true } == true ? .success : .unavailable
    }
    value.copy = { service, account, bytes, length, found in
        guard let service, let account, let bytes, let length, let found else { return .invalid }
        bytes.pointee = nil; length.pointee = 0; found.pointee = false
        let domain = String(cString: service), accountName = String(cString: account)
        guard let result = bounded({ try await Secrets.copy(domain, accountName) }) else { return .unavailable }
        guard let data = result else { return .success }
        guard let buffer = malloc(max(data.count, 1)) else { return .noMemory }
        if !data.isEmpty { data.withUnsafeBytes { _ = memcpy(buffer, $0.baseAddress!, data.count) } }
        bytes.pointee = buffer; length.pointee = data.count; found.pointee = true; return .success
    }
    value.remove = { service, account in
        guard let service, let account else { return .invalid }
        let domain = String(cString: service), accountName = String(cString: account)
        return bounded { try await Secrets.remove(domain, accountName); return true } == true ? .success : .unavailable
    }
    return table(value)
}
#endif
