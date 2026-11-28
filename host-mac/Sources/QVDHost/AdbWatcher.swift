import Foundation

/// Plug-and-play: watches `adb devices`; when a Quest appears it sets up `adb reverse`, installs or updates
/// the bundled Quest app, and launches it.
final class AdbWatcher {
    private let adb: String?
    private let apk: URL?
    private let port: UInt16
    private let queue = DispatchQueue(label: "qvd.adb")
    private var timer: DispatchSourceTimer?
    private var ready: Set<String> = []
    private let lock = NSLock()
    private var _status = "adb: 確認中…"
    var status: String { lock.lock(); defer { lock.unlock() }; return _status }

    static let packageName = "dev.hama.qvd"

    init(port: UInt16) {
        self.port = port
        let fm = FileManager.default
        var candidates: [String] = []
        if let bundled = Bundle.main.resourceURL?.appendingPathComponent("adb").path { candidates.append(bundled) }
        candidates += [NSHomeDirectory() + "/Library/Android/sdk/platform-tools/adb", "/opt/homebrew/bin/adb", "/usr/local/bin/adb"]
        adb = candidates.first(where: { fm.isExecutableFile(atPath: $0) })
        if let res = Bundle.main.resourceURL?.appendingPathComponent("QuestVirtualDisplay.apk"), fm.fileExists(atPath: res.path) {
            apk = res
        } else {
            apk = nil
        }
    }

    func start() {
        guard let adb else { setStatus("adb が見つかりません"); log("adb not found"); return }
        log("adb: \(adb)\(apk != nil ? ", bundled Quest app found" : "")")
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now(), repeating: 2)
        t.setEventHandler { [weak self] in self?.poll() }
        t.resume()
        timer = t
    }

    private func setStatus(_ s: String) { lock.lock(); _status = s; lock.unlock() }

    @discardableResult
    private func run(_ args: [String], timeout: TimeInterval = 60) -> (code: Int32, out: String) {
        guard let adb else { return (-1, "") }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: adb)
        p.arguments = args
        let pipe = Pipe()
        p.standardOutput = pipe
        p.standardError = pipe
        do { try p.run() } catch { return (-1, "\(error)") }
        let deadline = Date().addingTimeInterval(timeout)
        while p.isRunning && Date() < deadline { usleep(20_000) }
        if p.isRunning { p.terminate() }
        let out = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        return (p.terminationStatus, out)
    }

    private func poll() {
        let out = run(["devices"], timeout: 10).out
        var present: [String: String] = [:]  // serial -> state
        for line in out.split(separator: "\n").dropFirst() {
            let parts = line.split(separator: "\t")
            if parts.count >= 2 { present[String(parts[0])] = String(parts[1]) }
        }
        ready = ready.filter { present[$0] == "device" }
        if present.isEmpty { setStatus("Quest: USBでつないでください"); return }
        for (serial, state) in present {
            switch state {
            case "unauthorized": setStatus("Questで「USBデバッグを許可」してください")
            case "device" where !ready.contains(serial): setup(serial)
            case "device": break
            default: setStatus("adb: \(state)")
            }
        }
    }

    private func setup(_ serial: String) {
        setStatus("Questを準備中…")
        log("adb: setting up \(serial)")
        let r = run(["-s", serial, "reverse", "tcp:\(port)", "tcp:\(port)"], timeout: 10)
        guard r.code == 0 else { setStatus("adb reverse に失敗"); log("adb reverse failed: \(r.out)"); return }

        if let apk {
            // Reinstall when the bundled app differs from what we last installed on this headset.
            let attrs = try? FileManager.default.attributesOfItem(atPath: apk.path)
            let stamp = "\((attrs?[.size] as? Int) ?? 0)-\(((attrs?[.modificationDate] as? Date) ?? .distantPast).timeIntervalSince1970)"
            let key = "installedApk.\(serial)"
            let installed = !run(["-s", serial, "shell", "pm", "path", Self.packageName], timeout: 10).out.isEmpty
            if !installed || UserDefaults.standard.string(forKey: key) != stamp {
                setStatus("Questにアプリをインストール中…")
                let ir = run(["-s", serial, "install", "-r", apk.path], timeout: 120)
                log("adb install: \(ir.out.trimmingCharacters(in: .whitespacesAndNewlines))")
                if ir.code == 0 { UserDefaults.standard.set(stamp, forKey: key) }
            }
        }
        run(["-s", serial, "shell", "am", "start", "-n", "\(Self.packageName)/android.app.NativeActivity"], timeout: 10)
        ready.insert(serial)
        setStatus("Quest: 接続済み")
    }
}
