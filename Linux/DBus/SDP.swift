#if DBus
import Foundation

// Service discovery (Bluetooth Core Specification, volume 3, part B): the
// encoding of service records, and asking a device for them. BlueZ takes a
// record to publish as XML, and doesn't give the records of a device.

/// A value of a service record.
indirect enum SDPElement: Equatable {
    case null
    /// Big-endian, of 1, 2, 4, 8 or 16 bytes.
    case unsigned([UInt8])
    case signed([UInt8])
    /// Big-endian, of 2, 4 or 16 bytes.
    case uuid([UInt8])
    case text([UInt8])
    case boolean(Bool)
    case sequence([SDPElement])
    case alternative([SDPElement])
    case url([UInt8])

    /// Reads bytes that are one element and nothing more.
    init?(_ bytes: [UInt8]) {
        guard let (element, end) = Self.read(bytes[...], depth: 0), end == bytes.count else { return nil }
        self = element
    }

    /// The type, the bytes of the value, and where the next element begins.
    private static func split(_ bytes: ArraySlice<UInt8>) -> (type: UInt8, value: ArraySlice<UInt8>)? {
        guard let first = bytes.first else { return nil }
        let type = first >> 3, size = Int(first & 7)
        var start = bytes.startIndex + 1
        let length: Int
        if size < 5 {
            length = type == 0 ? 0 : 1 << size
        } else {
            let digits = 1 << (size - 5)
            guard bytes.endIndex - start >= digits else { return nil }
            length = bytes[start..<start + digits].reduce(0) { $0 << 8 | Int($1) }
            start += digits
        }
        guard length <= bytes.endIndex - start else { return nil }
        // Only text, lists and addresses have a length of their own.
        let isFixed = size < 5
        let isValid = switch type {
        case 0: size == 0
        case 1, 2: isFixed
        case 3: size == 1 || size == 2 || size == 4
        case 5: size == 0
        case 4, 6, 7, 8: !isFixed
        default: false
        }
        return isValid ? (type, bytes[start..<start + length]) : nil
    }

    private static func read(_ bytes: ArraySlice<UInt8>, depth: Int) -> (SDPElement, end: Int)? {
        guard depth < 16, let (type, value) = split(bytes) else { return nil }
        let element: SDPElement
        switch type {
        case 0: element = .null
        case 1: element = .unsigned(Array(value))
        case 2: element = .signed(Array(value))
        case 3: element = .uuid(Array(value))
        case 4: element = .text(Array(value))
        case 5: element = .boolean(value.first != 0)
        case 8: element = .url(Array(value))
        default:
            var members: [SDPElement] = [], rest = value
            while !rest.isEmpty {
                guard let (member, end) = read(rest, depth: depth + 1) else { return nil }
                members.append(member)
                rest = rest[end...]
            }
            element = type == 6 ? .sequence(members) : .alternative(members)
        }
        return (element, value.endIndex)
    }

    /// The bytes of each member of a sequence, or nil if they aren't one.
    static func members(of bytes: [UInt8]) -> [[UInt8]]? {
        guard let (type, value) = split(bytes[...]), type == 6, value.endIndex == bytes.count else { return nil }
        var result: [[UInt8]] = [], rest = value
        while !rest.isEmpty {
            guard let (_, end) = read(rest, depth: 1) else { return nil }
            result.append(Array(rest[rest.startIndex..<end]))
            rest = rest[end...]
        }
        return result
    }

    var bytes: [UInt8] {
        func fixed(_ type: UInt8, _ value: [UInt8]) -> [UInt8] { [type << 3 | UInt8(value.count.trailingZeroBitCount)] + value }
        func variable(_ type: UInt8, _ value: [UInt8]) -> [UInt8] {
            let count = value.count
            if count <= 0xFF { return [type << 3 | 5, UInt8(count)] + value }
            if count <= 0xFFFF { return [type << 3 | 6] + bigEndian(UInt16(count)) + value }
            return [type << 3 | 7] + bigEndian(UInt32(count)) + value
        }
        switch self {
        case .null: return [0]
        case .unsigned(let value): return fixed(1, value)
        case .signed(let value): return fixed(2, value)
        case .uuid(let value): return fixed(3, value)
        case .text(let value): return variable(4, value)
        case .boolean(let value): return [5 << 3, value ? 1 : 0]
        case .sequence(let members): return variable(6, members.flatMap(\.bytes))
        case .alternative(let members): return variable(7, members.flatMap(\.bytes))
        case .url(let value): return variable(8, value)
        }
    }

    /// The number a small unsigned value is.
    var number: UInt64? {
        guard case .unsigned(let bytes) = self, bytes.count <= 8 else { return nil }
        return bytes.reduce(0) { $0 << 8 | UInt64($1) }
    }

    /// A service's identifier, from its text.
    static func service(_ text: String) -> SDPElement? {
        let text = canonicalUUID(text)
        guard let uuid = UUID(uuidString: text) else { return nil }
        let bytes = withUnsafeBytes(of: uuid.uuid) { Array($0) }
        // The base identifier's own services are shorter.
        guard text.hasSuffix("-0000-1000-8000-00805f9b34fb") else { return .uuid(bytes) }
        return .uuid(bytes[0] == 0 && bytes[1] == 0 ? Array(bytes[2..<4]) : Array(bytes[0..<4]))
    }
}

