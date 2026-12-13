#!/usr/bin/env swift
// Deterministic generator for scripts/release/zan.icns (macOS HIG 1024x1024 squircle + Zan Z).
// Usage: swift scripts/release/generate-mac-icon.swift [output.icns]
import AppKit
import CoreGraphics
import Foundation

/// Builds an Apple-style continuous-curvature squircle (superellipse) inside `rect`.
/// Exponent n = 5 closely matches Apple's macOS Big Sur+ continuous rounded-rect icon mask.
func makeSquirclePath(in rect: CGRect, n: CGFloat = 5.0, steps: Int = 512) -> CGPath {
  let path = CGMutablePath()
  let cx = rect.midX
  let cy = rect.midY
  let rx = rect.width * 0.5
  let ry = rect.height * 0.5
  let exp = 2.0 / n

  for i in 0...steps {
    let t = (CGFloat(i) / CGFloat(steps)) * 2.0 * .pi
    let ct = cos(t)
    let st = sin(t)
    let x = cx + rx * (ct >= 0 ? 1 : -1) * pow(abs(ct), exp)
    let y = cy + ry * (st >= 0 ? 1 : -1) * pow(abs(st), exp)
    if i == 0 {
      path.move(to: CGPoint(x: x, y: y))
    } else {
      path.addLine(to: CGPoint(x: x, y: y))
    }
  }
  path.closeSubpath()
  return path
}

func renderIconPNG(size px: Int, to url: URL) throws {
  let s = CGFloat(px)
  let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
  let bitmapInfo = CGImageAlphaInfo.premultipliedLast.rawValue
  guard
    let ctx = CGContext(
      data: nil,
      width: px,
      height: px,
      bitsPerComponent: 8,
      bytesPerRow: 0,
      space: colorSpace,
      bitmapInfo: bitmapInfo
    )
  else {
    fatalError("Failed to create CGContext for \(px)x\(px)")
  }

  ctx.setAllowsAntialiasing(true)
  ctx.setShouldAntialias(true)
  ctx.interpolationQuality = .high
  ctx.clear(CGRect(x: 0, y: 0, width: s, height: s))

  // Apple macOS HIG icon grid: 824x824 centered in 1024x1024 (100px margin).
  // Optical pixel-grid snap at 16px and 32px keeps small Dock/Finder icons crisp.
  let boxSize: CGFloat
  if px == 16 {
    boxSize = 14.0
  } else if px == 32 {
    boxSize = 26.0
  } else {
    boxSize = s * (824.0 / 1024.0)
  }
  let margin = (s - boxSize) * 0.5
  let boxRect = CGRect(x: margin, y: margin, width: boxSize, height: boxSize)
  let squircle = makeSquirclePath(in: boxRect)

  // 1. Subtle HIG drop shadow (disabled at 16px to avoid muddy 1px fringe).
  ctx.saveGState()
  if px >= 32 {
    let blur = max(1.0, s * (24.0 / 1024.0))
    let yOff = -max(0.5, s * (12.0 / 1024.0))
    let shadowColor = CGColor(colorSpace: colorSpace, components: [0, 0, 0, 0.28])!
    ctx.setShadow(offset: CGSize(width: 0, height: yOff), blur: blur, color: shadowColor)
  }
  ctx.addPath(squircle)
  ctx.setFillColor(CGColor(colorSpace: colorSpace, components: [0x1c / 255.0, 0x1c / 255.0, 0x1e / 255.0, 1.0])!)
  ctx.fillPath()
  ctx.restoreGState()

  // 2. Clipped surface gradient centered on brand #1c1c1e.
  ctx.saveGState()
  ctx.addPath(squircle)
  ctx.clip()

  let topColor = CGColor(colorSpace: colorSpace, components: [0x26 / 255.0, 0x26 / 255.0, 0x29 / 255.0, 1.0])!
  let midColor = CGColor(colorSpace: colorSpace, components: [0x1c / 255.0, 0x1c / 255.0, 0x1e / 255.0, 1.0])!
  let botColor = CGColor(colorSpace: colorSpace, components: [0x14 / 255.0, 0x14 / 255.0, 0x16 / 255.0, 1.0])!
  let bgGrad = CGGradient(
    colorsSpace: colorSpace,
    colors: [topColor, midColor, botColor] as CFArray,
    locations: [0.0, 0.48, 1.0]
  )!
  ctx.drawLinearGradient(
    bgGrad,
    start: CGPoint(x: s * 0.5, y: boxRect.maxY),
    end: CGPoint(x: s * 0.5, y: boxRect.minY),
    options: []
  )

  // 3. Restrained top-weighted inner rim highlight so dark Dock backgrounds never swallow the icon.
  if px >= 32 {
    let rimWidth = max(1.0, s * (3.0 / 1024.0))
    let rimRect = boxRect.insetBy(dx: rimWidth * 0.5, dy: rimWidth * 0.5)
    let rimPath = makeSquirclePath(in: rimRect)
    ctx.saveGState()
    ctx.addPath(rimPath)
    ctx.setLineWidth(rimWidth)
    ctx.replacePathWithStrokedPath()
    ctx.clip()
    let rimTop = CGColor(colorSpace: colorSpace, components: [1, 1, 1, 0.18])!
    let rimMid = CGColor(colorSpace: colorSpace, components: [1, 1, 1, 0.06])!
    let rimBot = CGColor(colorSpace: colorSpace, components: [1, 1, 1, 0.03])!
    let rimGrad = CGGradient(
      colorsSpace: colorSpace,
      colors: [rimTop, rimMid, rimBot] as CFArray,
      locations: [0.0, 0.35, 1.0]
    )!
    ctx.drawLinearGradient(
      rimGrad,
      start: CGPoint(x: s * 0.5, y: boxRect.maxY),
      end: CGPoint(x: s * 0.5, y: boxRect.minY),
      options: []
    )
    ctx.restoreGState()
  }

  // 4. White geometric Z matching site/public/favicon.svg (viewBox 32x32: M10 10.5 H22 L10 21.5 H22, sw=2.6).
  // CoreGraphics origin is bottom-left, so SVG y=10.5 maps to maxY - 10.5*u, y=21.5 maps to maxY - 21.5*u.
  let u = boxSize / 32.0
  let xLeft = boxRect.minX + 10.0 * u
  let xRight = boxRect.minX + 22.0 * u
  let yTop = boxRect.maxY - 10.5 * u
  let yBot = boxRect.maxY - 21.5 * u

  let strokeWidth: CGFloat
  if px == 16 {
    strokeWidth = 1.45
  } else if px == 32 {
    strokeWidth = 2.45
  } else {
    strokeWidth = 2.6 * u
  }

  let zPath = CGMutablePath()
  zPath.move(to: CGPoint(x: xLeft, y: yTop))
  zPath.addLine(to: CGPoint(x: xRight, y: yTop))
  zPath.addLine(to: CGPoint(x: xLeft, y: yBot))
  zPath.addLine(to: CGPoint(x: xRight, y: yBot))

  ctx.saveGState()
  if px >= 64 {
    let zShadow = CGColor(colorSpace: colorSpace, components: [0, 0, 0, 0.25])!
    ctx.setShadow(
      offset: CGSize(width: 0, height: -max(0.5, s * (3.0 / 1024.0))),
      blur: max(1.0, s * (6.0 / 1024.0)),
      color: zShadow
    )
  }
  ctx.addPath(zPath)
  ctx.setStrokeColor(CGColor(colorSpace: colorSpace, components: [1, 1, 1, 1])!)
  ctx.setLineWidth(strokeWidth)
  ctx.setLineCap(.round)
  ctx.setLineJoin(.round)
  ctx.strokePath()
  ctx.restoreGState()

  ctx.restoreGState() // end squircle clip

  guard let cgImage = ctx.makeImage() else {
    fatalError("Failed to create CGImage for \(px)x\(px)")
  }
  let rep = NSBitmapImageRep(cgImage: cgImage)
  rep.size = NSSize(width: px, height: px)
  guard let pngData = rep.representation(using: .png, properties: [:]) else {
    fatalError("Failed to encode PNG for \(px)x\(px)")
  }
  try pngData.write(to: url)
}

