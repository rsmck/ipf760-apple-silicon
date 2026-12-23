import AppKit
import Observation
import PDFKit

let pointsPerMM = 72.0 / 25.4

/// Roll widths of the PPD choice CNRollWidth (driver/src/ipf760_tables.h ipf_rolls, which holds the width in 0.1 mm).
let rollWidths: [(key: String, mm: Double)] = [
    ("ARCH_E", 914.4), ("ISO_A0", 841), ("ARCH_E1", 762), ("JIS_B1", 728), ("ARCH_D", 609.6), ("ISO_A1", 594),
    ("JIS_B2", 515), ("ANSI_C", 431.8), ("ISO_A2", 420), ("INCH_16X20", 406.4), ("INCH_14X17", 355.6),
    ("MM_300x900", 300), ("ISO_A3", 297), ("JIS_B4", 257), ("INCH_10X12", 254),
]

/// One page of an incoming PDF. Shared by every item that shows it.
final class PageSource {
    let page: PDFPage
    let jobID: Int
    /// Natural size in points, with the page's own /Rotate applied.
    let baseSize: CGSize
    let thumbnail: NSImage

    init(page: PDFPage, jobID: Int) {
        self.page = page
        self.jobID = jobID
        let box = page.bounds(for: .cropBox).size
        baseSize = page.rotation % 180 == 0 ? box : CGSize(width: box.height, height: box.width)
        let longSide = 1200.0
        let k = longSide / max(baseSize.width, baseSize.height)
        thumbnail = page.thumbnail(of: CGSize(width: baseSize.width * k, height: baseSize.height * k), for: .cropBox)
    }
}

/// One object on the layout. Geometry in points, origin top-left of its layout page, y down.
struct LayoutItem: Identifiable {
    let id = UUID()
    let source: PageSource
    var page = 0
    var origin = CGPoint.zero
    var quarterTurns = 0   // clockwise; Canon only reaches 0, 1 (right) and 3 (left)
    var scale = 1.0

    var size: CGSize {
        let b = source.baseSize
        let s = quarterTurns % 2 == 0 ? b : CGSize(width: b.height, height: b.width)
        return CGSize(width: s.width * scale, height: s.height * scale)
    }
    var rect: CGRect { CGRect(origin: origin, size: size) }
}

/// A job received from the print system.
struct IncomingJob {
    let id: Int
    let printer: String
    let title: String
    let options: [String: String]
}

enum ArrangeOrder: String, CaseIterable, Identifiable {
    case toRight = "Upper Left to Right"
    case toBottom = "Upper Left to Bottom"
    var id: String { rawValue }
}

/// Canon "Paper Orientation": Vertical lays the roll's width along x, Horizontal along y and prints the layout turned.
enum LayoutOrientation: String, CaseIterable, Identifiable {
    case vertical = "Vertical"
    case horizontal = "Horizontal"
    var id: String { rawValue }
}

/// Object frame style of Canon's preferences (dash patterns from -[PageData setLineDashForPrint:frameType:]).
enum FrameStyle: String, CaseIterable, Identifiable {
    case solid = "Solid Line"
    case dotted = "Dotted Line"
    case dashed = "Dashed Line"
    var id: String { rawValue }
    var dash: [CGFloat] {
        switch self {
        case .solid: return []
        case .dotted: return [1, 1]
        case .dashed: return [3, 3]
        }
    }
}

@Observable
final class LayoutDocument {
    var items: [LayoutItem] = []      // z-order: later items draw on top
    var selection: Set<UUID> = []
    var jobs: [IncomingJob] = []      // jobs received so far; the first one supplies the options of the printed job
    var lastOptions: IncomingJob?     // options of the first job, kept for reprints
    var clipboard: [LayoutItem] = []  // Canon clipPages_

    // Canvas (roll paper). Canon: roll length 203.2 mm to 18 m. Side and bottom margins are 0; only the leading edge
    // keeps the printer's tip space (docs/re/spec-freelayout-parity.md section 2).
    var rollWidthMM = 914.4
    var autoLength = true
    var lengthMM = 1189.0
    var orientation = LayoutOrientation.vertical
    var order = ArrangeOrder.toRight
    var spacingMM = 0.0               // Canon: LayoutData init zeroes arrangementInterval_
    var tipSpace20 = false            // kTipSpace_v2 == 2 (PPD CNTipSpace=Mm20)
    var printFrames = false
    var frameStyle = FrameStyle.solid
    var showGrid = true
    var gridMM = 50.0                 // Canon GridManager init: 141.732 pt, 4 divisions
    var gridDivisions = 4
    var copies = 1

