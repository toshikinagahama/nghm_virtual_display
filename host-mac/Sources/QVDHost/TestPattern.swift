import CoreVideo
import Foundation

/// Synthetic 60 fps moving content, used instead of screen capture to measure worst-case load.
final class TestPattern {
    private let timer: DispatchSourceTimer
    private var pool: CVPixelBufferPool?
    private var frame = 0

    init(width: Int, height: Int, fps: Int, seed: Int, onFrame: @escaping (CVPixelBuffer, UInt64) -> Void) {
        let attrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            kCVPixelBufferWidthKey: width, kCVPixelBufferHeightKey: height,
            kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary,
        ]
        CVPixelBufferPoolCreate(nil, nil, attrs as CFDictionary, &pool)
        timer = DispatchSource.makeTimerSource(queue: DispatchQueue(label: "qvd.testpattern.\(seed)", qos: .userInteractive))
        timer.schedule(deadline: .now(), repeating: 1.0 / Double(fps), leeway: .milliseconds(1))
        timer.setEventHandler { [weak self] in
            guard let self, let pool = self.pool else { return }
            var pb: CVPixelBuffer?
            guard CVPixelBufferPoolCreatePixelBuffer(nil, pool, &pb) == kCVReturnSuccess, let pb else { return }
            self.draw(pb, seed: seed)
            onFrame(pb, Clock.nowUs())
        }
        timer.resume()
    }

    deinit { timer.cancel() }

    /// Scrolling text-like stripes plus a moving block: lots of fine detail like a code editor being scrolled.
    private func draw(_ pb: CVPixelBuffer, seed: Int) {
        frame += 1
        CVPixelBufferLockBaseAddress(pb, [])
        defer { CVPixelBufferUnlockBaseAddress(pb, []) }
        let w = CVPixelBufferGetWidthOfPlane(pb, 0), h = CVPixelBufferGetHeightOfPlane(pb, 0)
        let y = CVPixelBufferGetBaseAddressOfPlane(pb, 0)!.assumingMemoryBound(to: UInt8.self)
        let ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0)
        let scroll = frame * 4
        for row in 0..<h {
            let line = (row + scroll) / 18          // "text line" index
            let inGlyph = (row + scroll) % 18 < 12
            let p = y + row * ys
            if !inGlyph { memset(p, 30, w); continue }
            // pseudo-random glyph widths per line
            var x = 0
            var r = UInt32(truncatingIfNeeded: line &* 2_654_435_761 &+ seed)
            while x < w {
                r = r &* 1_103_515_245 &+ 12345
                let len = Int(r >> 26) + 2
                let on = (r >> 20) & 1 == 1
                memset(p + x, on ? 220 : 30, min(len, w - x))
                x += len
            }
        }
        // moving bright block
        let bx = (frame * 12) % max(1, w - 200), by = (frame * 5) % max(1, h - 200)
        for row in by..<(by + 200) { memset(y + row * ys + bx, 255, 200) }
        let uv = CVPixelBufferGetBaseAddressOfPlane(pb, 1)!
        memset(uv, 128, CVPixelBufferGetBytesPerRowOfPlane(pb, 1) * CVPixelBufferGetHeightOfPlane(pb, 1))
    }
}
