import Foundation
#if canImport(CoreGraphics)
import CoreGraphics
#endif
import TunkiPlatform

// The Swift layer over a platform library, run against the POSIX one.
var failures = 0
func check(_ condition: @autoclosure () -> Bool, _ message: String, line: Int = #line) {
    if !condition() { print("FAIL line \(line): \(message)"); failures += 1 }
}

var events: [PlatformEvent] = []
let path = CommandLine.arguments.dropFirst().first ?? "libTunkiPlatform.so"
let platform: CPlatform
do { platform = try CPlatform(libraryPath: path, handler: { events.append($0) }) } catch {
    print("FAIL: could not load \(path): \(error)"); exit(1)
}
check((try? CPlatform(libraryPath: "/no/such/library", handler: { _ in })) == nil, "a missing library throws")
check(platform.name == "posix", "the library names itself")

let window = try! platform.makeWindow(title: "w", frame: CGRect(x: 1, y: 2, width: 300, height: 200))
check(window.frame == CGRect(x: 1, y: 2, width: 300, height: 200), "the frame is what it was made with")
window.frame = CGRect(x: 1, y: 2, width: 320, height: 240)
window.requestRedraw()
platform.pumpEvents(timeout: 0)
check(events == [.resized(window: window.id, size: CGSize(width: 320, height: 240)), .redraw(window: window.id)], "frame and redraw requests become events: \(events)")

var ticks = 0
var timer: AnyObject? = try! platform.schedule(after: 0.01, repeats: true) { ticks += 1 }
for _ in 0..<5 { platform.pumpEvents(timeout: 0.02) }
check(ticks >= 3, "a repeating timer fires repeatedly")
timer = nil
let seen = ticks
for _ in 0..<3 { platform.pumpEvents(timeout: 0.02) }
check(ticks == seen, "releasing the timer stops it")
try! platform.setClipboardText("text")
check((try! platform.clipboardText()) == "text", "the clipboard round-trips")
check(platform.supports(.display), "the display extension is there")
check(platform.supports(.monitors) && platform.supports(.scenes), "separate monitor and scene extensions")
check(!platform.supports(.wifi) && !platform.supports(.bluetooth), "no radio extensions without a backend")
var frames = 0
let link = try! platform.makeDisplayLink(display: 0) { _, target in frames += 1; check(target > 0, "a frame has a target time") }
check(link.frameDuration > 0, "a display link has a frame duration")
link.start()
for _ in 0..<6 { platform.pumpEvents(timeout: 0.05) }
check(frames >= 3, "a started link calls back each frame")
link.stop()
var pixels = [UInt32](repeating: 0, count: 16)
check((try? pixels.withUnsafeBytes { try platform.present(window: window, bgra: $0.baseAddress!, width: 4, height: 4, bytesPerRow: 16) }) != nil, "a frame is presented")
check((try? pixels.withUnsafeBytes { try platform.present(window: window, bgra: $0.baseAddress!, width: 4, height: 4, bytesPerRow: 8) }) == nil, "a short row stride throws")
check((try? platform.randomBytes(count: 32))?.count == 32, "entropy is provided")
setenv("TKP_STORAGE_DIRECTORY", NSTemporaryDirectory() + "tkp-swift-\(getpid())", 1)
do {
    let storage = try platform.storage()
    check(try! storage.value(domain: "d", key: "k") == nil, "nothing stored yet")
    try storage.set([9, 8, 7], domain: "d", key: "k")
    check(try! storage.value(domain: "d", key: "k") == [9, 8, 7], "a stored value comes back")
    check(try! storage.keys(domain: "d") == ["k"], "keys are listed")
    try storage.purge(domain: "d")
    check(try! storage.value(domain: "d", key: "k") == nil, "purging removes the domain")
    do { try storage.set([1], domain: "../x", key: "k"); check(false, "a bad domain throws") } catch let error as PlatformError { check(error.status == .invalid, "a bad domain is invalid") }
} catch {
    check(false, "storage works: \(error)")
}

