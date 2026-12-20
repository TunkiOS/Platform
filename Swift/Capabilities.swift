import CTKP
#if !hasFeature(Embedded)
import Foundation
#endif

/// A radio the platform may have. Each is optional: a platform without one answers nil.
public enum PlatformCapability: String {
    case bluetooth
    case wifi
    case display
    case monitors
    case scenes
    case storage
    case network
    case windowing
    case desktop
    case secrets
    case location
    case accessibility
    case input
    case audio
    case midi
    case log
    case permissions
    case files
    case media
}

/// Frame timing for a display, in step with its refresh.
public final class DisplayLink {
    fileprivate let table: UnsafePointer<TKPDisplayInterface>
    fileprivate var handle: OpaquePointer?
    fileprivate let handler: (_ timestamp: Double, _ targetTimestamp: Double) -> Void

    fileprivate init(table: UnsafePointer<TKPDisplayInterface>, handler: @escaping (Double, Double) -> Void) {
        self.table = table
        self.handler = handler
    }

    deinit { if let handle { table.pointee.linkDestroy(handle) } }

    /// Starts the callbacks, one per frame; a link that is running is left running.
    public func start() { table.pointee.linkStart(handle) }
    /// Stops the callbacks.
    public func stop() { table.pointee.linkStop(handle) }
    /// The seconds one frame lasts.
    public var frameDuration: Double { table.pointee.linkFrameDuration(handle) }
}

/// What a compositor takes from the platform: frame timing, and a way to show a frame.
public protocol DisplayProviding: AnyObject {
    /// Makes a stopped display link for a display; `handler` gets the time of the frame being shown and of the next.
    func makeDisplayLink(display: Int, handler: @escaping (_ timestamp: Double, _ targetTimestamp: Double) -> Void) throws(PlatformError) -> DisplayLink
    /// Shows a frame of premultiplied BGRA pixels in the window; throws if the platform refuses it.
    func present(window: PlatformWindow, bgra pixels: UnsafeRawPointer, width: Int, height: Int, bytesPerRow: Int) throws(PlatformError)
}

extension CPlatform {
    /// Whether the platform provides a capability.
    public func supports(_ capability: PlatformCapability) -> Bool {
        let (name, version): (String, UInt32)
        switch capability {
        case .bluetooth: (name, version) = (kTKPBluetoothExtension, UInt32(kTKPBluetoothVersion))
        case .wifi: (name, version) = (kTKPWiFiExtension, UInt32(kTKPWiFiVersion))
        case .display: (name, version) = (kTKPDisplayExtension, UInt32(kTKPDisplayVersion))
        case .monitors: (name, version) = (kTKPMonitorsExtension, UInt32(kTKPMonitorsVersion))
        case .scenes: (name, version) = (kTKPScenesExtension, UInt32(kTKPScenesVersion))
        case .storage: (name, version) = (kTKPStorageExtension, UInt32(kTKPStorageVersion))
        case .network: (name, version) = (kTKPNetworkExtension, UInt32(kTKPNetworkVersion))
        case .windowing: (name, version) = (kTKPWindowingExtension, UInt32(kTKPWindowingVersion))
        case .desktop: (name, version) = (kTKPDesktopExtension, UInt32(kTKPDesktopVersion))
        case .secrets: (name, version) = (kTKPSecretsExtension, UInt32(kTKPSecretsVersion))
        case .location: (name, version) = (kTKPLocationExtension, UInt32(kTKPLocationVersion))
        case .accessibility: (name, version) = (kTKPAccessibilityExtension, UInt32(kTKPAccessibilityVersion))
        case .input: (name, version) = (kTKPInputExtension, UInt32(kTKPInputVersion))
        case .audio: (name, version) = (kTKPAudioExtension, UInt32(kTKPAudioVersion))
        case .midi: (name, version) = (kTKPMIDIExtension, UInt32(kTKPMIDIVersion))
        case .log: (name, version) = (kTKPLogExtension, UInt32(kTKPLogVersion))
        case .permissions: (name, version) = (kTKPPermissionsExtension, UInt32(kTKPPermissionsVersion))
        case .files: (name, version) = (kTKPFilesExtension, UInt32(kTKPFilesVersion))
        case .media: (name, version) = (kTKPMediaExtension, UInt32(kTKPMediaVersion))
        }
        return extensionTable(name, version) != nil
    }

    internal func extensionTable(_ name: String, _ version: UInt32) -> UnsafeRawPointer? {
        guard let lookup = table.pointee.extension else { return nil }
        return name.withCString { lookup($0, version) }
    }

    /// The table of an extension, or throws `.unsupported` if the platform has none.
    internal func requireTable<Table>(_ name: String, _ version: Int32, as type: Table.Type) throws(PlatformError) -> UnsafePointer<Table> {
        guard let raw = extensionTable(name, UInt32(version)) else { throw PlatformError(.unsupported) }
        return raw.assumingMemoryBound(to: Table.self)
    }

