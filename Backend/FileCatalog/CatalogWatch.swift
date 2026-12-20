#if MediaLibrary
import Foundation
#if os(Linux)
import Glibc
#else
import Darwin
#endif

/// File notifications are hints. Every refresh still reconciles the actual tree,
/// and unwatchable directories or event-queue overflow fall back to a full scan.
final class CatalogWatch {
    private let queue: DispatchQueue
    private let changed: () -> Void
    private let limit = 4096
    private let canceled = DispatchGroup()
    #if os(Linux)
    private let descriptor: Int32
    private var source: DispatchSourceRead?
    private var watched: Set<Int32> = []
    private var wanted: Set<Int32> = []
    #else
    private var watched: [String: DispatchSourceFileSystemObject] = [:]
    private var wanted: Set<String> = []
    #endif

    init(queue: DispatchQueue, changed: @escaping () -> Void) {
        self.queue = queue; self.changed = changed
        #if os(Linux)
        descriptor = inotify_init1(Int32(IN_NONBLOCK | IN_CLOEXEC))
        if descriptor >= 0 {
            let source = DispatchSource.makeReadSource(fileDescriptor: descriptor, queue: queue)
            source.setEventHandler { [weak self] in self?.drain() }
            let fd = descriptor
            canceled.enter()
            source.setCancelHandler { [canceled] in close(fd); canceled.leave() }
            self.source = source
            source.resume()
        }
        #endif
    }

    func begin() { wanted.removeAll(keepingCapacity: true) }

    func watch(_ directory: Descriptor) {
        guard wanted.count < limit else { return }
        #if os(Linux)
        guard descriptor >= 0 else { return }
        let mask = UInt32(IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE |
                          IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF)
        let watch = inotify_add_watch(descriptor, "/proc/self/fd/\(directory.fd)", mask)
        if watch >= 0 { wanted.insert(watch); watched.insert(watch) }
        #else
        guard let info = try? descriptorInfo(directory.fd) else { return }
        let key = "\(info.st_dev):\(info.st_ino)"
        wanted.insert(key)
        guard watched[key] == nil else { return }
        let fd = dup(directory.fd)
        guard fd >= 0 else { return }
        let source = DispatchSource.makeFileSystemObjectSource(fileDescriptor: fd,
            eventMask: [.write, .rename, .delete, .attrib, .revoke], queue: queue)
        source.setEventHandler { [weak self] in self?.changed() }
        canceled.enter()
        source.setCancelHandler { [canceled] in close(fd); canceled.leave() }
        watched[key] = source
        source.resume()
        #endif
    }

    func finish() {
        #if os(Linux)
        for key in watched.subtracting(wanted) { _ = inotify_rm_watch(descriptor, key) }
        watched = wanted
        #else
        for key in watched.keys.filter({ !wanted.contains($0) }) { watched.removeValue(forKey: key)?.cancel() }
        #endif
    }

    #if os(Linux)
    private func drain() {
        var buffer = [UInt8](repeating: 0, count: 64 * 1024)
        var dirty = false
        while true {
            let count = buffer.withUnsafeMutableBytes { read(descriptor, $0.baseAddress, $0.count) }
            if count < 0 && errno == EINTR { continue }
            guard count > 0 else { break }
            buffer.withUnsafeBytes { bytes in
                var offset = 0
                while offset + 16 <= count {
                    let mask = bytes.loadUnaligned(fromByteOffset: offset + 4, as: UInt32.self)
                    let length = bytes.loadUnaligned(fromByteOffset: offset + 12, as: UInt32.self)
                    if mask & ~UInt32(IN_IGNORED) != 0 { dirty = true }
                    offset += 16 + Int(length)
                }
            }
        }
        if dirty { changed() }
    }
    #endif

    func stop() {
        #if os(Linux)
        source?.cancel(); source = nil
        watched.removeAll()
        #else
        for source in watched.values { source.cancel() }
        watched.removeAll()
        #endif
    }

    /// Wait outside the worker queue for every source, including pruned watches.
    func waitUntilStopped() { canceled.wait() }

    deinit { stop() }
}
#endif
