#if DBus
import CTKP
import DBus
import Dispatch
import Foundation

public typealias Argument = DBusMessageArgument

public extension Argument {
    var text: String? { if case .string(let value) = unwrapped { return value }; return nil }
    var path: DBusObjectPath? { if case .objectPath(let value) = unwrapped { return value }; return nil }
    var boolean: Bool? { if case .boolean(let value) = unwrapped { return value }; return nil }
    var integer: Int? {
        switch unwrapped {
        case .byte(let value): return Int(value)
        case .int16(let value): return Int(value)
        case .uint16(let value): return Int(value)
        case .int32(let value): return Int(value)
        case .uint32(let value): return Int(exactly: value)
        case .int64(let value): return Int(exactly: value)
        case .uint64(let value): return Int(exactly: value)
        default: return nil
        }
    }
    var array: [Argument] {
        if case .array(let values) = unwrapped { return Swift.Array(values) }
        return []
    }
    var byteValues: [UInt8] { array.compactMap { if case .byte(let byte) = $0 { return byte }; return nil } }
    var properties: [String: Argument] {
        guard case .dictionary(let values) = unwrapped else { return [:] }
        return values.reduce(into: [:]) { result, entry in
            if let key = entry.key.text { result[key] = entry.value.unwrapped }
        }
    }
    static func properties(_ values: [String: Argument]) -> Argument {
        .dictionary(.init(keyType: .string, valueType: .variant, values.sorted { $0.key < $1.key }.map {
            .init(key: .string($0.key), value: .variant(.init($0.value)))
        })!)
    }
    static func bytes(_ values: [UInt8]) -> Argument { .array(.init(type: .byte, values.map(Argument.byte))!) }
}

public struct Endpoint: Sendable {
    public let destination: DBusBusName
    public let path: DBusObjectPath
    public let interface: DBusInterface

    public init(_ destination: String, _ path: DBusObjectPath, _ interface: String) {
        self.destination = DBusBusName(rawValue: destination)!
        self.path = path
        self.interface = DBusInterface(rawValue: interface)!
    }
    public func call(_ connection: DBusConnection, _ method: String, _ arguments: [Argument] = [], timeout: Duration = .seconds(3)) async throws -> [Argument] {
        try await connection.callMethod(destination: destination, path: path, interface: interface,
                                        method: DBusMember(rawValue: method)!, arguments: arguments, timeout: timeout)
    }
    public func properties(_ connection: DBusConnection) async throws -> [String: Argument] {
        try await connection.getAllProperties(destination: destination, path: path, interface: interface)
    }
}

// All work posted by D-Bus retains only owned Swift data. A single queued
// drain avoids a retained C callback context for every signal.
public final class PALLoop: @unchecked Sendable {
    private let lock = NSLock()
    private var actions: [() -> Void] = []
    private var scheduled = false
    private var generation: UInt64 = 0
    private let core: UnsafePointer<TKPInterface>

    public init(_ core: UnsafePointer<TKPInterface>) { self.core = core }

    public func post(_ action: @escaping () -> Void) {
        lock.lock()
        actions.append(action)
        if scheduled { lock.unlock(); return }
        scheduled = true
        lock.unlock()
        let status = core.pointee.postCallback({ context in
            guard let context else { return }
            Unmanaged<PALLoop>.fromOpaque(context).takeUnretainedValue().drain()
        }, Unmanaged.passUnretained(self).toOpaque())
        if status != .success { lock.lock(); scheduled = false; actions.removeAll(); lock.unlock() }
    }

    public func clear() { lock.lock(); generation &+= 1; actions.removeAll(); scheduled = false; lock.unlock() }

    private func drain() {
        lock.lock()
        let pending = actions
        let current = generation
        actions.removeAll()
        scheduled = false
        lock.unlock()
        for action in pending {
            lock.lock(); let valid = generation == current; lock.unlock()
            guard valid else { break }
            action()
        }
    }
}

private final class Reply<Value>: @unchecked Sendable {
    let lock = NSLock()
    var value: Value?
    func set(_ value: Value?) { lock.lock(); self.value = value; lock.unlock() }
    func get() -> Value? { lock.lock(); defer { lock.unlock() }; return value }
}

public func bounded<Value: Sendable>(_ operation: @escaping @Sendable () async throws -> Value) -> Value? {
    let result = Reply<Value>()
    let done = DispatchSemaphore(value: 0)
    let task = Task.detached {
        do { result.set(try await operation()) } catch { result.set(nil) }
        done.signal()
    }
    guard done.wait(timeout: .now() + 4) == .success else { task.cancel(); return nil }
    return result.get()
}

public func query<Value: Sendable>(_ bus: DBusBusType, _ operation: @escaping @Sendable (DBusConnection) async throws -> Value) -> Value? {
    bounded { try await withConnection(bus, operation) }
}

public enum ServiceError: Error { case unavailable, invalid, timedOut }

public func table<T>(_ value: T) -> UnsafePointer<T> {
    let pointer = UnsafeMutablePointer<T>.allocate(capacity: 1)
    pointer.initialize(to: value)
    return UnsafePointer(pointer)
}
#endif

#if DBus
/// Tracks work that may outlive a C call so shutdown can cancel and wait for it.
public final class ServiceJobs: @unchecked Sendable {
    private let lock = NSLock()
    private var jobs: [UUID: Task<Void, Never>] = [:]

    public init() {}
    @discardableResult
    public func start(_ operation: @escaping @Sendable () async -> Void) -> UUID {
        let identifier = UUID()
        lock.lock()
        jobs[identifier] = Task.detached {
            await operation()
            self.finished(identifier)
        }
        lock.unlock()
        return identifier
    }
    public func cancel(_ identifier: UUID) {
        lock.lock(); let job = jobs[identifier]; lock.unlock()
        job?.cancel()
    }
    private func finished(_ identifier: UUID) { lock.lock(); jobs[identifier] = nil; lock.unlock() }
    public func cancelAll() {
        let tasks = cancel()
        _ = bounded { for task in tasks { await task.value }; return true }
    }
    public func cancel() -> [Task<Void, Never>] {
        lock.lock(); let tasks = Swift.Array(jobs.values); lock.unlock()
        for task in tasks { task.cancel() }
        return tasks
    }
}

public func withConnection<T: Sendable>(_ bus: DBusBusType, _ operation: (DBusConnection) async throws -> T) async throws -> T {
    try Task.checkCancellation()
    let connection = try await DBusConnection.connect(to: bus)
    return try await withTaskCancellationHandler {
        do {
            try Task.checkCancellation()
            let result = try await operation(connection)
            await connection.close()
            return result
        } catch {
            await connection.close()
            throw error
        }
    } onCancel: { Task { await connection.close() } }
}
#endif

#if DBus
private final class LoopReply<Value>: @unchecked Sendable {
    private let lock = NSLock()
    private var continuation: CheckedContinuation<Value?, Never>?
    init(_ continuation: CheckedContinuation<Value?, Never>) { self.continuation = continuation }
    func complete(_ value: Value?) {
        lock.lock(); let pending = continuation; continuation = nil; lock.unlock()
        pending?.resume(returning: value)
    }
    var pending: Bool { lock.lock(); defer { lock.unlock() }; return continuation != nil }
}
public extension PALLoop {
    func response<Value: Sendable>(_ action: @escaping () -> Value) async -> Value? {
        await withCheckedContinuation { continuation in
            let reply = LoopReply(continuation)
            post { if reply.pending { reply.complete(action()) } }
            DispatchQueue.global().asyncAfter(deadline: .now() + 2) { reply.complete(nil) }
        }
    }
}
#endif
