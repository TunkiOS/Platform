#if MediaLibrary
import CTKP
import Foundation

struct CatalogQuery {
    var kinds: TKPMediaKinds = []
    var collection: String? = nil
    var search: String? = nil
    var token: String? = nil
    var limit: Int = 128
    var sort: TKPMediaSort = .identifier
    var descending = false
    init() {}
    init?(_ pointer: UnsafePointer<TKPMediaQuery>) {
        guard pointer.pointee.size >= MemoryLayout<TKPMediaQuery>.size else { return nil }
        let value = pointer.pointee
        kinds = value.kinds
        collection = string(value.collection)
        search = string(value.search)
        token = string(value.cursor)
        limit = value.limit == 0 ? 128 : min(Int(value.limit), 1024)
        sort = value.sort
        descending = value.descending
    }
    private var fingerprint: Int { [String(kinds.rawValue), collection ?? "", search ?? "", String(sort.rawValue), String(descending)].hashValue }
    func cursor(revision: UInt64, offset: Int) -> String { "\(revision):\(fingerprint):\(offset)" }
    func offset(revision: UInt64) throws -> Int {
        guard let token else { return 0 }
        let components = token.split(separator: ":")
        guard components.count == 3, UInt64(components[0]) == revision, Int(components[1]) == fingerprint,
              let offset = Int(components[2]), offset >= 0 else { throw AccessFailure(.stale) }
        return offset
    }
}

struct CatalogOperation {
    let operation: TKPMediaLibraryOperation
    let query: CatalogQuery
    let file: Reference?
    let destination: Reference?
    let asset: String?
    let collection: String?
    let name: String?
    let collectionKind: TKPMediaCollectionKind
    let kinds: TKPMediaKinds
    let index: UInt32
    let width: UInt32
    let height: UInt32
    let metadata: Metadata?
    init?(_ pointer: UnsafePointer<TKPMediaLibraryRequest>?) {
        guard let pointer, pointer.pointee.size >= MemoryLayout<TKPMediaLibraryRequest>.size else { return nil }
        let value = pointer.pointee
        operation = value.operation
        if let query = value.query {
            guard let configuration = CatalogQuery(query) else { return nil }
            self.query = configuration
        } else { query = CatalogQuery() }
        file = Reference(value.file); destination = Reference(value.destination)
        asset = string(value.asset); collection = string(value.collection); name = string(value.name)
        collectionKind = value.collectionKind; kinds = value.kinds; index = value.index
        width = value.width; height = value.height
        if let metadata = value.metadata {
            guard metadata.pointee.size >= MemoryLayout<TKPMediaMetadata>.size else { return nil }
            self.metadata = Metadata(metadata.pointee)
        } else { metadata = nil }
    }
}

struct CatalogReply {
    var result: TKPAccessResult = .success
    var assets: [CatalogAsset] = []
    var collections: [CatalogCollection] = []
    var roots: [FileItem] = []
    var cursor: String? = nil
    var revision: UInt64 = 0
    var thumbnail: Thumbnail? = nil
    func send(_ callback: TKPMediaLibraryCompletion, context: UnsafeMutableRawPointer?, request: UInt64) {
        let memory = ReplyMemory()
        let assets = assets.map { $0.abi(memory) }
        let collections = collections.map { $0.abi(memory) }
        let roots = roots.map { $0.abi(memory) }
        assets.withUnsafeBufferPointer { assets in
            collections.withUnsafeBufferPointer { collections in
                roots.withUnsafeBufferPointer { roots in
                    let image = thumbnail?.bytes ?? Data()
                    image.withUnsafeBytes { bytes in
                    var reply = TKPMediaLibraryReply(size: UInt32(MemoryLayout<TKPMediaLibraryReply>.size), result: result,
                                                     assets: assets.baseAddress, assetCount: assets.count,
                                                     collections: collections.baseAddress, collectionCount: collections.count,
                                                     roots: roots.baseAddress, rootCount: roots.count, nextCursor: memory.keep(cursor),
                                                     revision: revision, thumbnail: bytes.baseAddress, thumbnailLength: bytes.count, thumbnailMimeType: memory.keep(thumbnail?.mime))
                    callback(context, request, &reply)
                    }
                }
            }
        }
        withExtendedLifetime(memory) {}
    }
}

final class MediaSession {
    let work: WorkSession
    let store: GrantStore
    let catalog: MediaCatalog
    let handler: TKPMediaLibraryHandler?
    private var timer: DispatchSourceTimer?
    private var rescanTimer: DispatchSourceTimer?
    private let timersCanceled = DispatchGroup()
    private let background = PendingWork()
    private var watcher: CatalogWatch?
    private var rescanPending = false
    private var thumbnails: [String: Thumbnail] = [:]
    private var thumbnailOrder: [String] = []
    private var thumbnailBytes = 0

