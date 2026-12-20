#if MediaLibrary
import CTKP
import Foundation
import SQLite
import TKPFileMedia
#if os(Linux)
import Glibc
#else
import Darwin
#endif

struct CatalogRoot {
    let id: String
    let reference: Reference
    let path: String
    let implicit: Bool
}

struct CatalogAsset {
    let id: String
    let kind: TKPMediaKinds
    let availability: TKPMediaAvailability
    let file: FileItem
    let metadata: Metadata
    var capabilities: TKPMediaLibraryCapabilities {
        var value: TKPMediaLibraryCapabilities = [.query]
        if availability == .available && file.access.contains(.write) { value.insert(.delete) }
        if availability == .available && supportsThumbnail(file.mime) && (kind != .audio || metadata.fields.contains(.artwork)) { value.insert(.thumbnail) }
        if availability == .available && file.access.contains(.write) && canEditTags(file.mime) { value.insert(.editMetadata) }
        return value
    }
    func abi(_ memory: ReplyMemory) -> TKPMediaAsset {
        TKPMediaAsset(size: UInt32(MemoryLayout<TKPMediaAsset>.size), identifier: memory.keep(id), kind: kind,
                      availability: availability, capabilities: capabilities, file: file.abi(memory), metadata: metadata.abi(memory))
    }
}

struct CatalogCollection {
    let id: String
    let name: String
    let kind: TKPMediaCollectionKind
    var owned = true
    func abi(_ memory: ReplyMemory) -> TKPMediaCollection {
        TKPMediaCollection(size: UInt32(MemoryLayout<TKPMediaCollection>.size), identifier: memory.keep(id),
                           name: memory.keep(name), kind: kind, capabilities: owned ? .collections : .query, applicationOwned: owned)
    }
}

final class MediaCatalog {
    let grants: GrantStore
    let database: Database
    var revision: UInt64 { (try? database.scalar("SELECT value FROM catalog_revision WHERE id = 1")?.integer).flatMap { $0 }.map { UInt64($0) } ?? 0 }

