#if FileAccess
import CTKP
import Foundation
import SQLite
#if os(Linux)
import Glibc
#else
import Darwin
#endif

final class GrantStore {
    let database: Database
    private var temporary: [String: Grant] = [:]
    init(database: Database) { self.database = database }

    func issue(path rawPath: String, access requested: TKPFileAccess, directory: Bool, save: Bool = false, implicit: Bool = false) throws -> Grant {
        let path = try filePath(rawPath)
        let anchor: String
        let authorized: String
        if directory {
            anchor = try canonicalPath(path)
            authorized = anchor
        } else if save {
            guard nameIsValid(leafName(path)) else { throw AccessFailure(.invalid) }
            anchor = try canonicalPath(parentPath(path))
            authorized = joined(anchor, leafName(path))
        } else {
            authorized = try canonicalPath(path)
            anchor = parentPath(authorized)
        }
        let parent = try openDirectory(anchor)
        let info = try descriptorInfo(parent.fd)
        var access = requested.intersection([.read, .write])
        if access.isEmpty { access = .read }
        if access.contains(.write) && !FileManager.default.isWritableFile(atPath: save ? anchor : authorized) { access.remove(.write) }
        if access.contains(.read) && !save && !FileManager.default.isReadableFile(atPath: authorized) { access.remove(.read) }
        guard !access.isEmpty else { throw AccessFailure(.denied) }
        access.insert(.persistable)
        if directory { access.insert(.descendants) }
        let id = implicit ? "standard:" + authorized : UUID().uuidString
        var grant = Grant(id: id, path: authorized, anchor: anchor, device: String(info.st_dev), inode: String(info.st_ino),
                          directory: directory, access: access, implicit: implicit)
        if !directory && !save {
            let item = try grant.openItem(authorized, flags: O_RDONLY)
            guard isRegular(try descriptorInfo(item.fd)) else { throw AccessFailure(.invalid) }
        }
        if implicit { grant.access.insert(.persistent); try store(grant) }
        else { temporary[id] = grant }
        return grant
    }

    private func store(_ grant: Grant) throws {
        try database.run("INSERT OR REPLACE INTO grants VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
                         [.text(grant.id), .text(grant.path), .text(grant.anchor), .text(grant.device), .text(grant.inode),
                          .integer(grant.directory ? 1 : 0), .integer(Int64(grant.access.rawValue)), .integer(grant.implicit ? 1 : 0)])
    }

    private func grant(_ row: [Binding?]) -> Grant? {
        guard let id = row[0]?.string, let path = row[1]?.string, let anchor = row[2]?.string,
              let device = row[3]?.string, let inode = row[4]?.string, let directory = row[5]?.integer,
              let access = row[6]?.integer, let implicit = row[7]?.integer else { return nil }
        return Grant(id: id, path: path, anchor: anchor, device: device, inode: inode, directory: directory != 0,
                     access: TKPFileAccess(rawValue: UInt32(access)), implicit: implicit != 0)
    }

    func get(_ id: String) throws -> Grant {
        if let value = temporary[id] { return value }
        guard let row = try database.rows("SELECT * FROM grants WHERE id = ?", [.text(id)]).first,
              let grant = grant(row) else { throw AccessFailure(.denied) }
        return grant
    }

    func all() throws -> [Grant] {
        try database.rows("SELECT * FROM grants ORDER BY id").compactMap(grant) + temporary.values.sorted { $0.id < $1.id }
    }

    func retain(_ reference: Reference) throws -> Grant {
        var grant = try get(reference.grant)
        _ = try grant.verify(reference.url)
        grant.access.insert(.persistent)
        try store(grant)
        temporary.removeValue(forKey: grant.id)
        return grant
    }

    func release(_ reference: Reference) throws {
        let grant = try get(reference.grant)
        _ = try grant.checkedPath(reference.url)
        try database.run("DELETE FROM grants WHERE id = ?", [.text(grant.id)])
        temporary.removeValue(forKey: grant.id)
    }

    func authorized(_ reference: Reference, access: TKPFileAccess) throws -> Grant {
        let grant = try get(reference.grant)
        guard grant.access.isSuperset(of: access) else { throw AccessFailure(.denied) }
        _ = try grant.verify(reference.url)
        return grant
    }

    func info(_ reference: Reference) throws -> FileItem {
        let grant = try authorized(reference, access: [])
        let path = try filePath(reference.url)
        let fd = try grant.openItem(path, flags: O_RDONLY)
        return try fileInfo(grant, path: path, info: descriptorInfo(fd.fd))
    }

    func open(_ reference: Reference, mode: TKPFileMode) throws -> TKPFileDescriptor {
        let access: TKPFileAccess
        let flags: Int32
        switch mode {
        case .read: access = .read; flags = O_RDONLY
        case .write: access = .write; flags = O_WRONLY | O_TRUNC | O_CREAT
        case .readWrite: access = [.read, .write]; flags = O_RDWR
        default: throw AccessFailure(.invalid)
        }
        let grant = try authorized(reference, access: access)
        let fd = try grant.openItem(reference.url, flags: flags)
        let info = try descriptorInfo(fd.fd)
        guard isRegular(info) else { throw AccessFailure(.unsupported) }
        return TKPFileDescriptor(size: UInt32(MemoryLayout<TKPFileDescriptor>.size), descriptor: fd.relinquish(),
                                 offset: 0, length: mode == .read ? Int64(info.st_size) : -1, seekable: lseek(fd.fd, 0, SEEK_CUR) >= 0)
    }
}
#endif
