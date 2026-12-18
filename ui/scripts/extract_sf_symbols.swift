#!/usr/bin/env swift
// Extracts Apple SF Symbols vector outlines on macOS using public SwiftUI + CoreGraphics APIs only
// (Image(systemName:) -> ImageRenderer -> CGPDFContext -> CGPDFScanner -> CGPath boolean ops).
// Output is JSON consumed by ui/scripts/gen_icon_pack.py --sfsymbols (never committed; ui/deps/ is gitignored).

import AppKit
import CoreGraphics
import Foundation
import SwiftUI

struct GraphicsState {
    var ctm: CGAffineTransform = .identity
    var subtractMask: CGPath? = nil
    var lineWidth: CGFloat = 1.0
}

final class PDFPathExtractor {
    var state = GraphicsState()
    var stack: [GraphicsState] = []
    var currentPath = CGMutablePath()
    var hasCurrentPoint = false
    var currentPoint = CGPoint.zero
    var totalPath = CGPath(rect: .zero, transform: nil)
    var hasAnyPath = false
    var resourcesStack: [CGPDFDictionaryRef?] = []
    var streamStack: [CGPDFContentStreamRef] = []

    var currentResources: CGPDFDictionaryRef? {
        resourcesStack.last ?? nil
    }
    var currentStream: CGPDFContentStreamRef? {
        streamStack.last
    }

    func appendFilled(_ rawPath: CGPath, rule: CGPathFillRule) {
        if rawPath.isEmpty { return }
        var p = rawPath.normalized(using: rule)
        if let mask = state.subtractMask, !mask.isEmpty {
            p = p.subtracting(mask, using: .winding)
        }
        if p.isEmpty { return }
        if !hasAnyPath {
            totalPath = p
            hasAnyPath = true
        } else {
            totalPath = totalPath.union(p, using: .winding)
        }
    }

    func appendStroked(_ rawPath: CGPath) {
        if rawPath.isEmpty { return }
        let stroked = rawPath.copy(strokingWithWidth: max(state.lineWidth, 0.01), lineCap: .round, lineJoin: .round, miterLimit: 10.0)
        appendFilled(stroked, rule: .winding)
    }

    func clearPath() {
        currentPath = CGMutablePath()
        hasCurrentPoint = false
    }