    init(grants: GrantStore) throws {
        self.grants = grants
        self.database = grants.database
        try database.run("CREATE TABLE IF NOT EXISTS catalog_revision (id INTEGER PRIMARY KEY CHECK (id = 1), value INTEGER NOT NULL)")
        try database.run("INSERT OR IGNORE INTO catalog_revision VALUES (1, 1)")
        try database.run("CREATE TABLE IF NOT EXISTS catalog_exclusions (path TEXT PRIMARY KEY)")
        try database.run("CREATE TABLE IF NOT EXISTS catalog_roots (id TEXT PRIMARY KEY, grant_id TEXT NOT NULL, path TEXT NOT NULL, implicit INTEGER NOT NULL, UNIQUE(grant_id,path))")
        try database.run("""
            CREATE TABLE IF NOT EXISTS catalog_assets (
              id TEXT PRIMARY KEY, root TEXT NOT NULL REFERENCES catalog_roots(id) ON DELETE CASCADE,
              path TEXT NOT NULL, identity TEXT NOT NULL, name TEXT NOT NULL, mime TEXT NOT NULL,
              kind INTEGER NOT NULL, bytes INTEGER NOT NULL, modified REAL NOT NULL,
              width INTEGER NOT NULL, height INTEGER NOT NULL, available INTEGER NOT NULL, seen TEXT NOT NULL,
              UNIQUE(root,path)
            )
            """)
        try database.run("CREATE INDEX IF NOT EXISTS catalog_identity ON catalog_assets(root,identity)")
        try transaction {
            let columns = Set(try database.rows("PRAGMA table_info(catalog_assets)").compactMap { $0[1]?.string })
            let additions = [
                ("folder", "TEXT NOT NULL DEFAULT ''"), ("created", "REAL NOT NULL DEFAULT 0"), ("metadata_fields", "INTEGER NOT NULL DEFAULT 0"), ("metadata_version", "INTEGER NOT NULL DEFAULT 0"),
                ("title", "TEXT"), ("artist", "TEXT"), ("album", "TEXT"), ("album_artist", "TEXT"),
                ("genre", "TEXT"), ("duration", "REAL NOT NULL DEFAULT 0"),
                ("track", "INTEGER NOT NULL DEFAULT 0"), ("disc", "INTEGER NOT NULL DEFAULT 0"),
            ]
            for (name, definition) in additions where !columns.contains(name) {
                try database.run("ALTER TABLE catalog_assets ADD COLUMN " + name + " " + definition)
            }
            let searchColumns = Set(try database.rows("PRAGMA table_info(catalog_search)").compactMap { $0[1]?.string })
            if !searchColumns.contains("artist") {
                try database.run("DROP TRIGGER IF EXISTS catalog_search_insert")
                try database.run("DROP TRIGGER IF EXISTS catalog_search_update")
                try database.run("DROP TRIGGER IF EXISTS catalog_search_delete")
                try database.run("DROP TABLE IF EXISTS catalog_search")
                try database.run("CREATE VIRTUAL TABLE catalog_search USING fts5(id UNINDEXED, name, title, artist, album, album_artist, genre)")
                try database.run("INSERT INTO catalog_search SELECT id,name,title,artist,album,album_artist,genre FROM catalog_assets")
            }
            try database.run("CREATE TRIGGER IF NOT EXISTS catalog_search_insert AFTER INSERT ON catalog_assets BEGIN INSERT INTO catalog_search VALUES (new.id,new.name,new.title,new.artist,new.album,new.album_artist,new.genre); END")
            try database.run("CREATE TRIGGER IF NOT EXISTS catalog_search_update AFTER UPDATE OF name,title,artist,album,album_artist,genre ON catalog_assets BEGIN DELETE FROM catalog_search WHERE id=old.id; INSERT INTO catalog_search VALUES (new.id,new.name,new.title,new.artist,new.album,new.album_artist,new.genre); END")
            try database.run("CREATE TRIGGER IF NOT EXISTS catalog_search_delete AFTER DELETE ON catalog_assets BEGIN DELETE FROM catalog_search WHERE id=old.id; END")
        }
        try database.run("CREATE TABLE IF NOT EXISTS catalog_collections (id TEXT PRIMARY KEY, name TEXT NOT NULL, kind INTEGER NOT NULL)")
        try database.run("CREATE TABLE IF NOT EXISTS catalog_members (collection TEXT NOT NULL REFERENCES catalog_collections(id) ON DELETE CASCADE, asset TEXT NOT NULL REFERENCES catalog_assets(id) ON DELETE CASCADE, position INTEGER NOT NULL, PRIMARY KEY(collection,asset))")
    }

    func transaction<T>(_ block: () throws -> T) throws -> T {
        try database.run("BEGIN IMMEDIATE")
        do { let result = try block(); try database.run("COMMIT"); return result }
        catch { try? database.run("ROLLBACK"); throw error }
    }

    func changed() throws { try database.run("UPDATE catalog_revision SET value = value + 1 WHERE id=1") }

    func roots() throws -> [CatalogRoot] {
        try database.rows("SELECT id,grant_id,path,implicit FROM catalog_roots ORDER BY id").compactMap { row in
            guard let id = row[0]?.string, let grant = row[1]?.string, let path = row[2]?.string,
                  let implicit = row[3]?.integer else { return nil }
            return CatalogRoot(id: id, reference: Reference(grant: grant, url: nativeFileURL(path)),
                               path: path, implicit: implicit != 0)
        }
    }

    func addRoot(_ reference: Reference, implicit: Bool = false) throws {
        let grant = try grants.authorized(reference, access: .read)
        let path = try filePath(reference.url)
        let descriptor = try grant.openItem(path, flags: O_RDONLY | O_DIRECTORY)
        guard isDirectory(try descriptorInfo(descriptor.fd)) else { throw AccessFailure(.invalid) }
        if !implicit {
            _ = try grants.retain(reference)
            try database.run("DELETE FROM catalog_exclusions WHERE path=?", [.text(path)])
        }
        try database.run("INSERT OR IGNORE INTO catalog_roots VALUES(?,?,?,?)",
                         [.text(UUID().uuidString), .text(grant.id), .text(path), .integer(implicit ? 1 : 0)])
        if database.connection.changes > 0 { try changed() }
    }

