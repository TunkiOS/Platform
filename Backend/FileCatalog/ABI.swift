#if FileAccess
import CTKP
import Foundation

struct AccessFailure: Error {
    let result: TKPAccessResult
    init(_ result: TKPAccessResult) { self.result = result }
}

func result(for error: Error) -> TKPAccessResult {
    (error as? AccessFailure)?.result ?? .ioError
}

func status(for result: TKPAccessResult) -> TKPStatus {
    switch result {
    case .success: return .success
    case .unsupported: return .unsupported
    case .invalid: return .invalid
    case .noMemory: return .noMemory
    default: return .unavailable
    }
}

func string(_ value: UnsafePointer<CChar>?) -> String? {
    value.flatMap { String(validatingCString: $0) }
}

func table<T>(_ value: T) -> UnsafePointer<T> {
    let pointer = UnsafeMutablePointer<T>.allocate(capacity: 1)
    pointer.initialize(to: value)
    return UnsafePointer(pointer)
}

final class ReplyMemory {
    private var strings: [UnsafeMutablePointer<CChar>] = []
    func keep(_ value: String?) -> UnsafePointer<CChar>? {
        guard let value, let pointer = strdup(value) else { return nil }
        strings.append(pointer)
        return UnsafePointer(pointer)
    }
    deinit { strings.forEach { free($0) } }
}

/// A single pump callback drains owned Swift closures. Clearing the queue at
/// shutdown releases all pending results even if the core drops its queued calls.
final class CallbackQueue {
    static let shared = CallbackQueue()
    private let lock = NSLock()
    private var active = false
    private var scheduled = false
    private var callbacks: [() -> Void] = []

    func start() { lock.lock(); active = true; lock.unlock() }
    func stop() { lock.lock(); active = false; scheduled = false; callbacks.removeAll(); lock.unlock() }

    func post(_ core: UnsafePointer<TKPInterface>, _ callback: @escaping () -> Void) {
        lock.lock()
        guard active else { lock.unlock(); return }
        callbacks.append(callback)
        if scheduled { lock.unlock(); return }
        scheduled = true
        lock.unlock()
        if core.pointee.postCallback({ _ in CallbackQueue.shared.drain() }, nil) != .success {
            lock.lock(); scheduled = false; callbacks.removeAll(); lock.unlock()
        }
    }

    private func drain() {
        lock.lock()
        let pending = callbacks
        callbacks.removeAll()
        scheduled = false
        lock.unlock()
        for callback in pending {
            lock.lock(); let allowed = active; lock.unlock()
            if !allowed { break }
            callback()
        }
    }
}

func onPump(_ core: UnsafePointer<TKPInterface>, _ callback: @escaping () -> Void) {
    CallbackQueue.shared.post(core, callback)
}

final class PendingWork {
    private let lock = NSLock()
    private var canceled = false
    private var completed = false
    private var cancelAction: (() -> Void)?

    func cancel() {
        lock.lock(); canceled = true; let action = cancelAction; lock.unlock()
        action?()
    }
    func onCancel(_ action: @escaping () -> Void) {
        lock.lock(); cancelAction = action; let alreadyCanceled = canceled; lock.unlock()
        if alreadyCanceled { action() }
    }
    func check() throws {
        lock.lock(); let value = canceled; lock.unlock()
        if value { throw AccessFailure(.canceled) }
    }
    func finish() -> Bool {
        lock.lock(); defer { lock.unlock() }
        guard !completed else { return false }
        completed = true
        cancelAction = nil
        return true
    }
}

final class WorkSession {
    let core: UnsafePointer<TKPInterface>
    let worker: DispatchQueue
    private var pending: [UInt64: PendingWork] = [:] // event-pump thread
    private(set) var active = true
    init(core: UnsafePointer<TKPInterface>, worker: DispatchQueue) { self.core = core; self.worker = worker }

    func begin(_ request: UInt64) -> PendingWork? {
        guard active, pending[request] == nil else { return nil }
        let work = PendingWork()
        pending[request] = work
        return work
    }
    func finish(_ request: UInt64, work: PendingWork, _ completion: @escaping () -> Void) {
        guard work.finish() else { return }
        onPump(core) { [self] in
            pending.removeValue(forKey: request)
            completion()
        }
    }
    func cancel(_ request: UInt64) { pending[request]?.cancel() }
    func stop() { active = false; pending.values.forEach { $0.cancel() } }
}

struct Reference {
    let grant: String
    let url: String
    init(grant: String, url: String) { self.grant = grant; self.url = url }
    init?(_ pointer: UnsafePointer<TKPFileReference>?) {
        guard let pointer, pointer.pointee.size >= MemoryLayout<TKPFileReference>.size,
              let grant = string(pointer.pointee.grant), let url = string(pointer.pointee.url) else { return nil }
        self.init(grant: grant, url: url)
    }
    func abi(_ memory: ReplyMemory) -> TKPFileReference {
        TKPFileReference(size: UInt32(MemoryLayout<TKPFileReference>.size), grant: memory.keep(grant), url: memory.keep(url))
    }
}

struct FileItem {
    let reference: Reference
    let identifier: String
    let name: String
    let mime: String?
    let kind: TKPFileKind
    let access: TKPFileAccess
    let capabilities: TKPFileCapabilities
    let bytes: Int64
    let modified: Double
    func abi(_ memory: ReplyMemory) -> TKPFileInfo {
        TKPFileInfo(size: UInt32(MemoryLayout<TKPFileInfo>.size), reference: reference.abi(memory),
                    identifier: memory.keep(identifier), name: memory.keep(name), mimeType: memory.keep(mime),
                    kind: kind, access: access, capabilities: capabilities, byteCount: bytes, modifiedTime: modified)
    }
}

struct FileReply {
    var result: TKPAccessResult = .success
    var items: [FileItem] = []
    var cursor: String? = nil
    func send(_ callback: TKPFileCompletion, _ context: UnsafeMutableRawPointer?, _ request: UInt64) {
        let memory = ReplyMemory()
        let values = items.map { $0.abi(memory) }
        values.withUnsafeBufferPointer { values in
            var reply = TKPFileReply(size: UInt32(MemoryLayout<TKPFileReply>.size), result: result,
                                     items: values.baseAddress, itemCount: values.count, nextCursor: memory.keep(cursor))
            callback(context, request, &reply)
        }
        withExtendedLifetime(memory) {}
    }
}
#endif
