#if os(Android) && AndroidCore && AndroidBluetooth
import CTKP
import Foundation
import Android

/// Who hears of classic Bluetooth. Events of an earlier session are for a handler that is gone.
private var handler: TKPBluetoothClassicHandler?
private var session = 0
private var pending: Set<UInt64> = []

func resetClassicBluetooth() { handler = nil; pending.removeAll() }

private func setHandler(_ pointer: UnsafePointer<TKPBluetoothClassicHandler>?) {
    resetClassicBluetooth()
    guard pointer != nil else { _ = command("btc.stop"); return }
    let result = command("btc.start")
    guard resultStatus(result) == .success else { return }
    session = number(result, "session")
    handler = copyHandler(pointer, TKPBluetoothClassicHandler())
}

/// Issues what is told of later, once for each token at a time.
private func start(_ operation: String, _ request: UInt64, _ fields: Fields = [:]) -> TKPStatus {
    guard handler != nil, pending.insert(request).inserted else { return .invalid }
    var fields = fields
    fields["request"] = String(request)
    let status = issue(operation, fields)
    if status != .success { pending.remove(request) }
    return status
}
private func ask(_ operation: String, _ request: UInt64, _ device: UnsafePointer<CChar>?, _ service: UnsafePointer<CChar>? = nil) -> TKPStatus {
    guard let device = text(device) else { return .invalid }
    return start(operation, request, ["device": device, "service": text(service) ?? ""])
}

private func withDevice(_ fields: Fields, rssi: Int?, _ body: (UnsafePointer<TKPBluetoothDevice>) -> Void) {
    let services = fields["services"] as? [String] ?? []
    string(fields, "address").withCString { address in
        withText(fields["name"] as? String) { name in
            withStrings(services) { services_ in
                var device = TKPBluetoothDevice()
                device.size = UInt32(MemoryLayout<TKPBluetoothDevice>.size)
                (device.address, device.name) = (address, name)
                device.deviceClass = UInt32(clamping: number(fields, "class"))
                (device.rssi, device.rssiKnown) = (Int32(clamping: rssi ?? 0), rssi != nil)
                device.paired = fields["paired"] as? Bool ?? false
                device.connected = fields["connected"] as? Bool ?? false
                (device.services, device.serviceCount) = (services_, services.count)
                body(&device)
            }
        }
    }
}

let classicTable: UnsafePointer<TKPBluetoothClassicInterface> = {
    // An app can't switch the radio, end a connection or forget a pairing, and
    // Android asks the user about pairing in a window of its own: those members are null.
    var value = TKPBluetoothClassicInterface()
    value.size = UInt32(MemoryLayout<TKPBluetoothClassicInterface>.size)
    value.setHandler = { setHandler($0) }
    value.controller = { visit, context in
        guard let visit else { return .invalid }
        let result = command("btc.controller"), status = resultStatus(result)
        guard status == .success else { return status }
        string(result, "name").withCString { name in
            "".withCString { address in
                var controller = TKPBluetoothController()
                controller.size = UInt32(MemoryLayout<TKPBluetoothController>.size)
                (controller.address, controller.name) = (address, name)
                controller.powered = result["powered"] as? Bool ?? false
                controller.discoverable = result["discoverable"] as? Bool ?? false
                visit(context, &controller)
            }
        }
        return .success
    }
    value.setName = { name in
        guard let name = text(name) else { return .invalid }
        return issue("btc.name", ["name": name])
    }
    value.setDiscoverable = { issue("btc.discoverable", ["value": $0]) }
    value.devices = { visit, context in
        guard let visit else { return .invalid }
        let result = command("btc.devices"), status = resultStatus(result)
        guard status == .success else { return status }
        for device in result["devices"] as? [Fields] ?? [] { withDevice(device, rssi: nil) { visit(context, $0) } }
        return .success
    }
    value.startInquiry = { handler == nil ? .invalid : issue("btc.inquire") }
    value.stopInquiry = { _ = command("btc.stopInquiry") }
    value.connect = { ask("btc.connect", $0, $1) }
    value.pair = { ask("btc.pair", $0, $1) }
    value.findRecords = { ask("btc.find", $0, $1, $2) }
    value.publishRecord = { request, record in
        guard let record, let encoded = bytes(record.pointee.bytes, record.pointee.length) else { return .invalid }
        return start("btc.publish", request, ["data": encoded])
    }
    value.unpublishRecord = { issue("btc.unpublish", ["record": String($0)]) }
    value.openChannel = { request, device, kind, number, service, encrypted in
        guard let device = text(device), kind == .RFCOMM || kind == .L2CAP else { return .invalid }
        guard kind == .RFCOMM, number == 0 else { return .unsupported }
        guard let service = text(service) else { return .invalid }
        return start("btc.open", request, ["device": device, "service": service, "encrypted": encrypted])
    }
    value.listen = { request, kind, number, _ in
        guard kind == .RFCOMM else { return kind == .L2CAP ? .unsupported : .invalid }
        return start("btc.listen", request, ["number": Int(number)])
    }
    value.stopListening = { kind, number in
        guard kind == .RFCOMM else { return kind == .L2CAP ? .unsupported : .invalid }
        return issue("btc.stopListening", ["number": Int(number)])
    }
    return table(value)
}()

