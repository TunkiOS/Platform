import CTKP
import TKPLinuxCore
#if MutterDisplayConfig
import TKPLinuxDBus
#endif

@_cdecl("TKPGetInterface")
public func chromeOSGetInterface(_ version: UInt32) -> UnsafePointer<TKPInterface>? {
    #if ChromeOS
    installChromeOSServices()
    #if FileAccess
    installChromeOSFiles()
    #endif
    #if MutterDisplayConfig
    if let core = TKPChromeOSGetInterface(version) { installMutterMonitorProvider(core) }
    #endif
    return TKPChromeOSGetInterface(version)
    #else
    return nil
    #endif
}
