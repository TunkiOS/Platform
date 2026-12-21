import CTKP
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

/// How strongly the application asks for the person's attention.
public enum AttentionKind: Hashable {
    /// Asks once.
    case informational
    /// Keeps asking until the application becomes active or the request is cancelled.
    case critical
}

/// One entry of a menu the platform shows. A separator has no title; a submenu has children.
public struct PlatformMenuItem: Hashable {
    /// Reported back when the item is chosen.
    public var tag: UInt32
    public var title: String
    public var enabled: Bool
    public var checked: Bool
    public var isSeparator: Bool
    public var children: [PlatformMenuItem]

    public init(tag: UInt32 = 0, title: String, enabled: Bool = true, checked: Bool = false, children: [PlatformMenuItem] = []) {
        self.tag = tag
        self.title = title
        self.enabled = enabled
        self.checked = checked
        self.isSeparator = false
        self.children = children
    }

    /// A line between groups of items.
    public static var separator: PlatformMenuItem {
        var item = PlatformMenuItem(title: "")
        item.isSeparator = true
        return item
    }
}

/// What the platform reports about the application's dock tile.
public enum DockTileEvent: Equatable {
    /// An item of the dock menu was chosen, with its tag.
    case menuItemChosen(tag: UInt32)
    /// The dock menu is about to be shown; setting it now brings it up to date.
    case menuWillOpen
    /// The person activated the application's dock tile while it was running.
    case reopenRequested
}

/// The application's icon in a dock, taskbar or launcher: its badge,
/// attention requests, menu and picture. It comes from
/// `Platform.dockTile(_:)`, and takes over the desktop extension's handler
/// while it exists. Each call throws `.unsupported` when the platform lacks
/// that part of the tile.
public final class PlatformDockTile {
    fileprivate let table: UnsafePointer<TKPDesktopInterface>
    fileprivate let events: (DockTileEvent) -> Void

    /// Wraps a desktop table and starts it with a handler that reports to `events`, inside `pumpEvents`. Throws `.unsupported` for a table with none of the dock tile's members.
    public init(table: UnsafePointer<TKPDesktopInterface>, events: @escaping (DockTileEvent) -> Void) throws(PlatformError) {
        let desktop = table.pointee
        guard Int(desktop.size) >= MemoryLayout<TKPDesktopInterface>.size,
              desktop.setBadge != nil || desktop.requestAttention != nil || desktop.setDockPicture != nil else { throw PlatformError(.unsupported) }
        self.table = table
        self.events = events
        guard let start = table.pointee.start else { return }
        var handler = TKPDesktopHandler()
        handler.size = UInt32(MemoryLayout<TKPDesktopHandler>.size)
        handler.context = Unmanaged.passUnretained(self).toOpaque()
        handler.menuItemChosen = { context, menu, tag in
            guard menu == kTKPMenuDock else { return }
            Unmanaged<PlatformDockTile>.fromOpaque(context!).takeUnretainedValue().events(.menuItemChosen(tag: tag))
        }
        handler.dockMenuWillOpen = { context in
            Unmanaged<PlatformDockTile>.fromOpaque(context!).takeUnretainedValue().events(.menuWillOpen)
        }
        handler.reopenRequested = { context in
            Unmanaged<PlatformDockTile>.fromOpaque(context!).takeUnretainedValue().events(.reopenRequested)
        }
        try start(&handler).check()
    }

    deinit { table.pointee.stop?() }

    /// Shows a short label such as "3" on the tile, or removes it with nil. A platform that shows only counts throws `.unsupported` for a label that is not a whole number, and removes the badge.
    public func setBadge(_ label: String?) throws(PlatformError) {
        guard let set = table.pointee.setBadge else { throw PlatformError(.unsupported) }
        let status = label.map { $0.withCString { set($0) } } ?? set(nil)
        try status.check()
    }

    /// Asks for the person's attention; pass the result to `cancelAttention` to stop asking.
    public func requestAttention(_ kind: AttentionKind) throws(PlatformError) -> UInt64 {
        guard let request = table.pointee.requestAttention else { throw PlatformError(.unsupported) }
        var token: UInt64 = 0
        try request(kind == .critical ? .critical : .informational, &token).check()
        return token
    }

    /// Ends an attention request; a finished one is ignored.
    public func cancelAttention(_ token: UInt64) { table.pointee.cancelAttention?(token) }

    /// Replaces the menu shown on the tile; an empty list removes it.
    public func setMenu(_ items: [PlatformMenuItem]) throws(PlatformError) {
        guard let set = table.pointee.setMenu else { throw PlatformError(.unsupported) }
        var strings: [UnsafeMutablePointer<CChar>] = []
        var buffers: [UnsafeMutablePointer<TKPMenuItem>] = []
        defer {
            strings.forEach { free($0) }
            buffers.forEach { $0.deallocate() }
        }
        func convert(_ items: [PlatformMenuItem]) -> UnsafeMutablePointer<TKPMenuItem>? {
            guard !items.isEmpty else { return nil }
            let buffer = UnsafeMutablePointer<TKPMenuItem>.allocate(capacity: items.count)
            buffers.append(buffer)
            for (index, item) in items.enumerated() {
                var value = TKPMenuItem()
                value.size = UInt32(MemoryLayout<TKPMenuItem>.size)
                value.tag = item.tag
                if !item.isSeparator, let title = strdup(item.title) {
                    strings.append(title)
                    value.title = UnsafePointer(title)
                }
                value.enabled = item.enabled
                value.checked = item.checked
                value.separator = item.isSeparator
                value.children = UnsafePointer(convert(item.children))
                value.childCount = item.children.count
                (buffer + index).initialize(to: value)
            }
            return buffer
        }
        let root = convert(items)
        try set(kTKPMenuDock, root, items.count).check()
    }

    /// Draws premultiplied BGRA pixels on the tile in place of the application's icon.
    public func setPicture(bgra pixels: [UInt8], width: Int, height: Int) throws(PlatformError) {
        guard let set = table.pointee.setDockPicture else { throw PlatformError(.unsupported) }
        guard width > 0, height > 0, pixels.count >= width * height * 4 else { throw PlatformError(.invalid) }
        try set(pixels, UInt32(width), UInt32(height)).check()
    }

    /// Shows the application's own icon on the tile again.
    public func clearPicture() throws(PlatformError) {
        guard let set = table.pointee.setDockPicture else { throw PlatformError(.unsupported) }
        try set(nil, 0, 0).check()
    }
}

extension Platform {
    /// No dock tile, for a platform that has none.
    public func dockTile(_ events: @escaping (DockTileEvent) -> Void) throws(PlatformError) -> PlatformDockTile {
        throw PlatformError(.unsupported)
    }
}

extension CPlatform {
    /// The application's dock tile, from the desktop extension; throws `.unsupported` if the platform has none.
    public func dockTile(_ events: @escaping (DockTileEvent) -> Void) throws(PlatformError) -> PlatformDockTile {
        let desktop = try requireTable(kTKPDesktopExtension, kTKPDesktopVersion, as: TKPDesktopInterface.self)
        return try PlatformDockTile(table: desktop, events: events)
    }
}