// Loop integration: a descriptor of the platform's own, watches, and work posted from elsewhere.
check(platform.pollDescriptor != nil, "the loop has a descriptor to poll")
do {
    var fds: [Int32] = [0, 0]
    check(pipe(&fds) == 0, "a pipe is made")
    var seen: [WatchEvents] = []
    let watch = try platform.watch(descriptor: fds[0], interests: .readable) { events in
        var byte: UInt8 = 0
        _ = read(fds[0], &byte, 1)
        seen.append(events)
    }
    var byte: UInt8 = 1
    _ = write(fds[1], &byte, 1)
    platform.pumpEvents(timeout: 1.0)
    check(seen == [.readable], "a watched descriptor reports it is readable")
    withExtendedLifetime(watch) {}
    var posted = 0
    try platform.post { posted += 1 }
    platform.pumpEvents(timeout: 0.5)
    check(posted == 1, "posted work runs in the loop")
    check(platform.nextDeadline == nil, "no deadline with nothing scheduled")
    close(fds[0]); close(fds[1])
} catch {
    check(false, "loop integration works: \(error)")
}
check(platform.nativeDisplay == nil, "a headless platform has no native display")

// Windowing: state, parents, cursors, typed clipboard data and text input.
do {
    let windowing = try platform.windowing()
    let parent = try platform.makeWindow(title: "parent", frame: CGRect(x: 0, y: 0, width: 200, height: 100))
    let popup = try platform.makeWindow(title: "popup", frame: CGRect(x: 0, y: 0, width: 50, height: 50))
    check(windowing.state(of: parent) == .normal, "a window starts normal")
    try windowing.setState(.fullscreen(display: 0), of: parent)
    check(windowing.state(of: parent) == .fullscreen(), "a window can be made fullscreen")
    do { try windowing.setState(.fullscreen(display: 9), of: parent); check(false, "a missing display throws") } catch let error as PlatformError { check(error.status == .invalid, "a missing display is invalid") }
    windowing.activate(parent)
    check(windowing.isActive(parent) && !windowing.isActive(popup), "one window is active")
    try windowing.setParent(parent, role: .popup, anchor: CGRect(x: 1, y: 1, width: 10, height: 10), of: popup)
    do { try windowing.setParent(nil, role: .popup, of: popup); check(false, "a popup without a parent throws") } catch {}
    windowing.setCursor(.pointingHand, of: parent)
    try windowing.setCursorImage(bgra: [0, 0, 0, 255], width: 1, height: 1, hotSpot: .zero, of: parent)
    try windowing.setPointerLocked(true, of: parent)
    check(try! windowing.clipboardData(type: "image/png") == nil, "an absent clipboard type is nil")
    try windowing.setClipboardData(Data([1, 2, 3]), type: "image/png")
    check(try! windowing.clipboardData(type: "image/png") == Data([1, 2, 3]), "typed clipboard data round-trips")
    check(try! windowing.clipboardTypes() == ["image/png"], "clipboard types are listed")
    windowing.setDropTypes(["text/uri-list"], of: parent)
    parent.beginTextInput(purpose: .email)
    parent.setCaret(CGRect(x: 1, y: 2, width: 1, height: 10))
    parent.setSurroundingText("hello", cursor: 5, anchor: 5)
    parent.endTextInput()
} catch {
    check(false, "windowing works: \(error)")
}
check(!platform.supports(.desktop) && !platform.supports(.secrets) && !platform.supports(.audio), "services without a backend are absent")
check(platform.supports(.windowing), "the windowing extension is there")
check(platform.supports(.log), "the log extension is there")