    static let minLengthMM = 203.2
    static let maxLengthMM = 18000.0
    /// Roll margin the printer adds (Profile/Device/iPF760 RollExtensionMarginSize 71 / 600 in) plus the 0.25 pt
    /// tolerance of -[Layout runPrint:] at 0x10002fbc8.
    static let rollPadPt = 71.0 * 72.0 / 600.0 + 0.25
    /// adjustedTipSpace for kTipSpace_v2 == 2: 56.693 pt (20 mm) minus the 8.52 pt roll margin.
    static let tipSpace20Pt = 20.0 * 72.0 / 25.4 - 71.0 * 72.0 / 600.0

    /// Queue the layout prints to: the queue of the first job received.
    var printer: String?
    var horizontal: Bool { orientation == .horizontal }
    var widthPt: Double { rollWidthMM * pointsPerMM }
    var tipPt: Double { tipSpace20 ? Self.tipSpace20Pt : 0 }

    /// Margins (left, top, right, bottom): only the leading edge has one (top when Vertical, left when Horizontal).
    var margins: (l: Double, t: Double, r: Double, b: Double) {
        horizontal ? (tipPt, 0, 0, 0) : (0, tipPt, 0, 0)
    }

    private var maxAlongPt: Double { Self.maxLengthMM * pointsPerMM + tipPt }

    /// Size of the canvas along the roll (x when Horizontal, y when Vertical), tip space included.
    /// Fixed length: the length. Auto: the content plus the roll margin, between 203.2 mm and 18 m; a layout that
    /// needs more than one page is not trimmed (-[Layout runPrint:] only trims when there is one layout page).
    func lengthPt(page: Int) -> Double {
        if !autoLength { return lengthMM * pointsPerMM + tipPt }
        if pageCount > 1 { return maxAlongPt }
        let extent = items.filter { $0.page == page }.map { horizontal ? $0.rect.maxX : $0.rect.maxY }.max() ?? tipPt
        let printed = min(max(extent - tipPt + Self.rollPadPt, Self.minLengthMM * pointsPerMM), Self.maxLengthMM * pointsPerMM)
        return printed + tipPt
    }

    /// Canvas of one layout page in points: the roll width across, `lengthPt` along.
    func canvasSize(page: Int) -> CGSize {
        let along = lengthPt(page: page)
        return horizontal ? CGSize(width: along, height: widthPt) : CGSize(width: widthPt, height: along)
    }

    var pageCount: Int { max(1, (items.map(\.page).max() ?? 0) + 1) }

    // MARK: Adding pages

    /// Add every page of a PDF as objects, placed after the existing ones (Canon places new objects on arrival).
    /// `job` is nil for a PDF opened directly (no print-queue job to cancel).
    func add(document: PDFDocument, job: IncomingJob?) {
        if let job {
            let first = jobs.isEmpty && lastOptions == nil
            if !jobs.contains(where: { $0.id == job.id }) { jobs.append(job) }
            if printer == nil { printer = job.printer }
            if first { inherit(job.options) }
        }
        let new = (0..<document.pageCount).compactMap { document.page(at: $0) }.map {
            LayoutItem(source: PageSource(page: $0, jobID: job?.id ?? 0))
        }
        items.append(contentsOf: new)
        place(new.map(\.id), continuing: true)
    }

    /// Canon takes the initial roll width, tip space and copies from the first job's ticket.
    private func inherit(_ options: [String: String]) {
        if let key = options["CNRollWidth"], let roll = rollWidths.first(where: { $0.key == key }) { rollWidthMM = roll.mm }
        tipSpace20 = options["CNTipSpace"] == "Mm20"
        if let n = options["copies"].flatMap(Int.init), (1...999).contains(n) { copies = n }
    }

    // MARK: Auto arrange (docs/re/spec-freelayout-parity.md section 3)

    func autoArrange() {
        place(items.map(\.id), continuing: false)
    }

