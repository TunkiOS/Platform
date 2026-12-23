#if os(Android) && AndroidCore && AndroidBluetooth
import CTKP
import Foundation
import Android

// GATT by attribute instances, and LE channels. The host keeps the
// identifiers, turns and transactions; this carries them across.

/// A handler, and the host's number for it: events of an earlier one are for a handler that is gone.
private struct Listener<Handler> { var handler: Handler; var session: Int }
private var client: Listener<TKPGATTClientHandler>?
private var server: Listener<TKPGATTServerHandler>?
private var channels: Listener<TKPL2CAPHandler>?

func resetGATT() { (client, server, channels) = (nil, nil, nil) }

private func listener<Handler>(_ pointer: UnsafePointer<Handler>?, _ initial: Handler, _ kind: String) -> Listener<Handler>? {
    guard pointer != nil else { _ = command(kind + ".stop"); return nil }
    let result = command(kind + ".start")
    guard resultStatus(result) == .success else { return nil }
    return Listener(handler: copyHandler(pointer, initial), session: number(result, "session"))
}

private let attDomain: StaticString = "att"
private func result(_ event: Fields) -> TKPGATTResult {
    let status = resultStatus(event), code = number(event, "code")
    guard status != .success, code != 0 else { return TKPGATTResult(status: status, domain: nil, code: 0) }
    return TKPGATTResult(status: status, domain: UnsafeRawPointer(attDomain.utf8Start).assumingMemoryBound(to: CChar.self), code: Int64(code))
}
private func withBytes(_ event: Fields, _ body: (UnsafePointer<UInt8>?, Int) -> Void) {
    [UInt8](data(event)).withUnsafeBufferPointer { body($0.baseAddress, $0.count) }
}

// MARK: The client

private func ask(_ operation: String, _ request: UInt64, _ device: UnsafePointer<CChar>?, _ attribute: UInt64 = 0, _ fields: Fields = [:]) -> TKPStatus {
    guard let device = text(device) else { return .invalid }
    var fields = fields
    (fields["request"], fields["device"], fields["attribute"]) = (String(request), device, String(attribute))
    return issue("gatt." + operation, fields)
}
let gattClientTable: UnsafePointer<TKPGATTClientInterface> = {
    var value = TKPGATTClientInterface()
    value.size = UInt32(MemoryLayout<TKPGATTClientInterface>.size)
    value.setHandler = { client = listener($0, TKPGATTClientHandler(), "gatt") }
    value.discoverServices = { ask("services", $0, $1, 0, ["primary": $2]) }
    value.discoverIncludedServices = { ask("included", $0, $1, $2) }
    value.discoverCharacteristics = { ask("characteristics", $0, $1, $2) }
    value.discoverDescriptors = { ask("descriptors", $0, $1, $2) }
    value.read = { ask("read", $0, $1, $2, ["offset": Int($3)]) }
    value.write = { request, device, attribute, offset, pointer, count, response in
        guard let data = bytes(pointer, count) else { return .invalid }
        return ask("write", request, device, attribute, ["offset": Int(offset), "data": data, "response": response])
    }
    value.setNotifications = { ask("notifications", $0, $1, $2, ["enabled": $3]) }
    value.readRSSI = { ask("rssi", $0, $1) }
    return table(value)
}()

