// The service discovery of classic Bluetooth: records from the specification's
// encoding, and a client with a scripted server. Then GATT, in gatt.swift. Run
// with the DBus trait.
#if DBus
import Dispatch
import Foundation
@testable import TKPLinuxDBus

var failures = 0
func check(_ condition: Bool, _ what: String) { if !condition { failures += 1; print("FAIL: \(what)") } }

// A serial port's record: its class, RFCOMM channel 3 over L2CAP, and a name.
let serial: [UInt8] = [0x35, 0x20, 0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x01, 0x09, 0x00, 0x04, 0x35, 0x0C, 0x35, 0x03, 0x19, 0x01, 0x00,
                       0x35, 0x05, 0x19, 0x00, 0x03, 0x08, 0x03, 0x09, 0x01, 0x00, 0x25, 0x02, 0x48, 0x69]
let record = SDPRecord(serial)
check(record?[1] == .sequence([.uuid([0x11, 0x01])]) && record?[0x100] == .text([0x48, 0x69]) && record?[2] == nil, "a record is read")
check(record?.rfcommChannel == 3, "its channel is found")
check(SDPElement(serial)?.bytes == serial, "an element is written as it was read")
check(record?.xml == "<?xml version=\"1.0\" encoding=\"UTF-8\" ?><record><attribute id=\"0x0001\"><sequence><uuid value=\"0x1101\"/></sequence></attribute>"
    + "<attribute id=\"0x0004\"><sequence><sequence><uuid value=\"0x0100\"/></sequence><sequence><uuid value=\"0x0003\"/><uint8 value=\"0x03\"/></sequence></sequence></attribute>"
    + "<attribute id=\"0x0100\"><text encoding=\"hex\" value=\"4869\"/></attribute></record>", "it is written as XML")

// Every size of length, and every kind of value.
for count in [0, 255, 256, 65535, 65536] {
    let text = SDPElement.text([UInt8](repeating: 0x61, count: count))
    check(SDPElement(text.bytes) == text && text.bytes.count == count + (count < 256 ? 2 : count < 65536 ? 3 : 5), "text of \(count) bytes")
}
let values = SDPElement.sequence([.null, .signed([0xFF, 0xFE]), .boolean(true), .alternative([.url(Array("http://a/?b&c".utf8))]), .uuid([UInt8](0..<16))])
check(SDPElement(values.bytes) == values, "every kind of value")
var described = SDPRecord([0x35, 0x00])!
described.attributes = [(0, .unsigned([0, 1, 0, 0])), (0x200, values)]
check(described.xml.contains("<record><attribute id=\"0x0200\"><sequence><nil/><int16 value=\"-2\"/><boolean value=\"true\"/><alternate><url value=\"http://a/?b&amp;c\"/></alternate><uuid value=\"00010203-0405-0607-0809-0a0b0c0d0e0f\"/></sequence>"), "values in XML, without a handle")

// What isn't an element.
for bytes: [UInt8] in [[], [0x35], [0x35, 0x05, 0x08], [0x08], [0x08, 1, 2], [0x1B, 0, 0, 0, 0, 0, 0, 0, 0], [0x20, 1], [0x2D, 1, 1], [0x48], [0x37, 0xFF, 0xFF, 0xFF, 0xFF], [0x35, 0x01, 0x09]] {
    check(SDPElement(bytes) == nil, "\(bytes) is refused")
}
var deep: [UInt8] = []
for _ in 0..<40 { deep = [0x35, UInt8(deep.count)] + deep }
check(SDPElement(deep) == nil, "lists in lists end somewhere")
check(SDPRecord([0x35, 0x03, 0x09, 0x00, 0x01]) == nil, "an attribute needs a value")

check(SDPElement.service("1101") == .uuid([0x11, 0x01]) && SDPElement.service("00001101-0000-1000-8000-00805F9B34FB") == .uuid([0x11, 0x01]), "an assigned service is short")
check(SDPElement.service("12345678-1234-1234-1234-123456789ABC")?.bytes.count == 17 && SDPElement.service("serial") == nil, "another is long")
let base: [UInt8] = [0, 0, 0, 3, 0, 0, 0x10, 0, 0x80, 0, 0, 0x80, 0x5F, 0x9B, 0x34, 0xFB]
let long = SDPElement.sequence([.unsigned([0, 4]), .alternative([.sequence([.sequence([.uuid(base), .unsigned([7])])])])])
check(SDPRecord(long.bytes)?.rfcommChannel == 7, "a channel with a long identifier, in a choice")
let wrong = SDPElement.sequence([.unsigned([0, 4]), .sequence([.sequence([.uuid([0, 3]), .unsigned([31])])])])
check(SDPRecord(wrong.bytes)?.rfcommChannel == nil, "a channel that can't be")

