#if FileAccess
import CTKP
import Foundation

/// The platform broker returns only paths actually selected by the user.
public struct NativePickerRequest {
    public let kind: TKPFilePickerKind
    public let parent: TKPWindowRef?
    public let title: String?
    public let name: String?
    public let types: [String]
    public let access: TKPFileAccess
    public let multiple: Bool
    public init(kind: TKPFilePickerKind, parent: TKPWindowRef?, title: String?, name: String?, types: [String], access: TKPFileAccess, multiple: Bool) {
        self.kind = kind; self.parent = parent; self.title = title; self.name = name
        self.types = types; self.access = access; self.multiple = multiple
    }
    init?(_ pointer: UnsafePointer<TKPFilePickerRequest>?) {
        guard let pointer, pointer.pointee.size >= MemoryLayout<TKPFilePickerRequest>.size else { return nil }
        let value = pointer.pointee
        guard value.mimeTypeCount <= 256, value.mimeTypeCount == 0 || value.mimeTypes != nil else { return nil }
        kind = value.kind
        parent = value.parent
        title = string(value.title)
        name = string(value.suggestedName)
        types = value.mimeTypeCount == 0 ? [] : (0..<value.mimeTypeCount).compactMap { string(value.mimeTypes![$0]) }
        access = value.access
        multiple = value.multiple
    }
}

public typealias NativeFilePicker = (NativePickerRequest, @escaping (TKPAccessResult, [String]) -> Void) -> Void

public enum SharedFileCatalog {
    static var core: UnsafePointer<TKPInterface>?
    static var picker: NativeFilePicker?
    static var fileSession: FileSession?
    static var context: SharedContext?
    static var standardRoots: (() -> [String])?

    /// Called by the provider before returning its extension tables.
    public static func configure(core: UnsafePointer<TKPInterface>, picker: NativeFilePicker?, standardRoots: (() -> [String])? = nil) {
        self.core = core
        CallbackQueue.shared.start()
        self.picker = picker
        self.standardRoots = standardRoots
    }

    public static func shutdown() {
        fileSession?.stop()
        fileSession = nil
        #if MediaLibrary
        mediaSession?.stop()
        mediaSession = nil
        #endif
        context?.worker.sync {}
        CallbackQueue.shared.stop()
        context = nil
    }

    static func storage(application: String, directory: String) throws -> SharedContext {
        if let context {
            guard context.application == application, context.directory == directory else { throw AccessFailure(.invalid) }
            return context
        }
        let context = try SharedContext(application: application, directory: directory)
        self.context = context
        return context
    }

    static func releaseContext() {
        guard fileSession == nil else { return }
        #if MediaLibrary
        guard mediaSession == nil else { return }
        #endif
        context = nil
    }

    public static var files: UnsafePointer<TKPFilesInterface> { filesTable }
    public static var legacyFiles: UnsafePointer<TKPFilesInterface> { baseFilesTable }

    /// Records a path delivered by a legacy desktop picker in an active file session.
    public static func rememberSelectedPaths(_ paths: [String], directories: Bool, write: Bool) {
        guard let session = fileSession else { return }
        session.work.worker.async {
            for path in paths {
                _ = try? session.grants.issue(path: path, access: write ? [.read, .write] : .read,
                                               directory: directories, save: write && !directories)
            }
        }
    }
}

final class SharedContext {
    let application: String
    let directory: String
    let worker = DispatchQueue(label: "org.tunki.file-catalog")
    let grants: GrantStore
    init(application: String, directory: String) throws {
        self.application = application
        self.directory = directory
        grants = GrantStore(database: try Database(directory: directory, application: application))
    }
}

final class FileSession {
    let work: WorkSession
    let grants: GrantStore
    init(core: UnsafePointer<TKPInterface>, application: String, directory: String) throws {
        let context = try SharedFileCatalog.storage(application: application, directory: directory)
        work = WorkSession(core: core, worker: context.worker)
        grants = context.grants
    }

    func stop() {
        work.stop()
        work.worker.sync {}
    }

    func perform(_ request: UInt64, operation: FileOperation, callback: @escaping TKPFileCompletion, context: UnsafeMutableRawPointer?) -> TKPStatus {
        guard let pending = work.begin(request) else { return .invalid }
        work.worker.async { [self] in
            let reply: FileReply
            do { reply = try grants.perform(operation, work: pending) }
            catch { reply = FileReply(result: result(for: error)) }
            work.finish(request, work: pending) { reply.send(callback, context, request) }
        }
        return .success
    }