    func removeRoot(_ reference: Reference, exclude: Bool = false) throws {
        let path = try filePath(reference.url)
        try transaction {
            if exclude { try database.run("INSERT OR IGNORE INTO catalog_exclusions VALUES(?)", [.text(path)]) }
            let removed = try roots().filter { $0.reference.grant == reference.grant && $0.path == path }
            let candidates = try roots().filter { root in !removed.contains { $0.id == root.id } }
            for root in removed {
                for row in try database.rows("SELECT id,path,identity FROM catalog_assets WHERE root=?", [.text(root.id)]) {
                    guard let id = row[0]?.string, let assetPath = row[1]?.string, let identity = row[2]?.string else { continue }
                    for candidate in candidates where assetPath.hasPrefix(candidate.path + "/") || candidate.path == "/" {
                        guard let grant = try? grants.get(candidate.reference.grant), grant.access.contains(.read),
                              let fd = try? grant.openItem(assetPath, flags: O_RDONLY),
                              let info = try? descriptorInfo(fd.fd), "\(info.st_dev):\(info.st_ino)" == identity else { continue }
                        try database.run("UPDATE OR IGNORE catalog_assets SET root=? WHERE id=?", [.text(candidate.id), .text(id)])
                        break
                    }
                }
            }
            try database.run("DELETE FROM catalog_roots WHERE grant_id=? AND path=?", [.text(reference.grant), .text(path)])
            if database.connection.changes > 0 { try changed() }
        }
    }

    func reconcileStandardRoots(_ paths: [String]) throws {
        let available = Set(paths.compactMap { try? canonicalPath($0) })
        let expected = Set(paths.compactMap { try? filePath($0) }).union(available)
        for root in try roots() where root.implicit && !expected.contains(root.path) {
            try removeRoot(root.reference)
        }
        let exclusions = Set(try database.rows("SELECT path FROM catalog_exclusions").compactMap { $0[0]?.string })
        for path in available.sorted() where !exclusions.contains(path) {
            // An existing grant may refer to an unplugged/replaced directory. Only
            // implicit OS-accessible standard directories may be re-authorized.
            let accessFlags: TKPFileAccess = access(path, W_OK) == 0 ? [.read, .write] : .read
            guard let grant = try? grants.issue(path: path, access: accessFlags, directory: true, implicit: true) else { continue }
            try addRoot(grant.reference(), implicit: true)
        }
    }

    /// Revoked grants are deleted even when no scan has been requested.
    func reconcileAccess() throws {
        for root in try roots() {
            do {
                let grant = try grants.get(root.reference.grant)
                _ = try grant.openItem(root.path, flags: O_RDONLY | O_DIRECTORY)
            } catch let failure as AccessFailure where failure.result == .denied {
                try removeRoot(root.reference)
            } catch let failure as AccessFailure where failure.result == .notFound || failure.result == .unavailable {
                try database.run("UPDATE catalog_assets SET available=0 WHERE root=? AND available != 0", [.text(root.id)])
                if database.connection.changes > 0 { try changed() }
            }
        }
    }