// Input from outside, and permissions.
do {
    var received: [PlatformEvent] = []
    let host = try CPlatform(libraryPath: path, handler: { received.append($0) })
    let window = try host.makeWindow(title: "i", frame: .zero)
    host.pumpEvents(timeout: 0)
    received.removeAll()
    var move = TKPEvent()
    move.type = .pointer
    move.u.pointer.phase = .move
    move.u.pointer.kind = .pen
    move.u.pointer.buttons = .primary
    for x in 1...3 { move.u.pointer.location = TKPPoint(x: Double(x), y: 0); try host.inject(move, in: window) }
    host.pumpEvents(timeout: 0)
    if case .pointer(_, let phase, let location, _, let kind, let buttons, _, _)? = received.first, received.count == 1 {
        check(phase == .move && location.x == 3 && kind == .pen && buttons == .primary, "pointer moves coalesce and carry kind and buttons")
    } else {
        check(false, "one coalesced pointer event arrives, got \(received)")
    }
    let permissions = try host.permissions()
    check(permissions.status(of: .notifications) == .allowed && permissions.status(of: .camera) == .unsupported, "permission statuses are reported")
    var answers: [(Permission, PermissionStatus)] = []
    try permissions.request(.camera) { answers.append(($0, $1)) }
    host.pumpEvents(timeout: 0.1)
    check(answers.count == 1 && answers[0].0 == .camera && answers[0].1 == .unsupported, "a permission request is answered in the loop")
} catch {
    check(false, "input and permissions work: \(error)")
}

// Bluetooth objects over a table that has a radio: a platform whose extension lookup adds a scripted one.
final class RadioWatcher: BluetoothCentralDelegate, BluetoothPeripheralDelegate {
    var log: [String] = []
    var found: BluetoothPeripheral?
    func centralDidUpdateState(_ central: BluetoothCentral) { log.append("state \(central.state)") }
    func central(_ central: BluetoothCentral, didDiscover peripheral: BluetoothPeripheral, advertisement: BluetoothAdvertisement, rssi: Int) {
        found = peripheral
        log.append("found \(advertisement.localName ?? "-") \(advertisement.serviceUUIDs.map(\.rawValue)) \(rssi) tx \(advertisement.txPowerLevel ?? 0)")
    }
    func central(_ central: BluetoothCentral, didConnect peripheral: BluetoothPeripheral) { log.append("connected") }
    func central(_ central: BluetoothCentral, didFailToConnect peripheral: BluetoothPeripheral, error: PlatformError) { log.append("failed \(error.status.rawValue)") }
    func central(_ central: BluetoothCentral, didDisconnect peripheral: BluetoothPeripheral, error: PlatformError?) { log.append("disconnected \(error == nil)") }
    func peripheral(_ peripheral: BluetoothPeripheral, didDiscoverServices error: PlatformError?) { log.append("services \(peripheral.services.map(\.uuid.rawValue))") }
    func peripheral(_ peripheral: BluetoothPeripheral, didDiscoverCharacteristicsFor service: BluetoothService, error: PlatformError?) {
        log.append("characteristics \(service.characteristics.map { "\($0.uuid.rawValue):\($0.properties.contains(.notify))" })")
    }
    func peripheral(_ peripheral: BluetoothPeripheral, didUpdateValueFor characteristic: BluetoothCharacteristic, error: PlatformError?) { log.append("value \(characteristic.value ?? [])") }
    func peripheral(_ peripheral: BluetoothPeripheral, didWriteValueFor characteristic: BluetoothCharacteristic, error: PlatformError?) { log.append("wrote") }
}

nonisolated(unsafe) var radioHandler = TKPBluetoothHandler()
nonisolated(unsafe) var radioFailConnect = false
nonisolated(unsafe) var radioInterface = TKPBluetoothInterface()
nonisolated(unsafe) var baseLookup: (@convention(c) (UnsafePointer<CChar>?, UInt32) -> UnsafeRawPointer?)?

