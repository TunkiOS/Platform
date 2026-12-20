#if DBus && FileAccess
import CTKP
import DBus
import Foundation
import TKPFileCatalog

private let portalName = "org.freedesktop.portal.Desktop"
private let portalPath = DBusObjectPath(rawValue: "/org/freedesktop/portal/desktop")!

/// Shared XDG file-selection broker for Linux and Linux-derived environments.
public final class FilePortal: @unchecked Sendable {
    private let jobs = ServiceJobs()
    public init() {}

    public func shutdown() { jobs.cancelAll() }

    public func pick(_ request: NativePickerRequest, completion: @escaping (TKPAccessResult, [String]) -> Void) {
        // Only fall back when the broker is absent. A denial or cancel from the
        // broker is authoritative and must not cause another dialog.
        let present = query(.session) { connection in
            let name = DBusBusName(rawValue: portalName)!
            if (try? await connection.getNameOwner(name)) == nil { _ = try await connection.startServiceByName(name) }
            return true
        } == true
        guard present else {
            #if SDL
            showSDLFilePicker(request, completion: completion)
            #else
            completion(.unavailable, [])
            #endif
            return
        }
        let directory = request.kind == .directory
        let save = request.kind == .save
        let title = request.title ?? (save ? "Save" : "Open")
        var types = request.types
        switch request.kind {
        case .photo: types.append("image/*")
        case .video: types.append("video/*")
        case .visualMedia: types.append(contentsOf: ["image/*", "video/*"])
        case .audio: types.append("audio/*")
        default: break
        }
        var options: [String: Argument] = [:]
        if save {
            if let name = request.name { options["current_name"] = .string(name) }
        } else {
            options["directory"] = .boolean(directory)
            options["multiple"] = .boolean(request.multiple)
        }
        if !directory && !types.isEmpty {
            let items: [Argument] = types.map { type in
                let pattern = type.contains("/") ? Argument.uint32(1) : .uint32(0)
                let filter = Argument.struct(.init([pattern, .string(type)])!)
                return .struct(.init([.string(type), .array(.init(type: DBusSignature(rawValue: "(us)")!.first!, [filter])!)])!)
            }
            options["filters"] = .array(.init(type: DBusSignature(rawValue: "(sa(us))")!.first!, items)!)
        }
        let configuration = options
        jobs.start {
            do {
                let result = try await withConnection(.session) { connection in
                    let destination = DBusBusName(rawValue: portalName)!
                    let owner = try await connection.getNameOwner(destination)
                    let token = "tkp_" + UUID().uuidString.replacingOccurrences(of: "-", with: "")
                    guard let unique = await connection.uniqueName?.rawValue else { throw ServiceError.unavailable }
                    let sender = unique.dropFirst().replacingOccurrences(of: ".", with: "_")
                    let path = DBusObjectPath(rawValue: "/org/freedesktop/portal/desktop/request/\(sender)/\(token)")!
                    let signals = try await connection.signals(interface: DBusInterface(rawValue: "org.freedesktop.portal.Request")!,
                                                               member: DBusMember(rawValue: "Response"), path: path, sender: owner)
                    var options = configuration
                    options["handle_token"] = .string(token)
                    let chooser = Endpoint(portalName, portalPath, "org.freedesktop.portal.FileChooser")
                    let reply = try await chooser.call(connection, save ? "SaveFile" : "OpenFile",
                                                       [.string(""), .string(title), .properties(options)])
                    guard reply.first?.path == path else { throw ServiceError.unavailable }
                    for await signal in signals {
                        try Task.checkCancellation()
                        guard signal.sender == owner, let code = signal.arguments.first?.integer else { continue }
                        if code == 1 { return (TKPAccessResult.canceled, [String]()) }
                        guard code == 0 else { return (TKPAccessResult.denied, [String]()) }
                        let urls = signal.arguments.dropFirst().first?.properties["uris"]?.array.compactMap(\.text) ?? []
                        return (urls.isEmpty ? TKPAccessResult.canceled : .success, urls)
                    }
                    throw ServiceError.unavailable
                }
                completion(result.0, result.1)
            } catch is CancellationError { completion(.canceled, []) }
            catch { completion(.unavailable, []) }
        }
    }

    public func openURL(_ url: String) -> TKPStatus {
        let result = query(.session) { connection in
            let endpoint = Endpoint(portalName, portalPath, "org.freedesktop.portal.OpenURI")
            let reply = try await endpoint.call(connection, "OpenURI", [.string(""), .string(url), .properties([:])])
            return reply.first?.path != nil
        }
        return result == true ? .success : .unavailable
    }
}
#endif
