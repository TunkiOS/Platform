#if os(Android) && AndroidCore
import CTKP
import TKPAndroidCore
import SwiftJava
import AndroidContext
import AndroidLogging
import Foundation
import Android

// Java glue owns framework callback subclasses. Calls from Swift use SwiftJava;
// only the PAL thread drains the copied result/event queue.
@JavaClass("org.tunki.platform.PALHost")
struct PALHost {}
@JavaClass("android.content.Context")
struct ApplicationContext {}
@JavaClass("android.net.wifi.WifiManager")
struct AndroidWifiManager {
    @JavaMethod func isWifiEnabled() -> Bool
}
@JavaClass("android.bluetooth.BluetoothAdapter")
struct AndroidBluetoothAdapter {
    @JavaMethod func isEnabled() -> Bool
}
extension JavaClass<PALHost> {
    @JavaStaticMethod func command(_ request: String) -> String
    @JavaStaticMethod func nextEvent() -> String
    @JavaStaticMethod func applicationContext() -> ApplicationContext?
    @JavaStaticMethod func wifiManager() -> AndroidWifiManager?
    @JavaStaticMethod func bluetoothAdapter() -> AndroidBluetoothAdapter?
}

typealias Fields = [String: Any]
private var javaHost: JavaClass<PALHost>?
private var contextOwner: ApplicationContext?
func text(_ value: UnsafePointer<CChar>?) -> String? { value.map { String(cString: $0) } }
func number(_ event: Fields, _ key: String) -> Int { (event[key] as? NSNumber)?.intValue ?? 0 }
func decimal(_ event: Fields, _ key: String) -> Double { (event[key] as? NSNumber)?.doubleValue ?? 0 }
func token(_ event: Fields, _ key: String = "request") -> UInt64 { (event[key] as? String).flatMap(UInt64.init) ?? (event[key] as? NSNumber)?.uint64Value ?? 0 }
func string(_ event: Fields, _ key: String) -> String { event[key] as? String ?? "" }
func data(_ event: Fields, _ key: String = "data") -> Data { Data(base64Encoded: string(event, key)) ?? Data() }
func resultStatus(_ event: Fields) -> TKPStatus { TKPStatus(rawValue: Int32(number(event, "status"))) ?? .unavailable }
func command(_ operation: String, _ fields: Fields = [:]) -> Fields {
    guard let javaHost else { return ["status": 4] }
    var parameters = fields; parameters["op"] = operation
    guard let encoded = try? JSONSerialization.data(withJSONObject: parameters),
          let json = String(data: encoded, encoding: .utf8),
          let reply = javaHost.command(json).data(using: .utf8),
          let value = (try? JSONSerialization.jsonObject(with: reply)) as? Fields else { return ["status": 4] }
    return value
}
func issue(_ operation: String, _ fields: Fields = [:]) -> TKPStatus { resultStatus(command(operation, fields)) }
func bytes(_ pointer: UnsafeRawPointer?, _ count: Int) -> String? {
    guard count >= 0, count == 0 || pointer != nil else { return nil }
    return count == 0 ? "" : Data(bytes: pointer!, count: count).base64EncodedString()
}
func strings(_ pointer: UnsafePointer<UnsafePointer<CChar>?>?, _ count: Int) -> [String] {
    guard let pointer, count > 0 else { return [] }
    return (0..<count).compactMap { text(pointer[$0]) }
}
func withStrings<T>(_ values: [String], _ body: (UnsafePointer<UnsafePointer<CChar>?>?) -> T) -> T {
    let copies = values.map { strdup($0) }
    defer { copies.forEach { free($0) } }
    let pointers: [UnsafePointer<CChar>?] = copies.map { $0.map { UnsafePointer($0) } }
    return pointers.withUnsafeBufferPointer { body($0.baseAddress) }
}
func withText<T>(_ value: String?, _ body: (UnsafePointer<CChar>?) -> T) -> T {
    if let value { return value.withCString { body($0) } }
    return body(nil)
}
func copyHandler<T>(_ source: UnsafePointer<T>?, _ initial: T) -> T {
    guard let source else { return initial }
    let size = Int(UnsafeRawPointer(source).load(as: UInt32.self))
    var copy = initial
    withUnsafeMutableBytes(of: &copy) { destination in
        if let address = destination.baseAddress {
            _ = memcpy(address, source, min(size, destination.count))
        }
    }
    return copy
}
func table<T>(_ value: T) -> UnsafePointer<T> {
    let pointer = UnsafeMutablePointer<T>.allocate(capacity: 1)
    pointer.initialize(to: value)
    return UnsafePointer(pointer)
}
func wifiEnabled() -> Bool { javaHost?.wifiManager()?.isWifiEnabled() ?? false }
func bluetoothEnabled() -> Bool { javaHost?.bluetoothAdapter()?.isEnabled() ?? false }

