import CTKP
import TKPLinuxCore

@_cdecl("TKPGetInterface")
public func chromeOSGetInterface(_ version: UInt32) -> UnsafePointer<TKPInterface>? {
    #if ChromeOS
    installChromeOSServices()
    return TKPChromeOSGetInterface(version)
    #else
    return nil
    #endif
}
