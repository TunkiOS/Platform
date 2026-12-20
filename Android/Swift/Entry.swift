import CTKP
import TKPAndroidCore

@_cdecl("TKPGetInterface")
public func androidGetInterface(_ version: UInt32) -> UnsafePointer<TKPInterface>? {
    #if os(Android) && AndroidCore
    installAndroidServices()
    return TKPAndroidGetInterface(version)
    #else
    return nil
    #endif
}