let scriptUrl = URL(fileURLWithPath: CommandLine.arguments[0]).standardizedFileURL
let outPath = CommandLine.arguments.count > 1
  ? CommandLine.arguments[1]
  : scriptUrl.deletingLastPathComponent().appendingPathComponent("zan.icns").path

let fm = FileManager.default
let tmpDir = fm.temporaryDirectory.appendingPathComponent("zan-icns-\(ProcessInfo.processInfo.processIdentifier)")
let iconsetDir = tmpDir.appendingPathComponent("zan.iconset")
try? fm.removeItem(at: tmpDir)
try fm.createDirectory(at: iconsetDir, withIntermediateDirectories: true)
defer { try? fm.removeItem(at: tmpDir) }

let slots: [(String, Int)] = [
  ("icon_16x16.png", 16),
  ("icon_16x16@2x.png", 32),
  ("icon_32x32.png", 32),
  ("icon_32x32@2x.png", 64),
  ("icon_128x128.png", 128),
  ("icon_128x128@2x.png", 256),
  ("icon_256x256.png", 256),
  ("icon_256x256@2x.png", 512),
  ("icon_512x512.png", 512),
  ("icon_512x512@2x.png", 1024),
]

for (name, px) in slots {
  try renderIconPNG(size: px, to: iconsetDir.appendingPathComponent(name))
}

let proc = Process()
proc.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
proc.arguments = ["-c", "icns", "-o", outPath, iconsetDir.path]
try proc.run()
proc.waitUntilExit()
if proc.terminationStatus != 0 {
  fputs("iconutil failed with exit code \(proc.terminationStatus)\n", stderr)
  exit(proc.terminationStatus)
}
print("Generated \(outPath)")
