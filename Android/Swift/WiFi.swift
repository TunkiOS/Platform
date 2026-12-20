#if os(Android) && AndroidCore && AndroidWiFi
import CTKP
import Foundation
import Android

var wifiHandler = TKPWiFiHandler()

private func wifiNames(_ out: UnsafeMutablePointer<UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?>?) -> Int {
    guard let out, let names = command("wifi.names")["names"] as? [String], !names.isEmpty,
          let memory = calloc(names.count, MemoryLayout<UnsafeMutablePointer<CChar>?>.stride) else { return 0 }
    let array = memory.assumingMemoryBound(to: Optional<UnsafeMutablePointer<CChar>>.self)
    for (index, name) in names.enumerated() {
        guard let value = strdup(name) else { for i in 0..<index { free(array[i]) }; free(array); return 0 }
        array[index] = value
    }
    out.pointee = array; return names.count
}
private func network(_ fields: Fields, ssid: UnsafePointer<CChar>?, bssid: UnsafePointer<CChar>?) -> TKPWiFiNetwork {
    TKPWiFiNetwork(size: UInt32(MemoryLayout<TKPWiFiNetwork>.size), ssid: ssid, bssid: bssid,
        rssi: Int32(clamping: number(fields, "rssi")), channel: UInt32(clamping: number(fields, "channel")),
        band: TKPWiFiBand(rawValue: Int32(number(fields, "band"))) ?? TKPWiFiBand(rawValue: 0)!,
        security: TKPWiFiSecurity(rawValue: Int32(number(fields, "security"))) ?? .open)
}
private func wifiCurrent(_ interface: UnsafePointer<CChar>?, _ output: UnsafeMutablePointer<TKPWiFiNetwork>?,
                         _ ssid: UnsafeMutablePointer<CChar>?, _ ssidCapacity: Int,
                         _ bssid: UnsafeMutablePointer<CChar>?, _ bssidCapacity: Int) -> Bool {
    guard let interface = text(interface), let output, output.pointee.size >= MemoryLayout<TKPWiFiNetwork>.size,
          let ssid, let bssid, ssidCapacity > 0, bssidCapacity > 0 else { return false }
    let result = command("wifi.current", ["interface": interface]); guard resultStatus(result) == .success,
          let fields = result["network"] as? Fields else { return false }
    let s = string(fields, "ssid"), b = string(fields, "bssid")
    guard s.utf8.count < ssidCapacity, b.utf8.count < bssidCapacity else { return false }
    _ = s.withCString { strcpy(ssid, $0) }; _ = b.withCString { strcpy(bssid, $0) }
    output.pointee = network(fields, ssid: UnsafePointer(ssid), bssid: UnsafePointer(bssid)); return true
}
private func join(_ request: UInt64, _ interface: UnsafePointer<CChar>?, _ ssid: UnsafePointer<CChar>?, _ passphrase: UnsafePointer<CChar>?, _ mode: TKPWiFiJoinMode) -> TKPStatus {
    guard let interface = text(interface), let ssid = text(ssid), !ssid.isEmpty else { return .invalid }
    return issue("wifi.join", ["request": String(request), "interface": interface, "ssid": ssid, "passphrase": text(passphrase) ?? "", "mode": mode.rawValue])
}
private func makeWiFiTable(_ version: UInt32) -> UnsafePointer<TKPWiFiInterface> {
    var value = TKPWiFiInterface()
    value.size = version == 1 ? UInt32(MemoryLayout<TKPWiFiInterface>.offset(of: \TKPWiFiInterface.joinWithMode)!) : UInt32(MemoryLayout<TKPWiFiInterface>.size)
    value.version = version
    value.setHandler = { wifiHandler = copyHandler($0, TKPWiFiHandler()) }
    value.interfaceNames = { wifiNames($0) }
    value.hardwareAddress = { interface in
        guard let interface = text(interface), let address = command("wifi.address", ["interface": interface])["address"] as? String, !address.isEmpty else { return nil }; return strdup(address)
    }
    value.power = { interface in text(interface) != nil && wifiEnabled() }
    value.setPower = { _, _ in .unsupported }
    value.scan = { request, interface in guard let interface = text(interface) else { return .invalid }; return issue("wifi.scan", ["request": String(request), "interface": interface]) }
    value.join = { join($0, $1, $2, $3, .system) }
    value.leave = { interface in if let interface = text(interface) { _ = command("wifi.leave", ["interface": interface]) } }
    value.currentNetwork = { wifiCurrent($0, $1, $2, $3, $4, $5) }
    if version >= 2 {
        value.joinWithMode = { join($0, $1, $2, $3, $4) }
        value.bindSocket = { issue("wifi.bind", ["request": String($0), "descriptor": $1]) }
        value.leaveRequest = { _ = command("wifi.release", ["request": String($0)]) }
    }
    return table(value)
}
let wifiTable1 = makeWiFiTable(1)
let wifiTable2 = makeWiFiTable(2)

func dispatchWiFi(_ event: Fields) -> Bool {
    let kind = string(event, "event")
    guard kind.hasPrefix("wifi.") else { return false }
    let interface = string(event, "interface")
    interface.withCString { name in
        switch kind {
        case "wifi.scan":
            let values = event["networks"] as? [Fields] ?? []
            let ssids = values.map { strdup(string($0, "ssid")) }
            let bssids = values.map { strdup(string($0, "bssid")) }
            defer { ssids.forEach { free($0) }; bssids.forEach { free($0) } }
            let networks = values.indices.map { network(values[$0], ssid: ssids[$0].map { UnsafePointer($0) }, bssid: bssids[$0].map { UnsafePointer($0) }) }
            networks.withUnsafeBufferPointer { wifiHandler.scanFinished?(wifiHandler.context, token(event), name, $0.baseAddress, $0.count, resultStatus(event)) }
        case "wifi.join": wifiHandler.joinFinished?(wifiHandler.context, token(event), name, resultStatus(event))
        case "wifi.link": wifiHandler.linkChanged?(wifiHandler.context, name)
        default: break
        }
    }
    return true
}
#endif
