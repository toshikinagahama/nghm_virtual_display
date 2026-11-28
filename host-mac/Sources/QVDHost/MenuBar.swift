import AppKit
import ServiceManagement

/// Menu bar UI used when the host runs as "Quest Virtual Display.app".
final class MenuBarController: NSObject, NSMenuDelegate {
    private let statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    private let menu = NSMenu()
    private var app: App?
    private let adb: AdbWatcher
    private var timer: Timer?

    private let statusLine = NSMenuItem(title: "起動中…", action: nil, keyEquivalent: "")
    private let detailLine = NSMenuItem(title: "", action: nil, keyEquivalent: "")
    private let adbLine = NSMenuItem(title: "", action: nil, keyEquivalent: "")
    private let permissionItem = NSMenuItem(title: "画面収録を許可してから再起動…", action: #selector(openPermission), keyEquivalent: "")
    private let modeExtended = NSMenuItem(title: "拡張ディスプレイ", action: #selector(setExtended), keyEquivalent: "")
    private let modeMirror = NSMenuItem(title: "ミラーリング（Macの画面は消灯）", action: #selector(setMirror), keyEquivalent: "")
    private let audioMac = NSMenuItem(title: "PCのスピーカー", action: #selector(setAudioMac), keyEquivalent: "")
    private let audioQuest = NSMenuItem(title: "Quest", action: #selector(setAudioQuest), keyEquivalent: "")
    private let loginItem = NSMenuItem(title: "ログイン時に起動", action: #selector(toggleLogin), keyEquivalent: "")

    init(adb: AdbWatcher) {
        self.adb = adb
        super.init()
        if let b = statusItem.button {
            b.image = NSImage(systemSymbolName: "visionpro", accessibilityDescription: "Quest Virtual Display")
                ?? NSImage(systemSymbolName: "eyeglasses", accessibilityDescription: "Quest Virtual Display")
            b.imagePosition = .imageLeading
        }
        for i in [statusLine, detailLine, adbLine] { i.isEnabled = false }
        menu.addItem(statusLine)
        menu.addItem(detailLine)
        menu.addItem(adbLine)
        menu.addItem(permissionItem)
        menu.addItem(.separator())
        menu.addItem(item("ダッシュボードを開く", #selector(openDashboard), "d"))
        menu.addItem(item("画面を正面に戻す", #selector(recenter), "r"))
        let modeMenu = NSMenu()
        modeMenu.addItem(modeExtended)
        modeMenu.addItem(modeMirror)
        let mode = NSMenuItem(title: "表示", action: nil, keyEquivalent: "")
        mode.submenu = modeMenu
        menu.addItem(mode)
        let audioMenu = NSMenu()
        audioMenu.addItem(audioMac)
        audioMenu.addItem(audioQuest)
        let audio = NSMenuItem(title: "音声", action: nil, keyEquivalent: "")
        audio.submenu = audioMenu
        menu.addItem(audio)
        menu.addItem(.separator())
        menu.addItem(loginItem)
        menu.addItem(item("ログを開く", #selector(openLog), ""))
        menu.addItem(.separator())
        menu.addItem(item("終了", #selector(quit), "q"))
        for i in [permissionItem, modeExtended, modeMirror, audioMac, audioQuest, loginItem] { i.target = self }
        menu.delegate = self
        statusItem.menu = menu
        permissionItem.isHidden = true
        timer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in self?.refresh() }
        refresh()
    }

    private func item(_ title: String, _ sel: Selector, _ key: String) -> NSMenuItem {
        let i = NSMenuItem(title: title, action: sel, keyEquivalent: key)
        i.target = self
        return i
    }

    func attach(_ app: App) { self.app = app; refresh() }

    func showPermissionNeeded() {
        permissionItem.isHidden = false
        statusLine.title = "画面収録の許可が必要です"
        statusItem.button?.title = " !"
    }

    func menuWillOpen(_ menu: NSMenu) { refresh() }

    private func refresh() {
        adbLine.title = adb.status
        loginItem.state = SMAppService.mainApp.status == .enabled ? .on : .off
        guard let app else { return }
        let s = app.lastSnapshot
        let connected = (s["connected"] as? Bool) ?? false
        let displays = (s["displays"] as? [[String: Any]]) ?? []
        let fps = displays.compactMap { $0["sendFps"] as? Double }.max() ?? 0
        let lat = displays.compactMap { $0["latencyMs"] as? Double }.max()
        if connected {
            var t = "Quest: 接続中 · 画面\(displays.count)枚"
            if fps > 0.5 { t += " · \(Int(fps.rounded()))fps" }
            if let lat { t += " · 遅延\(Int(lat.rounded()))ms" }
            statusLine.title = t
            statusItem.button?.title = fps > 0.5 ? " \(Int(fps.rounded()))" : ""
        } else {
            statusLine.title = "Quest: 未接続"
            statusItem.button?.title = ""
        }
        if let c = s["client"] as? [String: Any], let bat = c["batteryPct"] as? Int, bat >= 0 {
            let charging = (c["charging"] as? Bool) ?? false
            detailLine.title = "Questの電池 \(bat)%\(charging ? "（充電中）" : "")"
            detailLine.isHidden = false
        } else {
            detailLine.isHidden = true
        }
        let cfg = app.config
        modeExtended.state = cfg.mode == "extended" ? .on : .off
        modeMirror.state = cfg.mode == "mirror" ? .on : .off
        audioMac.state = cfg.audioOutput == "quest" ? .off : .on
        audioQuest.state = cfg.audioOutput == "quest" ? .on : .off
    }

    private func change(_ f: @escaping (inout AppConfig) -> Void) {
        guard let app else { return }
        var c = app.config
        f(&c)
        Task { @MainActor in await app.apply(c) }
    }

    @objc private func openDashboard() { NSWorkspace.shared.open(URL(string: "http://127.0.0.1:\(QVD.dashboardPort)")!) }
    @objc private func recenter() { app?.server.send(.recenter, payload: Data()) }
    @objc private func setExtended() { change { $0.mode = "extended" } }
    @objc private func setMirror() { change { $0.mode = "mirror" } }
    @objc private func setAudioMac() { change { $0.audioOutput = "mac" } }
    @objc private func setAudioQuest() { change { $0.audioOutput = "quest" } }
    @objc private func openLog() { NSWorkspace.shared.open(logFileURL) }

    @objc private func toggleLogin() {
        do {
            if SMAppService.mainApp.status == .enabled { try SMAppService.mainApp.unregister() }
            else { try SMAppService.mainApp.register() }
        } catch {
            log("login item: \(error)")
        }
        refresh()
    }

    @objc private func openPermission() {
        NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture")!)
        // After the user flips the switch the app must be relaunched; offer to do it.
        let alert = NSAlert()
        alert.messageText = "画面収録を許可したら「再起動」を押してください"
        alert.addButton(withTitle: "再起動")
        alert.addButton(withTitle: "あとで")
        NSApp.activate(ignoringOtherApps: true)
        if alert.runModal() == .alertFirstButtonReturn { relaunch() }
    }

    private func relaunch() {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/open")
        p.arguments = ["-n", Bundle.main.bundlePath]
        try? p.run()
        quit()
    }

    @objc private func quit() {
        app?.shutdown()
        NSApp.terminate(nil)
    }
}
