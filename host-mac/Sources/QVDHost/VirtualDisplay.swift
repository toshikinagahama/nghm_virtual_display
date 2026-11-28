import CGVirtualDisplayBridge
import CoreGraphics
import Foundation

/// An extended display that macOS treats as a real monitor. Removed when the object is released.
final class VirtualDisplay {
    let display: CGVirtualDisplay
    var displayID: CGDirectDisplayID { display.displayID }

    /// - Parameters:
    ///   - pixelWidth/pixelHeight: resolution of the framebuffer that is streamed to the Quest.
    ///   - hiDPI: when true macOS draws UI at 2x, so the logical desktop is half the pixel size.
    init?(index: Int, pixelWidth: Int, pixelHeight: Int, fps: Int, hiDPI: Bool) {
        let desc = CGVirtualDisplayDescriptor()
        desc.setDispatchQueue(DispatchQueue.main)
        desc.name = "Quest Display \(index + 1)"
        desc.maxPixelsWide = UInt32(pixelWidth)
        desc.maxPixelsHigh = UInt32(pixelHeight)
        // Physical size only affects the DPI macOS reports; assume ~110 dpi like a 27" 1440p panel.
        let mmPerPixel = 25.4 / 110.0
        desc.sizeInMillimeters = CGSize(width: Double(pixelWidth) * mmPerPixel, height: Double(pixelHeight) * mmPerPixel)
        desc.vendorID = 0x5156       // "QV"
        desc.productID = 0x0100 + UInt32(index)
        desc.serialNum = 0x2026_0000 + UInt32(index)
        desc.terminationHandler = { _, _ in
            log("virtual display \(index) terminated by the system")
        }

        guard let display = CGVirtualDisplay(descriptor: desc) else { return nil }
        self.display = display

        let settings = CGVirtualDisplaySettings()
        settings.hiDPI = hiDPI ? 1 : 0
        let modeW = hiDPI ? pixelWidth / 2 : pixelWidth
        let modeH = hiDPI ? pixelHeight / 2 : pixelHeight
        settings.modes = [CGVirtualDisplayMode(width: UInt(modeW), height: UInt(modeH), refreshRate: Double(fps))]
        guard display.apply(settings) else {
            log("applySettings failed for virtual display \(index)")
            return nil
        }
        log("virtual display \(index): id=\(display.displayID) \(pixelWidth)x\(pixelHeight)@\(fps) hiDPI=\(hiDPI)")
        Self.ensureExtended(display.displayID)
    }

    /// macOS remembers per-display arrangement, including "mirror". A mirrored virtual display has no
    /// desktop of its own (and is invisible to ScreenCaptureKit), so always force it back to extended.
    static func ensureExtended(_ id: CGDirectDisplayID) {
        let mirrorOf = CGDisplayMirrorsDisplay(id)
        var isSource = false
        var ids = [CGDirectDisplayID](repeating: 0, count: 16)
        var n: UInt32 = 0
        CGGetOnlineDisplayList(16, &ids, &n)
        for other in ids.prefix(Int(n)) where CGDisplayMirrorsDisplay(other) == id { isSource = true }
        guard mirrorOf != kCGNullDirectDisplay || isSource else { return }
        var cfg: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&cfg) == .success, let cfg else { return }
        CGConfigureDisplayMirrorOfDisplay(cfg, id, kCGNullDirectDisplay)
        for other in ids.prefix(Int(n)) where CGDisplayMirrorsDisplay(other) == id {
            CGConfigureDisplayMirrorOfDisplay(cfg, other, kCGNullDirectDisplay)
        }
        let r = CGCompleteDisplayConfiguration(cfg, .forSession)
        log("virtual display \(id) was mirrored (of \(mirrorOf)); switched to extended: \(r == .success)")
    }
}

private extension CGVirtualDisplayDescriptor {
    func setDispatchQueue(_ q: DispatchQueue) { queue = q }
}