private func initializeServices() -> TKPStatus {
    do {
        javaHost = try JavaClass<PALHost>()
        guard let application = javaHost?.applicationContext(), let object = application.javaHolder.object else { javaHost = nil; return .unavailable }
        contextOwner = application
        AndroidContext.setSharedContext(object, env: application.javaHolder.environment)
        #if AndroidWiFi
        let result = command("initialize", ["wifi": true])
        #else
        let result = command("initialize", ["wifi": false])
        #endif
        guard resultStatus(result) == .success else { return resultStatus(result) }
        let path = string(result, "storage")
        if !path.isEmpty { setenv("TKP_STORAGE_DIRECTORY", path, 1) }
        #if AndroidServices
        installNetworkAdvertisement()
        #endif
        return .success
    } catch { return .unavailable }
}
private func shutdownServices() {
    _ = command("shutdown")
    permissionHandler = TKPPermissionsHandler()
    #if AndroidWiFi
    wifiHandler = TKPWiFiHandler()
    #endif
    #if AndroidBluetooth
    bluetoothHandler = TKPBluetoothHandler(); serverHandler = TKPBluetoothServerHandler()
    resetGATT()
    resetClassicBluetooth()
    #endif
    #if AndroidServices
    resetSystemHandlers()
    #endif
    javaHost = nil
}
private func drainServices() -> Int {
    guard let javaHost else { return 0 }
    var count = 0
    while count < 256 {
        let value = javaHost.nextEvent()
        if value.isEmpty { break }
        guard let encoded = value.data(using: .utf8), let event = (try? JSONSerialization.jsonObject(with: encoded)) as? Fields else { continue }
        count += 1
        switch string(event, "event") {
        case "permission":
            if let permission = TKPPermission(rawValue: Int32(number(event, "permission"))),
               let state = TKPPermissionStatus(rawValue: Int32(number(event, "state"))) {
                permissionHandler.statusChanged?(permissionHandler.context, permission, state)
            }
        case "openURL":
            string(event, "url").withCString { url in
                var native = TKPEvent(); native.size = UInt32(MemoryLayout<TKPEvent>.size); native.type = .openURL; native.u.openURL.url = url
                _ = TKPAndroidBackend()?.pointee.postEvent?(&native)
            }
        case "background":
            #if AndroidMedia
            TKPAndroidSetBackground(number(event, "value") != 0)
            #endif
        default:
            #if AndroidWiFi
            if dispatchWiFi(event) { continue }
            #endif
            #if AndroidBluetooth
            if dispatchBluetooth(event) || dispatchGATT(event) || dispatchClassicBluetooth(event) { continue }
            #endif
            #if AndroidServices
            dispatchSystem(event)
            #endif
        }
    }
    if count == 256 { TKPAndroidWake() }
    return count
}
private func extensionTable(_ name: UnsafePointer<CChar>?, _ version: UInt32) -> UnsafeRawPointer? {
    guard let name, version > 0 else { return nil }
    switch String(cString: name) {
    case kTKPPermissionsExtension: return UnsafeRawPointer(permissionsTable)
    #if AndroidWiFi
    case kTKPWiFiExtension: return UnsafeRawPointer(version >= 2 ? wifiTable2 : wifiTable1)
    #endif
    #if AndroidBluetooth
    case kTKPBluetoothExtension: return version == UInt32(kTKPBluetoothVersion) ? UnsafeRawPointer(bluetoothTable) : nil
    #endif
    default:
        #if AndroidServices
        return systemExtension(String(cString: name))
        #else
        return nil
        #endif
    }
}
func installAndroidServices() {
    var hooks = TKPAndroidHooks(initialize: { initializeServices() }, shutdown: { shutdownServices() }, drain: { drainServices() }, extension: { extensionTable($0, $1) }, permission: { permissionStatus($0) })
    TKPAndroidInstallHooks(&hooks)
}

private var permissionHandler = TKPPermissionsHandler()
func permissionStatus(_ permission: TKPPermission) -> TKPPermissionStatus {
    let result = command("permissionStatus", ["permission": permission.rawValue])
    return resultStatus(result) == .success ? (TKPPermissionStatus(rawValue: Int32(number(result, "state"))) ?? .unsupported) : .unsupported
}
private let permissionsTable: UnsafePointer<TKPPermissionsInterface> = {
    var value = TKPPermissionsInterface()
    value.size = UInt32(MemoryLayout<TKPPermissionsInterface>.size); value.version = UInt32(kTKPPermissionsVersion)
    value.start = { handler in
        guard handler != nil else { return .invalid }
        permissionHandler = copyHandler(handler, TKPPermissionsHandler()); return .success
    }
    value.stop = { permissionHandler = TKPPermissionsHandler() }
    value.status = { permissionStatus($0) }
    value.request = { issue("permissionRequest", ["permission": $0.rawValue]) }
    return table(value)
}()
#endif
