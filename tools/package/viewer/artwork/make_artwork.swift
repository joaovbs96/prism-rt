// Draws the pictures of PrismRT Viewer's installers from the logo, assets/logo/PrismRT_logo.svg,
// and a render, external/samples/scenes/YarnSpiral/wide.jpg (tools/fetch_samples.py):
//
//     swift tools/package/viewer/artwork/make_artwork.swift [folder]
//
// into this file's folder, or another one:
//     prismrt-viewer.icns, prismrt-viewer.ico   the icon of the app, the disk image and the setup program
//     background.tiff                           the disk image's window, in single and double resolution
//     wizard-<width>.png, small-<width>.png   the setup program's pages, 100% to 250% scaling
//
// It needs macOS, whose system font the background's text has. The pictures are checked in, since
// another version of macOS can draw text a little differently. Colours are the website's
// (docs/assets/stylesheets/prism.css). tools/disk_image.py places the icons on the background.

import AppKit

let folder = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
let root = folder.appendingPathComponent("../../../..").standardizedFileURL
let out = CommandLine.arguments.count > 1 ? URL(fileURLWithPath: CommandLine.arguments[1]) : folder
let sRGB = CGColorSpace(name: CGColorSpace.sRGB)!

func color(_ hex: Int, _ alpha: CGFloat = 1) -> CGColor {
    CGColor(colorSpace: sRGB, components: [CGFloat(hex >> 16 & 255) / 255, CGFloat(hex >> 8 & 255) / 255,
                                           CGFloat(hex & 255) / 255, alpha])!
}
let page = color(0x0b0c10), tile = color(0x10131a), white = color(0xffffff)
let text = color(0xf2f4f8), muted = color(0xc3c9d5)
// Black and white labels both have a contrast of 4.5 on it: the Finder chooses their colour.
let field = color(0x6f7686)
// --pr-spectrum
let spectrum = CGGradient(colorsSpace: sRGB, colors: [color(0x0a54a6), color(0x00a6e0), color(0xfcc22e), color(0x2a8c3c),
                                                      color(0xc8401c)] as CFArray, locations: [0, 0.28, 0.52, 0.76, 1])!

// ---- The logo

/// A path of the logo's file, which has only the absolute commands M, L, C and Z.
func path(_ data: String) -> CGPath {
    let result = CGMutablePath()
    let scanner = Scanner(string: data)
    func point() -> CGPoint { CGPoint(x: scanner.scanDouble()!, y: scanner.scanDouble()!) }
    var command: Character = "M"
    while !scanner.isAtEnd {
        if let next = scanner.scanCharacters(from: CharacterSet(charactersIn: "MLCZ")) {
            // A closed part and the start of the next one.
            for letter in next { if letter == "Z" { result.closeSubpath() } else { command = letter } }
            if next.last == "Z" { continue }
        }
        switch command {
        case "M": result.move(to: point())
        case "L": result.addLine(to: point())
        case "C": let (one, two, end) = (point(), point(), point()); result.addCurve(to: end, control1: one, control2: two)
        default: fatalError("unknown command in the logo")
        }
    }
    return result
}

let svg = try XMLDocument(contentsOf: root.appendingPathComponent("assets/logo/PrismRT_logo.svg"))
let shapes = try svg.nodes(forXPath: "//*[local-name()='path']").map { node -> (String, CGColor?, CGPath) in
    let element = node as! XMLElement
    let fill = element.attribute(forName: "fill")?.stringValue
    return (element.attribute(forName: "id")!.stringValue!, fill.map { color(Int($0.dropFirst(), radix: 16)!) },
            path(element.attribute(forName: "d")!.stringValue!))
}

/// The logo with white letters, or the "RT" of the icon with its rays, in the box's middle.
func drawLogo(_ context: CGContext, in box: CGRect, short: Bool = false) {
    let parts = shapes.filter { !short || $0.1 != nil || $0.0 == "RT" }
    let bounds = parts.map { $0.2.boundingBoxOfPath }.reduce(CGRect.null) { $0.union($1) }
    let scale = min(box.width / bounds.width, box.height / bounds.height)
    context.saveGState()
    context.translateBy(x: box.midX - bounds.midX * scale, y: box.midY - bounds.midY * scale)
    context.scaleBy(x: scale, y: scale)
    for (_, fill, shape) in parts {
        context.setFillColor(fill ?? white)
        context.addPath(shape)
        context.fillPath(using: .evenOdd)
    }
    context.restoreGState()
}

// ---- Drawing and files

/// A picture of the given size in points, with the origin at the top left.
func draw(_ width: CGFloat, _ height: CGFloat, scale: CGFloat = 1, opaque: Bool = false, _ content: (CGContext) -> Void) -> CGImage {
    let context = CGContext(data: nil, width: Int(width * scale), height: Int(height * scale), bitsPerComponent: 8,
                            bytesPerRow: 0, space: sRGB, bitmapInfo: (opaque ? CGImageAlphaInfo.noneSkipLast : .premultipliedLast).rawValue)!
    context.translateBy(x: 0, y: height * scale)
    context.scaleBy(x: scale, y: -scale)
    context.interpolationQuality = .high
    content(context)
    return context.makeImage()!
}

