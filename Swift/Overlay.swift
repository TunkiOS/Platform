@_exported import CTKP
#if !hasFeature(Embedded)
import Foundation
#endif
#if canImport(CoreGraphics)
import CoreGraphics
#endif

// Swift conveniences on the types the C interface declares, so that code
// using the platform layer never handles a raw status or a C geometry value.

/// A call to the platform failed.
public struct PlatformError: Error, Equatable, CustomStringConvertible {
    /// The status the platform returned.
    public let status: TKPStatus

    public init(_ status: TKPStatus) { self.status = status }

    public var description: String {
        switch status {
        case .success: "success"
        case .unsupported: "the platform does not support this"
        case .invalid: "an argument was invalid"
        case .noMemory: "out of memory"
        case .unavailable: "the resource is unavailable"
        case .permissionDenied: "permission denied"
        case .canceled: "the request was canceled"
        case .stale: "the resource or configuration is stale"
        @unknown default: "platform error \(status.rawValue)"
        }
    }
}

extension TKPStatus {
    /// Returns normally for success, and throws a `PlatformError` otherwise.
    internal func check() throws(PlatformError) {
        if self != .success { throw PlatformError(self) }
    }
}

extension TKPPoint {
    /// A C point from a Swift one.
    public init(_ point: CGPoint) { self.init(x: Double(point.x), y: Double(point.y)) }
    /// The same point as a `CGPoint`.
    public var cgPoint: CGPoint { CGPoint(x: x, y: y) }
}

extension TKPSize {
    /// A C size from a Swift one.
    public init(_ size: CGSize) { self.init(width: Double(size.width), height: Double(size.height)) }
    /// The same size as a `CGSize`.
    public var cgSize: CGSize { CGSize(width: width, height: height) }
}

extension TKPRect {
    /// A C rectangle from a Swift one.
    public init(_ rect: CGRect) { self.init(origin: TKPPoint(rect.origin), size: TKPSize(rect.size)) }
    /// The same rectangle as a `CGRect`.
    public var cgRect: CGRect { CGRect(origin: origin.cgPoint, size: size.cgSize) }
}

/// The modifier keys held during an event.
public struct KeyModifiers: OptionSet, Hashable {
    public let rawValue: UInt32

    public init(rawValue: UInt32) { self.rawValue = rawValue }

    public static let shift = KeyModifiers(rawValue: TKPModifierFlags.shift.rawValue)
    public static let control = KeyModifiers(rawValue: TKPModifierFlags.control.rawValue)
    public static let alt = KeyModifiers(rawValue: TKPModifierFlags.alt.rawValue)
    public static let command = KeyModifiers(rawValue: TKPModifierFlags.command.rawValue)
}

/// What made a pointer event.
public enum PointerKind: Hashable {
    case touch, mouse, pen

    internal init(_ kind: TKPPointerKind) {
        switch kind {
        case .mouse: self = .mouse
        case .pen: self = .pen
        default: self = .touch
        }
    }
}

/// The pointer buttons held.
public struct PointerButtons: OptionSet, Hashable {
    public let rawValue: UInt32

    public init(rawValue: UInt32) { self.rawValue = rawValue }

    public static let primary = PointerButtons(rawValue: TKPPointerButtons.primary.rawValue)
    public static let secondary = PointerButtons(rawValue: TKPPointerButtons.secondary.rawValue)
    public static let middle = PointerButtons(rawValue: TKPPointerButtons.middle.rawValue)
}

/// The phase of a pointer or touch.
public enum PointerPhase: Hashable {
    case down, move, up, cancel, hover

    internal init(_ phase: TKPPointerPhase) {
        switch phase {
        case .down: self = .down
        case .move: self = .move
        case .up: self = .up
        case .cancel: self = .cancel
        default: self = .hover
        }
    }
}

/// How the platform's windows are shown to a renderer.
public enum SurfaceKind: Hashable {
    case none, wayland, x11, android, coreAnimation, sdl

    internal init(_ kind: TKPSurfaceKind) {
        switch kind {
        case .wayland: self = .wayland
        case .X11: self = .x11
        case .android: self = .android
        case .coreAnimation: self = .coreAnimation
        case .SDL: self = .sdl
        default: self = .none
        }
    }
}

/// Where a gesture or drag is in its life.
public enum EventPhase: Hashable {
    case began, changed, ended, cancelled

    internal init(_ phase: TKPPhase) {
        switch phase {
        case .began: self = .began
        case .changed: self = .changed
        case .ended: self = .ended
        default: self = .cancelled
        }
    }
}

/// What a drag may do with what it carries.
public struct DragOperations: OptionSet, Hashable {
    public let rawValue: UInt32

    public init(rawValue: UInt32) { self.rawValue = rawValue }

    public static let copy = DragOperations(rawValue: TKPDragOperations.copy.rawValue)
    public static let move = DragOperations(rawValue: TKPDragOperations.move.rawValue)
    public static let link = DragOperations(rawValue: TKPDragOperations.link.rawValue)
}

/// A touch-pad or touch-screen gesture.
public struct GestureEvent: Equatable {
    public enum Kind: Hashable { case pinch, rotate, swipe }

    public var kind: Kind
    public var phase: EventPhase
    public var location: CGPoint
    /// For a pinch, the change of scale as a ratio minus one.
    public var magnification: Double
    /// For a rotation, the change of angle in radians.
    public var rotation: Double
    /// For a swipe, the direction as a unit vector.
    public var direction: PlatformVector

    internal init(_ g: TKPEvent.__Unnamed_union_u.__Unnamed_struct_gesture) {
        switch g.kind {
        case .pinch: kind = .pinch
        case .rotate: kind = .rotate
        default: kind = .swipe
        }
        phase = EventPhase(g.phase)
        location = g.location.cgPoint
        magnification = g.magnification
        rotation = g.rotation
        direction = PlatformVector(dx: g.direction.x, dy: g.direction.y)
    }
}

#if hasFeature(Embedded)
/// A point. Embedded Swift has no CoreGraphics or Foundation, so the layer declares the geometry types it uses, with the same names and shapes.
public struct CGPoint: Hashable {
    public var x: Double
    public var y: Double
    public init(x: Double, y: Double) { (self.x, self.y) = (x, y) }
    public static let zero = CGPoint(x: 0, y: 0)
}

/// A size, declared for Embedded Swift like `CGPoint`.
public struct CGSize: Hashable {
    public var width: Double
    public var height: Double
    public init(width: Double, height: Double) { (self.width, self.height) = (width, height) }
    public static let zero = CGSize(width: 0, height: 0)
}

/// A rectangle, declared for Embedded Swift like `CGPoint`.
public struct CGRect: Hashable {
    public var origin: CGPoint
    public var size: CGSize
    public init(origin: CGPoint, size: CGSize) { (self.origin, self.size) = (origin, size) }
    public static let zero = CGRect(origin: .zero, size: .zero)
}
#endif

/// A displacement, in the same units as the point it is applied to. Foundation on every platform has `CGPoint` and `CGSize`, but not `CGVector`, so the layer has its own.
public struct PlatformVector: Hashable {
    public var dx: Double
    public var dy: Double

    public init(dx: Double, dy: Double) { (self.dx, self.dy) = (dx, dy) }
}
