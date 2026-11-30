import Foundation

/// Owns the pipelines and glues server, dashboard and stats together. All state lives on the main queue.
final class App {
    private(set) var config: AppConfig
    private var pipelines: [DisplayPipeline] = []
    let server: QVDServer
    let dashboard = DashboardServer()
    private let sysmon = SystemMonitor()
    private let dumpDir: URL?
    private let persist: Bool

    private var hello: [String: Any]?
    private var clientStats: [String: Any]?
    private var sensors: [String: Any] = [:]
    private var sensorRate = 0, sensorCount = 0
    private var lastRoll = Date()
    private var applying = false
    private(set) var lastSnapshot: [String: Any] = [:]
    private var ticker: DispatchSourceTimer?
    private var audio: AudioCapture?
    private var audioStarting = false
    private var audioBytes = 0
    private lazy var cursor = CursorTracker(server: server)
    /// The connected Quest draws the pointer itself (HELLO cursorOverlay).
    private var cursorOverlay = false

    init(config: AppConfig, port: UInt16, dumpDir: URL?, persist: Bool) {
        self.config = config
        self.dumpDir = dumpDir
        self.persist = persist
        server = QVDServer(port: port)
    }

    func start(dashboardPort: UInt16?) async throws {
        server.onConnect = { [weak self] in DispatchQueue.main.async { self?.clientConnected() } }
        server.onDisconnect = { [weak self] in
            DispatchQueue.main.async { self?.hello = nil; self?.clientStats = nil; self?.updateAudio(); self?.updateBlank(); self?.setCursorOverlay(false) }
        }
        server.onMessage = { [weak self] m in self?.handle(m) }
        try server.start()
        if let dashboardPort {
            dashboard.handler = { [weak self] req in
                guard let self else { return (500, "text/plain", Data()) }
                return DispatchQueue.main.sync { self.route(req) }
            }
            try dashboard.start(port: dashboardPort)
        }
        await rebuild(all: config.effective().displays.map(\.id))
        let t = DispatchSource.makeTimerSource(queue: .main)
        t.schedule(deadline: .now() + 1, repeating: 1)
        t.setEventHandler { [weak self] in self?.tick() }
        t.resume()
        ticker = t
    }

    // MARK: config

    func apply(_ newConfig: AppConfig) async {
        let new = newConfig.sanitized()
        let old = config
        config = new
        if persist { new.save() }
        let oldEff = old.effective(), newEff = new.effective()
        var changed: [Int] = []
        if old.mode != new.mode {
            // Switching extended <-> mirror: tear everything down and start over.
            changed = Array(newEff.displays.indices)
            await rebuild(all: [], trimTo: 0)
        } else {
            for d in newEff.displays {
                if d.id >= oldEff.displays.count || d.needsRebuild(from: oldEff.displays[d.id]) { changed.append(d.id) }
            }
        }
        await rebuild(all: changed, trimTo: newEff.displays.count)
        sendConfig()
        updateAudio()
        updateBlank()
    }

    /// Mirroring turns the Mac's own screens off, but only while the Quest is actually connected.
    func updateBlank() {
        if config.mode == "mirror" && server.isConnected { ScreenBlanker.blank() } else { ScreenBlanker.restore() }
    }

