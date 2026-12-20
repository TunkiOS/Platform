#if MutterDisplayConfig && DBus
import CTKP
import DBus
import Foundation
import Glibc
import TKPBackendCore

private let mutterName = "org.gnome.Mutter.DisplayConfig"
private let mutterPath = DBusObjectPath(rawValue: "/org/gnome/Mutter/DisplayConfig")!

private extension Argument {
    var tuple: [Argument] {
        if case .struct(let value) = unwrapped { return Swift.Array(value) }
        return []
    }
    var number: Double? {
        if case .double(let value) = unwrapped { return value }
        return nil
    }
    static func tuple(_ values: [Argument]) -> Argument { .struct(.init(values)!) }
    static func array(_ signature: String, _ values: [Argument]) -> Argument {
        .array(.init(type: DBusSignature(rawValue: signature)!.first!, values)!)
    }
}

private struct MutterMode: Equatable, Sendable {
    let name: String
    let width, height: Int32
    let refresh, preferredScale: Double
    let scales: [Double]
    let current, preferred: Bool

    init?(_ argument: Argument) {
        let values = argument.tuple
        guard values.count == 7, let name = values[0].text,
              let width = values[1].integer.flatMap(Int32.init(exactly:)), width > 0,
              let height = values[2].integer.flatMap(Int32.init(exactly:)), height > 0,
              let refresh = values[3].number, refresh.isFinite, refresh >= 0,
              let scale = values[4].number, scale.isFinite, scale > 0 else { return nil }
        self.name = name
        self.width = width
        self.height = height
        self.refresh = refresh
        self.preferredScale = scale
        self.scales = values[5].array.compactMap(\.number).filter { $0.isFinite && $0 > 0 }
        self.current = values[6].properties["is-current"]?.boolean == true
        self.preferred = values[6].properties["is-preferred"]?.boolean == true
    }
}

private struct MutterOutput: Equatable, Sendable {
    let spec: [String]
    let modes: [MutterMode]
    let properties: [String: Argument]
    var connector: String { spec[0] }
    var leased: Bool { properties["is-for-lease"]?.boolean == true }
    var currentMode: MutterMode? { modes.first(where: \.current) }
    var preferredMode: MutterMode? { modes.first(where: \.preferred) ?? modes.first }

    init?(_ argument: Argument) {
        let values = argument.tuple
        guard values.count == 3 else { return nil }
        let spec = values[0].tuple.compactMap(\.text)
        guard spec.count == 4, !spec[0].isEmpty else { return nil }
        let modes = values[1].array.compactMap(MutterMode.init)
        guard modes.count == values[1].array.count, Set(modes.map(\.name)).count == modes.count else { return nil }
        self.spec = spec
        self.modes = modes
        self.properties = values[2].properties
    }
}

private struct MutterLogical: Equatable, Sendable {
    let x, y: Int32
    let scale: Double
    let transform: UInt32
    let primary: Bool
    let specs: [[String]]

    init?(_ argument: Argument) {
        let values = argument.tuple
        guard values.count == 6 || values.count == 7,
              let x = values[0].integer.flatMap(Int32.init(exactly:)),
              let y = values[1].integer.flatMap(Int32.init(exactly:)),
              let scale = values[2].number, scale.isFinite, scale > 0,
              let transform = values[3].integer.flatMap(UInt32.init(exactly:)), transform < 8,
              let primary = values[4].boolean else { return nil }
        let specs = values[5].array.map { $0.tuple.compactMap(\.text) }
        guard !specs.isEmpty, specs.allSatisfy({ $0.count == 4 }) else { return nil }
        self.x = x; self.y = y; self.scale = scale; self.transform = transform
        self.primary = primary; self.specs = specs
    }
}

private struct MutterState: Equatable, Sendable {
    let owner: String
    let serial: UInt32
    let outputs: [MutterOutput]
    let logical: [MutterLogical]
    let properties: [String: Argument]
    let allowed: Bool

