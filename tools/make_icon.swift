// Иконка Panda PS4 Hub в стиле Panda MacOS Control (tools/icon в репозитории panda-macos-control):
// градиент бирюзовый → индиго → розовый, полупрозрачный силуэт назначения (геймпад) и панда.
// PS4 показывает плитку квадратом, поэтому без скругления и прозрачности.
// swiftc -o /tmp/mkicon tools/make_icon.swift && /tmp/mkicon app/assets/icon0.png
import AppKit
let side: CGFloat = 512
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(side), pixelsHigh: Int(side), bitsPerSample: 8, samplesPerPixel: 3, hasAlpha: false, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 32)!
NSGraphicsContext.saveGraphicsState()
NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
let rect = NSRect(x: 0, y: 0, width: side, height: side)
NSGradient(colors: [NSColor(red: 0.20, green: 0.80, blue: 0.95, alpha: 1), NSColor(red: 0.36, green: 0.36, blue: 0.95, alpha: 1), NSColor(red: 0.95, green: 0.40, blue: 0.65, alpha: 1)])!
    .draw(in: rect, angle: -45)
if let pad = NSImage(systemSymbolName: "gamecontroller.fill", accessibilityDescription: nil)?
    .withSymbolConfiguration(NSImage.SymbolConfiguration(pointSize: side * 0.50, weight: .bold).applying(.init(paletteColors: [.white]))) {
    pad.draw(in: NSRect(x: rect.midX - pad.size.width / 2, y: rect.midY - pad.size.height / 2 + side * 0.02, width: pad.size.width, height: pad.size.height),
             from: .zero, operation: .sourceOver, fraction: 0.28)
}
let panda = NSAttributedString(string: "🐼", attributes: [.font: NSFont.systemFont(ofSize: side * 0.46)])
let ps = panda.size()
panda.draw(at: NSPoint(x: rect.midX - ps.width / 2, y: rect.midY - ps.height / 2 - side * 0.02))
NSGraphicsContext.restoreGraphicsState()
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))
print("ok")