func makeRadio() -> TKPBluetoothInterface {
    var radio = TKPBluetoothInterface()
    radio.size = UInt32(MemoryLayout<TKPBluetoothInterface>.size)
    radio.version = 1
    radio.setHandler = { handler in radioHandler = handler?.pointee ?? TKPBluetoothHandler() }
    radio.state = { .poweredOn }
    radio.startScan = { _, _, _ in
        // Name "Dev", services 180D, tx power -4, from a device at -60 dBm.
        let advertisement: [UInt8] = [4, 0x09, 0x44, 0x65, 0x76, 3, 0x03, 0x0D, 0x18, 2, 0x0A, 0xFC]
        radioHandler.deviceDiscovered?(radioHandler.context, "AA:BB", "Dev", -60, advertisement, advertisement.count)
        return .success
    }
    radio.connect = { request, device in
        radioHandler.connected?(radioHandler.context, request, device, radioFailConnect ? .unavailable : .success)
        return .success
    }
    radio.discoverServices = { request, device in
        var service: UnsafePointer<CChar>? = UnsafePointer(strdup("180D"))
        radioHandler.servicesDiscovered?(radioHandler.context, request, device, &service, 1, .success)
        free(UnsafeMutablePointer(mutating: service))
        return .success
    }
    radio.discoverCharacteristics = { request, device, service in
        var uuid: UnsafePointer<CChar>? = UnsafePointer(strdup("2A37"))
        var properties: UInt8 = TKPGATTProperties([.read, .notify]).rawValue
        radioHandler.characteristicsDiscovered?(radioHandler.context, request, device, service, &uuid, &properties, 1, .success)
        free(UnsafeMutablePointer(mutating: uuid))
        return .success
    }
    radio.read = { request, device, characteristic in
        let value: [UInt8] = [1, 2, 3]
        radioHandler.valueUpdated?(radioHandler.context, request, device, characteristic, value, value.count, .success)
        return .success
    }
    radio.write = { request, device, characteristic, _, _, withResponse in
        if withResponse { radioHandler.writeFinished?(radioHandler.context, request, device, characteristic, .success) }
        return .success
    }
    radio.setNotifications = { device, characteristic, enabled in
        if enabled {
            let value: [UInt8] = [9]
            radioHandler.valueUpdated?(radioHandler.context, 0, device, characteristic, value, value.count, .success)
        }
        return .success
    }
    radio.disconnect = { device in radioHandler.disconnected?(radioHandler.context, device, .success) }
    radio.maximumWriteLength = { _ in 20 }
    radio.stopScan = {}
    return radio
}

do {
    guard let library = dlopen(path, RTLD_NOW | RTLD_LOCAL), let symbol = dlsym(library, "TKPGetInterface") else { fatalError("no library") }
    let base = unsafeBitCast(symbol, to: TKPGetInterfaceFunction.self)(UInt32(kTKPVersion))!
    baseLookup = base.pointee.extension
    radioInterface = makeRadio()
    let table = UnsafeMutablePointer<TKPInterface>.allocate(capacity: 1)
    table.initialize(to: base.pointee)
    table.pointee.extension = { name, version in
        if let name, String(cString: name) == kTKPBluetoothExtension { return withUnsafePointer(to: &radioInterface) { UnsafeRawPointer($0) } }
        return baseLookup?(name, version)
    }
    let withRadio = try CPlatform(table: table, handler: { _ in })
    check(withRadio.supports(.bluetooth), "the scripted radio is found")
    let watcher = RadioWatcher()
    let central = try BluetoothCentral(platform: withRadio, delegate: watcher)
    check(central.state == .poweredOn, "the radio is on")
    try central.scan(services: [.bit16(0x180D)])
    guard let device = watcher.found else { fatalError("no device") }
    check(watcher.log == ["found Dev [\"180D\"] -60 tx -4"], "an advertisement is read into its parts: \(watcher.log)")
    device.delegate = watcher
    watcher.log.removeAll()
    try central.connect(device)
    try device.discoverServices()
    try device.discoverCharacteristics(for: device.services[0])
    let characteristic = device.services[0].characteristics[0]
    try device.readValue(for: characteristic)
    try device.writeValue([5], for: characteristic, withResponse: true)
    try device.writeValue([5], for: characteristic, withResponse: false)
    try device.setNotifyValue(true, for: characteristic)
    check(watcher.log == ["connected", "services [\"180D\"]", "characteristics [\"2A37:true\"]", "value [1, 2, 3]", "wrote", "value [9]"], "a session runs through the delegates: \(watcher.log)")
    check(device.isConnected && characteristic.isNotifying && device.maximumWriteLength == 20 && characteristic.properties == [.read, .notify], "peripheral state is kept")
    central.cancelConnection(device)
    check(!device.isConnected && watcher.log.last == "disconnected true", "a disconnect is reported")
    radioFailConnect = true
    watcher.log.removeAll()
    try central.connect(device)
    check(watcher.log == ["failed 4"], "a failed connect reaches the delegate")
    let wide = BluetoothAdvertisement(rawData: [3, 0x03, 0x0D, 0x18, 5, 0x05, 0x34, 0x12, 0x00, 0x00, 17, 0x07] + Array((0..<16).map { UInt8($0) }))
    check(wide.serviceUUIDs == [.bit16(0x180D), .bit32(0x1234), BluetoothUUID(rawValue: "0F0E0D0C-0B0A-0908-0706-050403020100")!], "16, 32 and 128-bit service UUIDs are typed: \(wide.serviceUUIDs.map(\.rawValue))")
    check(BluetoothUUID(normalizing: "0000180D-0000-1000-8000-00805F9B34FB") == .bit16(0x180D), "a long form of a 16-bit UUID is the same UUID")
    check(BluetoothAdvertisement(rawData: [9, 0x09, 0x41]).localName == nil, "a truncated advertisement record is ignored")
    check((try? BluetoothCentral(platform: platform)) == nil, "no radio throws")
} catch {
    check(false, "bluetooth objects work: \(error)")
}