    init?(owner: String, arguments: [Argument], allowed: Bool) {
        guard arguments.count == 4, let serial = arguments[0].integer.flatMap(UInt32.init(exactly:)) else { return nil }
        let outputs = arguments[1].array.compactMap(MutterOutput.init)
        let logical = arguments[2].array.compactMap(MutterLogical.init)
        let connected = Set(outputs.map(\.spec))
        let active = logical.flatMap(\.specs)
        guard outputs.count == arguments[1].array.count, logical.count == arguments[2].array.count,
              connected.count == outputs.count, Set(outputs.map(\.connector)).count == outputs.count,
              Set(active).count == active.count, active.allSatisfy({ connected.contains($0) }),
              active.allSatisfy({ spec in outputs.first(where: { $0.spec == spec })?.currentMode != nil }) else { return nil }
        self.owner = owner; self.serial = serial; self.outputs = outputs; self.logical = logical
        self.properties = arguments[3].properties; self.allowed = allowed
    }
    var logicalLayout: Bool { properties["layout-mode"]?.integer != 2 }
    func output(_ connector: String) -> MutterOutput? { outputs.first { $0.connector == connector } }
    func group(_ connector: String) -> MutterLogical? { logical.first { $0.specs.contains { $0.first == connector } } }
}

private struct MutterLayout: Equatable, Sendable {
    var connector: String
    var mode: String
    var enabled: Bool
    var source: String?
    var x, y: Int32
    var scale: Double
    var transform: UInt32
    var primary: Bool
}
private struct MutterPlan: Equatable, Sendable {
    var items: [MutterLayout]

    init(_ state: MutterState) {
        items = state.outputs.filter { !$0.leased }.map { output in
            let group = state.group(output.connector)
            let root = group?.specs.first?.first
            return MutterLayout(connector: output.connector,
                mode: (output.currentMode ?? output.preferredMode)?.name ?? "",
                enabled: group != nil, source: root == output.connector ? nil : root,
                x: group?.x ?? 0, y: group?.y ?? 0,
                scale: group?.scale ?? output.preferredMode?.preferredScale ?? 1,
                transform: group?.transform ?? 0, primary: root == output.connector && group?.primary == true)
        }
    }
    func index(_ connector: String) -> Int? { items.firstIndex { $0.connector == connector } }

    /// Build one logical monitor per extended output or mirrored group. The
    /// compositor validates the complete arrangement and mode capabilities.
    func arguments(_ state: MutterState, method: UInt32) -> [Argument]? {
        let enabled = items.filter(\.enabled)
        let roots = enabled.filter { $0.source == nil }
        guard !roots.isEmpty, roots.filter(\.primary).count == 1 else { return nil }
        for item in enabled {
            if let source = item.source {
                guard source != item.connector, roots.contains(where: { $0.connector == source }) else { return nil }
            }
        }
        var logical: [Argument] = []
        for root in roots {
            let members = [root] + enabled.filter { $0.source == root.connector }
            guard let rootMode = state.output(root.connector)?.modes.first(where: { $0.name == root.mode }) else { return nil }
            var monitors: [Argument] = []
            for member in members {
                guard let output = state.output(member.connector),
                      let mode = output.modes.first(where: { $0.name == member.mode }),
                      mode.width == rootMode.width, mode.height == rootMode.height,
                      mode.scales.contains(where: { abs($0 - root.scale) < 0.0001 }) else { return nil }
                var options: [String: Argument] = [:]
                if let underscan = output.properties["is-underscanning"]?.boolean { options["underscanning"] = .boolean(underscan) }
                if let color = output.properties["color-mode"] { options["color-mode"] = color }
                monitors.append(.tuple([.string(member.connector), .string(member.mode), .properties(options)]))
            }
            logical.append(.tuple([.int32(root.x), .int32(root.y), .double(root.scale), .uint32(root.transform),
                                   .boolean(root.primary), .array("(ssa{sv})", monitors)]))
        }
        var options: [String: Argument] = [:]
        if state.properties["supports-changing-layout-mode"]?.boolean == true,
           let layout = state.properties["layout-mode"] { options["layout-mode"] = layout }
        let leased = state.outputs.filter(\.leased)
        if !leased.isEmpty {
            options["monitors-for-lease"] = .array("(ssss)", leased.map { .tuple($0.spec.map(Argument.string)) })
        }
        return [.uint32(state.serial), .uint32(method), .array("(iiduba(ssa{sv}))", logical), .properties(options)]
    }