    func scan(stream: CGPDFContentStreamRef, resources: CGPDFDictionaryRef?) {
        resourcesStack.append(resources)
        streamStack.append(stream)
        defer {
            resourcesStack.removeLast()
            streamStack.removeLast()
        }

        let table = CGPDFOperatorTableCreate()!
        let register: (String, @escaping CGPDFOperatorCallback) -> Void = { op, cb in
            CGPDFOperatorTableSetCallback(table, op, cb)
        }

        // Graphics state
        register("q") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.stack.append(ex.state)
        }
        register("Q") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            if let prev = ex.stack.popLast() { ex.state = prev }
        }
        register("cm") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var f: CGPDFReal = 0, e: CGPDFReal = 0, d: CGPDFReal = 0
            var c: CGPDFReal = 0, b: CGPDFReal = 0, a: CGPDFReal = 0
            guard CGPDFScannerPopNumber(scanner, &f),
                  CGPDFScannerPopNumber(scanner, &e),
                  CGPDFScannerPopNumber(scanner, &d),
                  CGPDFScannerPopNumber(scanner, &c),
                  CGPDFScannerPopNumber(scanner, &b),
                  CGPDFScannerPopNumber(scanner, &a) else { return }
            let m = CGAffineTransform(a: a, b: b, c: c, d: d, tx: e, ty: f)
            ex.state.ctm = m.concatenating(ex.state.ctm)
        }
        register("w") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var lw: CGPDFReal = 1
            if CGPDFScannerPopNumber(scanner, &lw) {
                ex.state.lineWidth = lw
            }
        }

        // Path construction
        register("m") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var y: CGPDFReal = 0, x: CGPDFReal = 0
            guard CGPDFScannerPopNumber(scanner, &y), CGPDFScannerPopNumber(scanner, &x) else { return }
            let pt = CGPoint(x: x, y: y).applying(ex.state.ctm)
            ex.currentPath.move(to: pt)
            ex.currentPoint = pt
            ex.hasCurrentPoint = true
        }
        register("l") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var y: CGPDFReal = 0, x: CGPDFReal = 0
            guard CGPDFScannerPopNumber(scanner, &y), CGPDFScannerPopNumber(scanner, &x) else { return }
            let pt = CGPoint(x: x, y: y).applying(ex.state.ctm)
            ex.currentPath.addLine(to: pt)
            ex.currentPoint = pt
            ex.hasCurrentPoint = true
        }
        register("c") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var y3: CGPDFReal = 0, x3: CGPDFReal = 0
            var y2: CGPDFReal = 0, x2: CGPDFReal = 0
            var y1: CGPDFReal = 0, x1: CGPDFReal = 0
            guard CGPDFScannerPopNumber(scanner, &y3), CGPDFScannerPopNumber(scanner, &x3),
                  CGPDFScannerPopNumber(scanner, &y2), CGPDFScannerPopNumber(scanner, &x2),
                  CGPDFScannerPopNumber(scanner, &y1), CGPDFScannerPopNumber(scanner, &x1) else { return }
            let p1 = CGPoint(x: x1, y: y1).applying(ex.state.ctm)
            let p2 = CGPoint(x: x2, y: y2).applying(ex.state.ctm)
            let p3 = CGPoint(x: x3, y: y3).applying(ex.state.ctm)
            ex.currentPath.addCurve(to: p3, control1: p1, control2: p2)
            ex.currentPoint = p3
            ex.hasCurrentPoint = true
        }
        register("v") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var y3: CGPDFReal = 0, x3: CGPDFReal = 0
            var y2: CGPDFReal = 0, x2: CGPDFReal = 0
            guard CGPDFScannerPopNumber(scanner, &y3), CGPDFScannerPopNumber(scanner, &x3),
                  CGPDFScannerPopNumber(scanner, &y2), CGPDFScannerPopNumber(scanner, &x2) else { return }
            let p1 = ex.currentPoint
            let p2 = CGPoint(x: x2, y: y2).applying(ex.state.ctm)
            let p3 = CGPoint(x: x3, y: y3).applying(ex.state.ctm)
            ex.currentPath.addCurve(to: p3, control1: p1, control2: p2)
            ex.currentPoint = p3
            ex.hasCurrentPoint = true
        }
        register("y") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var y3: CGPDFReal = 0, x3: CGPDFReal = 0
            var y1: CGPDFReal = 0, x1: CGPDFReal = 0
            guard CGPDFScannerPopNumber(scanner, &y3), CGPDFScannerPopNumber(scanner, &x3),
                  CGPDFScannerPopNumber(scanner, &y1), CGPDFScannerPopNumber(scanner, &x1) else { return }
            let p1 = CGPoint(x: x1, y: y1).applying(ex.state.ctm)
            let p3 = CGPoint(x: x3, y: y3).applying(ex.state.ctm)
            ex.currentPath.addCurve(to: p3, control1: p1, control2: p3)
            ex.currentPoint = p3
            ex.hasCurrentPoint = true
        }
        register("re") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var h: CGPDFReal = 0, w: CGPDFReal = 0, y: CGPDFReal = 0, x: CGPDFReal = 0
            guard CGPDFScannerPopNumber(scanner, &h), CGPDFScannerPopNumber(scanner, &w),
                  CGPDFScannerPopNumber(scanner, &y), CGPDFScannerPopNumber(scanner, &x) else { return }
            let r = CGRect(x: x, y: y, width: w, height: h)
            let t = ex.state.ctm
            ex.currentPath.addRect(r, transform: t)
            ex.currentPoint = CGPoint(x: x, y: y).applying(t)
            ex.hasCurrentPoint = true
        }
        register("h") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.currentPath.closeSubpath()
        }

        // Path painting
        let fillWinding: CGPDFOperatorCallback = { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.appendFilled(ex.currentPath, rule: .winding)
            ex.clearPath()
        }
        let fillEvenOdd: CGPDFOperatorCallback = { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.appendFilled(ex.currentPath, rule: .evenOdd)
            ex.clearPath()
        }
        register("f", fillWinding)
        register("F", fillWinding)
        register("f*", fillEvenOdd)
        register("S") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.appendStroked(ex.currentPath)
            ex.clearPath()
        }
        register("s") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.currentPath.closeSubpath()
            ex.appendStroked(ex.currentPath)
            ex.clearPath()
        }
        register("B") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.appendFilled(ex.currentPath, rule: .winding)
            ex.appendStroked(ex.currentPath)
            ex.clearPath()
        }
        register("B*") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.appendFilled(ex.currentPath, rule: .evenOdd)
            ex.appendStroked(ex.currentPath)
            ex.clearPath()
        }
        register("b") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.currentPath.closeSubpath()
            ex.appendFilled(ex.currentPath, rule: .winding)
            ex.appendStroked(ex.currentPath)
            ex.clearPath()
        }
        register("b*") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.currentPath.closeSubpath()
            ex.appendFilled(ex.currentPath, rule: .evenOdd)
            ex.appendStroked(ex.currentPath)
            ex.clearPath()
        }
        register("n") { _, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            ex.clearPath()
        }

        // Form XObjects
        register("Do") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var namePtr: UnsafePointer<CChar>?
            guard CGPDFScannerPopName(scanner, &namePtr), let name = namePtr,
                  let res = ex.currentResources else { return }
            var xobjDict: CGPDFDictionaryRef?
            guard CGPDFDictionaryGetDictionary(res, "XObject", &xobjDict), let xobjs = xobjDict else { return }
            var formStream: CGPDFStreamRef?
            guard CGPDFDictionaryGetStream(xobjs, name, &formStream), let fs = formStream,
                  let formDict = CGPDFStreamGetDictionary(fs) else { return }
            var subtype: UnsafePointer<CChar>?
            guard CGPDFDictionaryGetName(formDict, "Subtype", &subtype),
                  let st = subtype, String(cString: st) == "Form" else { return }

            let saved = ex.state
            let mat = PDFPathExtractor.readMatrix(formDict)
            ex.state.ctm = mat.concatenating(ex.state.ctm)
            var formRes: CGPDFDictionaryRef?
            CGPDFDictionaryGetDictionary(formDict, "Resources", &formRes)
            let cs = CGPDFContentStreamCreateWithStream(fs, formRes ?? res, ex.currentStream!)
            ex.scan(stream: cs, resources: formRes ?? res)
            CGPDFContentStreamRelease(cs)
            ex.state = saved
        }

        // ExtGState (SMask for SF Symbol cutouts like exclamationmark.circle.fill, eye.slash, folder.badge.plus)
        register("gs") { scanner, info in
            let ex = Unmanaged<PDFPathExtractor>.fromOpaque(info!).takeUnretainedValue()
            var namePtr: UnsafePointer<CChar>?
            guard CGPDFScannerPopName(scanner, &namePtr), let name = namePtr,
                  let res = ex.currentResources else { return }
            var gsDict: CGPDFDictionaryRef?
            guard CGPDFDictionaryGetDictionary(res, "ExtGState", &gsDict), let gss = gsDict else { return }
            var entry: CGPDFDictionaryRef?
            guard CGPDFDictionaryGetDictionary(gss, name, &entry), let gse = entry else { return }

            var smaskObj: CGPDFObjectRef?
            if CGPDFDictionaryGetObject(gse, "SMask", &smaskObj), let obj = smaskObj {
                if CGPDFObjectGetType(obj) == .name {
                    var smName: UnsafePointer<CChar>?
                    if CGPDFObjectGetValue(obj, .name, &smName), let s = smName, String(cString: s) == "None" {
                        ex.state.subtractMask = nil
                    }
                } else if CGPDFObjectGetType(obj) == .dictionary {
                    var smDict: CGPDFDictionaryRef?
                    if CGPDFObjectGetValue(obj, .dictionary, &smDict), let smd = smDict {
                        var gStream: CGPDFStreamRef?
                        if CGPDFDictionaryGetStream(smd, "G", &gStream), let gs = gStream,
                           let gDict = CGPDFStreamGetDictionary(gs) {
                            let maskExtractor = PDFPathExtractor()
                            let mat = PDFPathExtractor.readMatrix(gDict)
                            maskExtractor.state.ctm = mat.concatenating(ex.state.ctm)
                            var gRes: CGPDFDictionaryRef?
                            CGPDFDictionaryGetDictionary(gDict, "Resources", &gRes)
                            let mcs = CGPDFContentStreamCreateWithStream(gs, gRes ?? res, ex.currentStream!)
                            maskExtractor.scan(stream: mcs, resources: gRes ?? res)
                            CGPDFContentStreamRelease(mcs)
                            ex.state.subtractMask = maskExtractor.hasAnyPath ? maskExtractor.totalPath : nil
                        }
                    }
                }
            }
        }

        let scanner = CGPDFScannerCreate(stream, table, Unmanaged.passUnretained(self).toOpaque())
        CGPDFScannerScan(scanner)
        CGPDFScannerRelease(scanner)
        CGPDFOperatorTableRelease(table)
    }

    static func readMatrix(_ dict: CGPDFDictionaryRef) -> CGAffineTransform {
        var arr: CGPDFArrayRef?
        guard CGPDFDictionaryGetArray(dict, "Matrix", &arr), let a = arr,
              CGPDFArrayGetCount(a) == 6 else { return .identity }
        var v = [CGPDFReal](repeating: 0, count: 6)
        for i in 0..<6 {
            _ = CGPDFArrayGetNumber(a, i, &v[i])
        }
        return CGAffineTransform(a: v[0], b: v[1], c: v[2], d: v[3], tx: v[4], ty: v[5])
    }
}

