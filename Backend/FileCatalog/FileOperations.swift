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
    let recursive: Bool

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
        recursive = value.recursive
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
            try remove(source, recursive: request.recursive, work: work)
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
                do { try moveItem(from: input, name: leaf, to: output, name: name) }
                catch let error as AccessFailure where error.result == .unsupported {
                    // A move between separate volumes is a copy followed by
                    // removal of the source only after publication succeeds.
                    let copied = try copy(source: source, destination: destination, name: name, work: work)
                    try remove(source, recursive: true, work: work)
                    return FileReply(items: [copied])
                }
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
        let original = try descriptorInfo(input.fd)
        let output = try to.openItem(path, flags: O_RDONLY | O_DIRECTORY)
        if isDirectory(original) {
            // Copying a directory into itself would otherwise recurse into the stage.
            let sourcePath = try filePath(source.url)
            guard path != sourcePath && !path.hasPrefix(sourcePath + "/") else { throw AccessFailure(.invalid) }
        }
        let stage = ".tunki-" + UUID().uuidString
        if isDirectory(original) {
            guard mkdirat(output.fd, stage, mode_t(0o700)) == 0 else { throw failureFromErrno() }
            let temporary = try Descriptor(openat(output.fd, stage, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC))
            var published = false
            defer {
                if !published {
                    let device = (try? descriptorInfo(temporary.fd).st_dev) ?? original.st_dev
                    try? deleteTree(temporary, work: nil, device: device)
                    _ = unlinkat(output.fd, stage, AT_REMOVEDIR)
                }
            }
            try copyTree(input, destination: temporary, device: original.st_dev, depth: 0, work: work)
            try work.check()
            guard TKPFileRenameExclusive(output.fd, stage, output.fd, name) == 0 else { throw failureFromErrno() }
            published = true
            return try info(to.reference(joined(path, name)))
        } else if isRegular(original) {
            let temporary = try Descriptor(openat(output.fd, stage, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode_t(0o600)))
            defer { _ = unlinkat(output.fd, stage, 0) }
            try copyFile(input, destination: temporary, work: work)
            try work.check()
            if TKPFileRenameExclusive(output.fd, stage, output.fd, name) != 0 {
                let failure = errno
                if failure == EEXIST { throw failureFromErrno(failure) }
                guard linkat(output.fd, stage, output.fd, name, 0) == 0 else { throw failureFromErrno() }
            }
            return try info(to.reference(joined(path, name)))
        }
        throw AccessFailure(.unsupported)
    }

    func remove(_ reference: Reference, recursive: Bool = false, work: PendingWork? = nil) throws {
        let grant = try authorized(reference, access: .write)
        // Removing a selected directory root would invalidate the root itself.
        let (directory, leaf) = try grant.parent(reference.url)
        var info = stat()
        guard fstatat(directory.fd, leaf, &info, AT_SYMLINK_NOFOLLOW) == 0 else { throw failureFromErrno() }
        guard isRegular(info) || isDirectory(info) else { throw AccessFailure(.unsupported) }
        guard !grant.directory || String(info.st_dev) == grant.device else { throw AccessFailure(.denied) }
        if isDirectory(info) && recursive {
            let target = try Descriptor(openat(directory.fd, leaf, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW))
            try verifyIdentity(target, expected: info)
            try deleteTree(target, work: work, device: info.st_dev)
        }
        guard unlinkat(directory.fd, leaf, isDirectory(info) ? AT_REMOVEDIR : 0) == 0 else { throw failureFromErrno() }
    }
}

private func moveItem(from source: Descriptor, name oldName: String, to destination: Descriptor, name newName: String) throws {
    var info = stat()
    guard fstatat(source.fd, oldName, &info, AT_SYMLINK_NOFOLLOW) == 0 else { throw failureFromErrno() }
    guard isRegular(info) || isDirectory(info) else { throw AccessFailure(.unsupported) }
    guard info.st_dev == (try descriptorInfo(source.fd)).st_dev else { throw AccessFailure(.denied) }
    // Atomic no-replace rename, including directories. Never silently overwrite a destination.
    guard TKPFileRenameExclusive(source.fd, oldName, destination.fd, newName) == 0 else {
        if errno == EXDEV { throw AccessFailure(.unsupported) }
        throw failureFromErrno()
    }
}
private func verifyIdentity(_ descriptor: Descriptor, expected: stat) throws {
    let current = try descriptorInfo(descriptor.fd)
    guard current.st_dev == expected.st_dev, current.st_ino == expected.st_ino else { throw AccessFailure(.denied) }
}

private func copyTree(_ source: Descriptor, destination: Descriptor, device: dev_t, depth: Int, work: PendingWork) throws {
    guard depth < 128 else { throw AccessFailure(.unavailable) }
    for name in try directoryContents(source) {
        try work.check()
        var info = stat()
        guard fstatat(source.fd, name, &info, AT_SYMLINK_NOFOLLOW) == 0 else { throw failureFromErrno() }
        guard info.st_dev == device else { throw AccessFailure(.denied) }
        if isDirectory(info) {
            let child = try Descriptor(openat(source.fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC))
            try verifyIdentity(child, expected: info)
            guard mkdirat(destination.fd, name, mode_t(0o700)) == 0 else { throw failureFromErrno() }
            let target = try Descriptor(openat(destination.fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC))
            try copyTree(child, destination: target, device: device, depth: depth + 1, work: work)
        } else if isRegular(info) {
            let child = try Descriptor(openat(source.fd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK))
            try verifyIdentity(child, expected: info)
            let target = try Descriptor(openat(destination.fd, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode_t(0o600)))
            try copyFile(child, destination: target, work: work)
        } else { throw AccessFailure(.unsupported) }
    }
}

private func deleteTree(_ directory: Descriptor, work: PendingWork?, device: dev_t, depth: Int = 0) throws {
    guard depth < 128 else { throw AccessFailure(.unavailable) }
    for name in try directoryContents(directory) {
        try work?.check()
        var info = stat()
        guard fstatat(directory.fd, name, &info, AT_SYMLINK_NOFOLLOW) == 0 else { throw failureFromErrno() }
        guard info.st_dev == device else { throw AccessFailure(.denied) }
        if isDirectory(info) {
            let child = try Descriptor(openat(directory.fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC))
            try verifyIdentity(child, expected: info)
            try deleteTree(child, work: work, device: device, depth: depth + 1)
            guard unlinkat(directory.fd, name, AT_REMOVEDIR) == 0 else { throw failureFromErrno() }
        } else {
            // Unlink the directory entry itself, without following symlinks.
            guard unlinkat(directory.fd, name, 0) == 0 else { throw failureFromErrno() }
        }
    }
}
#endif
