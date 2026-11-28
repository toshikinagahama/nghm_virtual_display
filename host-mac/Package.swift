// swift-tools-version:5.9
import PackageDescription

let package = Package(
    name: "QVDHost",
    platforms: [.macOS(.v14)],
    targets: [
        // Declarations for the private CGVirtualDisplay API in CoreGraphics.
        .target(name: "CGVirtualDisplayBridge", path: "Sources/CGVirtualDisplayBridge"),
        .executableTarget(
            name: "qvd-host",
            dependencies: ["CGVirtualDisplayBridge"],
            path: "Sources/QVDHost",
            linkerSettings: [
                .linkedFramework("CoreGraphics"),
                .linkedFramework("ScreenCaptureKit"),
                .linkedFramework("VideoToolbox"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("Network"),
            ]
        ),
    ]
)
