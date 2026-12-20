#if MediaLibrary
import Foundation

/// Read XDG user directories as data rather than evaluating shell syntax.
public func standardMediaRoots() -> [String] {
    let home = FileManager.default.homeDirectoryForCurrentUser.path
    #if os(Linux)
    let keys = ["PICTURES", "MUSIC", "VIDEOS"]
    let config = ProcessInfo.processInfo.environment["XDG_CONFIG_HOME"] ?? joined(home, ".config")
    let path = joined(config, "user-dirs.dirs")
    var roots = ["PICTURES": joined(home, "Pictures"), "MUSIC": joined(home, "Music"), "VIDEOS": joined(home, "Videos")]
    if let contents = try? String(contentsOfFile: path, encoding: .utf8) {
        for line in contents.split(separator: "\n") {
            for key in keys {
                let prefix = "XDG_\(key)_DIR=\""
                guard line.hasPrefix(prefix), line.hasSuffix("\"") else { continue }
                var value = String(line.dropFirst(prefix.count).dropLast())
                if value.hasPrefix("$HOME/") { value = home + String(value.dropFirst(5)) }
                if value.hasPrefix("/"), value != home, !value.contains("$"), !value.contains("\\") { roots[key] = value }
            }
        }
    }
    return keys.compactMap { roots[$0] }
    #else
    return ["Pictures", "Music", "Movies"].map { joined(home, $0) }
    #endif
}
#endif