    init(core: UnsafePointer<TKPInterface>, application: String, directory: String, handler: TKPMediaLibraryHandler?) throws {
        let context = try SharedFileCatalog.storage(application: application, directory: directory)
        work = WorkSession(core: core, worker: context.worker)
        store = context.grants
        self.handler = handler
        catalog = try context.worker.sync { try MediaCatalog(grants: context.grants) }
    }

    func start() {
        let timer = DispatchSource.makeTimerSource(queue: work.worker)
        timer.schedule(deadline: .now(), repeating: .seconds(60), leeway: .seconds(10))
        timer.setEventHandler { [weak self] in
            guard let self else { return }
            let old = catalog.revision
            do {
                try background.check()
                try catalog.reconcileStandardRoots(SharedFileCatalog.standardRoots?() ?? standardMediaRoots())
                try refresh(work: background)
                notifyIfChanged(old)
            } catch {}
        }
        timersCanceled.enter()
        timer.setCancelHandler { [timersCanceled] in timersCanceled.leave() }
        self.timer = timer
        let rescanTimer = DispatchSource.makeTimerSource(queue: work.worker)
        rescanTimer.schedule(deadline: .distantFuture)
        rescanTimer.setEventHandler { [weak self] in self?.rescan() }
        timersCanceled.enter()
        rescanTimer.setCancelHandler { [timersCanceled] in timersCanceled.leave() }
        self.rescanTimer = rescanTimer
        watcher = CatalogWatch(queue: work.worker) { [weak self] in self?.scheduleRescan() }
        rescanTimer.resume()
        timer.resume()
    }

    func stop() {
        background.cancel()
        work.stop()
        let endedWatcher = work.worker.sync {
            timer?.cancel(); timer = nil
            rescanTimer?.cancel(); rescanTimer = nil
            let endedWatcher = watcher
            endedWatcher?.stop()
            watcher = nil
            return endedWatcher
        }
        // Cancellation handlers run on the worker. Drain them before the
        // consumer can close the shared library.
        timersCanceled.wait()
        endedWatcher?.waitUntilStopped()
        work.worker.sync {}
    }

    private func refresh(work: PendingWork) throws {
        watcher?.begin()
        defer { watcher?.finish() }
        try catalog.refresh(work: work, watch: { [weak self] in self?.watcher?.watch($0) })
    }

    private func scheduleRescan() {
        guard !rescanPending else { return }
        rescanPending = true
        rescanTimer?.schedule(deadline: .now() + .milliseconds(500))
    }

    private func rescan() {
        rescanPending = false
        let old = catalog.revision
        do {
            try background.check()
            try refresh(work: background)
            notifyIfChanged(old)
        } catch {}
    }

    private func preview(_ asset: CatalogAsset, width: UInt32, height: UInt32, work: PendingWork) throws -> Thumbnail {
        let key = "\(asset.id):\(asset.file.modified):\(width):\(height)"
        if let cached = thumbnails[key] {
            thumbnailOrder.removeAll { $0 == key }; thumbnailOrder.append(key)
            return cached
        }
        let image = try thumbnail(asset, store: store, width: width, height: height, work: work)
        let capacity = 32 * 1024 * 1024
        if image.bytes.count <= capacity {
            while thumbnailBytes + image.bytes.count > capacity || thumbnailOrder.count >= 128 {
                guard let oldest = thumbnailOrder.first else { break }
                thumbnailOrder.removeFirst()
                thumbnailBytes -= thumbnails.removeValue(forKey: oldest)?.bytes.count ?? 0
            }
            thumbnails[key] = image; thumbnailOrder.append(key); thumbnailBytes += image.bytes.count
        }
        return image
    }

    func notifyIfChanged(_ old: UInt64) {
        let revision = catalog.revision
        guard revision != old else { return }
        thumbnails.removeAll(); thumbnailOrder.removeAll(); thumbnailBytes = 0
        guard let handler, let changed = handler.changed else { return }
        onPump(work.core) { [weak self] in
            guard let self, self.work.active else { return }
            changed(handler.context, revision)
        }
    }

    func perform(_ number: UInt64, request: CatalogOperation, callback: @escaping TKPMediaLibraryCompletion, context: UnsafeMutableRawPointer?) -> TKPStatus {
        guard let pending = work.begin(number) else { return .invalid }
        work.worker.async { [self] in
            let old = catalog.revision
            var reply: CatalogReply
            do { try pending.check(); reply = try execute(request, pending: pending) }
            catch { reply = CatalogReply(result: result(for: error)) }
            reply.revision = catalog.revision
            notifyIfChanged(old)
            let completed = reply
            work.finish(number, work: pending) { completed.send(callback, context: context, request: number) }
        }
        return .success
    }

