#if DBus
import CTKP
import DBus
import Foundation

/// One entry of the dock menu, copied from the caller's `TKPMenuItem`s.
public struct DockMenuEntry: Sendable, Equatable {
    public var tag: UInt32
    public var title: String
    public var enabled: Bool
    public var checked: Bool
    public var separator: Bool
    public var children: [DockMenuEntry]

    public init(tag: UInt32, title: String, enabled: Bool, checked: Bool, separator: Bool, children: [DockMenuEntry]) {
        self.tag = tag
        self.title = title
        self.enabled = enabled
        self.checked = checked
        self.separator = separator
        self.children = children
    }
}

/// The application's entry in a dock or launcher, published on the session
/// bus with two public protocols. The badge count and urgency go out as
/// `Update` signals of `com.canonical.Unity.LauncherEntry`, naming the
/// application by its desktop file; the dock menu is an object implementing
/// `com.canonical.dbusmenu`, whose path the same signal names as the
/// "quicklist". LauncherEntry has no field for a text badge or a picture.
///
/// Calls change the state at once, on the caller's thread; signals carry
/// whatever the state is when they are sent, so the last one sent is
/// always current.
public final class LauncherEntry: @unchecked Sendable {
    public static let entryPath = DBusObjectPath(rawValue: "/org/tunki/platform/LauncherEntry")!
    public static let menuPath = DBusObjectPath(rawValue: "/org/tunki/platform/DockMenu")!
    static let entryInterface = DBusInterface(rawValue: "com.canonical.Unity.LauncherEntry")!
    static let menuInterface = DBusInterface(rawValue: "com.canonical.dbusmenu")!
    /// How long an informational request keeps the entry urgent, in seconds.
    static let informationalDuration = 2.0

    struct Node: Sendable {
        var tag: UInt32
        var title: String
        var enabled: Bool
        var checked: Bool
        var separator: Bool
        var children: [Int32]
    }

    struct State: Sendable {
        var count: Int64?
        var attention: Set<UInt64> = []
        var nextToken: UInt64 = 1
        /// Menu items by dbusmenu identifier; 0 is the root, which has no item of its own.
        var nodes: [Int32: Node] = [0: Node(tag: 0, title: "", enabled: true, checked: false, separator: false, children: [])]
        var revision: UInt32 = 1
        var applicationID = ""

        var hasMenu: Bool { !(nodes[0]?.children.isEmpty ?? true) }
    }

    private let lock = NSLock()
    private var state = State()
    private let bus: LauncherBus
    private let jobs = ServiceJobs()

    /// - Parameters:
    ///   - applicationID: The desktop file's name without ".desktop", read each time a signal is sent.
    ///   - chosen: An item of the dock menu was chosen, with its tag.
    ///   - willOpen: The launcher is about to show the menu; returns once the application has had its chance to change it.
    public init(applicationID: @escaping @Sendable () -> String,
                chosen: @escaping @Sendable (UInt32) -> Void,
                willOpen: @escaping @Sendable () async -> Void) {
        bus = LauncherBus(applicationID: applicationID, chosen: chosen, willOpen: willOpen)
        bus.entry = self
    }

    func snapshot() -> State { lock.lock(); defer { lock.unlock() }; return state }

    private func change(_ body: (inout State) -> Void) {
        lock.lock(); body(&state); lock.unlock()
        jobs.start { [bus] in await bus.publish() }
    }

    /// Shows `count` on the entry, or no count for nil.
    public func setCount(_ count: Int64?) { change { $0.count = count } }

    /// Marks the entry urgent until the returned token is cancelled; an
    /// informational request ends by itself after a moment.
    public func requestAttention(critical: Bool) -> UInt64 {
        var token: UInt64 = 0
        change { state in
            token = state.nextToken
            state.nextToken &+= 1
            state.attention.insert(token)
        }
        if !critical {
            DispatchQueue.global().asyncAfter(deadline: .now() + Self.informationalDuration) { [weak self] in
                self?.cancelAttention(token)
            }
        }
        return token
    }

    public func cancelAttention(_ token: UInt64) {
        lock.lock(); let known = state.attention.contains(token); lock.unlock()
        if known { change { _ = $0.attention.remove(token) } }
    }

    /// Replaces the dock menu; an empty list removes it.
    public func setMenu(_ entries: [DockMenuEntry]) {
        change { state in
            var nodes: [Int32: Node] = [:]
            var next: Int32 = 1
            func add(_ entries: [DockMenuEntry]) -> [Int32] {
                entries.map { entry in
                    let identifier = next
                    next += 1
                    let children = add(entry.children)
                    nodes[identifier] = Node(tag: entry.tag, title: entry.title, enabled: entry.enabled,
                                             checked: entry.checked, separator: entry.separator, children: children)
                    return identifier
                }
            }
            nodes[0] = Node(tag: 0, title: "", enabled: true, checked: false, separator: false, children: add(entries))
            state.nodes = nodes
            state.revision &+= 1
        }
    }

