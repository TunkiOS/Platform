#if MediaLibrary
import CTKP
import Foundation
import TKPBackendCore
import TKPFileCatalog
#if os(Linux)
import Glibc
#else
import Darwin
#endif

func check(_ condition: @autoclosure () -> Bool, _ message: String, line: Int = #line) {
    if !condition() { fatalError("line \(line): \(message)") }
}

let core = TKPBackendGetInterface(UInt32(kTKPVersion))!
var host = TKPHost()
host.size = UInt32(MemoryLayout<TKPHost>.size)
host.deliverEvent = { _, _ in }
check(core.pointee.initialize(&host) == .success, "initialize")
defer { core.pointee.shutdown() }
let temporary = FileManager.default.temporaryDirectory.appendingPathComponent("tkp-file-catalog-" + UUID().uuidString)
let root = temporary.appendingPathComponent("media")
let state = temporary.appendingPathComponent("state")
try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
try FileManager.default.createDirectory(at: state, withIntermediateDirectories: true)
defer { try? FileManager.default.removeItem(at: temporary) }
let photo = root.appendingPathComponent("photo.png")
let outside = temporary.appendingPathComponent("secret.txt")
try Data([137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,10,0,0,0,20]).write(to: photo)
try Data("secret".utf8).write(to: outside)
try FileManager.default.createSymbolicLink(at: root.appendingPathComponent("escape.png"), withDestinationURL: outside)

SharedFileCatalog.configure(core: core, picker: { _, completion in completion(.success, [root.path]) }, standardRoots: { [] })
let files = SharedFileCatalog.files.pointee
let media = SharedFileCatalog.mediaLibrary.pointee
func start(_ app: String) {
    check(app.withCString { app in state.path.withCString { files.start(app, $0) } } == .success, "start files")
    check(app.withCString { app in state.path.withCString { media.start(app, $0, nil) } } == .success, "start media")
}
start("test")
var number: UInt64 = 0
var fileOutcome: TKPAccessResult?
var selectedGrant = "", selectedURL = ""
let fileCompletion: TKPFileCompletion = { _, _, reply in
    guard let reply else { fatalError("no reply") }
    fileOutcome = reply.pointee.result
    if reply.pointee.itemCount > 0, let item = reply.pointee.items {
        selectedGrant = String(cString: item.pointee.reference.grant)
        selectedURL = String(cString: item.pointee.reference.url)
    }
}
func pumpUntil(_ done: () -> Bool) {
    for _ in 0..<400 {
        if done() { return }
        _ = core.pointee.pumpEvents(0.025)
    }
    fatalError("completion timed out")
}
var picker = TKPFilePickerRequest()
picker.size = UInt32(MemoryLayout<TKPFilePickerRequest>.size)
picker.kind = .directory; picker.access = [.read, .write]
number += 1
check(files.pick(number, &picker, fileCompletion, nil) == .success, "pick")
pumpUntil { fileOutcome != nil }
check(fileOutcome == .success && !selectedGrant.isEmpty, "picker grant \(String(describing: fileOutcome?.rawValue)) \(selectedGrant) \(selectedURL)")
let grant = selectedGrant, url = selectedURL
func useReference<T>(_ target: String = url, _ body: (UnsafePointer<TKPFileReference>) -> T) -> T {
    grant.withCString { grant in target.withCString { target in
        var reference = TKPFileReference(size: UInt32(MemoryLayout<TKPFileReference>.size), grant: grant, url: target)
        return withUnsafePointer(to: &reference, body)
    } }
}
var file = TKPFileDescriptor()
file.size = UInt32(MemoryLayout<TKPFileDescriptor>.size)
check(useReference(url + "/photo.png") { files.openReference($0, .read, &file) } == .success, "open")
check(file.length == 24, "length")
close(file.descriptor)
check(useReference(url + "/escape.png") { files.openReference($0, .read, &file) } != .success, "symlink escape rejected")
check(useReference(outside.absoluteString) { files.openReference($0, .read, &file) } != .success, "outside grant rejected")
func fileOperation(_ op: TKPFileOperation) -> TKPAccessResult {
    fileOutcome = nil; number += 1
    let accepted = useReference { reference in
        var request = TKPFileRequest()
        request.size = UInt32(MemoryLayout<TKPFileRequest>.size)
        request.operation = op; request.source = reference
        return files.perform(number, &request, fileCompletion, nil)
    }
    check(accepted == .success, "file operation accepted")
    pumpUntil { fileOutcome != nil }
    return fileOutcome!
}
check(fileOperation(.retain) == .success, "retain")

var mediaOutcome: TKPAccessResult?
var assets: [String] = []
var dimensions: (UInt32, UInt32) = (0,0)
var collectionIDs: [String] = []
let mediaCompletion: TKPMediaLibraryCompletion = { _, _, reply in
    guard let reply else { fatalError("no reply") }
    mediaOutcome = reply.pointee.result
    assets = (0..<reply.pointee.assetCount).map { String(cString: reply.pointee.assets[$0].identifier) }
    if let asset = reply.pointee.assets, reply.pointee.assetCount > 0 { dimensions = (asset.pointee.metadata.width, asset.pointee.metadata.height) }
    collectionIDs = (0..<reply.pointee.collectionCount).map { String(cString: reply.pointee.collections[$0].identifier) }
}
func mediaOperation(_ op: TKPMediaLibraryOperation, configure: (inout TKPMediaLibraryRequest) -> Void = { _ in }) -> TKPAccessResult {
    mediaOutcome = nil; number += 1
    var request = TKPMediaLibraryRequest()
    request.size = UInt32(MemoryLayout<TKPMediaLibraryRequest>.size)
    request.operation = op
    configure(&request)
    check(media.perform(number, &request, mediaCompletion, nil) == .success, "media operation accepted")
    pumpUntil { mediaOutcome != nil }
    return mediaOutcome!
}
check(useReference { reference in mediaOperation(.addRoot) { $0.file = reference } } == .success, "add root")
check(mediaOperation(.assets) == .success && assets.count == 1, "index only authorized photo")
check(dimensions == (10,20), "metadata")
let originalID = assets[0]
let renamed = root.appendingPathComponent("renamed.png")
try FileManager.default.moveItem(at: photo, to: renamed)
check(mediaOperation(.refresh) == .success, "refresh rename")
check(mediaOperation(.assets) == .success && assets == [originalID], "stable asset after rename")
check("Favorites".withCString { name in mediaOperation(.createCollection) { $0.name = name; $0.collectionKind = .album } } == .success, "collection")
check(mediaOperation(.collections) == .success && collectionIDs.count == 1, "query collection")
let collection = collectionIDs[0]
check(collection.withCString { collection in originalID.withCString { asset in mediaOperation(.addToCollection) { $0.collection = collection; $0.asset = asset } } } == .success, "membership")
files.stop(); media.stop()
start("test")
check(mediaOperation(.assets) == .success && assets == [originalID], "persistent media identity")
check(useReference(url + "/renamed.png") { files.openReference($0, .read, &file) } == .success, "persistent grant")
close(file.descriptor)
check(fileOperation(.release) == .success, "release")
check(mediaOperation(.assets) == .success && assets.isEmpty, "revocation removes catalog entries")
check(useReference(url + "/renamed.png") { files.openReference($0, .read, &file) } != .success, "revocation prevents reopening")
files.stop(); media.stop()
start("another-app")
check(mediaOperation(.collections) == .success && collectionIDs.isEmpty, "application isolation")
files.stop(); media.stop()
print("file and media catalog tests passed")
#else
print("Enable the MediaLibrary trait to run the shared catalog tests")
#endif
