import AppKit
import PDFKit

/// Print options carried over from the first incoming job to the arranged job (Canon copies the whole ticket;
/// these are the iPF760 PPD keys that matter for the layout). CNCutting is not carried: Canon's runPrint sets the
/// hidden cut control (SDK control 14 = kPaperCut_v2) itself, which both ways ends in CuttingType 4, printer default.
private let inheritedOptions = ["MediaType", "CNQuality", "CNPriority", "CNColorMode", "CNPrinterProfile", "Resolution",
                                "ColorModel", "CNTipSpace", "CNCutSpeed", "CNPageDrying", "CNBandDrying", "CNDontWhiteSkip"]

enum PrintJobs {
    /// Take one spooled job: load its PDF into memory, remove both files from the spool folder and cancel the
    /// placeholder job in the queue (Canon's -[Controller addPDFNotified:] calls cupsCancelJob on arrival).
    static func receive(ticketURL: URL) -> (PDFDocument, IncomingJob)? {
        let json = ticketURL.pathExtension == "json" ? ticketURL : ticketURL.deletingPathExtension().appendingPathExtension("json")
        let pdf = json.deletingPathExtension().appendingPathExtension("pdf")
        guard let data = try? Data(contentsOf: json),
              let ticket = try? JSONDecoder().decode(Spool.Ticket.self, from: data),
              ticket.user == NSUserName(),
              let pdfData = try? Data(contentsOf: pdf),
              let doc = PDFDocument(data: pdfData) else { return nil }
        try? FileManager.default.removeItem(at: json)
        try? FileManager.default.removeItem(at: pdf)
        let options = parseOptions(ticket.options)   // CUPS puts copies=N in the options when the job asks for more than one
        _ = try? run("/usr/bin/cancel", ["\(ticket.printer)-\(ticket.job)"])   // fails harmlessly when it has already completed
        return (doc, IncomingJob(id: ticket.job, printer: ticket.printer, title: ticket.title, options: options))
    }

    /// Split a CUPS option string ("a=1 b='x y' c") into a dictionary.
    static func parseOptions(_ s: String) -> [String: String] {
        var out: [String: String] = [:]
        var key = "", value = "", inValue = false, quote: Character? = nil
        func flush() {
            if !key.isEmpty { out[key] = inValue ? value : "true" }
            key = ""; value = ""; inValue = false
        }
        for c in s {
            if let q = quote {
                if c == q { quote = nil } else { value.append(c) }
            } else if c == " " {
                flush()
            } else if inValue {
                if c == "'" || c == "\"" { quote = c } else { value.append(c) }
            } else if c == "=" {
                inValue = true
            } else {
                key.append(c)
            }
        }
        flush()
        return out
    }

    /// Draw every layout page into one PDF, as Canon's runPrint does: the tip space strip at the leading edge is cut
    /// off (the printer adds its own), a Horizontal layout is turned a quarter (CTM 0 -1 1 0 0 length at 0x10002ff7f).
    /// Returns the largest page size in points.
    static func renderPDF(_ doc: LayoutDocument, to url: URL) throws -> CGSize {
        let tip = doc.tipPt
        let width = doc.widthPt
        var box = CGRect(x: 0, y: 0, width: width, height: doc.lengthPt(page: 0) - tip)
        guard let ctx = CGContext(url as CFURL, mediaBox: &box, nil) else {
            throw CocoaError(.fileWriteUnknown)
        }
        var largest = CGSize.zero
        for p in 0..<doc.pageCount {
            let along = doc.lengthPt(page: p) - tip
            var media = CGRect(x: 0, y: 0, width: width, height: along)
            largest = CGSize(width: width, height: max(largest.height, along))
            ctx.beginPDFPage([kCGPDFContextMediaBox as String: Data(bytes: &media, count: MemoryLayout<CGRect>.size)] as CFDictionary)
            if doc.horizontal {
                // canvas x (along the roll) becomes page y downwards from the top, canvas y becomes page x
                ctx.concatenate(CGAffineTransform(a: 0, b: -1, c: 1, d: 0, tx: 0, ty: along + tip))
                for item in doc.items where item.page == p { draw(item, in: ctx, pageLength: width, doc: doc) }
            } else {
                for item in doc.items where item.page == p { draw(item, in: ctx, pageLength: along + tip, doc: doc) }
            }
            ctx.endPDFPage()
        }
        ctx.closePDF()
        return largest
    }