func write(_ images: [(CGImage, CGFloat)], _ url: URL, _ type: String) {
    let file = CGImageDestinationCreateWithURL(url as CFURL, type as CFString, images.count, nil)!
    for (image, scale) in images {
        CGImageDestinationAddImage(file, image, [kCGImagePropertyDPIWidth: 72 * scale, kCGImagePropertyDPIHeight: 72 * scale,
                                                 kCGImagePropertyTIFFDictionary: [kCGImagePropertyTIFFCompression: 5]] as CFDictionary)
    }
    guard CGImageDestinationFinalize(file) else { fatalError("cannot write \(url.path)") }
}

func drawSpectrum(_ context: CGContext, _ rule: CGRect) {
    context.saveGState()
    context.clip(to: rule)
    context.drawLinearGradient(spectrum, start: CGPoint(x: rule.minX, y: 0), end: CGPoint(x: rule.maxX, y: 0), options: [])
    context.restoreGState()
}

func drawText(_ context: CGContext, _ string: String, at place: CGPoint, size: CGFloat, weight: NSFont.Weight, _ color: CGColor) {
    let line = CTLineCreateWithAttributedString(NSAttributedString(string: string, attributes: [
        .font: NSFont.systemFont(ofSize: size, weight: weight),
        NSAttributedString.Key(kCTForegroundColorAttributeName as String): color]))
    context.textMatrix = CGAffineTransform(scaleX: 1, y: -1)
    context.textPosition = place
    CTLineDraw(line, context)
}

// ---- The icon

/// Windows shows the tile over the whole picture. On macOS it has the size, margin and shadow of the system's icons.
/// The setup program's pages show it in their corner, with a margin of its own.
func icon(_ size: CGFloat, macOS: Bool, margin share: CGFloat = 0) -> CGImage {
    draw(size, size) { context in
        let margin = macOS ? size * 100 / 1024 : (size * share).rounded()
        let box = CGRect(x: margin, y: margin, width: size - 2 * margin, height: size - 2 * margin)
        let radius = box.width * (macOS ? 0.225 : 0.18)
        context.saveGState()
        if macOS {
            context.setShadow(offset: CGSize(width: 0, height: -size * 10 / 1024), blur: size * 20 / 1024, color: color(0, 0.3))
        }
        context.setFillColor(tile)
        context.addPath(CGPath(roundedRect: box, cornerWidth: radius, cornerHeight: radius, transform: nil))
        context.fillPath()
        context.restoreGState()
        drawLogo(context, in: box.insetBy(dx: box.width * 0.09, dy: 0), short: true)
    }
}

func pixels(_ image: CGImage) -> [UInt8] {
    // Straight alpha, blue first, as Windows' icons have it.
    let bitmap = NSBitmapImageRep(cgImage: image)
    var bytes: [UInt8] = []
    for y in (0..<image.height).reversed() {
        for x in 0..<image.width {
            let c = bitmap.colorAt(x: x, y: y)!
            bytes += [c.blueComponent, c.greenComponent, c.redComponent, c.alphaComponent].map { UInt8(($0 * 255).rounded()) }
        }
    }
    return bytes
}

func little(_ value: Int, _ bytes: Int) -> [UInt8] { (0..<bytes).map { UInt8(value >> (8 * $0) & 255) } }

func writeIco(_ sizes: [Int], _ url: URL) throws {
    var header = little(0, 2) + little(1, 2) + little(sizes.count, 2), body: [UInt8] = []
    for size in sizes {
        let image = icon(CGFloat(size), macOS: false)
        var data: [UInt8]
        if size == 256 {
            data = [UInt8](NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:])!)
        } else {
            // A bitmap of double height: the picture and an empty mask, whose rows have full 32 bits.
            data = little(40, 4) + little(size, 4) + little(2 * size, 4) + little(1, 2) + little(32, 2) + [UInt8](repeating: 0, count: 24)
            data += pixels(image) + [UInt8](repeating: 0, count: (size + 31) / 32 * 4 * size)
        }
        header += [UInt8(size & 255), UInt8(size & 255), 0, 0] + little(1, 2) + little(32, 2)
        header += little(data.count, 4) + little(6 + 16 * sizes.count + body.count, 4)
        body += data
    }
    try Data(header + body).write(to: url)
}