    func refresh(work: PendingWork, watch: ((Descriptor) -> Void)? = nil) throws {
        try reconcileAccess()
        for root in try roots() {
            try work.check()
            let grant = try grants.get(root.reference.grant)
            do {
                let directory = try grant.openItem(root.path, flags: O_RDONLY | O_DIRECTORY)
                let rootInfo = try descriptorInfo(directory.fd)
                try transaction {
                    let token = UUID().uuidString
                    var modified = false
                    try scan(directory: directory, path: root.path, root: root, grant: grant, device: rootInfo.st_dev,
                             token: token, depth: 0, modified: &modified, work: work, watch: watch)
                    try work.check()
                    try database.run("DELETE FROM catalog_assets WHERE root=? AND seen != ?", [.text(root.id), .text(token)])
                    if modified || database.connection.changes > 0 { try changed() }
                }
            } catch let failure as AccessFailure {
                if failure.result == .canceled { throw failure }
                // A failed or interrupted traversal cannot prove deletion.
                try database.run("UPDATE catalog_assets SET available=0 WHERE root=? AND available != 0", [.text(root.id)])
                if database.connection.changes > 0 { try changed() }
            }
        }
    }

    private var metadataVersion: Int64 {
        #if MediaFFmpeg
        return 6
        #else
        return 5
        #endif
    }

    private func scan(directory: Descriptor, path: String, root: CatalogRoot, grant: Grant, device: dev_t,
                      token: String, depth: Int, modified: inout Bool, work: PendingWork, watch: ((Descriptor) -> Void)?) throws {
        guard depth < 128 else { throw AccessFailure(.unavailable) }
        watch?(directory)
        for name in try directoryContents(directory) {
            try work.check()
            var info = stat()
            if fstatat(directory.fd, name, &info, AT_SYMLINK_NOFOLLOW) != 0 {
                let failure = failureFromErrno()
                if failure.result == .denied || failure.result == .notFound { continue }
                throw failure
            }
            let child = joined(path, name)
            if isDirectory(info) {
                // Descendant mounts are separately selectable roots.
                guard info.st_dev == device else { continue }
                let fd: Descriptor
                do { fd = try Descriptor(openat(directory.fd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)) }
                catch let failure as AccessFailure where failure.result == .denied || failure.result == .notFound { continue }
                let current = try descriptorInfo(fd.fd)
                guard current.st_dev == device, current.st_ino == info.st_ino else { throw AccessFailure(.unavailable) }
                try scan(directory: fd, path: child, root: root, grant: grant, device: device, token: token,
                         depth: depth + 1, modified: &modified, work: work, watch: watch)
                continue
            }
            guard isRegular(info), let mime = mimeType(child), let kind = mediaKind(mime) else { continue }
            let descriptor: Descriptor
            do { descriptor = try grant.openItem(child, flags: O_RDONLY) }
            catch let failure as AccessFailure where failure.result == .denied || failure.result == .notFound { continue }
            let opened = try descriptorInfo(descriptor.fd)
            guard opened.st_dev == info.st_dev, opened.st_ino == info.st_ino else { throw AccessFailure(.unavailable) }
            let identity = "\(info.st_dev):\(info.st_ino)"
            let mtime = modificationTime(info)
            // An overlapping selected root must not duplicate an asset already
            // reachable through a different current grant.
            if let other = try database.rows("SELECT id,available FROM catalog_assets WHERE root!=? AND path=? AND identity=? ORDER BY available DESC LIMIT 1",
                                             [.text(root.id), .text(child), .text(identity)]).first {
                if other[1]?.integer == 1 { continue }
                try database.run("UPDATE OR IGNORE catalog_assets SET root=? WHERE id=?", [.text(root.id), other[0]])
            }
            let existing = try database.rows("SELECT id,identity,bytes,modified,available,metadata_version FROM catalog_assets WHERE root=? AND path=?",
                                             [.text(root.id), .text(child)]).first
            if let existing, existing[1]?.string == identity,
               existing[2]?.integer == Int64(info.st_size), existing[3]?.double == mtime, existing[4]?.integer == 1, existing[5]?.integer == metadataVersion {
                try database.run("UPDATE catalog_assets SET seen=? WHERE id=?", [.text(token), existing[0]])
                continue
            }
            // A replacement gets a new identity; a rename can retain the ID if
            // its former path no longer names the same file.
            var id: String? = existing?[1]?.string == identity ? existing?[0]?.string : nil
            if let existing, id == nil {
                try database.run("DELETE FROM catalog_assets WHERE id=?", [existing[0]])
            }
            if id == nil {
                for row in try database.rows("SELECT id,path FROM catalog_assets WHERE root=? AND identity=? AND seen != ?", [.text(root.id), .text(identity), .text(token)]) {
                    guard let former = row[1]?.string else { continue }
                    if (try? grant.openItem(former, flags: O_RDONLY)) == nil { id = row[0]?.string; break }
                }
            }
            var metadata = probeMetadata(descriptor, kind: kind)
            if metadata.title == nil { metadata.title = (name as NSString).deletingPathExtension; metadata.fields.insert(.title) }
            metadata.fields.insert(.modified)
            try database.run("""
                INSERT INTO catalog_assets
                (id,root,path,identity,name,mime,kind,bytes,modified,width,height,available,seen,
                 folder,created,metadata_fields,metadata_version,title,artist,album,album_artist,genre,duration,track,disc)
                VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)
                ON CONFLICT(id) DO UPDATE SET path=excluded.path,identity=excluded.identity,name=excluded.name,mime=excluded.mime,
                kind=excluded.kind,bytes=excluded.bytes,modified=excluded.modified,width=excluded.width,height=excluded.height,
                available=excluded.available,seen=excluded.seen,folder=excluded.folder,created=excluded.created,metadata_fields=excluded.metadata_fields,metadata_version=excluded.metadata_version,
                title=excluded.title,artist=excluded.artist,album=excluded.album,album_artist=excluded.album_artist,
                genre=excluded.genre,duration=excluded.duration,track=excluded.track,disc=excluded.disc
                """, [.text(id ?? UUID().uuidString), .text(root.id), .text(child), .text(identity), .text(name), .text(mime),
                      .integer(Int64(kind.rawValue)), .integer(Int64(info.st_size)), .double(mtime),
                      .integer(Int64(metadata.width)), .integer(Int64(metadata.height)), .integer(1), .text(token),
                      .text(parentPath(child)), .double(metadata.created), .integer(Int64(metadata.fields.rawValue)), .integer(metadataVersion), metadata.title.map(Binding.text),
                      metadata.artist.map(Binding.text), metadata.album.map(Binding.text), metadata.albumArtist.map(Binding.text),
                      metadata.genre.map(Binding.text), .double(metadata.duration), .integer(Int64(metadata.track)), .integer(Int64(metadata.disc))])
            modified = true
        }
    }

