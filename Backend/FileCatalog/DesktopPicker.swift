#if FileAccess
import CTKP
import Foundation

private var desktopBase: UnsafePointer<TKPDesktopInterface>?
private var desktopHandler: TKPDesktopHandler?
private var desktopGeneration: UInt64 = 0
private var desktopTable: UnsafeMutablePointer<TKPDesktopInterface>?
private var desktopURL: ((String) -> TKPStatus)?

extension SharedFileCatalog {
    /// Add the shared picker to an existing native desktop services table.
    /// Existing notification, power, and appearance functions are preserved.
    public static func desktop(_ base: UnsafePointer<TKPDesktopInterface>?, openURL: ((String) -> TKPStatus)? = nil) -> UnsafePointer<TKPDesktopInterface> {
        desktopBase = base
        desktopURL = openURL
        var value = base?.pointee ?? TKPDesktopInterface()
        value.size = UInt32(MemoryLayout<TKPDesktopInterface>.size)
        // The picker adds to the table it wraps, so it keeps that table's version.
        value.version = max(base?.pointee.version ?? 0, UInt32(kTKPDesktopVersion))
        value.start = { handler in
            CallbackQueue.shared.start()
            guard let handler, handler.pointee.size >= 4 else { return .invalid }
            if let start = desktopBase?.pointee.start {
                let status = start(handler); guard status == .success else { return status }
            }
            desktopGeneration &+= 1
            var copy = TKPDesktopHandler()
            withUnsafeMutableBytes(of: &copy) { buffer in
                let bytes = min(buffer.count, Int(handler.pointee.size))
                buffer.baseAddress!.copyMemory(from: UnsafeRawPointer(handler), byteCount: bytes)
            }
            desktopHandler = copy
            return .success
        }
        value.stop = { desktopGeneration &+= 1; desktopHandler = nil; desktopBase?.pointee.stop?() }
        if picker != nil {
            value.openFileDialog = { number, parent, title, patterns, count, multiple, directories in
                guard count >= 0, count <= 256, count == 0 || patterns != nil else { return .invalid }
                let types = count == 0 ? [] : (0..<count).compactMap { string(patterns![$0]) }
                let configuration = NativePickerRequest(kind: directories ? .directory : .open, parent: parent, title: string(title),
                                                        name: nil, types: types, access: .read, multiple: multiple)
                return desktopPick(number, configuration)
            }
            value.saveFileDialog = { number, parent, title, name in
                desktopPick(number, NativePickerRequest(kind: .save, parent: parent, title: string(title),
                                                        name: string(name), types: [], access: [.read, .write], multiple: false))
            }
        }
        if value.openURL == nil, openURL != nil {
            value.openURL = { url in guard let url = string(url) else { return .invalid }; return desktopURL?(url) ?? .unsupported }
        }
        let pointer = desktopTable ?? .allocate(capacity: 1)
        if desktopTable == nil { pointer.initialize(to: value) } else { pointer.pointee = value }
        desktopTable = pointer
        return UnsafePointer(pointer)
    }
}

private func desktopPick(_ number: UInt64, _ request: NativePickerRequest) -> TKPStatus {
    guard let core = SharedFileCatalog.core, let picker = SharedFileCatalog.picker, desktopHandler?.dialogFinished != nil else { return .unsupported }
    let generation = desktopGeneration
    picker(request) { result, paths in
        onPump(core) {
            guard desktopGeneration == generation, let handler = desktopHandler else { return }
            if result == .success {
                SharedFileCatalog.rememberSelectedPaths(paths, directories: request.kind == .directory, write: request.kind == .save)
            }
            let memory = ReplyMemory()
            let values = paths.map { memory.keep($0) }
            values.withUnsafeBufferPointer { buffer in
                handler.dialogFinished?(handler.context, number, buffer.baseAddress, buffer.count,
                                        result == .canceled ? .success : status(for: result))
            }
            withExtendedLifetime(memory) {}
        }
    }
    return .success
}
#endif
