#if os(Android) && AndroidCore && AndroidServices && AndroidFiles
import CTKP
import Foundation

private final class ReplyStrings {
    var allocations: [UnsafeMutablePointer<CChar>] = []
    func keep(_ string: String?) -> UnsafePointer<CChar>? {
        guard let string, let value = strdup(string) else { return nil }
        allocations.append(value); return UnsafePointer(value)
    }
    deinit { allocations.forEach { free($0) } }
}

private struct FileRequestCompletion {
    let callback: TKPFileCompletion
    let context: UnsafeMutableRawPointer?
}
private struct MediaRequestCompletion {
    let callback: TKPMediaLibraryCompletion
    let context: UnsafeMutableRawPointer?
}
private var fileRequests: [UInt64: FileRequestCompletion] = [:]
private var mediaRequests: [UInt64: MediaRequestCompletion] = [:]
private var mediaHandler = TKPMediaLibraryHandler()

private func reference(_ pointer: UnsafePointer<TKPFileReference>?) -> Fields? {
    guard let pointer, pointer.pointee.size >= MemoryLayout<TKPFileReference>.size,
          let grant = text(pointer.pointee.grant), let url = text(pointer.pointee.url) else { return nil }
    return ["grant": grant, "url": url]
}
private func start(_ name: String, _ application: UnsafePointer<CChar>?, _ directory: UnsafePointer<CChar>?) -> TKPStatus {
    guard let application = text(application), let directory = text(directory), !application.isEmpty else { return .invalid }
    return issue(name, ["application": application, "directory": directory])
}
private func descriptor(_ result: Fields, _ output: UnsafeMutablePointer<TKPFileDescriptor>?) -> TKPStatus {
    guard let output, output.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
    let status = resultStatus(result)
    guard status == .success else { return status }
    guard let fd = result["descriptor"] as? NSNumber, fd.int32Value >= 0 else { return .unavailable }
    output.pointee = TKPFileDescriptor(size: UInt32(MemoryLayout<TKPFileDescriptor>.size), descriptor: fd.int32Value,
                                      offset: (result["offset"] as? NSNumber)?.int64Value ?? 0,
                                      length: (result["length"] as? NSNumber)?.int64Value ?? -1,
                                      seekable: result["seekable"] as? Bool ?? false)
    return .success
}

func extendAndroidFiles(_ value: inout TKPFilesInterface) {
    value.start = { start("files.start", $0, $1) }
    value.stop = { _ = command("files.stop") }
    value.capabilities = {
        TKPFileCapabilities(rawValue: UInt32(clamping: number(command("files.capabilities"), "capabilities")))
    }
    value.pick = { request, configurationPointer, callback, context in
        guard let configurationPointer, configurationPointer.pointee.size >= MemoryLayout<TKPFilePickerRequest>.size, let callback,
              fileRequests[request] == nil else { return .invalid }
        let configuration = configurationPointer.pointee
        guard configuration.mimeTypeCount >= 0, configuration.mimeTypeCount <= 256,
              configuration.mimeTypeCount == 0 || configuration.mimeTypes != nil else { return .invalid }
        let data: Fields = ["request": String(request), "kind": configuration.kind.rawValue, "name": text(configuration.suggestedName) ?? "",
                            "title": text(configuration.title) ?? "", "types": strings(configuration.mimeTypes, configuration.mimeTypeCount),
                            "access": configuration.access.rawValue, "multiple": configuration.multiple]
        fileRequests[request] = FileRequestCompletion(callback: callback, context: context)
        let result = issue("files.pick", data)
        if result != .success { fileRequests.removeValue(forKey: request) }
        return result
    }
    value.perform = { request, operationPointer, callback, context in
        guard let operationPointer, operationPointer.pointee.size >= MemoryLayout<TKPFileRequest>.size, let callback,
              fileRequests[request] == nil else { return .invalid }
        let operation = operationPointer.pointee
        var fields: Fields = ["request": String(request), "operation": operation.operation.rawValue,
                              "access": operation.access.rawValue, "limit": operation.limit, "recursive": operation.recursive]
        if let source = reference(operation.source) { fields["source"] = source }
        if let destination = reference(operation.destination) { fields["destination"] = destination }
        if let name = text(operation.name) { fields["name"] = name }
        if let mime = text(operation.mimeType) { fields["mime"] = mime }
        if let cursor = text(operation.cursor) { fields["cursor"] = cursor }
        fileRequests[request] = FileRequestCompletion(callback: callback, context: context)
        let status = issue("files.perform", fields)
        if status != .success { fileRequests.removeValue(forKey: request) }
        return status
    }
    value.openReference = { ref, mode, output in
        guard let ref = reference(ref), let output, output.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
        return descriptor(command("files.openReference", ["reference": ref, "mode": mode.rawValue]), output)
    }
    value.cancel = { _ = command("files.cancel", ["request": String($0)]) }
}

