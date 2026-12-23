// GATT by attribute instances and LE channels, through the tables that
// programs use, with a scripted transport.
#if DBus
import CTKP
import Dispatch
import Foundation
@testable import TKPLinuxDBus

private let queue = DispatchQueue(label: "events")
nonisolated(unsafe) private var posted: [() -> Void] = []
private func pump(until condition: () -> Bool = { false }, for limit: Double = 2) -> Bool {
    let end = Date().addingTimeInterval(limit)
    while true {
        let actions = queue.sync { defer { posted.removeAll() }; return posted }
        for action in actions { action() }
        if condition() { return true }
        if Date() > end { return false }
        usleep(2000)
    }
}

private actor Script: GATTTransport {
    var services: [RemoteService] = []
    var reads: [(String, Int)] = [], writes: [String] = [], sent: [String] = [], published: [UInt64] = [], cleared = 0, listening: Set<UInt16> = []
    var held: CheckedContinuation<Void, Never>?
    var holds = false
    func set(_ services: [RemoteService]) { self.services = services }
    func hold(_ holds: Bool) { self.holds = holds; if !holds { held?.resume(); held = nil } }

    func database(of device: String) async throws -> [RemoteService] {
        guard device == "device" else { throw ServiceError.unavailable }
        return services
    }
    func readAttribute(_ key: String, of device: String, offset: Int) async throws -> [UInt8] {
        reads.append((key, offset))
        if key == "b" { throw GATTFailure(code: 0x05) }
        return [1, 2, 3]
    }
    func writeAttribute(_ key: String, of device: String, offset: Int, _ value: [UInt8], response: Bool) async throws {
        // The first of several takes the longest.
        if value == [0] { try await Task.sleep(for: .milliseconds(30)) }
        writes.append("\(key) \(offset) \(value) \(response)")
    }
    func setNotifications(_ key: String, of device: String, _ enabled: Bool) async throws {}
    func signalStrength(of device: String) async throws -> Int32? { device == "device" ? -50 : nil }
    func publish(_ service: LocalService) async throws {
        if service.uuid.hasPrefix("0000dead") { throw ServiceError.unavailable }
        published.append(service.identifier)
    }
    func unpublish(service: UInt64) async throws { published.removeAll { $0 == service } }
    func unpublishInstances() async { published.removeAll(); cleared += 1 }
    func send(_ value: [UInt8], of characteristic: UInt64, to central: String, indicate: Bool) async throws {
        if holds { await withCheckedContinuation { held = $0 } }
        sent.append("\(central) \(characteristic) \(value) \(indicate)")
    }
    func listen(encrypted: Bool) async throws -> UInt16 { listening.insert(0x80); return 0x80 }
    func stopListening(_ psm: UInt16) async throws { guard listening.remove(psm) != nil else { throw ServiceError.invalid } }
    func openChannel(to device: String, _ psm: UInt16) async throws -> Int32 { if psm == 0x81 { throw ServiceError.unavailable }; return dup(0) }
}

