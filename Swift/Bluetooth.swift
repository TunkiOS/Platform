import CTKP
@_exported import Bluetooth
#if !hasFeature(Embedded)
import Foundation
#endif
#if canImport(Darwin)
import Darwin
#elseif canImport(Glibc)
import Glibc
#elseif canImport(Musl)
import Musl
#elseif canImport(Android)
import Android
#elseif canImport(WASILibc)
import WASILibc
#endif

// Bluetooth Low Energy as a set of objects with delegates, the shape the
// system frameworks and the portable contracts share: a central that finds
// peripherals, peripherals with services and characteristics, and delegates
// that are told how each request went. It sits over the platform's
// request-numbered table, which it hides.

/// The state of the radio.
public enum BluetoothState: Hashable {
    case unknown, unsupported, unauthorized, poweredOff, poweredOn

    fileprivate init(_ raw: TKPBluetoothState) {
        switch raw {
        case .unsupported: self = .unsupported
        case .unauthorized: self = .unauthorized
        case .poweredOff: self = .poweredOff
        case .poweredOn: self = .poweredOn
        default: self = .unknown
        }
    }
}

/// What a characteristic can do.
public struct GATTProperties: OptionSet, Hashable {
    public let rawValue: UInt8

    public init(rawValue: UInt8) { self.rawValue = rawValue }

    public static let read = GATTProperties(rawValue: TKPGATTProperties.read.rawValue)
    public static let writeWithoutResponse = GATTProperties(rawValue: TKPGATTProperties.writeWithoutResponse.rawValue)
    public static let write = GATTProperties(rawValue: TKPGATTProperties.write.rawValue)
    public static let notify = GATTProperties(rawValue: TKPGATTProperties.notify.rawValue)
    public static let indicate = GATTProperties(rawValue: TKPGATTProperties.indicate.rawValue)
}

extension BluetoothUUID {
    /// The shortest form of the UUID: a 128-bit UUID built on the Bluetooth base UUID becomes its 16 or 32-bit form, so that `"180D"` and `"0000180D-0000-1000-8000-00805F9B34FB"` give equal values.
    public var normalized: BluetoothUUID {
        guard case .bit128 = self else { return self }
        let text = rawValue.uppercased()
        guard text.count == 36, text.hasSuffix("-0000-1000-8000-00805F9B34FB"),
              let prefix = UInt32(text.prefix(8), radix: 16) else { return self }
        return prefix <= 0xFFFF ? .bit16(UInt16(prefix)) : .bit32(prefix)
    }

    /// Reads UUID text in any of the three forms, as the shortest form.
    public init?(normalizing text: String) {
        guard let uuid = BluetoothUUID(rawValue: text) else { return nil }
        self = uuid.normalized
    }
}

/// What a device advertised, read out of its raw advertising data.
public struct BluetoothAdvertisement: Equatable {
    public var localName: String?
    public var manufacturerData: [UInt8]?
    /// The services the device advertises.
    public var serviceUUIDs: [BluetoothUUID]
    public var serviceData: [BluetoothUUID: [UInt8]]
    /// The transmit power in dBm, if given.
    public var txPowerLevel: Int?
    public var rawData: [UInt8]

    /// Reads the length-type-value records of an advertisement; a truncated record ends the reading.
    public init(rawData: [UInt8]) {
        self.rawData = rawData
        localName = nil
        manufacturerData = nil
        serviceUUIDs = []
        serviceData = [:]
        txPowerLevel = nil
        var index = 0
        while index < rawData.count {
            let length = Int(rawData[index])
            guard length > 0, index + length < rawData.count else { break }
            let type = rawData[index + 1]
            let body = Array(rawData[(index + 2)...(index + length)])
            switch type {
            case 0x08, 0x09: localName = String(decoding: body, as: UTF8.self)
            case 0x0A: txPowerLevel = body.first.map { Int(Int8(bitPattern: $0)) }
            case 0xFF: manufacturerData = body
            case 0x02, 0x03:
                for start in stride(from: 0, to: body.count - 1, by: 2) { if let uuid = BluetoothUUID(data: Array(body[start..<start + 2])) { serviceUUIDs.append(uuid) } }
            case 0x04, 0x05:
                for start in stride(from: 0, to: body.count - 3, by: 4) { if let uuid = BluetoothUUID(data: Array(body[start..<start + 4])) { serviceUUIDs.append(uuid) } }
            case 0x06, 0x07:
                for start in stride(from: 0, to: body.count - 15, by: 16) { if let uuid = BluetoothUUID(data: Array(body[start..<start + 16]))?.normalized { serviceUUIDs.append(uuid) } }
            case 0x16 where body.count >= 2:
                if let uuid = BluetoothUUID(data: Array(body[0..<2])) { serviceData[uuid] = Array(body[2...]) }
            default: break
            }
            index += length + 1
        }
    }
}

