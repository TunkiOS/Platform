#if os(Android) && AndroidCore && AndroidServices
import CTKP
import TKPAndroidCore
import AndroidContext
import AndroidHardware
import Foundation
import Android

private var desktop = TKPDesktopHandler(), location = TKPLocationHandler(), input = TKPInputHandler()
private var accessibility = TKPAccessibilityHandler(), midi = TKPMIDIHandler()
private var accessibilityWindow: TKPWindowRef?
private func boolean(_ value: Fields, _ name: String = "value") -> Bool { value[name] as? Bool ?? false }
private func sensorType(_ kind: TKPSensorKind) -> SensorType? {
    switch kind { case .accelerometer: return .accelerometer; case .gyroscope: return .gyroscope
    case .magnetometer: return .magneticField; case .pressure: return .pressure; case .ambientLight: return .light; default: return nil }
}
private func hasSensor(_ kind: TKPSensorKind) -> Bool {
    if let name = try? AndroidContext.application.getPackageName(), let manager = SensorManager(package: name), let type = sensorType(kind) {
        return manager.defaultSensor(type: type) != nil
    }
    return boolean(command("sensor.has", ["kind": kind.rawValue]))
}
private func baseInput() -> UnsafePointer<TKPInputInterface>? {
    TKPAndroidBackend()?.pointee.extension?(kTKPInputExtension, UInt32(kTKPInputVersion))?.assumingMemoryBound(to: TKPInputInterface.self)
}
private let inputTable: UnsafePointer<TKPInputInterface> = {
    var value = TKPInputInterface(); value.size = UInt32(MemoryLayout<TKPInputInterface>.size); value.version = UInt32(kTKPInputVersion)
    value.start = { handler in
        guard handler != nil else { return .invalid }; input = copyHandler(handler, TKPInputHandler())
        return baseInput()?.pointee.start?(handler) ?? .success
    }
    value.stop = { for kind in 0...4 { _ = command("sensor.stop", ["kind": kind]) }; baseInput()?.pointee.stop?(); input = TKPInputHandler() }
    value.rumble = { baseInput()?.pointee.rumble?($0, $1, $2, $3) ?? .unsupported }
    value.hasSensor = { hasSensor($0) }
    value.startSensor = { kind, interval in guard interval.isFinite, interval >= 0 else { return .invalid }; return issue("sensor.start", ["kind": kind.rawValue, "interval": interval]) }
    value.stopSensor = { _ = command("sensor.stop", ["kind": $0.rawValue]) }
    return table(value)
}()
private let locationTable: UnsafePointer<TKPLocationInterface> = {
    var value = TKPLocationInterface(); value.size = UInt32(MemoryLayout<TKPLocationInterface>.size); value.version = UInt32(kTKPLocationVersion)
    value.start = { handler in guard handler != nil else { return .invalid }; location = copyHandler(handler, TKPLocationHandler()); return .success }
    value.stop = { _ = command("location.stop"); location = TKPLocationHandler() }
    value.startUpdates = { accuracy in guard accuracy.isFinite, accuracy >= 0 else { return .invalid }; return issue("location.start", ["accuracy": accuracy]) }
    value.stopUpdates = { _ = command("location.stop") }
    return table(value)
}()
private let desktopTable: UnsafePointer<TKPDesktopInterface> = {
    var value = TKPDesktopInterface(); value.size = UInt32(MemoryLayout<TKPDesktopInterface>.size); value.version = UInt32(kTKPDesktopVersion)
    value.start = { handler in guard handler != nil else { return .invalid }; desktop = copyHandler(handler, TKPDesktopHandler()); return .success }
    value.stop = { desktop = TKPDesktopHandler() }
    value.showNotification = { notification in
        guard let notification, notification.pointee.size >= MemoryLayout<TKPNotification>.size, let identifier = text(notification.pointee.identifier) else { return .invalid }
        let n = notification.pointee
        guard n.actionCount <= Int.max / 2, n.timeout.isFinite, n.timeout >= 0 else { return .invalid }
        return issue("desktop.notify", ["identifier": identifier, "title": text(n.title) ?? "", "body": text(n.body) ?? "", "actions": strings(n.actions, n.actionCount * 2), "timeout": n.timeout])
    }
    value.closeNotification = { if let identifier = text($0) { _ = command("desktop.closeNotification", ["identifier": identifier]) } }
    value.colorScheme = { TKPColorScheme(rawValue: Int32(number(command("desktop.scheme"), "value"))) ?? .noPreference }
    value.accentColor = { UInt32(truncatingIfNeeded: number(command("desktop.accent"), "value")) }
    value.prefersHighContrast = { boolean(command("desktop.contrast")) }
    value.prefersReducedMotion = { boolean(command("desktop.motion")) }
    value.inhibit = { what, reason, output in
        guard let output else { return .invalid }
        let result = command("desktop.inhibit", ["what": what.rawValue, "reason": text(reason) ?? ""])
        if resultStatus(result) == .success { output.pointee = token(result, "token") }; return resultStatus(result)
    }
    value.uninhibit = { _ = command("desktop.uninhibit", ["token": String($0)]) }
    value.onBattery = { boolean(command("desktop.battery"), "onBattery") }
    value.batteryLevel = { let reply = command("desktop.battery"); return resultStatus(reply) == .success ? decimal(reply, "level") : -1 }
    value.openFileDialog = { request, _, title, types, count, multiple, directories in issue("desktop.open", ["request": String(request), "title": text(title) ?? "", "types": strings(types, count), "multiple": multiple, "directories": directories]) }
    value.saveFileDialog = { request, _, title, suggested in issue("desktop.save", ["request": String(request), "title": text(title) ?? "", "suggested": text(suggested) ?? ""]) }
    value.openURL = { guard let url = text($0) else { return .invalid }; return issue("desktop.url", ["url": url]) }
    value.setNowPlaying = { title, artist, duration, position, playing in
        guard duration.isFinite, position.isFinite else { return .invalid }
        return issue("desktop.nowPlaying", ["title": text(title) ?? "", "artist": text(artist) ?? "", "duration": duration, "position": position, "playing": playing])
    }
    value.clearNowPlaying = { _ = command("desktop.clearPlaying") }
    return table(value)
}()
private let filesTable: UnsafePointer<TKPFilesInterface> = {
    var value = TKPFilesInterface(); value.size = UInt32(MemoryLayout<TKPFilesInterface>.size); value.version = UInt32(kTKPFilesVersion)
    value.open = { url, mode, output in
        guard let url = text(url), let output, output.pointee.size >= MemoryLayout<TKPFileDescriptor>.size else { return .invalid }
        let result = command("file.open", ["url": url, "mode": mode.rawValue]); guard resultStatus(result) == .success else { return resultStatus(result) }
        guard let fd = result["descriptor"] as? NSNumber, fd.intValue >= 0 else { return .unavailable }
        output.pointee = TKPFileDescriptor(size: UInt32(MemoryLayout<TKPFileDescriptor>.size), descriptor: fd.int32Value,
            offset: (result["offset"] as? NSNumber)?.int64Value ?? 0, length: (result["length"] as? NSNumber)?.int64Value ?? -1, seekable: boolean(result,"seekable")); return .success
    }
    value.retainAccess = { url, mode in guard let url = text(url) else { return .invalid }; return issue("file.retain", ["url":url,"mode":mode.rawValue]) }
    value.releaseAccess = { url, mode in if let url = text(url) { _ = command("file.release", ["url":url,"mode":mode.rawValue]) } }
    #if AndroidFiles
    extendAndroidFiles(&value)
    #endif
    return table(value)
}()
private let secretsTable: UnsafePointer<TKPSecretsInterface> = {
    var value = TKPSecretsInterface(); value.size = UInt32(MemoryLayout<TKPSecretsInterface>.size); value.version = UInt32(kTKPSecretsVersion)
    value.set = { service, account, pointer, count in
        guard let service = text(service), let account = text(account), let data = bytes(pointer,count) else { return .invalid }
        return issue("secret.set", ["service":service,"account":account,"data":data])
    }
    value.copy = { service, account, output, length, found in
        guard let service = text(service), let account = text(account), let output, let length, let found else { return .invalid }
        let reply = command("secret.copy", ["service":service,"account":account]); guard resultStatus(reply) == .success else { return resultStatus(reply) }
        guard boolean(reply,"found") else { output.pointee = nil; length.pointee = 0; found.pointee = false; return .success }
        guard let decoded = Data(base64Encoded: string(reply,"data")), let memory = malloc(max(1,decoded.count)) else { return .noMemory }
        decoded.withUnsafeBytes { bytes in
            if let address = bytes.baseAddress, !bytes.isEmpty { _ = memcpy(memory, address, bytes.count) }
        }
        output.pointee = memory; length.pointee = decoded.count; found.pointee = true; return .success
    }
    value.remove = { service, account in guard let service = text(service), let account = text(account) else { return .invalid }; return issue("secret.remove", ["service":service,"account":account]) }
    return table(value)
}()
private func records(_ pointer: UnsafePointer<TKPServiceRecord>?, _ count: Int) -> [Fields]? {
    guard count >= 0, count == 0 || pointer != nil else { return nil }
    var result: [Fields] = []
    for i in 0..<count {
        let record = pointer![i]; guard let key = text(record.key) else { return nil }
        var value: Fields = ["key":key]
        if record.value != nil { guard let data = bytes(record.value,record.length) else { return nil }; value["data"] = data }
        else if record.length != 0 { return nil }
        result.append(value)
    }
    return result
}
func installNetworkAdvertisement() {
    var value = TKPNetworkInterface()
    value.serviceRegister = { name, type, port, pointer, count in
        guard let name = text(name), let type = text(type), let records = records(pointer,count) else { return .invalid }
        return issue("nsd.register", ["name":name,"type":type,"port":port,"records":records])
    }
    value.serviceUpdate = { pointer,count in guard let records = records(pointer,count) else { return .invalid }; return issue("nsd.update",["records":records]) }
    value.serviceStop = { _ = command("nsd.stop") }
    TKPAndroidSetNetworkAdvertisement(&value)
}
private let accessibilityTable: UnsafePointer<TKPAccessibilityInterface> = {
    var value = TKPAccessibilityInterface(); value.size = UInt32(MemoryLayout<TKPAccessibilityInterface>.size); value.version = UInt32(kTKPAccessibilityVersion)
    value.start = { handler in guard handler != nil else { return .invalid }; accessibility = copyHandler(handler,TKPAccessibilityHandler()); return issue("accessibility.start") }
    value.stop = { _ = command("accessibility.stop"); accessibility = TKPAccessibilityHandler(); accessibilityWindow = nil }
    value.isActive = { boolean(command("accessibility.active")) }
    value.setTree = { window,nodes,count in
        guard let window, count >= 0, count == 0 || nodes != nil else { return .invalid }
        var values: [Fields] = []
        for i in 0..<count {
            let node = nodes![i]; guard node.size >= MemoryLayout<TKPAccessibilityNode>.size else { return .invalid }
            values.append(["id":String(node.identifier),"parent":String(node.parent),"role":node.role.rawValue,"state":node.state.rawValue,
                "label":text(node.label) ?? "","value":text(node.value) ?? "","hint":text(node.hint) ?? "","x":node.frame.origin.x,"y":node.frame.origin.y,"width":node.frame.size.width,"height":node.frame.size.height])
        }
        let result = issue("accessibility.tree",["window":String(TKPAndroidWindowIdentifier(window)),"nodes":values]); if result == .success { accessibilityWindow = window }; return result
    }
    value.setFocus = { window, id in _ = command("accessibility.focus",["id":String(id),"window":String(TKPAndroidWindowIdentifier(window))]) }
    value.announce = { if let text = text($0) { _ = command("accessibility.announce",["text":text]) } }
    return table(value)
}()
private let midiTable: UnsafePointer<TKPMIDIInterface> = {
    var value = TKPMIDIInterface(); value.size = UInt32(MemoryLayout<TKPMIDIInterface>.size); value.version = UInt32(kTKPMIDIVersion)
    value.setHandler = { midi = copyHandler($0,TKPMIDIHandler()); _ = command("midi.enumerate") }
    value.enumerate = { visit,context in
        guard let visit, let endpoints = command("midi.enumerate")["endpoints"] as? [Fields] else { return }
        for item in endpoints {
            withText(string(item,"name")) { name in withText(item["device"] as? String) { device in withText(item["manufacturer"] as? String) { manufacturer in withText(item["model"] as? String) { model in
                var info = TKPMIDIEndpointInfo(size:UInt32(MemoryLayout<TKPMIDIEndpointInfo>.size),endpoint:Int32(clamping:number(item,"id")),direction:TKPMIDIDirection(rawValue:Int32(number(item,"direction"))) ?? .source,name:name,device:device,manufacturer:manufacturer,model:model,virtualEndpoint:boolean(item,"virtual"),offline:false)
                visit(context,&info)
            } } } }
        }
    }
    value.connect = { issue("midi.connect",["id":$0]) }
    value.disconnect = { _ = command("midi.disconnect",["id":$0]) }
    value.send = { endpoint,timestamp,pointer,count in guard timestamp.isFinite, timestamp >= 0, let data = bytes(pointer,count) else { return .invalid }; return issue("midi.send",["id":endpoint,"timestamp":timestamp,"data":data]) }
    return table(value)
}()
func systemExtension(_ name: String) -> UnsafeRawPointer? {
    switch name {
    case kTKPInputExtension: return UnsafeRawPointer(inputTable)
    case kTKPLocationExtension: return UnsafeRawPointer(locationTable)
    case kTKPDesktopExtension: return UnsafeRawPointer(desktopTable)
    case kTKPFilesExtension: return UnsafeRawPointer(filesTable)
    #if AndroidLibrary
    case kTKPMediaLibraryExtension: return UnsafeRawPointer(androidMediaLibraryTable)
    #endif
    case kTKPSecretsExtension: return UnsafeRawPointer(secretsTable)
    case kTKPAccessibilityExtension: return UnsafeRawPointer(accessibilityTable)
    case kTKPMIDIExtension: return UnsafeRawPointer(midiTable)
    default: return nil
    }
}
func resetSystemHandlers() {
    #if AndroidFiles
    resetAndroidFileMedia()
    #endif
    desktop = TKPDesktopHandler(); location = TKPLocationHandler(); input = TKPInputHandler(); accessibility = TKPAccessibilityHandler(); midi = TKPMIDIHandler(); accessibilityWindow = nil }
