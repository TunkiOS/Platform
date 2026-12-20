#if FileAccess
import CTKP
import Foundation
#if os(Linux)
import Glibc
#else
import Darwin
#endif

func failureFromErrno(_ code: Int32 = errno) -> AccessFailure {
    switch code {
    case EACCES, EPERM, ELOOP: return AccessFailure(.denied)
    case ENOENT: return AccessFailure(.notFound)
    case ENOTDIR, EINVAL: return AccessFailure(.invalid)
    case EEXIST, ENOTEMPTY: return AccessFailure(.conflict)
    case ENOTSUP, ENOSYS: return AccessFailure(.unsupported)
    case ENODEV, ENXIO, ESTALE: return AccessFailure(.unavailable)
    case ENOMEM: return AccessFailure(.noMemory)
    default: return AccessFailure(.ioError)
    }
}

func filePath(_ value: String) throws -> String {
    let path: String
    if value.hasPrefix("/") { path = value }
    else if let url = URLComponents(string: value), url.scheme == "file",
            url.host == nil || url.host == "" || url.host == "localhost",
            let decoded = url.percentEncodedPath.removingPercentEncoding { path = decoded }
    else { throw AccessFailure(.unsupported) }
    guard !path.contains("\0"), !path.split(separator: "/").contains("..") else { throw AccessFailure(.invalid) }
    return "/" + path.split(separator: "/").filter { $0 != "." }.joined(separator: "/")
}

func nativeFileURL(_ path: String) -> String {
    var components = URLComponents()
    components.scheme = "file"
    components.host = ""
    components.path = path
    return components.string!
}

func canonicalPath(_ path: String) throws -> String {
    guard let pointer = realpath(path, nil) else { throw failureFromErrno() }
    defer { free(pointer) }
    guard let result = String(validatingCString: pointer) else { throw AccessFailure(.invalid) }
    return result
}

func nameIsValid(_ name: String) -> Bool {
    !name.isEmpty && name != "." && name != ".." && !name.contains("/") && !name.contains("\0")
}

func joined(_ parent: String, _ name: String) -> String { parent == "/" ? "/" + name : parent + "/" + name }
func parentPath(_ path: String) -> String { (path as NSString).deletingLastPathComponent }
func leafName(_ path: String) -> String { (path as NSString).lastPathComponent }

final class Descriptor {
    let fd: Int32
    private var owned = true
    init(_ fd: Int32) throws { guard fd >= 0 else { throw failureFromErrno() }; self.fd = fd }
    func relinquish() -> Int32 { owned = false; return fd }
    deinit { if owned { close(fd) } }
}

func descriptorInfo(_ fd: Int32) throws -> stat {
    var info = stat()
    guard fstat(fd, &info) == 0 else { throw failureFromErrno() }
    return info
}

func modificationTime(_ info: stat) -> Double {
    #if os(Linux)
    return Double(info.st_mtim.tv_sec) + Double(info.st_mtim.tv_nsec) / 1e9
    #else
    return Double(info.st_mtimespec.tv_sec) + Double(info.st_mtimespec.tv_nsec) / 1e9
    #endif
}

func isDirectory(_ info: stat) -> Bool { info.st_mode & S_IFMT == S_IFDIR }
func isRegular(_ info: stat) -> Bool { info.st_mode & S_IFMT == S_IFREG }

func openDirectory(_ path: String) throws -> Descriptor {
    var directory = try Descriptor(open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC))
    for component in path.split(separator: "/") {
        directory = try Descriptor(openat(directory.fd, String(component), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW))
    }
    return directory
}

struct Grant {
    let id: String
    let path: String
    let anchor: String
    let device: String
    let inode: String
    let directory: Bool
    var access: TKPFileAccess
    let implicit: Bool

    func reference(_ path: String? = nil) -> Reference {
        Reference(grant: id, url: nativeFileURL(path ?? self.path))
    }

    func checkedPath(_ requested: String) throws -> String {
        let path = try filePath(requested)
        guard path == self.path || (directory && path.hasPrefix(self.path == "/" ? "/" : self.path + "/")) else {
            throw AccessFailure(.denied)
        }
        return path
    }

    func verify(_ requested: String) throws -> (Descriptor, [String]) {
        let path = try checkedPath(requested)
        let root = try openDirectory(anchor)
        let info = try descriptorInfo(root.fd)
        guard device == String(info.st_dev), inode == String(info.st_ino) else { throw AccessFailure(.unavailable) }
        let relative = path == anchor ? "" : String(path.dropFirst(anchor == "/" ? 1 : anchor.count + 1))
        return (root, relative.split(separator: "/").map(String.init))
    }

    func parent(_ requested: String) throws -> (Descriptor, String) {
        var (directory, components) = try verify(requested)
        guard let leaf = components.popLast() else { throw AccessFailure(.denied) }
        for component in components {
            directory = try Descriptor(openat(directory.fd, component, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW))
            let current = try descriptorInfo(directory.fd)
            guard !self.directory || String(current.st_dev) == device else { throw AccessFailure(.denied) }
        }
        return (directory, leaf)
    }