/// A characteristic of a service.
public final class BluetoothCharacteristic {
    public let uuid: BluetoothUUID
    public let properties: GATTProperties
    /// The last value read or notified, if any.
    public internal(set) var value: [UInt8]?
    public internal(set) var isNotifying = false
#if hasFeature(Embedded)
    public let service: BluetoothService
#else
    public unowned let service: BluetoothService
#endif

    fileprivate init(uuid: BluetoothUUID, properties: GATTProperties, service: BluetoothService) {
        (self.uuid, self.properties, self.service) = (uuid, properties, service)
    }
}

/// A service of a peripheral.
public final class BluetoothService {
    public let uuid: BluetoothUUID
    public let isPrimary: Bool
    /// The characteristics found so far; empty until `discoverCharacteristics`.
    public internal(set) var characteristics: [BluetoothCharacteristic] = []
#if hasFeature(Embedded)
    public let peripheral: BluetoothPeripheral
#else
    public unowned let peripheral: BluetoothPeripheral
#endif

    fileprivate init(uuid: BluetoothUUID, isPrimary: Bool, peripheral: BluetoothPeripheral) {
        (self.uuid, self.isPrimary, self.peripheral) = (uuid, isPrimary, peripheral)
    }
}

/// Told how a peripheral's requests went. Every method has an empty default.
public protocol BluetoothPeripheralDelegate: AnyObject {
    func peripheral(_ peripheral: BluetoothPeripheral, didDiscoverServices error: PlatformError?)
    func peripheral(_ peripheral: BluetoothPeripheral, didDiscoverCharacteristicsFor service: BluetoothService, error: PlatformError?)
    /// A read finished or a notification arrived.
    func peripheral(_ peripheral: BluetoothPeripheral, didUpdateValueFor characteristic: BluetoothCharacteristic, error: PlatformError?)
    func peripheral(_ peripheral: BluetoothPeripheral, didWriteValueFor characteristic: BluetoothCharacteristic, error: PlatformError?)
}

extension BluetoothPeripheralDelegate {
    public func peripheral(_ peripheral: BluetoothPeripheral, didDiscoverServices error: PlatformError?) {}
    public func peripheral(_ peripheral: BluetoothPeripheral, didDiscoverCharacteristicsFor service: BluetoothService, error: PlatformError?) {}
    public func peripheral(_ peripheral: BluetoothPeripheral, didUpdateValueFor characteristic: BluetoothCharacteristic, error: PlatformError?) {}
    public func peripheral(_ peripheral: BluetoothPeripheral, didWriteValueFor characteristic: BluetoothCharacteristic, error: PlatformError?) {}
}

/// A remote device. Made by the central; do not make your own.
public final class BluetoothPeripheral {
    /// The platform's identifier for the device (its address, or a stable stand-in).
    public let identifier: String
    public internal(set) var name: String?
    public internal(set) var services: [BluetoothService] = []
#if hasFeature(Embedded)
    public var delegate: BluetoothPeripheralDelegate?
#else
    public weak var delegate: BluetoothPeripheralDelegate?
#endif
    public internal(set) var isConnected = false
#if hasFeature(Embedded)
    fileprivate let central: BluetoothCentral
#else
    fileprivate unowned let central: BluetoothCentral
#endif

    fileprivate init(identifier: String, name: String?, central: BluetoothCentral) {
        (self.identifier, self.name, self.central) = (identifier, name, central)
    }

    /// Finds the services; `delegate` hears when it is done.
    public func discoverServices() throws(PlatformError) {
        try central.submit(.services(self)) { central.table.pointee.discoverServices($0, identifier) }
    }

    /// Finds a service's characteristics.
    public func discoverCharacteristics(for service: BluetoothService) throws(PlatformError) {
        try central.submit(.characteristics(self, service)) { central.table.pointee.discoverCharacteristics($0, identifier, service.uuid.rawValue) }
    }

    /// Reads a characteristic; the value arrives at the delegate.
    public func readValue(for characteristic: BluetoothCharacteristic) throws(PlatformError) {
        try central.submit(.read(self, characteristic)) { central.table.pointee.read($0, identifier, characteristic.uuid.rawValue) }
    }

    /// Writes a value. With a response the delegate hears how it went; without, nothing comes back.
    public func writeValue(_ value: [UInt8], for characteristic: BluetoothCharacteristic, withResponse: Bool) throws(PlatformError) {
        if withResponse {
            try central.submit(.write(self, characteristic)) { central.table.pointee.write($0, identifier, characteristic.uuid.rawValue, value, value.count, true) }
        } else {
            try central.table.pointee.write(0, identifier, characteristic.uuid.rawValue, value, value.count, false).check()
        }
    }