    private let assetColumns = "a.id,a.path,a.identity,a.name,a.mime,a.kind,a.bytes,a.modified,a.width,a.height,a.available,r.grant_id,a.metadata_fields,a.title,a.artist,a.album,a.album_artist,a.genre,a.duration,a.track,a.disc,a.created"

    private func asset(_ row: [Binding?]) throws -> CatalogAsset? {
        guard let id = row[0]?.string, let path = row[1]?.string, let identity = row[2]?.string, let name = row[3]?.string,
              let mime = row[4]?.string, let kind = row[5]?.integer, let bytes = row[6]?.integer, let modified = row[7]?.double,
              let width = row[8]?.integer, let height = row[9]?.integer, let online = row[10]?.integer,
              let grantID = row[11]?.string else { return nil }
        let grant = try grants.get(grantID)
        if online != 0 {
            guard let descriptor = try? grant.openItem(path, flags: O_RDONLY), let info = try? descriptorInfo(descriptor.fd),
                  "\(info.st_dev):\(info.st_ino)" == identity else { return nil }
        }
        var metadata = Metadata()
        metadata.fields = TKPMediaMetadataFields(rawValue: UInt32(clamping: row[12]?.integer ?? 0))
        metadata.fields.insert(.modified)
        metadata.modified = modified
        metadata.title = row[13]?.string
        metadata.artist = row[14]?.string
        metadata.album = row[15]?.string
        metadata.albumArtist = row[16]?.string
        metadata.genre = row[17]?.string
        metadata.duration = row[18]?.double ?? 0
        metadata.track = UInt32(clamping: row[19]?.integer ?? 0)
        metadata.disc = UInt32(clamping: row[20]?.integer ?? 0)
        metadata.created = row[21]?.double ?? 0
        if metadata.title == nil { metadata.title = (name as NSString).deletingPathExtension; metadata.fields.insert(.title) }
        if width > 0 && height > 0 {
            metadata.fields.insert(.dimensions)
            metadata.width = UInt32(width); metadata.height = UInt32(height)
        }
        let file = FileItem(reference: grant.reference(path), identifier: identity, name: name, mime: mime, kind: .regular,
                            access: grant.access, capabilities: online != 0 ? .open : [], bytes: bytes, modified: modified)
        return CatalogAsset(id: id, kind: TKPMediaKinds(rawValue: UInt32(kind)), availability: online != 0 ? .available : .offline,
                            file: file, metadata: metadata)
    }