    func openItem(_ requested: String, flags: Int32) throws -> Descriptor {
        var (directory, components) = try verify(requested)
        guard let leaf = components.popLast() else {
            guard flags & O_ACCMODE == O_RDONLY else { throw AccessFailure(.denied) }
            return directory
        }
        for component in components {
            directory = try Descriptor(openat(directory.fd, component, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW))
            let current = try descriptorInfo(directory.fd)
            guard !self.directory || String(current.st_dev) == device else { throw AccessFailure(.denied) }
        }
        let fd = try Descriptor(openat(directory.fd, leaf, (flags & ~O_TRUNC) | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, mode_t(0o600)))
        let info = try descriptorInfo(fd.fd)
        guard !self.directory || String(info.st_dev) == device else { throw AccessFailure(.denied) }
        guard isRegular(info) || isDirectory(info) else { throw AccessFailure(.unsupported) }
        if flags & O_TRUNC != 0 {
            guard isRegular(info), ftruncate(fd.fd, 0) == 0 else { throw failureFromErrno() }
        }
        return fd
    }
}

func directoryContents(_ descriptor: Descriptor) throws -> [String] {
    let duplicate = dup(descriptor.fd)
    guard duplicate >= 0 else { throw failureFromErrno() }
    guard let directory = fdopendir(duplicate) else { close(duplicate); throw failureFromErrno() }
    defer { closedir(directory) }
    var names: [String] = []
    while true {
        errno = 0
        guard let entry = readdir(directory) else {
            if errno != 0 { throw failureFromErrno() }
            break
        }
        let name = withUnsafePointer(to: &entry.pointee.d_name) { pointer in
            pointer.withMemoryRebound(to: CChar.self, capacity: MemoryLayout.size(ofValue: entry.pointee.d_name)) {
                String(validatingCString: $0)
            }
        }
        if let name, nameIsValid(name) { names.append(name) }
    }
    return names.sorted()
}

func mimeType(_ path: String) -> String? {
    switch (path as NSString).pathExtension.lowercased() {
    case "jpg", "jpeg": return "image/jpeg"
    case "png": return "image/png"
    case "gif": return "image/gif"
    case "webp": return "image/webp"
    case "heic", "heif": return "image/heif"
    case "tif", "tiff": return "image/tiff"
    case "bmp": return "image/bmp"
    case "avif": return "image/avif"
    case "mp4", "m4v": return "video/mp4"
    case "mov": return "video/quicktime"
    case "mkv": return "video/x-matroska"
    case "webm": return "video/webm"
    case "avi": return "video/x-msvideo"
    case "mp3": return "audio/mpeg"
    case "m4a", "aac": return "audio/mp4"
    case "flac": return "audio/flac"
    case "wav": return "audio/wav"
    case "aif", "aiff": return "audio/aiff"
    case "ogg", "opus": return "audio/ogg"
    case "pdf": return "application/pdf"
    case "txt": return "text/plain"
    default: return nil
    }
}

func fileInfo(_ grant: Grant, path: String, info: stat) throws -> FileItem {
    guard isDirectory(info) || isRegular(info) else { throw AccessFailure(.unsupported) }
    var capabilities: TKPFileCapabilities = []
    if grant.access.contains(.read) {
        capabilities.formUnion([.open, .copy, .materialize])
        if isDirectory(info) { capabilities.insert(.list); capabilities.remove(.open) }
    }
    if grant.access.contains(.write) {
        if path != grant.anchor {
            capabilities.formUnion([.delete, .move])
            if grant.directory { capabilities.insert(.rename) }
        }
        if isDirectory(info) { capabilities.insert(.create) } else { capabilities.insert(.open) }
    }
    if grant.access.contains(.persistable) { capabilities.insert(.persist) }
    return FileItem(reference: grant.reference(path), identifier: "\(info.st_dev):\(info.st_ino)",
                    name: leafName(path), mime: isRegular(info) ? mimeType(path) : nil,
                    kind: isDirectory(info) ? .directory : .regular, access: grant.access,
                    capabilities: capabilities, bytes: isRegular(info) ? Int64(info.st_size) : -1,
                    modified: modificationTime(info))
}

/// Compatibility with existing desktop callers that have not started the grants API.
/// The process's normal POSIX access checks apply to this original URL interface.
func legacyOpen(_ url: String, mode: TKPFileMode) throws -> TKPFileDescriptor {
    let path = try filePath(url)
    let flags: Int32
    switch mode {
    case .read: flags = O_RDONLY
    case .write: flags = O_WRONLY | O_CREAT | O_TRUNC
    case .readWrite: flags = O_RDWR
    default: throw AccessFailure(.invalid)
    }
    let descriptor = try Descriptor(open(path, flags | O_CLOEXEC | O_NONBLOCK, mode_t(0o600)))
    let info = try descriptorInfo(descriptor.fd)
    guard isRegular(info) else { throw AccessFailure(.unsupported) }
    return TKPFileDescriptor(size: UInt32(MemoryLayout<TKPFileDescriptor>.size), descriptor: descriptor.relinquish(),
                             offset: 0, length: mode == .read ? Int64(info.st_size) : -1,
                             seekable: lseek(descriptor.fd, 0, SEEK_CUR) >= 0)
}

func copyFile(_ source: Descriptor, destination: Descriptor, work: PendingWork) throws {
    var buffer = [UInt8](repeating: 0, count: 64 * 1024)
    while true {
        try work.check()
        let count = buffer.withUnsafeMutableBytes { read(source.fd, $0.baseAddress, $0.count) }
        if count == 0 { break }
        if count < 0 { if errno == EINTR { continue }; throw failureFromErrno() }
        var written = 0
        while written < count {
            try work.check()
            let amount = buffer.withUnsafeBytes { write(destination.fd, $0.baseAddress!.advanced(by: written), count - written) }
            if amount < 0 && errno == EINTR { continue }
            guard amount > 0 else { throw failureFromErrno() }
            written += amount
        }
    }
    guard fsync(destination.fd) == 0 else { throw failureFromErrno() }
}
#endif