// Classic Bluetooth over a scripted table, added to the scripted radio.
nonisolated(unsafe) var classicHandler = TKPBluetoothClassicHandler()
nonisolated(unsafe) var classicInterface = TKPBluetoothClassicInterface()
nonisolated(unsafe) var classicReplies: [String] = []
nonisolated(unsafe) var classicPipe: [Int32] = [-1, -1]

final class ClassicWatcher: BluetoothClassicDelegate {
    var log: [String] = []
    var answer = ClassicPairingReply.refuse
    func classic(_ classic: BluetoothClassic, didFind device: ClassicDevice) {
        log.append("found \(device.address) \(device.name ?? "-") \(device.rssi ?? 0) \(device.services.map(\.rawValue)) \(device.isPaired)")
    }
    func classic(_ classic: BluetoothClassic, didFinishInquiry error: PlatformError?) { log.append("inquiry \(error == nil)") }
    func classic(_ classic: BluetoothClassic, device: String, asks request: ClassicPairingRequest, pairing: UInt64) {
        log.append("asks \(request)")
        try? classic.reply(to: pairing, answer)
    }
}
/// The least a delegate can be.
final class QuietWatcher: BluetoothClassicDelegate {}

func makeClassic() -> TKPBluetoothClassicInterface {
    var classic = TKPBluetoothClassicInterface()
    classic.size = UInt32(MemoryLayout<TKPBluetoothClassicInterface>.size)
    classic.setHandler = { classicHandler = $0?.pointee ?? TKPBluetoothClassicHandler() }
    classic.controller = { visit, context in
        "00:11:22:33:44:55".withCString { address in
            "Desk".withCString { name in
                var controller = TKPBluetoothController(size: UInt32(MemoryLayout<TKPBluetoothController>.size), address: address, name: name, deviceClass: 0x1C010C, powered: true, discoverable: false)
                visit!(context, &controller)
            }
        }
        return .success
    }
    classic.startInquiry = {
        "AA:BB:CC:DD:EE:FF".withCString { address in
            "1101".withCString { service in
                var services: UnsafePointer<CChar>? = service
                withUnsafePointer(to: &services) { services in
                    var device = TKPBluetoothDevice()
                    device.size = UInt32(MemoryLayout<TKPBluetoothDevice>.size)
                    (device.address, device.rssi, device.rssiKnown, device.services, device.serviceCount) = (address, -50, true, services, 1)
                    classicHandler.deviceFound?(classicHandler.context, &device)
                }
            }
        }
        classicHandler.inquiryFinished?(classicHandler.context, .success)
        return .success
    }
    classic.pair = { request, device in
        classicHandler.pairingRequested?(classicHandler.context, 7, device, .confirm, 123456, nil)
        classicHandler.paired?(classicHandler.context, request, device, classicReplies.last == "7 true - 0" ? .success : .unavailable)
        return .success
    }
    classic.replyPairing = { pairing, accepted, pin, passkey in
        classicReplies.append("\(pairing) \(accepted) \(pin.map { String(cString: $0) } ?? "-") \(passkey)")
        return .success
    }
    classic.findRecords = { request, device, _ in
        let bytes: [UInt8] = [0x35, 0x00]
        bytes.withUnsafeBufferPointer { bytes in
            var record = TKPBluetoothServiceRecord(bytes: bytes.baseAddress, length: bytes.count)
            classicHandler.recordsFound?(classicHandler.context, request, device, &record, 1, .success)
        }
        return .success
    }
    classic.openChannel = { request, device, kind, number, service, _ in
        var channel = TKPBluetoothChannel()
        channel.size = UInt32(MemoryLayout<TKPBluetoothChannel>.size)
        (channel.request, channel.device, channel.protocol, channel.number) = (request, device, kind, service == nil ? number : 3)
        (channel.incomingMTU, channel.outgoingMTU, channel.fd, channel.status) = (672, 512, classicPipe[0], .success)
        classicHandler.channelOpened?(classicHandler.context, &channel)
        return .success
    }
    return classic
}

