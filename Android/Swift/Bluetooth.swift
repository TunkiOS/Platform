#if os(Android) && AndroidCore && AndroidBluetooth
import CTKP
import Foundation
import Android

var bluetoothHandler = TKPBluetoothHandler()
var serverHandler = TKPBluetoothServerHandler()
private func deviceFields(_ request: UInt64, _ device: UnsafePointer<CChar>?, _ characteristic: UnsafePointer<CChar>? = nil) -> Fields? {
    guard let device = text(device) else { return nil }
    var fields: Fields = ["request": String(request), "device": device]
    if let characteristic = text(characteristic) { fields["characteristic"] = characteristic }
    return fields
}
private func deviceCommand(_ op: String, _ request: UInt64, _ device: UnsafePointer<CChar>?, _ characteristic: UnsafePointer<CChar>? = nil) -> TKPStatus {
    guard let fields = deviceFields(request, device, characteristic) else { return .invalid }; return issue(op, fields)
}
private func publish(_ request: UInt64, _ services: UnsafePointer<TKPGATTService>?, _ count: Int) -> TKPStatus {
    guard count >= 0, count == 0 || services != nil else { return .invalid }
    var values: [Fields] = []
    for i in 0..<count {
        let service = services![i]
        guard let uuid = text(service.uuid), service.count == 0 || service.characteristics != nil else { return .invalid }
        var characteristics: [Fields] = []
        for j in 0..<service.count {
            let attribute = service.characteristics![j]
            guard let id = text(attribute.uuid) else { return .invalid }
            characteristics.append(["uuid": id, "properties": attribute.properties.rawValue])
        }
        values.append(["uuid": uuid, "primary": service.primary, "characteristics": characteristics])
    }
    return issue("bt.publish", ["request": String(request), "services": values])
}
private func makeBluetoothTable() -> UnsafePointer<TKPBluetoothInterface> {
    var value = TKPBluetoothInterface()
    value.size = UInt32(MemoryLayout<TKPBluetoothInterface>.size)
    value.version = UInt32(kTKPBluetoothVersion)
    value.setHandler = { bluetoothHandler = copyHandler($0, TKPBluetoothHandler()) }
    value.state = {
        let result = command("bt.state")
        if number(result, "state") == 4 { return bluetoothEnabled() ? .poweredOn : .poweredOff }
        return TKPBluetoothState(rawValue: Int32(number(result, "state"))) ?? .unknown
    }
    value.startScan = { issue("bt.scan", ["services": strings($0, $1), "duplicates": $2]) }
    value.stopScan = { _ = command("bt.stopScan") }
    value.connect = { deviceCommand("bt.connect", $0, $1) }
    value.disconnect = { _ = deviceCommand("bt.disconnect", 0, $0) }
    value.maximumWriteLength = { device in guard let device = text(device) else { return 0 }; return number(command("bt.mtu", ["device": device]), "length") }
    value.discoverServices = { deviceCommand("bt.services", $0, $1) }
    value.discoverCharacteristics = { request, device, service in
        guard var fields = deviceFields(request, device), let service = text(service) else { return .invalid }
        fields["service"] = service; return issue("bt.characteristics", fields)
    }
    value.read = { deviceCommand("bt.read", $0, $1, $2) }
    value.write = { request, device, characteristic, pointer, count, response in
        guard var fields = deviceFields(request, device, characteristic), fields["characteristic"] != nil,
              let data = bytes(pointer, count) else { return .invalid }
        fields["data"] = data; fields["response"] = response; return issue("bt.write", fields)
    }
    value.setNotifications = { device, characteristic, enabled in
        guard var fields = deviceFields(0, device, characteristic), fields["characteristic"] != nil else { return .invalid }
        fields["enabled"] = enabled; return issue("bt.notifications", fields)
    }
    value.setServerHandler = { serverHandler = copyHandler($0, TKPBluetoothServerHandler()) }
    value.publishServices = { publish(0, $0, $1) }
    value.unpublishServices = { _ = command("bt.unpublish") }
    value.startAdvertising = { name, services, count in issue("bt.advertise", ["name": text(name) ?? "", "services": strings(services, count)]) }
    value.stopAdvertising = { _ = command("bt.stopAdvertise") }
    value.notify = { characteristic, pointer, count in
        guard let characteristic = text(characteristic), let data = bytes(pointer, count) else { return .invalid }
        return issue("bt.notify", ["characteristic": characteristic, "data": data])
    }
    value.publishServicesAsync = { publish($0, $1, $2) }
    value.gattClient = gattClientTable
    value.gattServer = gattServerTable
    value.l2cap = channelTable
    value.classic = classicTable
    return table(value)
}
let bluetoothTable = makeBluetoothTable()