    /// Ends the work in flight and leaves the bus.
    public func shutdown() {
        _ = jobs.cancel()
        _ = bounded { [bus] in await bus.close(); return true }
    }
}

/// The session-bus side of a launcher entry: one connection, kept open so
/// that the launcher can call the exported menu.
actor LauncherBus {
    private let applicationID: @Sendable () -> String
    private let chosen: @Sendable (UInt32) -> Void
    private let willOpen: @Sendable () async -> Void
    nonisolated(unsafe) weak var entry: LauncherEntry?
    private var connection: DBusConnection?
    private var sentRevision: UInt32 = 0

    init(applicationID: @escaping @Sendable () -> String, chosen: @escaping @Sendable (UInt32) -> Void,
         willOpen: @escaping @Sendable () async -> Void) {
        self.applicationID = applicationID
        self.chosen = chosen
        self.willOpen = willOpen
    }

    func close() async {
        if let connection { await connection.close() }
        connection = nil
        sentRevision = 0
    }

    private func bus() async throws -> DBusConnection {
        if let connection, await connection.isConnected { return connection }
        connection = nil
        let new = try await DBusConnection.connect(to: .session)
        await new.export(DBusExportedObject([entryInterface()]), at: LauncherEntry.entryPath)
        await new.export(DBusExportedObject([menuInterface()]), at: LauncherEntry.menuPath)
        connection = new
        sentRevision = 0
        return new
    }

    /// Sends the current state, and tells a launcher showing the menu when it changed.
    func publish() async {
        guard let entry else { return }
        do {
            let connection = try await bus()
            var state = entry.snapshot()
            state.applicationID = applicationID()
            if state.revision != sentRevision {
                let signal = DBusMessage.Signal(path: LauncherEntry.menuPath, interface: LauncherEntry.menuInterface,
                                                name: DBusMember(rawValue: "LayoutUpdated")!)
                try await connection.emit(signal, arguments: [.uint32(state.revision), .int32(0)])
                sentRevision = state.revision
            }
            let update = DBusMessage.Signal(path: LauncherEntry.entryPath, interface: LauncherEntry.entryInterface,
                                            name: DBusMember(rawValue: "Update")!)
            try await connection.emit(update, arguments: [.string(Self.uri(state.applicationID)), .properties(Self.properties(state))])
        } catch {
            if let connection { await connection.close() }
            connection = nil
        }
    }

    static func uri(_ identifier: String) -> String {
        identifier.hasSuffix(".desktop") ? "application://\(identifier)" : "application://\(identifier).desktop"
    }

    static func properties(_ state: LauncherEntry.State) -> [String: Argument] {
        ["count": .int64(state.count ?? 0),
         "count-visible": .boolean(state.count != nil),
         "urgent": .boolean(!state.attention.isEmpty),
         "quicklist": .string(state.hasMenu ? LauncherEntry.menuPath.rawValue : "")]
    }

    private nonisolated func entryInterface() -> DBusInterfaceImplementation {
        let applicationID = self.applicationID
        return DBusInterfaceImplementation(name: LauncherEntry.entryInterface, methods: [
            method("Query", "", "sa{sv}") { [weak self] _ in
                guard let state = self?.entry?.snapshot() else { throw ServiceError.unavailable }
                return [.string(Self.uri(applicationID())), .properties(Self.properties(state))]
            }
        ], signals: [.init(name: DBusMember(rawValue: "Update")!, signature: DBusSignature(rawValue: "sa{sv}")!, argumentNames: ["app_uri", "properties"])])
    }

    private nonisolated func menuInterface() -> DBusInterfaceImplementation {
        let chosen = self.chosen, willOpen = self.willOpen
        let current: @Sendable () throws -> LauncherEntry.State = { [weak self] in
            guard let state = self?.entry?.snapshot() else { throw ServiceError.unavailable }
            return state
        }
        let methods: [DBusInterfaceImplementation.Method] = [
            method("GetLayout", "iias", "u(ia{sv}av)") { call in
                let state = try current()
                guard let parent = call.arguments.first?.integer, let depth = call.arguments.dropFirst().first?.integer,
                      let layout = DockMenuLayout.layout(Int32(truncatingIfNeeded: parent), depth: depth,
                                                         names: names(call.arguments.dropFirst(2).first), state.nodes)
                else { throw invalidItem }
                return [.uint32(state.revision), layout]
            },
            method("GetGroupProperties", "aias", "a(ia{sv})") { call in
                let state = try current()
                let ids = call.arguments.first?.array.compactMap { $0.integer.map(Int32.init(truncatingIfNeeded:)) } ?? []
                let wanted = names(call.arguments.dropFirst().first)
                let rows: [Argument] = ids.compactMap { id in
                    state.nodes[id].map { .struct(.init([.int32(id), .properties(DockMenuLayout.properties($0, root: id == 0, names: wanted))])!) }
                }
                return [.array(.init(type: DBusSignature(rawValue: "(ia{sv})")!.first!, rows)!)]
            },
            method("GetProperty", "is", "v") { call in
                let state = try current()
                guard let id = call.arguments.first?.integer, let node = state.nodes[Int32(truncatingIfNeeded: id)],
                      let name = call.arguments.dropFirst().first?.text,
                      let value = DockMenuLayout.properties(node, root: id == 0, names: [name])[name] else { throw invalidItem }
                return [.variant(.init(value))]
            },
            method("Event", "isvu") { call in
                let state = try current()
                guard let id = call.arguments.first?.integer, let node = state.nodes[Int32(truncatingIfNeeded: id)] else { throw invalidItem }
                if call.arguments.dropFirst().first?.text == "clicked", id != 0, !node.separator, node.enabled { chosen(node.tag) }
                return []
            },
            method("EventGroup", "a(isvu)", "ai") { call in
                let state = try current()
                var errors: [Argument] = []
                for event in call.arguments.first?.array ?? [] {
                    guard case .struct(let fields) = event, let id = fields.first?.integer else { continue }
                    guard let node = state.nodes[Int32(truncatingIfNeeded: id)] else { errors.append(.int32(Int32(truncatingIfNeeded: id))); continue }
                    if fields.dropFirst().first?.text == "clicked", id != 0, !node.separator, node.enabled { chosen(node.tag) }
                }
                return [.array(.init(type: .int32, errors)!)]
            },
            method("AboutToShow", "i", "b") { _ in
                let before = try current().revision
                await willOpen()
                return [.boolean(try current().revision != before)]
            },
            method("AboutToShowGroup", "ai", "aiai") { call in
                let before = try current().revision
                await willOpen()
                let changed = try current().revision != before
                let ids = call.arguments.first?.array ?? []
                return [.array(.init(type: .int32, changed ? ids : [])!), .array(.init(type: .int32, [])!)]
            },
        ]
        let properties: [String: Argument] = [
            "Version": .uint32(3), "TextDirection": .string("ltr"), "Status": .string("normal"),
            "IconThemePath": .array(.init(type: .string, [])!),
        ]
        return DBusInterfaceImplementation(name: LauncherEntry.menuInterface, methods: methods, properties: dbusProperties(properties), signals: [
            .init(name: DBusMember(rawValue: "LayoutUpdated")!, signature: DBusSignature(rawValue: "ui")!, argumentNames: ["revision", "parent"]),
        ])
    }
}