private func fileInfo(_ value: Fields, _ memory: ReplyStrings) -> TKPFileInfo {
    let reference = TKPFileReference(size: UInt32(MemoryLayout<TKPFileReference>.size),
                                     grant: memory.keep(value["grant"] as? String), url: memory.keep(value["url"] as? String))
    return TKPFileInfo(size: UInt32(MemoryLayout<TKPFileInfo>.size), reference: reference,
                       identifier: memory.keep(value["identifier"] as? String), name: memory.keep(value["name"] as? String),
                       mimeType: memory.keep(value["mime"] as? String),
                       kind: TKPFileKind(rawValue: Int32(number(value,"kind"))) ?? .unknown,
                       access: TKPFileAccess(rawValue: UInt32(clamping: number(value,"access"))),
                       capabilities: TKPFileCapabilities(rawValue: UInt32(clamping: number(value,"capabilities"))),
                       byteCount: (value["bytes"] as? NSNumber)?.int64Value ?? -1,
                       modifiedTime: (value["modified"] as? NSNumber)?.doubleValue ?? .nan)
}
private func metadata(_ value: Fields, _ memory: ReplyStrings) -> TKPMediaMetadata {
    TKPMediaMetadata(size: UInt32(MemoryLayout<TKPMediaMetadata>.size),
                     fields: TKPMediaMetadataFields(rawValue: UInt32(clamping: number(value,"fields"))),
                     title: memory.keep(value["title"] as? String), artist: memory.keep(value["artist"] as? String),
                     album: memory.keep(value["album"] as? String), albumArtist: memory.keep(value["albumArtist"] as? String),
                     genre: memory.keep(value["genre"] as? String), duration: decimal(value,"duration"),
                     width: UInt32(clamping:number(value,"width")), height: UInt32(clamping:number(value,"height")),
                     track: UInt32(clamping:number(value,"track")), disc: UInt32(clamping:number(value,"disc")),
                     createdTime: decimal(value,"created"), modifiedTime: decimal(value,"modified"))
}
private func mediaAsset(_ value: Fields, _ memory: ReplyStrings) -> TKPMediaAsset {
    TKPMediaAsset(size: UInt32(MemoryLayout<TKPMediaAsset>.size), identifier: memory.keep(value["identifier"] as? String),
                  kind: TKPMediaKinds(rawValue: UInt32(clamping:number(value,"kind"))),
                  availability: TKPMediaAvailability(rawValue: Int32(number(value,"availability"))) ?? .offline,
                  capabilities: TKPMediaLibraryCapabilities(rawValue: UInt32(clamping:number(value,"capabilities"))),
                  file: fileInfo(value["file"] as? Fields ?? [:],memory), metadata: metadata(value["metadata"] as? Fields ?? [:],memory))
}
private func mediaCollection(_ value: Fields, _ memory: ReplyStrings) -> TKPMediaCollection {
    TKPMediaCollection(size: UInt32(MemoryLayout<TKPMediaCollection>.size), identifier: memory.keep(value["identifier"] as? String),
                       name: memory.keep(value["name"] as? String),
                       kind: TKPMediaCollectionKind(rawValue: Int32(number(value,"kind"))) ?? .album,
                       capabilities: TKPMediaLibraryCapabilities(rawValue: UInt32(clamping:number(value,"capabilities"))),
                       applicationOwned: value["owned"] as? Bool ?? false)
}
private func outcome(_ event: Fields) -> TKPAccessResult {
    TKPAccessResult(rawValue: Int32(number(event,"outcome"))) ?? .unavailable
}

