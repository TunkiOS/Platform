import CTKP
import TKPLinuxCore

@_cdecl("TKPGetInterface")
public func linuxGetInterface(_ version: UInt32) -> UnsafePointer<TKPInterface>? {
    #if LinuxCore
    #if DBus
    installDBusExtensions()
    #endif
    #if FileAccess
    installLinuxFiles()
    #endif
    return TKPLinuxGetInterface(version)
    #else
    return nil
    #endif
}