func pathToSVG(_ path: CGPath, flipHeight: CGFloat) -> String {
    var parts: [String] = []
    func fmt(_ x: CGFloat, _ y: CGFloat) -> String {
        String(format: "%.4f %.4f", Double(x), Double(flipHeight - y))
    }
    path.applyWithBlock { elementPtr in
        let el = elementPtr.pointee
        switch el.type {
        case .moveToPoint:
            let p = el.points[0]
            parts.append("M\(fmt(p.x, p.y))")
        case .addLineToPoint:
            let p = el.points[0]
            parts.append("L\(fmt(p.x, p.y))")
        case .addQuadCurveToPoint:
            let q = el.points[0], p = el.points[1]
            parts.append("Q\(fmt(q.x, q.y)) \(fmt(p.x, p.y))")
        case .addCurveToPoint:
            let c1 = el.points[0], c2 = el.points[1], p = el.points[2]
            parts.append("C\(fmt(c1.x, c1.y)) \(fmt(c2.x, c2.y)) \(fmt(p.x, p.y))")
        case .closeSubpath:
            parts.append("Z")
        @unknown default:
            break
        }
    }
    return parts.joined(separator: " ")
}

@MainActor
func extractSymbol(name: String, weight: Font.Weight, pointSize: CGFloat) -> (d: String, w: Double, h: Double)? {
    let view = Image(systemName: name)
        .symbolRenderingMode(.monochrome)
        .font(.system(size: pointSize, weight: weight))
    let renderer = ImageRenderer(content: view)
    let data = NSMutableData()
    var box = CGRect(x: 0, y: 0, width: 100, height: 100)
    guard let consumer = CGDataConsumer(data: data as CFMutableData),
          let pdf = CGContext(consumer: consumer, mediaBox: &box, nil) else { return nil }
    var renderedSize = CGSize.zero
    renderer.render { size, draw in
        renderedSize = size
        var r = CGRect(origin: .zero, size: size)
        pdf.beginPage(mediaBox: &r)
        draw(pdf)
        pdf.endPage()
    }
    pdf.closePDF()

    guard let provider = CGDataProvider(data: data as CFData),
          let doc = CGPDFDocument(provider),
          let page = doc.page(at: 1),
          let pageDict = page.dictionary else { return nil }

    var pageRes: CGPDFDictionaryRef?
    CGPDFDictionaryGetDictionary(pageDict, "Resources", &pageRes)
    let extractor = PDFPathExtractor()
    let cs = CGPDFContentStreamCreateWithPage(page)
    extractor.scan(stream: cs, resources: pageRes)
    CGPDFContentStreamRelease(cs)

    guard extractor.hasAnyPath else { return nil }
    let d = pathToSVG(extractor.totalPath, flipHeight: renderedSize.height)
    return (d, Double(renderedSize.width), Double(renderedSize.height))
}