func bigEndian<Value: FixedWidthInteger>(_ value: Value) -> [UInt8] { withUnsafeBytes(of: value.bigEndian) { Array($0) } }

/// A service record: its attributes by number.
struct SDPRecord: Equatable {
    var attributes: [(number: UInt16, value: SDPElement)]

    static func == (one: SDPRecord, other: SDPRecord) -> Bool {
        one.attributes.count == other.attributes.count && zip(one.attributes, other.attributes).allSatisfy { $0 == $1 }
    }

    init?(_ bytes: [UInt8]) {
        guard case .sequence(let members)? = SDPElement(bytes), members.count.isMultiple(of: 2) else { return nil }
        attributes = []
        for index in stride(from: 0, to: members.count, by: 2) {
            guard case .unsigned(let number) = members[index], number.count == 2 else { return nil }
            attributes.append((UInt16(number[0]) << 8 | UInt16(number[1]), members[index + 1]))
        }
    }

    subscript(number: UInt16) -> SDPElement? { attributes.first { $0.number == number }?.value }

    /// The RFCOMM server channel in the protocols that the service is reached by (attribute 4).
    var rfcommChannel: UInt8? {
        guard let protocols = self[4] else { return nil }
        // Either one stack of protocols, or a choice of them.
        let stacks: [SDPElement] = if case .alternative(let choices) = protocols { choices } else { [protocols] }
        for case .sequence(let layers) in stacks {
            for case .sequence(let layer) in layers {
                guard layer.count >= 2, case .uuid(let uuid) = layer[0], SDPElement.uuid(uuid) == .service("0003") || SDPElement.uuid(uuid).isLong("0003"),
                      let channel = layer[1].number, (1...30).contains(channel) else { continue }
                return UInt8(channel)
            }
        }
        return nil
    }

    /// The record as BlueZ's profile manager reads it. It gives a record its handle (attribute 0) itself.
    var xml: String {
        let attributes = attributes.filter { $0.number != 0 }.map { number, value in
            "<attribute id=\"\(hexadecimal(bigEndian(number)))\">\(value.xml)</attribute>"
        }
        return "<?xml version=\"1.0\" encoding=\"UTF-8\" ?><record>\(attributes.joined())</record>"
    }
}

private func hexadecimal(_ bytes: [UInt8]) -> String { "0x" + bytes.map { String(format: "%02x", $0) }.joined() }