func dispatchSystem(_ event: Fields) {
    #if AndroidFiles
    if dispatchAndroidFileMedia(event) { return }
    #endif
    switch string(event,"event") {
    case "location.fix":
        var value = TKPLocationFix(size:UInt32(MemoryLayout<TKPLocationFix>.size),latitude:decimal(event,"latitude"),longitude:decimal(event,"longitude"),altitude:decimal(event,"altitude"),accuracy:decimal(event,"accuracy"),speed:decimal(event,"speed"),course:decimal(event,"course"),timestamp:decimal(event,"timestamp"))
        location.fixUpdated?(location.context,&value)
    case "sensor.reading":
        guard let kind = TKPSensorKind(rawValue:Int32(number(event,"kind"))) else { return }
        var value = TKPSensorReading(size:UInt32(MemoryLayout<TKPSensorReading>.size),kind:kind,timestamp:decimal(event,"timestamp"),x:decimal(event,"x"),y:decimal(event,"y"),z:decimal(event,"z")); input.sensorReading?(input.context,&value)
    case "desktop.appearance": desktop.appearanceChanged?(desktop.context)
    case "desktop.notification":
        withText(string(event,"identifier")) { identifier in withText(event["action"] as? String) { action in desktop.notificationActivated?(desktop.context,identifier,action) } }
    case "desktop.notificationClosed": withText(string(event,"identifier")) { desktop.notificationClosed?(desktop.context,$0) }
    case "desktop.dialog": let paths = event["paths"] as? [String] ?? []; withStrings(paths) { desktop.dialogFinished?(desktop.context,token(event),$0,paths.count,resultStatus(event)) }
    case "desktop.mediaKey": if let key = TKPMediaKey(rawValue:Int32(number(event,"key"))) { desktop.mediaKeyPressed?(desktop.context,key) }
    case "accessibility.active": accessibility.activeChanged?(accessibility.context,boolean(event))
    case "accessibility.action": if let window = TKPAndroidWindowForIdentifier(token(event,"window")), let action = TKPAccessibilityAction(rawValue:Int32(number(event,"action"))) { accessibility.actionRequested?(accessibility.context,window,token(event,"id"),action) }
    case "midi.changed": midi.endpointsChanged?(midi.context)
    case "midi.data": data(event).withUnsafeBytes { midi.received?(midi.context,Int32(clamping:number(event,"id")),decimal(event,"timestamp"),$0.bindMemory(to:UInt8.self).baseAddress,$0.count) }
    default: break
    }
}
#endif