    /// Shelf packing in item order, no sorting and no automatic rotation, like Canon's
    /// addPageDataTopLeftToRightFromArray / ...ToBottomFromArray. `continuing` keeps already placed items and goes on
    /// after the last one.
    private func place(_ ids: [UUID], continuing: Bool) {
        let s = spacingMM * pointsPerMM
        let along = autoLength ? maxAlongPt : lengthMM * pointsPerMM + tipPt
        let W = horizontal ? along : widthPt, H = horizontal ? widthPt : along
        let (mL, mT, mR, mB) = margins
        // Canon: with Auto length Vertical offers only "to Right" and Horizontal only "to Bottom".
        let toRight = autoLength ? !horizontal : order == .toRight
        let moving = Set(ids)

        var page = 0
        var cur = CGPoint(x: mL, y: mT)
        var shelf = toRight ? mT : mL   // toRight: lowest bottom of the current row; toBottom: rightmost edge of the column
        var empty = true

        if continuing {
            let placed = items.filter { !moving.contains($0.id) }
            if let lastPage = placed.map(\.page).max() {
                let onPage = placed.filter { $0.page == lastPage }
                page = lastPage
                empty = false
                if toRight {
                    // last = lowest object (getLastPageDataInPage); next point = right edge of the objects that reach
                    // below its top (getNextObjectPoint, direction 0)
                    let last = onPage.max { $0.rect.maxY < $1.rect.maxY }!
                    let x = onPage.filter { $0.rect.maxY > last.rect.minY }.map { $0.rect.maxX }.max() ?? last.rect.maxX
                    cur = CGPoint(x: max(x, last.rect.maxX) + s, y: last.rect.minY)
                    shelf = last.rect.maxY
                } else {
                    // last = object with the greatest right edge; next point = lowest bottom of the objects that
                    // reach right of its left edge (direction 1)
                    let last = onPage.max { $0.rect.maxX < $1.rect.maxX }!
                    let y = onPage.filter { $0.rect.maxX > last.rect.minX }.map { $0.rect.maxY }.max() ?? last.rect.maxY
                    cur = CGPoint(x: last.rect.minX, y: max(y, last.rect.maxY) + s)
                    shelf = last.rect.maxX
                }
            }
        }

        for id in ids {
            guard let k = items.firstIndex(where: { $0.id == id }) else { continue }
            let size = items[k].size
            while true {
                if !empty {
                    if toRight {
                        if cur.x + size.width > W - mR || cur.y < mT { cur = CGPoint(x: mL, y: shelf + s) }
                        if cur.y + size.height > H - mB { page += 1; cur = CGPoint(x: mL, y: mT); shelf = mT; empty = true; continue }
                    } else {
                        if cur.y + size.height > H - mB || cur.x < mL { cur = CGPoint(x: shelf + s, y: mT) }
                        if cur.x + size.width > W - mR { page += 1; cur = CGPoint(x: mL, y: mT); shelf = mL; empty = true; continue }
                    }
                }
                items[k].page = page
                items[k].origin = cur
                empty = false
                if toRight {
                    cur.x += size.width + s
                    shelf = max(shelf, cur.y + size.height)
                } else {
                    cur.y += size.height + s
                    shelf = max(shelf, cur.x + size.width)
                }
                break
            }
        }
    }

    // MARK: Editing the selection

    var selectedIndices: [Int] { items.indices.filter { selection.contains(items[$0].id) } }

    /// Canon checkHandlePosition:pageSize: after a move or align: every object must still overlap its layout page,
    /// otherwise the whole change is undone.
    private func onCanvas(_ idx: [Int]) -> Bool {
        idx.allSatisfy {
            let i = items[$0].rect.intersection(CGRect(origin: .zero, size: canvasSize(page: items[$0].page)))
            return !i.isNull && i.width > 0 && i.height > 0
        }
    }

    /// Canon: rotation works on a single selected object and has three states, none, right and left; Rotate Right
    /// from left gives none, and rotating further the same way does nothing (-[Layout rotateRight:]/rotateLeft:).
    func rotateSelection(clockwise: Bool) {
        guard selection.count == 1, let k = selectedIndices.first else { return }
        let q = items[k].quarterTurns
        let next = clockwise ? (q == 0 ? 1 : q == 3 ? 0 : q) : (q == 0 ? 3 : q == 1 ? 0 : q)
        guard next != q else { return }
        let c = items[k].rect.center
        items[k].quarterTurns = next
        let s = items[k].size
        items[k].origin = CGPoint(x: c.x - s.width / 2, y: c.y - s.height / 2)
    }