func writeIcns(_ url: URL) throws {
    let set = FileManager.default.temporaryDirectory.appendingPathComponent("\(UUID().uuidString).iconset")
    try FileManager.default.createDirectory(at: set, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: set) }
    for size in [16, 32, 128, 256, 512] {
        for scale in [1, 2] {
            write([(icon(CGFloat(size * scale), macOS: true), CGFloat(scale))],
                  set.appendingPathComponent("icon_\(size)x\(size)\(scale == 2 ? "@2x" : "").png"), "public.png")
        }
    }
    let tool = Process()
    tool.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
    tool.arguments = ["--convert", "icns", "--output", url.path, set.path]
    try tool.run()
    tool.waitUntilExit()
    guard tool.terminationStatus == 0 else { fatalError("iconutil failed") }
}

// ---- The disk image's window

/// The window shows 420 or 424 points of its height: the title bar's height depends on the version of macOS.
func background(_ scale: CGFloat) -> CGImage {
    let width: CGFloat = 660, height: CGFloat = 428, left: CGFloat = 40, top: CGFloat = 100, bottom: CGFloat = 326
    return draw(width, height, scale: scale) { context in
        context.setFillColor(page)
        context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        drawLogo(context, in: CGRect(x: left, y: 31, width: 180, height: 38))
        drawSpectrum(context, CGRect(x: 0, y: top - 3, width: width, height: 3))
        context.setFillColor(field)
        context.fill(CGRect(x: 0, y: top, width: width, height: bottom - top))
        // The arrow from the app to the Applications folder.
        context.setStrokeColor(text)
        context.setLineWidth(3)
        context.setLineCap(.round)
        context.setLineJoin(.round)
        context.addLines(between: [CGPoint(x: 300, y: 198), CGPoint(x: 360, y: 198)])
        context.addLines(between: [CGPoint(x: 346, y: 184), CGPoint(x: 360, y: 198), CGPoint(x: 346, y: 212)])
        context.strokePath()
        drawText(context, "macOS will block the app the first time you open it.",
                 at: CGPoint(x: left, y: bottom + 36), size: 13, weight: .semibold, text)
        drawText(context, "Close the message, then click Open Anyway in System Settings > Privacy & Security.",
                 at: CGPoint(x: left, y: bottom + 58), size: 13, weight: .regular, muted)
    }
}

// ---- The setup program's pages

let yarn = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(
    root.appendingPathComponent("external/samples/scenes/YarnSpiral/wide.jpg") as CFURL, nil)!, 0, nil)!

/// The panel beside the first and the last page: the full height of a render, with the logo on a dark foot.
func panel(_ width: CGFloat, _ height: CGFloat) -> CGImage {
    draw(width, height, opaque: true) { context in
        // The hole of the ball is above the middle, with all colours of the yarn around it.
        let left: CGFloat = 880
        let scale = height / CGFloat(yarn.height)
        context.saveGState()
        context.translateBy(x: -left * scale, y: height)
        context.scaleBy(x: 1, y: -1)
        context.draw(yarn, in: CGRect(x: 0, y: 0, width: CGFloat(yarn.width) * scale, height: height))
        context.restoreGState()
        let foot = CGGradient(colorsSpace: sRGB, colors: [color(0x0b0c10, 0), color(0x0b0c10, 0.5), color(0x0b0c10, 0.88),
                                                          color(0x0b0c10, 0.96)] as CFArray, locations: [0, 0.35, 0.68, 1])!
        context.drawLinearGradient(foot, start: CGPoint(x: 0, y: height * 0.6), end: CGPoint(x: 0, y: height), options: [])
        drawLogo(context, in: CGRect(x: width * 0.1, y: height * 0.8, width: width * 0.8, height: height * 0.14))
        let rule = max(2, (3 * width / 202).rounded())
        drawSpectrum(context, CGRect(x: 0, y: height - rule, width: width, height: rule))
        // Multiples of 3: no value moves by more than 1, and the files are a fifth smaller.
        let count = context.bytesPerRow * context.height
        let bytes = context.data!.bindMemory(to: UInt8.self, capacity: count)
        for index in 0..<count { bytes[index] = (bytes[index] + (bytes[index] == 255 ? 0 : 1)) / 3 * 3 }
    }
}

try writeIcns(out.appendingPathComponent("prismrt-viewer.icns"))
try writeIco([16, 20, 24, 32, 40, 48, 64, 256], out.appendingPathComponent("prismrt-viewer.ico"))
write([(background(1), 1), (background(2), 2)], out.appendingPathComponent("background.tiff"), "public.tiff")
// The sizes of Inno Setup's picture areas (WizardImageFile and WizardSmallImageFile in its help).
// The side pictures are large, so they have only four of the seven: Setup stretches the nearest one.
for (width, height) in [(202, 386), (336, 643), (430, 824), (534, 1022)] {
    write([(panel(CGFloat(width), CGFloat(height)), 1)], out.appendingPathComponent("wizard-\(width).png"), "public.png")
}
for size in [58, 77, 97, 116, 124, 143, 159] {
    write([(icon(CGFloat(size), macOS: false, margin: 0.14), 1)], out.appendingPathComponent("small-\(size).png"), "public.png")
}