func dispatchBluetooth(_ event: Fields) -> Bool {
    let kind = string(event, "event"); guard kind.hasPrefix("bt.") else { return false }
    let request = token(event), status = resultStatus(event), device = string(event, "device"), characteristic = string(event, "characteristic")
    device.withCString { device in
        characteristic.withCString { characteristic in
            switch kind {
            case "bt.state": bluetoothHandler.stateChanged?(bluetoothHandler.context, TKPBluetoothState(rawValue: Int32(number(event, "state"))) ?? .unknown)
            case "bt.discovered":
                withText(event["name"] as? String) { name in
                    data(event).withUnsafeBytes { bluetoothHandler.deviceDiscovered?(bluetoothHandler.context, device, name, Int32(clamping: number(event, "rssi")), $0.bindMemory(to: UInt8.self).baseAddress, $0.count) }
                }
            case "bt.connected": bluetoothHandler.connected?(bluetoothHandler.context, request, device, status)
            case "bt.disconnected": bluetoothHandler.disconnected?(bluetoothHandler.context, device, status)
            case "bt.mtuChanged": bluetoothHandler.mtuChanged?(bluetoothHandler.context, device, UInt16(clamping: number(event, "mtu")))
            case "bt.services":
                let services = event["services"] as? [String] ?? []
                withStrings(services) { bluetoothHandler.servicesDiscovered?(bluetoothHandler.context, request, device, $0, services.count, status) }
            case "bt.characteristics":
                let ids = event["characteristics"] as? [String] ?? []
                let properties = (event["properties"] as? [Int] ?? []).map { UInt8(clamping: $0) }
                guard ids.count == properties.count else { return }
                string(event, "service").withCString { service in
                    withStrings(ids) { pointers in properties.withUnsafeBufferPointer { bluetoothHandler.characteristicsDiscovered?(bluetoothHandler.context, request, device, service, pointers, $0.baseAddress, ids.count, status) } }
                }
            case "bt.value":
                data(event).withUnsafeBytes { bluetoothHandler.valueUpdated?(bluetoothHandler.context, request, device, characteristic, $0.bindMemory(to: UInt8.self).baseAddress, $0.count, status) }
            case "bt.written": bluetoothHandler.writeFinished?(bluetoothHandler.context, request, device, characteristic, status)
            case "bt.published": serverHandler.servicesPublished?(serverHandler.context, request, status)
            case "bt.serverDisconnected": serverHandler.centralDisconnected?(serverHandler.context, device)
            case "bt.subscription": serverHandler.subscriptionChanged?(serverHandler.context, device, characteristic, (event["subscribed"] as? Bool) ?? false)
            case "bt.serverRead":
                var value = [UInt8](repeating: 0, count: 512)
                let actual = value.withUnsafeMutableBufferPointer { serverHandler.read?(serverHandler.context, device, characteristic, $0.baseAddress, $0.count) ?? -1 }
                let ok = actual >= 0 && actual <= value.count
                let response = ok ? Data(value.prefix(Int(actual))).base64EncodedString() : ""
                _ = command("bt.respond", ["id": string(event, "id"), "accepted": ok, "data": response])
            case "bt.serverWrite":
                let accepted = data(event).withUnsafeBytes { serverHandler.write?(serverHandler.context, device, characteristic, $0.bindMemory(to: UInt8.self).baseAddress, $0.count) ?? false }
                _ = command("bt.respond", ["id": string(event, "id"), "accepted": accepted])
            default: break
            }
        }
    }
    return true
}
#endif