    func setScale(_ percent: Double) {
        let p = min(max(percent, 25), 400) / 100
        for k in selectedIndices { items[k].scale = p }
    }

    func move(by d: CGSize) {
        let idx = selectedIndices
        let before = idx.map { items[$0].origin }
        for k in idx {
            items[k].origin.x += d.width
            items[k].origin.y += d.height
        }
        if !onCanvas(idx) { for (n, k) in idx.enumerated() { items[k].origin = before[n] } }
    }

    func deleteSelection() {
        items.removeAll { selection.contains($0.id) }
        selection = []
    }

    func selectAll() { selection = Set(items.map(\.id)) }

    func copySelection() {
        clipboard = items.filter { selection.contains($0.id) }
    }

    func cutSelection() {
        copySelection()
        deleteSelection()
    }

    /// Canon places pasted objects like new ones: after the last object.
    func paste() {
        let new = clipboard.map { old -> LayoutItem in
            var item = LayoutItem(source: old.source)
            item.quarterTurns = old.quarterTurns
            item.scale = old.scale
            return item
        }
        items.append(contentsOf: new)
        place(new.map(\.id), continuing: true)
        selection = Set(new.map(\.id))
    }

    func bringToFront() {
        let sel = items.filter { selection.contains($0.id) }
        items.removeAll { selection.contains($0.id) }
        items.append(contentsOf: sel)
    }

    func sendToBack() {
        let sel = items.filter { selection.contains($0.id) }
        items.removeAll { selection.contains($0.id) }
        items.insert(contentsOf: sel, at: 0)
    }

    /// One step up in the z-order (bringForwardFromArray:).
    func bringForward() {
        for i in items.indices.reversed() where i + 1 < items.count && selection.contains(items[i].id) && !selection.contains(items[i + 1].id) {
            items.swapAt(i, i + 1)
        }
    }

    /// One step down in the z-order (sendBackwardFromArray:).
    func sendBackward() {
        for i in items.indices where i > 0 && selection.contains(items[i].id) && !selection.contains(items[i - 1].id) {
            items.swapAt(i, i - 1)
        }
    }

    enum Alignment { case left, centerX, right, top, centerY, bottom }

    /// Align to the bounds of the selection (Canon). With one object selected this app aligns to the printable area,
    /// which Canon's code does not do (its single-object align leaves the object where it is).
    func align(_ a: Alignment) {
        let idx = selectedIndices
        guard let first = idx.first else { return }
        let bounds: CGRect
        if idx.count == 1 {
            let (l, t, r, b) = margins
            let size = canvasSize(page: items[first].page)
            bounds = CGRect(x: l, y: t, width: size.width - l - r, height: size.height - t - b)
        } else {
            bounds = idx.map { items[$0].rect }.reduce(items[first].rect) { $0.union($1) }
        }
        let before = idx.map { items[$0].origin }
        for k in idx {
            let r = items[k].rect
            switch a {
            case .left: items[k].origin.x = bounds.minX
            case .centerX: items[k].origin.x = bounds.midX - r.width / 2
            case .right: items[k].origin.x = bounds.maxX - r.width
            case .top: items[k].origin.y = bounds.minY
            case .centerY: items[k].origin.y = bounds.midY - r.height / 2
            case .bottom: items[k].origin.y = bounds.maxY - r.height
            }
        }
        if !onCanvas(idx) { for (n, k) in idx.enumerated() { items[k].origin = before[n] } }
    }

    // MARK: Undo

    /// Run a change and register its undo (a snapshot of the objects and selection).
    func perform(_ undo: UndoManager?, _ name: String, _ change: () -> Void) {
        let before = (items, selection)
        change()
        undo?.registerUndo(withTarget: self) { doc in
            doc.perform(undo, name) { (doc.items, doc.selection) = before }
        }
        undo?.setActionName(name)
    }
}

extension CGRect {
    var center: CGPoint { CGPoint(x: midX, y: midY) }
}
