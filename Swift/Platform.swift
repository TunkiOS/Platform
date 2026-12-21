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

/// An event from the platform, reduced to what the frameworks act on.
public enum PlatformEvent: Equatable {
    case closeRequested(window: PlatformWindow.ID)
    case resized(window: PlatformWindow.ID, size: CGSize)
    case moved(window: PlatformWindow.ID, origin: CGPoint)
    case focus(window: PlatformWindow.ID, focused: Bool)
    case redraw(window: PlatformWindow.ID)
    /// A pointer; `identifier` names one from `down` to `up` or `cancel` (the mouse is always 0). Moves are coalesced, and focus loss cancels every pointer in contact.
    case pointer(window: PlatformWindow.ID, phase: PointerPhase, location: CGPoint, identifier: Int, kind: PointerKind, buttons: PointerButtons, pressure: Double, modifiers: KeyModifiers)
    /// Relative motion of a locked pointer, in pixels.
    case pointerDelta(window: PlatformWindow.ID, delta: PlatformVector)
    case scroll(window: PlatformWindow.ID, location: CGPoint, delta: PlatformVector, precise: Bool, modifiers: KeyModifiers)
    /// A key; `code` is a USB HID usage ID from the keyboard page, naming the physical key; `characters` is the text it produces under the current layout, when it produces any.
    case key(window: PlatformWindow.ID, code: Int, isDown: Bool, isRepeat: Bool, characters: String?, modifiers: KeyModifiers)
    /// Text a person typed or composed.
    case text(window: PlatformWindow.ID, String)
    /// The window moved to a display with another scale, in pixels per point.
    case scaleChanged(window: PlatformWindow.ID, scale: Double)
    /// The window was hidden behind others, or shown again.
    case visibility(window: PlatformWindow.ID, visible: Bool)
    /// A display was added, removed or changed.
    case displaysChanged
    /// A pinch, rotation or swipe on a touch pad or screen.
    case gesture(window: PlatformWindow.ID, GestureEvent)
    /// Text an input method is composing, with the selected range inside it, not yet final.
    case composition(window: PlatformWindow.ID, text: String, selection: Range<Int>)
    /// A drag from another application is over the window.
    case drag(window: PlatformWindow.ID, phase: EventPhase, location: CGPoint, operations: DragOperations)
    /// The application became active or inactive; an inactive one gets no input.
    case applicationActive(Bool)
    /// The application moved to the background (`true`) or came back.
    case applicationBackground(Bool)
    /// The system asks for memory back.
    case memoryWarning
    /// The system is about to end the application.
    case applicationWillTerminate
    /// A link or file was sent to the application.
    case openURL(String)
    case wake
    /// An event kind the layer has no case for yet, with its raw type number.
    case other(type: Int)
}

/// A window the platform made.
public final class PlatformWindow {
    /// Identifies a window in the events that name one.
    public struct ID: Hashable { fileprivate let raw: UnsafeRawPointer? }

    /// The platform's handle for the window.
    internal let handle: OpaquePointer
#if hasFeature(Embedded)
    internal let platform: CPlatform
#else
    internal unowned let platform: CPlatform
#endif

    /// The window's identity in events.
    public var id: ID { ID(raw: UnsafeRawPointer(handle)) }

    fileprivate init(handle: OpaquePointer, platform: CPlatform) {
        self.handle = handle
        self.platform = platform
    }

    deinit { platform.table.pointee.windowDestroy(handle) }

    /// The window's frame, in points.
    public var frame: CGRect {
        get {
            platform.table.pointee.windowGetFrame(handle).cgRect
        }
        set {
            platform.table.pointee.windowSetFrame(handle, TKPRect(newValue))
        }
    }

    /// Asks the platform for a redraw event on its next turn.
    public func requestRedraw() { platform.table.pointee.windowRequestRedraw(handle) }
}