    /// Recreate the given pipelines (and drop any beyond `trimTo`).
    private func rebuild(all ids: [Int], trimTo: Int? = nil) async {
        applying = true
        defer { applying = false }
        if let trimTo, trimTo < pipelines.count {
            for p in pipelines[trimTo...] { p.stop() }
            pipelines.removeLast(pipelines.count - trimTo)
        }
        for id in ids.sorted() {
            if id < pipelines.count { pipelines[id].stop() }
            let eff = config.effective()
            let p = DisplayPipeline(config: eff.displays[id], server: server, dumpDir: dumpDir,
                                    mirror: config.mode == "mirror" && id == 0 ? MacScreen.mainID : nil)
            if id < pipelines.count { pipelines[id] = p } else { pipelines.append(p) }
        }
        // Pipelines beyond the current list (display count increased) were appended above in order.
        for id in ids.sorted() {
            for attempt in 1...3 {
                do {
                    try await pipelines[id].start()
                    break
                } catch {
                    log("display \(id) failed to start (attempt \(attempt)): \(error)")
                    guard attempt < 3 else { break }
                    // Start over with a fresh virtual display.
                    pipelines[id].stop()
                    try? await Task.sleep(nanoseconds: 1_000_000_000)
                    let eff = config.effective()
                    guard id < eff.displays.count else { break }
                    pipelines[id] = DisplayPipeline(config: eff.displays[id], server: server, dumpDir: dumpDir,
                                                    mirror: config.mode == "mirror" && id == 0 ? MacScreen.mainID : nil)
                }
            }
            pipelines[id].requestKeyframe()
        }
        updateCursor()
    }

    private func setCursorOverlay(_ on: Bool) {
        cursorOverlay = on
        updateCursor()
    }

    /// Pointer goes as CURSOR messages (and out of the video) only to a Quest that can draw it.
    private func updateCursor() {
        for p in pipelines { p.hideCursor = cursorOverlay }
        if cursorOverlay {
            cursor.setTargets(pipelines.compactMap { p in
                p.displayID.map { CursorTracker.Target(channel: p.channel, displayID: $0, width: p.config.width, height: p.config.height) }
            })
            cursor.start()
        } else {
            cursor.stop()
        }
    }