private let invalidItem = DBusError(name: .invalidArguments, message: "No such menu item")

private func names(_ argument: Argument?) -> Set<String> { Set(argument?.array.compactMap(\.text) ?? []) }

/// The dbusmenu layout of the dock menu: each item is `(id, properties, children)`, children as variants.
enum DockMenuLayout {
    static let itemType = DBusSignature(rawValue: "(ia{sv}av)")!.first!

    /// Properties of an item, limited to `names` unless it is empty.
    static func properties(_ node: LauncherEntry.Node, root: Bool, names: Set<String>) -> [String: Argument] {
        var values: [String: Argument] = [:]
        if root {
            values["children-display"] = .string("submenu")
        } else if node.separator {
            values["type"] = .string("separator")
        } else {
            // dbusmenu labels mark a mnemonic with an underscore, so a literal one is doubled.
            values["label"] = .string(node.title.replacingOccurrences(of: "_", with: "__"))
            values["enabled"] = .boolean(node.enabled)
            if node.checked {
                values["toggle-type"] = .string("checkmark")
                values["toggle-state"] = .int32(1)
            }
            if !node.children.isEmpty { values["children-display"] = .string("submenu") }
        }
        return names.isEmpty ? values : values.filter { names.contains($0.key) }
    }

    /// The item `id` with its children to `depth` levels, or every level when `depth` is negative.
    static func layout(_ id: Int32, depth: Int, names: Set<String>, _ nodes: [Int32: LauncherEntry.Node]) -> Argument? {
        guard let node = nodes[id] else { return nil }
        let children: [Argument] = depth == 0 ? [] : node.children.compactMap { child in
            layout(child, depth: depth < 0 ? -1 : depth - 1, names: names, nodes).map { .variant(.init($0)) }
        }
        return .struct(.init([.int32(id), .properties(properties(node, root: id == 0, names: names)),
                              .array(.init(type: .variant, children)!)])!)
    }
}
#endif