do {
    guard let library = dlopen(path, RTLD_NOW | RTLD_LOCAL), let symbol = dlsym(library, "TKPGetInterface") else { fatalError("no library") }
    let base = unsafeBitCast(symbol, to: TKPGetInterfaceFunction.self)(UInt32(kTKPVersion))!
    let table = UnsafeMutablePointer<TKPInterface>.allocate(capacity: 1)
    table.initialize(to: base.pointee)
    table.pointee.extension = { _, _ in withUnsafePointer(to: &radioInterface) { UnsafeRawPointer($0) } }
    let withRadio = try CPlatform(table: table, handler: { _ in })
    check((try? BluetoothClassic(platform: withRadio)) == nil, "a radio with Low Energy only has no classic Bluetooth")
    classicInterface = makeClassic()
    radioInterface.classic = withUnsafePointer(to: &classicInterface) { UnsafePointer($0) }
    radioInterface.size = UInt32(MemoryLayout<TKPBluetoothInterface>.offset(of: \TKPBluetoothInterface.classic)!)
    check((try? BluetoothClassic(platform: withRadio)) == nil, "a table from before the member isn't read past its end")
    radioInterface.size = UInt32(MemoryLayout<TKPBluetoothInterface>.size)

    let watcher = ClassicWatcher(), device = "AA:BB:CC:DD:EE:FF"
    var classic: BluetoothClassic? = try BluetoothClassic(platform: withRadio, delegate: watcher)
    let controller = classic!.controller
    check(controller?.address == "00:11:22:33:44:55" && controller?.name == "Desk" && controller?.deviceClass == 0x1C010C && controller?.isPowered == true && controller?.isDiscoverable == false, "the controller is read")
    check(classic!.devices.isEmpty, "a missing member has no devices")
    var unsupported = false
    do { try classic!.setPowered(false) } catch { unsupported = error.status == .unsupported }
    check(unsupported, "a missing member is unsupported")
    try classic!.startInquiry()
    check(watcher.log == ["found AA:BB:CC:DD:EE:FF - -50 [\"1101\"] false", "inquiry true"], "an inquiry reaches the delegate: \(watcher.log)")
    watcher.log = []
    var results: [String] = []
    let paired: BluetoothClassic.Completion<Void> = { if case .success = $0 { results.append("paired") } else { results.append("refused") } }
    try classic!.pair(device, completion: paired)
    watcher.answer = .accept
    try classic!.pair(device, completion: paired)
    let quiet = QuietWatcher()
    classic!.delegate = quiet
    try classic!.pair(device, completion: paired)
    classic!.delegate = nil
    try classic!.pair(device, completion: paired)
    check(watcher.log == ["asks confirm(123456)", "asks confirm(123456)"] && results == ["refused", "paired", "refused", "refused"], "a pairing is refused unless the delegate accepts it: \(results)")
    var records: [[UInt8]] = []
    try classic!.findRecords(on: device) { records = (try? $0.get()) ?? [] }
    check(records == [[0x35, 0x00]], "records come as their bytes")
    check(pipe(&classicPipe) == 0, "a pipe opens")
    var opened: ClassicChannel?
    try classic!.open(service: .bit16(0x1101), on: device) { opened = try? $0.get() }
    check(opened?.endpoint == .rfcomm(3) && opened?.descriptor == classicPipe[0] && opened?.incomingMTU == 672 && opened?.outgoingMTU == 512, "a channel opens by its service")
    // One that nobody asked for, with no delegate, is closed.
    var stray = TKPBluetoothChannel()
    (stray.protocol, stray.number, stray.fd, stray.status) = (.RFCOMM, 3, classicPipe[0], .success)
    device.withCString { stray.device = $0; classicHandler.channelOpened?(classicHandler.context, &stray) }
    check(fcntl(classicPipe[0], F_GETFD) == -1, "a channel nobody takes is closed")
    _ = close(classicPipe[1])
    classic = nil
    check(classicHandler.channelOpened == nil, "the handler goes with the object")
} catch {
    check(false, "classic Bluetooth works: \(error)")
}

