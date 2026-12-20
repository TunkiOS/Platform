// swift-tools-version: 6.1
import PackageDescription

// The platform abstraction layer as a Swift package.
//
//   CTKP                the C contract's headers and the host-side loader
//   TunkiPlatform       the Swift layer over a platform library's table
//   TunkiPlatformSDL    the shared SDL3 platform library (enable the SDL trait)
//   TunkiPlatformLinux  the Linux platform library (enable the Linux trait)
//   TunkiPlatformDarwin the Darwin platform library (enable the Darwin trait)
//   TunkiPlatformPOSIX  the POSIX platform library, built as a dynamic library
//                       (libTunkiPlatformPOSIX.so, .dylib) for a loader to open
//
// `swift run tkp-swift-tests <path to the dynamic library>` runs the Swift
// tests against it; Scripts/test-platform.sh also runs the C ones.
let package = Package(
    name: "TunkiPlatform",
    platforms: [.macOS(.v13), .iOS(.v16)],
    products: [
        .library(name: "CTKP", targets: ["CTKP"]),
        .library(name: "TunkiPlatform", targets: ["TunkiPlatform"]),
        .library(name: "TunkiPlatformPOSIX", type: .dynamic, targets: ["TunkiPlatformPOSIX"]),
        .library(name: "TunkiPlatformSDL", type: .dynamic, targets: ["TunkiPlatformSDL"]),
        .library(name: "TunkiPlatformLinux", type: .dynamic, targets: ["TunkiPlatformLinux"]),
        .library(name: "TunkiPlatformDarwin", type: .dynamic, targets: ["TunkiPlatformDarwin"]),
    ],
    traits: [
        .trait(name: "Linux", description: "Linux desktop backend", enabledTraits: ["LinuxCore", "SDL", "DBus"]),
        .trait(name: "LinuxCore", description: "Linux headless core and POSIX services"),
        .trait(name: "SDL", description: "Shared native windows, display, audio and input via SDL3"),
        .trait(name: "DBus", description: "Linux desktop services via Swift DBus", enabledTraits: ["LinuxCore"]),
        .trait(name: "Darwin", description: "Darwin desktop backend", enabledTraits: ["DarwinSDL", "DarwinWiFi", "DarwinBluetooth", "DarwinDesktop", "DarwinSecrets"]),
        .trait(name: "DarwinCore", description: "Darwin POSIX loop and storage"),
        .trait(name: "DarwinSDL", description: "Darwin windowing, audio and input via SDL3", enabledTraits: ["DarwinCore", "SDL"]),
        .trait(name: "DarwinWiFi", description: "PureDarwin IO80211Family Wi-Fi", enabledTraits: ["DarwinCore"]),
        .trait(name: "DarwinBluetooth", description: "PureDarwin Bluetooth daemon XPC discovery", enabledTraits: ["DarwinCore"]),
        .trait(name: "DarwinDesktop", description: "Darwin appearance and power services", enabledTraits: ["DarwinCore"]),
        .trait(name: "DarwinSecrets", description: "Darwin keychain storage", enabledTraits: ["DarwinCore"]),
    ],
    dependencies: [
        .package(url: "https://github.com/PureSwift/Bluetooth.git", from: "8.2.1"),
        .package(url: "https://github.com/PureSwift/DBus.git", from: "0.3.3"),
    ],
    targets: [
        .target(
            name: "CTKP",
            path: ".",
            exclude: ["Backend", "Darwin", "Linux", "Posix", "Swift", "Tests", "Scripts", "cmake", "CMakeLists.txt", "Dockerfile", ".dockerignore", "README.md", "LICENSE", ".github"],
            sources: ["Loader"],
            publicHeadersPath: "include"
        ),
        .target(
            name: "TunkiPlatform",
            dependencies: ["CTKP", .product(name: "Bluetooth", package: "Bluetooth")],
            path: "Swift"
        ),
        .target(
            name: "TunkiPlatformPOSIX",
            path: "Posix",
            publicHeadersPath: ".",
            cSettings: [.headerSearchPath("../include"), .unsafeFlags(["-fvisibility=hidden"])]
        ),
        .systemLibrary(
            name: "CSDL3",
            path: "Backend/CSDL3",
            pkgConfig: "sdl3",
            providers: [.apt(["libsdl3-dev"]), .brew(["sdl3"])]
        ),
        .target(
            name: "TKPBackendCore",
            dependencies: ["CTKP", .target(name: "CSDL3", condition: .when(traits: ["SDL"]))],
            path: "Backend/Core",
            cSettings: [.define("TKP_SDL", .when(traits: ["SDL"]))],
            linkerSettings: [.linkedLibrary("dl", .when(platforms: [.linux, .android]))]
        ),
        .target(
            name: "TunkiPlatformSDL",
            dependencies: ["CTKP", "TKPBackendCore"],
            path: "Backend/SDL",
            sources: ["entry.c"],
            cSettings: [.define("TKP_SDL", .when(traits: ["SDL"]))]
        ),
        .target(
            name: "TKPLinuxCore",
            dependencies: ["CTKP", "TKPBackendCore"],
            path: "Linux/Core"
        ),
        .target(
            name: "TunkiPlatformLinux",
            dependencies: ["CTKP", "TKPLinuxCore", .product(name: "DBus", package: "DBus", condition: .when(traits: ["DBus"]))],
            path: "Linux/Swift"
        ),
        .target(
            name: "TunkiPlatformDarwin",
            dependencies: ["CTKP", "TKPBackendCore"],
            path: "Darwin",
            cSettings: [
                .headerSearchPath("../include"),
                .define("TKP_DARWIN_CORE", .when(platforms: [.macOS], traits: ["DarwinCore"])),
                .define("TKP_DARWIN_WIFI", .when(platforms: [.macOS], traits: ["DarwinWiFi"])),
                .define("TKP_DARWIN_BLUETOOTH", .when(platforms: [.macOS], traits: ["DarwinBluetooth"])),
                .define("TKP_DARWIN_DESKTOP", .when(platforms: [.macOS], traits: ["DarwinDesktop"])),
                .define("TKP_DARWIN_SECRETS", .when(platforms: [.macOS], traits: ["DarwinSecrets"])),
                .unsafeFlags(["-fblocks"], .when(platforms: [.macOS], traits: ["DarwinBluetooth"])),
                .unsafeFlags(["-fvisibility=hidden"]),
            ],
            linkerSettings: [
                .unsafeFlags(["-Xlinker", "-exported_symbol", "-Xlinker", "_TKPGetInterface"], .when(platforms: [.macOS])),
                .linkedFramework("CoreFoundation", .when(platforms: [.macOS], traits: ["DarwinDesktop"])),
                .linkedFramework("IOKit", .when(platforms: [.macOS], traits: ["DarwinDesktop"])),
                .linkedFramework("CoreFoundation", .when(platforms: [.macOS], traits: ["DarwinSecrets"])),
                .linkedFramework("Security", .when(platforms: [.macOS], traits: ["DarwinSecrets"])),
            ]
        ),
        .executableTarget(
            name: "tkp-swift-tests",
            dependencies: ["TunkiPlatform"],
            path: "Tests/SwiftRunner"
        ),
    ],
    swiftLanguageModes: [.v5]
)