/// What the frameworks need from a platform, as Swift sees it. A platform
/// is provided as a C table (`TKPInterface`) by a shared library, and
/// `CPlatform` is this protocol over such a table; a test double can
/// implement the protocol directly.
public protocol Platform: AnyObject {
    /// A short name for diagnostics.
    var name: String { get }
    /// Seconds from an arbitrary start that never goes backward.
    var monotonicTime: Double { get }
    /// Runs the platform's events and due timers for up to `timeout` seconds; negative waits for one. Returns how many were delivered.
    @discardableResult func pumpEvents(timeout: Double) -> Int
    /// Ends a wait in `pumpEvents`; callable from any thread.
    func wake()
    /// Runs `body` after `interval` seconds, and every `interval` after that if `repeats`; the timer stops when the returned object is released.
    func schedule(after interval: Double, repeats: Bool, _ body: @escaping () -> Void) throws(PlatformError) -> AnyObject
    /// The clipboard's text, or nil when it holds none.
    func clipboardText() throws(PlatformError) -> String?
    /// Puts text on the clipboard.
    func setClipboardText(_ text: String) throws(PlatformError)
    /// The application's icon in a dock or launcher, reporting to `events` inside `pumpEvents`. A platform without one throws `.unsupported`, which is what a conformer gets unless it provides its own.
    func dockTile(_ events: @escaping (DockTileEvent) -> Void) throws(PlatformError) -> PlatformDockTile
}

/// A platform behind a `TKPInterface` table.
public final class CPlatform: Platform {
    internal let table: UnsafePointer<TKPInterface>
    private var handler: (PlatformEvent) -> Void
    private var library: UnsafeMutableRawPointer?

    /// Wraps the table a platform library returned, and starts it. `handler` receives every event, inside `pumpEvents`.
    public init(table: UnsafePointer<TKPInterface>, handler: @escaping (PlatformEvent) -> Void) throws(PlatformError) {
        self.table = table
        self.handler = handler
        var host = TKPHost(size: UInt32(MemoryLayout<TKPHost>.size), context: nil, deliverEvent: nil)
        host.context = Unmanaged.passUnretained(self).toOpaque()
        host.deliverEvent = { context, event in
            let platform = Unmanaged<CPlatform>.fromOpaque(context!).takeUnretainedValue()
            platform.handler(PlatformEvent(event!.pointee))
        }
        try table.pointee.initialize(&host).check()
    }

#if canImport(Darwin) || canImport(Glibc) || canImport(Musl) || canImport(Android)
    /// Loads a platform library by path and wraps the table it exports. Throws `.unavailable` if the library can't be loaded or exports no table, and `.unsupported` if it has none for this version.
    public convenience init(libraryPath: String, handler: @escaping (PlatformEvent) -> Void) throws(PlatformError) {
        guard let library = dlopen(libraryPath, RTLD_NOW | RTLD_LOCAL),
              let symbol = dlsym(library, "TKPGetInterface") else { throw PlatformError(.unavailable) }
        let get = unsafeBitCast(symbol, to: TKPGetInterfaceFunction.self)
        guard let table = get(UInt32(kTKPVersion)) else { dlclose(library); throw PlatformError(.unsupported) }
        try self.init(table: table, handler: handler)
        self.library = library
    }
#endif

    deinit { table.pointee.shutdown() }

    public var name: String { String(cString: table.pointee.name) }
    public var monotonicTime: Double { table.pointee.monotonicTime() }

    @discardableResult public func pumpEvents(timeout: Double) -> Int { Int(table.pointee.pumpEvents(timeout)) }
    public func wake() { table.pointee.wake() }

    /// Makes a window with the title and frame; throws if the platform cannot.
    public func makeWindow(title: String, frame: CGRect) throws(PlatformError) -> PlatformWindow {
        var window: OpaquePointer?
        let status = title.withCString { title -> TKPStatus in
            var config = TKPWindowConfig(
                size: UInt32(MemoryLayout<TKPWindowConfig>.size), title: title,
                frame: TKPRect(frame), resizable: true, borderless: false)
            return table.pointee.windowCreate(&config, &window)
        }
        try status.check()
        guard let window else { throw PlatformError(.unavailable) }
        return PlatformWindow(handle: window, platform: self)
    }

    private final class Timer {
        let platform: CPlatform
        var handle: OpaquePointer?
        let body: () -> Void
        init(platform: CPlatform, body: @escaping () -> Void) { self.platform = platform; self.body = body }
        deinit { if let handle { platform.table.pointee.timerCancel(handle) } }
    }

