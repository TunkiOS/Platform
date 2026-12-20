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
                              "org.chromium.UrlHandlerService")

// The native provider is explicitly selected by the build. A deployment
// inside Crostini must use the guest's own portal and visible mount namespace.
private var isGuest: Bool {
    ProcessInfo.processInfo.environment["TKP_CHROMEOS_DEPLOYMENT"] == "crostini"
}

private func openChromeURL(_ url: String) -> TKPStatus {
    if !isGuest, hasService(.system, ashURL.destination.rawValue) {
        // An Ash policy denial is authoritative.
        return query(.system) { connection in
            _ = try await ashURL.call(connection, "OpenUrl", [.string(url)])
            return true
        } == true ? .success : .unavailable
    }
    return portal.openURL(url)
}

private let filesInstalled: Void = {
    guard let core = TKPChromeOSGetInterface(UInt32(kTKPVersion)) else { return }
    let base = core.pointee.extension(kTKPDesktopExtension, UInt32(kTKPDesktopVersion))?.assumingMemoryBound(to: TKPDesktopInterface.self)
    SharedFileCatalog.configure(core: core, picker: portal.pick)
    let desktop = SharedFileCatalog.desktop(base, openURL: openChromeURL)
    #if MediaLibrary
    let media: UnsafePointer<TKPMediaLibraryInterface>? = SharedFileCatalog.mediaLibrary
    #else
    let media: UnsafePointer<TKPMediaLibraryInterface>? = nil
    #endif
    TKPChromeOSSetFileExtensions(SharedFileCatalog.files, media, desktop, {
        portal.shutdown()
        SharedFileCatalog.shutdown()
    })
}()

func installChromeOSFiles() { _ = filesInstalled }
#endif