    private func configJSON() -> [String: Any] {
        guard let data = try? JSONEncoder().encode(config.effective()),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return [:] }
        return obj
    }

    private func sendConfig() { server.sendJSON(.config, configJSON()) }

    private func clientConnected() {
        sendConfig()
        pipelines.forEach { $0.requestKeyframe() }
        updateAudio()
        updateBlank()
    }

    /// Stream system audio to the Quest (and silence the Mac) only while "quest" is selected and connected.
    func updateAudio() {
        let want = config.audioOutput == "quest" && server.isConnected
        if want, audio == nil, !audioStarting {
            audioStarting = true
            let cap = AudioCapture { [weak self] pcm, t in
                guard let self else { return }
                var payload = Data(capacity: 8 + pcm.count)
                payload.appendLE(t)
                payload.append(pcm)
                if self.server.send(.audio, payload: payload) { self.audioBytes += payload.count }
            }
            cap.onStopped = { [weak self, weak cap] in
                // Restart if this is still the live capture (e.g. its display was reconfigured).
                guard let self, let cap, self.audio === cap else { return }
                self.audio = nil
                self.updateAudio()
            }
            Task { @MainActor in
                do {
                    try await cap.start()
                    self.audio = cap
                    MacOutputMute.mute()
                } catch {
                    log("audio capture failed: \(error)")
                }
                self.audioStarting = false
                // The setting may have changed while starting.
                if !(self.config.audioOutput == "quest" && self.server.isConnected) { self.updateAudio() }
            }
        } else if !want, let a = audio {
            a.stop()
            audio = nil
            MacOutputMute.restore()
        }
    }

    func shutdown() {
        audio?.stop()
        MacOutputMute.restore()
        ScreenBlanker.restore()
    }

    // MARK: messages from Quest (server queue)

    private func handle(_ m: QVDServer.Message) {
        switch m.type {
        case .frameAck:
            guard m.payload.count >= 12, Int(m.channel) < pipelines.count else { return }
            let cap = m.payload.readLE(UInt64.self, at: 0)
            let dec = m.payload.readLE(UInt32.self, at: 8)
            DispatchQueue.main.async { if Int(m.channel) < self.pipelines.count { self.pipelines[Int(m.channel)].stats.onAck(captureUs: cap, decodeUs: dec) } }
        case .keyframeReq:
            DispatchQueue.main.async { if Int(m.channel) < self.pipelines.count { self.pipelines[Int(m.channel)].requestKeyframe() } }
        case .hello:
            let obj = try? JSONSerialization.jsonObject(with: m.payload) as? [String: Any]
            log("hello from Quest: \(String(decoding: m.payload, as: UTF8.self))")
            DispatchQueue.main.async { self.hello = obj; self.setCursorOverlay(obj?["cursorOverlay"] as? Bool ?? false) }
        case .stats:
            let obj = try? JSONSerialization.jsonObject(with: m.payload) as? [String: Any]
            DispatchQueue.main.async { self.clientStats = obj }
        case .log:
            log("[quest] \(String(decoding: m.payload, as: UTF8.self))")
        case .control:
            guard let obj = try? JSONSerialization.jsonObject(with: m.payload) as? [String: Any] else { return }
            log("control from Quest: \(String(decoding: m.payload, as: UTF8.self))")
            DispatchQueue.main.async { Task { @MainActor in await self.handleControl(obj) } }
        case .sensor:
            let parsed = Self.parseSensors(m.payload)
            DispatchQueue.main.async {
                for (k, v) in parsed.latest { self.sensors[k] = v }
                self.sensorCount += parsed.count
            }
        default:
            break
        }
    }

    private static func parseSensors(_ p: Data) -> (latest: [String: Any], count: Int) {
        guard p.count >= 2 else { return ([:], 0) }
        let count = Int(p.readLE(UInt16.self, at: 0))
        var off = 2
        var latest: [String: Any] = [:]
        for _ in 0..<count {
            guard off + 12 <= p.count else { break }
            let kind = p.readLE(UInt16.self, at: off)
            let n = Int(p.readLE(UInt16.self, at: off + 2))
            let ts = p.readLE(UInt64.self, at: off + 4)
            off += 12
            guard off + n * 4 <= p.count else { break }
            let values = (0..<n).map { p.readFloat(at: off + $0 * 4) }
            off += n * 4
            let name = QVD.SensorKind(rawValue: kind)?.name ?? "kind\(kind)"
            // Hand joints are large; the dashboard only needs a summary.
            latest[name] = n > 16 ? ["t": ts, "n": n] : ["t": ts, "v": values]
        }
        return (latest, count)
    }

    // MARK: control from the Quest settings panel / grab-and-move

    private func handleControl(_ o: [String: Any]) async {
        guard !applying, let op = o["op"] as? String else { return }
        var c = config
        let id = (o["id"] as? NSNumber)?.intValue ?? -1
        let valid = id >= 0 && id < c.displays.count
        func num(_ k: String) -> Double? { (o[k] as? NSNumber)?.doubleValue }
        switch op {
        case "layout" where valid:
            if let v = num("yawDeg") { c.displays[id].yawDeg = v }
            if let v = num("pitchDeg") { c.displays[id].pitchDeg = v }
            if let v = num("distanceM") { c.displays[id].distanceM = v }
            if let v = num("radiusM") { c.displays[id].radiusM = v }
            if let v = num("widthM") { c.displays[id].widthM = v }
            if let v = num("heightM") { c.displays[id].heightM = v }
        case "resolution" where valid && !(c.mode == "mirror" && id == 0):
            if let w = num("width"), let h = num("height") { c.displays[id].width = Int(w); c.displays[id].height = Int(h) }
        case "shape" where valid:
            c.displays[id].shape = (o["shape"] as? String) == "flat" ? "flat" : "curved"
        case "add" where c.displays.count < QVD.maxDisplays:
            var d = c.displays.last ?? DisplayConfig(id: 0)
            d.id = c.displays.count
            // Place it to the right of the last screen.
            d.yawDeg -= d.apparentWidthDeg + 2
            c.displays.append(d)
        case "remove" where valid && c.displays.count > 1 && !(c.mode == "mirror" && id == 0):
            await removeDisplay(id)
            return
        case "audio":
            c.audioOutput = (o["output"] as? String) == "quest" ? "quest" : "mac"
        case "sensors":
            c.sensorStream = (o["value"] as? Bool) ?? false
        case "powersave":
            c.powerSave = (o["value"] as? Bool) ?? false
        case "laser":
            c.laserAlways = (o["value"] as? Bool) ?? false
        case "mode":
            c.mode = (o["value"] as? String) == "mirror" ? "mirror" : "extended"
        case "hands":
            c.handInput = (o["value"] as? Bool) ?? false
        case "background":
            c.background = (o["value"] as? String) == "dark" ? "dark" : "passthrough"
        default:
            return
        }
        await apply(c)
    }

    /// Remove one display without disturbing the others: later pipelines keep running and just shift id.
    private func removeDisplay(_ id: Int) async {
        pipelines[id].stop()
        pipelines.remove(at: id)
        config.displays.remove(at: id)
        for i in config.displays.indices {
            config.displays[i].id = i
            pipelines[i].update(layoutFrom: config.displays[i])
        }
        config = config.sanitized()
        if persist { config.save() }
        sendConfig()
        pipelines.forEach { $0.requestKeyframe() }
    }

    // MARK: periodic

    private func tick() {
        let now = Date()
        let dt = now.timeIntervalSince(lastRoll)
        lastRoll = now
        pipelines.forEach { $0.stats.roll(seconds: dt) }
        sensorRate = Int(Double(sensorCount) / dt)
        sensorCount = 0
        var displays: [[String: Any]] = []
        for p in pipelines {
            var s = p.stats.snapshot
            s["id"] = p.config.id
            s["resolution"] = "\(p.config.width)x\(p.config.height)"
            s["codec"] = p.config.codec
            s["displayID"] = p.displayID ?? 0
            s["ppd"] = Self.pixelsPerDegree(p.config)
            displays.append(s)
        }
        lastSnapshot = [
            "connected": server.isConnected,
            "pendingKB": server.pendingBytes / 1024,
            "host": sysmon.sample(),
            "displays": displays,
            "client": clientStats ?? NSNull(),
            "hello": hello ?? NSNull(),
            "sensors": sensors,
            "sensorRate": sensorRate,
            "audio": ["output": config.audioOutput, "streaming": audio != nil, "kbps": Double(audioBytes) * 8 / dt / 1000],
        ]
        audioBytes = 0
        dashboard.broadcast(lastSnapshot)
        if server.isConnected { server.send(.ping, payload: { var d = Data(); d.appendLE(Clock.nowUs()); return d }()) }
    }

    /// Horizontal pixels per degree of view: compare with ~25 PPD of the Quest 3 panel.
    static func pixelsPerDegree(_ d: DisplayConfig) -> Double {
        let fovDeg = d.apparentWidthDeg
        return fovDeg > 0 ? Double(d.width) / fovDeg : 0
    }

    // MARK: dashboard routes (main queue)

    private func route(_ req: DashboardServer.Request) -> (status: Int, contentType: String, body: Data) {
        switch (req.method, req.path) {
        case ("GET", "/"), ("GET", "/index.html"):
            return (200, "text/html; charset=utf-8", Data(dashboardHTML.utf8))
        case ("GET", "/api/config"):
            return (200, "application/json", (try? JSONEncoder().encode(config)) ?? Data())
        case ("POST", "/api/config"):
            guard let cfg = try? JSONDecoder().decode(AppConfig.self, from: req.body) else {
                return (400, "text/plain", Data("invalid config".utf8))
            }
            if applying { return (409, "text/plain", Data("busy".utf8)) }
            Task { @MainActor in await self.apply(cfg) }
            return (200, "application/json", Data("{\"ok\":true}".utf8))
        case ("POST", "/api/testpattern"):
            let on = String(decoding: req.body, as: UTF8.self).contains("true")
            pipelines.forEach { $0.setTestPattern(on) }
            return (200, "application/json", Data("{\"ok\":true}".utf8))
        case ("POST", "/api/recenter"):
            server.send(.recenter, payload: Data())
            return (200, "application/json", Data("{\"ok\":true}".utf8))
        case ("POST", "/api/keyframe"):
            pipelines.forEach { $0.requestKeyframe() }
            return (200, "application/json", Data("{\"ok\":true}".utf8))
        default:
            return (404, "text/plain", Data("not found".utf8))
        }
    }
}