    public func schedule(after interval: Double, repeats: Bool, _ body: @escaping () -> Void) throws(PlatformError) -> AnyObject {
        let timer = Timer(platform: self, body: body)
        let context = Unmanaged.passUnretained(timer).toOpaque()
        var handle: OpaquePointer?
        let status = table.pointee.timerCreate(interval, repeats, { context in
            Unmanaged<Timer>.fromOpaque(context!).takeUnretainedValue().body()
        }, context, &handle)
        try status.check()
        timer.handle = handle
        return timer
    }

    public func clipboardText() throws(PlatformError) -> String? {
        guard let text = table.pointee.clipboardCopyText() else { return nil }
        defer { table.pointee.free(text) }
        return String(cString: text)
    }

    public func setClipboardText(_ text: String) throws(PlatformError) {
        try table.pointee.clipboardSetText(text).check()
    }
}

extension PlatformEvent {
    fileprivate init(_ event: TKPEvent) {
        let window = PlatformWindow.ID(raw: event.window.map { UnsafeRawPointer($0) })
        let modifiers = KeyModifiers(rawValue: event.modifiers.rawValue)
        switch event.type {
        case .windowCloseRequested: self = .closeRequested(window: window)
        case .windowResized: self = .resized(window: window, size: event.u.resized.size.cgSize)
        case .windowMoved: self = .moved(window: window, origin: event.u.moved.origin.cgPoint)
        case .windowFocus: self = .focus(window: window, focused: event.u.focus.focused)
        case .windowRedraw: self = .redraw(window: window)
        case .pointer:
            let p = event.u.pointer
            self = .pointer(window: window, phase: PointerPhase(p.phase), location: p.location.cgPoint, identifier: Int(p.pointerId),
                            kind: PointerKind(p.kind), buttons: PointerButtons(rawValue: p.buttons.rawValue), pressure: p.pressure, modifiers: modifiers)
        case .pointerDelta: self = .pointerDelta(window: window, delta: PlatformVector(dx: event.u.pointerDelta.dx, dy: event.u.pointerDelta.dy))
        case .scroll:
            let s = event.u.scroll
            self = .scroll(window: window, location: s.location.cgPoint, delta: PlatformVector(dx: s.dx, dy: s.dy), precise: s.precise, modifiers: modifiers)
        case .key:
            let k = event.u.key
            self = .key(window: window, code: Int(k.keyCode), isDown: k.down, isRepeat: k.repeat, characters: k.characters.map { String(cString: $0) }, modifiers: modifiers)
        case .text: self = .text(window: window, event.u.text.text.map { String(cString: $0) } ?? "")
        case .windowScaleChanged: self = .scaleChanged(window: window, scale: event.u.scale.scale)
        case .windowVisibility: self = .visibility(window: window, visible: event.u.visibility.visible)
        case .displaysChanged: self = .displaysChanged
        case .gesture:
            let g = event.u.gesture
            self = .gesture(window: window, GestureEvent(g))
        case .textComposition:
            let c = event.u.composition
            let start = Int(c.selectionStart), length = Int(c.selectionLength)
            self = .composition(window: window, text: c.text.map { String(cString: $0) } ?? "", selection: start..<max(start, start + length))
        case .drag:
            let d = event.u.drag
            self = .drag(window: window, phase: EventPhase(d.phase), location: d.location.cgPoint, operations: DragOperations(rawValue: d.operations.rawValue))
        case .applicationActive: self = .applicationActive(event.u.active.active)
        case .applicationBackground: self = .applicationBackground(event.u.background.background)
        case .memoryWarning: self = .memoryWarning
        case .applicationWillTerminate: self = .applicationWillTerminate
        case .openURL: self = .openURL(event.u.openURL.url.map { String(cString: $0) } ?? "")
        case .wake: self = .wake
        default: self = .other(type: Int(event.type.rawValue))
        }
    }
}

extension CPlatform {
    internal func windowHandle(_ window: PlatformWindow) -> OpaquePointer { window.handle }
}