    func matches(_ other: MutterPlan) -> Bool {
        guard items.count == other.items.count else { return false }
        for item in items {
            guard let index = other.index(item.connector) else { return false }
            let actual = other.items[index]
            if item.enabled != actual.enabled { return false }
            if item.enabled && (item.mode != actual.mode || item.source != actual.source || item.x != actual.x ||
                item.y != actual.y || item.scale != actual.scale || item.transform != actual.transform || item.primary != actual.primary) {
                return false
            }
        }
        return true
    }
}

private func mutterState(_ connection: DBusConnection, owner: DBusBusName) async throws -> MutterState {
    let endpoint = Endpoint(owner.rawValue, mutterPath, mutterName)
    let arguments = try await endpoint.call(connection, "GetCurrentState")
    let allowed = (try? await connection.getProperty(destination: owner, path: mutterPath,
                    interface: endpoint.interface, name: "ApplyMonitorsConfigAllowed").boolean) ?? true
    guard let state = MutterState(owner: owner.rawValue, arguments: arguments, allowed: allowed) else { throw ServiceError.invalid }
    return state
}

private func mutterFetch() -> MutterState? {
    query(.session) { connection in
        let owner = try await connection.getNameOwner(DBusBusName(rawValue: mutterName)!)
        return try await mutterState(connection, owner: owner)
    }
}

private func mutterSubmit(_ state: MutterState, plan: MutterPlan, method: UInt32) -> TKPMonitorResult {
    guard let arguments = plan.arguments(state, method: method) else { return .invalid }
    return bounded {
        do {
            return try await withConnection(.session) { connection in
                let owner = try await connection.getNameOwner(DBusBusName(rawValue: mutterName)!)
                guard owner.rawValue == state.owner else { return TKPMonitorResult.stale }
                let actual = try await mutterState(connection, owner: owner)
                guard actual.serial == state.serial else { return .stale }
                guard actual.allowed else { return .denied }
                let endpoint = Endpoint(owner.rawValue, mutterPath, mutterName)
                _ = try await endpoint.call(connection, "ApplyMonitorsConfig", arguments)
                return .success
            }
        } catch let error as DBusError {
            switch error.name {
            case .accessDenied: return .denied
            case .invalidArguments: return .invalid
            case .notSupported, .unknownMethod: return .unsupported
            case .nameHasNoOwner, .serviceUnknown: return .unavailable
            default: return .failed
            }
        } catch { return .unavailable }
    } ?? .unavailable
}

private final class MutterMonitorService: @unchecked Sendable {
    private var core: UnsafePointer<TKPInterface>?
    private var state: MutterState?
    private var monitorIDs: [[String]: UInt64] = [:]
    private var modeIDs: [[String]: UInt64] = [:]
    private var counter: UInt64 = 0, revision: UInt64 = 0
    private var transaction: UInt64 = 0
    private var saved: MutterPlan?, applied: MutterPlan?
    private var transactionOwner: String?
    private var timer: TKPTimerRef?

    func install(_ core: UnsafePointer<TKPInterface>) {
        if self.core == nil { self.core = core }
    }
    private func identity() -> UInt64 { counter &+= 1; return counter }
    private func modeKey(_ output: MutterOutput, _ mode: MutterMode) -> [String] { output.spec + [mode.name] }

    private func update(_ fresh: MutterState?) {
        if state == fresh { return }
        if state?.owner != fresh?.owner { monitorIDs.removeAll() }
        state = fresh
        revision = identity()
        modeIDs.removeAll()
        guard let fresh else { monitorIDs.removeAll(); return }
        let connected = Set(fresh.outputs.map(\.spec))
        monitorIDs = monitorIDs.filter { connected.contains($0.key) }
        for output in fresh.outputs {
            if monitorIDs[output.spec] == nil { monitorIDs[output.spec] = identity() }
            for mode in output.modes { modeIDs[modeKey(output, mode)] = identity() }
        }
    }

