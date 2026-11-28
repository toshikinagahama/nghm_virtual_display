import CoreGraphics
import CoreMedia
import CoreVideo
import Foundation
import ScreenCaptureKit

/// Captures one display with ScreenCaptureKit and hands NV12 pixel buffers to `onFrame`.
final class ScreenCapture: NSObject, SCStreamOutput, SCStreamDelegate {
    private var stream: SCStream?
    private let queue: DispatchQueue
    private let onFrame: (CVPixelBuffer, UInt64) -> Void
    private(set) var running = false
    private var cfg: SCStreamConfiguration?

    init(label: String, onFrame: @escaping (CVPixelBuffer, UInt64) -> Void) {
        queue = DispatchQueue(label: "qvd.capture.\(label)", qos: .userInteractive)
        self.onFrame = onFrame
    }

    /// The virtual display can take a moment to show up in SCShareableContent, so retry.
    func start(displayID: CGDirectDisplayID, width: Int, height: Int, fps: Int, showsCursor: Bool = true) async throws {
        var scDisplay: SCDisplay?
        for _ in 0..<100 {  // up to 10 s: macOS can be slow to publish a new display
            let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
            scDisplay = content.displays.first { $0.displayID == displayID }
            if scDisplay != nil { break }
            try await Task.sleep(nanoseconds: 100_000_000)
        }
        guard let scDisplay else { throw QVDError("display \(displayID) not visible to ScreenCaptureKit") }

        let filter = SCContentFilter(display: scDisplay, excludingWindows: [])
        let cfg = SCStreamConfiguration()
        cfg.width = width
        cfg.height = height
        cfg.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(fps))
        cfg.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange  // NV12: encoder input without conversion
        cfg.colorSpaceName = CGColorSpace.itur_709
        cfg.queueDepth = 5
        cfg.showsCursor = showsCursor
        cfg.capturesAudio = false
        cfg.scalesToFit = false

        let stream = SCStream(filter: filter, configuration: cfg, delegate: self)
        try stream.addStreamOutput(self, type: .screen, sampleHandlerQueue: queue)
        try await stream.startCapture()
        self.stream = stream
        self.cfg = cfg
        running = true
    }

    /// The Quest draws the pointer itself when it can (lower latency), so leave it out of the video.
    func setShowsCursor(_ on: Bool) {
        guard let stream, let cfg, cfg.showsCursor != on else { return }
        cfg.showsCursor = on
        stream.updateConfiguration(cfg) { err in if let err { log("capture: cursor setting failed: \(err)") } }
    }

    func stop() {
        running = false
        guard let stream else { return }
        self.stream = nil
        stream.stopCapture { _ in }
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sb: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .screen, sb.isValid,
              let attachments = CMSampleBufferGetSampleAttachmentsArray(sb, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]],
              let statusRaw = attachments.first?[.status] as? Int,
              SCFrameStatus(rawValue: statusRaw) == .complete,
              let pb = CMSampleBufferGetImageBuffer(sb) else { return }
        // SCK only delivers frames when the screen changes; idle frames are skipped above.
        onFrame(pb, Clock.nowUs())
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) {
        running = false
        log("capture stopped: \(error.localizedDescription)")
    }
}

struct QVDError: Error, CustomStringConvertible {
    let description: String
    init(_ d: String) { description = d }
}