    private static func draw(_ item: LayoutItem, in ctx: CGContext, pageLength: Double, doc: LayoutDocument) {
        guard let page = item.source.page.pageRef else { return }
        let r = item.rect
        let pdfRect = CGRect(x: r.minX, y: pageLength - r.maxY, width: r.width, height: r.height)
        let base = item.source.baseSize
        ctx.saveGState()
        ctx.translateBy(x: pdfRect.midX, y: pdfRect.midY)
        ctx.rotate(by: -CGFloat(item.quarterTurns) * .pi / 2)   // clockwise, as on screen
        ctx.scaleBy(x: item.scale, y: item.scale)
        ctx.translateBy(x: -base.width / 2, y: -base.height / 2)
        // Applies the page's own /Rotate and maps its crop box onto (0,0)-(base).
        ctx.concatenate(page.getDrawingTransform(.cropBox, rect: CGRect(origin: .zero, size: base), rotate: 0, preserveAspectRatio: true))
        ctx.clip(to: page.getBoxRect(.cropBox))
        ctx.drawPDFPage(page)
        ctx.restoreGState()
        if doc.printFrames {
            // -[PageData drawFrameToContext:drawTo:]: black, 0.25 pt, no antialiasing, dash from the frame type
            ctx.saveGState()
            ctx.setShouldAntialias(false)
            ctx.setStrokeColor(red: 0, green: 0, blue: 0, alpha: 1)
            ctx.setLineWidth(0.25)
            ctx.setLineDash(phase: 0, lengths: doc.frameStyle.dash)
            ctx.stroke(pdfRect)
            ctx.restoreGState()
        }
    }

    /// Render the layout and send it to the printer queue with Free Layout off.
    static func submit(_ doc: LayoutDocument) throws -> String {
        guard let printer = doc.printer else { throw CocoaError(.featureUnsupported) }
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("iPF760-FreeLayout-\(getpid()).pdf")
        let size = try renderPDF(doc, to: url)
        defer { try? FileManager.default.removeItem(at: url) }

        var args = ["-d", printer, "-t", "Free Layout", "-n", String(max(1, doc.copies)),
                    "-o", "CNFreeLayout=False", "-o", "CNPaperSource=Roll", "-o", "CNCutting=Auto",
                    "-o", String(format: "PageSize=Custom.%.0fx%.0f", size.width.rounded(), size.height.rounded())]
        if let roll = rollWidths.first(where: { abs($0.mm - doc.rollWidthMM) < 0.05 }) { args += ["-o", "CNRollWidth=\(roll.key)"] }
        if let first = doc.jobs.first ?? doc.lastOptions {
            for key in inheritedOptions { if let v = first.options[key] { args += ["-o", "\(key)=\(v)"] } }
        }
        args.append(url.path)
        let output = try run("/usr/bin/lp", args)
        if let first = doc.jobs.first { doc.lastOptions = first }
        doc.jobs = []
        return output
    }

    @discardableResult
    static func run(_ tool: String, _ args: [String]) throws -> String {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: tool)
        p.arguments = args
        let pipe = Pipe()
        p.standardOutput = pipe
        p.standardError = pipe
        try p.run()
        p.waitUntilExit()
        let text = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        guard p.terminationStatus == 0 else {
            throw NSError(domain: "iPF760FreeLayout", code: Int(p.terminationStatus),
                          userInfo: [NSLocalizedDescriptionKey: text.isEmpty ? "\(tool) failed" : text])
        }
        return text
    }
}