    fileprivate func displayTable() throws(PlatformError) -> UnsafePointer<TKPDisplayInterface> {
        try requireTable(kTKPDisplayExtension, kTKPDisplayVersion, as: TKPDisplayInterface.self)
    }
}

extension CPlatform: DisplayProviding {
    public func makeDisplayLink(display: Int, handler: @escaping (Double, Double) -> Void) throws(PlatformError) -> DisplayLink {
        let table = try displayTable()
        let link = DisplayLink(table: table, handler: handler)
        var handle: OpaquePointer?
        let status = table.pointee.linkCreate(display, { context, timestamp, target in
            Unmanaged<DisplayLink>.fromOpaque(context!).takeUnretainedValue().handler(timestamp, target)
        }, Unmanaged.passUnretained(link).toOpaque(), &handle)
        try status.check()
        link.handle = handle
        return link
    }

    public func present(window: PlatformWindow, bgra pixels: UnsafeRawPointer, width: Int, height: Int, bytesPerRow: Int) throws(PlatformError) {
        let table = try displayTable()
        var buffer = TKPPixelBuffer(size: UInt32(MemoryLayout<TKPPixelBuffer>.size), pixels: pixels,
                                      width: UInt32(width), height: UInt32(height), stride: bytesPerRow, format: .bgra8)
        try table.pointee.present(windowHandle(window), &buffer).check()
    }
}

/// A Wi-Fi network, as a scan or the current link reports it.
public struct WiFiNetwork: Equatable {
    public enum Security: Int { case open, wep, wpaPersonal, wpa2Personal, wpa3Personal, enterprise }
    public var ssid: String
    public var bssid: String
    public var rssi: Int
    public var channel: Int
    public var security: Security

    public init(ssid: String, bssid: String, rssi: Int, channel: Int, security: Security) {
        (self.ssid, self.bssid, self.rssi, self.channel, self.security) = (ssid, bssid, rssi, channel, security)
    }
}

/// Wi-Fi interfaces, as a Core WLAN framework builds on them. Results come to the closures given, inside the platform's event loop.
public protocol WiFiProviding: AnyObject {
    var interfaceNames: [String] { get }
    func hardwareAddress(of interface: String) -> String?
    func isPoweredOn(_ interface: String) -> Bool
    func setPower(_ on: Bool, for interface: String) -> Bool
    func scan(interface: String, completion: @escaping ([WiFiNetwork]?) -> Void)
    func join(interface: String, ssid: String, passphrase: String?, completion: @escaping (Bool) -> Void)
    func leave(interface: String)
    func currentNetwork(of interface: String) -> WiFiNetwork?
    /// Called when an interface's power or network changes.
    var onLinkChange: ((String) -> Void)? { get set }
}

/// Small persistent values by domain and key, which survive a restart.
public struct PlatformStorage {
    fileprivate let table: UnsafePointer<TKPStorageInterface>

    /// The value stored under the key, or nil if there is none.
    public func value(domain: String, key: String) throws(PlatformError) -> [UInt8]? {
        var length = 0
        var found = false
        try table.pointee.get(domain, key, nil, 0, &length, &found).check()
        guard found else { return nil }
        var bytes = [UInt8](repeating: 0, count: length)
        try table.pointee.get(domain, key, &bytes, length, &length, &found).check()
        return found ? bytes : nil
    }

    /// Stores a value, replacing any; throws if the platform could not keep it.
    public func set(_ value: [UInt8], domain: String, key: String) throws(PlatformError) {
        try table.pointee.set(domain, key, value, value.count).check()
    }

    /// Removes the key; removing an absent one is not an error.
    public func remove(domain: String, key: String) throws(PlatformError) {
        try table.pointee.remove(domain, key).check()
    }

    /// The keys of a domain, in no fixed order.
    public func keys(domain: String) throws(PlatformError) -> [String] {
        var keys: [String] = []
        try withUnsafeMutablePointer(to: &keys) { (pointer) throws(PlatformError) in
            try table.pointee.enumerate(domain, { context, key in
                context!.assumingMemoryBound(to: [String].self).pointee.append(String(cString: key!))
                return true
            }, pointer).check()
        }
        return keys
    }

    /// Removes every key of a domain.
    public func purge(domain: String) throws(PlatformError) { try table.pointee.purgeDomain(domain).check() }
}

extension CPlatform {
    /// The platform's persistent storage; throws `.unsupported` if it has none.
    public func storage() throws(PlatformError) -> PlatformStorage {
        PlatformStorage(table: try requireTable(kTKPStorageExtension, kTKPStorageVersion, as: TKPStorageInterface.self))
    }

    /// `count` bytes from the system's source of entropy.
    public func randomBytes(count: Int) throws(PlatformError) -> [UInt8] {
        var bytes = [UInt8](repeating: 0, count: count)
        try table.pointee.randomBytes(&bytes, count).check()
        return bytes
    }

    /// Writes a message to the platform's log.
    public func log(_ message: String, subsystem: String = "", level: TKPLogLevel = .info) {
        table.pointee.log(level, subsystem, message)
    }
}