extension SDPElement {
    /// Whether this is an assigned identifier, written with all of its bytes.
    fileprivate func isLong(_ short: String) -> Bool {
        guard case .uuid(let bytes) = self, bytes.count > 2, let number = UInt32(short, radix: 16) else { return false }
        return bytes == bigEndian(number) || UUID(uuidString: canonicalUUID(short)).map { uuid in withUnsafeBytes(of: uuid.uuid) { Array($0) == bytes } } == true
    }

    fileprivate var xml: String {
        func value(_ name: String, _ text: String) -> String { "<\(name) value=\"\(text)\"/>" }
        switch self {
        case .null: return "<nil/>"
        case .unsigned(let bytes): return value("uint\(bytes.count * 8)", hexadecimal(bytes))
        case .signed(let bytes) where bytes.count <= 8:
            let negative = bytes[0] & 0x80 != 0
            return value("int\(bytes.count * 8)", String(bytes.reduce(negative ? Int64(-1) : 0) { $0 << 8 | Int64($1) }))
        case .signed(let bytes): return value("int\(bytes.count * 8)", hexadecimal(bytes))
        case .uuid(let bytes) where bytes.count == 16:
            let text = bytes.withUnsafeBytes { UUID(uuid: $0.loadUnaligned(as: uuid_t.self)).uuidString.lowercased() }
            return value("uuid", text)
        case .uuid(let bytes): return value("uuid", hexadecimal(bytes))
        // As digits, no text needs escaping.
        case .text(let bytes): return "<text encoding=\"hex\" value=\"\(hexadecimal(bytes).dropFirst(2))\"/>"
        case .boolean(let isTrue): return value("boolean", isTrue ? "true" : "false")
        case .sequence(let members): return "<sequence>\(members.map(\.xml).joined())</sequence>"
        case .alternative(let members): return "<alternate>\(members.map(\.xml).joined())</alternate>"
        case .url(let bytes):
            let text = String(decoding: bytes, as: UTF8.self)
            let escaped = [("&", "&amp;"), ("<", "&lt;"), (">", "&gt;"), ("\"", "&quot;")].reduce(text) { $0.replacingOccurrences(of: $1.0, with: $1.1) }
            return value("url", escaped)
        }
    }
}

/// Asks for service records, on a channel to a device's service discovery server.
struct SDPClient {
    /// Sends a packet and waits for the one that answers it.
    var exchange: ([UInt8]) async throws -> [UInt8]

    /// Each record with a service, or with all the public ones, as its bytes.
    func records(of service: String?) async throws -> [[UInt8]] {
        // The public records are the ones in the root of the browse groups.
        guard let wanted = SDPElement.service(service ?? "1002") else { throw ServiceError.invalid }
        let everyAttribute = SDPElement.sequence([.unsigned([0, 0, 0xFF, 0xFF])])
        let query = SDPElement.sequence([wanted]).bytes + bigEndian(UInt16.max) + everyAttribute.bytes
        var found: [UInt8] = [], continuation: [UInt8] = []
        // A device gives a long answer in parts. One that never ends isn't an answer.
        for transaction in UInt16(1)...2048 {
            let parameters = query + [UInt8(continuation.count)] + continuation
            let reply = try await exchange([0x06] + bigEndian(transaction) + bigEndian(UInt16(parameters.count)) + parameters)
            guard reply.count >= 8, reply[0] == 0x07, Array(reply[1..<3]) == bigEndian(transaction),
                  Int(reply[3]) << 8 | Int(reply[4]) == reply.count - 5 else { throw ServiceError.unavailable }
            let end = 7 + (Int(reply[5]) << 8 | Int(reply[6]))
            guard end < reply.count, Int(reply[end]) <= 16, end + 1 + Int(reply[end]) == reply.count else { throw ServiceError.unavailable }
            found += reply[7..<end]
            continuation = Array(reply[(end + 1)...])
            guard continuation.isEmpty else { continue }
            guard let records = SDPElement.members(of: found), records.allSatisfy({ SDPRecord($0) != nil }) else { throw ServiceError.unavailable }
            return records
        }
        throw ServiceError.unavailable
    }
}
#endif
