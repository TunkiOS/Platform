#if FileAccess && LinuxCore
import CTKP
import TKPLinuxCore
import TKPFileCatalog
#if DBus
import TKPLinuxDBus
#endif

#if DBus
private let portal = FilePortal()
#endif

private let filesInstalled: Void = {
    guard let core = TKPLinuxGetInterface(UInt32(kTKPVersion)) else { return }
    let base = core.pointee.extension(kTKPDesktopExtension, UInt32(kTKPDesktopDockVersion))?.assumingMemoryBound(to: TKPDesktopInterface.self)
    #if DBus
    SharedFileCatalog.configure(core: core, picker: portal.pick)
    let desktop = SharedFileCatalog.desktop(base, openURL: portal.openURL)
    #elseif SDL
    SharedFileCatalog.configure(core: core, picker: showSDLFilePicker)
    let desktop = sharedFileCatalogDesktop(base)
    #else
    SharedFileCatalog.configure(core: core, picker: nil)
    let desktop = SharedFileCatalog.desktop(base)
    #endif
    #if MediaLibrary
    let media: UnsafePointer<TKPMediaLibraryInterface>? = SharedFileCatalog.mediaLibrary
    #else
    let media: UnsafePointer<TKPMediaLibraryInterface>? = nil
    #endif
    TKPLinuxSetFileExtensions(SharedFileCatalog.files, media, desktop, {
        #if DBus
        portal.shutdown()
        #endif
        SharedFileCatalog.shutdown()
    })
}()

func installLinuxFiles() { _ = filesInstalled }
#endif