    private func capabilities(_ output: MutterOutput, state: MutterState) -> TKPMonitorCapabilities {
        var result: TKPMonitorCapabilities = []
        if !output.modes.isEmpty { result.insert(.modes) }
        if state.group(output.connector) != nil { result.formUnion([.interactive, .presentation]) }
        if state.allowed && !output.leased && !output.modes.isEmpty {
            result.formUnion([.configureMode, .configurePosition, .configureScale, .configureRotation,
                .configurePrimary, .configureEnabled, .configureMirror, .temporary, .persistent])
        }
        return result
    }

    func read(_ out: UnsafeMutablePointer<UnsafePointer<TKPMonitorSnapshot>?>?) -> TKPStatus {
        guard let out else { return .invalid }
        update(mutterFetch())
        guard let state else { return .unavailable }
        let count = state.outputs.count
        let entries = UnsafeMutablePointer<TKPMonitorInfo>.allocate(capacity: max(1, count))
        var allCapabilities: TKPMonitorCapabilities = []
        for (index, output) in state.outputs.enumerated() {
            var entry = TKPMonitorInfo()
            entry.size = UInt32(MemoryLayout<TKPMonitorInfo>.size)
            entry.identifier = monitorIDs[output.spec]!
            entry.name = strdup(output.connector).map { UnsafePointer($0) }
            entry.kind = output.properties["is-builtin"]?.boolean == true ? .builtIn : .external
            entry.capabilities = capabilities(output, state: state)
            entry.fields = [.enabled, .primary, .mirror]
            if let group = state.group(output.connector), let mode = output.currentMode {
                entry.enabled = true
                entry.primary = group.primary && group.specs.first == output.spec
                if let source = group.specs.first, source != output.spec { entry.mirrorSource = monitorIDs[source] ?? 0 }
                entry.rotation = TKPMonitorRotation(rawValue: Int32(group.transform)) ?? .rotationNormal
                entry.scale = group.scale
                entry.refreshRate = mode.refresh
                entry.pixelWidth = UInt32(mode.width)
                entry.pixelHeight = UInt32(mode.height)
                let rotated = group.transform & 1 != 0
                let scale = state.logicalLayout ? group.scale : 1
                entry.bounds.origin.x = Double(group.x)
                entry.bounds.origin.y = Double(group.y)
                entry.bounds.size.width = (Double(rotated ? mode.height : mode.width) / scale).rounded()
                entry.bounds.size.height = (Double(rotated ? mode.width : mode.height) / scale).rounded()
                entry.fields.formUnion([.bounds, .pixels, .refresh, .scale, .rotation])
            }
            let modeCount = output.modes.count
            if modeCount > 0 {
                let modes = UnsafeMutablePointer<TKPMonitorMode>.allocate(capacity: modeCount)
                for (i, mode) in output.modes.enumerated() {
                    var record = TKPMonitorMode()
                    record.size = UInt32(MemoryLayout<TKPMonitorMode>.size)
                    record.identifier = modeIDs[modeKey(output, mode)]!
                    record.width = UInt32(mode.width)
                    record.height = UInt32(mode.height)
                    record.refreshRate = mode.refresh
                    record.preferred = mode.preferred
                    if entry.enabled && mode.current { entry.currentMode = record.identifier }
                    modes.advanced(by: i).initialize(to: record)
                }
                entry.modes = UnsafePointer(modes)
                entry.modeCount = modeCount
            }
            entries.advanced(by: index).initialize(to: entry)
            allCapabilities.formUnion(entry.capabilities)
        }
        let result = UnsafeMutablePointer<TKPMonitorSnapshot>.allocate(capacity: 1)
        var snapshot = TKPMonitorSnapshot()
        snapshot.size = UInt32(MemoryLayout<TKPMonitorSnapshot>.size)
        snapshot.revision = revision
        snapshot.capabilities = allCapabilities
        snapshot.monitors = UnsafePointer(entries)
        snapshot.count = count
        result.initialize(to: snapshot)
        out.pointee = UnsafePointer(result)
        return .success
    }

    func destroy(_ snapshot: UnsafePointer<TKPMonitorSnapshot>?) {
        guard let snapshot else { return }
        if let entries = snapshot.pointee.monitors {
            for i in 0..<snapshot.pointee.count {
                let entry = entries[i]
                if let name = entry.name { free(UnsafeMutablePointer(mutating: name)) }
                if let modes = entry.modes { UnsafeMutablePointer(mutating: modes).deallocate() }
            }
            UnsafeMutablePointer(mutating: entries).deallocate()
        }
        UnsafeMutablePointer(mutating: snapshot).deallocate()
    }

