#if FileAccess
import CTKP
#if os(Linux) && SDL
import CTKPSDL3
#endif

@_cdecl("TKPSharedFileCatalogConfigure")
public func configureSharedFileCatalog(_ core: UnsafePointer<TKPInterface>?) {
    guard let core else { return }
    #if os(Linux) && SDL
    SharedFileCatalog.configure(core: core, picker: showSDLFilePicker)
    #else
    SharedFileCatalog.configure(core: core, picker: nil)
    #endif
}

@_cdecl("TKPSharedFileCatalogFiles")
public func sharedFileCatalogFiles() -> UnsafePointer<TKPFilesInterface> { SharedFileCatalog.files }

@_cdecl("TKPSharedFileCatalogDesktop")
public func sharedFileCatalogDesktop(_ base: UnsafePointer<TKPDesktopInterface>?) -> UnsafePointer<TKPDesktopInterface> {
    #if os(Linux) && SDL
    return SharedFileCatalog.desktop(base, openURL: { url in SDL_OpenURL(url) ? .success : .unavailable })
    #else
    return SharedFileCatalog.desktop(base)
    #endif
}

@_cdecl("TKPSharedFileCatalogShutdown")
public func sharedFileCatalogShutdown() { SharedFileCatalog.shutdown() }

#if MediaLibrary
@_cdecl("TKPSharedFileCatalogMedia")
public func sharedFileCatalogMedia() -> UnsafePointer<TKPMediaLibraryInterface> { SharedFileCatalog.mediaLibrary }
#endif
#endif
