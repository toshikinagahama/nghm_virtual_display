// Renders the app icon (1024x1024 PNG): dark rounded square with three curved screens.
import AppKit
let size = 1024.0
let img = NSImage(size: NSSize(width: size, height: size))
img.lockFocus()
let bg = NSBezierPath(roundedRect: NSRect(x: 40, y: 40, width: 944, height: 944), xRadius: 210, yRadius: 210)
NSGradient(starting: NSColor(calibratedRed: 0.10, green: 0.12, blue: 0.17, alpha: 1),
           ending: NSColor(calibratedRed: 0.05, green: 0.06, blue: 0.09, alpha: 1))!.draw(in: bg, angle: -90)
let accent = NSColor(calibratedRed: 0.35, green: 0.66, blue: 1.0, alpha: 1)
for (i, dx) in [-300.0, 0, 300].enumerated() {
    let w = 260.0, h = 170.0, cx = 512 + dx, cy = 560.0 + (i == 1 ? 30 : 0)
    let p = NSBezierPath(roundedRect: NSRect(x: cx - w / 2, y: cy - h / 2, width: w, height: h), xRadius: 22, yRadius: 22)
    (i == 1 ? accent : accent.withAlphaComponent(0.55)).setFill()
    p.fill()
}
// headset
let hs = NSBezierPath(roundedRect: NSRect(x: 322, y: 230, width: 380, height: 150), xRadius: 75, yRadius: 75)
NSColor(calibratedWhite: 0.92, alpha: 1).setFill()
hs.fill()
img.unlockFocus()
let rep = NSBitmapImageRep(data: img.tiffRepresentation!)!
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))
