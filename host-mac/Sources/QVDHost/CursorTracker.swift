import AppKit
import CoreGraphics
import Foundation

/// Sends the mouse pointer to the Quest separately from the video (capture runs with showsCursor = false),
/// so pointer movement doesn't wait for encode -> transfer -> decode.
final class CursorTracker {
    struct Target {
        let channel: UInt8
        let displayID: CGDirectDisplayID
        let width: Int, height: Int  // stream pixels
    }

    private weak var server: QVDServer?
    private let queue = DispatchQueue(label: "qvd.cursor", qos: .userInteractive)
    private var timer: DispatchSourceTimer?
    private var shapeTimer: DispatchSourceTimer?

    private let lock = NSLock()
    private var targets: [Target] = []
    // Pointer state last sent (queue only)
    private var lastChannel: Int = -1
    private var lastX = Int32.min, lastY = Int32.min
    // Shape (main thread)
    private var shapeKey: Int = 0
    private var sentShapeKey: Int = 0, sentShapeChannel: Int = -1
    private var cursorImage: CGImage?
    private var cursorSize = CGSize.zero, cursorHot = CGPoint.zero

    init(server: QVDServer) { self.server = server }

    func setTargets(_ t: [Target]) {
        lock.lock(); targets = t; lock.unlock()
        reset()
    }

    /// Resend everything (new connection or new displays).
    func reset() {
        queue.async { self.lastChannel = -1; self.lastX = .min; self.lastY = .min }
        DispatchQueue.main.async { self.sentShapeKey = 0; self.sentShapeChannel = -1 }
    }

    func start() {
        guard timer == nil else { return }
        let t = DispatchSource.makeTimerSource(flags: .strict, queue: queue)
        t.schedule(deadline: .now(), repeating: .microseconds(4167), leeway: .microseconds(500))  // 240 Hz
        t.setEventHandler { [weak self] in self?.poll() }
        t.resume()
        timer = t
        let s = DispatchSource.makeTimerSource(queue: .main)
        s.schedule(deadline: .now(), repeating: .milliseconds(50))
        s.setEventHandler { [weak self] in self?.pollShape() }
        s.resume()
        shapeTimer = s
    }

    func stop() {
        timer?.cancel(); timer = nil
        shapeTimer?.cancel(); shapeTimer = nil
    }

    private func currentTarget() -> (Target, CGPoint)? {
        guard let loc = CGEvent(source: nil)?.location else { return nil }  // global, top-left origin, points
        lock.lock(); let ts = targets; lock.unlock()
        for t in ts {
            let b = CGDisplayBounds(t.displayID)
            // Include the right/bottom edge: the pointer can rest on the last point.
            if loc.x >= b.minX, loc.y >= b.minY, loc.x <= b.maxX, loc.y <= b.maxY, b.width > 0 {
                return (t, CGPoint(x: (loc.x - b.minX) * CGFloat(t.width) / b.width,
                                   y: (loc.y - b.minY) * CGFloat(t.height) / b.height))
            }
        }
        return nil
    }

    private func poll() {
        guard let server, server.isConnected else { lastChannel = -1; return }
        let cur = currentTarget()
        let ch = cur.map { Int($0.0.channel) } ?? -1
        if ch != lastChannel, lastChannel >= 0 {
            send(server, channel: UInt8(lastChannel), x: 0, y: 0, visible: false)  // left that display
        }
        guard let (t, p) = cur else { lastChannel = -1; return }
        let x = Int32(p.x.rounded(.down)), y = Int32(p.y.rounded(.down))
        if ch != lastChannel || x != lastX || y != lastY {
            send(server, channel: t.channel, x: x, y: y, visible: true)
            lastChannel = ch; lastX = x; lastY = y
        }
    }

    private func send(_ server: QVDServer, channel: UInt8, x: Int32, y: Int32, visible: Bool) {
        var d = Data(capacity: 9)
        d.appendLE(x); d.appendLE(y); d.append(visible ? 1 : 0)
        _ = server.send(.cursor, channel: channel, payload: d)
    }

    // MARK: shape

    private func pollShape() {
        guard let server, server.isConnected else { return }
        let c = NSCursor.currentSystem ?? NSCursor.arrow
        let img = c.image
        // Identify the shape cheaply by its first representation's pixels.
        guard let cg = img.cgImage(forProposedRect: nil, context: nil, hints: nil) else { return }
        var h = Hasher()
        h.combine(cg.width); h.combine(cg.height); h.combine(c.hotSpot.x); h.combine(c.hotSpot.y)
        if let data = cg.dataProvider?.data as Data? { h.combine(data) }
        let key = h.finalize()
        if key != shapeKey {
            shapeKey = key
            cursorImage = cg
            cursorSize = img.size
            cursorHot = c.hotSpot
        }
        guard let cur = currentTarget() else { return }
        let ch = Int(cur.0.channel)
        guard shapeKey != sentShapeKey || ch != sentShapeChannel, let cg = cursorImage else { return }
        let b = CGDisplayBounds(cur.0.displayID)
        guard b.width > 0 else { return }
        let scale = CGFloat(cur.0.width) / b.width  // stream pixels per point
        let w = min(256, max(1, Int((cursorSize.width * scale).rounded(.up))))
        let hgt = min(256, max(1, Int((cursorSize.height * scale).rounded(.up))))
        var px = [UInt8](repeating: 0, count: w * hgt * 4)
        let ok = px.withUnsafeMutableBytes { buf -> Bool in
            guard let ctx = CGContext(data: buf.baseAddress, width: w, height: hgt, bitsPerComponent: 8, bytesPerRow: w * 4,
                                      space: CGColorSpaceCreateDeviceRGB(),
                                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return false }
            ctx.interpolationQuality = .high
            ctx.draw(cg, in: CGRect(x: 0, y: 0, width: w, height: hgt))
            return true
        }
        guard ok else { return }
        var d = Data(capacity: 8 + px.count)
        d.appendLE(UInt16(w)); d.appendLE(UInt16(hgt))
        d.appendLE(UInt16(min(CGFloat(w - 1), max(0, cursorHot.x * scale))))
        d.appendLE(UInt16(min(CGFloat(hgt - 1), max(0, cursorHot.y * scale))))
        d.append(contentsOf: px)
        if server.send(.cursorShape, channel: cur.0.channel, payload: d) {
            sentShapeKey = shapeKey
            sentShapeChannel = ch
        }
    }
}
