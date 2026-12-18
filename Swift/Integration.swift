import CTKP
#if !hasFeature(Embedded)
import Foundation
#endif

/// What a watch on a file descriptor asks about, and what is ready.
public struct WatchEvents: OptionSet, Hashable {
    public let rawValue: UInt32

    public init(rawValue: UInt32) { self.rawValue = rawValue }

    public static let readable = WatchEvents(rawValue: TKPWatchEvents.readable.rawValue)
    public static let writable = WatchEvents(rawValue: TKPWatchEvents.writable.rawValue)
    public static let error = WatchEvents(rawValue: TKPWatchEvents.error.rawValue)
}

/// What a text field is for, so an input method can offer the right keyboard.
public enum TextInputPurpose: Hashable {
    case normal, number, email, url, phone, password

    fileprivate var raw: TKPTextInputPurpose {
        switch self {
        case .normal: .normal
        case .number: .number
        case .email: .email
        case .url: .URL
        case .phone: .phone
        case .password: .password
        }
    }
}

/// A watch on a file descriptor; it ends when the object is released. The descriptor stays the caller's to close.
public final class DescriptorWatch {
    fileprivate let platform: CPlatform
    fileprivate var handle: OpaquePointer?
    fileprivate let body: (WatchEvents) -> Void

    fileprivate init(platform: CPlatform, body: @escaping (WatchEvents) -> Void) {
        self.platform = platform
        self.body = body
    }

    deinit { if let handle { platform.table.pointee.unwatchDescriptor(handle) } }
}

/// For a program that has a loop of its own and lets the platform's work join it.
extension CPlatform {
    /// A descriptor that is readable when `pumpEvents` would find something to do, or nil if the platform has none.
    public var pollDescriptor: Int32? {
        let descriptor = table.pointee.pollDescriptor()
        return descriptor >= 0 ? descriptor : nil
    }

    /// Seconds until the next timer is due, zero if work is waiting, or nil with nothing scheduled.
    public var nextDeadline: Double? {
        let deadline = table.pointee.nextDeadline()
        return deadline >= 0 ? deadline : nil
    }

    /// Runs `body` in `pumpEvents` when the descriptor is ready for what `interests` names.
    public func watch(descriptor: Int32, interests: WatchEvents, _ body: @escaping (WatchEvents) -> Void) throws(PlatformError) -> DescriptorWatch {
        let watch = DescriptorWatch(platform: self, body: body)
        var handle: OpaquePointer?
        try table.pointee.watchDescriptor(descriptor, TKPWatchEvents(rawValue: interests.rawValue), { context, _, events in
            Unmanaged<DescriptorWatch>.fromOpaque(context!).takeUnretainedValue().body(WatchEvents(rawValue: events.rawValue))
        }, Unmanaged.passUnretained(watch).toOpaque(), &handle).check()
        watch.handle = handle
        return watch
    }

    /// Runs `body` on the loop's thread in a later turn; callable from any thread.
    public func post(_ body: @escaping () -> Void) throws(PlatformError) {
        let box = Unmanaged.passRetained(PostedCall(body))
        let status = table.pointee.postCallback({ context in
            Unmanaged<PostedCall>.fromOpaque(context!).takeRetainedValue().body()
        }, box.toOpaque())
        if status != .success { box.release() }
        try status.check()
    }

    /// Queues an event as if the window system had sent it: for tests, input forwarded from another process, and providers made of several libraries. Pointer moves coalesce and focus loss cancels pointers, as for real input.
    public func inject(_ event: TKPEvent, in window: PlatformWindow? = nil) throws(PlatformError) {
        var event = event
        event.size = UInt32(MemoryLayout<TKPEvent>.size)
        if let window { event.window = window.handle }
        try table.pointee.postEvent(&event).check()
    }

    /// What kind of surface the window system offers a renderer, with the connection to it (a `wl_display *` or an X `Display *`), or nil.
    public var nativeDisplay: (kind: SurfaceKind, handle: UnsafeMutableRawPointer)? {
        var kind = TKPSurfaceKind.none
        guard let handle = table.pointee.nativeDisplay(&kind) else { return nil }
        return (SurfaceKind(kind), handle)
    }
}

extension PlatformWindow {
    /// Begins text input in the window, so an input method shows its editor.
    public func beginTextInput(purpose: TextInputPurpose = .normal) {
        platform.table.pointee.textInputBegin(handle)
        platform.table.pointee.textInputSetPurpose(handle, purpose.raw)
    }

    /// Where the caret is, so the editor can sit beside it.
    public func setCaret(_ rect: CGRect) { platform.table.pointee.textInputSetCaret(handle, TKPRect(rect)) }

    /// The text around the caret, with the caret and the other end of the selection as character offsets.
    public func setSurroundingText(_ text: String, cursor: Int, anchor: Int) {
        platform.table.pointee.textInputSetSurroundingText(handle, text, Int32(cursor), Int32(anchor))
    }

    public func endTextInput() { platform.table.pointee.textInputEnd(handle) }
}

/// A closure waiting for a later turn of the loop.
private final class PostedCall {
    let body: () -> Void
    init(_ body: @escaping () -> Void) { self.body = body }
}