    private func output(_ id: UInt64, in state: MutterState) -> MutterOutput? {
        state.outputs.first { monitorIDs[$0.spec] == id }
    }

    private func makePlan(_ request: TKPMonitorRequest, state: MutterState) -> Result<MutterPlan, PlanFailure> {
        var plan = MutterPlan(state)
        var selectedPrimary: String?
        var excludedPrimary = Set<String>()
        let changes = UnsafeBufferPointer(start: request.configurations, count: request.configurationCount)
        for change in changes {
            guard let output = output(change.monitor, in: state), let i = plan.index(output.connector) else { return .failure(.stale) }
            guard capabilities(output, state: state).isSuperset(of: change.changes) else { return .failure(.unsupported) }
            if change.changes.contains(.configureMode) {
                guard let mode = output.modes.first(where: { modeIDs[modeKey(output, $0)] == change.mode }) else { return .failure(.stale) }
                plan.items[i].mode = mode.name
                if !change.changes.contains(.configureScale),
                   !mode.scales.contains(where: { abs($0 - plan.items[i].scale) < 0.0001 }) {
                    plan.items[i].scale = mode.preferredScale
                }
            }
            if change.changes.contains(.configurePosition) {
                guard let x = Int32(exactly: change.position.x), let y = Int32(exactly: change.position.y) else { return .failure(.invalid) }
                plan.items[i].x = x; plan.items[i].y = y
            }
            if change.changes.contains(.configureScale) { plan.items[i].scale = change.scale }
            if change.changes.contains(.configureRotation) { plan.items[i].transform = UInt32(change.rotation.rawValue) }
            if change.changes.contains(.configureEnabled) { plan.items[i].enabled = change.enabled }
            if change.changes.contains(.configureMirror) {
                if change.mirrorSource == 0 { plan.items[i].source = nil }
                else {
                    guard let source = self.output(change.mirrorSource, in: state), source.connector != output.connector else { return .failure(.stale) }
                    plan.items[i].source = source.connector
                }
            }
            if change.changes.contains(.configurePrimary) {
                if change.primary {
                    if selectedPrimary != nil { return .failure(.invalid) }
                    selectedPrimary = output.connector
                } else {
                    excludedPrimary.insert(output.connector)
                }
                plan.items[i].primary = change.primary
            }
        }
        // Resolve group membership and use matching hardware modes for mirrors.
        for i in plan.items.indices where plan.items[i].enabled {
            guard let source = plan.items[i].source else { continue }
            guard let root = plan.index(source), root != i, plan.items[root].enabled, plan.items[root].source == nil,
                  let rootMode = state.output(source)?.modes.first(where: { $0.name == plan.items[root].mode }),
                  let output = state.output(plan.items[i].connector) else { return .failure(.invalid) }
            let compatible = output.modes.filter { $0.width == rootMode.width && $0.height == rootMode.height &&
                $0.scales.contains { abs($0 - plan.items[root].scale) < 0.0001 } }
            guard let mode = compatible.first(where: { $0.name == plan.items[i].mode }) ??
                compatible.min(by: { abs($0.refresh - rootMode.refresh) < abs($1.refresh - rootMode.refresh) }) else { return .failure(.invalid) }
            plan.items[i].mode = mode.name
            plan.items[i].x = plan.items[root].x; plan.items[i].y = plan.items[root].y
            plan.items[i].scale = plan.items[root].scale
            plan.items[i].transform = plan.items[root].transform
            plan.items[i].primary = false
        }
        let roots = plan.items.indices.filter { plan.items[$0].enabled && plan.items[$0].source == nil }
        let eligible = roots.filter { !excludedPrimary.contains(plan.items[$0].connector) }
        guard let first = eligible.first else { return .failure(.invalid) }
        var primary = eligible.first(where: { plan.items[$0].primary }) ?? first
        if let selectedPrimary {
            guard let selected = plan.index(selectedPrimary), plan.items[selected].enabled else { return .failure(.invalid) }
            primary = plan.items[selected].source.flatMap(plan.index) ?? selected
            guard eligible.contains(primary) else { return .failure(.invalid) }
        }
        for i in plan.items.indices { plan.items[i].primary = i == primary }
        return .success(plan)
    }

