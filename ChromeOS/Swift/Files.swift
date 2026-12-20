#if ChromeOS
import CTKP
import Foundation
import TKPLinuxDBus
#if os(Linux)
import Glibc
#else
import Darwin
#endif

// A portal can return file URLs under its document mount. Those paths use the
// normal process access checks and do not require an Android content resolver.
let chromeFilesTable: UnsafePointer<TKPFilesInterface> = {
    var value = TKPFilesInterface()
    value.size = UInt32(MemoryLayout<TKPFilesInterface>.size)
    value.version = UInt32(kTKPFilesVersion)
    value.open = { url, mode, file in
        guard let url, let file, file.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
        let string = String(cString: url)
        let path: String
        if string.hasPrefix("/") { path = string }
        else if let url = URL(string: string), url.isFileURL, url.host == nil || url.host == "" || url.host == "localhost" { path = url.path }
        else { return .unsupported }
        let flags: Int32
        switch mode {
        case .read: flags = O_RDONLY
        case .write: flags = O_WRONLY | O_CREAT | O_TRUNC
        case .readWrite: flags = O_RDWR
        default: return .invalid
        }
        let descriptor = path.withCString { open($0, flags | O_CLOEXEC, mode_t(0o600)) }
        guard descriptor >= 0 else { return .unavailable }
        var info = stat()
        guard fstat(descriptor, &info) == 0, info.st_mode & S_IFMT != S_IFDIR else { close(descriptor); return .unavailable }
        let seekable = lseek(descriptor, 0, SEEK_CUR) >= 0
        file.pointee = TKPFileDescriptor(size: UInt32(MemoryLayout<TKPFileDescriptor>.size), descriptor: descriptor,
                                        offset: 0, length: mode == .read && info.st_mode & S_IFMT == S_IFREG ? Int64(info.st_size) : -1,
                                        seekable: seekable)
        return .success
    }
    // Persistent access to a portal document is owned by the portal. Opening a
    // native path alone does not establish a new persistent grant.
    value.retainAccess = { _, _ in .unsupported }
    value.releaseAccess = { _, _ in }
    return table(value)
}()
#endif