    func asset(_ id: String) throws -> CatalogAsset {
        try reconcileAccess()
        guard let row = try database.rows("SELECT " + assetColumns + " FROM catalog_assets a JOIN catalog_roots r ON r.id=a.root WHERE a.id=?", [.text(id)]).first,
              let value = try asset(row) else { throw AccessFailure(.notFound) }
        return value
    }

    func query(_ query: CatalogQuery) throws -> ([CatalogAsset], String?) {
        try reconcileAccess()
        let revision = self.revision
        let offset = try query.offset(revision: revision)
        var sql = "SELECT " + assetColumns + " FROM catalog_assets a JOIN catalog_roots r ON r.id=a.root"
        var arguments: [Binding?] = []
        var nativeCollection = false
        if let collection = query.collection, !collection.hasPrefix("folder:") && !collection.hasPrefix("album:") {
            sql += " JOIN catalog_members m ON m.asset=a.id AND m.collection=?"
            arguments.append(.text(collection))
        }
        sql += " WHERE 1=1"
        if let collection = query.collection, collection.hasPrefix("folder:") || collection.hasPrefix("album:") {
            nativeCollection = true
            let parts = collection.split(separator: ":", omittingEmptySubsequences: false)
            guard parts.count == 3, let value = decodeHex(String(parts[2])) else { throw AccessFailure(.invalid) }
            if collection.hasPrefix("folder:") {
                sql += " AND a.root=? AND a.folder=?"
                arguments += [.text(String(parts[1])), .text(value)]
            } else {
                guard let artist = decodeHex(String(parts[1])) else { throw AccessFailure(.invalid) }
                sql += " AND COALESCE(a.album_artist,a.artist,'')=? AND a.album=?"
                arguments += [.text(artist), .text(value)]
            }
        }
        if !query.kinds.isEmpty { sql += " AND (a.kind & ?) != 0"; arguments.append(.integer(Int64(query.kinds.rawValue))) }
        if let search = query.search, !search.isEmpty {
            sql += " AND a.id IN (SELECT id FROM catalog_search WHERE catalog_search MATCH ?)"
            arguments.append(.text("\"" + search.replacingOccurrences(of: "\"", with: "\"\"") + "\""))
        }
        let order: String
        switch query.sort {
        case .name: order = "a.name COLLATE NOCASE"
        case .modified: order = "a.modified"
        case .created: order = "a.created"
        case .collectionOrder where query.collection != nil && !nativeCollection: order = "m.position"
        default: order = "a.id"
        }
        sql += " ORDER BY " + order + (query.descending ? " DESC" : " ASC") + ",a.id LIMIT ? OFFSET ?"
        arguments.append(.integer(Int64(query.limit + 1))); arguments.append(.integer(Int64(offset)))
        let rows = try database.rows(sql, arguments)
        let values = try rows.prefix(query.limit).compactMap(asset)
        return (values, rows.count > query.limit ? query.cursor(revision: revision, offset: offset + query.limit) : nil)
    }

