#if ChromeOS
import CTKP
import TKPLinuxCore
import TKPLinuxDBus

private let installed: Void = {
    var extensions = TKPLinuxExtensions()
    extensions.desktop = chromeDesktopTable()
    extensions.wifi = shillTable
    extensions.wifiJoinModes = shillJoinModesTable
    extensions.secrets = chromeSecretsTable()
    extensions.files = chromeFilesTable
    extensions.location = chromeLocationTable()
    extensions.permissions = chromePermissionsTable
    extensions.bluetooth = installBluetooth(TKPChromeOSGetInterface(UInt32(kTKPVersion))!, preferFloss: true)
    extensions.bluetoothPublish = bluetoothPublishTable
    extensions.shutdown = { shutdownWiFi(); shutdownBluetooth(); shutdownDesktop(); shutdownLocationPermissions() }
    TKPChromeOSSetExtensions(&extensions)
}()
func installChromeOSServices() { _ = installed }
#endif
