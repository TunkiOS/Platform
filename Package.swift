// swift-tools-version: 6.1
import PackageDescription

// The platform abstraction layer as a Swift package.
//
//   CTKP                the C contract's headers and the host-side loader
//   TunkiPlatform       the Swift layer over a platform library's table
//   TunkiPlatformSDL    the shared SDL3 platform library (enable the SDL trait)
//   TunkiPlatformLinux  the Linux platform library (enable the Linux trait)
//   TunkiPlatformAndroid the Android platform library (enable the Android trait)
//   TunkiPlatformChromeOS the ChromeOS platform library (enable the ChromeOS trait)
//   TunkiPlatformDarwin the Darwin platform library (enable the Darwin trait)
//   TunkiPlatformPOSIX  the POSIX platform library, built as a dynamic library
//                       (libTunkiPlatformPOSIX.so, .dylib) for a loader to open
//   TKPMetalCompiler    Metal source to a library, which the Metal extension
//                       opens when a program passes it source
//
// `swift run tkp-swift-tests <path to the dynamic library>` runs the Swift
// tests against it; Scripts/test-platform.sh also runs the C ones.
// Java and Android Native have their own deployment/version constraints. Keep
// their graph out of ordinary desktop and WebAssembly package resolutions.
// Scripts/build-android.sh sets TKP_ANDROID when cross-building this provider.
let androidBuild = Context.environment["TKP_ANDROID"] == "1"
let package = Package(
    name: "TunkiPlatform",
    platforms: [.macOS(.v13), .iOS(.v16)],
    products: [
        .library(name: "CTKP", targets: ["CTKP"]),
        .library(name: "TunkiPlatform", targets: ["TunkiPlatform"]),
        .library(name: "TunkiPlatformPOSIX", type: .dynamic, targets: ["TunkiPlatformPOSIX"]),
        .library(name: "TunkiPlatformSDL", type: .dynamic, targets: ["TunkiPlatformSDL"]),
        .library(name: "TunkiPlatformLinux", type: .dynamic, targets: ["TunkiPlatformLinux"]),
        .library(name: "TunkiPlatformAndroid", type: .dynamic, targets: ["TunkiPlatformAndroid"]),
        .library(name: "TunkiPlatformChromeOS", type: .dynamic, targets: ["TunkiPlatformChromeOS"]),
        .library(name: "TunkiPlatformDarwin", type: .dynamic, targets: ["TunkiPlatformDarwin"]),
        .library(name: "TKPMetalCompiler", type: .dynamic, targets: ["TKPMetalCompiler"]),
    ],
    traits: [
        .trait(name: "Linux", description: "Linux desktop backend", enabledTraits: ["LinuxCore", "SDL", "DBus", "MediaLibrary"]),
        .trait(name: "ChromeOS", description: "Native ChromeOS/openFyde backend", enabledTraits: ["LinuxCore", "SDL", "DBus", "MediaLibrary"]),
        .trait(name: "FileAccess", description: "Shared authorized filesystem access"),
        .trait(name: "MediaLibrary", description: "Shared persistent media catalog", enabledTraits: ["FileAccess"]),
        .trait(name: "MediaJPEG", description: "Swift JPEG thumbnail decoding", enabledTraits: ["MediaLibrary"]),
        .trait(name: "MediaPNG", description: "PNG thumbnail decoding through libpng", enabledTraits: ["MediaLibrary"]),
        .trait(name: "MediaFFmpeg", description: "Audio/video metadata and thumbnails through FFmpeg", enabledTraits: ["MediaLibrary"]),
        .trait(name: "MediaTags", description: "Native audio tag editing through TagLib", enabledTraits: ["MediaFFmpeg"]),
        .trait(name: "ChromeOSCrostini", description: "ChromeOS guest file broker", enabledTraits: ["ChromeOS"]),
        .trait(name: "LinuxCore", description: "Linux headless core and POSIX services"),
        .trait(name: "KScreenMonitorConfiguration", description: "KDE Plasma monitor configuration through libkscreen 6", enabledTraits: ["LinuxCore", "SDL"]),
        .trait(name: "MutterDisplayConfig", description: "GNOME Mutter display configuration over D-Bus", enabledTraits: ["SDL", "DBus"]),
        .trait(name: "WaylandOutputManagement", description: "Native Wayland output management protocol"),
        .trait(name: "XRandR", description: "Native X11 monitor configuration", enabledTraits: ["SDL"]),
        .trait(name: "SDL", description: "Shared native windows, display, audio and input via SDL3"),
        .trait(name: "DBus", description: "Linux-derived platform services via Swift DBus", enabledTraits: ["LinuxCore"]),
        .trait(name: "Android", description: "Android application PAL", enabledTraits: ["AndroidCore", "AndroidWiFi", "AndroidBluetooth", "AndroidMedia", "AndroidServices", "AndroidLibrary"]),
        .trait(name: "AndroidCore", description: "Native Android Activity, display, window and input integration"),
        .trait(name: "AndroidWiFi", description: "Android Wi-Fi via SwiftJava", enabledTraits: ["AndroidCore"]),
        .trait(name: "AndroidBluetooth", description: "Android Bluetooth via SwiftJava", enabledTraits: ["AndroidCore"]),
        .trait(name: "AndroidMedia", description: "Android NDK audio and media", enabledTraits: ["AndroidCore"]),
        .trait(name: "AndroidFiles", description: "Android SAF document and URI grants", enabledTraits: ["AndroidServices"]),
        .trait(name: "AndroidLibrary", description: "Android MediaStore and Photo Picker catalog", enabledTraits: ["AndroidFiles"]),
        .trait(name: "AndroidServices", description: "Android system services", enabledTraits: ["AndroidCore"]),
        .trait(name: "Darwin", description: "Darwin desktop backend", enabledTraits: ["DarwinCore", "DarwinWiFi", "DarwinBluetooth", "DarwinDesktop", "DarwinSecrets", "MediaLibrary"]),
        .trait(name: "DarwinWayland", description: "Direct Wayland client for the PureDarwin desktop", enabledTraits: ["DarwinCore"]),
        .trait(name: "DarwinCore", description: "Darwin POSIX loop and storage"),
        .trait(name: "DarwinWiFi", description: "PureDarwin IO80211Family Wi-Fi", enabledTraits: ["DarwinCore"]),
        .trait(name: "DarwinBluetooth", description: "PureDarwin Bluetooth daemon XPC discovery", enabledTraits: ["DarwinCore"]),
        .trait(name: "DarwinDesktop", description: "Darwin appearance and power services", enabledTraits: ["DarwinCore"]),
        .trait(name: "DarwinSecrets", description: "Darwin keychain storage", enabledTraits: ["DarwinCore"]),
    ],
    dependencies: [
        .package(url: "https://github.com/PureSwift/Bluetooth.git", from: "8.2.2", traits: ["DisableCoreBluetoothInterop"]),
        .package(url: "https://github.com/PureSwift/DBus.git", from: "0.3.3"),
        .package(url: "https://github.com/PureSwift/SQLite.git", exact: "0.2.3"),
        .package(url: "https://github.com/PureSwift/swift-jpeg.git", exact: "0.1.1"),
    ],
    targets: [
        .target(
            name: "CTKP",
            path: ".",
            exclude: ["Android", "Backend", "Darwin", "Linux", "ChromeOS", "Metal", "Posix", "Swift", "Tests", "Scripts", "cmake", "CMakeLists.txt", "Dockerfile", ".dockerignore", "README.md", "LICENSE", ".github"],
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
        .target(
            name: "TKPMetalCompiler",
            dependencies: ["CTKP"],
            path: "Metal/Compiler",
            linkerSettings: [.unsafeFlags(["-Xlinker", "-z", "-Xlinker", "nodelete"], .when(platforms: [.linux]))]
        ),
        .systemLibrary(
            name: "CTKPSDL3",
            path: "Backend/CSDL3",
            pkgConfig: "sdl3",
            providers: [.apt(["libsdl3-dev"]), .brew(["sdl3"])]
        ),
        .systemLibrary(name: "CXRandR", path: "Backend/CXRandR", pkgConfig: "xrandr",
                       providers: [.apt(["libxrandr-dev", "libx11-dev"])]),
        .target(
            name: "TKPBackendCore",
            dependencies: ["CTKP", .target(name: "CTKPSDL3", condition: .when(traits: ["SDL"])),
                           .target(name: "CXRandR", condition: .when(platforms: [.linux], traits: ["XRandR"])),
                           .target(name: "CWayland", condition: .when(platforms: [.linux], traits: ["WaylandOutputManagement"]))],
            path: "Backend/Core",
            cSettings: [.define("TKP_SDL", .when(traits: ["SDL"])),
                        .define("TKP_XRANDR", .when(platforms: [.linux], traits: ["XRandR"])),
                        .define("TKP_WLR", .when(platforms: [.linux], traits: ["WaylandOutputManagement"])),
                        .define("TKP_SERVICE_MONITORS", .when(platforms: [.linux], traits: ["MutterDisplayConfig"])),
                        .define("TKP_SERVICE_MONITORS", .when(platforms: [.linux], traits: ["KScreenMonitorConfiguration"]))],
            linkerSettings: [.linkedLibrary("X11", .when(platforms: [.linux], traits: ["XRandR"])),
                             .linkedLibrary("dl", .when(platforms: [.linux, .android]))]
        ),
        .systemLibrary(name: "CWayland", path: "Backend/CWayland", pkgConfig: "wayland-client",
                       providers: [.apt(["libwayland-dev"])]),
        .systemLibrary(name: "CXKBCommon", path: "Backend/CXKBCommon", pkgConfig: "xkbcommon",
                       providers: [.apt(["libxkbcommon-dev"]), .brew(["libxkbcommon"])]),
        .target(
            name: "TKPPosixBackendCore",
            dependencies: ["CTKP", .target(name: "CWayland", condition: .when(traits: ["DarwinWayland"])),
                           .target(name: "CXKBCommon", condition: .when(traits: ["DarwinWayland"]))],
            path: "Backend/PosixCore",
            cSettings: [.define("TKP_WAYLAND", .when(traits: ["DarwinWayland"])),
                        .define("TKP_WLR", .when(traits: ["WaylandOutputManagement"]))],
            linkerSettings: [.linkedLibrary("m", .when(platforms: [.linux], traits: ["DarwinWayland"]))]
        ),
        .target(
            name: "TunkiPlatformSDL",
            dependencies: ["CTKP", "TKPBackendCore"],
            path: "Backend/SDL",
            sources: ["entry.c"],
            cSettings: [.define("TKP_SDL", .when(traits: ["SDL"]))]
        ),
        .target(name: "TKPFileOS", path: "Backend/FileOS"),
        .systemLibrary(name: "CFilePNG", path: "Backend/CFilePNG", pkgConfig: "libpng",
                       providers: [.apt(["libpng-dev"]), .brew(["libpng"])]),
        .systemLibrary(name: "CFileFFmpeg", path: "Backend/CFileFFmpeg", pkgConfig: "libavformat",
                       providers: [.apt(["libavformat-dev", "libavcodec-dev", "libavutil-dev", "libswscale-dev"]), .brew(["ffmpeg"])]),
        .systemLibrary(name: "CFileTagLib", path: "Backend/CFileTagLib", pkgConfig: "taglib_c",
                       providers: [.apt(["libtagc0-dev"]), .brew(["taglib"])]),
        .target(
            name: "TKPFileMedia",
            dependencies: [
                .target(name: "CFilePNG", condition: .when(traits: ["MediaPNG"])),
                .target(name: "CFileFFmpeg", condition: .when(traits: ["MediaFFmpeg"])),
                .target(name: "CFileTagLib", condition: .when(traits: ["MediaTags"])),
            ],
            path: "Backend/FileMedia",
            cSettings: [
                .define("TKP_MEDIA_PNG", .when(traits: ["MediaPNG"])),
                .define("TKP_MEDIA_FFMPEG", .when(traits: ["MediaFFmpeg"])),
                .define("TKP_MEDIA_TAGS", .when(traits: ["MediaTags"])),
            ],
            linkerSettings: [
                .linkedLibrary("avformat", .when(traits: ["MediaFFmpeg"])),
                .linkedLibrary("avcodec", .when(traits: ["MediaFFmpeg"])),
                .linkedLibrary("avutil", .when(traits: ["MediaFFmpeg"])),
                .linkedLibrary("swscale", .when(traits: ["MediaFFmpeg"])),
            ]
        ),
        .target(
            name: "TKPFileCatalog",
            dependencies: ["CTKP", .target(name: "TKPFileMedia", condition: .when(traits: ["MediaLibrary"])), .target(name: "TKPFileOS", condition: .when(traits: ["FileAccess"])), .target(name: "CTKPSDL3", condition: .when(platforms: [.linux], traits: ["SDL"])), .product(name: "SQLite", package: "SQLite", condition: .when(traits: ["FileAccess"])), .product(name: "JPEG", package: "swift-jpeg", condition: .when(traits: ["MediaJPEG"]))],
            path: "Backend/FileCatalog"
        ),
        .systemLibrary(name: "CQt6Screen", path: "Backend/CQt6Screen", pkgConfig: "Qt6Gui",
                       providers: [.apt(["qt6-base-dev", "libkscreen-dev", "libkscreen-bin", "qt6-wayland"])]),
        .target(
            name: "TKPKScreen",
            dependencies: ["CTKP", "TKPBackendCore", .target(name: "CQt6Screen", condition: .when(platforms: [.linux], traits: ["KScreenMonitorConfiguration"]))],
            path: "Backend/KScreen",
            cxxSettings: [.define("TKP_KSCREEN", .when(platforms: [.linux], traits: ["KScreenMonitorConfiguration"]))],
            linkerSettings: [.linkedLibrary("KF6Screen", .when(platforms: [.linux], traits: ["KScreenMonitorConfiguration"])),
                             .linkedLibrary("Qt6DBus", .when(platforms: [.linux], traits: ["KScreenMonitorConfiguration"]))]
        ),
        .target(
            name: "TKPLinuxCore",
            dependencies: ["CTKP", "TKPBackendCore"],
            path: "Linux/Core"
        ),
        .target(
            name: "TKPLinuxDBus",
            dependencies: ["CTKP", .target(name: "TKPBackendCore", condition: .when(traits: ["MutterDisplayConfig"])), .product(name: "DBus", package: "DBus", condition: .when(traits: ["DBus"])), .target(name: "TKPFileCatalog", condition: .when(traits: ["FileAccess"]))],
            path: "Linux/DBus"
        ),
        .target(
            name: "TunkiPlatformLinux",
            dependencies: ["CTKP", "TKPLinuxCore", "TKPLinuxDBus", .target(name: "TKPKScreen", condition: .when(platforms: [.linux], traits: ["KScreenMonitorConfiguration"])), .product(name: "DBus", package: "DBus", condition: .when(traits: ["DBus"])), .target(name: "TKPFileCatalog", condition: .when(traits: ["FileAccess"]))],
            path: "Linux/Swift",
            // The Swift runtime and libdispatch keep process-lifetime metadata
            // and workers after PAL shutdown. Keep the ELF image resident when
            // a C host closes its loader handle.
            linkerSettings: [.unsafeFlags(["-Xlinker", "-z", "-Xlinker", "nodelete"], .when(platforms: [.linux]))]
        ),
        .target(
            name: "TKPAndroidCore",
            dependencies: ["CTKP", "TKPBackendCore"],
            path: "Android/Core",
            cSettings: [
                .define("TKP_ANDROID_CORE", .when(platforms: [.android], traits: ["AndroidCore"])),
                .define("TKP_ANDROID_MEDIA", .when(platforms: [.android], traits: ["AndroidMedia"])),
                .define("TKP_ANDROID_SERVICES", .when(platforms: [.android], traits: ["AndroidServices"])),
            ],
            linkerSettings: [
                .linkedLibrary("log", .when(platforms: [.android], traits: ["AndroidCore"])),
                .linkedLibrary("android", .when(platforms: [.android], traits: ["AndroidCore"])),
                .linkedLibrary("dl", .when(platforms: [.android], traits: ["AndroidCore"])),
                .linkedLibrary("aaudio", .when(platforms: [.android], traits: ["AndroidMedia"])),
                .linkedLibrary("mediandk", .when(platforms: [.android], traits: ["AndroidMedia"])),
            ]
        ),
        .target(
            name: "TunkiPlatformAndroid",
            dependencies: ["CTKP", "TKPAndroidCore"],
            path: "Android/Swift"
        ),
        .target(
            name: "TunkiPlatformChromeOS",
            dependencies: ["CTKP", "TKPLinuxCore", "TKPLinuxDBus", .target(name: "TKPKScreen", condition: .when(platforms: [.linux], traits: ["KScreenMonitorConfiguration"])), .product(name: "DBus", package: "DBus", condition: .when(traits: ["DBus"])), .target(name: "TKPFileCatalog", condition: .when(traits: ["FileAccess"]))],
            path: "ChromeOS/Swift",
            linkerSettings: [.unsafeFlags(["-Xlinker", "-z", "-Xlinker", "nodelete"], .when(platforms: [.linux]))]
        ),
        .target(
            name: "TunkiPlatformDarwin",
            dependencies: ["CTKP", "TKPPosixBackendCore", .target(name: "TKPFileCatalog", condition: .when(platforms: [.macOS], traits: ["FileAccess"]))],
            path: "Darwin",
            cSettings: [
                .headerSearchPath("../include"),
                .define("TKP_DARWIN_CORE", .when(platforms: [.macOS], traits: ["DarwinCore"])),
                .define("TKP_DARWIN_WIFI", .when(platforms: [.macOS], traits: ["DarwinWiFi"])),
                .define("TKP_DARWIN_BLUETOOTH", .when(platforms: [.macOS], traits: ["DarwinBluetooth"])),
                .define("TKP_DARWIN_DESKTOP", .when(platforms: [.macOS], traits: ["DarwinDesktop"])),
                .define("TKP_DARWIN_SECRETS", .when(platforms: [.macOS], traits: ["DarwinSecrets"])),
                .define("TKP_DARWIN_FILES", .when(platforms: [.macOS], traits: ["FileAccess"])),
                .define("TKP_DARWIN_MEDIA_LIBRARY", .when(platforms: [.macOS], traits: ["MediaLibrary"])),
                .unsafeFlags(["-fblocks"], .when(platforms: [.macOS], traits: ["DarwinBluetooth"])),
                .unsafeFlags(["-fvisibility=hidden"]),
            ],
            linkerSettings: [
                .unsafeFlags(["-Xlinker", "-exported_symbol", "-Xlinker", "_TKPGetInterface"], .when(platforms: [.macOS])),
                .linkedFramework("CoreFoundation", .when(platforms: [.macOS], traits: ["DarwinDesktop", "DarwinBluetooth"])),
                .linkedFramework("IOKit", .when(platforms: [.macOS], traits: ["DarwinDesktop"])),
                .linkedFramework("CoreFoundation", .when(platforms: [.macOS], traits: ["DarwinSecrets"])),
                .linkedFramework("Security", .when(platforms: [.macOS], traits: ["DarwinSecrets"])),
            ]
        ),
        .executableTarget(
            name: "tkp-file-catalog-tests",
            dependencies: ["CTKP", "TKPBackendCore", "TKPFileCatalog"],
            path: "Tests/FileCatalog"
        ),
        .executableTarget(
            name: "tkp-bluetooth-tests",
            dependencies: ["TKPLinuxDBus"],
            path: "Tests/Bluetooth"
        ),
        .executableTarget(
            name: "tkp-swift-tests",
            dependencies: ["TunkiPlatform"],
            path: "Tests/SwiftRunner"
        ),
    ],
    swiftLanguageModes: [.v5],
    cxxLanguageStandard: .cxx17
)

if androidBuild {
    // The Android provider is a C ABI library, so it needs neither the
    // consumer's Bluetooth package nor the Linux/Darwin providers. SwiftJava's
    // macro dependencies currently resolve a different SwiftSyntax release.
    let keep: Set<String> = ["CTKP", "TunkiPlatformPOSIX", "TKPBackendCore", "TKPAndroidCore", "TunkiPlatformAndroid"]
    package.targets.removeAll { !keep.contains($0.name) }
    package.products.removeAll { !keep.contains($0.name) }
    package.dependencies.removeAll()
    if let core = package.targets.first(where: { $0.name == "TKPBackendCore" }) {
        core.dependencies = ["CTKP"]
        core.cSettings = []
    }
    if let local = Context.environment["TKP_SWIFT_JAVA_PATH"] {
        package.dependencies.append(.package(name: "swift-java", path: local))
    } else {
        package.dependencies.append(.package(url: "https://github.com/swiftlang/swift-java.git", revision: "ae8e7d7a9193b97021586fc8077791dd1626ad9b"))
    }
    if let local = Context.environment["TKP_ANDROID_NATIVE_PATH"] {
        package.dependencies.append(.package(name: "swift-android-native", path: local))
    } else {
        package.dependencies.append(.package(url: "https://github.com/swift-android-sdk/swift-android-native.git", from: "2.1.2"))
    }
    if let target = package.targets.first(where: { $0.name == "TunkiPlatformAndroid" }) {
        target.dependencies.append(contentsOf: [
            .product(name: "SwiftJavaStatic", package: "swift-java", condition: .when(platforms: [.android], traits: ["AndroidCore"])),
            .product(name: "AndroidContext", package: "swift-android-native", condition: .when(platforms: [.android], traits: ["AndroidCore"])),
            .product(name: "AndroidLogging", package: "swift-android-native", condition: .when(platforms: [.android], traits: ["AndroidCore"])),
            .product(name: "AndroidHardware", package: "swift-android-native", condition: .when(platforms: [.android], traits: ["AndroidServices"])),
        ])
    }
}

// The production CMake build selects exactly one provider and asks SwiftPM
// to compile its Swift dependency graph into the canonical dynamic product.
// Automatic/static library products (including SwiftJavaStatic) are linked
// into that product; the separately named development products stay intact
// in ordinary SwiftPM builds.
if let selected = Context.environment["TKP_CMAKE_PROVIDER"] {
    let providers = ["ChromeOS": "TunkiPlatformChromeOS", "Linux": "TunkiPlatformLinux", "Android": "TunkiPlatformAndroid", "Darwin": "TunkiPlatformDarwin", "POSIX": "TunkiPlatformPOSIX"]
    if let target = providers[selected], package.targets.contains(where: { $0.name == target }) {
        package.products.removeAll { $0.name == "TunkiPlatform" }
        package.products.append(.library(name: "TunkiPlatform", type: .dynamic, targets: [target]))
        if selected == "Android", let map = Context.environment["TKP_ANDROID_EXPORT_MAP"],
           let provider = package.targets.first(where: { $0.name == target }) {
            // Apply the ELF export map to the Android target only, excluding host macros.
            provider.linkerSettings = (provider.linkerSettings ?? []) + [
                .unsafeFlags(["-Xlinker", "--version-script=" + map, "-Xlinker", "--undefined-version"], .when(platforms: [.android]))
            ]
        }
    }
}