    private enum PlanFailure: Error {
        case stale, invalid, unsupported
        var result: TKPMonitorResult {
            switch self { case .stale: return .stale; case .invalid: return .invalid; case .unsupported: return .unsupported }
        }
    }

    func configure(_ request: UnsafePointer<TKPMonitorRequest>?, transaction out: UnsafeMutablePointer<UInt64>?) -> TKPMonitorResult {
        guard let request, let out else { return .invalid }
        let value = request.pointee
        update(mutterFetch())
        guard let state else { return .unavailable }
        guard value.revision == revision else { return .stale }
        guard state.allowed else { return .denied }
        if value.operation == .confirm || value.operation == .rollback {
            guard transaction != 0, value.transaction == transaction else { return .stale }
            let result: TKPMonitorResult
            if value.operation == .rollback { result = restore() }
            else if transactionOwner != state.owner || applied?.matches(MutterPlan(state)) != true { result = .stale }
            else if value.persist { result = mutterSubmit(state, plan: MutterPlan(state), method: 2) }
            else { result = .success }
            if result == .success || result == .stale { clearTransaction() }
            update(mutterFetch())
            return result
        }
        if transaction != 0 && value.operation != .validate { return .unavailable }
        let desired: MutterPlan
        switch makePlan(value, state: state) {
        case .success(let plan): desired = plan
        case .failure(let error): return error.result
        }
        let validation = mutterSubmit(state, plan: desired, method: 0)
        guard validation == .success, value.operation != .validate else { return validation }
        let original = MutterPlan(state)
        let result = mutterSubmit(state, plan: desired, method: value.operation == .persistent ? 2 : 1)
        update(mutterFetch())
        guard result == .success else { return result }
        guard let actual = self.state, actual.owner == state.owner else { return .unavailable }
        let actualPlan = MutterPlan(actual)
        if value.operation == .persistent { return desired.matches(actualPlan) ? .success : .failed }
        saved = original
        applied = actualPlan
        transactionOwner = actual.owner
        guard desired.matches(actualPlan) else {
            _ = restore()
            clearTransaction()
            return .failed
        }
        transaction = identity()
        let duration = value.confirmationDuration > 0 ? value.confirmationDuration : 15
        guard core?.pointee.timerCreate(duration, false, { _ in mutterMonitorService.timeout() }, nil, &timer) == .success else {
            _ = restore()
            clearTransaction()
            return .failed
        }
        out.pointee = transaction
        return .success
    }

    private func restore() -> TKPMonitorResult {
        update(mutterFetch())
        guard let state, let saved, let applied else { return .unavailable }
        guard state.owner == transactionOwner, applied.matches(MutterPlan(state)) else { return .stale }
        let result = mutterSubmit(state, plan: saved, method: 1)
        update(mutterFetch())
        if result == .success, let actual = self.state, !saved.matches(MutterPlan(actual)) { return .failed }
        return result
    }

    private func clearTransaction() {
        if let timer { core?.pointee.timerCancel(timer) }
        timer = nil; transaction = 0; transactionOwner = nil
        saved = nil; applied = nil
    }

    fileprivate func timeout() {
        timer = nil
        _ = restore()
        clearTransaction()
        TKPBackendMonitorProviderChanged()
    }

    func shutdown() {
        if saved != nil { _ = restore() }
        clearTransaction()
        state = nil; monitorIDs.removeAll(); modeIDs.removeAll()
    }
}

private let mutterMonitorService = MutterMonitorService()

public func installMutterMonitorProvider(_ core: UnsafePointer<TKPInterface>) {
    mutterMonitorService.install(core)
    var provider = TKPBackendMonitorProvider(
        read: { mutterMonitorService.read($0) },
        destroy: { mutterMonitorService.destroy($0) },
        configure: { mutterMonitorService.configure($0, transaction: $1) },
        shutdown: { mutterMonitorService.shutdown() })
    TKPBackendSetMonitorProvider(&provider)
}
#endif