private func dispatchClient(_ kind: Substring, _ event: Fields) {
    guard let client, number(event, "session") == client.session else { return }
    let handler = client.handler, context = handler.context
    let request = token(event), attribute = token(event, "attribute"), outcome = result(event)
    string(event, "device").withCString { device in
        switch kind {
        case "discovered":
            guard let kind = TKPGATTAttributeKind(rawValue: UInt8(clamping: number(event, "kind"))) else { return }
            let found = event["attributes"] as? [Fields] ?? []
            withStrings(found.map { string($0, "uuid") }) { uuids in
                let instances = found.enumerated().map { index, one in
                    TKPGATTAttributeInstance(identifier: token(one, "id"), kind: kind, uuid: uuids?[index],
                                             properties: TKPGATTProperties(rawValue: UInt8(clamping: number(one, "properties"))), primary: one["primary"] as? Bool ?? false)
                }
                instances.withUnsafeBufferPointer { handler.discovered?(context, request, device, token(event, "parent"), kind, $0.baseAddress, $0.count, outcome) }
            }
        case "value": withBytes(event) { handler.valueUpdated?(context, request, device, attribute, $0, $1, outcome) }
        case "written": handler.writeFinished?(context, request, device, attribute, outcome)
        case "notifications": handler.notificationsChanged?(context, request, device, attribute, event["enabled"] as? Bool ?? false, outcome)
        case "invalidated": handler.databaseInvalidated?(context, device)
        case "rssi": handler.rssiRead?(context, request, device, Int32(clamping: number(event, "rssi")), outcome)
        default: break
        }
    }
}

// MARK: The server

private func list<Element>(_ values: UnsafePointer<Element>?, _ count: Int) -> [Element]? {
    guard count == 0 || values != nil, count >= 0, count <= 1024 else { return nil }
    return Array(UnsafeBufferPointer(start: values, count: count))
}
private func fields(_ attribute: TKPGATTLocalAttribute) -> Fields? {
    guard let uuid = text(attribute.uuid), attribute.length <= 512, let value = bytes(attribute.value, attribute.length) else { return nil }
    var fields: Fields = ["id": String(attribute.identifier), "uuid": uuid, "permissions": Int(attribute.permissions.rawValue)]
    // Without bytes there is no fixed value, whatever the pointer is, and reads ask the program.
    if attribute.length > 0 { fields["data"] = value }
    return fields
}
private func fields(_ service: TKPGATTLocalService) -> Fields? {
    guard let uuid = text(service.uuid), let characteristics = list(service.characteristics, service.characteristicCount),
          let included = list(service.includedServices, service.includedServiceCount) else { return nil }
    var made: [Fields] = []
    for characteristic in characteristics {
        guard var one = fields(characteristic.attribute), let descriptors = list(characteristic.descriptors, characteristic.descriptorCount) else { return nil }
        let described = descriptors.compactMap { fields($0) }
        guard described.count == descriptors.count else { return nil }
        one["properties"] = Int(characteristic.properties.rawValue)
        one["descriptors"] = described
        made.append(one)
    }
    return ["id": String(service.identifier), "uuid": uuid, "primary": service.primary, "included": included.map { String($0) }, "characteristics": made]
}
let gattServerTable: UnsafePointer<TKPGATTServerInterface> = {
    var value = TKPGATTServerInterface()
    value.size = UInt32(MemoryLayout<TKPGATTServerInterface>.size)
    value.setHandler = { server = listener($0, TKPGATTServerHandler(), "gatts") }
    value.publish = { request, service in
        guard var fields = service.flatMap({ fields($0.pointee) }) else { return .invalid }
        fields["request"] = String(request)
        return issue("gatts.publish", fields)
    }
    value.unpublish = { issue("gatts.unpublish", ["request": String($0), "id": String($1)]) }
    value.respond = { transaction, status, pointer, count in
        guard let transaction = text(transaction), let data = bytes(pointer, count) else { return .invalid }
        return issue("gatts.respond", ["transaction": transaction, "code": Int(status), "data": data])
    }
    value.notify = { request, central, characteristic, pointer, count in
        guard let central = text(central), let data = bytes(pointer, count) else { return .invalid }
        return issue("gatts.notify", ["request": String(request), "device": central, "id": String(characteristic), "data": data])
    }
    value.canNotify = { centrals, count, characteristic, length in
        let names = strings(centrals, count)
        guard names.count == count, length >= 0 else { return .invalid }
        return issue("gatts.canNotify", ["centrals": names, "id": String(characteristic), "length": min(length, 0xFFFF)])
    }
    return table(value)
}()

