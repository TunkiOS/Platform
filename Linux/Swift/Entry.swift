import CTKP
import TKPLinuxCore
#if KScreenMonitorConfiguration && os(Linux)
import TKPKScreen
#endif
#if MutterDisplayConfig
import TKPLinuxDBus
#endif

@_cdecl("TKPGetInterface")
public func linuxGetInterface(_ version: UInt32) -> UnsafePointer<TKPInterface>? {
    #if LinuxCore
    #if DBus
    installDBusExtensions()
    #endif
    #if FileAccess
    installLinuxFiles()
    #endif
    #if MutterDisplayConfig
    if let core = TKPLinuxGetInterface(version) { installMutterMonitorProvider(core) }
    #endif
    #if KScreenMonitorConfiguration && os(Linux)
    TKPKScreenInstall()
    #endif
    return TKPLinuxGetInterface(version)
    #else
    return nil
    #endif
}
