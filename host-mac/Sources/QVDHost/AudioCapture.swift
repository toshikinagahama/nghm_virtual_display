import CoreMedia
import Foundation
import ScreenCaptureKit

/// Captures the Mac's system audio (all apps) and emits 48 kHz stereo s16le PCM chunks.
/// Works while the Mac's output is muted, so the Mac can stay silent when the Quest plays the sound.
final class AudioCapture: NSObject, SCStreamOutput, SCStreamDelegate {
    static let sampleRate = 48000
    private var stream: SCStream?
    private var chunks = 0
    private let queue = DispatchQueue(label: "qvd.audio", qos: .userInteractive)
    private let onChunk: (Data, UInt64) -> Void
    /// Called on the main queue when the stream dies on its own (e.g. its display went away).
    var onStopped: (() -> Void)?

    init(onChunk: @escaping (Data, UInt64) -> Void) { self.onChunk = onChunk }

    func start() async throws {
        let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
        // Bind to the Mac's main display: our virtual displays come and go, and the stream (audio included)
        // stops when its display disappears.
        guard let display = content.displays.first(where: { $0.displayID == CGMainDisplayID() }) ?? content.displays.first
        else { throw QVDError("no display for audio capture") }
        let cfg = SCStreamConfiguration()
        cfg.capturesAudio = true
        cfg.sampleRate = Self.sampleRate
        cfg.channelCount = 2
        cfg.excludesCurrentProcessAudio = true
        // Video is required by SCStream but unused: keep it tiny and slow.
        cfg.width = 2
        cfg.height = 2
        cfg.minimumFrameInterval = CMTime(value: 1, timescale: 1)
        let s = SCStream(filter: SCContentFilter(display: display, excludingWindows: []), configuration: cfg, delegate: self)
        try s.addStreamOutput(self, type: .audio, sampleHandlerQueue: queue)
        try await s.startCapture()
        stream = s
        log("audio capture started (48 kHz stereo, display \(display.displayID))")
    }

    func stream(_ s: SCStream, didStopWithError error: Error) {
        log("audio capture stopped unexpectedly: \(error)")
        DispatchQueue.main.async { [weak self] in
            guard let self, self.stream === s else { return }
            self.stream = nil
            self.onStopped?()
        }
    }

    func stop() {
        stream?.stopCapture { _ in }
        stream = nil
        log("audio capture stopped")
    }

    func stream(_ s: SCStream, didOutputSampleBuffer sb: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .audio, sb.isValid else { return }
        let t = Clock.nowUs()
        try? sb.withAudioBufferList { abl, _ in
            // SCK delivers Float32, usually non-interleaved (one buffer per channel).
            let buffers = Array(abl)
            guard let first = buffers.first, let p0 = first.mData else { return }
            var out = Data()
            if buffers.count >= 2, let p1 = buffers[1].mData {
                let n = Int(first.mDataByteSize) / 4
                let l = p0.assumingMemoryBound(to: Float.self), r = p1.assumingMemoryBound(to: Float.self)
                out.reserveCapacity(n * 4)
                for i in 0..<n {
                    out.appendLE(Self.s16(l[i]))
                    out.appendLE(Self.s16(r[i]))
                }
            } else {
                let ch = Int(first.mNumberChannels)
                let n = Int(first.mDataByteSize) / 4 / max(1, ch)
                let p = p0.assumingMemoryBound(to: Float.self)
                for i in 0..<n {
                    let l = p[i * ch], r = ch > 1 ? p[i * ch + 1] : l
                    out.appendLE(Self.s16(l))
                    out.appendLE(Self.s16(r))
                }
            }
            if self.chunks == 0 { log("audio: first chunk (\(out.count) bytes)") }
            self.chunks += 1
            onChunk(out, t)
        }
    }

    private static func s16(_ f: Float) -> Int16 { Int16(max(-1, min(1, f)) * 32767) }
}

/// Mutes / restores the Mac's default output so sound only comes out of the Quest.
enum MacOutputMute {
    private static var savedMuted: Bool?

    static func mute() {
        guard savedMuted == nil else { return }
        savedMuted = run("output muted of (get volume settings)").trimmingCharacters(in: .whitespacesAndNewlines) == "true"
        _ = run("set volume output muted true")
        log("Mac output muted (audio goes to the Quest)")
    }

    static func restore() {
        guard let was = savedMuted else { return }
        savedMuted = nil
        _ = run("set volume output muted \(was)")
        log("Mac output restored")
    }

    @discardableResult
    private static func run(_ script: String) -> String {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
        p.arguments = ["-e", script]
        let pipe = Pipe()
        p.standardOutput = pipe
        try? p.run()
        p.waitUntilExit()
        return String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
    }
}