/// Takes the descriptor of a channel that opened, which is this side's to close from then on.
private func takeDescriptor(_ event: Fields) -> Int32? {
    guard let channel = event["channel"] as? String else { return nil }
    let result = command("btc.take", ["channel": channel])
    return resultStatus(result) == .success ? Int32(exactly: number(result, "fd")) : nil
}

func dispatchClassicBluetooth(_ event: Fields) -> Bool {
    let kind = string(event, "event")
    guard kind.hasPrefix("btc.") else { return false }
    let descriptor = kind == "btc.opened" ? takeDescriptor(event) : nil
    let request = token(event), isIncoming = descriptor != nil && request == 0
    let isAnswer = event["request"] != nil && !isIncoming
    guard let handler, number(event, "session") == session, !isAnswer || pending.remove(request) != nil else {
        if let descriptor { close(descriptor) }
        return true
    }
    let context = handler.context, status = resultStatus(event)
    string(event, "device").withCString { device in
        switch kind {
        case "btc.controller": handler.controllerChanged?(context)
        case "btc.changed": withDevice(event["info"] as? Fields ?? [:], rssi: nil) { handler.deviceChanged?(context, $0) }
        case "btc.found":
            withDevice(event["info"] as? Fields ?? [:], rssi: event["rssi"] == nil ? nil : number(event, "rssi")) { handler.deviceFound?(context, $0) }
        case "btc.removed": handler.deviceRemoved?(context, device)
        case "btc.inquiryFinished": handler.inquiryFinished?(context, status)
        case "btc.connect": handler.connected?(context, request, device, status)
        case "btc.pair": handler.paired?(context, request, device, status)
        case "btc.find":
            let found = (event["records"] as? [String] ?? []).compactMap { Data(base64Encoded: $0) }
            let all = [UInt8](found.joined())
            all.withUnsafeBufferPointer { all in
                var start = 0
                let records = found.map { record in
                    defer { start += record.count }
                    return TKPBluetoothServiceRecord(bytes: all.baseAddress.map { $0 + start }, length: record.count)
                }
                records.withUnsafeBufferPointer { handler.recordsFound?(context, request, device, $0.baseAddress, $0.count, status) }
            }
        case "btc.published": handler.recordPublished?(context, request, token(event, "record"), status)
        case "btc.listening": handler.listening?(context, request, .RFCOMM, UInt16(clamping: number(event, "number")), status)
        case "btc.opened":
            guard let opened = handler.channelOpened else {
                if let descriptor { close(descriptor) }
                return
            }
            var channel = TKPBluetoothChannel()
            channel.size = UInt32(MemoryLayout<TKPBluetoothChannel>.size)
            (channel.request, channel.device, channel.protocol) = (request, device, .RFCOMM)
            channel.number = UInt16(clamping: number(event, "number"))
            channel.incomingMTU = UInt16(clamping: number(event, "incoming"))
            channel.outgoingMTU = UInt16(clamping: number(event, "outgoing"))
            channel.fd = descriptor ?? -1
            channel.status = status == .success && descriptor == nil ? .unavailable : status
            opened(context, &channel)
        default: break
        }
    }
    return true
}
#endif