let args = CommandLine.arguments
guard args.count == 3 else {
    fputs("usage: swift extract_sf_symbols.swift <icon_map_sf.txt> <out.json>\n", stderr)
    exit(2)
}

let mapPath = args[1]
let outPath = args[2]
let mapText = try String(contentsOfFile: mapPath, encoding: .utf8)
var uniqueSymbols: [String] = []
var seen = Set<String>()
for rawLine in mapText.split(whereSeparator: \.isNewline) {
    let stripped = rawLine.split(separator: "#", maxSplits: 1, omittingEmptySubsequences: false)[0]
    let cols = stripped.split(whereSeparator: \.isWhitespace)
    if cols.count >= 2 {
        let sym = String(cols[1])
        if seen.insert(sym).inserted {
            uniqueSymbols.append(sym)
        }
    }
}

let weights: [(String, Font.Weight)] = [
    ("light", .light),
    ("regular", .regular),
    ("medium", .medium),
    ("semibold", .semibold),
]
let pointSize: CGFloat = 20.0

var result: [String: [String: String]] = [:]
var missing: [String] = []

MainActor.assumeIsolated {
    for sym in uniqueSymbols {
        if NSImage(systemSymbolName: sym, accessibilityDescription: nil) == nil {
            missing.append("\(sym) (not found in NSImage)")
            continue
        }
        var perWeight: [String: String] = [:]
        for (wName, wVal) in weights {
            if let extracted = extractSymbol(name: sym, weight: wVal, pointSize: pointSize), !extracted.d.isEmpty {
                perWeight[wName] = extracted.d
            } else {
                missing.append("\(sym) (\(wName): empty path)")
            }
        }
        result[sym] = perWeight
    }
}

if !missing.isEmpty {
    fputs("extract_sf_symbols: failed for \(missing.count) symbol(s):\n", stderr)
    for m in missing { fputs("  \(m)\n", stderr) }
    exit(1)
}

let jsonObj: [String: Any] = [
    "point_size": Double(pointSize),
    "symbols": result,
]
let jsonData = try JSONSerialization.data(withJSONObject: jsonObj, options: [.sortedKeys])
try jsonData.write(to: URL(fileURLWithPath: outPath), options: .atomic)
