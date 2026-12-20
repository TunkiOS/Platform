#if os(Linux) && FileAccess && SDL
import CTKP
import CTKPSDL3
import Foundation

private final class SDLSelection {
    let completion: (TKPAccessResult, [String]) -> Void
    var strings: [UnsafeMutablePointer<CChar>] = []
    var filters: UnsafeMutablePointer<SDL_DialogFileFilter>?

    init(completion: @escaping (TKPAccessResult, [String]) -> Void) { self.completion = completion }
    func keep(_ value: String) -> UnsafePointer<CChar>? {
        guard let pointer = strdup(value) else { return nil }
        strings.append(pointer)
        return UnsafePointer(pointer)
    }
    deinit { filters?.deallocate(); strings.forEach { free($0) } }
}

private let selectionCompleted: SDL_DialogFileCallback = { userdata, paths, _ in
    guard let userdata else { return }
    let request = Unmanaged<SDLSelection>.fromOpaque(userdata).takeRetainedValue()
    guard let paths else { request.completion(.unavailable, []); return }
    var values: [String] = []
    var index = 0
    while let path = paths[index] {
        if let value = string(path), !value.isEmpty { values.append(value) }
        index += 1
    }
    request.completion(values.isEmpty ? .canceled : .success, values)
}

public func nativeFileExtensions(_ request: NativePickerRequest) -> [String] {
    let mappings: [String: [String]] = [
        "image/*": ["jpg", "jpeg", "png", "gif", "webp", "heic", "tiff", "bmp", "avif"],
        "video/*": ["mp4", "mov", "mkv", "webm", "avi", "m4v"],
        "audio/*": ["mp3", "m4a", "wav", "flac", "ogg", "aac", "opus", "aiff"],
        "image/jpeg": ["jpg", "jpeg"], "image/png": ["png"], "video/mp4": ["mp4"],
        "audio/mpeg": ["mp3"], "application/pdf": ["pdf"], "text/plain": ["txt"]
    ]
    var types = request.types
    switch request.kind {
    case .photo: types.append("image/*")
    case .video: types.append("video/*")
    case .visualMedia: types.append(contentsOf: ["image/*", "video/*"])
    case .audio: types.append("audio/*")
    default: break
    }
    return Array(Set(types.flatMap { type -> [String] in
        if let match = mappings[type] { return match }
        // The older desktop interface accepts extension patterns.
        let suffix = type.trimmingCharacters(in: CharacterSet(charactersIn: "*."))
        if !suffix.isEmpty && suffix.allSatisfy({ $0.isLetter || $0.isNumber }) { return [suffix] }
        return []
    })).sorted()
}

public func showSDLFilePicker(_ request: NativePickerRequest, completion: @escaping (TKPAccessResult, [String]) -> Void) {
    guard SDL_WasInit(SDL_INIT_VIDEO) != 0 else { completion(.unavailable, []); return }
    let selection = SDLSelection(completion: completion)
    let patterns = nativeFileExtensions(request)
    if !patterns.isEmpty {
        let filters = UnsafeMutablePointer<SDL_DialogFileFilter>.allocate(capacity: 1)
        filters.initialize(to: SDL_DialogFileFilter(name: selection.keep(patterns.joined(separator: ", ")), pattern: selection.keep(patterns.joined(separator: ";"))))
        selection.filters = filters
    }
    let directory = request.kind == .save ? request.name.flatMap { selection.keep($0) } : nil
    var parent: OpaquePointer?
    if let window = request.parent, let core = SharedFileCatalog.core {
        var kind = TKPSurfaceKind.none
        let native = core.pointee.windowNativeSurface(window, &kind)
        if kind == .SDL, let native { parent = OpaquePointer(native) }
    }
    let context = Unmanaged.passRetained(selection).toOpaque()
    let count: Int32 = selection.filters == nil ? 0 : 1
    switch request.kind {
    case .directory: SDL_ShowOpenFolderDialog(selectionCompleted, context, parent, nil, request.multiple)
    case .save: SDL_ShowSaveFileDialog(selectionCompleted, context, parent, selection.filters, count, directory)
    default: SDL_ShowOpenFileDialog(selectionCompleted, context, parent, selection.filters, count, nil, request.multiple)
    }
}
#endif
