#if ChromeOS && FileAccess
import CTKP
import DBus
import Foundation
import TKPFileCatalog
import TKPLinuxCore
import TKPLinuxDBus

private let portal = FilePortal()
private let ashURL = Endpoint("org.chromium.UrlHandlerService",
                              DBusObjectPath(rawValue: "/org/chromium/UrlHandlerService")!,
                              "org.chromium.UrlHandlerServiceInterface")

// The native provider is explicitly selected by the build. A deployment
// inside Crostini must use the guest's own portal and visible mount namespace.
private var isGuest: Bool {
    #if ChromeOSCrostini
    return true
    #else
    return ProcessInfo.processInfo.environment["TKP_CHROMEOS_DEPLOYMENT"] == "crostini"
    #endif
}

private var garconPath: String {
    let path = ProcessInfo.processInfo.environment["TKP_CHROMEOS_GARCON"]
    return path?.hasPrefix("/") == true ? path! : "/opt/google/cros-containers/bin/garcon"
}

private final class GuestPicker {
    private let lock = NSLock()
    private var running: [Process] = []

    func pick(_ request: NativePickerRequest, completion: @escaping (TKPAccessResult, [String]) -> Void) {
        let type: String
        switch request.kind {
        case .directory: type = "folder"
        case .save: type = "saveas-file"
        default: type = request.multiple ? "open-multi-file" : "open-file"
        }
        let process = Process()
        let pipe = Pipe()
        process.executableURL = URL(fileURLWithPath: garconPath)
        var arguments = ["--client", "--selectfile", "--type=" + type, "--title=" + (request.title ?? "")]
        if let name = request.name { arguments.append("--path=" + name) }
        #if SDL
        arguments.append("--extensions=" + nativeFileExtensions(request).joined(separator: ","))
        #endif
        process.arguments = arguments
        process.standardOutput = pipe
        process.standardError = FileHandle.nullDevice
        do {
            try process.run()
            lock.lock(); running.append(process); lock.unlock()
        } catch { completion(.unavailable, []); return }
        DispatchQueue.global(qos: .userInitiated).async { [self] in
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            process.waitUntilExit()
            lock.lock(); running.removeAll { $0 === process }; lock.unlock()
            guard process.terminationStatus == 0, data.count <= 4 * 1024 * 1024,
                  let output = String(data: data, encoding: .utf8) else { completion(.unavailable, []); return }
            let paths = output.split(separator: "\n").map(String.init)
            completion(paths.isEmpty ? .canceled : .success, paths)
        }
    }

    func shutdown() {
        lock.lock(); let processes = running; running.removeAll(); lock.unlock()
        for process in processes where process.isRunning { process.terminate() }
    }
}
private let guestPicker = GuestPicker()

private func chromePick(_ request: NativePickerRequest, completion: @escaping (TKPAccessResult, [String]) -> Void) {
    if isGuest && !hasService(.session, "org.freedesktop.portal.Desktop")
        && FileManager.default.isExecutableFile(atPath: garconPath) {
        guestPicker.pick(request, completion: completion)
    } else { portal.pick(request, completion: completion) }
}

private func openChromeURL(_ url: String) -> TKPStatus {
    if !isGuest, hasService(.system, ashURL.destination.rawValue) {
        // An Ash policy denial is authoritative.
        return query(.system) { connection in
            _ = try await ashURL.call(connection, "OpenUrl", [.string(url)])
            return true
        } == true ? .success : .unavailable
    }
    if isGuest && !hasService(.session, "org.freedesktop.portal.Desktop") && FileManager.default.isExecutableFile(atPath: garconPath) {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: garconPath)
        process.arguments = ["--client", "--url", "--", url]
        process.standardOutput = FileHandle.nullDevice
        process.standardError = FileHandle.nullDevice
        do { try process.run(); process.waitUntilExit(); return process.terminationStatus == 0 ? .success : .unavailable }
        catch { return .unavailable }
    }
    return portal.openURL(url)
}

private let filesInstalled: Void = {
    guard let core = TKPChromeOSGetInterface(UInt32(kTKPVersion)) else { return }
    let base = core.pointee.extension(kTKPDesktopExtension, UInt32(kTKPDesktopVersion))?.assumingMemoryBound(to: TKPDesktopInterface.self)
    #if MediaLibrary
    SharedFileCatalog.configure(core: core, picker: chromePick, standardRoots: {
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        let bases = isGuest ? ["/mnt/chromeos/MyFiles"] : [home + "/MyFiles", "/home/chronos/user/MyFiles"]
        return standardMediaRoots() + bases.flatMap { base in
            ["Pictures", "Music", "Videos"].map { base + "/" + $0 }
        }
    })
    #else
    SharedFileCatalog.configure(core: core, picker: chromePick)
    #endif
    let desktop = SharedFileCatalog.desktop(base, openURL: openChromeURL)
    #if MediaLibrary
    let media: UnsafePointer<TKPMediaLibraryInterface>? = SharedFileCatalog.mediaLibrary
    #else
    let media: UnsafePointer<TKPMediaLibraryInterface>? = nil
    #endif
    TKPChromeOSSetFileExtensions(SharedFileCatalog.files, media, desktop, {
        portal.shutdown()
        guestPicker.shutdown()
        SharedFileCatalog.shutdown()
    })
}()

func installChromeOSFiles() { _ = filesInstalled }
#endif