// The dock tile, over a desktop table that records what it is given.
var dockLog: [String] = []
var dockHandler = TKPDesktopHandler()
func dockItems(_ items: UnsafePointer<TKPMenuItem>?, _ count: Int) -> String {
    (0..<count).map { index -> String in
        let item = items![index]
        if item.separator { return "-" }
        let title = String(cString: item.title!) + (item.checked ? "*" : "") + (item.enabled ? "" : "~") + ":\(item.tag)"
        return item.childCount == 0 ? title : title + "[" + dockItems(item.children, item.childCount) + "]"
    }.joined(separator: ",")
}
var dockDesktop = TKPDesktopInterface()
dockDesktop.size = UInt32(MemoryLayout<TKPDesktopInterface>.size)
dockDesktop.version = UInt32(kTKPDesktopVersion)
dockDesktop.start = { handler in dockHandler = handler!.pointee; dockLog.append("start \(handler!.pointee.size)"); return .success }
dockDesktop.stop = { dockLog.append("stop") }
dockDesktop.setBadge = { label in dockLog.append("badge \(label.map { String(cString: $0) } ?? "nil")"); return label.map { String(cString: $0) } == "!" ? .unsupported : .success }
dockDesktop.requestAttention = { kind, token in token!.pointee = kind == .critical ? 7 : 8; dockLog.append("attention \(kind.rawValue)"); return .success }
dockDesktop.cancelAttention = { token in dockLog.append("cancel \(token)") }
dockDesktop.setMenu = { menu, items, count in dockLog.append("menu \(menu == kTKPMenuDock) " + dockItems(items, count)); return .success }
do {
    do { _ = try platform.dockTile { _ in }; check(false, "a platform without a dock tile throws") } catch let error as PlatformError { check(error.status == .unsupported, "no dock tile is unsupported") }
    var bare = dockDesktop
    bare.setBadge = nil
    bare.requestAttention = nil
    check(withUnsafePointer(to: &bare) { (try? PlatformDockTile(table: $0, events: { _ in })) == nil }, "a desktop table without dock tile members has no dock tile")
    var tileEvents: [DockTileEvent] = []
    try withUnsafePointer(to: &dockDesktop) { table in
        var tile: PlatformDockTile? = try PlatformDockTile(table: table, events: { tileEvents.append($0) })
        check(dockLog == ["start \(MemoryLayout<TKPDesktopHandler>.size)"], "the tile starts the table with a full handler: \(dockLog)")
        try tile!.setBadge("3")
        try tile!.setBadge(nil)
        do { try tile!.setBadge("!"); check(false, "an unsupported badge throws") } catch let error as PlatformError { check(error.status == .unsupported, "a count-only platform refuses a text badge") }
        let critical = try tile!.requestAttention(.critical), informational = try tile!.requestAttention(.informational)
        check(critical == 7 && informational == 8, "attention requests return their tokens")
        tile!.cancelAttention(7)
        try tile!.setMenu([PlatformMenuItem(tag: 1, title: "New Window"), .separator,
                           PlatformMenuItem(tag: 2, title: "Speed", children: [PlatformMenuItem(tag: 3, title: "Fast", checked: true),
                                                                                PlatformMenuItem(tag: 4, title: "Slow", enabled: false)])])
        try tile!.setMenu([])
        check(dockLog.dropFirst() == ["badge 3", "badge nil", "badge !", "attention 1", "attention 0", "cancel 7",
                                      "menu true New Window:1,-,Speed:2[Fast*:3,Slow~:4]", "menu true "], "calls reach the table: \(dockLog)")
        do { try tile!.setPicture(bgra: [0, 0, 0, 255], width: 1, height: 1); check(false, "a missing picture member throws") } catch let error as PlatformError { check(error.status == .unsupported, "a null member is unsupported") }
        dockHandler.menuItemChosen?(dockHandler.context, kTKPMenuDock, 3)
        dockHandler.menuItemChosen?(dockHandler.context, 1, 9)
        dockHandler.dockMenuWillOpen?(dockHandler.context)
        dockHandler.reopenRequested?(dockHandler.context)
        check(tileEvents == [.menuItemChosen(tag: 3), .menuWillOpen, .reopenRequested], "the handler reports the tile's events only: \(tileEvents)")
        tile = nil
        check(dockLog.last == "stop", "releasing the tile stops the table")
    }
    final class Headless: Platform {
        var name: String { "headless" }
        var monotonicTime: Double { 0 }
        func pumpEvents(timeout: Double) -> Int { 0 }
        func wake() {}
        func schedule(after interval: Double, repeats: Bool, _ body: @escaping () -> Void) throws(PlatformError) -> AnyObject { throw PlatformError(.unsupported) }
        func clipboardText() throws(PlatformError) -> String? { nil }
        func setClipboardText(_ text: String) throws(PlatformError) {}
    }
    let double: any Platform = Headless()
    do { _ = try double.dockTile { _ in }; check(false, "a double without a dock tile throws") } catch let error as PlatformError { check(error.status == .unsupported, "a double has no dock tile unless it provides one") }
} catch {
    check(false, "the dock tile works: \(error)")
}

