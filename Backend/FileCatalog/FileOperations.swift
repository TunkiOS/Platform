#if FileAccess
import CTKP
import TKPFileOS
import Foundation
#if os(Linux)
import Glibc
#else
import Darwin
#endif

struct FileOperation {
    let operation: TKPFileOperation
    let source: Reference?
    let destination: Reference?
    let name: String?
    let access: TKPFileAccess
    let cursor: String?
    let limit: Int

    init?(_ pointer: UnsafePointer<TKPFileRequest>?) {
        guard let pointer, pointer.pointee.size >= MemoryLayout<TKPFileRequest>.size else { return nil }
        let value = pointer.pointee
        operation = value.operation
        source = Reference(value.source)
        destination = Reference(value.destination)
        name = string(value.name)
        access = value.access
        cursor = string(value.cursor)
        limit = value.limit == 0 ? 128 : min(Int(value.limit), 1024)
    }
}

func page<T>(_ values: [T], cursor: String?, limit: Int, revision: Int) throws -> ([T], String?) {
    let offset: Int
    if let cursor {
        let parts = cursor.split(separator: ":")
        guard parts.count == 2, let saved = Int(parts[0]), saved == revision,
              let index = Int(parts[1]), index >= 0, index <= values.count else { throw AccessFailure(.stale) }
        offset = index
    } else { offset = 0 }
    let end = min(values.count, offset + limit)
    return (Array(values[offset..<end]), end < values.count ? "\(revision):\(end)" : nil)
}

extension GrantStore {
    func perform(_ request: FileOperation, work: PendingWork) throws -> FileReply {
        try work.check()
        if request.operation == .grants {
            let items = try all().compactMap { try? info($0.reference()) }
            let (values, cursor) = try page(items, cursor: request.cursor, limit: request.limit,
                                            revision: items.map(\.reference.grant).hashValue)
            return FileReply(items: values, cursor: cursor)
        }
        guard let source = request.source else { throw AccessFailure(.invalid) }
        switch request.operation {
        case .stat: return FileReply(items: [try info(source)])
        case .retain: return FileReply(items: [try info(retain(source).reference(try filePath(source.url)))])
        case .release: try release(source); return FileReply()
        case .list:
            let grant = try authorized(source, access: .read)
            let path = try filePath(source.url)
            let directory = try grant.openItem(path, flags: O_RDONLY | O_DIRECTORY)
            let names = try directoryContents(directory)
            let revision = [source.grant, source.url, String(names.hashValue)].hashValue
            let (values, cursor) = try page(names, cursor: request.cursor, limit: request.limit, revision: revision)
            let items = try values.compactMap { name -> FileItem? in
                try work.check()
                var info = stat()
                guard fstatat(directory.fd, name, &info, AT_SYMLINK_NOFOLLOW) == 0 else { return nil }
                return try? fileInfo(grant, path: joined(path, name), info: info)
            }
            return FileReply(items: items, cursor: cursor)
        case .createFile, .createDirectory:
            guard let name = request.name, nameIsValid(name) else { throw AccessFailure(.invalid) }
            let grant = try authorized(source, access: .write)
            guard grant.directory else { throw AccessFailure(.denied) }
            let path = try filePath(source.url)
            let parent = try grant.openItem(path, flags: O_RDONLY | O_DIRECTORY)
            if request.operation == .createDirectory {
                guard mkdirat(parent.fd, name, mode_t(0o700)) == 0 else { throw failureFromErrno() }
            } else { _ = try Descriptor(openat(parent.fd, name, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, mode_t(0o600))) }
            return FileReply(items: [try info(grant.reference(joined(path, name)))])
        case .delete:
            try remove(source)
            return FileReply()
        case .rename:
            guard let name = request.name, nameIsValid(name) else { throw AccessFailure(.invalid) }
            let grant = try authorized(source, access: .write)
            guard grant.directory else { throw AccessFailure(.unsupported) }
            let path = try filePath(source.url)
            let (directory, leaf) = try grant.parent(path)
            let destination = joined(parentPath(path), name)
            try moveItem(from: directory, name: leaf, to: directory, name: name)
            return FileReply(items: [try info(grant.reference(destination))])
        case .copy, .move, .materialize:
            guard let destination = request.destination else { throw AccessFailure(.invalid) }
            let from = try authorized(source, access: .read)
            let to = try authorized(destination, access: .write)
            let sourcePath = try filePath(source.url)
            let name = request.name ?? leafName(sourcePath)
            guard nameIsValid(name), to.directory else { throw AccessFailure(.invalid) }
            let destinationPath = try filePath(destination.url)
            let output = try to.openItem(destinationPath, flags: O_RDONLY | O_DIRECTORY)
            if request.operation == .move {
                guard from.access.contains(.write) else { throw AccessFailure(.denied) }
                let (input, leaf) = try from.parent(sourcePath)
                try moveItem(from: input, name: leaf, to: output, name: name)
            } else {
                return FileReply(items: [try copy(source: source, destination: destination, name: name, work: work)])
            }
            return FileReply(items: [try info(to.reference(joined(destinationPath, name)))])
        default: throw AccessFailure(.unsupported)
        }
    }

    func copy(source: Reference, destination: Reference, name: String, work: PendingWork) throws -> FileItem {
        let from = try authorized(source, access: .read)
        let to = try authorized(destination, access: .write)
        guard nameIsValid(name), to.directory else { throw AccessFailure(.invalid) }
        let path = try filePath(destination.url)
        let input = try from.openItem(source.url, flags: O_RDONLY)
        guard isRegular(try descriptorInfo(input.fd)) else { throw AccessFailure(.unsupported) }
        let output = try to.openItem(path, flags: O_RDONLY | O_DIRECTORY)
        let stage = ".tunki-" + UUID().uuidString
        let temporary = try Descriptor(openat(output.fd, stage, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode_t(0o600)))
        defer { _ = unlinkat(output.fd, stage, 0) }
        try copyFile(input, destination: temporary, work: work)
        try work.check()
        guard linkat(output.fd, stage, output.fd, name, 0) == 0 else { throw failureFromErrno() }
        return try info(to.reference(joined(path, name)))
    }

    func remove(_ reference: Reference) throws {
        let grant = try authorized(reference, access: .write)
        // Removing a selected directory root would invalidate the root itself.
        let (directory, leaf) = try grant.parent(reference.url)
        var info = stat()
        guard fstatat(directory.fd, leaf, &info, AT_SYMLINK_NOFOLLOW) == 0 else { throw failureFromErrno() }
        guard isRegular(info) || isDirectory(info) else { throw AccessFailure(.unsupported) }
        guard unlinkat(directory.fd, leaf, isDirectory(info) ? AT_REMOVEDIR : 0) == 0 else { throw failureFromErrno() }
    }
}

private func moveItem(from source: Descriptor, name oldName: String, to destination: Descriptor, name newName: String) throws {
    var info = stat()
    guard fstatat(source.fd, oldName, &info, AT_SYMLINK_NOFOLLOW) == 0 else { throw failureFromErrno() }
    guard isRegular(info) || isDirectory(info) else { throw AccessFailure(.unsupported) }
    // Atomic no-replace rename, including directories. Never silently overwrite a destination.
    guard TKPFileRenameExclusive(source.fd, oldName, destination.fd, newName) == 0 else { throw failureFromErrno() }
}
#endif