    /// Starts or stops notifications of a characteristic's value.
    public func setNotifyValue(_ enabled: Bool, for characteristic: BluetoothCharacteristic) throws(PlatformError) {
        try central.table.pointee.setNotifications(identifier, characteristic.uuid.rawValue, enabled).check()
        characteristic.isNotifying = enabled
    }

    /// The most bytes a write without response takes in one piece.
    public var maximumWriteLength: Int { central.table.pointee.maximumWriteLength(identifier) }
}

/// Told what the radio finds and does. Every method has an empty default.
public protocol BluetoothCentralDelegate: AnyObject {
    func centralDidUpdateState(_ central: BluetoothCentral)
    func central(_ central: BluetoothCentral, didDiscover peripheral: BluetoothPeripheral, advertisement: BluetoothAdvertisement, rssi: Int)
    func central(_ central: BluetoothCentral, didConnect peripheral: BluetoothPeripheral)
    func central(_ central: BluetoothCentral, didFailToConnect peripheral: BluetoothPeripheral, error: PlatformError)
    func central(_ central: BluetoothCentral, didDisconnect peripheral: BluetoothPeripheral, error: PlatformError?)
}

extension BluetoothCentralDelegate {
    public func centralDidUpdateState(_ central: BluetoothCentral) {}
    public func central(_ central: BluetoothCentral, didDiscover peripheral: BluetoothPeripheral, advertisement: BluetoothAdvertisement, rssi: Int) {}
    public func central(_ central: BluetoothCentral, didConnect peripheral: BluetoothPeripheral) {}
    public func central(_ central: BluetoothCentral, didFailToConnect peripheral: BluetoothPeripheral, error: PlatformError) {}
    public func central(_ central: BluetoothCentral, didDisconnect peripheral: BluetoothPeripheral, error: PlatformError?) {}
}

/// The radio, in the central role: it scans for peripherals and connects to them. All delegate calls come inside the platform's loop.
public final class BluetoothCentral {
    fileprivate let table: UnsafePointer<TKPBluetoothInterface>
    fileprivate enum Pending {
        case connect(BluetoothPeripheral)
        case services(BluetoothPeripheral)
        case characteristics(BluetoothPeripheral, BluetoothService)
        case read(BluetoothPeripheral, BluetoothCharacteristic)
        case write(BluetoothPeripheral, BluetoothCharacteristic)
    }
    private var pending: [UInt64: Pending] = [:]
    private var nextRequest: UInt64 = 1
    private var known: [String: BluetoothPeripheral] = [:]
#if hasFeature(Embedded)
    public var delegate: BluetoothCentralDelegate?
#else
    public weak var delegate: BluetoothCentralDelegate?
#endif
    private let platform: CPlatform

