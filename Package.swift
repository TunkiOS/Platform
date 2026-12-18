// swift-tools-version: 6.0
import PackageDescription

// The platform abstraction layer as a Swift package.
//
//   CTKP                the C contract's headers and the host-side loader
//   TunkiPlatform       the Swift layer over a platform library's table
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
    ],
    dependencies: [
        .package(url: "https://github.com/PureSwift/Bluetooth.git", from: "8.2.1"),
    ],
    targets: [
        .target(
            name: "CTKP",
            path: ".",
            exclude: ["Posix", "Swift", "Tests", "Scripts", "cmake", "CMakeLists.txt", "README.md", "LICENSE", ".github"],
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
        .executableTarget(
            name: "tkp-swift-tests",
            dependencies: ["TunkiPlatform"],
            path: "Tests/SwiftRunner"
        ),
    ],
    swiftLanguageModes: [.v5]
)