#if AndroidLibrary
let androidMediaLibraryTable: UnsafePointer<TKPMediaLibraryInterface> = {
    var value = TKPMediaLibraryInterface()
    value.size = UInt32(MemoryLayout<TKPMediaLibraryInterface>.size)
    value.version = UInt32(kTKPMediaLibraryVersion)
    value.start = { application, directory, handler in
        let status = start("library.start", application, directory)
        if status == .success { mediaHandler = copyHandler(handler, TKPMediaLibraryHandler()) }
        return status
    }
    value.stop = { _ = command("library.stop"); mediaHandler = TKPMediaLibraryHandler() }
    value.capabilities = {
        TKPMediaLibraryCapabilities(rawValue: UInt32(clamping:number(command("library.capabilities"),"capabilities")))
    }
    value.access = { kinds in
        TKPMediaAccess(rawValue: Int32(number(command("library.access",["kinds":kinds.rawValue]),"access"))) ?? .unavailable
    }
    value.perform = { request, operationPointer, callback, context in
        guard let operationPointer, operationPointer.pointee.size >= MemoryLayout<TKPMediaLibraryRequest>.size,
              let callback, mediaRequests[request] == nil else { return .invalid }
        let operation = operationPointer.pointee
        var fields: Fields = ["request":String(request),"operation":operation.operation.rawValue,
                              "collectionKind":operation.collectionKind.rawValue,"kinds":operation.kinds.rawValue,
                              "width":operation.width,"height":operation.height,"index":operation.index]
        if let query = operation.query {
            guard query.pointee.size >= MemoryLayout<TKPMediaQuery>.size else { return .invalid }
            let query = query.pointee
            var data: Fields = ["kinds":query.kinds.rawValue,"limit":query.limit,"sort":query.sort.rawValue,"descending":query.descending]
            if let value = text(query.collection) { data["collection"] = value }
            if let value = text(query.search) { data["search"] = value }
            if let value = text(query.cursor) { data["cursor"] = value }
            fields["query"] = data
        }
        if let file = reference(operation.file) { fields["file"] = file }
        if let destination = reference(operation.destination) { fields["destination"] = destination }
        if let value = text(operation.asset) { fields["asset"] = value }
        if let value = text(operation.collection) { fields["collection"] = value }
        if let value = text(operation.name) { fields["name"] = value }
        if let metadata = operation.metadata {
            guard metadata.pointee.size >= MemoryLayout<TKPMediaMetadata>.size else { return .invalid }
            let value = metadata.pointee
            var data: Fields = ["fields":value.fields.rawValue,"track":value.track,"disc":value.disc]
            for (key,pointer) in [("title",value.title),("artist",value.artist),("album",value.album),("albumArtist",value.albumArtist),("genre",value.genre)] {
                if let value = text(pointer) { data[key] = value }
            }
            fields["metadata"] = data
        }
        mediaRequests[request] = MediaRequestCompletion(callback: callback, context: context)
        let status = issue("library.perform",fields)
        if status != .success { mediaRequests.removeValue(forKey:request) }
        return status
    }
    value.cancel = { _ = command("library.cancel",["request":String($0)]) }
    value.open = { identifier,mode,output in
        guard let identifier = text(identifier), let output, output.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
        return descriptor(command("library.open",["asset":identifier,"mode":mode.rawValue]),output)
    }
    return table(value)
}()
#endif

func resetAndroidFileMedia() {
    fileRequests.removeAll(); mediaRequests.removeAll(); mediaHandler = TKPMediaLibraryHandler()
}
func dispatchAndroidFileMedia(_ event: Fields) -> Bool {
    let request = token(event), reply = event["reply"] as? Fields ?? [:]
    switch string(event,"event") {
    case "files.reply":
        guard let completion = fileRequests.removeValue(forKey:request) else { return true }
        let memory = ReplyStrings()
        let items = (reply["items"] as? [Fields] ?? []).map { fileInfo($0,memory) }
        items.withUnsafeBufferPointer { items in
            var value = TKPFileReply(size:UInt32(MemoryLayout<TKPFileReply>.size),result:outcome(event),
                                     items:items.baseAddress,itemCount:items.count,nextCursor:memory.keep(reply["cursor"] as? String))
            completion.callback(completion.context,request,&value)
        }
        withExtendedLifetime(memory) {}
    case "media.reply":
        guard let completion = mediaRequests.removeValue(forKey:request) else { return true }
        let memory = ReplyStrings()
        let assets = (reply["assets"] as? [Fields] ?? []).map { mediaAsset($0,memory) }
        let collections = (reply["collections"] as? [Fields] ?? []).map { mediaCollection($0,memory) }
        let roots = (reply["roots"] as? [Fields] ?? []).map { fileInfo($0,memory) }
        let thumbnail = data(reply,"thumbnail")
        assets.withUnsafeBufferPointer { assets in
            collections.withUnsafeBufferPointer { collections in
                roots.withUnsafeBufferPointer { roots in
                    thumbnail.withUnsafeBytes { bytes in
                        var value = TKPMediaLibraryReply(size:UInt32(MemoryLayout<TKPMediaLibraryReply>.size),result:outcome(event),
                                                         assets:assets.baseAddress,assetCount:assets.count,collections:collections.baseAddress,
                                                         collectionCount:collections.count,roots:roots.baseAddress,rootCount:roots.count,
                                                         nextCursor:memory.keep(reply["cursor"] as? String),revision:token(reply,"revision"),
                                                         thumbnail:bytes.baseAddress,thumbnailLength:bytes.count,thumbnailMimeType:memory.keep(reply["thumbnailMime"] as? String))
                        completion.callback(completion.context,request,&value)
                    }
                }
            }
        }
        withExtendedLifetime(memory) {}
    case "media.changed":
        mediaHandler.changed?(mediaHandler.context,token(event,"revision"))
    case "media.access":
        if let access = TKPMediaAccess(rawValue:Int32(number(event,"access"))) {
            mediaHandler.accessChanged?(mediaHandler.context,TKPMediaKinds(rawValue:UInt32(clamping:number(event,"kinds"))),access)
        }
    default:return false
    }
    return true
}
#endif