    func collections(_ query: CatalogQuery) throws -> ([CatalogCollection], String?) {
        try reconcileAccess()
        let revision = self.revision
        let offset = try query.offset(revision: revision)
        let kinds = query.kinds.isEmpty ? 7 : Int64(query.kinds.rawValue)
        let rows = try database.rows("""
            SELECT id,name,kind,owned FROM (
                SELECT id,name,kind,1 AS owned FROM catalog_collections
                UNION ALL
                SELECT 'folder:' || root || ':' || hex(folder),folder,2,0 FROM catalog_assets
                  WHERE folder != '' AND (kind & ?) != 0 GROUP BY root,folder
                UNION ALL
                SELECT 'album:' || hex(COALESCE(album_artist,artist,'')) || ':' || hex(album),album,0,0 FROM catalog_assets
                  WHERE album IS NOT NULL AND album != '' AND (kind & ?) != 0 GROUP BY COALESCE(album_artist,artist,''),album
            ) WHERE (? = '' OR instr(lower(name),lower(?)) > 0)
            ORDER BY name,id LIMIT ? OFFSET ?
            """, [.integer(kinds), .integer(kinds), .text(query.search ?? ""), .text(query.search ?? ""),
                   .integer(Int64(query.limit + 1)), .integer(Int64(offset))])
        let values = rows.prefix(query.limit).compactMap { row -> CatalogCollection? in
            guard let id = row[0]?.string, let name = row[1]?.string, let raw = row[2]?.integer,
                  let kind = TKPMediaCollectionKind(rawValue: Int32(raw)), let owned = row[3]?.integer else { return nil }
            return CatalogCollection(id: id, name: kind == .folder ? leafName(name) : name, kind: kind, owned: owned != 0)
        }
        return (values, rows.count > query.limit ? query.cursor(revision: revision, offset: offset + query.limit) : nil)
    }

    private func decodeHex(_ value: String) -> String? {
        guard value.utf8.count % 2 == 0 else { return nil }
        var bytes: [UInt8] = []
        var index = value.startIndex
        while index < value.endIndex {
            let end = value.index(index, offsetBy: 2)
            guard let byte = UInt8(value[index..<end], radix: 16) else { return nil }
            bytes.append(byte); index = end
        }
        return String(bytes: bytes, encoding: .utf8)
    }

    func mutateCollection(_ request: CatalogOperation) throws {
        if let id = request.collection, id.hasPrefix("folder:") || id.hasPrefix("album:") { throw AccessFailure(.unsupported) }
        if request.operation == .addToCollection || request.operation == .moveInCollection {
            guard let asset = request.asset else { throw AccessFailure(.invalid) }
            _ = try self.asset(asset)
        }
        try transaction {
            switch request.operation {
            case .createCollection:
                guard let name = request.name, !name.isEmpty, request.collectionKind == .album || request.collectionKind == .playlist else { throw AccessFailure(.invalid) }
                try database.run("INSERT INTO catalog_collections VALUES(?,?,?)", [.text(UUID().uuidString), .text(name), .integer(Int64(request.collectionKind.rawValue))])
            case .renameCollection, .deleteCollection:
                guard let collection = request.collection else { throw AccessFailure(.invalid) }
                if request.operation == .renameCollection {
                    guard let name = request.name, !name.isEmpty else { throw AccessFailure(.invalid) }
                    try database.run("UPDATE catalog_collections SET name=? WHERE id=?", [.text(name), .text(collection)])
                } else { try database.run("DELETE FROM catalog_collections WHERE id=?", [.text(collection)]) }
                guard database.connection.changes > 0 else { throw AccessFailure(.notFound) }
            case .addToCollection, .removeFromCollection, .moveInCollection:
                guard let collection = request.collection, let asset = request.asset else { throw AccessFailure(.invalid) }
                var items = try database.rows("SELECT asset FROM catalog_members WHERE collection=? ORDER BY position", [.text(collection)]).compactMap { $0[0]?.string }
                let existed = items.contains(asset)
                items.removeAll { $0 == asset }
                if request.operation == .addToCollection { items.append(asset) }
                else if request.operation == .moveInCollection {
                    guard existed else { throw AccessFailure(.notFound) }
                    items.insert(asset, at: min(Int(request.index), items.count))
                }
                try database.run("DELETE FROM catalog_members WHERE collection=?", [.text(collection)])
                for (index, id) in items.enumerated() {
                    try database.run("INSERT INTO catalog_members VALUES(?,?,?)", [.text(collection), .text(id), .integer(Int64(index))])
                }
            default: throw AccessFailure(.unsupported)
            }
            try changed()
        }
    }

