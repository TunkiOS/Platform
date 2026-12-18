import CTKP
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
#if canImport(CoreGraphics)
import CoreGraphics
#endif

/// How a window is shown.
public enum WindowState: Hashable {
    case normal, minimized, maximized
    /// Fullscreen on the display with this index, or on the window's own when nil.
    case fullscreen(display: Int? = nil)
}

/// What a window is, which decides how it is placed and decorated.
public enum WindowRole: Hashable {
    case normal
    /// Belongs to a parent and stays above it.
    case dialog
    /// A menu or tooltip placed against a rectangle of its parent, taking no activation.
    case popup
    case utility
}

/// The pointer's picture over a window.
public enum CursorShape: Hashable {
    case arrow, text, pointingHand, crosshair
    case resizeHorizontal, resizeVertical, resizeDiagonalDown, resizeDiagonalUp
    case openHand, closedHand, notAllowed, busy, hidden

    fileprivate var raw: TKPCursorShape {
        switch self {
        case .arrow: .arrow
        case .text: .text
        case .pointingHand: .pointingHand
        case .crosshair: .crosshair
        case .resizeHorizontal: .resizeHorizontal
        case .resizeVertical: .resizeVertical
        case .resizeDiagonalDown: .resizeDiagonalDown
        case .resizeDiagonalUp: .resizeDiagonalUp
        case .openHand: .openHand
        case .closedHand: .closedHand
        case .notAllowed: .notAllowed
        case .busy: .busy
        case .hidden: .hidden
        }
    }
}

/// Which clipboard: the one a copy command fills, or the one a selection fills and a middle click pastes.
public enum ClipboardKind: Hashable {
    case general, selection

    fileprivate var raw: TKPClipboardKind { self == .general ? .general : .selection }
}

/// Window management beyond making and moving a window. It comes from `CPlatform.windowing()`.
public struct PlatformWindowing {
    fileprivate let table: UnsafePointer<TKPWindowingInterface>
    fileprivate let platform: CPlatform

    /// The state the window is in.
    public func state(of window: PlatformWindow) -> WindowState {
        switch table.pointee.getState(window.handle) {
        case .minimized: .minimized
        case .maximized: .maximized
        case .fullscreen: .fullscreen()
        default: .normal
        }
    }

    /// Shows the window in a state.
    public func setState(_ state: WindowState, of window: PlatformWindow) throws(PlatformError) {
        let (raw, display): (TKPWindowState, Int32)
        switch state {
        case .normal: (raw, display) = (.normal, -1)
        case .minimized: (raw, display) = (.minimized, -1)
        case .maximized: (raw, display) = (.maximized, -1)
        case .fullscreen(let index): (raw, display) = (.fullscreen, Int32(index ?? -1))
        }
        try table.pointee.setState(window.handle, raw, display).check()
    }

    /// Limits the content size; a zero dimension means no limit.
    public func setSizeLimits(minimum: CGSize, maximum: CGSize, of window: PlatformWindow) {
        table.pointee.setSizeLimits(window.handle, TKPSize(minimum), TKPSize(maximum))
    }

    /// Asks the window system to give the window the focus.
    public func activate(_ window: PlatformWindow) { table.pointee.activate(window.handle) }
    public func isActive(_ window: PlatformWindow) -> Bool { table.pointee.isActive(window.handle) }

    /// Names the application for launchers and task switchers.
    public func setApplicationID(_ identifier: String) { table.pointee.setApplicationId(identifier) }

    /// Gives the window an icon from premultiplied BGRA pixels.
    public func setIcon(bgra pixels: [UInt8], width: Int, height: Int, of window: PlatformWindow) throws(PlatformError) {
        guard pixels.count >= width * height * 4 else { throw PlatformError(.invalid) }
        try table.pointee.setIcon(window.handle, pixels, UInt32(width), UInt32(height)).check()
    }

