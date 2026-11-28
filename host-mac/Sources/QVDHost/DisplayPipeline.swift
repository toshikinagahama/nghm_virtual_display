import CoreGraphics
import CoreVideo
import Foundation

/// virtual display -> ScreenCaptureKit -> HW encoder -> server, for one screen.
final class DisplayPipeline {
    /// `id` may change when an earlier display is removed (the pipeline keeps running).
    private(set) var config: DisplayConfig
    let stats = DisplayStats()
    private weak var server: QVDServer?
    private var virtualDisplay: VirtualDisplay?
    private var capture: ScreenCapture?
    private var testPattern: TestPattern?
    private var encoder: VideoEncoder?
    private var dumpHandle: FileHandle?

    private let stateLock = NSLock()
    private var lastPixelBuffer: CVPixelBuffer?
    private var waitingForKeyframe = true

    var channel: UInt8 { UInt8(config.id) }
    var displayID: UInt32? { mirrorDisplayID ?? virtualDisplay?.displayID }
    /// When set, capture this existing display (mirroring) instead of creating a virtual one.
    private let mirrorDisplayID: CGDirectDisplayID?
    /// Leave the pointer out of the video (the Quest overlays it from CURSOR messages).
    var hideCursor = false {
        didSet { if hideCursor != oldValue { capture?.setShowsCursor(!hideCursor); requestKeyframe() } }
    }

    init(config: DisplayConfig, server: QVDServer, dumpDir: URL?, mirror: CGDirectDisplayID? = nil) {
        self.config = config
        self.mirrorDisplayID = mirror
        self.server = server
        if let dumpDir {
            let url = dumpDir.appendingPathComponent("display\(config.id).\(config.codec == "h264" ? "h264" : "h265")")
            FileManager.default.createFile(atPath: url.path, contents: nil)
            dumpHandle = try? FileHandle(forWritingTo: url)
            log("dumping display \(config.id) to \(url.path)")
        }
    }

    func start() async throws {
        let sourceID: CGDirectDisplayID
        if let mirrorDisplayID {
            sourceID = mirrorDisplayID
            log("display \(config.id): mirroring Mac display \(mirrorDisplayID) at \(config.width)x\(config.height)")
        } else {
            guard let vd = VirtualDisplay(index: config.id, pixelWidth: config.width, pixelHeight: config.height,
                                          fps: config.fps, hiDPI: config.hiDPI) else {
                throw QVDError("could not create virtual display \(config.id)")
            }
            virtualDisplay = vd
            sourceID = vd.displayID
        }

        encoder = try VideoEncoder(width: config.width, height: config.height, fps: config.fps,
                                   bitrateMbps: config.bitrateMbps, hevc: config.codec != "h264") { [weak self] f in
            self?.onEncoded(f)
        }
        log("display \(config.id): encoder \(config.codec) \(config.bitrateMbps)Mbps lowLatencyRC=\(encoder!.lowLatency)")

        let cap = ScreenCapture(label: "\(config.id)") { [weak self] pb, t in
            guard let self, self.testPattern == nil else { return }
            self.stats.onCapture()
            self.stateLock.lock(); self.lastPixelBuffer = pb; self.stateLock.unlock()
            self.encoder?.encode(pb, captureUs: t)
        }
        try await cap.start(displayID: sourceID, width: config.width, height: config.height, fps: config.fps, showsCursor: !hideCursor)
        capture = cap
    }

    /// Replace screen capture with synthetic moving content (load test), or go back to capture.
    func setTestPattern(_ on: Bool) {
        if on, testPattern == nil {
            testPattern = TestPattern(width: config.width, height: config.height, fps: config.fps, seed: config.id) { [weak self] pb, t in
                guard let self else { return }
                self.stats.onCapture()
                self.stateLock.lock(); self.lastPixelBuffer = pb; self.stateLock.unlock()
                self.encoder?.encode(pb, captureUs: t)
            }
        } else if !on {
            testPattern = nil
        }
    }

    func update(layoutFrom c: DisplayConfig) { config = c }

    func stop() {
        testPattern = nil
        capture?.stop()
        capture = nil
        encoder?.invalidate()
        encoder = nil
        virtualDisplay = nil  // releasing removes the display from macOS
        stateLock.lock(); lastPixelBuffer = nil; stateLock.unlock()
        try? dumpHandle?.close()
    }

    /// Next frame is a keyframe. Screen content may be static (SCK sends nothing), so re-encode the last frame now.
    func requestKeyframe() {
        stateLock.lock(); waitingForKeyframe = true; let pb = lastPixelBuffer; stateLock.unlock()
        encoder?.requestKeyframe()
        if let pb { encoder?.encode(pb, captureUs: Clock.nowUs()) }
    }

    private func onEncoded(_ f: EncodedFrame) {
        stats.onEncode(f)
        if let dumpHandle {
            if let ps = f.parameterSets { dumpHandle.write(ps) }
            dumpHandle.write(f.data)
        }
        guard let server, server.isConnected else { return }

        stateLock.lock()
        if waitingForKeyframe && !f.isKeyframe { stateLock.unlock(); stats.onDrop(); return }
        if !f.isKeyframe && server.pendingBytes > QVDServer.maxPendingBytes {
            // Link is backed up: skip frames, then resync with a keyframe once it drains.
            waitingForKeyframe = true
            stateLock.unlock()
            stats.onDrop()
            encoder?.requestKeyframe()
            return
        }
        if f.isKeyframe { waitingForKeyframe = false }
        stateLock.unlock()

        if let ps = f.parameterSets { server.send(.videoCodec, channel: channel, payload: ps) }
        var payload = Data(capacity: 12 + f.data.count)
        payload.appendLE(f.captureUs)
        payload.appendLE(f.isKeyframe ? QVD.frameFlagKeyframe : 0)
        payload.append(f.data)
        if server.send(.videoFrame, channel: channel, payload: payload) {
            stats.onSent(bytes: payload.count + QVD.headerSize)
        }
    }
}