private func dispatchServer(_ kind: Substring, _ event: Fields) {
    guard let server, number(event, "session") == server.session else { return }
    let handler = server.handler, context = handler.context, identifier = token(event, "id"), transaction = string(event, "transaction")
    /// A request that nobody can take is refused.
    func ask(_ body: (() -> Void)?) {
        if let body { body() } else { _ = issue("gatts.respond", ["transaction": transaction, "code": 0x0E]) }
    }
    string(event, "device").withCString { device in
        switch kind {
        case "published": handler.published?(context, token(event), identifier, result(event))
        case "unpublished": handler.unpublished?(context, token(event), identifier, result(event))
        case "read":
            ask(handler.read.map { read in { transaction.withCString { read(context, $0, device, identifier, UInt16(clamping: number(event, "offset")), number(event, "maximum")) } } })
        case "write":
            ask(handler.write.map { write in {
                let entries = event["writes"] as? [Fields] ?? [], values = entries.map { data($0) }
                [UInt8](values.joined()).withUnsafeBufferPointer { all in
                    var start = 0
                    let writes = zip(entries, values).map { entry, value in
                        defer { start += value.count }
                        return TKPGATTLocalWrite(attribute: token(entry, "id"), value: all.baseAddress.map { $0 + start }, length: value.count)
                    }
                    transaction.withCString { write(context, $0, device, writes, writes.count, event["prepared"] as? Bool ?? false) }
                }
            } })
        case "subscription": handler.subscriptionChanged?(context, device, identifier, UInt16(clamping: number(event, "configuration")))
        case "disconnected": handler.centralDisconnected?(context, device)
        case "notified":
            handler.notificationFinished?(context, token(event), device, identifier, result(event))
            handler.notificationCapacityChanged?(context)
        default: break
        }
    }
}

// MARK: Channels

let channelTable: UnsafePointer<TKPL2CAPInterface> = {
    var value = TKPL2CAPInterface()
    value.size = UInt32(MemoryLayout<TKPL2CAPInterface>.size)
    value.setHandler = { channels = listener($0, TKPL2CAPHandler(), "lec") }
    value.publish = { issue("lec.publish", ["request": String($0), "encrypted": $1]) }
    value.unpublish = { issue("lec.unpublish", ["request": String($0), "psm": Int($1)]) }
    value.open = { request, device, psm in
        guard let device = text(device), (1...0xFF).contains(psm) else { return .invalid }
        return issue("lec.open", ["request": String(request), "device": device, "psm": Int(psm)])
    }
    return table(value)
}()

private func dispatchChannels(_ kind: Substring, _ event: Fields) {
    let descriptor = kind == "opened" ? takeDescriptor(event) : nil
    guard let channels, number(event, "session") == channels.session else {
        if let descriptor { close(descriptor) }
        return
    }
    let handler = channels.handler, context = handler.context, request = token(event), status = resultStatus(event)
    let psm = UInt16(clamping: number(event, "psm"))
    switch kind {
    case "published": handler.published?(context, request, psm, status)
    case "unpublished": handler.unpublished?(context, request, psm, status)
    case "opened":
        guard let opened = handler.opened else {
            if let descriptor { close(descriptor) }
            return
        }
        string(event, "device").withCString { opened(context, request, $0, psm, descriptor ?? -1, status == .success && descriptor == nil ? .unavailable : status) }
    default: break
    }
}

func dispatchGATT(_ event: Fields) -> Bool {
    let parts = string(event, "event").split(separator: ".", maxSplits: 1)
    guard parts.count == 2 else { return false }
    switch parts[0] {
    case "gatt": dispatchClient(parts[1], event)
    case "gatts": dispatchServer(parts[1], event)
    case "lec": dispatchChannels(parts[1], event)
    default: return false
    }
    return true
}
#endif