    private func execute(_ request: CatalogOperation, pending: PendingWork) throws -> CatalogReply {
        switch request.operation {
        case .assets:
            let (assets, next) = try catalog.query(request.query)
            return CatalogReply(assets: assets, cursor: next)
        case .collections:
            let (collections, next) = try catalog.collections(request.query)
            return CatalogReply(collections: collections, cursor: next)
        case .roots:
            try catalog.reconcileAccess()
            return CatalogReply(roots: try catalog.roots().compactMap { try? store.info($0.reference) })
        case .addRoot:
            guard let file = request.file else { throw AccessFailure(.invalid) }
            try catalog.addRoot(file)
            try refresh(work: pending)
        case .removeRoot:
            guard let file = request.file else { throw AccessFailure(.invalid) }
            try catalog.removeRoot(file, exclude: true)
        case .refresh:
            try catalog.reconcileStandardRoots(SharedFileCatalog.standardRoots?() ?? standardMediaRoots())
            try refresh(work: pending)
        case .thumbnail:
            guard let id = request.asset else { throw AccessFailure(.invalid) }
            let asset = try catalog.asset(id)
            return CatalogReply(thumbnail: try preview(asset, width: request.width, height: request.height, work: pending))
        case .editMetadata:
            guard let asset = request.asset, let metadata = request.metadata else { throw AccessFailure(.invalid) }
            try catalog.edit(asset, metadata: metadata, work: pending)
        case .delete:
            guard let asset = request.asset else { throw AccessFailure(.invalid) }
            try catalog.delete(asset)
        case .import:
            guard let file = request.file, let destination = request.destination else { throw AccessFailure(.invalid) }
            let sourcePath = try filePath(file.url)
            let mime = mimeType(sourcePath)
            guard mediaKind(mime) != nil else { throw AccessFailure(.unsupported) }
            _ = try store.copy(source: file, destination: destination, name: request.name ?? leafName(sourcePath), work: pending)
            try refresh(work: pending)
        case .createCollection, .renameCollection, .deleteCollection, .addToCollection, .removeFromCollection, .moveInCollection:
            try catalog.mutateCollection(request)
        case .requestAccess:
            // The POSIX provider can discover accessible media directories. User
            // selection of additional roots is performed by the files picker.
            break
        default: throw AccessFailure(.unsupported)
        }
        return CatalogReply()
    }
}

extension SharedFileCatalog {
    static var mediaSession: MediaSession?
    public static var mediaLibrary: UnsafePointer<TKPMediaLibraryInterface> { mediaTable }
}

private let mediaTable: UnsafePointer<TKPMediaLibraryInterface> = {
    var value = TKPMediaLibraryInterface()
    value.size = UInt32(MemoryLayout<TKPMediaLibraryInterface>.size)
    value.version = UInt32(kTKPMediaLibraryVersion)
    value.start = { application, directory, handler in
        CallbackQueue.shared.start()
        guard let core = SharedFileCatalog.core, let application = string(application), let directory = string(directory),
              SharedFileCatalog.mediaSession == nil,
              handler == nil || handler!.pointee.size >= MemoryLayout<TKPMediaLibraryHandler>.size else { return .invalid }
        do {
            let session = try MediaSession(core: core, application: application, directory: directory, handler: handler?.pointee)
            SharedFileCatalog.mediaSession = session
            session.start()
            return .success
        } catch { return status(for: result(for: error)) }
    }
    value.stop = { SharedFileCatalog.mediaSession?.stop(); SharedFileCatalog.mediaSession = nil; SharedFileCatalog.releaseContext() }
    value.capabilities = {
        var result: TKPMediaLibraryCapabilities = [.query, .roots, .thumbnail, .import, .delete, .collections, .changes]
        #if MediaTags
        result.insert(.editMetadata)
        #endif
        return result
    }
    value.access = { _ in SharedFileCatalog.mediaSession == nil ? .unavailable : .allowed }
    value.perform = { number, operation, callback, context in
        guard let session = SharedFileCatalog.mediaSession, let request = CatalogOperation(operation), let callback else { return .invalid }
        return session.perform(number, request: request, callback: callback, context: context)
    }
    value.cancel = { SharedFileCatalog.mediaSession?.work.cancel($0) }
    value.open = { identifier, mode, output in
        guard let session = SharedFileCatalog.mediaSession, let identifier = string(identifier), let output,
              output.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
        do {
            let file = try session.work.worker.sync {
                try session.catalog.open(identifier, mode: mode)
            }
            output.pointee = file
            return .success
        } catch { return status(for: result(for: error)) }
    }
    return table(value)
}()
#endif