    /// Starts using the platform's radio; throws `.unsupported` if it has none.
    public init(platform: CPlatform, delegate: BluetoothCentralDelegate? = nil) throws(PlatformError) {
        table = try platform.requireTable(kTKPBluetoothExtension, kTKPBluetoothVersion, as: TKPBluetoothInterface.self)
        self.platform = platform
        self.delegate = delegate
        var handler = TKPBluetoothHandler(size: UInt32(MemoryLayout<TKPBluetoothHandler>.size), context: Unmanaged.passUnretained(self).toOpaque(),
                                          stateChanged: nil, deviceDiscovered: nil, connected: nil, disconnected: nil,
                                          servicesDiscovered: nil, characteristicsDiscovered: nil, valueUpdated: nil, writeFinished: nil, mtuChanged: nil)
        handler.stateChanged = { context, _ in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            central.delegate?.centralDidUpdateState(central)
        }
        handler.deviceDiscovered = { context, device, name, rssi, data, length in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            let peripheral = central.peripheral(String(cString: device!), name: name.map { String(cString: $0) })
            let bytes = data.map { Array(UnsafeBufferPointer(start: $0, count: length)) } ?? []
            central.delegate?.central(central, didDiscover: peripheral, advertisement: BluetoothAdvertisement(rawData: bytes), rssi: Int(rssi))
        }
        handler.connected = { context, request, device, status in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            guard case .connect(let peripheral)? = central.pending.removeValue(forKey: request) else { return }
            if status == .success {
                peripheral.isConnected = true
                central.delegate?.central(central, didConnect: peripheral)
            } else {
                central.delegate?.central(central, didFailToConnect: peripheral, error: PlatformError(status))
            }
        }
        handler.disconnected = { context, device, reason in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            let peripheral = central.peripheral(String(cString: device!), name: nil)
            peripheral.isConnected = false
            central.delegate?.central(central, didDisconnect: peripheral, error: reason == .success ? nil : PlatformError(reason))
        }
        handler.servicesDiscovered = { context, request, _, services, count, status in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            guard case .services(let peripheral)? = central.pending.removeValue(forKey: request) else { return }
            if status == .success {
                peripheral.services = (0..<count).compactMap { index in BluetoothUUID(normalizing: String(cString: services![index]!)).map { BluetoothService(uuid: $0, isPrimary: true, peripheral: peripheral) } }
            }
            peripheral.delegate?.peripheral(peripheral, didDiscoverServices: status == .success ? nil : PlatformError(status))
        }
        handler.characteristicsDiscovered = { context, request, _, _, uuids, properties, count, status in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            guard case .characteristics(let peripheral, let service)? = central.pending.removeValue(forKey: request) else { return }
            if status == .success {
                service.characteristics = (0..<count).compactMap { index in
                    BluetoothUUID(normalizing: String(cString: uuids![index]!)).map {
                        BluetoothCharacteristic(uuid: $0, properties: GATTProperties(rawValue: properties![index]), service: service)
                    }
                }
            }
            peripheral.delegate?.peripheral(peripheral, didDiscoverCharacteristicsFor: service, error: status == .success ? nil : PlatformError(status))
        }
        handler.valueUpdated = { context, request, device, uuid, value, length, status in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            let characteristic: BluetoothCharacteristic?
            let peripheral: BluetoothPeripheral
            if request != 0, case .read(let owner, let target)? = central.pending.removeValue(forKey: request) {
                (peripheral, characteristic) = (owner, target)
            } else if request == 0 {
                peripheral = central.peripheral(String(cString: device!), name: nil)
                let wanted = BluetoothUUID(normalizing: String(cString: uuid!))
                characteristic = peripheral.services.lazy.flatMap { $0.characteristics }.first { $0.uuid == wanted }
            } else {
                return
            }
            guard let characteristic else { return }
            if status == .success { characteristic.value = value.map { Array(UnsafeBufferPointer(start: $0, count: length)) } ?? [] }
            peripheral.delegate?.peripheral(peripheral, didUpdateValueFor: characteristic, error: status == .success ? nil : PlatformError(status))
        }
        handler.writeFinished = { context, request, _, _, status in
            let central = Unmanaged<BluetoothCentral>.fromOpaque(context!).takeUnretainedValue()
            guard case .write(let peripheral, let characteristic)? = central.pending.removeValue(forKey: request) else { return }
            peripheral.delegate?.peripheral(peripheral, didWriteValueFor: characteristic, error: status == .success ? nil : PlatformError(status))
        }
        table.pointee.setHandler(&handler)
    }

    deinit { table.pointee.setHandler(nil) }

    /// The state of the radio.
    public var state: BluetoothState { BluetoothState(table.pointee.state()) }

    /// Scans for devices advertising one of `services` (UUID text), or any when empty.
    public func scan(services: [BluetoothUUID] = [], allowDuplicates: Bool = false) throws(PlatformError) {
        var pointers = services.map { UnsafePointer<CChar>(strdup($0.rawValue)) }
        defer { pointers.forEach { free(UnsafeMutablePointer(mutating: $0)) } }
        try table.pointee.startScan(&pointers, pointers.count, allowDuplicates).check()
    }

    public func stopScan() { table.pointee.stopScan() }

    /// Connects; the delegate hears whether it worked.
    public func connect(_ peripheral: BluetoothPeripheral) throws(PlatformError) {
        try submit(.connect(peripheral)) { table.pointee.connect($0, peripheral.identifier) }
    }

    public func cancelConnection(_ peripheral: BluetoothPeripheral) { table.pointee.disconnect(peripheral.identifier) }

    /// Numbers a request and remembers what it is for, then makes the call; a call that fails leaves nothing remembered.
    fileprivate func submit(_ request: Pending, _ call: (UInt64) -> TKPStatus) throws(PlatformError) {
        let number = nextRequest
        nextRequest += 1
        pending[number] = request
        let status = call(number)
        if status != .success { pending[number] = nil }
        try status.check()
    }

    /// The object for a device, made on first sight so that a device is one object for as long as the central lives.
    fileprivate func peripheral(_ identifier: String, name: String?) -> BluetoothPeripheral {
        if let existing = known[identifier] {
            if let name { existing.name = name }
            return existing
        }
        let made = BluetoothPeripheral(identifier: identifier, name: name, central: self)
        known[identifier] = made
        return made
    }
}
