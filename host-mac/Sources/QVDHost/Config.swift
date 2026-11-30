import Foundation

struct DisplayConfig: Codable, Equatable {
    var id: Int
    // Video
    var width: Int = 2560
    var height: Int = 1440
    var fps: Int = 60
    var codec: String = "hevc"       // "hevc" | "h264"
    var bitrateMbps: Double = 30
    var hiDPI: Bool = false          // macOS renders UI at 2x (logical size = width/2 x height/2)
    // Layout in VR
    var shape: String = "curved"     // "flat" | "curved"
    var widthM: Double = 1.2         // physical width of the screen in metres
    var distanceM: Double = 1.0
    var radiusM: Double = 1.0        // curvature radius for "curved"
    var yawDeg: Double = 0
    var pitchDeg: Double = 0
    var heightM: Double = 0

    /// Horizontal angle the screen covers as seen from the user. A curved screen's centre is distanceM away
    /// and it bends on a cylinder of radius radiusM whose axis is (distanceM - radiusM) in front of the user.
    var apparentWidthDeg: Double {
        guard shape == "curved" else { return 2 * atan(widthM / 2 / distanceM) * 180 / .pi }
        let r = max(radiusM, distanceM * AppConfig.minCurveRatio), half = widthM / 2 / r
        return 2 * atan2(r * sin(half), distanceM - r + r * cos(half)) * 180 / .pi
    }

    /// True when changing from `other` to `self` needs the encode pipeline to be rebuilt.
    func needsRebuild(from other: DisplayConfig) -> Bool {
        width != other.width || height != other.height || fps != other.fps ||
            codec != other.codec || bitrateMbps != other.bitrateMbps || hiDPI != other.hiDPI
    }
}

struct AppConfig: Codable, Equatable {
    var mode: String = "mirror"             // "extended" (virtual displays) | "mirror" (the Mac's main screen)
    var background: String = "passthrough"  // "passthrough" | "dark"
    var audioOutput: String = "mac"         // "mac" | "quest"
    var handInput: Bool = true              // hand tracking pointer on the Quest (pinch); off saves battery
    var settingsVersion: Int = 2            // bump to migrate saved settings
    var powerSave: Bool = false             // Quest: 72 Hz + power-savings CPU/GPU levels
    var laserAlways: Bool = false           // Quest: always draw the pointer laser (off: only on the top screen's upper half / UI)
    var sensorStream: Bool = false          // Quest streams head/controller/hand data
    var displays: [DisplayConfig] = AppConfig.defaultDisplays

    /// First-run layout: the mirrored Mac screen low in front (where the laptop is), one extended screen above it.
    static let defaultDisplays: [DisplayConfig] = {
        var mirror = DisplayConfig(id: 0)
        mirror.widthM = 1.4
        mirror.distanceM = 1.8
        mirror.radiusM = 1.8
        mirror.pitchDeg = -24
        var above = DisplayConfig(id: 1)
        above.width = 3200
        above.height = 1800
        above.widthM = 2.2
        above.distanceM = 1.6
        above.radiusM = 2.4
        above.pitchDeg = 13
        return [mirror, above]
    }()

    /// radiusM / distanceM must stay above 0.5 so the user is inside the curved screen's cylinder.
    static let minCurveRatio = 0.55

    init() {}

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        mode = try c.decodeIfPresent(String.self, forKey: .mode) ?? "mirror"
        background = try c.decodeIfPresent(String.self, forKey: .background) ?? "passthrough"
        audioOutput = try c.decodeIfPresent(String.self, forKey: .audioOutput) ?? "mac"
        handInput = try c.decodeIfPresent(Bool.self, forKey: .handInput) ?? true
        settingsVersion = try c.decodeIfPresent(Int.self, forKey: .settingsVersion) ?? 1
        if settingsVersion < 2 { handInput = true; settingsVersion = 2 }  // v2: pinch input on by default
        powerSave = try c.decodeIfPresent(Bool.self, forKey: .powerSave) ?? false
        laserAlways = try c.decodeIfPresent(Bool.self, forKey: .laserAlways) ?? false
        sensorStream = try c.decodeIfPresent(Bool.self, forKey: .sensorStream) ?? false
        displays = try c.decodeIfPresent([DisplayConfig].self, forKey: .displays) ?? AppConfig.defaultDisplays
    }

    static var fileURL: URL {
        let fm = FileManager.default
        let support = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        let dir = support.appendingPathComponent("NGHMVirtualDisplay", isDirectory: true)
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        let url = dir.appendingPathComponent("config.json")
        // Renamed from "QuestVirtualDisplay": carry the saved settings over once.
        let old = support.appendingPathComponent("QuestVirtualDisplay/config.json")
        if !fm.fileExists(atPath: url.path), fm.fileExists(atPath: old.path) { try? fm.copyItem(at: old, to: url) }
        return url
    }

    static func load() -> AppConfig {
        guard let data = try? Data(contentsOf: fileURL),
              let cfg = try? JSONDecoder().decode(AppConfig.self, from: data) else { return AppConfig() }
        return cfg.sanitized()
    }

    func save() {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        if let data = try? enc.encode(self) { try? data.write(to: Self.fileURL) }
    }

    /// What actually runs: in mirror mode display 0 shows the Mac's main screen at its own resolution;
    /// any further displays stay virtual extended displays.
    func effective() -> AppConfig {
        guard mode == "mirror" else { return self }
        var c = self
        if c.displays.isEmpty { c.displays = [DisplayConfig(id: 0)] }
        let (w, h) = MacScreen.mirrorSize()
        c.displays[0].width = w
        c.displays[0].height = h
        c.displays[0].hiDPI = false
        return c
    }

    /// Clamp values to what the pipeline supports.
    func sanitized() -> AppConfig {
        var c = self
        if c.displays.isEmpty { c.displays = [DisplayConfig(id: 0)] }
        c.displays = Array(c.displays.prefix(QVD.maxDisplays))
        for i in c.displays.indices {
            c.displays[i].id = i
            c.displays[i].width = max(640, min(7680, c.displays[i].width & ~1))
            c.displays[i].height = max(360, min(4320, c.displays[i].height & ~1))
            c.displays[i].fps = max(24, min(120, c.displays[i].fps))
            if c.displays[i].codec != "h264" { c.displays[i].codec = "hevc" }
            c.displays[i].bitrateMbps = max(2, min(200, c.displays[i].bitrateMbps))
            if c.displays[i].shape != "flat" { c.displays[i].shape = "curved" }
            c.displays[i].widthM = max(0.2, min(10, c.displays[i].widthM))
            c.displays[i].distanceM = max(0.3, min(10, c.displays[i].distanceM))
            c.displays[i].radiusM = max(c.displays[i].distanceM * Self.minCurveRatio, min(20, c.displays[i].radiusM))
        }
        if c.background != "dark" { c.background = "passthrough" }
        if c.mode != "mirror" { c.mode = "extended" }
        if c.audioOutput != "quest" { c.audioOutput = "mac" }
        return c
    }
}
