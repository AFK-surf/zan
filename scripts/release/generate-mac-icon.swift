#!/usr/bin/env swift
// Deterministic generator for scripts/release/Assets.car (macOS 26+ Liquid Glass)
// and scripts/release/zan.icns (macOS HIG 1024x1024 fallback) from scripts/release/Zan.icon.
// Usage: swift scripts/release/generate-mac-icon.swift [output.icns]
import AppKit
import CoreGraphics
import Foundation

func run(_ executable: String, _ args: [String]) {
  let proc = Process()
  proc.executableURL = URL(fileURLWithPath: executable)
  proc.arguments = args
  do {
    try proc.run()
    proc.waitUntilExit()
  } catch {
    fputs("Failed to launch \(executable): \(error)\n", stderr)
    exit(1)
  }
  if proc.terminationStatus != 0 {
    fputs("\(executable) failed with exit code \(proc.terminationStatus)\n", stderr)
    exit(proc.terminationStatus)
  }
}

let scriptUrl = URL(fileURLWithPath: CommandLine.arguments[0]).standardizedFileURL
let releaseDir = scriptUrl.deletingLastPathComponent()
let iconBundleUrl = releaseDir.appendingPathComponent("Zan.icon")
let outIcnsPath = CommandLine.arguments.count > 1
  ? CommandLine.arguments[1]
  : releaseDir.appendingPathComponent("zan.icns").path
let outAssetsCarPath = releaseDir.appendingPathComponent("Assets.car").path

let fm = FileManager.default
guard fm.fileExists(atPath: iconBundleUrl.appendingPathComponent("icon.json").path) else {
  fputs("Missing Icon Composer bundle at \(iconBundleUrl.path)\n", stderr)
  exit(1)
}

let devDirProc = Process()
devDirProc.executableURL = URL(fileURLWithPath: "/usr/bin/xcode-select")
devDirProc.arguments = ["-p"]
let pipe = Pipe()
devDirProc.standardOutput = pipe
try devDirProc.run()
devDirProc.waitUntilExit()
let devDir = String(data: pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8)!
  .trimmingCharacters(in: .whitespacesAndNewlines)
let ictoolPath = URL(fileURLWithPath: devDir)
  .deletingLastPathComponent()
  .appendingPathComponent("Applications/Icon Composer.app/Contents/Executables/ictool").path
guard fm.isExecutableFile(atPath: ictoolPath) else {
  fputs("Icon Composer ictool not found at \(ictoolPath) (requires Xcode 26+)\n", stderr)
  exit(1)
}

let tmpDir = fm.temporaryDirectory.appendingPathComponent("zan-icon-build-\(ProcessInfo.processInfo.processIdentifier)")
let iconsetDir = tmpDir.appendingPathComponent("zan.iconset")
let actoolDir = tmpDir.appendingPathComponent("actool")
try? fm.removeItem(at: tmpDir)
try fm.createDirectory(at: iconsetDir, withIntermediateDirectories: true)
try fm.createDirectory(at: actoolDir, withIntermediateDirectories: true)
defer { try? fm.removeItem(at: tmpDir) }

// 1. Export Default 1024x1024 rendition via ictool.
let defaultPng = tmpDir.appendingPathComponent("Default.png")
run(ictoolPath, [
  iconBundleUrl.path,
  "--export-image",
  "--output-file", defaultPng.path,
  "--platform", "macOS",
  "--rendition", "Default",
  "--width", "512",
  "--height", "512",
  "--scale", "2",
])

// 2. Compile Assets.car via actool for macOS 26+ Liquid Glass modes.
run("/usr/bin/xcrun", [
  "actool", iconBundleUrl.path,
  "--compile", actoolDir.path,
  "--output-format", "human-readable-text",
  "--notices", "--warnings", "--errors",
  "--output-partial-info-plist", actoolDir.appendingPathComponent("partial.plist").path,
  "--app-icon", "Zan",
  "--include-all-app-icons",
  "--enable-on-demand-resources", "NO",
  "--development-region", "en",
  "--target-device", "mac",
  "--minimum-deployment-target", "26.0",
  "--platform", "macosx",
])
let builtCar = actoolDir.appendingPathComponent("Assets.car")
if fm.fileExists(atPath: outAssetsCarPath) {
  try fm.removeItem(atPath: outAssetsCarPath)
}
try fm.copyItem(at: builtCar, to: URL(fileURLWithPath: outAssetsCarPath))

// 3. Build HIG zan.icns (824x824 centered in 1024x1024 with subtle HIG drop shadow) for macOS <= 15 fallback.
guard let srcImg = NSImage(contentsOf: defaultPng),
      let cgSrc = srcImg.cgImage(forProposedRect: nil, context: nil, hints: nil) else {
  fatalError("Failed to load rendered Default.png")
}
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
let cs = CGColorSpace(name: CGColorSpace.sRGB)!
for (name, px) in slots {
  let s = CGFloat(px)
  guard let ctx = CGContext(
    data: nil, width: px, height: px,
    bitsPerComponent: 8, bytesPerRow: 0,
    space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
  ) else { fatalError("Failed to create CGContext") }
  ctx.setAllowsAntialiasing(true)
  ctx.setShouldAntialias(true)
  ctx.interpolationQuality = .high
  ctx.clear(CGRect(x: 0, y: 0, width: s, height: s))

  let box: CGFloat = (px == 16) ? 14.0 : (px == 32 ? 26.0 : s * (824.0 / 1024.0))
  let margin = (s - box) * 0.5
  let rect = CGRect(x: margin, y: margin, width: box, height: box)

  ctx.saveGState()
  if px >= 32 {
    let blur = max(1.0, s * (24.0 / 1024.0))
    let yOff = -max(0.5, s * (12.0 / 1024.0))
    ctx.setShadow(
      offset: CGSize(width: 0, height: yOff),
      blur: blur,
      color: CGColor(colorSpace: cs, components: [0, 0, 0, 0.28])!
    )
  }
  ctx.draw(cgSrc, in: rect)
  ctx.restoreGState()

  let rep = NSBitmapImageRep(cgImage: ctx.makeImage()!)
  rep.size = NSSize(width: px, height: px)
  try rep.representation(using: .png, properties: [:])!.write(to: iconsetDir.appendingPathComponent(name))
}

run("/usr/bin/iconutil", ["-c", "icns", "-o", outIcnsPath, iconsetDir.path])
print("Generated \(outAssetsCarPath) and \(outIcnsPath)")