    func pick(_ request: UInt64, configuration: NativePickerRequest, callback: @escaping TKPFileCompletion, context: UnsafeMutableRawPointer?) -> TKPStatus {
        guard let picker = SharedFileCatalog.picker else { return .unsupported }
        guard let pending = work.begin(request) else { return .invalid }
        pending.onCancel { [self] in
            work.finish(request, work: pending) { FileReply(result: .canceled).send(callback, context, request) }
        }
        picker(configuration) { [self] pickerResult, paths in
            work.worker.async { [self] in
                let reply: FileReply
                do {
                    try pending.check()
                    if pickerResult != .success { throw AccessFailure(pickerResult) }
                    if paths.isEmpty { throw AccessFailure(.canceled) }
                    let items = try paths.map { path -> FileItem in
                        let directory = configuration.kind == .directory
                        let save = configuration.kind == .save
                        var access = configuration.access
                        if save { access.insert(.write) }
                        let grant = try grants.issue(path: path, access: access, directory: directory, save: save)
                        if save, let item = try? grants.info(grant.reference()) { return item }
                        if save {
                            return FileItem(reference: grant.reference(), identifier: grant.id, name: leafName(grant.path),
                                            mime: mimeType(grant.path), kind: .regular, access: grant.access,
                                            capabilities: [.open, .persist], bytes: -1, modified: .nan)
                        }
                        return try grants.info(grant.reference())
                    }
                    reply = FileReply(items: items)
                } catch { reply = FileReply(result: result(for: error)) }
                work.finish(request, work: pending) { reply.send(callback, context, request) }
            }
        }
        return .success
    }
}

private func openReference(_ reference: Reference, mode: TKPFileMode, output: UnsafeMutablePointer<TKPFileDescriptor>?) -> TKPStatus {
    guard let session = SharedFileCatalog.fileSession, let output, output.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
    do {
        let file = try session.work.worker.sync { try session.grants.open(reference, mode: mode) }
        output.pointee = file
        return .success
    } catch { return status(for: result(for: error)) }
}

private func legacyReference(_ url: String, store: GrantStore) throws -> Reference {
    let raw = try filePath(url)
    let path = (try? canonicalPath(raw)) ?? raw
    for grant in try store.all() {
        let reference = grant.reference(path)
        if (try? grant.verify(reference.url)) != nil { return reference }
    }
    throw AccessFailure(.denied)
}

private let baseFilesTable: UnsafePointer<TKPFilesInterface> = {
    var value = TKPFilesInterface()
    value.size = UInt32(MemoryLayout<TKPFilesInterface>.offset(of: \.start)!)
    value.version = UInt32(kTKPFilesVersion)
    // Legacy calls use the same selected references when a session has been started.
    value.open = { url, mode, output in
        guard let url = string(url), let output, output.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
        guard let session = SharedFileCatalog.fileSession else {
            do { output.pointee = try legacyOpen(url, mode: mode); return .success }
            catch { return status(for: result(for: error)) }
        }
        do {
            let reference = try session.work.worker.sync { try legacyReference(url, store: session.grants) }
            return openReference(reference, mode: mode, output: output)
        } catch { return status(for: result(for: error)) }
    }
    value.retainAccess = { url, _ in
        guard let url = string(url), let session = SharedFileCatalog.fileSession else { return .unavailable }
        do {
            try session.work.worker.sync { _ = try session.grants.retain(legacyReference(url, store: session.grants)) }
            return .success
        } catch { return status(for: result(for: error)) }
    }
    value.releaseAccess = { url, _ in
        guard let url = string(url), let session = SharedFileCatalog.fileSession else { return }
        try? session.work.worker.sync { try session.grants.release(legacyReference(url, store: session.grants)) }
    }
    return table(value)
}()

private let filesTable: UnsafePointer<TKPFilesInterface> = {
    var value = baseFilesTable.pointee
    value.size = UInt32(MemoryLayout<TKPFilesInterface>.size)
    value.version = UInt32(kTKPFilesVersion)
    value.start = { application, directory in
        CallbackQueue.shared.start()
        guard let core = SharedFileCatalog.core, let application = string(application), let directory = string(directory),
              SharedFileCatalog.fileSession == nil else { return .invalid }
        do { SharedFileCatalog.fileSession = try FileSession(core: core, application: application, directory: directory); return .success }
        catch { return status(for: result(for: error)) }
    }
    value.stop = { SharedFileCatalog.fileSession?.stop(); SharedFileCatalog.fileSession = nil; SharedFileCatalog.releaseContext() }
    value.capabilities = {
        var capabilities: TKPFileCapabilities = [.open, .list, .create, .rename, .copy, .move, .delete, .persist, .materialize]
        if SharedFileCatalog.picker != nil { capabilities.insert(.pick) }
        return capabilities
    }
    value.pick = { request, configuration, callback, context in
        guard let session = SharedFileCatalog.fileSession, let configuration = NativePickerRequest(configuration), let callback else { return .invalid }
        return session.pick(request, configuration: configuration, callback: callback, context: context)
    }
    value.perform = { request, operation, callback, context in
        guard let session = SharedFileCatalog.fileSession, let operation = FileOperation(operation), let callback else { return .invalid }
        return session.perform(request, operation: operation, callback: callback, context: context)
    }
    value.openReference = { reference, mode, output in
        guard let reference = Reference(reference) else { return .invalid }
        return openReference(reference, mode: mode, output: output)
    }
    value.cancel = { SharedFileCatalog.fileSession?.work.cancel($0) }
    return table(value)
}()
#endif