nonisolated(unsafe) private var log: [String] = []
nonisolated(unsafe) private var found: [TKPGATTAttributeInstance] = []
nonisolated(unsafe) private var transaction = ""
private func bytes(_ value: UnsafePointer<UInt8>?, _ count: Int) -> [UInt8] { Array(UnsafeBufferPointer(start: value, count: count)) }
private func described(_ result: TKPGATTResult) -> String { "\(result.status.rawValue)" + (result.domain.map { " \(String(cString: $0)) \(result.code)" } ?? "") }
private func expect(_ what: String, _ line: UInt = #line) {
    let came = pump(until: { log.contains(what) })
    check(came, "line \(line): \(what), after \(log)")
    log.removeAll()
}
private func never(_ line: UInt = #line) { _ = pump(for: 0.05); check(log.isEmpty, "line \(line): nothing, not \(log)"); log.removeAll() }

func testGATT() {
    var core = TKPInterface()
    core.postCallback = { callback, context in
        nonisolated(unsafe) let context = context
        queue.sync { posted.append { callback?(context) } }
        return .success
    }
    let pointer = UnsafeMutablePointer<TKPInterface>.allocate(capacity: 1)
    pointer.initialize(to: core)
    let script = Script()
    let provider = GATTProvider(loop: PALLoop(pointer), transport: { script })
    installGATT(provider)
    testClient(script, provider.callbacks, provider)
    testServer(script, provider.callbacks, provider)
    testChannels(script, provider.callbacks)
    testStream()
    testLongWrites()
    for task in provider.shutdown() { _ = bounded { await task.value } }

    // A transport of the old kind.
    let other = GATTProvider(loop: PALLoop(pointer), transport: { 0 })
    installGATT(other)
    var handler = clientHandler()
    gattClientTable.pointee.setHandler(&handler)
    check(gattClientTable.pointee.discoverServices(1, "device", true) == .success, "it is asked")
    expect("found 1 0 1 [] 1")
}

private func clientHandler() -> TKPGATTClientHandler {
    var handler = TKPGATTClientHandler()
    handler.size = UInt32(MemoryLayout<TKPGATTClientHandler>.size)
    handler.discovered = { _, request, _, parent, kind, list, count, result in
        found = Array(UnsafeBufferPointer(start: list, count: count))
        let uuids = found.map { String(cString: $0.uuid!).prefix(8).suffix(4) }
        log.append("found \(request) \(parent == 0 ? 0 : 1) \(kind.rawValue) [\(uuids.joined(separator: " "))] \(described(result))")
    }
    handler.valueUpdated = { _, request, _, _, value, count, result in log.append("value \(request) \(bytes(value, count)) \(described(result))") }
    handler.writeFinished = { _, request, _, _, result in log.append("wrote \(request) \(described(result))") }
    handler.notificationsChanged = { _, request, _, _, enabled, result in log.append("notifying \(request) \(enabled) \(described(result))") }
    handler.databaseInvalidated = { _, _ in log.append("invalidated") }
    handler.rssiRead = { _, request, _, value, result in log.append("rssi \(request) \(value) \(described(result))") }
    return handler
}

private func testClient(_ script: Script, _ callbacks: GATTCallbacks, _ provider: GATTProvider) {
    // Two services and two characteristics of one kind each.
    func uuid(_ short: String) -> String { canonicalUUID(short) }
    let database = [
        RemoteService(key: "s", uuid: uuid("180d"), primary: true, included: ["u", "gone"], characteristics: [
            RemoteCharacteristic(key: "a", uuid: uuid("2a37"), properties: 0x12, descriptors: [RemoteDescriptor(key: "d", uuid: uuid("2901")), RemoteDescriptor(key: "e", uuid: uuid("2902"))]),
            RemoteCharacteristic(key: "b", uuid: uuid("2a37"), properties: 0x0E, descriptors: [])]),
        RemoteService(key: "t", uuid: uuid("180d"), primary: true, included: [], characteristics: []),
        RemoteService(key: "u", uuid: uuid("180f"), primary: false, included: [], characteristics: [])]
    _ = bounded { await script.set(database) }
    let table = gattClientTable.pointee
    check(table.discoverServices(1, "device", true) == .invalid, "nothing is told without a handler")
    var handler = clientHandler()
    table.setHandler(&handler)
    check(table.discoverServices(1, "device", true) == .success, "services are asked for")
    expect("found 1 0 1 [180d 180d] 0")
    let services = found.map(\.identifier)
    check(Set(services).count == 2, "services of one kind are told apart")
    check(table.discoverServices(1, "device", false) == .success, "secondary services are asked for")
    expect("found 1 0 1 [180f] 0")
    check(table.discoverIncludedServices(2, "device", services[0]) == .success, "included services are asked for")
    expect("found 2 1 1 [180f] 0")
    check(table.discoverCharacteristics(3, "device", services[0]) == .success, "characteristics are asked for")
    expect("found 3 1 2 [2a37 2a37] 0")
    let (first, second) = (found[0], found[1])
    check(first.identifier != second.identifier && first.properties.rawValue == 0x12 && second.properties.rawValue == 0x0E, "they are told apart")
    check(table.discoverDescriptors(4, "device", first.identifier) == .success, "descriptors are asked for")
    expect("found 4 1 3 [2901 2902] 0")
    let descriptor = found[0].identifier
    check(table.discoverCharacteristics(3, "device", services[0]) == .success, "characteristics are asked for again")
    expect("found 3 1 2 [2a37 2a37] 0")
    check(found[0].identifier == first.identifier, "they keep their identifiers")

    check(table.discoverCharacteristics(5, "device", first.identifier) == .stale && table.discoverDescriptors(5, "device", services[0]) == .stale, "a parent of another kind isn't one")
    check(table.read(5, "device", services[0], 0) == .stale && table.read(5, "other", first.identifier, 0) == .stale && table.read(5, "device", 0, 0) == .stale, "nor is a service a value")
    check(table.read(5, "device", first.identifier, 513) == .invalid, "values end")
    check(table.read(5, "device", first.identifier, 4) == .success, "a value is read")
    expect("value 5 [1, 2, 3] 0")
    check(bounded { await script.reads.map { "\($0) \($1)" } } == ["a 4"], "from where it was asked")
    check(table.read(6, "device", second.identifier, 0) == .success, "another is read")
    expect("value 6 [] 4 att 5")

    for value in 0..<4 { var value = UInt8(value); check(table.write(0, "device", second.identifier, 0, &value, 1, false) == .success, "a value is written") }
    check(pump(until: { log == Array(repeating: "wrote 0 0", count: 4) }), "all are written")
    log.removeAll()
    check(bounded { await script.writes } == (0..<4).map { "b 0 [\($0)] false" }, "in their order")
    let long = [UInt8](repeating: 1, count: 512)
    check(table.write(7, "device", second.identifier, 0, long, 512, true) == .success, "a long value")
    expect("wrote 7 0")
    check(table.write(7, "device", second.identifier, 1, long, 512, true) == .invalid && table.write(7, "device", second.identifier, 1, long, 1, false) == .invalid, "one that is too long, or an offset without a response")
    check(table.write(7, "device", descriptor, 0, long, 1, false) == .invalid && table.write(7, "device", second.identifier, 0, nil, 1, true) == .invalid, "a descriptor needs a response")

    check(table.setNotifications(8, "device", second.identifier, true) == .unsupported && table.setNotifications(8, "device", descriptor, true) == .stale, "what doesn't notify")
    check(table.setNotifications(8, "device", first.identifier, true) == .success, "what does")
    expect("notifying 8 true 0")
    callbacks.event(.value("device", "a", [9]))
    expect("value 0 [9] 0")
    callbacks.event(.value("device", "unknown", [9])); callbacks.event(.value("other", "a", [9]))
    never()
    check(table.readRSSI(9, "device") == .success && table.readRSSI(10, "other") == .success, "signal strength")
    check(pump(until: { log.count == 2 }) && Set(log) == ["rssi 9 -50 0", "rssi 10 127 0"], "a reading, or none")
    log.removeAll()

    callbacks.event(.invalidated("device"))
    expect("invalidated")
    callbacks.event(.invalidated("device"))
    never()
    check(table.read(5, "device", first.identifier, 0) == .stale, "old identifiers are over")
    check(table.discoverServices(11, "device", true) == .success, "a new search")
    expect("found 11 0 1 [180d 180d] 0")
    check(Set(found.map(\.identifier)).isDisjoint(with: services), "brings new ones")
    provider.disconnected("device")
    check(table.discoverCharacteristics(5, "device", found[0].identifier) == .stale, "as does a new connection")
    never()

    // An older program's handler, which ends early.
    handler.size = UInt32(MemoryLayout<TKPGATTClientHandler>.offset(of: \TKPGATTClientHandler.rssiRead)!)
    table.setHandler(&handler)
    check(table.readRSSI(12, "device") == .success, "it is asked")
    never()
    table.setHandler(nil)
}

private func testServer(_ script: Script, _ callbacks: GATTCallbacks, _ provider: GATTProvider) {
    let table = gattServerTable.pointee
    var handler = TKPGATTServerHandler()
    handler.size = UInt32(MemoryLayout<TKPGATTServerHandler>.size)
    handler.published = { _, request, service, result in log.append("published \(request) \(service) \(described(result))") }
    handler.unpublished = { _, request, service, result in log.append("unpublished \(request) \(service) \(described(result))") }
    handler.read = { _, name, central, attribute, offset, limit in
        transaction = String(cString: name!)
        log.append("read \(String(cString: central!)) \(attribute) \(offset) \(limit)")
    }
    handler.write = { _, name, central, writes, count, prepared in
        transaction = String(cString: name!)
        let list = UnsafeBufferPointer(start: writes, count: count).map { "\($0.attribute) \(bytes($0.value, $0.length))" }
        log.append("write \(String(cString: central!)) \(list) \(prepared)")
    }
    handler.subscriptionChanged = { _, central, characteristic, bits in log.append("wants \(String(cString: central!)) \(characteristic) \(bits)") }
    handler.centralDisconnected = { _, central in log.append("left \(String(cString: central!))") }
    handler.notificationFinished = { _, request, _, _, result in log.append("sent \(request) \(described(result))") }
    handler.notificationCapacityChanged = { _ in log.append("room") }

    func publish(_ request: UInt64, _ service: UInt64, _ first: UInt64, uuid: String = "180d", included: [UInt64] = [], descriptor: String = "2901") -> TKPStatus {
        uuid.withCString { uuid in descriptor.withCString { descriptorUUID in [7 as UInt8, 8].withUnsafeBufferPointer { fixed in included.withUnsafeBufferPointer { included in
            var descriptor = TKPGATTLocalAttribute(identifier: first + 1, uuid: descriptorUUID, permissions: .read, value: fixed.baseAddress, length: 2)
            return withUnsafePointer(to: &descriptor) { descriptor in
                var characteristic = TKPGATTLocalCharacteristic(attribute: .init(identifier: first, uuid: uuid, permissions: [.read, .write], value: fixed.baseAddress, length: 0),
                                                                properties: .init(rawValue: 0x3A), descriptors: descriptor, descriptorCount: 1)
                return withUnsafePointer(to: &characteristic) { characteristic in
                    var service = TKPGATTLocalService(identifier: service, uuid: uuid, primary: true, characteristics: characteristic, characteristicCount: 1,
                                                      includedServices: included.baseAddress, includedServiceCount: included.count)
                    return table.publish(request, &service)
                }
            }
        } } } }
    }
    check(publish(1, 10, 11) == .unavailable, "nobody would answer")
    table.setHandler(&handler)
    check(publish(1, 10, 11) == .success, "a service")
    check(publish(1, 10, 21) == .invalid && publish(1, 20, 11) == .invalid && publish(1, 0, 21) == .invalid && publish(1, 20, 20) == .invalid, "identifiers are used once")
    expect("published 1 10 0")
    check(publish(1, 20, 21, uuid: "heart") == .invalid && publish(1, 20, 21, included: [99]) == .invalid && publish(1, 20, 21, descriptor: "2902") == .invalid, "what can't be published")
    check(publish(2, 20, 21, uuid: "dead") == .success, "one that fails")
    expect("published 2 20 4")
    check(publish(3, 20, 21, included: [10]) == .success, "leaves its identifiers free")
    expect("published 3 20 0")

    nonisolated(unsafe) var answer: GATTAnswer?
    func ask(_ attribute: UInt64, _ offset: Int) { answer = nil; Task.detached { let got = await callbacks.read("central", attribute, offset, 22); queue.sync { posted.append { answer = got } } } }
    func answered(_ what: GATTAnswer, _ line: UInt = #line) { check(pump(until: { answer != nil }) && answer == what, "line \(line): \(what), not \(answer as Any)") }
    ask(11, 2)
    expect("read central 11 2 22")
    check(table.respond("none", 0, nil, 0) == .stale, "no such request")
    check(table.respond(transaction, 0, [1, 2, 3, 4], 4) == .success, "the whole value")
    answered(GATTAnswer(status: 0, value: [3, 4]))
    check(table.respond(transaction, 0, nil, 0) == .stale, "is answered once")
    ask(11, 5)
    expect("read central 11 5 22")
    check(table.respond(transaction, 0, [1, 2, 3, 4], 4) == .success, "a value that ends before that")
    answered(GATTAnswer(status: 7))
    ask(11, 0)
    expect("read central 11 0 22")
    check(table.respond(transaction, 0x81, nil, 0) == .success, "an error")
    answered(GATTAnswer(status: 0x81))
    ask(12, 1)
    answered(GATTAnswer(status: 0, value: [8]))
    ask(99, 0)
    answered(GATTAnswer(status: 2))
    never()

    func write(_ writes: [(UInt64, [UInt8])], _ prepared: Bool = false) { answer = nil; Task.detached { let got = await callbacks.write("central", writes, prepared); queue.sync { posted.append { answer = GATTAnswer(status: got) } } } }
    write([(11, [1]), (21, [2, 3])], true)
    expect("write central [\"11 [1]\", \"21 [2, 3]\"] true")
    check(table.respond(transaction, 0, nil, 0) == .success, "both are taken")
    answered(GATTAnswer(status: 0))
    write([(11, [1]), (12, [2])])
    answered(GATTAnswer(status: 3))
    write([(11, [UInt8](repeating: 0, count: 513))])
    answered(GATTAnswer(status: 0x0D))
    never()

    func can(_ centrals: [String], _ length: Int) -> TKPStatus {
        let strings = centrals.map { strdup($0) }
        defer { strings.forEach { free($0) } }
        return table.canNotify(strings.map { UnsafePointer($0) }, centrals.count, 11, length)
    }
    check(can(["central"], 1) == .invalid && table.notify(4, "central", 11, [1], 1) == .invalid && table.notify(4, "central", 99, [1], 1) == .stale, "nobody wants it")
    callbacks.event(.configuration("central", 11, 1))
    expect("wants central 11 1")
    callbacks.event(.configuration("other", 11, 2))
    expect("wants other 11 2")
    check(can(["central", "other"], 20) == .success && can(["central"], 21) == .invalid && can(["central", "central"], 1) == .invalid, "how long")
    provider.mtuChanged("central", 100)
    check(can(["central"], 97) == .success && can(["central"], 98) == .invalid && can(["central", "other"], 97) == .invalid, "depends on the central")
    _ = bounded { await script.hold(true) }
    check(table.notify(5, "other", 11, [1], 1) == .success && table.notify(6, "other", 11, [2], 1) == .noMemory, "one indication at a time")
    never()
    _ = bounded { await script.hold(false) }
    check(pump(until: { log == ["sent 5 0", "room"] }), "which is told as it ends")
    log.removeAll()
    for number in 0..<64 { check(table.notify(100, "central", 11, [UInt8(number)], 1) == .success, "a notification") }
    check(table.notify(100, "central", 11, [64], 1) == .noMemory, "there is an end to it")
    check(pump(until: { log.count == 128 }), "all are sent")
    log.removeAll()
    check(bounded { await script.sent } == ["other 11 [1] true"] + (0..<64).map { "central 11 [\($0)] false" }, "in their order")

    callbacks.event(.centralDisconnected("central"))
    expect("left central")
    check(can(["central"], 1) == .invalid, "it is gone")
    check(table.unpublish(7, 20) == .success && table.unpublish(7, 99) == .stale, "a service ends")
    expect("unpublished 7 20 0")
    check(table.unpublish(7, 20) == .stale && bounded { await script.published } == [10], "once")

    ask(11, 0)
    expect("read central 11 0 22")
    table.setHandler(nil)
    answered(GATTAnswer(status: 0x0E))
    check(pump(until: { bounded { await script.cleared } == 1 }), "nothing is published without a handler")
    table.setHandler(&handler)
    check(publish(8, 10, 11) == .success, "it can be again")
    expect("published 8 10 0")
    callbacks.event(.reset)
    _ = pump(for: 0.05)
    check(publish(9, 10, 11) == .success, "also after the daemon was gone")
    expect("published 9 10 0")
    table.setHandler(nil)
}

private func testChannels(_ script: Script, _ callbacks: GATTCallbacks) {
    let table = channelTable.pointee
    check(table.publish(1, false) == .unavailable && table.open(1, "device", 0x80) == .unavailable, "nobody would take a channel")
    var handler = TKPL2CAPHandler()
    handler.size = UInt32(MemoryLayout<TKPL2CAPHandler>.size)
    handler.published = { _, request, psm, status in log.append("published \(request) \(psm) \(status.rawValue)") }
    handler.unpublished = { _, request, psm, status in log.append("unpublished \(request) \(psm) \(status.rawValue)") }
    handler.opened = { _, request, device, psm, descriptor, status in
        log.append("opened \(request) \(String(cString: device!)) \(psm) \(descriptor >= 0) \(status.rawValue)")
        if descriptor >= 0 { close(descriptor) }
    }
    table.setHandler(&handler)
    check(table.publish(1, false) == .success, "a number is asked for")
    expect("published 1 128 0")
    callbacks.event(.channel("device", 0x80, dup(0)))
    expect("opened 0 device 128 true 0")
    let unwanted = dup(0)
    callbacks.event(.channel("device", 0x90, unwanted))
    never()
    check(fcntl(unwanted, F_GETFD) == -1, "a channel that nobody takes is closed")
    check(table.open(2, "device", 0) == .invalid && table.open(2, "device", 0x100) == .invalid, "what isn't a number")
    check(table.open(2, "device", 0x25) == .success, "a channel")
    expect("opened 2 device 37 true 0")
    check(table.open(3, "device", 0x81) == .success, "one that fails")
    expect("opened 3 device 129 false 4")
    check(table.unpublish(4, 0x81) == .invalid && table.unpublish(4, 0x80) == .success, "the number is given back")
    expect("unpublished 4 128 0")
    check(table.publish(5, true) == .success, "another")
    expect("published 5 128 0")
    table.setHandler(nil)
    check(pump(until: { bounded { await script.listening.isEmpty } == true }), "nothing listens without a handler")
}

/// Packets on one side, a stream on the other.
private func testStream() {
    func made() -> (packets: Int32, stream: Int32)? {
        var pair: [Int32] = [-1, -1]
#if os(Linux)
        guard socketpair(AF_UNIX, Int32(SOCK_SEQPACKET.rawValue), 0, &pair) == 0 else { return nil }
#else
        guard socketpair(AF_UNIX, SOCK_DGRAM, 0, &pair) == 0 else { return nil }
#endif
        var limit = timeval(tv_sec: 2, tv_usec: 0)
        setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &limit, socklen_t(MemoryLayout<timeval>.size))
        _ = fcntl(pair[1], F_SETFL, O_NONBLOCK)
        guard let stream = try? packetStream(pair[1], sending: 100, receiving: 200) else { return nil }
        setsockopt(stream, SOL_SOCKET, SO_RCVTIMEO, &limit, socklen_t(MemoryLayout<timeval>.size))
        return (pair[0], stream)
    }
    guard let (packets, stream) = made() else { check(false, "a stream"); return }
    var buffer = [UInt8](repeating: 0, count: 1000)
    let text = (0..<250).map { UInt8($0) }
    check(write(stream, text, 250) == 250, "it takes more than a packet")
    var got: [UInt8] = []
    while got.count < 250 {
        let count = recv(packets, &buffer, 1000, 0)
        guard count > 0 else { break }
        check(count <= 100, "no packet is too long")
        got += buffer[..<count]
    }
    check(got == text, "in order")
    check(send(packets, text, 150, 0) == 150 && send(packets, text, 10, 0) == 10, "packets come")
    got = []
    while got.count < 160 {
        let count = read(stream, &buffer, 7)
        guard count > 0 else { break }
        got += buffer[..<count]
    }
    check(got == Array(text[..<150]) + Array(text[..<10]), "and are read in any parts")
    close(stream)
    check(recv(packets, &buffer, 1000, 0) <= 0, "closing the stream closes the channel")
    close(packets)
}

private func testLongWrites() {
    func result(_ parts: [(UInt64, Int, [UInt8])]) -> String {
        switch joined(parts.map { PreparedPart(attribute: $0.0, offset: $0.1, value: $0.2) }) {
        case .success(let values): values.map { "\($0.0) \($0.1)" }.joined(separator: ", ")
        case .failure(let error): "error \(error.code ?? 0)"
        }
    }
    check(result([]) == "", "no parts")
    check(result([(1, 0, [1, 2]), (2, 0, [9]), (1, 2, [3])]) == "1 [1, 2, 3], 2 [9]", "each attribute's are put together")
    check(result([(1, 0, [1, 2, 3]), (1, 1, [7])]) == "1 [1, 7, 3]", "a later one replaces what it covers")
    check(result([(1, 0, [1, 2]), (1, 1, [7, 8, 9])]) == "1 [1, 7, 8, 9]", "and may go on after it")
    check(result([(1, 1, [1])]) == "error 7" && result([(1, 0, [1]), (1, 2, [1])]) == "error 7", "nothing may be missing")
    check(result([(1, -1, [1])]) == "error 7", "nor lie before the start")
    let half = [UInt8](repeating: 0, count: 256)
    check(result([(1, 0, half), (1, 256, half), (1, 512, [])]).hasPrefix("1 ["), "the longest value")
    check(result([(1, 0, half), (1, 256, half), (1, 512, [1])]) == "error 13", "a longer one")
}
#endif
