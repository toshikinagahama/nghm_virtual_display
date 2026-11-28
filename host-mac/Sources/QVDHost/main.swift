import AppKit
import CoreGraphics
import Foundation

private let logFormatter: DateFormatter = {
    let f = DateFormatter()
    f.dateFormat = "HH:mm:ss.SSS"
    return f
}()

/// ~/Library/Logs/QuestVirtualDisplay/host.log (rewritten each launch); "ログを開く" in the menu opens it.
let logFileURL: URL = {
    let dir = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Logs/QuestVirtualDisplay")
    try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    return dir.appendingPathComponent("host.log")
}()
private let logFile: FileHandle? = {
    FileManager.default.createFile(atPath: logFileURL.path, contents: nil)
    return try? FileHandle(forWritingTo: logFileURL)
}()
private let logLock = NSLock()

func log(_ msg: String) {
    let line = Data("\(logFormatter.string(from: Date())) \(msg)\n".utf8)
    logLock.lock()
    FileHandle.standardError.write(line)
    logFile?.write(line)
    logLock.unlock()
}

nonisolated(unsafe) var appKeepAlive: Any?
nonisolated(unsafe) var appKeepAlive2: Any?

/// Launched as "Quest Virtual Display.app": menu bar UI + plug-and-play adb; otherwise the CLI below.
let runningAsApp = Bundle.main.bundlePath.hasSuffix(".app")
if runningAsApp {
    let nsApp = NSApplication.shared
    nsApp.setActivationPolicy(.accessory)  // menu bar only, no Dock icon
    let adb = AdbWatcher(port: QVD.defaultPort)
    let menu = MenuBarController(adb: adb)
    adb.start()
    log("Quest Virtual Display (menu bar app)")
    if !CGPreflightScreenCaptureAccess() {
        log("Screen Recording permission missing: requesting it")
        CGRequestScreenCaptureAccess()
        menu.showPermissionNeeded()
    } else {
        let host = App(config: AppConfig.load(), port: QVD.defaultPort, dumpDir: nil, persist: true)
        Task { @MainActor in
            do {
                try await host.start(dashboardPort: QVD.dashboardPort)
                menu.attach(host)
            } catch {
                log("startup failed: \(error)")
            }
        }
        signal(SIGTERM, SIG_IGN)
        let term = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
        term.setEventHandler { host.shutdown(); exit(0) }
        term.resume()
        appKeepAlive = (host, term)
    }
    appKeepAlive2 = (adb, menu)
    nsApp.run()
}


let usage = """
usage: qvd-host [options]
  --port N            Quest connection port (default \(QVD.defaultPort))
  --dashboard-port N  dashboard port (default \(QVD.dashboardPort)), 0 disables it
  --displays N        number of displays (1-\(QVD.maxDisplays)) for this run, not saved
  --res WxH           resolution of every display for this run, not saved
  --codec hevc|h264   codec for this run
  --dump DIR          also write each encoded stream to DIR/displayN.h265 (check with ffplay)
  --duration SEC      exit after SEC seconds and print stats (self-test)
"""

var port = QVD.defaultPort
var dashboardPort: UInt16? = QVD.dashboardPort
var overrideCount: Int?
var overrideRes: (Int, Int)?
var overrideCodec: String?
var dumpDir: URL?
var duration: Double?

var args = CommandLine.arguments.dropFirst().makeIterator()
while let a = args.next() {
    func value() -> String {
        guard let v = args.next() else { print(usage); exit(2) }
        return v
    }
    switch a {
    case "--port": port = UInt16(value()) ?? port
    case "--dashboard-port": let p = UInt16(value()) ?? 0; dashboardPort = p == 0 ? nil : p
    case "--displays": overrideCount = Int(value())
    case "--res":
        let p = value().lowercased().split(separator: "x").compactMap { Int($0) }
        guard p.count == 2 else { print(usage); exit(2) }
        overrideRes = (p[0], p[1])
    case "--codec": overrideCodec = value()
    case "--dump":
        dumpDir = URL(fileURLWithPath: value(), isDirectory: true)
        try? FileManager.default.createDirectory(at: dumpDir!, withIntermediateDirectories: true)
    case "--duration": duration = Double(value())
    case "-h", "--help": print(usage); exit(0)
    default: print("unknown option \(a)\n\(usage)"); exit(2)
    }
}

// Screen Recording permission is granted to the terminal app that runs this binary.
if !CGPreflightScreenCaptureAccess() {
    log("Screen Recording permission is required. Allow it for your terminal in System Settings > Privacy & Security > Screen Recording, then restart the terminal.")
    CGRequestScreenCaptureAccess()
    exit(1)
}

var config = AppConfig.load()
let persist = overrideCount == nil && overrideRes == nil && overrideCodec == nil
if let n = overrideCount {
    let count = max(1, min(QVD.maxDisplays, n))
    config.displays = (0..<count).map { i in i < config.displays.count ? config.displays[i] : DisplayConfig(id: i) }
}
for i in config.displays.indices {
    if let (w, h) = overrideRes { config.displays[i].width = w; config.displays[i].height = h }
    if let c = overrideCodec { config.displays[i].codec = c }
}
config = config.sanitized()

let app = App(config: config, port: port, dumpDir: dumpDir, persist: persist)

signal(SIGINT, SIG_IGN)
let sigint = DispatchSource.makeSignalSource(signal: SIGINT, queue: .main)
sigint.setEventHandler {
    log("shutting down")
    app.shutdown()  // un-mute the Mac if we muted it
    exit(0)  // virtual displays disappear with the process
}
sigint.resume()
signal(SIGTERM, SIG_IGN)
let sigterm = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
sigterm.setEventHandler {
    app.shutdown()
    exit(0)
}
sigterm.resume()

Task { @MainActor in
    do {
        try await app.start(dashboardPort: dashboardPort)
    } catch {
        log("startup failed: \(error)")
        exit(1)
    }
    if let duration {
        DispatchQueue.main.asyncAfter(deadline: .now() + duration) {
            let data = (try? JSONSerialization.data(withJSONObject: app.lastSnapshot, options: [.prettyPrinted, .sortedKeys])) ?? Data()
            print(String(decoding: data, as: UTF8.self))
            exit(0)
        }
    }
}

RunLoop.main.run()