// The overlay on the C types.
let rect = CGRect(x: 1.5, y: 2.5, width: 30, height: 40)
check(TKPRect(rect).cgRect == rect, "rectangles round-trip")
check(TKPPoint(CGPoint(x: 3, y: 4)).cgPoint == CGPoint(x: 3, y: 4) && TKPSize(CGSize(width: 5, height: 6)).cgSize == CGSize(width: 5, height: 6), "points and sizes round-trip")
let modifiers: KeyModifiers = [.shift, .command]
check(modifiers.contains(.shift) && !modifiers.contains(.control) && modifiers.rawValue == 0b1001, "modifier flags keep the C bit values")
check(PlatformError(.invalid) == PlatformError(.invalid) && PlatformError(.noMemory).description == "out of memory", "errors describe themselves")
check(TKPStatus.success.rawValue == 0 && TKPEventType.windowResized.rawValue == 2 && TKPPixelFormat.rgba8.rawValue == 1, "enum values are the C ones")
check(TKPModifierFlags.alt.rawValue == 4 && TKPGATTProperties.notify.rawValue == 16 && TKPStreamEvents.writable.rawValue == 2, "option sets import with the C bits")
check(kTKPDisplayExtension == "org.tunki.display" && kTKPVersion == 1, "string and number constants import")
do { _ = try platform.makeWindow(title: "ok", frame: .zero) } catch { check(false, "a window can be made: \(error)") }
exit(failures == 0 ? { print("ok"); return 0 }() : 1)