    func open(_ identifier: String, mode: TKPFileMode) throws -> TKPFileDescriptor {
        let asset = try self.asset(identifier)
        // Verify the actual open descriptor before truncating a writable asset.
        let opened = try grants.open(asset.file.reference, mode: mode == .write ? .readWrite : mode)
        var result = opened
        do {
            let info = try descriptorInfo(opened.descriptor)
            guard "\(info.st_dev):\(info.st_ino)" == asset.file.identifier else { throw AccessFailure(.stale) }
            if mode == .write {
                guard ftruncate(opened.descriptor, 0) == 0 else { throw failureFromErrno() }
                result.length = -1
            }
            return result
        } catch { close(opened.descriptor); throw error }
    }

    func edit(_ identifier: String, metadata: Metadata, work: PendingWork) throws {
        let asset = try self.asset(identifier)
        guard canEditTags(asset.file.mime), !metadata.fields.isEmpty,
              metadata.fields.isSubset(of: [.title, .artist, .album, .genre, .track]) else { throw AccessFailure(.unsupported) }
        let grant = try grants.authorized(asset.file.reference, access: [.read, .write])
        let source = try grant.openItem(asset.file.reference.url, flags: O_RDONLY)
        let original = try descriptorInfo(source.fd)
        guard "\(original.st_dev):\(original.st_ino)" == asset.file.identifier else { throw AccessFailure(.stale) }
        let (directory, leaf) = try grant.parent(asset.file.reference.url)
        let stage = ".tunki-tags-" + UUID().uuidString
        let temporary = try Descriptor(openat(directory.fd, stage, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, original.st_mode & 0o777))
        defer { _ = unlinkat(directory.fd, stage, 0) }
        try copyFile(source, destination: temporary, work: work)
        let memory = ReplyMemory()
        let status = TKPFileMediaWriteTags(temporary.fd, memory.keep(asset.file.mime), metadata.fields.rawValue,
                                           memory.keep(metadata.title), memory.keep(metadata.artist), memory.keep(metadata.album),
                                           memory.keep(metadata.genre), metadata.track)
        withExtendedLifetime(memory) {}
        guard status == 0 else { throw AccessFailure(status == 1 ? .unsupported : .ioError) }
        try work.check()
        var current = stat()
        guard fstatat(directory.fd, leaf, &current, AT_SYMLINK_NOFOLLOW) == 0,
              current.st_ino == original.st_ino, current.st_dev == original.st_dev,
              current.st_size == original.st_size, modificationTime(current) == modificationTime(original) else {
            throw AccessFailure(.stale)
        }
        guard fsync(temporary.fd) == 0, renameat(directory.fd, stage, directory.fd, leaf) == 0 else { throw failureFromErrno() }
        // The replacement is an explicit mutation of this asset, so retain its
        // catalog identity and re-probe its actual tags on the next scan.
        let changedInfo = try descriptorInfo(temporary.fd)
        try transaction {
            try database.run("UPDATE catalog_assets SET identity=?,metadata_version=0 WHERE id=?",
                             [.text("\(changedInfo.st_dev):\(changedInfo.st_ino)"), .text(identifier)])
            try changed()
        }
        try refresh(work: work)
    }

    func delete(_ identifier: String) throws {
        let value = try asset(identifier)
        try grants.remove(value.file.reference)
        try transaction {
            try database.run("DELETE FROM catalog_assets WHERE id=?", [.text(identifier)])
            try changed()
        }
    }
}
#endif
