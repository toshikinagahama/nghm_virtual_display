import CoreGraphics
import Foundation

/// The Mac's own display used as the mirroring source.
enum MacScreen {
    static var mainID: CGDirectDisplayID { CGMainDisplayID() }

    /// Native pixel size of the main display, capped so the encoder stays within real-time limits.
    static func mirrorSize() -> (Int, Int) {
        let id = mainID
        var w = 2560, h = 1600
        if let m = CGDisplayCopyDisplayMode(id) { w = m.pixelWidth; h = m.pixelHeight }
        let maxW = 3840.0, maxH = 2400.0
        let s = min(1.0, maxW / Double(w), maxH / Double(h))
        return (Int(Double(w) * s) & ~1, Int(Double(h) * s) & ~1)
    }
}

/// Turns the Mac's physical screens "off" while mirroring to the Quest:
/// - every physical display's gamma table goes to black (macOS restores it automatically if we exit or crash)
/// - the built-in panel's backlight goes to 0 (saves power; restored on exit / when mirroring stops)
/// Screen capture is unaffected because it reads the frame before the gamma table.
enum ScreenBlanker {
    private static var blanked = false
    private static var savedBrightness: [CGDirectDisplayID: Float] = [:]

    private typealias GetB = @convention(c) (CGDirectDisplayID, UnsafeMutablePointer<Float>) -> Int32
    private typealias SetB = @convention(c) (CGDirectDisplayID, Float) -> Int32
    private static let ds = dlopen("/System/Library/PrivateFrameworks/DisplayServices.framework/DisplayServices", RTLD_LAZY)
    private static let getBrightness: GetB? = ds.flatMap { dlsym($0, "DisplayServicesGetBrightness") }.map { unsafeBitCast($0, to: GetB.self) }
    private static let setBrightness: SetB? = ds.flatMap { dlsym($0, "DisplayServicesSetBrightness") }.map { unsafeBitCast($0, to: SetB.self) }

    private static func physicalDisplays() -> [CGDirectDisplayID] {
        var ids = [CGDirectDisplayID](repeating: 0, count: 16)
        var n: UInt32 = 0
        CGGetOnlineDisplayList(16, &ids, &n)
        return ids.prefix(Int(n)).filter { CGDisplayVendorNumber($0) != 0x5156 }  // skip our virtual displays
    }

    static func blank() {
        guard !blanked else { return }
        blanked = true
        for id in physicalDisplays() {
            CGSetDisplayTransferByFormula(id, 0, 0, 1, 0, 0, 1, 0, 0, 1)
            if CGDisplayIsBuiltin(id) != 0, let get = getBrightness, let set = setBrightness {
                var b: Float = 0
                if get(id, &b) == 0 {
                    savedBrightness[id] = b
                    _ = set(id, 0)
                }
            }
        }
        log("Mac screens off (mirroring to the Quest)")
    }

    static func restore() {
        guard blanked else { return }
        blanked = false
        CGDisplayRestoreColorSyncSettings()
        if let set = setBrightness {
            for (id, b) in savedBrightness { _ = set(id, b) }
        }
        savedBrightness.removeAll()
        log("Mac screens restored")
    }
}