check(addressBytes("11:22:33:44:55:66") == [0x66, 0x55, 0x44, 0x33, 0x22, 0x11], "an address")
for text in ["", "11:22:33:44:55", "11:22:33:44:55:6", "11:22:33:44:55:+6", "11-22-33-44-55-66", "11:22:33:44:55:66:77"] { check(addressBytes(text) == nil, "\(text) isn't an address") }
check(isChannelNumber(1, .l2cap) && isChannelNumber(0x1001, .l2cap) && !isChannelNumber(0x0101, .l2cap) && !isChannelNumber(2, .l2cap), "PSMs")
check(isChannelNumber(30, .rfcomm) && !isChannelNumber(0, .rfcomm) && !isChannelNumber(31, .rfcomm), "server channels")

/// Has the client ask a server, on a socket that keeps packets apart.
func ask(_ service: String?, _ server: @escaping @Sendable ([UInt8]) -> [UInt8]?) -> [[UInt8]]? {
    var pair: [Int32] = [-1, -1]
#if os(Linux)
    guard socketpair(AF_UNIX, Int32(SOCK_SEQPACKET.rawValue), 0, &pair) == 0 else { return nil }
#else
    guard socketpair(AF_UNIX, SOCK_DGRAM, 0, &pair) == 0 else { return nil }
#endif
    let (client, remote) = (pair[0], pair[1])
    DispatchQueue.global().async {
        var bytes = [UInt8](repeating: 0, count: 4096)
        while true {
            let count = recv(remote, &bytes, bytes.count, 0)
            guard count > 0, let reply = server(Array(bytes[..<count])) else { break }
            _ = send(remote, reply, reply.count, 0)
        }
        close(remote)
    }
    defer { shutdown(client, Int32(SHUT_RDWR)); close(client) }
    return bounded { try await BluetoothSocket.records(of: service, over: client) }
}
func reply(_ request: [UInt8], _ part: ArraySlice<UInt8>, _ continuation: [UInt8]) -> [UInt8] {
    let body = bigEndian(UInt16(part.count)) + part + [UInt8(continuation.count)] + continuation
    return [0x07] + request[1..<3] + bigEndian(UInt16(body.count)) + body
}
let answer = SDPElement.sequence([SDPElement(serial)!, SDPElement(long.bytes)!]).bytes
let parts = ask("1101") { request in
    // The request: the service, as much as there is, every attribute, and where to go on from.
    let head: [UInt8] = [0x35, 0x03, 0x19, 0x11, 0x01, 0xFF, 0xFF, 0x35, 0x05, 0x0A, 0x00, 0x00, 0xFF, 0xFF]
    guard request[0] == 0x06, Array(request[5..<19]) == head, Int(request[4]) == request.count - 5 else { return nil }
    let start = request[19] == 0 ? 0 : Int(request[20]), end = min(start + 10, answer.count)
    return reply(request, answer[start..<end], end == answer.count ? [] : [UInt8(end)])
}
check(parts == [serial, long.bytes], "an answer in parts is put together")
check(ask(nil) { Array($0[5..<10]) == [0x35, 0x03, 0x19, 0x10, 0x02] ? reply($0, [0x35, 0x00], []) : nil } == [], "all public records, of which there are none")
check(ask("1101") { [0x01] + $0[1..<3] + [0, 2, 0, 3] } == nil, "an error is one")
check(ask("1101") { [0x07, 0xAA, 0xAA] + reply($0, [0x35, 0x00], [])[3...] } == nil, "an answer to something else isn't taken")
check(ask("1101") { reply($0, [0x35, 0x09, 0x35], []) } == nil, "nor is half a record")
check(ask("1101") { _ in nil } == nil, "a device that goes away has no records")

testGATT()

print(failures == 0 ? "ok" : "\(failures) failures")
exit(failures == 0 ? 0 : 1)
#endif
