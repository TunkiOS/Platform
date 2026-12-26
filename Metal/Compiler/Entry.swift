#if canImport(Darwin)
import Darwin
#elseif canImport(Android)
import Android
#else
import Glibc
#endif
import CTKP

// What the Metal extension finds in this library: TKPMetalSourceCompiler of
// TKPMetal.h. A compiled source is kept in the caller's cache directory, by
// the hash and the length of the source with its options:
//
//   <key>.<version>.metallib   what ShaderCompiler's version made
//   header-<hash>.{h,pch}      its header, precompiled

@_cdecl("TKPMetalCompileSource")
public func compileSource(_ version: UInt32, _ source: UnsafePointer<CChar>?, _ length: Int,
                          _ options: UnsafePointer<TKPMetalCompileOptions>?,
                          _ library: UnsafeMutablePointer<UnsafeMutableRawPointer?>?, _ libraryLength: UnsafeMutablePointer<Int>?,
                          _ message: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?) -> TKPStatus {
    library?.pointee = nil
    libraryLength?.pointee = 0
    message?.pointee = nil
    guard version == kTKPMetalVersion else { return .unsupported }
    guard let source, length >= 0, let library, let libraryLength else { return .invalid }
    var settings = ShaderOptions(), cache: String?
    if let options = options?.pointee {
        guard Int(options.size) >= MemoryLayout<TKPMetalCompileOptions>.size, options.macros != nil || options.macroCount == 0 else { return .invalid }
        settings.fastMath = options.safeMath == 0
        for index in 0..<options.macroCount {
            guard let macro = options.macros?[index], let name = macro.name else { return .invalid }
            settings.macros.append((String(cString: name), macro.value.map { String(cString: $0) } ?? ""))
        }
        cache = options.cacheDirectory.map { String(cString: $0) }
    }
    let text = String(decoding: UnsafeRawBufferPointer(start: source, count: length), as: UTF8.self)
    let bytes: [UInt8]
    do throws(ShaderCompiler.Failure) {
        bytes = try cached(text, settings, in: cache)
    } catch {
        message?.pointee = strdup(error.message)
        if case .environment = error { return .unavailable }
        return .invalid
    }
    guard let copy = malloc(bytes.count) else { return .noMemory }
    bytes.withUnsafeBytes { copy.copyMemory(from: $0.baseAddress!, byteCount: $0.count) }
    library.pointee = copy
    libraryLength.pointee = bytes.count
    return .success
}

private func cached(_ source: String, _ options: ShaderOptions, in directory: String?) throws(ShaderCompiler.Failure) -> [UInt8] {
    guard let directory else { return try ShaderCompiler.compile(source, options) }
    var hash: UInt64 = 0xcbf2_9ce4_8422_2325, count = 0
    // A zero after each part, which none has in it, keeps them apart.
    for part in [options.fastMath ? "fast" : "safe"] + options.macros.flatMap({ [$0.name, $0.value] }) + ["", source] {
        for byte in part.utf8 { hash = (hash ^ UInt64(byte)) &* 0x0000_0100_0000_01b3 }
        hash = hash &* 0x0000_0100_0000_01b3
        count += part.utf8.count + 1
    }
    let path = "\(directory)/\(String(hash, radix: 16))-\(count).\(ShaderCompiler.version).metallib"
    if let bytes = contents(path), bytes.starts(with: Array("MTLB".utf8)) { return bytes }
    mkdir(directory, 0o700)
    let bytes = try ShaderCompiler.compile(source, options, cache: directory)
    // Written whole and renamed, so that no one reads half of it. Without it
    // the source is only compiled again.
    var partial = Array((path + ".XXXXXX").utf8CString)
    let descriptor = mkstemp(&partial)
    if descriptor >= 0 {
        let written = bytes.withUnsafeBytes { write(descriptor, $0.baseAddress, $0.count) == $0.count }
        if close(descriptor) != 0 || !written || rename(partial, path) != 0 { unlink(partial) }
    }
    return bytes
}

private func contents(_ path: String) -> [UInt8]? {
    guard let file = fopen(path, "rb") else { return nil }
    defer { fclose(file) }
    var out: [UInt8] = [], buffer = [UInt8](repeating: 0, count: 65536)
    while case let count = fread(&buffer, 1, buffer.count, file), count > 0 { out += buffer[..<count] }
    return ferror(file) == 0 ? out : nil
}