    /// Makes `window` a child of `parent`; a popup is placed at `anchor`, in the parent's coordinates.
    public func setParent(_ parent: PlatformWindow?, role: WindowRole, anchor: CGRect = .zero, of window: PlatformWindow) throws(PlatformError) {
        let raw: TKPWindowRole
        switch role {
        case .normal: raw = .normal
        case .dialog: raw = .dialog
        case .popup: raw = .popup
        case .utility: raw = .utility
        }
        try table.pointee.setParent(window.handle, parent?.handle, raw, TKPRect(anchor)).check()
    }

    /// Pixels per point of the display the window is on.
    public func scale(of window: PlatformWindow) -> Double { table.pointee.scale(window.handle) }

    public func setCursor(_ shape: CursorShape, of window: PlatformWindow) { table.pointee.setCursor(window.handle, shape.raw) }

    /// A custom cursor from premultiplied BGRA pixels, with the point of its tip.
    public func setCursorImage(bgra pixels: [UInt8], width: Int, height: Int, hotSpot: CGPoint, of window: PlatformWindow) throws(PlatformError) {
        guard pixels.count >= width * height * 4 else { throw PlatformError(.invalid) }
        try table.pointee.setCursorImage(window.handle, pixels, UInt32(width), UInt32(height), TKPPoint(hotSpot)).check()
    }

    /// Keeps the pointer in the window and reports only relative motion.
    public func setPointerLocked(_ locked: Bool, of window: PlatformWindow) throws(PlatformError) {
        try table.pointee.setPointerLocked(window.handle, locked).check()
    }

    /// The clipboard's data of a type such as "image/png", or nil when it holds none.
    public func clipboardData(type: String, kind: ClipboardKind = .general) throws(PlatformError) -> ClipboardBytes? {
        var bytes: UnsafeMutableRawPointer?
        var length = 0
        let status = table.pointee.clipboardCopyData(kind.raw, type, &bytes, &length)
        if status == .unavailable { return nil }
        try status.check()
        guard let bytes else { return nil }
        defer { platform.table.pointee.free(bytes) }
        return ClipboardBytes(bytes: bytes, count: length)
    }

    /// Puts data of a type on the clipboard, replacing what it held of that type.
    public func setClipboardData(_ data: ClipboardBytes, type: String, kind: ClipboardKind = .general) throws(PlatformError) {
        try data.withUnsafeBytes { (bytes) throws(PlatformError) in try table.pointee.clipboardSetData(kind.raw, type, bytes.baseAddress, data.count).check() }
    }

    /// The types the clipboard holds.
    public func clipboardTypes(kind: ClipboardKind = .general) throws(PlatformError) -> [String] {
        var types: [String] = []
        try withUnsafeMutablePointer(to: &types) { (pointer) throws(PlatformError) in
            try table.pointee.clipboardEnumerateTypes(kind.raw, { context, type in
                context!.assumingMemoryBound(to: [String].self).pointee.append(String(cString: type!))
                return true
            }, pointer).check()
        }
        return types
    }

    /// Says which types a drag over the window may carry.
    public func setDropTypes(_ types: [String], of window: PlatformWindow) {
        var pointers = types.map { UnsafePointer<CChar>(strdup($0)) }
        defer { pointers.forEach { free(UnsafeMutablePointer(mutating: $0)) } }
        table.pointee.setDropTypes(window.handle, &pointers, pointers.count)
    }
}

extension CPlatform {
    /// The platform's window management; throws `.unsupported` if it has none.
    public func windowing() throws(PlatformError) -> PlatformWindowing {
        PlatformWindowing(table: try requireTable(kTKPWindowingExtension, kTKPWindowingVersion, as: TKPWindowingInterface.self), platform: self)
    }
}

#if hasFeature(Embedded)
/// Bytes from the clipboard. Embedded Swift has no `Data`, so the layer uses an array of bytes.
public typealias ClipboardBytes = [UInt8]

extension Array where Element == UInt8 {
    fileprivate init(bytes: UnsafeMutableRawPointer, count: Int) { self = Array(UnsafeRawBufferPointer(start: bytes, count: count)) }
}
#else
/// Bytes from the clipboard.
public typealias ClipboardBytes = Data
#endif
