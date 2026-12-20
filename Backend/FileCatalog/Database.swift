#if FileAccess
import Foundation
import SQLite

/// A connection confined to a serial worker (or used synchronously before it starts).
final class Database {
    let connection: Connection
    init(directory: String, application: String) throws {
        guard !application.isEmpty, directory.hasPrefix("/") else { throw AccessFailure(.invalid) }
        let store = URL(fileURLWithPath: directory, isDirectory: true).appendingPathComponent("tunki-pal", isDirectory: true)
        try FileManager.default.createDirectory(at: store, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        // The application identity cannot introduce a path separator or alias another application.
        let name = application.utf8.map { String(format: "%02x", $0) }.joined()
        guard name.utf8.count <= 200 else { throw AccessFailure(.invalid) }
        let path = store.appendingPathComponent(name + ".sqlite").path
        connection = try Connection(path: path)
        try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: path)
        connection.setBusyTimeout(5000)
        try connection.run("PRAGMA journal_mode=WAL")
        try connection.run("PRAGMA foreign_keys=ON")
        try connection.run("CREATE TABLE IF NOT EXISTS grants (id TEXT PRIMARY KEY, path TEXT NOT NULL, anchor TEXT NOT NULL, device TEXT NOT NULL, inode TEXT NOT NULL, directory INTEGER NOT NULL, access INTEGER NOT NULL, implicit INTEGER NOT NULL)")
    }

    func run(_ sql: String, _ bindings: [Binding?] = []) throws { try connection.run(sql, bindings) }
    func rows(_ sql: String, _ bindings: [Binding?] = []) throws -> [[Binding?]] {
        let statement = try connection.prepare(sql, bindings)
        var result: [[Binding?]] = []
        while let row = try statement.failableNext() { result.append(row) }
        return result
    }
    func scalar(_ sql: String, _ bindings: [Binding?] = []) throws -> Binding? {
        try connection.scalar(sql, bindings)
    }
}
#endif
